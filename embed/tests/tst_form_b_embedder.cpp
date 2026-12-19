// tst_form_b_embedder.cpp: cross-platform (Linux + macOS) tests for `LcnQt::embed`'s
// `FormBEmbedder`, RAII `FormBSurfaceHandle`, and §8 file pick/save fd ownership transfer
// [G1226, Q4-C5]. Links ONLY `LcnQt::embed` (`LcnQt::guard_headers` — ZERO static guard!).

#include "lcn/qt/embed/FormBEmbedder.hpp"

#include <QApplication>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include <cerrno>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

using lcn::qt::embed::FileDialogDoneFn;
using lcn::qt::embed::FileDialogResult;
using lcn::qt::embed::FormAFileServiceOptions;
using lcn::qt::embed::FormBEmbedder;
using lcn::qt::embed::FormBEmbedderOptions;
using lcn::qt::embed::FormBSurfaceHandle;
using lcn::qt::embed::FormBSurfaceMetadata;
using lcn::qt::embed::IFormAFileDialogProvider;
using lcn::qt_host::ScopedFd;

class MockDialogProvider final : public IFormAFileDialogProvider {
public:
    QString nextPickPath;
    QString nextSavePath;
    QString lastModule;
    QString lastInstance;
    int cancelCount = 0;

    void startPickDialog(const QString& moduleName, const QString& instanceId, const QString& /*title*/,
        const std::vector<lcn::qt_host::FileFilter>& /*filters*/, FileDialogDoneFn onDone) override
    {
        lastModule = moduleName;
        lastInstance = instanceId;
        FileDialogResult r;
        r.selectedPath = nextPickPath;
        r.cancelled = nextPickPath.isEmpty();
        if (onDone) onDone(r);
    }

    void startSaveDialog(const QString& moduleName, const QString& instanceId, const QString& /*title*/,
        const QString& /*suggestedName*/, const std::vector<lcn::qt_host::FileFilter>& /*filters*/,
        FileDialogDoneFn onDone) override
    {
        lastModule = moduleName;
        lastInstance = instanceId;
        FileDialogResult r;
        r.selectedPath = nextSavePath;
        r.cancelled = nextSavePath.isEmpty();
        if (onDone) onDone(r);
    }

    void cancelActiveDialog() override { ++cancelCount; }
};

struct MockFormBHost {
    lcn_form_b_host_v1_t table{};
    lcn_form_b_embedder_callbacks_t cbs{};
    void* user = nullptr;
    bool registered = false;

    std::map<std::uint64_t, std::unique_ptr<QWidget>> widgets;
    std::map<std::uint64_t, int> holds;
    std::uint64_t activeSurface = 0;
    std::string density;
    bool tornDown = false;
    QPointer<QWidget> tornDownWidget;

    struct PickReply {
        std::uint64_t surfaceId = 0;
        std::uint64_t seq = 0;
        bool ok = false;
        std::uint64_t pickId = 0;
        std::string name;
        std::uint64_t size = 0;
        ScopedFd fd;
        std::string errCode;
    };
    std::vector<PickReply> pickReplies;

    struct SaveStartReply {
        std::uint64_t surfaceId = 0;
        std::uint64_t seq = 0;
        bool ok = false;
        std::uint64_t saveId = 0;
        std::string name;
        std::uint64_t maxBytes = 0;
        ScopedFd pipeWr;
        std::string errCode;
    };
    std::vector<SaveStartReply> saveStartReplies;

    struct SaveCommitReply {
        std::uint64_t surfaceId = 0;
        std::uint64_t seq = 0;
        std::uint64_t saveId = 0;
        bool ok = false;
        std::string errCode;
    };
    std::vector<SaveCommitReply> saveCommitReplies;

