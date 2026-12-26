// tst_view_route.cpp: what a view sees of its backend's route over hours and restarts, with the real session, keeper and
// lease over a Runtime that is played, on a clock that the test moves. The route's end by its validity, a backend that
// restarts, one that stays away, a subscription that ends alone, a transfer between two chunks, and a close while the
// Runtime does not answer.

#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"
#include "view/RouteSession.hpp"
#include "view/ViewContext.hpp"
#include "view/ViewHost.hpp"
#include "view_test_kit.hpp"

#include "mock_runtime.hpp"

#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QAbstractItemModel>
#include <QGuiApplication>
#include <QMetaObject>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTemporaryDir>
#include <QVariant>

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>

using namespace view_test;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;
const char* g_test = "";

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            ++g_failures;                                                                                              \
            std::fprintf(stderr, "FAIL [tst_view_route.cpp:%d] %s: %s\n", __LINE__, g_test, #cond);                    \
        }                                                                                                              \
    } while (0)
#define CHECK_TEXT(got, want)                                                                                          \
    do {                                                                                                               \
        const std::string got_ = (got);                                                                                \
        if (got_ != (want)) {                                                                                          \
            ++g_failures;                                                                                              \
            std::fprintf(stderr, "FAIL [tst_view_route.cpp:%d] %s: \"%s\", not \"%s\"\n", __LINE__, g_test,            \
                got_.c_str(), std::string(want).c_str());                                                              \
        }                                                                                                              \
    } while (0)

const char* const kQml = R"(
import QtQuick 2.15
import Logos.View 1.0
Item {
    property string log: ''
    property string pings: ''
    property string replies: ''
    property string transfer: ''
    property string status: Backend.status || ''
    property string note: Backend.note === undefined ? 'none' : Backend.note
    property var itemsModel: Backend.items
    Connections {
        target: Backend
        function onReadyChanged() { log += Backend.ready ? 'ready ' : 'gone '; }
        function onStopped(e) { log += 'stopped:' + e.code + ' '; }
        function onPing(e) { pings += e.msg + ' '; }
    }
    function echo(text) {
        Backend.echo({ text: text }).then(function(r) { replies += r.reply + ' '; }, function(e) { replies += e.code + ' '; });
    }
    function slow() {
        Backend.slowCall().then(function(r) { replies += 'done '; }, function(e) { replies += e.code + ' '; });
    }
    function upload() {
        Host.pickFile({ title: 'Pick' }).then(function(f) {
            Backend.upload(f).then(function(r) { transfer += 'sent:' + r.received + ' '; },
                                   function(e) { transfer += e.code + ' '; });
        });
    }
}
)";

// The backend that the played Runtime runs. Each route handle is one start of it, unless `same` says otherwise.
struct Backend {
    std::mutex mu;
    std::map<std::string, int> calls;  // "<handle's number>:<method>"
    std::atomic<bool> without_note{false};
    std::atomic<int> state_code{LOGOS_OK};
    std::atomic<int> list_code{LOGOS_OK};

    mock::Runtime::Answer operator()(mock::Runtime::Handle& on, const std::string& method, const mock::Bytes& params)
    {
        const std::string n = std::to_string(on.number);
        {
            const std::lock_guard<std::mutex> lock(mu);
            ++calls[n + ":" + method];
        }
        const auto yes = [](cbor::Value v) { return mock::Runtime::Answer{LOGOS_OK, cbor::encode(v)}; };
        if (method == "get_view_state") {
            if (state_code != LOGOS_OK) return {static_cast<logos_error_code_t>(state_code.load()), {}, "not now"};
            if (without_note) return yes(cborMap({{"status", cbor::Value::text("run " + n)}, {"count", cbor::Value::uint(1u)}}));
            return yes(cborMap({{"status", cbor::Value::text("run " + n)}, {"count", cbor::Value::uint(1u)},
                {"note", cbor::Value::text("of run " + n)}}));
        }
        if (method == "echo") {
            const auto dec = cbor::decode(params);
            return yes(cborMap({{"reply", cbor::Value::text(n + ":" + std::string(dec->find("text")->text_view()))}}));
        }
        if (method == "slow_call") return {LOGOS_OK, {}, nullptr, true};
        if (method == "items_snapshot") {
            if (list_code != LOGOS_OK) return {static_cast<logos_error_code_t>(list_code.load()), {}, "not now"};
            return yes(cborMap({{"revision", cbor::Value::uint(1u)},
                {"rows", cborArr({cborMap({{"id", cbor::Value::text("a")}, {"label", cbor::Value::text("run " + n)}})})}}));
        }
        if (method == "upload_init") return yes(cborMap({{"session", cbor::Value::text("up-" + n)}}));
        if (method == "upload_finalize") return yes(cborMap({{"received", cbor::Value::uint(1u)}}));
        return yes(cborMap({}));
    }
    int count(const std::string& what)
    {
        const std::lock_guard<std::mutex> lock(mu);
        const auto it = calls.find(what);
        return it == calls.end() ? 0 : it->second;
    }
    int transfers_on(int number)
    {
        const std::lock_guard<std::mutex> lock(mu);
        int n = 0;
        for (const auto& [what, times] : calls) {
            if (what.starts_with(std::to_string(number) + ":upload")) n += times;
        }
        return n;
    }
};

