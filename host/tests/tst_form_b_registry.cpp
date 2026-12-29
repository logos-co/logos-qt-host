// tst_form_b_registry.cpp: comprehensive Form B multi-member surface registry & revised G1109
// test suite [G1221-G1225; Q4-C1..Q4-C6; NC-Q4-2..NC-Q4-5].

#include "EmbedderPolicy.hpp"
#include "FormBSurfaceRegistry.hpp"
#include "FormBViewBridge.hpp"
#include "MemberIdentity.hpp"
#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"

#include <lcn/form_b_host.h>
#include <lcn/stubcheck.h>
#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewKitQml.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QEvent>
#include <QEventLoop>
#include <QMenu>
#include <QPointer>
#include <QProcess>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_form_b_registry.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

void appendHead(Bytes& out, std::uint8_t major, std::uint64_t val)
{
    const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
    if (val < 24u) {
        out.push_back(static_cast<std::uint8_t>(m | val));
    } else if (val <= 0xFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 24u));
        out.push_back(static_cast<std::uint8_t>(val));
    } else {
        out.push_back(static_cast<std::uint8_t>(m | 25u));
        out.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
    }
}

void appendTstr(Bytes& out, std::string_view s)
{
    appendHead(out, 3u, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void appendUint(Bytes& out, std::uint64_t v) { appendHead(out, 0u, v); }

void appendBstr(Bytes& out, const Bytes& b)
{
    appendHead(out, 2u, b.size());
    out.insert(out.end(), b.begin(), b.end());
}

Bytes encodeConfig(std::string_view folder)
{
    Bytes val;
    appendHead(val, 5u, 1u);
    appendTstr(val, "resource_folder");
    appendTstr(val, folder);

    Bytes b;
    appendHead(b, 5u, 3u);
    appendTstr(b, "value");
    appendBstr(b, val);
    appendTstr(b, "value_revision");
    appendUint(b, 1u);
    appendTstr(b, "schema_commitment");
    appendHead(b, 5u, 5u);
    appendTstr(b, "hash_suite");
    appendTstr(b, "logos.hash-suite.blake3-256");
    appendTstr(b, "schema_root");
    appendBstr(b, Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()));
    appendTstr(b, "hash_profile");
    appendTstr(b, "logos.hash-profile.2026-08.choice-index");
    appendTstr(b, "commitment_model");
    appendTstr(b, "logos.commitment-model.2026-10");
    appendTstr(b, "schema_subtree_root");
    appendBstr(
        b, Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(), lcn::qt_host::kQtViewConfigSubtreeRoot.end()));
    return b;
}

Bytes encodeViewCbor(std::string_view entry, std::string_view title)
{
    Bytes b;
    appendHead(b, 5u, 4u);
    appendTstr(b, "entry");
    appendTstr(b, entry);
    appendTstr(b, "title");
    appendTstr(b, title);
    appendTstr(b, "format");
    appendUint(b, 1u);
    appendTstr(b, "stub_format");
    appendUint(b, 1u);
    return b;
}

void writeBytes(const fs::path& p, const Bytes& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void writeText(const fs::path& p, std::string_view s)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(s.data(), static_cast<std::streamsize>(s.size()));
}

// Test member-identity controller.
lcn::qt_host::CurrentMemberInfo g_testMember{};
bool g_hasTestMember = false;

bool testMemberResolver(lcn::qt_host::CurrentMemberInfo& out)
{
    if (!g_hasTestMember) return false;
    out = g_testMember;
    return true;
}

struct ScopedTestMember {
    bool prevHas = false;
    lcn::qt_host::CurrentMemberInfo prev{};
    ScopedTestMember(std::uint64_t seq, std::string mod, std::string inst, int kind, void* slot, bool inGroup = true)
        : prevHas(g_hasTestMember), prev(g_testMember)
    {
        g_hasTestMember = true;
        g_testMember = {seq, std::move(mod), std::move(inst), kind, slot, inGroup};
    }
    ~ScopedTestMember()
    {
        g_hasTestMember = prevHas;
        g_testMember = prev;
    }
};

struct TestEmbedderState {
    const lcn_form_b_host_v1_t* host = nullptr;
    std::vector<std::uint64_t> registered;
    std::vector<std::uint64_t> withdrawn;
    std::map<std::uint64_t, QWidget*> held;
    bool keepHoldOnWithdraw = false;
    int quitCount = 0;

    lcn_form_b_embedder_callbacks_t makeCallbacks()
    {
        lcn_form_b_embedder_callbacks_t cbs{};
        cbs.size = sizeof(cbs);
        cbs.on_surface_registered = [](void* u, const lcn_form_b_surface_info_t* info) {
            auto* s = static_cast<TestEmbedderState*>(u);
            s->registered.push_back(info->surface_id);
        };
        cbs.on_surface_withdraw = [](void* u, const lcn_form_b_surface_info_t* info) {
            auto* s = static_cast<TestEmbedderState*>(u);
            s->withdrawn.push_back(info->surface_id);
            if (!s->keepHoldOnWithdraw) {
                if (auto it = s->held.find(info->surface_id); it != s->held.end()) {
                    if (it->second != nullptr) {
                        it->second->hide();
                        it->second->setParent(nullptr);
                    }
                    s->host->release_surface(s->host->host_ctx, info->surface_id);
                    s->held.erase(it);
                }
            }
        };
        cbs.on_quit_requested = [](void* u) { static_cast<TestEmbedderState*>(u)->quitCount += 1; };
        return cbs;
    }
};

}  // namespace

