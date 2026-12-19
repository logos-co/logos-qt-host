// tst_form_a_e2e.cpp: two-process Linux Form A E2E test verifying:
//   - Pre-hello refusal, unsupported version refusal, handshake timeout (NC5)
//   - Cross-process wl_shm rendering of real QML scene into FormACompositor
//   - Pointer click & real TextInput typing via libxkbcommon MAP_PRIVATE (Q3-C6)
//   - active & density propagation
//   - §8 pick (SCM_RIGHTS O_RDONLY fd) & pipe save (SCM_RIGHTS pipe fd -> atomic 0600 commit)
//   - Heartbeat hang detection (viewUnresponsive emitted ONCE while embedder stays responsive,
//     then viewResponsive on recovery)
//   - Embedder disconnect survival (view child process stays alive without surface)
//   - View-initiated withdraw -> withdraw_ack cleanup

#include "lcn/qt/embed/FormAChannelHost.hpp"
#include "lcn/qt/embed/FormACompositor.hpp"
#include "lcn/qt/embed/FormAFileService.hpp"

#include <QApplication>
#include <QFile>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWidget>
#include <QtTest/QtTest>

#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <string>
#include <vector>

using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

class FixedDialogProvider final : public IFormAFileDialogProvider {
public:
    QString pickPath;
    QString savePath;
    QString lastModuleName;
    QString lastInstanceId;

    void startPickDialog(const QString& moduleName, const QString& instanceId, const QString&,
        const std::vector<FileFilter>&, FileDialogDoneFn onDone) override
    {
        lastModuleName = moduleName;
        lastInstanceId = instanceId;
        if (onDone) onDone(FileDialogResult{false, pickPath, {}, {}});
    }
    void startSaveDialog(const QString& moduleName, const QString& instanceId, const QString&, const QString&,
        const std::vector<FileFilter>&, FileDialogDoneFn onDone) override
    {
        lastModuleName = moduleName;
        lastInstanceId = instanceId;
        if (onDone) onDone(FileDialogResult{false, savePath, {}, {}});
    }
    void cancelActiveDialog() override {}
};

struct HelperProcess {
    pid_t pid = -1;
    ScopedFd embChannelFd;
    ScopedFd statusRd;
    ScopedFd cmdWr;
    std::string statusAccum;

    ~HelperProcess() { stop(); }

    bool start(const QString& qmlPath)
    {
        int chSv[2] = {-1, -1};
        int stPipe[2] = {-1, -1};
        int cmdPipe[2] = {-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, chSv) != 0) return false;
        if (::pipe(stPipe) != 0 || ::pipe(cmdPipe) != 0) return false;

        // Mark parent ends CLOEXEC; keep child ends inheritable across execv.
        ::fcntl(chSv[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(stPipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(cmdPipe[1], F_SETFD, FD_CLOEXEC);
        setNonBlockingCloExec(stPipe[0]);

        pid = ::fork();
        if (pid < 0) return false;
        if (pid == 0) {
            ::close(chSv[0]);
            ::close(stPipe[0]);
            ::close(cmdPipe[1]);
            const std::string chStr = std::to_string(chSv[1]);
            const std::string stStr = std::to_string(stPipe[1]);
            const std::string cmdStr = std::to_string(cmdPipe[0]);
            const std::string qmlUtf8 = qmlPath.toUtf8().toStdString();
            const char* argv[] = {
                LCN_FORM_A_VIEW_HELPER,
                "--channel-fd",
                chStr.c_str(),
                "--status-fd",
                stStr.c_str(),
                "--cmd-fd",
                cmdStr.c_str(),
                "--qml",
                qmlUtf8.c_str(),
                nullptr,
            };
            ::execv(LCN_FORM_A_VIEW_HELPER, const_cast<char* const*>(argv));
            ::_exit(127);
        }

        ::close(chSv[1]);
        ::close(stPipe[1]);
        ::close(cmdPipe[0]);
        embChannelFd.reset(chSv[0]);
        statusRd.reset(stPipe[0]);
        cmdWr.reset(cmdPipe[1]);
        return true;
    }

    void sendCmd(const std::string& cmd)
    {
        if (!cmdWr.valid()) return;
        const std::string line = cmd + "\n";
        const ssize_t ignored = ::write(cmdWr.get(), line.data(), line.size());
        (void)ignored;
    }

    void drainStatus()
    {
        if (!statusRd.valid()) return;
        char buf[512];
        for (;;) {
            const ssize_t n = ::read(statusRd.get(), buf, sizeof(buf));
            if (n <= 0) break;
            statusAccum.append(buf, static_cast<std::size_t>(n));
        }
    }

    bool waitForStatusContains(const std::string& needle, int timeoutMs = 5000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            drainStatus();
            if (statusAccum.find(needle) != std::string::npos) return true;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QTest::qWait(10);
        }
        drainStatus();
        return statusAccum.find(needle) != std::string::npos;
    }

    void stop()
    {
        if (pid > 0) {
            sendCmd("quit");
            int status = 0;
            bool exited = false;
            for (int i = 0; i < 40; ++i) {
                if (::waitpid(pid, &status, WNOHANG) == pid) {
                    exited = true;
                    break;
                }
                ::usleep(25000);
            }
            if (!exited) {
                ::kill(pid, SIGKILL);
                (void)::waitpid(pid, &status, 0);
            }
            pid = -1;
        }
        embChannelFd.reset();
        statusRd.reset();
        cmdWr.reset();
    }
};

}  // namespace