    MockFormBHost()
    {
        table.size = sizeof(table);
        table.version = LCN_FORM_B_HOST_VERSION;
        table.host_ctx = this;
        table.get_current_member = [](void*, lcn_member_identity_t* out) -> int {
            if (out == nullptr || out->size < sizeof(*out)) return -1;
            out->member_seq = 1;
            out->module_name = "shell_ui";
            out->instance_id = "shell_1";
            out->is_trusted_native = 1;
            return 0;
        };
        table.register_embedder = [](void* ctx, const lcn_form_b_embedder_callbacks_t* c, void* u) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            if (c == nullptr) {
                h->registered = false;
                h->cbs = {};
                h->user = nullptr;
                return 0;
            }
            if (h->registered) return -1;
            h->registered = true;
            h->cbs = *c;
            h->user = u;
            return 0;
        };
        table.acquire_surface = [](void* ctx, uint64_t sid) -> void* {
            auto* h = static_cast<MockFormBHost*>(ctx);
            auto it = h->widgets.find(sid);
            if (it == h->widgets.end() || !it->second) return nullptr;
            h->holds[sid] += 1;
            return it->second.get();
        };
        table.release_surface = [](void* ctx, uint64_t sid) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            if (h->holds[sid] <= 0) return -1;
            h->holds[sid] -= 1;
            return 0;
        };
        table.set_surface_active = [](void* ctx, uint64_t sid, int active) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            h->activeSurface = active ? sid : 0;
            return 0;
        };
        table.set_density = [](void* ctx, const char* d) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            h->density = d ? d : "";
            return 0;
        };
        table.reply_file_pick = [](void* ctx, uint64_t sid, uint64_t seq, int ok, uint64_t pickId, const char* name,
                                    uint64_t fileSize, int fd, const char* errCode, const char* /*errMsg*/) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            PickReply r;
            r.surfaceId = sid;
            r.seq = seq;
            r.ok = ok != 0;
            r.pickId = pickId;
            r.name = name ? name : "";
            r.size = fileSize;
            r.fd.reset(fd);  // [Q4-C5] Takes ownership of transferred fd!
            r.errCode = errCode ? errCode : "";
            h->pickReplies.push_back(std::move(r));
            return 0;
        };
        table.reply_file_save_start
            = [](void* ctx, uint64_t sid, uint64_t seq, int ok, uint64_t saveId, const char* name, uint64_t maxBytes,
                  int pipeWrFd, const char* errCode, const char* /*errMsg*/) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            SaveStartReply r;
            r.surfaceId = sid;
            r.seq = seq;
            r.ok = ok != 0;
            r.saveId = saveId;
            r.name = name ? name : "";
            r.maxBytes = maxBytes;
            r.pipeWr.reset(pipeWrFd);  // [Q4-C5] Takes ownership of transferred pipe fd!
            r.errCode = errCode ? errCode : "";
            h->saveStartReplies.push_back(std::move(r));
            return 0;
        };
        table.reply_file_save_commit = [](void* ctx, uint64_t sid, uint64_t seq, uint64_t saveId, int ok,
                                           const char* errCode, const char* /*errMsg*/) -> int {
            auto* h = static_cast<MockFormBHost*>(ctx);
            SaveCommitReply r;
            r.surfaceId = sid;
            r.seq = seq;
            r.saveId = saveId;
            r.ok = ok != 0;
            r.errCode = errCode ? errCode : "";
            h->saveCommitReplies.push_back(std::move(r));
            return 0;
        };
        table.teardown_embedder = [](void* ctx, void* w, void* /*eng*/) {
            auto* h = static_cast<MockFormBHost*>(ctx);
            h->tornDown = true;
            h->registered = false;
            auto* qw = static_cast<QWidget*>(w);
            delete qw;
        };
    }

    void addMockView(std::uint64_t sid, const char* mod, const char* inst, const char* title)
    {
        widgets[sid] = std::make_unique<QWidget>();
        if (registered && cbs.on_surface_registered != nullptr) {
            lcn_form_b_surface_info_t info{};
            info.size = sizeof(info);
            info.surface_id = sid;
            info.member_seq = sid + 10;
            info.module_name = mod;
            info.instance_id = inst;
            info.resource_folder = "/tmp/res";
            info.entry_path = "/tmp/res/Main.qml";
            info.title = title;
            cbs.on_surface_registered(user, &info);
        }
    }

    void withdrawMockView(std::uint64_t sid, const char* mod, const char* inst)
    {
        if (registered && cbs.on_surface_withdraw != nullptr) {
            lcn_form_b_surface_info_t info{};
            info.size = sizeof(info);
            info.surface_id = sid;
            info.member_seq = sid + 10;
            info.module_name = mod;
            info.instance_id = inst;
            cbs.on_surface_withdraw(user, &info);
        }
        widgets.erase(sid);
    }
};

}  // namespace

