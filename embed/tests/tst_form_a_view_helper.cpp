// tst_form_a_view_helper.cpp: separate-process Linux Form A view helper using the real
// `FormAViewHost` + `WaylandViewSurface` + `QGuiApplication` (ZERO Qt Widgets!) for
// cross-process E2E verification in `tst_form_a_e2e`.
//
// Args:
//   --channel-fd <int>   Inherited Form A control channel socket fd
//   --qml <path>         Path to QML entry file to mount
//   --status-fd <int>    Optional pipe write fd for test observations (JSON-ish single lines)
//   --cmd-fd <int>       Optional pipe read fd for test triggers ("withdraw", "hang", "deaf", "pick", "save", "quit")

#include "FormAViewHost.hpp"
#include "lcn/trusted_qt_host.h"

#include <lcn/qt/ViewKitQml.h>
#include <lcn/qt/ViewWindows.h>

#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSocketNotifier>
#include <QStyleHints>
#include <QTimer>
#include <QUrl>

#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

void emitStatus(int statusFd, const std::string& line)
{
    if (statusFd < 0) return;
    const std::string full = line + "\n";
    const ssize_t ignored = ::write(statusFd, full.data(), full.size());
    (void)ignored;
}

// One more frame from a view that reads nothing more. The compositor takes the frame, and cannot write to the view.
void showDeafFrame(lcn::qt_host::FormAViewHost& host, QQuickItem* root)
{
    auto* surface = host.findChild<lcn::qt_host::WaylandViewSurface*>();
    auto* renders = surface->findChild<QTimer*>();
    auto* reads = surface->findChild<QSocketNotifier*>();
    root->window()->update();
    if (!renders->isActive()) {  // The compositor has not asked for another frame yet.
        QTimer::singleShot(1, root, [&host, root] { showDeafFrame(host, root); });
        return;
    }
    reads->setEnabled(false);
    ::shutdown(static_cast<int>(reads->socket()), SHUT_RD);
}

}  // namespace