class TestFormAE2E final : public QObject {
    Q_OBJECT

private slots:
    void handshakeAndPreHelloRefusal();
    void twoProcessRenderInputFilesHeartbeatAndWithdraw();
    void formARightClickOpensInViewContextMenu();
    void embedderDisconnectKeepsViewAlive();
};

void TestFormAE2E::handshakeAndPreHelloRefusal()
{
    FormACompositor comp;
    QVERIFY(comp.start());
    FormAFileService files;
    FormAChannelHostOptions opts;
    opts.helloTimeoutMs = 150;
    FormAChannelHost host(&comp, &files, opts);

    // 1. Pre-hello pick_req -> refused & channel closed (NC5).
    {
        QSignalSpy refusedSpy(&host, &FormAChannelHost::viewRefused);
        int sv[2] = {-1, -1};
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
        ScopedFd viewFd(sv[1]);
        QVERIFY(setNonBlockingCloExec(viewFd.get()));
        host.acceptChannelOnGui(QStringLiteral("m1"), QStringLiteral("i1"), ScopedFd(sv[0]));

        ChannelStreamWriter w;
        ChannelMessage bad;
        bad.kind = ChannelMsgKind::PickReq;
        bad.seq = 1;
        bad.title = "Early pick";
        QVERIFY(w.enqueue(bad));
        QCOMPARE(w.flush(viewFd.get()), FlushStatus::Done);

        QTRY_COMPARE(refusedSpy.count(), 1);
        ChannelStreamReader r(ChannelRole::View);
        ChannelMessage reply;
        QCOMPARE(r.readNext(viewFd.get(), reply), RecvStatus::Message);
        QCOMPARE(reply.kind, ChannelMsgKind::Refused);
        QVERIFY(!host.isViewOpen(QStringLiteral("m1"), QStringLiteral("i1")));
    }

    // 2. Handshake timeout (no hello) -> refused & closed.
    {
        QSignalSpy refusedSpy(&host, &FormAChannelHost::viewRefused);
        int sv[2] = {-1, -1};
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
        ScopedFd viewFd(sv[1]);
        QVERIFY(setNonBlockingCloExec(viewFd.get()));
        host.acceptChannelOnGui(QStringLiteral("m2"), QStringLiteral("i2"), ScopedFd(sv[0]));
        QTRY_COMPARE_WITH_TIMEOUT(refusedSpy.count(), 1, 2000);
        QVERIFY(!host.isViewOpen(QStringLiteral("m2"), QStringLiteral("i2")));
    }

    // 3. Unsupported version [99] -> refused & closed.
    {
        QSignalSpy refusedSpy(&host, &FormAChannelHost::viewRefused);
        int sv[2] = {-1, -1};
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
        ScopedFd viewFd(sv[1]);
        QVERIFY(setNonBlockingCloExec(viewFd.get()));
        host.acceptChannelOnGui(QStringLiteral("m3"), QStringLiteral("i3"), ScopedFd(sv[0]));

        ChannelStreamWriter w;
        ChannelMessage hi;
        hi.kind = ChannelMsgKind::Hello;
        hi.versions = {99};
        QVERIFY(w.enqueue(hi));
        QCOMPARE(w.flush(viewFd.get()), FlushStatus::Done);

        QTRY_COMPARE(refusedSpy.count(), 1);
        ChannelStreamReader r(ChannelRole::View);
        ChannelMessage reply;
        QCOMPARE(r.readNext(viewFd.get(), reply), RecvStatus::Message);
        QCOMPARE(reply.kind, ChannelMsgKind::Refused);
    }
}