class FormBEmbedderTest final : public QObject {
    Q_OBJECT

private slots:
    void surfaceHandleLifecycleAndWithdraw()
    {
        MockFormBHost host;
        auto provider = std::make_unique<MockDialogProvider>();

        FormBEmbedderOptions opts;
        opts.formBHost = &host.table;
        opts.interceptQuit = true;

        FormBEmbedder embedder(opts, std::move(provider));
        QVERIFY(embedder.start());
        QVERIFY(host.registered);

        QList<std::uint64_t> registeredIds;
        QObject::connect(&embedder, &FormBEmbedder::viewRegistered, this,
            [&](const FormBSurfaceMetadata& m) { registeredIds.push_back(m.surfaceId); });

        QWidget window;
        auto* layout = new QVBoxLayout(&window);

        host.addMockView(1, "notes_view", "notes_1", "Notes");
        QCOMPARE(registeredIds.size(), 1);
        QCOMPARE(registeredIds[0], std::uint64_t{1});

        FormBSurfaceHandle h1 = embedder.acquireSurface(1);
        QVERIFY(h1.isValid());
        QCOMPARE(host.holds[1], 1);
        QCOMPARE(h1.moduleName(), QStringLiteral("notes_view"));
        QCOMPARE(h1.instanceId(), QStringLiteral("notes_1"));
        layout->addWidget(h1.widget());
        QCOMPARE(h1.widget()->parentWidget(), &window);

        // Move semantics preserve hold count = 1.
        FormBSurfaceHandle h1Moved = std::move(h1);
        QVERIFY(!h1.isValid());
        QVERIFY(h1Moved.isValid());
        QCOMPARE(host.holds[1], 1);

        // Direct synchronous withdraw releases hold before returning.
        QObject::connect(&embedder, &FormBEmbedder::viewWithdrawing, this, [&](quint64 sid) {
            if (sid == 1) h1Moved.release();
        });
        host.withdrawMockView(1, "notes_view", "notes_1");
        QVERIFY(!h1Moved.isValid());
        QCOMPARE(host.holds[1], 0);

        // Quit signal forwarding.
        QSignalSpy quitSpy(&embedder, &FormBEmbedder::quitRequested);
        QVERIFY(host.cbs.on_quit_requested != nullptr);
        host.cbs.on_quit_requested(host.user);
        QCOMPARE(quitSpy.count(), 1);

        // Teardown helper deletes window cleanly.
        auto* mainWin = new QWidget();
        QPointer<QWidget> winPtr(mainWin);
        embedder.teardownWindow(mainWin, nullptr);
        QVERIFY(host.tornDown);
        QVERIFY(winPtr.isNull());
    }