// Helper QObject exposed into QML for G1109 try/catch and processEvents() tests.
class DestroyTriggerHelper final : public QObject {
    Q_OBJECT
public:
    std::function<void()> onTrigger;
    int jsAfterDestroy = 0;

    Q_INVOKABLE void triggerDestroy()
    {
        if (onTrigger) onTrigger();
    }

    Q_INVOKABLE void markJsAfterDestroy() { ++jsAfterDestroy; }
};

namespace {

int runChildProcessEventsTest(int argc, char** argv)
{
    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst-form-b-child");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
#if defined(__linux__)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#endif

    QApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    if (!lcn::qt::sandbox::installCombinedShortcutMatcher()) return 2;
    lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
    lcn::qt::sandbox::refuseViewWindows();
    lcn::qt_host::setCurrentMemberResolver(&testMemberResolver);

    lcn::qt_host::AdapterHostConfig cfg{};
    lcn::qt_host::initQmlAdapterHost(cfg);

    lcn::qt_host::EmbedderPolicy pol;
    pol.configuredModule = "shell_ui";
    lcn::qt_host::FormBSurfaceRegistry registry(nullptr, pol);
    lcn::qt_host::registerAdapterFormBSurfaceSink(&registry);

#if defined(_WIN32)
    const fs::path tmpBase = fs::temp_directory_path() / ("lcn_fb_child_" + std::to_string(::_getpid()));
    {
        std::error_code rmEc;
        fs::remove_all(tmpBase, rmEc);
        fs::create_directories(tmpBase);
    }
    const fs::path tmpRoot = fs::canonical(tmpBase);
#else
    char tmpl[] = "/tmp/lcn_fb_child_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    if (!rawTmp) return 3;
    const fs::path tmpRoot = fs::canonical(rawTmp);
#endif
    const fs::path viewDir = tmpRoot / "pe_view";
    writeBytes(viewDir / "view.cbor", encodeViewCbor("Main.qml", "PE View"));
    writeText(viewDir / "Main.qml",
        "import QtQuick\n"
        "Item {\n"
        "  width: 100; height: 100\n"
        "  signal fire()\n"
        "  onFire: {\n"
        "    helper.triggerDestroy()\n"
        "    helper.markJsAfterDestroy()\n"
        "  }\n"
        "}\n");

    DestroyTriggerHelper helper;
    lcn::qt_host::registerAdapterEngineSetup(
        [](void* u, const char*, void* eng) {
            static_cast<QQmlEngine*>(eng)->rootContext()->setContextProperty(
                QStringLiteral("helper"), static_cast<DestroyTriggerHelper*>(u));
        },
        &helper);

    const Bytes cfgBytes = encodeConfig(viewDir.string());
    logos_module_init_input_t in{};
    in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    in.struct_size = sizeof(in);
    in.configuration_cbor = cfgBytes.data();
    in.configuration_cbor_len = cfgBytes.size();

    int slotView = 0;
    logos_module_context_t* viewCtx = nullptr;
    {
        ScopedTestMember m(10, "pe_view", "pe_1", LCN_SC_STUB, &slotView);
        const auto res = lcn::qt_host::qmlAdapterInitImpl(&in, &viewCtx, "pe_view");
        if (res.code != LOGOS_OK || viewCtx == nullptr) return 4;
    }

    const std::uint64_t sid = registry.surfaceIdForKey({10, "pe_view", "pe_1"});
    QPointer<QQmlEngine> engPtr(registry.surfaceEngineForTesting(sid));
    if (!engPtr) return 5;

    // Schedule destroy from a queued timer pumped by `QCoreApplication::processEvents()` while the
    // QML `onFire` signal handler is STILL on the C++ stack at `loopLevel() == 1` [NC-Q4-4]!
    bool deferredDuringProcessEvents = false;
    int loopLevelAtDestroy = -1;
    helper.onTrigger = [&]() {
        QTimer::singleShot(0, &app, [&]() {
            loopLevelAtDestroy = QThread::currentThread()->loopLevel();
            lcn::qt_host::qmlAdapterDestroyImpl(viewCtx, "pe_view");
            viewCtx = nullptr;
            // Must have been DEFERRED (not deleted immediately!) because JS frame is on stack!
            deferredDuringProcessEvents = (registry.pendingDeferredDeletionCount() == 1u && !engPtr.isNull());
        });
        QCoreApplication::processEvents();
    };

    QEventLoop loop;
    QTimer::singleShot(0, &loop, [&]() {
        // Trigger `fire()` inside `loop.exec()` so `loopLevel() == 1`.
        QQuickWidget* qw = nullptr;
        // Acquire temporarily through internal engine? No, invoke via registered embedder!
        int slotEmb = 0;
        TestEmbedderState emb{}; emb.host = registry.table();
        auto cbs = emb.makeCallbacks();
        {
            ScopedTestMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
            (void)registry.registerEmbedder(&cbs, &emb);
        }
        qw = qobject_cast<QQuickWidget*>(registry.acquireSurface(sid));
        emb.held[sid] = qw;
        if (qw != nullptr && qw->rootObject() != nullptr) {
            QMetaObject::invokeMethod(qw->rootObject(), "fire", Qt::DirectConnection);
        }
        loop.quit();
    });
    loop.exec();

    // Now JS frame has unwound! Wait for the 25 ms deferred deletion timer to finish cleanly.
    const bool drained = QTest::qWaitFor(
        [&]() { return engPtr.isNull() && registry.pendingDeferredDeletionCount() == 0u; }, 2000);

    lcn::qt_host::registerAdapterFormBSurfaceSink(nullptr);
    lcn::qt_host::resetQmlAdapterHostForTesting();
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    if (loopLevelAtDestroy != 1) {
        std::fprintf(stderr, "child: expected loopLevel==1, got %d\n", loopLevelAtDestroy);
        return 6;
    }
    if (!deferredDuringProcessEvents) {
        std::fprintf(stderr, "child: destroy was NOT deferred during processEvents() at loopLevel==1\n");
        return 7;
    }
    if (!drained) {
        std::fprintf(stderr, "child: deferred deletion did not complete after JS unwound\n");
        return 8;
    }
    if (helper.jsAfterDestroy != 0) {
        std::fprintf(stderr, "child: JS executed after setInterrupted(true): %d\n", helper.jsAfterDestroy);
        return 9;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--child-process-events") == 0) {
            return runChildProcessEventsTest(argc, argv);
        }
    }

    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst-form-b-registry");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
#if defined(__linux__)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#endif

    QApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::view_kit::initResources();
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();

    lcn::qt_host::setCurrentMemberResolver(&testMemberResolver);
    lcn::qt_host::AdapterHostConfig cfg{};
    lcn::qt_host::initQmlAdapterHost(cfg);

#if defined(_WIN32)
    const fs::path tmpBase = fs::temp_directory_path() / ("lcn_fb_reg_" + std::to_string(::_getpid()));
    {
        std::error_code rmEc;
        fs::remove_all(tmpBase, rmEc);
        fs::create_directories(tmpBase);
    }
    const fs::path tmpRoot = fs::canonical(tmpBase);
#else
    char tmpl[] = "/tmp/lcn_fb_reg_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path tmpRoot = fs::canonical(rawTmp);
#endif

    const fs::path viewADir = tmpRoot / "view_a";
    writeBytes(viewADir / "view.cbor", encodeViewCbor("Main.qml", "View A"));
    writeText(viewADir / "Main.qml",
        "import QtQuick\n"
        "import QtQuick.Controls\n"
        "import Logos.View 1.0 as LogosView\n"
        "Item {\n"
        "  width: 200; height: 200\n"
        "  readonly property Item overlay: Overlay.overlay\n"
        "  property bool hovered: hover.hovered\n"
        "  HoverHandler { id: hover }\n"
        "  property bool bridgeActive: _lcnViewHost.active\n"
        "  property string bridgeDensity: _lcnViewHost.density\n"
        "  property bool hostActive: LogosView.Host.active\n"
        "  property string hostDensity: LogosView.Host.density\n"
        "  property bool hasParentOutside: parent !== null && parent.objectName === 'embedderRoot'\n"
        "}\n");

    const Bytes cfgA = encodeConfig(viewADir.string());
    logos_module_init_input_t inA{};
    inA.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    inA.struct_size = sizeof(inA);
    inA.configuration_cbor = cfgA.data();
    inA.configuration_cbor_len = cfgA.size();

    // 1. [Q4-C6] Direct fail-closed test: `qmlAdapterInitImpl` MUST refuse when
    //    `isQmlAdapterShortcutMatcherReady() == false`!
    {
        CHECK(!lcn::qt_host::isQmlAdapterShortcutMatcherReady());
        logos_module_context_t* blockedCtx = nullptr;
        const auto res = lcn::qt_host::qmlAdapterInitImpl(&inA, &blockedCtx, "view_a");
        CHECK(res.code == LOGOS_ERR_MODULE);
        CHECK(blockedCtx == nullptr);
        CHECK(res.message != nullptr && std::strstr(res.message, "shortcut matcher") != nullptr);
    }

    CHECK(lcn::qt::sandbox::installCombinedShortcutMatcher());
    lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
    lcn::qt::sandbox::refuseViewWindows();

    std::atomic<bool> workerDone{false};
    lcn::qt_host::EmbedderPolicy pol;
    pol.configuredModule = "shell_ui";
    lcn::qt_host::FormBSurfaceRegistry registry(nullptr, pol, &workerDone);
    registry.publishGlobalTable();
    CHECK(lcn_form_b_host_v1() == registry.table());
    CHECK(lcn::qt_host::registerAdapterFormBSurfaceSink(&registry) == 0);

    TestEmbedderState emb{}; emb.host = registry.table();
    auto cbs = emb.makeCallbacks();