// A file that has a second chunk, whose bytes come when the test says so.
struct Files {
    lcn::qt_host::view::ViewContext* view = nullptr;
    std::function<void()> held;
    int reads = 0;
};
class FakeServices final : public lcn::qt_host::view::DefaultHostServices {
public:
    FakeServices(Files* files, QQmlEngine* engine) : DefaultHostServices(engine), files_(files) {}
    void attachViewContext(lcn::qt_host::view::ViewContext* view) override { files_->view = view; }
    bool initialActive() const override { return true; }
    void pickFile(const lcn::qt_host::view::PickRequest&, PickDone done) override
    {
        done(lcn::qt_host::view::PickedFile{7u, QStringLiteral("a.bin"), 64u * 1024u * 1024u}, {});
    }
    void readFile(std::uint64_t, std::uint64_t, std::uint32_t length, FileReadDone done) override
    {
        auto answer = [done = std::move(done), length] {
            lcn::qt_host::view::FileReadResult r;
            r.data.assign(length, 0x41);
            done(std::move(r));
        };
        if (++files_->reads == 1) {
            answer();
        } else {
            files_->held = std::move(answer);
        }
    }

private:
    Files* files_;
};

struct Mounted {
    QObject* root = nullptr;
};

struct View {
    QTemporaryDir dir;
    mock::Runtime runtime{lcn::qt_host::kExpectedRuntimeControlSchemaRoot};
    Backend backend;
    Files files;
    std::atomic<int> readings{0};
    Mounted mounted;
    Bytes config;
    logos_module_context_t* ctx = nullptr;