void TestFormAE2E::twoProcessRenderInputFilesHeartbeatAndWithdraw()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString pickSrc = tmp.filePath(QStringLiteral("pick-src.txt"));
    {
        QFile f(pickSrc);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("picked-bytes-42");
    }
    const QString saveDst = tmp.filePath(QStringLiteral("e2e-out.txt"));

    // QML view with solid green background (#11aa44), clickable MouseArea, and TextInput.
    // Updates `objectName` whenever clicked or typed so helper reports back on status-fd!
    const QString qmlPath = tmp.filePath(QStringLiteral("TestView.qml"));
    {
        QFile f(qmlPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("import QtQuick 2.15\n"
                "Rectangle {\n"
                "    id: root\n"
                "    width: 320; height: 240\n"
                "    color: \"#11aa44\"\n"
                "    signal eventFired(string msg)\n"
                "    MouseArea {\n"
                "        anchors.fill: parent\n"
                "        onClicked: {\n"
                "            input.forceActiveFocus()\n"
                "            root.objectName = \"clicked\"\n"
                "        }\n"
                "    }\n"
                "    TextInput {\n"
                "        id: input\n"
                "        anchors.centerIn: parent\n"
                "        width: 200; height: 40\n"
                "        focus: true\n"
                "        onTextChanged: root.objectName = \"typed:\" + text\n"
                "    }\n"
                "}\n");
    }

    FormACompositor comp;
    QVERIFY(comp.start());

    auto dlg = std::make_unique<FixedDialogProvider>();
    FixedDialogProvider* dlgRaw = dlg.get();
    dlg->pickPath = pickSrc;
    dlg->savePath = saveDst;
    FormAFileServiceOptions fOpts;
    fOpts.saveRecordsPath = tmp.filePath(QStringLiteral("save-rec.txt"));
    FormAFileService files(fOpts, std::move(dlg));

    FormAChannelHostOptions chOpts;
    chOpts.helloTimeoutMs = 5000;
    chOpts.heartbeatIntervalMs = 150;
    chOpts.heartbeatDeadlineMs = 150;
    FormAChannelHost host(&comp, &files, chOpts);

    QSignalSpy connSpy(&host, &FormAChannelHost::viewConnected);
    QSignalSpy mountSpy(&comp, &FormACompositor::viewSurfaceMounted);
    QSignalSpy unrespSpy(&host, &FormAChannelHost::viewUnresponsive);
    QSignalSpy respSpy(&host, &FormAChannelHost::viewResponsive);
    QSignalSpy withdrawSpy(&host, &FormAChannelHost::viewWithdrawn);

    HelperProcess proc;
    QVERIFY(proc.start(qmlPath));

    // Deliver channel from a non-GUI thread (exercising Q3-C3 thread handoff!).
    int rawEmbFd = proc.embChannelFd.release();
    std::thread delivery(
        [&host, rawEmbFd]() { host.acceptChannelFromMemberThread("surface", "test_view", "inst_1", rawEmbFd); });
    delivery.join();

    QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(mountSpy.count(), 1, 5000);

    // 1. Wait for non-blank green wl_shm frame rendered by the separate view process!
    QTRY_VERIFY_WITH_TIMEOUT(!comp.lastFrame(QStringLiteral("test_view"), QStringLiteral("inst_1")).isNull(), 5000);
    const QImage frame = comp.lastFrame(QStringLiteral("test_view"), QStringLiteral("inst_1"));
    QVERIFY(frame.width() > 0 && frame.height() > 0);
    QCOMPARE(frame.pixel(10, 10), qRgb(0x11, 0xaa, 0x44));

    // 2. Active & density propagation.
    host.setActiveView(QStringLiteral("test_view"), QStringLiteral("inst_1"));
    QVERIFY(host.setDensity(QStringLiteral("compact")));
    QVERIFY(proc.waitForStatusContains("active=1"));
    QVERIFY(proc.waitForStatusContains("density=compact"));

    // 3. Pointer click + typing real text into QML TextInput over Wayland xkb [Q3-C6]!
    QWidget* w = comp.surfaceWidget(QStringLiteral("test_view"), QStringLiteral("inst_1"));
    QVERIFY(w != nullptr);
    {
        QMouseEvent press(
            QEvent::MouseButtonPress, QPointF(20, 20), QPointF(20, 20), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(
            QEvent::MouseButtonRelease, QPointF(20, 20), QPointF(20, 20), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(w, &press);
        QApplication::sendEvent(w, &release);
    }
    QVERIFY2(proc.waitForStatusContains("qml=clicked"), proc.statusAccum.c_str());

    QSignalSpy frameSpy(&comp, &FormACompositor::viewFrameUpdated);
    const int framesBeforeType = frameSpy.count();
    for (Qt::Key k : {Qt::Key_H, Qt::Key_I}) {
        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier);
        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier);
        QApplication::sendEvent(w, &kp);
        QApplication::sendEvent(w, &kr);
    }
    QVERIFY2(proc.waitForStatusContains("qml=typed:hi"), proc.statusAccum.c_str());

    // Regression: Qt Quick's software renderer uses incremental dirty-region updates across frames.
    // After typing into the centered TextInput triggers frame 2+ on the second wl_shm slot, the
    // unchanged corner pixel (10, 10) MUST still hold the solid #11aa44 background (never wiped to
    // transparent!).
    QTRY_VERIFY_WITH_TIMEOUT(frameSpy.count() > framesBeforeType, 5000);
    const QImage frameAfterUpdate = comp.lastFrame(QStringLiteral("test_view"), QStringLiteral("inst_1"));
    QVERIFY(!frameAfterUpdate.isNull());
    QCOMPARE(frameAfterUpdate.pixel(10, 10), qRgb(0x11, 0xaa, 0x44));

    // 4. §8 pick & atomic save across processes via SCM_RIGHTS!
    proc.sendCmd("pick");
    QVERIFY2(proc.waitForStatusContains("pick_ok=pick-src.txt:15:picked-bytes-42"), proc.statusAccum.c_str());
    QCOMPARE(dlgRaw->lastModuleName, QStringLiteral("test_view"));
    QCOMPARE(dlgRaw->lastInstanceId, QStringLiteral("inst_1"));

    dlgRaw->lastModuleName.clear();
    dlgRaw->lastInstanceId.clear();
    proc.sendCmd("save");
    QVERIFY2(proc.waitForStatusContains("save_committed="), proc.statusAccum.c_str());
    QCOMPARE(dlgRaw->lastModuleName, QStringLiteral("test_view"));
    QCOMPARE(dlgRaw->lastInstanceId, QStringLiteral("inst_1"));
    QFile savedF(saveDst);
    QVERIFY(savedF.open(QIODevice::ReadOnly));
    QCOMPARE(savedF.readAll(), QByteArray("saved-over-pipe-e2e"));

    // 5. Heartbeat hang detection: wedge view GUI thread for 450 ms -> viewUnresponsive ONCE,
    //    embedder keeps running, then viewResponsive after recovery!
    proc.sendCmd("hang");
    QTRY_COMPARE_WITH_TIMEOUT(unrespSpy.count(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(respSpy.count(), 1, 3000);
    QCOMPARE(unrespSpy.count(), 1);  // Deduplicated per episode [Q3-C7]!

    // 6. View-initiated withdraw -> withdraw_ack & compositor cleanup!
    proc.sendCmd("withdraw");
    QTRY_COMPARE_WITH_TIMEOUT(withdrawSpy.count(), 1, 3000);
    QVERIFY(proc.waitForStatusContains("withdrawn=1"));
    QVERIFY(!host.isViewOpen(QStringLiteral("test_view"), QStringLiteral("inst_1")));
    QVERIFY(comp.surfaceWidget(QStringLiteral("test_view"), QStringLiteral("inst_1")) == nullptr);
}

void TestFormAE2E::formARightClickOpensInViewContextMenu()
{
    // [G1214, NC-Q5-3, NC-Q5-4] Verify Linux Form A right-click over Wayland FormACompositor
    // synthesizes QContextMenuEvent in WaylandViewSurface and opens Logos.ViewKit's Popup.Item
    // ViewTextContextMenu inside the offscreen QQuickRenderControl surface with 0 guard refusals.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString qmlPath = tmp.filePath(QStringLiteral("ContextMenuView.qml"));
    {
        QFile f(qmlPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("import QtQuick\n"
                "import QtQuick.Controls\n"
                "import Logos.ViewKit\n"
                "Rectangle {\n"
                "    id: root\n"
                "    width: 320; height: 240\n"
                "    color: \"#223344\"\n"
                "    signal eventFired(string msg)\n"
                "    ViewTextField {\n"
                "        id: field\n"
                "        x: 20; y: 20; width: 220; height: 40\n"
                "        text: \"hello form a\"\n"
                "        Component.onCompleted: {\n"
                "            if (ContextMenu.menu) {\n"
                "                ContextMenu.menu.openedChanged.connect(function() {\n"
                "                    if (ContextMenu.menu.opened) {\n"
                "                        root.objectName = \"menu_opened:\" + ContextMenu.menu.popupType\n"
                "                    }\n"
                "                })\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "}\n");
    }

    FormACompositor comp;
    QVERIFY(comp.start());
    FormAFileService files;
    FormAChannelHost host(&comp, &files);
    QSignalSpy connSpy(&host, &FormAChannelHost::viewConnected);
    QSignalSpy mountSpy(&comp, &FormACompositor::viewSurfaceMounted);

    HelperProcess proc;
    QVERIFY(proc.start(qmlPath));
    host.acceptChannelOnGui(QStringLiteral("ctx_view"), QStringLiteral("inst_ctx"), std::move(proc.embChannelFd));

    QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(mountSpy.count(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!comp.lastFrame(QStringLiteral("ctx_view"), QStringLiteral("inst_ctx")).isNull(), 5000);

    QWidget* w = comp.surfaceWidget(QStringLiteral("ctx_view"), QStringLiteral("inst_ctx"));
    QVERIFY(w != nullptr);

    // Send right-click inside ViewTextField (x=60, y=40).
    QMouseEvent press(
        QEvent::MouseButtonPress, QPointF(60, 40), QPointF(60, 40), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    QMouseEvent release(
        QEvent::MouseButtonRelease, QPointF(60, 40), QPointF(60, 40), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(w, &press);
    QApplication::sendEvent(w, &release);

    QVERIFY2(proc.waitForStatusContains("qml=menu_opened:0", 5000), proc.statusAccum.c_str());
    QVERIFY2(proc.statusAccum.find("refused_window=1") == std::string::npos, proc.statusAccum.c_str());
}

void TestFormAE2E::embedderDisconnectKeepsViewAlive()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString qmlPath = tmp.filePath(QStringLiteral("Survive.qml"));
    {
        QFile f(qmlPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("import QtQuick 2.15\nRectangle { width: 120; height: 80; color: \"#224488\" }\n");
    }

    HelperProcess proc;
    QVERIFY(proc.start(qmlPath));

    {
        FormACompositor comp;
        QVERIFY(comp.start());
        FormAFileService files;
        FormAChannelHost host(&comp, &files);
        QSignalSpy connSpy(&host, &FormAChannelHost::viewConnected);
        host.acceptChannelOnGui(QStringLiteral("survive"), QStringLiteral("inst_s"), std::move(proc.embChannelFd));
        QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, 5000);
        QVERIFY(proc.waitForStatusContains("surface=1"));
        // Embedder (host + comp) goes out of scope here, closing control channel & Wayland server!
    }

    // [PRESENTATION-PROFILE.md §4 l.162-165] View MUST detach surface and STAY ALIVE!
    QVERIFY2(proc.waitForStatusContains("surface=0"), proc.statusAccum.c_str());
    proc.sendCmd("ping_alive");
    QVERIFY2(proc.waitForStatusContains("alive=1"), proc.statusAccum.c_str());
}

QTEST_MAIN(TestFormAE2E)
#include "tst_form_a_e2e.moc"