    // 2. [G1222, Q4-C1, NC-Q4-2] Embedder-role authorization checks:
    int slotEmb = 0, slotOtherNative = 0, slotStub = 0;
    // (a) Outside member scope -> refused (-1)
    CHECK(registry.table()->register_embedder(registry.table()->host_ctx, &cbs, &emb) == -1);
    // (b) LCN_SC_STUB even with matching name -> refused (-1)
    {
        ScopedTestMember m(2, "shell_ui", "stub_1", LCN_SC_STUB, &slotStub);
        CHECK(registry.table()->register_embedder(registry.table()->host_ctx, &cbs, &emb) == -1);
    }
    // (c) Non-embedder LCN_SC_TRUSTED_NATIVE -> refused (-1)
    {
        ScopedTestMember m(3, "other_native", "nat_1", LCN_SC_TRUSTED_NATIVE, &slotOtherNative);
        CHECK(registry.table()->register_embedder(registry.table()->host_ctx, &cbs, &emb) == -1);
    }
    // (d) Authorized LCN_SC_TRUSTED_NATIVE -> succeeds (0)!
    {
        ScopedTestMember m(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
        lcn_member_identity_t id{};
        id.size = sizeof(id);
        CHECK(registry.table()->get_current_member(registry.table()->host_ctx, &id) == 0);
        CHECK(id.member_seq == 1u && std::strcmp(id.module_name, "shell_ui") == 0 && id.is_trusted_native == 1);
        CHECK(registry.table()->register_embedder(registry.table()->host_ctx, &cbs, &emb) == 0);
    }
    // (e) Another live member attempting to unregister the embedder -> refused (-1) [Q4-C1]!
    {
        ScopedTestMember m(2, "view_a", "va_1", LCN_SC_STUB, &slotStub);
        CHECK(registry.table()->register_embedder(registry.table()->host_ctx, nullptr, nullptr) == -1);
    }
    CHECK(registry.isEmbedderActive());

    // 3. Multi-member registration: View A + 2 concurrent instances of `notes_view` + duplicate
    //    same-instance refusal + group-mode stub/name verification [G1221].
    const fs::path notesDir = tmpRoot / "notes_view";
    writeBytes(notesDir / "view.cbor", encodeViewCbor("Main.qml", "Notes"));
    writeText(notesDir / "Main.qml", "import QtQuick\nItem { width: 120; height: 120 }\n");
    const Bytes cfgNotes = encodeConfig(notesDir.string());
    logos_module_init_input_t inNotes = inA;
    inNotes.configuration_cbor = cfgNotes.data();
    inNotes.configuration_cbor_len = cfgNotes.size();

    int slotA = 0, slotN1 = 0, slotN2 = 0;
    logos_module_context_t* ctxA = nullptr;
    logos_module_context_t* ctxN1 = nullptr;
    logos_module_context_t* ctxN2 = nullptr;

    // Group-mode mismatched module name or trusted-native calling qmlAdapterInitImpl -> refused!
    {
        ScopedTestMember badName(11, "other_mod", "x1", LCN_SC_STUB, &slotA);
        logos_module_context_t* tmpCtx = nullptr;
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inA, &tmpCtx, "view_a").code == LOGOS_ERR_MODULE);
    }
    {
        ScopedTestMember badKind(12, "view_a", "x2", LCN_SC_TRUSTED_NATIVE, &slotA);
        logos_module_context_t* tmpCtx = nullptr;
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inA, &tmpCtx, "view_a").code == LOGOS_ERR_MODULE);
    }

    {
        ScopedTestMember m(20, "view_a", "va_1", LCN_SC_STUB, &slotA);
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inA, &ctxA, "view_a").code == LOGOS_OK);
    }
    {
        ScopedTestMember m(21, "notes_view", "notes_1", LCN_SC_STUB, &slotN1);
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inNotes, &ctxN1, "notes_view").code == LOGOS_OK);
        // Duplicate same instance (seq 21, notes_view, notes_1) MUST fail!
        logos_module_context_t* dupCtx = nullptr;
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inNotes, &dupCtx, "notes_view").code == LOGOS_ERR_MODULE);
    }
    {
        // Second concurrent instance of SAME module `notes_view` (seq 22, notes_2) MUST succeed!
        ScopedTestMember m(22, "notes_view", "notes_2", LCN_SC_STUB, &slotN2);
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&inNotes, &ctxN2, "notes_view").code == LOGOS_OK);
    }
    CHECK(registry.activeSurfaceCount() == 3u);
    CHECK(emb.registered.size() == 3u);

    const std::uint64_t sidA = registry.surfaceIdForKey({20, "view_a", "va_1"});
    const std::uint64_t sidN1 = registry.surfaceIdForKey({21, "notes_view", "notes_1"});
    const std::uint64_t sidN2 = registry.surfaceIdForKey({22, "notes_view", "notes_2"});
    CHECK(sidA != 0 && sidN1 != 0 && sidN2 != 0 && sidA != sidN1 && sidN1 != sidN2);

    // Mount all 3 into an embedder QWidget window and verify drop/scene isolation + active/density
    // propagation to BOTH `_lcnViewHost` and `Logos.View 1.0` `Host`!
    QWidget embWin;
    embWin.setObjectName(QStringLiteral("embedderRoot"));
    auto* layout = new QVBoxLayout(&embWin);
    auto* wA = qobject_cast<QQuickWidget*>(registry.acquireSurface(sidA));
    auto* wN1 = qobject_cast<QQuickWidget*>(registry.acquireSurface(sidN1));
    auto* wN2 = qobject_cast<QQuickWidget*>(registry.acquireSurface(sidN2));
    CHECK(wA != nullptr && wN1 != nullptr && wN2 != nullptr);
    CHECK(wA != wN1 && wN1 != wN2);
    CHECK(!wA->acceptDrops() && !wN1->acceptDrops() && !wN2->acceptDrops());
    emb.held[sidA] = wA;
    emb.held[sidN1] = wN1;
    emb.held[sidN2] = wN2;
    layout->addWidget(wA);
    layout->addWidget(wN1);
    layout->addWidget(wN2);
    CHECK(!wA->rootObject()->property("hasParentOutside").toBool());

    CHECK(registry.table()->set_surface_active(registry.table()->host_ctx, sidA, 1) == 0);
    CHECK(registry.table()->set_density(registry.table()->host_ctx, "compact") == 0);
    CHECK(wA->rootObject()->property("bridgeActive").toBool());
    CHECK(wA->rootObject()->property("bridgeDensity").toString() == QStringLiteral("compact"));
    CHECK(wA->rootObject()->property("hostActive").toBool());
    CHECK(wA->rootObject()->property("hostDensity").toString() == QStringLiteral("compact"));

    // Popups are placed in the window's overlay. Here QQuickWidget gives it the view's size, at the start and after a
    // resize; in form A WaylandViewSurface has to (tst_form_a_e2e, formAPopupsFillAndStayInTheSurface).
    for (const QSize size : {QSize(500, 700), QSize(800, 900), QSize(400, 600)}) {
        embWin.resize(size);
        embWin.show();
        QCoreApplication::processEvents();
        const auto* overlay = wA->rootObject()->property("overlay").value<QQuickItem*>();
        CHECK(overlay != nullptr && wA->width() > 300);
        CHECK(overlay != nullptr && overlay->size() == QSizeF(wA->size()) && overlay->position() == QPointF());
    }
    // Hover ends as the pointer leaves: QQuickWidget hands that on. In form A FormACompositor and WaylandViewSurface have
    // to (tst_form_a_e2e, formAHoverEndsAsThePointerLeaves).
    QTest::mouseMove(wA, QPoint(150, 150));
    QCoreApplication::processEvents();
    CHECK(wA->rootObject()->property("hovered").toBool());
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(wA, &leave);
    CHECK(!wA->rootObject()->property("hovered").toBool());
    embWin.hide();

    // [Q4-C5] Verify queued completion signal parity on FormBViewBridge: `requestPickFile` MUST
    // return `seq` BEFORE `pickFailed` fires (never synchronously inside `requestPickFile`)!
    {
        auto* bridgeA = registry.surfaceBridgeForTesting(sidA);
        CHECK(bridgeA != nullptr);
        quint64 receivedSeq = 0;
        bool firedSync = false;
        QObject::connect(bridgeA, &lcn::qt_host::FormBViewBridge::pickFailed, &app,
            [&](quint64 seq, const QString&, const QString&) { receivedSeq = seq; });
        const quint64 seq = bridgeA->requestPickFile(QStringLiteral("Open"), {});
        CHECK(seq > 0u);
        firedSync = (receivedSeq != 0u);
        CHECK(!firedSync);  // MUST NOT have fired synchronously before `seq` returned!
        QCoreApplication::processEvents();
        CHECK(receivedSeq == seq);
    }

    // 4. [Q4-C3] `on_quit_requested` intercepts `QEvent::Quit` while `!workerDone` without setting
    //    `quitNow` on `QApplication` (the `workerDone == true` passthrough check runs at the end of
    //    `main()` after all `QEventLoop` tests complete).
    {
        QEvent quitEv(QEvent::Quit);
        QCoreApplication::sendEvent(&app, &quitEv);
        CHECK(!quitEv.isAccepted());
        CHECK(emb.quitCount == 1);
    }

    // 5. Normal synchronous G1109 withdraw [Q4-C2]: original `QQmlEngine` destroyed BEFORE
    //    `qmlAdapterDestroyImpl` returns, with zero double-free!
    {
        QPointer<QQmlEngine> engA(registry.surfaceEngineForTesting(sidA));
        QPointer<QQuickWidget> wAPtr(wA);
        CHECK(!engA.isNull() && !wAPtr.isNull());
        lcn::qt_host::qmlAdapterDestroyImpl(ctxA, "view_a");
        ctxA = nullptr;
        CHECK(engA.isNull());
        CHECK(wAPtr.isNull());
        CHECK(registry.activeSurfaceCount() == 2u);
    }

    // 6. Faulty embedder `keep_hold` [G1109, Q4-C2, NC-Q4-5]:
    //    Embedder ignores `on_surface_withdraw`, keeping holdCount == 1.
    //    Original engine MUST be destroyed (`QPointer<QQmlEngine> == nullptr`), while empty
    //    `QQuickWidget` stays alive & safe to inspect under ASan (NEVER calling `w->engine()`!),
    //    then gets deleted when `release_surface` finally runs!
    {
        emb.keepHoldOnWithdraw = true;
        QPointer<QQmlEngine> engN1(registry.surfaceEngineForTesting(sidN1));
        QPointer<QQuickWidget> wN1Ptr(wN1);
        lcn::qt_host::qmlAdapterDestroyImpl(ctxN1, "notes_view");
        ctxN1 = nullptr;
        emb.keepHoldOnWithdraw = false;

        CHECK(registry.keptEmptyWidgetCount() == 1u);
        CHECK(engN1.isNull());          // Original engine destroyed [Q4-C2]!
        CHECK(!wN1Ptr.isNull());        // Empty widget kept alive for UAF containment [NC-Q4-5]!
        CHECK(!wN1Ptr->isVisible());
        CHECK(wN1Ptr->parentWidget() == nullptr);
        CHECK(wN1Ptr->rootObject() == nullptr);

        // Now faulty embedder finally releases its hold -> empty widget deleted cleanly!
        CHECK(registry.table()->release_surface(registry.table()->host_ctx, sidN1) == 0);
        emb.held.erase(sidN1);
        CHECK(wN1Ptr.isNull());
        CHECK(registry.keptEmptyWidgetCount() == 0u);
    }

    // 7. G1109 `try/catch` + `setInterrupted(true)` [NC-Q4-3]: zero JS runs after destroy!
    {
        const fs::path tcDir = tmpRoot / "tc_view";
        writeBytes(tcDir / "view.cbor", encodeViewCbor("Main.qml", "TryCatch"));
        writeText(tcDir / "Main.qml",
            "import QtQuick\n"
            "Item {\n"
            "  width: 100; height: 100\n"
            "  Component.onDestruction: tcHelper.markJsAfterDestroy()\n"
            "  function go() {\n"
            "    try {\n"
            "      tcHelper.triggerDestroy()\n"
            "      tcHelper.markJsAfterDestroy()\n"
            "    } catch (e) {\n"
            "      tcHelper.markJsAfterDestroy()\n"
            "    }\n"
            "  }\n"
            "}\n");

        DestroyTriggerHelper tcHelper;
        CHECK(lcn::qt_host::registerAdapterEngineSetup(
                  [](void* u, const char*, void* eng) {
                      static_cast<QQmlEngine*>(eng)->rootContext()->setContextProperty(
                          QStringLiteral("tcHelper"), static_cast<DestroyTriggerHelper*>(u));
                  },
                  &tcHelper)
            == 0);

        const Bytes cfgTc = encodeConfig(tcDir.string());
        logos_module_init_input_t inTc = inA;
        inTc.configuration_cbor = cfgTc.data();
        inTc.configuration_cbor_len = cfgTc.size();

        int slotTc = 0;
        logos_module_context_t* ctxTc = nullptr;
        {
            ScopedTestMember m(30, "tc_view", "tc_1", LCN_SC_STUB, &slotTc);
            CHECK(lcn::qt_host::qmlAdapterInitImpl(&inTc, &ctxTc, "tc_view").code == LOGOS_OK);
        }
        const std::uint64_t sidTc = registry.surfaceIdForKey({30, "tc_view", "tc_1"});
        auto* wTc = qobject_cast<QQuickWidget*>(registry.acquireSurface(sidTc));
        emb.held[sidTc] = wTc;
        QPointer<QQmlEngine> engTc(registry.surfaceEngineForTesting(sidTc));
        tcHelper.onTrigger = [&]() {
            lcn::qt_host::qmlAdapterDestroyImpl(ctxTc, "tc_view");
            ctxTc = nullptr;
        };
        QMetaObject::invokeMethod(wTc->rootObject(), "go", Qt::DirectConnection);
        CHECK(tcHelper.jsAfterDestroy == 0);
        CHECK(QTest::qWaitFor([&]() { return engTc.isNull() && registry.pendingDeferredDeletionCount() == 0u; }, 2000));
        CHECK(lcn::qt_host::registerAdapterEngineSetup(nullptr, nullptr) == 0);
    }

    // 8. G1109 nested `QMenu::exec()` deferral: menu closes automatically, deletion defers while
    //    `loopLevel > 1`, and completes via 25 ms timer once `exec()` returns!
    {
        const fs::path menuDir = tmpRoot / "menu_view";
        writeBytes(menuDir / "view.cbor", encodeViewCbor("Main.qml", "MenuView"));
        writeText(menuDir / "Main.qml", "import QtQuick\nItem { width: 100; height: 100 }\n");
        const Bytes cfgMenu = encodeConfig(menuDir.string());
        logos_module_init_input_t inMenu = inA;
        inMenu.configuration_cbor = cfgMenu.data();
        inMenu.configuration_cbor_len = cfgMenu.size();

        int slotMenu = 0;
        logos_module_context_t* ctxMenu = nullptr;
        {
            ScopedTestMember m(31, "menu_view", "m_1", LCN_SC_STUB, &slotMenu);
            CHECK(lcn::qt_host::qmlAdapterInitImpl(&inMenu, &ctxMenu, "menu_view").code == LOGOS_OK);
        }
        const std::uint64_t sidMenu = registry.surfaceIdForKey({31, "menu_view", "m_1"});
        auto* wMenu = qobject_cast<QQuickWidget*>(registry.acquireSurface(sidMenu));
        emb.held[sidMenu] = wMenu;
        QPointer<QQmlEngine> engMenu(registry.surfaceEngineForTesting(sidMenu));

        auto* menu = new QMenu(wMenu);
        menu->addAction(QStringLiteral("Item"));
        bool wasDeferredInMenu = false;
        int loopLevelInMenu = 0;
        QObject::connect(menu, &QMenu::aboutToShow, &app, [&]() {
            QTimer::singleShot(10, &app, [&]() {
                loopLevelInMenu = QThread::currentThread()->loopLevel();
                lcn::qt_host::qmlAdapterDestroyImpl(ctxMenu, "menu_view");
                ctxMenu = nullptr;
                wasDeferredInMenu = (registry.pendingDeferredDeletionCount() >= 1u && !engMenu.isNull());
            });
        });
        // Run inside outer loop so menu->exec() is at loopLevel == 2!
        QEventLoop outer;
        QTimer::singleShot(0, &outer, [&]() {
            (void)menu->exec();
            outer.quit();
        });
        outer.exec();
        CHECK(loopLevelInMenu >= 2);
        CHECK(wasDeferredInMenu);
        CHECK(QTest::qWaitFor([&]() { return engMenu.isNull() && registry.pendingDeferredDeletionCount() == 0u; }, 2000));
    }

    // 9. [NC-Q4-4] G1109 `processEvents()` at `loopLevel == 1` with JS frame on stack (child process!).
    {
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child-process-events")});
        CHECK(child.waitForFinished(15000));
        if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
            std::fprintf(stderr, "child --child-process-events failed (status=%d code=%d):\n%s\n",
                int(child.exitStatus()), child.exitCode(), child.readAllStandardError().constData());
        }
        CHECK(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0);
    }

    // 10. G1109 embedder stop while modal QDialog is open in `exec()` -> dialog closes, embedder
    //     window hides immediately & defers deletion, surviving view (`notes_2`) stays alive & headless!
    {
        auto* dynEmbWin = new QWidget();
        QPointer<QWidget> dynWinPtr(dynEmbWin);
        auto* promptDlg = new QDialog(dynEmbWin);
        bool embDeferred = false;

        QTimer::singleShot(30, &app, [&]() {
            ScopedTestMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
            registry.table()->teardown_embedder(registry.table()->host_ctx, dynEmbWin, nullptr);
            embDeferred = (registry.pendingDeferredDeletionCount() >= 1u && !dynWinPtr.isNull());
        });
        QEventLoop outer;
        QTimer::singleShot(0, &outer, [&]() {
            (void)promptDlg->exec();
            outer.quit();
        });
        outer.exec();
        CHECK(embDeferred);
        CHECK(!registry.isEmbedderActive());
        CHECK(registry.activeSurfaceCount() == 1u);  // `notes_2` survived headless!
        CHECK(QTest::qWaitFor([&]() { return dynWinPtr.isNull() && registry.pendingDeferredDeletionCount() == 0u; }, 2000));
    }

    // 11. Embedder joins AFTER a view (`notes_2`) is already initialized -> synchronous replay!
    {
        emb.registered.clear();
        emb.held.clear();
        ScopedTestMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
        CHECK(registry.table()->register_embedder(registry.table()->host_ctx, &cbs, &emb) == 0);
        CHECK(emb.registered.size() == 1u && emb.registered[0] == sidN2);
    }

    // 11b. [Q4-R1] GUI-thread enforcement & sibling-member caller isolation on ALL
    //      `lcn_form_b_host_v1_t` entry points (including fd ownership close on refusal!).
    {
#if defined(_WIN32)
        auto isFdClosed = [](int fd) -> bool { return ::_get_osfhandle(fd) == -1; };
        auto makeDupFd = []() -> int { return ::_open("NUL", _O_RDONLY | _O_BINARY | _O_NOINHERIT); };
#else
        auto isFdClosed = [](int fd) -> bool { return ::fcntl(fd, F_GETFD) == -1 && errno == EBADF; };
        auto makeDupFd = []() -> int { return ::open("/dev/null", O_RDONLY | O_CLOEXEC); };
#endif

        // Acquire a legitimate hold first so `release_surface` would succeed for the real embedder.
        QWidget* legitW = nullptr;
        {
            ScopedTestMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
            legitW = static_cast<QWidget*>(registry.table()->acquire_surface(registry.table()->host_ctx, sidN2));
            CHECK(legitW != nullptr);
        }

        // (a) Sibling member on the GUI thread MUST be refused on all 7 surface/file methods
        //     and any passed fd MUST still be closed!
        {
            int slotOther = 99;
            ScopedTestMember sib(99, "other_native", "other_1", LCN_SC_TRUSTED_NATIVE, &slotOther);
            CHECK(registry.table()->acquire_surface(registry.table()->host_ctx, sidN2) == nullptr);
            CHECK(registry.table()->release_surface(registry.table()->host_ctx, sidN2) == -1);
            CHECK(registry.table()->set_surface_active(registry.table()->host_ctx, sidN2, 1) == -1);
            CHECK(registry.table()->set_density(registry.table()->host_ctx, "hijack") == -1);

            const int pickFd = makeDupFd();
            CHECK(pickFd >= 0);
            CHECK(registry.table()->reply_file_pick(
                      registry.table()->host_ctx, sidN2, 1, 1, 1, "a.txt", 1, pickFd, nullptr, nullptr)
                == -1);
            CHECK(isFdClosed(pickFd));

            const int saveFd = makeDupFd();
            CHECK(saveFd >= 0);
            CHECK(registry.table()->reply_file_save_start(
                      registry.table()->host_ctx, sidN2, 2, 1, 2, "b.txt", 10, saveFd, nullptr, nullptr)
                == -1);
            CHECK(isFdClosed(saveFd));

            CHECK(registry.table()->reply_file_save_commit(
                      registry.table()->host_ctx, sidN2, 3, 2, 1, nullptr, nullptr)
                == -1);
        }

        // (b) Off-GUI-thread calls MUST fail closed (even with no member scope or matching slot)
        //     and MUST still close passed fds!
        {
            std::atomic<bool> bgAllRefused{true};
            std::thread bg([&]() {
                lcn_member_identity_t id{};
                id.size = sizeof(id);
                if (registry.table()->get_current_member(registry.table()->host_ctx, &id) != -1) bgAllRefused = false;
                if (registry.table()->register_embedder(registry.table()->host_ctx, nullptr, nullptr) != -1) {
                    bgAllRefused = false;
                }
                if (registry.table()->acquire_surface(registry.table()->host_ctx, sidN2) != nullptr) {
                    bgAllRefused = false;
                }
                if (registry.table()->release_surface(registry.table()->host_ctx, sidN2) != -1) bgAllRefused = false;
                if (registry.table()->set_surface_active(registry.table()->host_ctx, sidN2, 1) != -1) {
                    bgAllRefused = false;
                }
                if (registry.table()->set_density(registry.table()->host_ctx, "bg") != -1) bgAllRefused = false;

                const int bgPickFd = makeDupFd();
                if (bgPickFd < 0
                    || registry.table()->reply_file_pick(
                           registry.table()->host_ctx, sidN2, 4, 1, 1, "c.txt", 1, bgPickFd, nullptr, nullptr)
                        != -1
                    || !isFdClosed(bgPickFd)) {
                    bgAllRefused = false;
                }
                const int bgSaveFd = makeDupFd();
                if (bgSaveFd < 0
                    || registry.table()->reply_file_save_start(
                           registry.table()->host_ctx, sidN2, 5, 1, 5, "d.txt", 10, bgSaveFd, nullptr, nullptr)
                        != -1
                    || !isFdClosed(bgSaveFd)) {
                    bgAllRefused = false;
                }
                if (registry.table()->reply_file_save_commit(
                        registry.table()->host_ctx, sidN2, 6, 5, 1, nullptr, nullptr)
                    != -1) {
                    bgAllRefused = false;
                }
                // `teardown_embedder` off GUI thread must be a safe no-op!
                registry.table()->teardown_embedder(registry.table()->host_ctx, nullptr, nullptr);
            });
            bg.join();
            CHECK(bgAllRefused.load());
            CHECK(registry.isEmbedderActive());
        }

        // Release the legitimate hold cleanly so carrier-loss test below starts at holdCount == 0.
        {
            ScopedTestMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
            CHECK(registry.table()->release_surface(registry.table()->host_ctx, sidN2) == 0);
        }
    }

    // 12. [Q4-C3] Carrier-loss cleanup (`qmlAdapterOnMemberRemoved`) frees abandoned ViewContext
    //     and allows memberSeq 22 to be re-initialized cleanly!
    {
        QPointer<QQmlEngine> engN2(registry.surfaceEngineForTesting(sidN2));
        CHECK(!engN2.isNull());
        lcn::qt_host::qmlAdapterOnMemberRemoved(22);
        ctxN2 = nullptr;  // Owned & freed by qmlAdapterOnMemberRemoved
        CHECK(engN2.isNull());
        CHECK(registry.activeSurfaceCount() == 0u);
    }

    // 13. [Q4-C3] Once `workerDone == true`, `QEvent::Quit` is NOT intercepted by `on_quit_requested`.
    {
        workerDone.store(true, std::memory_order_release);
        const int beforeQuit = emb.quitCount;
        QEvent quitEv2(QEvent::Quit);
        QCoreApplication::sendEvent(&app, &quitEv2);
        CHECK(emb.quitCount == beforeQuit);
    }

    registry.unpublishGlobalTable();
    lcn::qt_host::registerAdapterFormBSurfaceSink(nullptr);
    lcn::qt_host::resetQmlAdapterHostForTesting();
    lcn::qt_host::setCurrentMemberResolver(nullptr);

    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_form_b_registry: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_form_b_registry: all checks passed\n");
    return 0;
}

#include "tst_form_b_registry.moc"