    void filePickAndAtomicPipeSaveWithFdTransfer()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        const QString srcFile = tmp.filePath(QStringLiteral("secret.txt"));
        {
            QFile f(srcFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hello-form-b-fd-transfer");
        }
        const QString dstFile = tmp.filePath(QStringLiteral("saved_out.bin"));

        MockFormBHost host;
        auto provider = std::make_unique<MockDialogProvider>();
        MockDialogProvider* providerRaw = provider.get();

        FormBEmbedderOptions opts;
        opts.formBHost = &host.table;
        opts.fileServiceOptions.saveRecordsPath = tmp.filePath(QStringLiteral("save_records.txt"));
        opts.fileServiceOptions.deploymentToken = QStringLiteral("form-b-test");

        FormBEmbedder embedder(opts, std::move(provider));
        QVERIFY(embedder.start());
        host.addMockView(7, "notes_view", "notes_inst_7", "Notes 7");

        // 1. Inactive view MUST be refused with `not-active`!
        providerRaw->nextPickPath = srcFile;
        host.cbs.on_file_pick_req(host.user, 7, 100, "Open", nullptr, 0);
        QVERIFY(QTest::qWaitFor([&]() { return host.pickReplies.size() == 1; }, 2000));
        QVERIFY(!host.pickReplies[0].ok);
        QCOMPARE(host.pickReplies[0].errCode, std::string("not-active"));

        // 2. Activate view -> pick succeeds and transferred fd is STILL OPEN & READABLE [Q4-C5]!
        QVERIFY(embedder.setActiveView(7));
        QVERIFY(embedder.setDensity(QStringLiteral("compact")));
        QCOMPARE(host.density, std::string("compact"));

        host.cbs.on_file_pick_req(host.user, 7, 101, "Open Note", nullptr, 0);
        QVERIFY(QTest::qWaitFor([&]() { return host.pickReplies.size() == 2; }, 2000));
        QVERIFY(host.pickReplies[1].ok);
        QCOMPARE(providerRaw->lastModule, QStringLiteral("notes_view"));
        QCOMPARE(providerRaw->lastInstance, QStringLiteral("notes_inst_7"));
        QVERIFY(host.pickReplies[1].fd.valid());

        char readBuf[64] = "";
#if defined(_WIN32)
        const intptr_t rawReadH = ::_get_osfhandle(host.pickReplies[1].fd.get());
        QVERIFY(rawReadH != -1);
        OVERLAPPED ov{};
        DWORD nrWin = 0;
        QVERIFY(::ReadFile(reinterpret_cast<HANDLE>(rawReadH), readBuf, sizeof(readBuf) - 1, &nrWin, &ov));
        const ssize_t nr = static_cast<ssize_t>(nrWin);
#else
        const ssize_t nr = ::pread(host.pickReplies[1].fd.get(), readBuf, sizeof(readBuf) - 1, 0);
#endif
        QCOMPARE(nr, ssize_t{24});
        QCOMPARE(std::string(readBuf, 24), std::string("hello-form-b-fd-transfer"));
        host.cbs.on_file_pick_close(host.user, 7, host.pickReplies[1].pickId);

        // 3. Atomic dirFd-anchored pipe save (F_FULLFSYNC on macOS / fsync on Linux / MoveFileExW on Windows) [Q4-C5].
        providerRaw->nextSavePath = dstFile;
        host.cbs.on_file_save_req(host.user, 7, 200, "Save Export", "saved_out.bin", nullptr, 0);
        QVERIFY(QTest::qWaitFor([&]() { return host.saveStartReplies.size() == 1; }, 2000));
        QVERIFY(host.saveStartReplies[0].ok);
        QVERIFY(host.saveStartReplies[0].pipeWr.valid());

        const std::string payload = "atomic-form-b-save-payload-12345";
#if defined(_WIN32)
        const intptr_t rawWrH = ::_get_osfhandle(host.saveStartReplies[0].pipeWr.get());
        QVERIFY(rawWrH != -1);
        DWORD nwWin = 0;
        QVERIFY(::WriteFile(
            reinterpret_cast<HANDLE>(rawWrH), payload.data(), static_cast<DWORD>(payload.size()), &nwWin, nullptr));
        const ssize_t nw = static_cast<ssize_t>(nwWin);
#else
        const ssize_t nw = ::write(host.saveStartReplies[0].pipeWr.get(), payload.data(), payload.size());
#endif
        QCOMPARE(nw, static_cast<ssize_t>(payload.size()));
        host.saveStartReplies[0].pipeWr.reset();  // Close write end for EOF

        host.cbs.on_file_save_done(host.user, 7, 201, host.saveStartReplies[0].saveId, payload.size());
        QVERIFY(QTest::qWaitFor([&]() { return host.saveCommitReplies.size() == 1; }, 3000));
        QVERIFY(host.saveCommitReplies[0].ok);

        QFile saved(dstFile);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), QByteArray::fromStdString(payload));

        // 4. Size-mismatch refusal leaves target untouched.
        const QString badDst = tmp.filePath(QStringLiteral("bad_size.bin"));
        providerRaw->nextSavePath = badDst;
        host.cbs.on_file_save_req(host.user, 7, 202, "Save Bad", "bad_size.bin", nullptr, 0);
        QVERIFY(QTest::qWaitFor([&]() { return host.saveStartReplies.size() == 2; }, 2000));
        QVERIFY(host.saveStartReplies[1].ok);
#if defined(_WIN32)
        const intptr_t rawWrH2 = ::_get_osfhandle(host.saveStartReplies[1].pipeWr.get());
        QVERIFY(rawWrH2 != -1);
        DWORD nw2Win = 0;
        QVERIFY(::WriteFile(reinterpret_cast<HANDLE>(rawWrH2), "abc", 3, &nw2Win, nullptr));
        const ssize_t nw2 = static_cast<ssize_t>(nw2Win);
#else
        const ssize_t nw2 = ::write(host.saveStartReplies[1].pipeWr.get(), "abc", 3);