int main(int argc, char* argv[])
{
    int channelFd = -1;
    int statusFd = -1;
    int cmdFd = -1;
    std::string qmlPath;

    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--channel-fd") == 0) {
            channelFd = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--status-fd") == 0) {
            statusFd = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--cmd-fd") == 0) {
            cmdFd = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--qml") == 0) {
            qmlPath = argv[i + 1];
        }
    }

    if (channelFd < 0 || qmlPath.empty()) {
        std::fprintf(stderr, "usage: tst_form_a_view_helper --channel-fd N --qml FILE [--status-fd N] [--cmd-fd N]\n");
        return 2;
    }

    // Mirror lcn-qt-view-host Linux startup: software scene graph + offscreen QPA + strip ambient display vars.
    ::unsetenv("DISPLAY");
    ::unsetenv("WAYLAND_DISPLAY");
    ::unsetenv("WAYLAND_SOCKET");
    ::setenv("QT_QPA_PLATFORM", "offscreen", 1);
    ::setenv("QT_QUICK_BACKEND", "software", 1);
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);

    lcn::qt::sandbox::refuseNativeMenus();
    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    // However slow the machine, two clicks at one place are a double click.
    QGuiApplication::styleHints()->setMouseDoubleClickInterval(60'000);
    lcn::qt::view_kit::initResources();
    lcn::qt::sandbox::refuseViewWindows();

    static int gStatusFd = statusFd;
    static QtMessageHandler gPrevHandler = nullptr;
    gPrevHandler = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
        if (type == QtWarningMsg && msg.startsWith(QLatin1String("Refused a window"))) {
            emitStatus(gStatusFd, "refused_window=1");
        }
        if (gPrevHandler) gPrevHandler(type, ctx, msg);
    });

    lcn::qt_host::FormAViewHost host;
    QQmlEngine engine;
    host.onEngineSetup("test_view", &engine);

    QQmlComponent comp(&engine, QUrl::fromLocalFile(QString::fromStdString(qmlPath)));
    if (comp.status() != QQmlComponent::Ready) {
        std::fprintf(stderr, "QML load failed: %s\n", comp.errorString().toUtf8().constData());
        return 3;
    }
    QObject* rootObj = comp.create();
    auto* rootItem = qobject_cast<QQuickItem*>(rootObj);
    if (!rootItem) {
        std::fprintf(stderr, "QML root is not QQuickItem\n");
        return 4;
    }

    lcn_view_surface_info_t info{};
    info.size = sizeof(info);
    info.module_name = "test_view";
    info.resource_folder = "/tmp";
    info.entry_path = qmlPath.c_str();
    info.title = "Test View";
    info.qml_engine = &engine;
    info.root_object = rootItem;
    host.onMount(&info);

    QObject::connect(&host, &lcn::qt_host::FormAViewHost::activeChanged, &app,
        [statusFd](bool active) { emitStatus(statusFd, active ? "active=1" : "active=0"); });
    QObject::connect(&host, &lcn::qt_host::FormAViewHost::densityChanged, &app,
        [statusFd](const QString& d) { emitStatus(statusFd, "density=" + d.toStdString()); });
    QObject::connect(&host, &lcn::qt_host::FormAViewHost::surfaceAttachedChanged, &app,
        [statusFd](bool attached) { emitStatus(statusFd, attached ? "surface=1" : "surface=0"); });
    QObject::connect(&host, &lcn::qt_host::FormAViewHost::pickCompleted, &app,
        [&host, statusFd](quint64 /*seq*/, quint64 id, const QString& name, quint64 size) {
            const QByteArray data = host.readPickedFile(id, 0, 1024);
            host.closePickedFile(id);
            emitStatus(
                statusFd, "pick_ok=" + name.toStdString() + ":" + std::to_string(size) + ":" + data.toStdString());
        });
    QObject::connect(&host, &lcn::qt_host::FormAViewHost::saveStarted, &app,
        [&host, statusFd](quint64 /*seq*/, quint64 id, const QString& name, quint64 /*maxBytes*/) {
            const QByteArray payload("saved-over-pipe-e2e");
            host.writeSaveData(id, payload);
            host.finishSave(id, static_cast<quint64>(payload.size()));
            emitStatus(statusFd, "save_started=" + name.toStdString());
        });
    QObject::connect(&host, &lcn::qt_host::FormAViewHost::saveCommitted, &app,
        [statusFd](quint64 /*seq*/, quint64 id) { emitStatus(statusFd, "save_committed=" + std::to_string(id)); });

    // Observe QML property changes (clicked, typedText) so the test can assert input delivery!
    QObject::connect(rootItem, SIGNAL(clickedChanged()), &app, SLOT(quit()));
    QObject::disconnect(rootItem, SIGNAL(clickedChanged()), &app, SLOT(quit()));

    // Poll QML state on command or connect directly via dynamic QMetaObject property signals.
    const QMetaObject* mo = rootItem->metaObject();
    if (mo->indexOfSignal("eventFired(QString)") >= 0) {
        QObject::connect(rootItem, &QObject::objectNameChanged, &app,
            [rootItem, statusFd]() { emitStatus(statusFd, "qml=" + rootItem->objectName().toStdString()); });
    }

    // Deliver channel from a background thread (just like liblcn_member's chanThread [Q3-C3]!).
    std::thread chanThread(
        [&host, channelFd]() { host.onChannelFromMemberThread("surface", "embedder", "inst_emb", channelFd); });
    chanThread.join();

    std::unique_ptr<QSocketNotifier> cmdNotifier;
    std::string cmdBuf;
    if (cmdFd >= 0) {
        lcn::qt_host::setNonBlockingCloExec(cmdFd);
        cmdNotifier = std::make_unique<QSocketNotifier>(cmdFd, QSocketNotifier::Read);
        QObject::connect(cmdNotifier.get(), &QSocketNotifier::activated, &app, [&]() {
            char tmp[256];
            for (;;) {
                const ssize_t n = ::read(cmdFd, tmp, sizeof(tmp));
                if (n <= 0) break;
                cmdBuf.append(tmp, static_cast<std::size_t>(n));
            }
            for (;;) {
                const std::size_t nl = cmdBuf.find('\n');
                if (nl == std::string::npos) break;
                const std::string cmd = cmdBuf.substr(0, nl);
                cmdBuf.erase(0, nl + 1);
                if (cmd == "withdraw") {
                    host.onWithdraw(&info);
                    emitStatus(statusFd, "withdrawn=1");
                } else if (cmd == "hang") {
                    // Simulate a wedged GUI thread for 450 ms (exceeds test's 150 ms heartbeat deadline!).
                    emitStatus(statusFd, "hanging=1");
                    std::this_thread::sleep_for(std::chrono::milliseconds(450));
                    emitStatus(statusFd, "hung_done=1");
                } else if (cmd == "deaf") {
                    showDeafFrame(host, rootItem);
                } else if (cmd == "pick") {
                    host.requestPickFile(QStringLiteral("Pick E2E"), {});
                } else if (cmd == "save") {
                    host.requestSaveFile(QStringLiteral("Save E2E"), QStringLiteral("e2e-out.txt"), {});
                } else if (cmd == "ping_alive") {
                    emitStatus(statusFd, "alive=1");
                } else if (cmd == "quit") {
                    host.onWithdraw(&info);
                    app.quit();
                }
            }
        });
    }

    const int rc = app.exec();
    delete rootObj;
    if (statusFd >= 0) ::close(statusFd);
    if (cmdFd >= 0) ::close(cmdFd);
    return rc;
}