    explicit View(bool withState = true)
    {
        namespace qh = lcn::qt_host;
        const fs::path folder = fs::canonical(dir.path().toStdString()) / "view";
        std::array<std::uint8_t, 32> contract{};
        contract.fill(0x5A);
        writeBytes(folder / "view.cbor", encodeViewCbor("Main.qml", "Routed"));
        writeBytes(folder / "backend.lcnbd", buildFullSampleLcnbd(contract, false, withState));
        writeBytes(folder / "backend.schema.cbor", cbor::encode(cborMap({{"schema", cbor::Value::uint(1u)}})));
        writeText(folder / "Main.qml", kQml);
        config = encodeConfig(folder.string());
        runtime.on_call = [this](auto& on, const std::string& m, const mock::Bytes& p) { return backend(on, m, p); };

        auto& keeper = qh::view::sessionKeeperOptions();
        keeper.clock = [this] {
            ++readings;
            return runtime.now.load();
        };
        keeper.tick = 1ms;

        qh::resetQmlAdapterHostForTesting();
        qh::setQmlAdapterHostAlive(true);
        qh::setQmlAdapterShortcutMatcherReady(true);
        CHECK(qh::registerAdapterSurfaceHooks(
                  [](void* user, const lcn_view_surface_info_t* info) {
                      static_cast<Mounted*>(user)->root = static_cast<QObject*>(info->root_object);
                  },
                  [](void* user, const lcn_view_surface_info_t*) { static_cast<Mounted*>(user)->root = nullptr; },
                  &mounted)
            == 0);
        CHECK(qh::registerAdapterHostServicesFactory([this](const std::string&, QQmlEngine* engine) {
            return std::make_unique<FakeServices>(&files, engine);
        }) == 0);
    }
    ~View()
    {
        close();
        lcn::qt_host::view::sessionKeeperOptions() = {};
        CHECK(runtime.blocking_calls == 0);
    }
    bool open()
    {
        const logos_module_init_input_t in = makeInitInput(config, &runtime.binding);
        const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "routed_view");
        if (r.code != LOGOS_OK) std::fprintf(stderr, "init: %s\n", r.message ? r.message : "(no message)");
        CHECK(r.code == LOGOS_OK && mounted.root != nullptr);
        return mounted.root != nullptr;
    }
    // How long the destroy took.
    std::chrono::milliseconds close()
    {
        if (ctx == nullptr) return 0ms;
        const auto began = std::chrono::steady_clock::now();
        lcn::qt_host::qmlAdapterDestroyImpl(std::exchange(ctx, nullptr), "routed_view");
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    }

    std::string text(const char* property) { return mounted.root->property(property).toString().toStdString(); }
    void call(const char* function) { QMetaObject::invokeMethod(mounted.root, function); }
    void echo(const char* what) { QMetaObject::invokeMethod(mounted.root, "echo", Q_ARG(QVariant, QString::fromUtf8(what))); }
    void ping(int handle, const char* msg)
    {
        runtime.send(handle, "ping_event", cbor::encode(cborMap({{"msg", cbor::Value::text(msg)}})));
    }

    // Lets the keeper and the Runtime finish what they have, without the GUI thread.
    void behind()
    {
        for (int round = 0; round < 4; ++round) {
            const int before = readings;
            for (int i = 0; readings < before + 3 && i < 2000; ++i) std::this_thread::sleep_for(500us);
            runtime.settle();
            std::this_thread::sleep_for(1ms);
        }
    }
    void settle()
    {
        for (int round = 0; round < 3; ++round) {
            behind();
            for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents);
        }
    }
    void pass(std::uint64_t ms, std::uint64_t at_once = 1'000)
    {
        while (ms > 0) {
            const std::uint64_t step = (std::min)(ms, at_once);
            runtime.now += step;
            ms -= step;
            settle();
        }
    }
};