#endif
        QCOMPARE(nw2, ssize_t{3});
        host.saveStartReplies[1].pipeWr.reset();
        host.cbs.on_file_save_done(host.user, 7, 203, host.saveStartReplies[1].saveId, 999);
        QVERIFY(QTest::qWaitFor([&]() { return host.saveCommitReplies.size() == 2; }, 3000));
        QVERIFY(!host.saveCommitReplies[1].ok);
        QCOMPARE(host.saveCommitReplies[1].errCode, std::string("size-mismatch"));
        QVERIFY(!QFile::exists(badDst));
    }

    void staleSurfaceHandleDoesNotUnparentOrDecrementRejoinedEmbedder()
    {
        // [Q4-R2] A FormBSurfaceHandle acquired under embedder session #1 that outlives stop()
        // MUST NOT call release_surface or hide/unparent a surviving headless QWidget that has
        // since been acquired and parented by embedder session #2!
        MockFormBHost host;
        host.addMockView(42, "surviving_view", "sv_1", "Surviving View");

        FormBEmbedderOptions opts1;
        opts1.formBHost = &host.table;
        FormBEmbedder emb1(opts1, std::make_unique<MockDialogProvider>());
        QVERIFY(emb1.start());
        host.cbs.on_surface_registered(host.user, []() {
            static lcn_form_b_surface_info_t info{
                sizeof(lcn_form_b_surface_info_t), 42, 52, "surviving_view", "sv_1", "/tmp/r", "/tmp/r/Main.qml",
                "Surviving", nullptr};
            return &info;
        }());

        QWidget win1;
        FormBSurfaceHandle staleHandle = emb1.acquireSurface(42);
        QVERIFY(staleHandle.isValid());
        QCOMPARE(host.holds[42], 1);
        staleHandle.widget()->setParent(&win1);
        staleHandle.widget()->show();

        // Embedder #1 stops; host detaches widget headless & resets holds to 0 (like FormBSurfaceRegistry).
        emb1.stop();
        host.holds[42] = 0;
        host.widgets[42]->hide();
        host.widgets[42]->setParent(nullptr);
        QVERIFY(!staleHandle.isValid());

        // Embedder #2 joins, acquires the SAME surviving widget, and parents it into win2!
        FormBEmbedderOptions opts2;
        opts2.formBHost = &host.table;
        FormBEmbedder emb2(opts2, std::make_unique<MockDialogProvider>());
        QVERIFY(emb2.start());
        host.cbs.on_surface_registered(host.user, []() {
            static lcn_form_b_surface_info_t info{
                sizeof(lcn_form_b_surface_info_t), 42, 52, "surviving_view", "sv_1", "/tmp/r", "/tmp/r/Main.qml",
                "Surviving", nullptr};
            return &info;
        }());

        QWidget win2;
        FormBSurfaceHandle freshHandle = emb2.acquireSurface(42);
        QVERIFY(freshHandle.isValid());
        QCOMPARE(host.holds[42], 1);
        freshHandle.widget()->setParent(&win2);
        freshHandle.widget()->show();

        // Releasing staleHandle from session #1 MUST be a complete no-op on win2 and host.holds[42]!
        staleHandle.release();
        QCOMPARE(host.holds[42], 1);
        QCOMPARE(freshHandle.widget()->parentWidget(), &win2);
        QVERIFY(!freshHandle.widget()->isHidden());

        // Also verify standalone handle where release_surface fails (-1) does NOT unparent widget!
        {
            MockFormBHost failHost;
            failHost.addMockView(99, "v", "v1", "V");
            failHost.holds[99] = 0;  // release_surface returns -1!
            QWidget parentWin;
            failHost.widgets[99]->setParent(&parentWin);
            failHost.widgets[99]->show();
            FormBSurfaceMetadata meta{};
            meta.surfaceId = 99;
            FormBSurfaceHandle badStandalone(&failHost.table, meta, failHost.widgets[99].get());
            badStandalone.release();
            QCOMPARE(failHost.widgets[99]->parentWidget(), &parentWin);
            QVERIFY(!failHost.widgets[99]->isHidden());
            failHost.widgets[99]->setParent(nullptr);
        }

        freshHandle.release();
        QCOMPARE(host.holds[42], 0);
        emb2.stop();
    }
};

QTEST_MAIN(FormBEmbedderTest)
#include "tst_form_b_embedder.moc"