// Three times the validity. One start; calls, events and `ready` as if nothing were.
void the_validity_ends()
{
    View v;
    if (!v.open()) return;
    v.settle();
    v.call("slow");
    v.pass(200'000);
    v.echo("late");
    v.ping(v.runtime.newest(), "late");
    v.settle();
    CHECK_TEXT(v.text("replies"), "1:late ");
    CHECK_TEXT(v.text("pings"), "late ");
    CHECK_TEXT(v.text("log"), "ready ");
    CHECK(v.backend.count("1:get_view_state") == 1);
    CHECK(v.runtime.establishes == 1);
    CHECK(v.runtime.renews >= 3);
}

void the_backend_restarts()
{
    View v;
    if (!v.open()) return;
    v.settle();
    auto* items = qobject_cast<QAbstractItemModel*>(v.mounted.root->property("itemsModel").value<QObject*>());
    CHECK(items != nullptr);
    if (items == nullptr) return;
    (void)items->rowCount();
    v.settle();
    const auto label = [&] { return items->index(0, 0).data(items->roleNames().key("label")).toString().toStdString(); };
    CHECK_TEXT(label(), "run 1");
    CHECK_TEXT(v.text("note"), "of run 1");
    v.call("slow");
    v.settle();
    v.backend.without_note = true;
    v.runtime.end(1);
    v.settle();
    CHECK_TEXT(v.text("log"), "ready gone ready ");  // back within 2 s: nobody hears `stopped`
    CHECK_TEXT(v.text("replies"), "TRANSPORT_ERROR ");
    CHECK(v.backend.count("1:slow_call") == 1 && v.backend.count("2:slow_call") == 0);
    CHECK_TEXT(v.text("status"), "run 2");
    CHECK_TEXT(v.text("note"), "none");  // a field that the new state does not have
    CHECK_TEXT(label(), "run 2");
    v.ping(2, "new");
    v.echo("again");
    v.settle();
    CHECK_TEXT(v.text("pings"), "new ");
    CHECK_TEXT(v.text("replies"), "TRANSPORT_ERROR 2:again ");
}

// The backend starts again and cannot give its list yet. It counts its changes from the beginning, so the first one would
// fit rows without a revision, and a later one may have a number that the old rows had passed.
void a_list_that_does_not_come()
{
    for (const std::uint64_t changes : {0u, 1u, 7u}) {
        View v;
        if (!v.open()) return;
        v.settle();
        auto* items = qobject_cast<QAbstractItemModel*>(v.mounted.root->property("itemsModel").value<QObject*>());
        if (items == nullptr) return;
        (void)items->rowCount();
        v.settle();
        v.backend.list_code = LOGOS_ERR_MODULE;
        v.runtime.end(1);
        v.settle();
        CHECK_TEXT(v.text("log"), "ready gone ready ");
        CHECK(!items->property("ready").toBool());
        v.backend.list_code = LOGOS_OK;
        v.runtime.send(2, "items_delta_event",
            cbor::encode(cborMap({{"prev_revision", cbor::Value::uint(changes)},
                {"new_revision", cbor::Value::uint(changes + 1u)},
                {"ops",
                    cborArr({cborMap({{"op", cbor::Value::text("remove")}, {"index", cbor::Value::uint(0u)},
                        {"count", cbor::Value::uint(1u)}})})}})));
        v.settle();
        CHECK(items->property("ready").toBool());
        CHECK(items->rowCount() == 1);
        CHECK_TEXT(items->index(0, 0).data(items->roleNames().key("label")).toString().toStdString(), "run 2");
        CHECK(v.backend.count("2:items_snapshot") == 2);
    }
}

// The handle lives, so the old subscriptions still hear when the new start is already on its way.
void one_subscription_ends()
{
    View v;
    if (!v.open()) return;
    v.settle();
    auto* items = qobject_cast<QAbstractItemModel*>(v.mounted.root->property("itemsModel").value<QObject*>());
    if (items == nullptr) return;
    (void)items->rowCount();
    v.settle();
    v.runtime.end_subscription(1, "view_state_changed_event", LOGOS_ERR_MODULE);
    v.behind();
    v.ping(1, "old");
    v.runtime.send(1, "view_state_changed_event",
        cbor::encode(cborMap({{"status", cbor::Value::text("old")}, {"count", cbor::Value::uint(9u)}})));
    v.runtime.send(1, "items_delta_event",
        cbor::encode(cborMap({{"prev_revision", cbor::Value::uint(1u)}, {"new_revision", cbor::Value::uint(2u)},
            {"ops",
                cborArr({cborMap({{"op", cbor::Value::text("remove")}, {"index", cbor::Value::uint(0u)},
                    {"count", cbor::Value::uint(1u)}})})}})));
    v.behind();
    v.settle();
    CHECK_TEXT(v.text("log"), "ready gone ready ");
    CHECK_TEXT(v.text("pings"), "");
    CHECK_TEXT(v.text("status"), "run 1");
    CHECK(items->rowCount() == 1);
    v.ping(1, "new");
    v.settle();
    CHECK_TEXT(v.text("pings"), "new ");  // once
    CHECK(v.runtime.subscriptions(1, "ping_event") == 1);
    CHECK(v.backend.count("1:get_view_state") == 2);
    CHECK(v.runtime.establishes == 1);
}

// The app's own code asks for the first event; its rules grant the calls but not this event.
void an_event_that_is_not_granted()
{
    View v;
    v.runtime.subscribe_refused = "ping_event";
    if (!v.open()) return;
    v.settle();
    v.echo("hello");
    v.settle();
    CHECK_TEXT(v.text("log"), "ready ");
    CHECK_TEXT(v.text("replies"), "1:hello ");
}

// No state whose event would be refused too: such a view would be open, and deaf until its route ends.
void no_event_and_no_state()
{
    View v(/*withState=*/false);
    v.runtime.subscribe_refused = "ping_event";
    if (!v.open()) return;
    v.settle();
    CHECK_TEXT(v.text("log"), "stopped:NOT_AUTHORISED ");
}

void a_transfer_between_two_chunks()
{
    View v;
    if (!v.open()) return;
    v.settle();
    v.call("upload");
    CHECK(waitUntil([&] { return static_cast<bool>(v.files.held); }));
    CHECK(v.backend.count("1:upload_chunk") == 1);
    v.runtime.end(1);
    v.settle();
    CHECK_TEXT(v.text("log"), "ready gone ready ");
    if (v.files.held) v.files.held();
    v.settle();
    CHECK_TEXT(v.text("transfer"), "TRANSPORT_ERROR ");
    CHECK(v.backend.transfers_on(2) == 0);
}

// At its second start the backend answers calls, but not yet the one for its state.
void a_state_that_is_refused()
{
    View v;
    if (!v.open()) return;
    v.settle();
    v.backend.state_code = LOGOS_ERR_NOT_READY;
    v.runtime.end(1);
    v.settle();
    CHECK_TEXT(v.text("log"), "ready gone ");
    v.pass(30'000);
    CHECK_TEXT(v.text("log"), "ready gone stopped:NOT_READY ");
    CHECK(v.backend.count("2:get_view_state") == 5);  // 0, 1, 3, 7 and 15 s after the end
    CHECK(v.runtime.establishes == 2);
    v.backend.state_code = LOGOS_OK;
    v.pass(5'000);
    CHECK_TEXT(v.text("log"), "ready gone stopped:NOT_READY ready ");
}

void a_grant_that_is_gone()
{
    View v;
    if (!v.open()) return;
    v.settle();
    v.runtime.establish_code = LOGOS_ERR_NOT_AUTHORISED;
    v.runtime.end(1, LOGOS_ERR_NOT_AUTHORISED);
    v.settle();
    CHECK_TEXT(v.text("log"), "ready gone stopped:NOT_AUTHORISED ");
    v.pass(60'000);
    CHECK(v.runtime.establishes == 4);  // the first one, then 0, 2 and 12 s after the end
    CHECK(v.files.view != nullptr);
    if (v.files.view == nullptr) return;
    v.files.view->setActive(false);
    v.pass(300'000);
    CHECK(v.runtime.establishes == 4);
    v.files.view->setActive(true);
    v.settle();
    CHECK(v.runtime.establishes == 5);
    v.runtime.establish_code = LOGOS_OK;
    v.pass(120'000);
    CHECK_TEXT(v.text("log"), "ready gone stopped:NOT_AUTHORISED ready ");
}

void a_close_waits_for_no_answer()
{
    for (int i = 0; i < 50; ++i) {
        View v;
        if (i % 2 == 0) {
            if (!v.open()) return;
            v.settle();
            v.runtime.hold_renew = true;
            v.pass(56'000, 56'000);  // less than a tenth is left: a renewal is due
        } else {
            v.runtime.hold_establish = true;
            if (!v.open()) return;
            if (i % 5 != 0) v.settle();
        }
        CHECK(v.close() < 2s);
        if (i % 2 == 0) CHECK(v.runtime.held == 1);
    }
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst_view_route");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);

    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    lcn::qt::sandbox::installCombinedShortcutMatcher();
    lcn::qt::sandbox::refuseViewWindows();

    QTemporaryDir lib;
    lcn::qt_host::AdapterHostConfig host;
    host.appLibDir = fs::canonical(lib.path().toStdString()).string();
    (void)lcn::qt_host::initQmlAdapterHost(host);

    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"the validity ends", the_validity_ends},
        {"the backend restarts", the_backend_restarts},
        {"a list that does not come", a_list_that_does_not_come},
        {"one subscription ends", one_subscription_ends},
        {"an event that is not granted", an_event_that_is_not_granted},
        {"no event and no state", no_event_and_no_state},
        {"a transfer between two chunks", a_transfer_between_two_chunks},
        {"a state that is refused", a_state_that_is_refused},
        {"a grant that is gone", a_grant_that_is_gone},
        {"a close waits for no answer", a_close_waits_for_no_answer},
    };
    for (const auto& t : tests) {
        g_test = t.name;
        const int before = g_failures;
        t.run();
        std::printf("%s: %s\n", g_failures == before ? "ok" : "FAIL", t.name);
        std::fflush(stdout);
    }
    std::printf("%d failures\n", g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
