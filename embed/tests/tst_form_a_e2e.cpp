// tst_form_a_e2e.cpp: two-process Linux Form A E2E test verifying:
//   - Pre-hello refusal, unsupported version refusal, handshake timeout (NC5)
//   - Cross-process wl_shm rendering of real QML scene into FormACompositor
//   - Pointer click & real TextInput typing
//   - active & density propagation
//   - §8 pick (SCM_RIGHTS O_RDONLY fd) & pipe save (SCM_RIGHTS pipe fd -> atomic 0600 commit)
//   - Heartbeat hang detection (viewUnresponsive emitted ONCE while embedder stays responsive,
//     then viewResponsive on recovery)
//   - Popups (menu, dialog, combo box, tooltip) get the surface's size, at the start and after a resize
//   - Clicks, drags, flicks, long presses and the wheel do in a view what they do in an ordinary window
//   - Hover ends in a view when the pointer leaves it, a menu stays open and a drag goes on
//   - Keys do in a view what they do in an ordinary window, by the person's own layout; dead keys and the Compose key
//     too; a click and the wheel come with Shift and Ctrl [G1484]
//   - Embedder disconnect survival (view child process stays alive without surface)
//   - View-initiated withdraw -> withdraw_ack cleanup

#include "lcn/qt/embed/FormAChannelHost.hpp"
#include "lcn/qt/embed/FormACompositor.hpp"
#include "lcn/qt/embed/FormAFileService.hpp"

#include <QApplication>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QQuickItem>
#include <QQuickView>
#include <QShortcut>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>
#include <QtTest/QtTest>

#include <qpa/qwindowsysteminterface.h>

#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

// Until a view's process has started and shows itself. It was 6.8 s on a busy machine.
constexpr int kStartMs = 20'000;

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

    // Ends it at once, and before the embedder can hear of it.
    void kill()
    {
        ::kill(pid, SIGKILL);
        (void)::waitpid(pid, nullptr, 0);
        pid = -1;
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

// A page that says what a mouse did in it.
constexpr char kMouseView[] = R"(import QtQuick
import QtQuick.Controls.Basic
Item {
    id: root
    width: 800
    height: 600
    signal eventFired(string msg)
    property int said: 0
    function say(what) { objectName = ++said + " " + what + ";" }
    Slider {
        x: 20; y: 20; width: 220; height: 40
        onPressedChanged: root.say("slider " + (pressed ? "pressed" : "let go") + " at " + value.toFixed(1))
    }
    ListView {
        id: list
        x: 20; y: 80; width: 200; height: 200
        model: 100
        delegate: Item { width: 200; height: 20 }
        onDragStarted: root.say("list dragged")
        onDragEnded: root.say("list let go at " + Math.round(contentY))
        onFlickStarted: root.say("flick")
        ScrollBar.vertical: ScrollBar {
            width: 20
            policy: ScrollBar.AlwaysOn
            onPressedChanged: root.say("bar " + (pressed ? "pressed" : "let go") + ", list at " + Math.round(list.contentY))
        }
    }
    TextArea {
        x: 260; y: 20; width: 300; height: 40
        text: "some words"
        onReleased: root.say("selected '" + selectedText + "'")
    }
    // No long press here: on a slow machine a tap would be one.
    Item {
        x: 260; y: 80; width: 100; height: 100
        TapHandler { longPressThreshold: 0; onTapped: root.say("tap"); onCanceled: root.say("no tap") }
    }
    Item {
        x: 400; y: 80; width: 100; height: 100
        TapHandler { longPressThreshold: 0.05; onLongPressed: root.say("long press"); onCanceled: root.say("no long press") }
    }
    MouseArea {
        x: 260; y: 200; width: 100; height: 100
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onPressed: mouse => root.say("pressed " + mouse.button + " of " + mouse.buttons)
        onReleased: mouse => root.say("let go " + mouse.button + " of " + mouse.buttons)
        onClicked: mouse => root.say("clicked " + mouse.button)
        onCanceled: root.say("canceled")
    }
    Item {
        x: 400; y: 200; width: 100; height: 100
        TapHandler { longPressThreshold: 0; acceptedButtons: Qt.LeftButton; onTapped: root.say("tap left") }
        TapHandler { longPressThreshold: 0; acceptedButtons: Qt.RightButton; onTapped: root.say("tap right") }
    }
    MouseArea {
        x: 700; y: 400; width: 100; height: 100
        onPressed: root.say("pressed")
        onReleased: root.say("let go " + (containsMouse ? "inside" : "outside"))
        onClicked: root.say("clicked")
        onCanceled: root.say("canceled")
    }
    Rectangle {
        id: box
        x: 400; y: 320; width: 50; height: 50
        DragHandler { onActiveChanged: root.say("box " + (active ? "dragged" : "let go at " + [box.x, box.y])) }
    }
    Drawer {
        width: 200
        height: root.height
        popupType: Popup.Item
        modal: false
        closePolicy: Popup.NoAutoClose
        enter: null
        exit: null
        onAboutToShow: root.say("drawer comes")
        onOpened: root.say("drawer open")
        onClosed: root.say("drawer closed")
    }
    MouseArea {
        x: 760; y: 560; width: 40; height: 40
        onClicked: root.say("end")
    }
}
)";

// A page with things that show that the pointer is over them.
constexpr char kHoverView[] = R"(import QtQuick
import QtQuick.Controls
Item {
    id: root
    signal eventFired(string msg)
    property int said: 0
    function say(what) { objectName = ++said + " " + what + ";" }
    HoverHandler { onHoveredChanged: root.say("pointer " + (hovered ? "in" : "out")) }
    MouseArea {
        width: 200; height: 40
        hoverEnabled: true
        onContainsMouseChanged: root.say("row " + (containsMouse ? "lit" : "dark"))
    }
    Item {
        y: 100; width: 100; height: 30
        HoverHandler { id: hover }
        ToolTip {
            popupType: Popup.Item
            visible: hover.hovered
            delay: 0
            enter: null
            exit: null
            onOpened: root.say("tip")
            onClosed: root.say("tip closed")
        }
    }
    Rectangle {
        id: box
        x: 300; y: 300; width: 50; height: 50
        DragHandler { onActiveChanged: root.say("box " + (active ? "dragged" : "let go at " + [box.x, box.y])) }
    }
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: menu.popup()
    }
    Menu {
        id: menu
        popupType: Popup.Item
        width: 160
        margins: 0
        enter: null
        exit: null
        MenuItem { height: 40; onTriggered: root.say("chosen") }
        onOpened: root.say("menu at " + [x, y])
        onClosed: root.say("menu closed")
    }
}
)";

// A page that says what a wheel did in it.
constexpr char kWheelView[] = R"(import QtQuick
Item {
    id: root
    width: 800
    height: 600
    signal eventFired(string msg)
    property int said: 0
    function say(what) { objectName = ++said + " " + what + ";" }
    ListView {
        width: 200; height: 600
        model: 200
        delegate: Item { width: 200; height: 20 }
        onMovementEnded: root.say("list rests at " + Math.round(contentY))
    }
    Flickable {
        x: 200; width: 200; height: 200
        contentWidth: 4000; contentHeight: 4000
        onMovementEnded: root.say("sheet rests at " + [Math.round(contentX), Math.round(contentY)])
    }
    Item {
        x: 400; width: 200; height: 200
        WheelHandler {
            property int turned: 0
            property int turns: 0
            onWheel: event => {
                turned += event.angleDelta.y;
                ++turns;
                if (turned % 120 === 0) root.say("turned by " + turned + " in " + turns);
            }
        }
    }
    MouseArea {
        x: 760; y: 560; width: 40; height: 40
        onClicked: root.say("end")
    }
}
)";

// A page that says which keys it hears, and with which a click and the wheel come.
constexpr char kKeyView[] = R"(import QtQuick
FocusScope {
    id: root
    width: 800
    height: 600
    focus: true
    signal eventFired(string msg)
    property int said: 0
    function say(what) { objectName = ++said + " " + what + ";" }
    TextInput {
        id: field
        width: 400; height: 40
        focus: true
        KeyNavigation.tab: second
        Keys.onPressed: event => {
            root.say("down " + event.key + "/" + event.modifiers + (event.isAutoRepeat ? " again " : " ") + JSON.stringify(event.text))
            event.accepted = false
        }
        Keys.onReleased: event => root.say("up " + event.key + (event.isAutoRepeat ? " again" : ""))
        onTextChanged: root.say("text " + text)
    }
    TextInput {
        id: second
        y: 40; width: 400; height: 40
        KeyNavigation.backtab: field
        onActiveFocusChanged: root.say("second field " + activeFocus)
    }
    Shortcut { sequence: "Ctrl+F"; onActivated: root.say("find") }
    Shortcut { sequence: "Ctrl++"; onActivated: root.say("larger") }
    MouseArea {
        y: 100; width: 200; height: 200
        onClicked: mouse => root.say("click " + mouse.modifiers)
        onWheel: wheel => root.say("wheel " + wheel.modifiers)
    }
    MouseArea {
        x: 760; y: 560; width: 40; height: 40
        onClicked: root.say("end")
    }
}
)";

// One event of a key, as a platform reports it: X and Wayland say the key's number and its sign too.
struct KeyStep {
    QEvent::Type type = QEvent::KeyPress;
    int key = 0;
    quint32 number = 0;
    quint32 sign = 0;
    QString text;
    Qt::KeyboardModifiers held{};  // Before it.
    bool again = false;
};
using KeySteps = QList<KeyStep>;

KeySteps typed(int key, quint32 number, quint32 sign, const char* text, Qt::KeyboardModifiers held = {})
{
    const QString words = QString::fromUtf8(text);
    return {{QEvent::KeyPress, key, number, sign, words, held}, {QEvent::KeyRelease, key, number, sign, words, held}};
}

KeySteps whileHeld(int key, quint32 number, quint32 sign, Qt::KeyboardModifier held, KeySteps steps)
{
    steps.prepend({QEvent::KeyPress, key, number, sign, {}, {}});
    steps.append({QEvent::KeyRelease, key, number, sign, {}, held});
    return steps;
}

KeySteps withShift(const KeySteps& steps) { return whileHeld(Qt::Key_Shift, 50, 0xffe1, Qt::ShiftModifier, steps); }
KeySteps withCtrl(const KeySteps& steps) { return whileHeld(Qt::Key_Control, 37, 0xffe3, Qt::ControlModifier, steps); }

void type(QWindow* window, const KeySteps& steps)
{
    for (const KeyStep& s : steps) {
        QWindowSystemInterface::handleExtendedKeyEvent(
            window, s.type, s.key, s.held, s.number, s.sign, 0, s.text, s.again);
        QWindowSystemInterface::flushWindowSystemEvents();
    }
}

// One step of a mouse. QEvent::None waits until the page says something.
struct MouseStep {
    QEvent::Type type = QEvent::None;
    QPoint at;
    Qt::MouseButton button = Qt::NoButton;
    QPoint turn{};                     // Of the wheel; 120 is a notch.
    const char* words = "long press";  // What to wait for.
};
using MouseSteps = QList<MouseStep>;

MouseSteps clickAt(QPoint at)
{
    return {{QEvent::MouseMove, at, Qt::NoButton}, {QEvent::MouseButtonPress, at, Qt::LeftButton},
        {QEvent::MouseButtonRelease, at, Qt::LeftButton}};
}

MouseSteps dragFrom(QPoint from, QPoint to, int moves)
{
    MouseSteps steps = clickAt(from);
    steps.removeLast();
    for (int i = 1; i <= moves; ++i) {
        steps.append({QEvent::MouseMove, from + (to - from) * i / moves, Qt::NoButton});
    }
    steps.append({QEvent::MouseButtonRelease, to, Qt::LeftButton});
    return steps;
}

// Turns the wheel, at a time after that of the last step.
void turnWheel(QWindow* window, QPoint at, QPoint turn, Qt::KeyboardModifiers held = {})
{
    QWheelEvent event(at, window->mapToGlobal(at), QPoint(), turn, Qt::NoButton, held, Qt::NoScrollPhase, false);
    QTest::lastMouseTimestamp += 20;
    event.setTimestamp(static_cast<quint64>(QTest::lastMouseTimestamp));
    QApplication::sendEvent(window, &event);
}

// Makes the steps in a window, as Qt's own tests do.
void play(QWindow* window, const MouseSteps& steps, const std::function<void(const char*)>& waitFor)
{
    for (const MouseStep& step : steps) {
        QThread::msleep(2);  // A view gets the time of a step from the compositor's clock.
        if (step.type == QEvent::MouseMove) {
            QTest::mouseMove(window, step.at, 2);
        } else if (step.type == QEvent::MouseButtonPress) {
            QTest::mousePress(window, step.button, Qt::NoModifier, step.at, 2);
        } else if (step.type == QEvent::MouseButtonRelease) {
            QTest::mouseRelease(window, step.button, Qt::NoModifier, step.at, 2);
        } else if (step.type == QEvent::Wheel) {
            turnWheel(window, step.at, step.turn);
        } else {
            waitFor(step.words);
        }
    }
}

// What the page says when `act` is done to it in an ordinary window.
QString saidInWindow(
    const char* qml, const std::function<void(QWindow*, const std::function<void(const char*)>& waitFor)>& act)
{
    QTemporaryDir dir;
    QFile f(dir.filePath(QStringLiteral("Page.qml")));
    if (!f.open(QIODevice::WriteOnly) || f.write(qml) < 0) return {};
    f.close();
    QQuickView window(QUrl::fromLocalFile(f.fileName()));
    QObject* page = window.rootObject();
    if (page == nullptr) return {};
    QStringList said;
    QObject::connect(page, &QObject::objectNameChanged, &window, [&said](const QString& what) { said.append(what); });
    window.show();
    if (!QTest::qWaitForWindowActive(&window)) return {};
    act(&window, [&said](const char* words) {
        (void)QTest::qWaitFor([&] { return said.join(QLatin1Char(' ')).contains(QLatin1String(words)); });
    });
    return said.join(QLatin1Char(' '));
}

QString saidInWindow(const char* qml, const MouseSteps& steps)
{
    return saidInWindow(qml, [&steps](QWindow* window, const auto& waitFor) { play(window, steps, waitFor); });
}

// Runs an event loop, as an application does: `deleteLater` counts them, and a test has none around it.
bool runUntil(const std::function<bool()>& done)
{
    QEventLoop loop;
    QElapsedTimer time;
    time.start();
    QTimer look;
    QObject::connect(&look, &QTimer::timeout, &loop, [&] {
        if (done() || time.elapsed() > 5000) loop.quit();
    });
    look.start(5);
    loop.exec();
    return done();
}

// A page in a view process of its own. Its widget is 800x600 in the corner of a larger window, or a window itself.
struct HostedPage {
    QWidget frame;
    QWidget* view = nullptr;
    QTemporaryDir dir;
    FormACompositor comp;
    FormAFileService files;
    // A ping an hour: each is one more write to the view, which may have gone.
    FormAChannelHost host{&comp, &files, {10'000, 3'600'000, 2000}};
    HelperProcess proc;

    const QString mod = QStringLiteral("page");
    const QString inst = QStringLiteral("inst_page");

    bool start(const char* qml)
    {
        QFile f(dir.filePath(QStringLiteral("Page.qml")));
        if (!f.open(QIODevice::WriteOnly) || f.write(qml) < 0) return false;
        f.close();
        if (!comp.start() || !proc.start(f.fileName())) return false;
        host.acceptChannelOnGui(mod, inst, std::move(proc.embChannelFd));
        return true;
    }

    bool open(const char* qml, bool ownWindow = false)
    {
        if (!start(qml)) return false;
        if (!QTest::qWaitFor([&] { return comp.surfaceWidget(mod, inst) != nullptr; }, kStartMs)) return false;
        view = comp.surfaceWidget(mod, inst);
        if (!ownWindow) view->setParent(&frame);
        view->setGeometry(0, 0, 800, 600);
        view->show();
        frame.resize(1000, 700);
        if (!ownWindow) frame.show();
        return QTest::qWaitForWindowExposed(window())
            && QTest::qWaitFor([&] { return comp.lastFrame(mod, inst).size() == QSize(800, 600); });
    }

    // The compositor goes on after a view has ended: it takes the next one.
    bool takesTheNext()
    {
        proc.stop();
        HelperProcess next;
        if (!next.start(dir.filePath(QStringLiteral("Page.qml")))) return false;
        host.acceptChannelOnGui(mod, inst, std::move(next.embChannelFd));
        return QTest::qWaitFor([&] { return comp.lastFrame(mod, inst).size() == QSize(800, 600); }, kStartMs);
    }

    QWindow* window() const { return view->window()->windowHandle(); }

    // The pointer comes into the window, or leaves it: what a platform reports, without a move.
    void enterWindow(QPoint at)
    {
        QEnterEvent event(at, at, window()->mapToGlobal(at));
        QApplication::sendEvent(window(), &event);
    }

    void leaveWindow()
    {
        QEvent event(QEvent::Leave);
        QApplication::sendEvent(window(), &event);
    }

    // Waits until the page says it, from here on.
    bool says(const char* what)
    {
        const bool found = proc.waitForStatusContains(what);
        if (found) proc.statusAccum.erase(0, proc.statusAccum.find(what));
        return found;
    }

    QString said() const
    {
        QStringList out;
        for (const QString& line : QString::fromStdString(proc.statusAccum).split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("qml="))) out.append(line.mid(4));
        }
        return out.join(QLatin1Char(' '));
    }
};

}  // namespace

class TestFormAE2E final : public QObject {
    Q_OBJECT

private slots:
    // For the ordinary windows; the views run in processes of their own.
    void initTestCase() { QQuickWindow::setGraphicsApi(QSGRendererInterface::Software); }
    void handshakeAndPreHelloRefusal();
    void twoProcessRenderInputFilesHeartbeatAndWithdraw();
    void formARightClickOpensInViewContextMenu();
    void formAPopupsFillAndStayInTheSurface_data();
    void formAPopupsFillAndStayInTheSurface();
    void formAMouseIsAsInAnOrdinaryWindow_data();
    void formAMouseIsAsInAnOrdinaryWindow();
    void formAHoverEndsAsThePointerLeaves();
    void formAHoverEndsWhenLetGoOutsideTheWindow_data();
    void formAHoverEndsWhenLetGoOutsideTheWindow();
    void formAWheelIsAsInAnOrdinaryWindow_data();
    void formAWheelIsAsInAnOrdinaryWindow();
    void formAWheelScrollsTheViewThatThePointerCameInto();
    void formAWheelTakesEachTurnOfABurst();
    void formAKeysAreAsInAnOrdinaryWindow_data();
    void formAKeysAreAsInAnOrdinaryWindow();
    void formATheEmbeddersShortcutsComeFirst();
    void formADeadKeys_data();
    void formADeadKeys();
    void formAClicksComeWithTheHeldKeys();
    void formAInputForAViewThatHasJustEnded_data();
    void formAInputForAViewThatHasJustEnded();
    void formAViewMayCrashWhileItsDialogAsks();
    void formAViewEndedByAListener_data();
    void formAViewEndedByAListener();
    void formAViewThatReadsNothingMore();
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

    // 3. A host of profile 1, which waits for its keys elsewhere [G1484] -> refused & closed.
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
        hi.versions = {1};
        QVERIFY(w.enqueue(hi));
        QCOMPARE(w.flush(viewFd.get()), FlushStatus::Done);

        QTRY_COMPARE(refusedSpy.count(), 1);
        ChannelStreamReader r(ChannelRole::View);
        ChannelMessage reply;
        QCOMPARE(r.readNext(viewFd.get(), reply), RecvStatus::Message);
        QCOMPARE(reply.kind, ChannelMsgKind::Refused);
        QCOMPARE(reply.reason, std::string("no common protocol version"));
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

    QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, kStartMs);
    QTRY_COMPARE_WITH_TIMEOUT(mountSpy.count(), 1, kStartMs);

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

    // 3. Pointer click + typing real text into QML TextInput.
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
        const QString text = QChar(static_cast<char16_t>(k)).toLower();
        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, text);
        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, text);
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

    QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, kStartMs);
    QTRY_COMPARE_WITH_TIMEOUT(mountSpy.count(), 1, kStartMs);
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

// A page with a menu on the right button, a modal dialog on the middle one, a combo box in its last corner and an item
// with a tooltip in its first. The helper passes each new objectName on; the counter keeps two equal lines apart.
constexpr char kPopupView[] = R"(import QtQuick
import QtQuick.Controls
Rectangle {
    id: root
    color: "#223344"
    signal eventFired(string msg)
    readonly property Item overlay: Overlay.overlay
    property int said: 0
    function say(what) { objectName = ++said + " " + what + ";" }
    function sizes() {
        return "overlay " + [overlay.x, overlay.y, overlay.width, overlay.height] + " window " + [Window.width, Window.height]
    }
    onOverlayChanged: if (overlay) say("joined " + sizes())
    // As a themed menu's: it opens by a tap, at the tap.
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: point => menu.popup(point.position.x, point.position.y)
    }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
        onClicked: mouse => {
            if (mouse.button === Qt.MiddleButton) dialog.open()
            else root.say("page " + root.sizes())
        }
        // Opens it at the cursor.
        onDoubleClicked: {
            root.say("double click")
            menu.popup()
        }
    }
    Menu {
        id: menu
        popupType: Popup.Item
        // As a themed menu that becomes a sheet in a narrow window does, it asks the overlay for its width.
        width: root.overlay ? Math.min(160, root.overlay.width) : 160
        height: 60
        margins: 0
        enter: null
        exit: null
        background: Rectangle { color: "#cc2211" }
        MenuItem { background: null }
        onOpened: root.say("menu " + [x, y, width, height])
        onClosed: root.say("menu closed")
    }
    Dialog {
        id: dialog
        popupType: Popup.Item
        anchors.centerIn: Overlay.overlay
        width: 200
        height: 100
        modal: true
        enter: null
        exit: null
        background: Rectangle { color: "#11aa44" }
        Overlay.modal: Rectangle { color: "#080808" }
        onOpened: root.say("dialog")
        onClosed: root.say("dialog closed")
    }
    ComboBox {
        id: combo
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        width: 120
        height: 30
        model: 3
        popup: Popup {
            popupType: Popup.Item
            y: combo.height
            width: combo.width
            height: 90
            enter: null
            exit: null
            background: Rectangle { color: "#2244dd" }
            onOpened: root.say("list")
            onClosed: root.say("list closed")
        }
    }
    Item {
        id: tipped
        width: 100
        height: 30
        HoverHandler { id: hover }
        ToolTip {
            popupType: Popup.Item
            visible: hover.hovered
            delay: 0
            x: 0
            y: tipped.height
            width: 100
            height: 20
            margins: 0
            enter: null
            exit: null
            background: Rectangle { color: "#eecc22" }
        }
    }
}
)";

void TestFormAE2E::formAPopupsFillAndStayInTheSurface_data()
{
    QTest::addColumn<QString>("what");
    for (const char* what : {"overlay", "menu", "menu in the corner", "menu at the cursor", "combo box", "tooltip",
             "dialog", "open dialog"})
        QTest::newRow(what) << QString::fromLatin1(what);
}

void TestFormAE2E::formAPopupsFillAndStayInTheSurface()
{
    // Qt Quick Controls places every popup in the window's overlay, which has the size of the window's content item.
    // The view's window never gets a native window, so nothing but WaylandViewSurface gives that item its size.
    QFETCH(const QString, what);
    const QRgb page = qRgb(0x22, 0x33, 0x44);
    const QRgb menuColor = qRgb(0xcc, 0x22, 0x11);
    const QRgb dialogColor = qRgb(0x11, 0xaa, 0x44);
    const QRgb dimColor = qRgb(0x08, 0x08, 0x08);
    const QRgb listColor = qRgb(0x22, 0x44, 0xdd);
    const QRgb tipColor = qRgb(0xee, 0xcc, 0x22);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString qmlPath = tmp.filePath(QStringLiteral("PopupView.qml"));
    {
        QFile f(qmlPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(kPopupView);
    }

    FormACompositor comp;
    QVERIFY(comp.start());
    FormAFileService files;
    FormAChannelHost host(&comp, &files);
    QSignalSpy mountSpy(&comp, &FormACompositor::viewSurfaceMounted);

    HelperProcess proc;
    QVERIFY(proc.start(qmlPath));
    const QString mod = QStringLiteral("popup_view");
    const QString inst = QStringLiteral("inst_popup");
    host.acceptChannelOnGui(mod, inst, std::move(proc.embChannelFd));
    QTRY_COMPARE_WITH_TIMEOUT(mountSpy.count(), 1, kStartMs);
    QWidget* w = comp.surfaceWidget(mod, inst);
    QVERIFY(w != nullptr);
    w->show();  // A hidden widget gets no resize event, so its view no new size.

    const auto click = [&](QPoint at, Qt::MouseButton button) {
        proc.drainStatus();
        proc.statusAccum.clear();
        QMouseEvent press(QEvent::MouseButtonPress, at, at, button, button, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, at, at, button, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(w, &press);
        QApplication::sendEvent(w, &release);
    };
    const auto hoverAt = [&](QPoint at) {
        QMouseEvent move(QEvent::MouseMove, at, at, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(w, &move);
    };
    const auto pixel = [&](QPoint at) {
        const QImage frame = comp.lastFrame(mod, inst);
        return frame.valid(at) ? frame.pixel(at) : qRgba(0, 0, 0, 0);
    };
    const auto numbers = [](std::initializer_list<int> values) {
        std::string out;
        for (const int v : values) out += (out.empty() ? "" : ",") + std::to_string(v);
        return out;
    };

    if (what == QLatin1String("overlay")) {
        // Before the first configure: a view that looks at the overlay as it joins the window finds it at full size.
        QVERIFY2(proc.waitForStatusContains("joined overlay 0,0,800,600 window 800,600;"), proc.statusAccum.c_str());
    }

    // The size at the start, a larger and a smaller one: the overlay must follow both ways.
    for (const QSize size : {QSize(800, 600), QSize(1180, 780), QSize(420, 320)}) {
        const int wd = size.width();
        const int ht = size.height();
        w->resize(size);
        QTRY_COMPARE_WITH_TIMEOUT(comp.lastFrame(mod, inst).size(), size, 5000);

        if (what == QLatin1String("overlay")) {
            click({wd / 2, ht / 2}, Qt::LeftButton);
            const std::string sizes = "overlay " + numbers({0, 0, wd, ht}) + " window " + numbers({wd, ht}) + ";";
            QVERIFY2(proc.waitForStatusContains("page " + sizes), proc.statusAccum.c_str());
        } else if (what == QLatin1String("menu")) {
            // It opens where the click was, as wide as it asks, and is painted there.
            click({60, 60}, Qt::RightButton);
            QVERIFY2(proc.waitForStatusContains("menu 60,60,160,60;"), proc.statusAccum.c_str());
            QTRY_COMPARE_WITH_TIMEOUT(pixel({62, 62}), menuColor, 5000);
            QCOMPARE(pixel({217, 117}), menuColor);
            QCOMPARE(pixel({57, 57}), page);
            QCOMPARE(pixel({223, 123}), page);
            click({wd / 2, ht - 10}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("menu closed;"), proc.statusAccum.c_str());
        } else if (what == QLatin1String("menu in the corner")) {
            // It is pushed inside the surface.
            click({wd - 10, ht - 40}, Qt::RightButton);
            const std::string pushed = "menu " + numbers({wd - 160, ht - 60, 160, 60}) + ";";
            QVERIFY2(proc.waitForStatusContains(pushed), proc.statusAccum.c_str());
            QTRY_COMPARE_WITH_TIMEOUT(pixel({wd - 158, ht - 58}), menuColor, 5000);
            QCOMPARE(pixel({wd - 2, ht - 2}), menuColor);
            click({10, ht - 10}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("menu closed;"), proc.statusAccum.c_str());
        } else if (what == QLatin1String("menu at the cursor")) {
            // The view hears of a double click, and of the cursor's place.
            click({wd - 170, 80}, Qt::LeftButton);
            QThread::msleep(5);
            click({wd - 170, 80}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("double click;"), proc.statusAccum.c_str());
            QVERIFY2(
                proc.waitForStatusContains("menu " + numbers({wd - 170, 80, 160, 60}) + ";"), proc.statusAccum.c_str());
            QTRY_COMPARE_WITH_TIMEOUT(pixel({wd - 168, 82}), menuColor, 5000);
            click({10, ht - 10}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("menu closed;"), proc.statusAccum.c_str());
        } else if (what == QLatin1String("combo box")) {
            // At the bottom edge it opens its list above itself.
            click({wd - 60, ht - 15}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("list;"), proc.statusAccum.c_str());
            QTRY_COMPARE_WITH_TIMEOUT(pixel({wd - 118, ht - 118}), listColor, 5000);
            QCOMPARE(pixel({wd - 2, ht - 33}), listColor);
            click({10, ht - 10}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("list closed;"), proc.statusAccum.c_str());
        } else if (what == QLatin1String("tooltip")) {
            hoverAt({20, 10});
            QTRY_COMPARE_WITH_TIMEOUT(pixel({2, 32}), tipColor, 5000);
            QCOMPARE(pixel({97, 47}), tipColor);
            hoverAt({wd / 2, ht / 2});
            QTRY_COMPARE_WITH_TIMEOUT(pixel({2, 32}), page, 5000);
        } else {
            // A modal dialog is centred, dims all of the surface, and takes a click beside it from the page.
            click({wd / 2, ht / 2}, Qt::MiddleButton);
            QVERIFY2(proc.waitForStatusContains("dialog;"), proc.statusAccum.c_str());
            if (what == QLatin1String("open dialog")) {
                // It follows a resize.
                w->resize(900, 500);
                QTRY_COMPARE_WITH_TIMEOUT(comp.lastFrame(mod, inst).size(), QSize(900, 500), 5000);
            }
            const int right = w->width();
            const int bottom = w->height();
            QTRY_COMPARE_WITH_TIMEOUT(pixel({right / 2 - 98, bottom / 2 - 48}), dialogColor, 5000);
            QCOMPARE(pixel({right / 2 + 97, bottom / 2 + 47}), dialogColor);
            QCOMPARE(pixel({1, 1}), dimColor);
            QCOMPARE(pixel({right - 2, bottom - 2}), dimColor);
            click({5, bottom - 5}, Qt::LeftButton);
            QVERIFY2(proc.waitForStatusContains("dialog closed;"), proc.statusAccum.c_str());
            QTRY_COMPARE_WITH_TIMEOUT(pixel({1, bottom - 2}), page, 5000);
            QVERIFY2(proc.statusAccum.find("page ") == std::string::npos, proc.statusAccum.c_str());
        }
    }
    QVERIFY2(proc.statusAccum.find("refused_window=1") == std::string::npos, proc.statusAccum.c_str());
}

void TestFormAE2E::formAMouseIsAsInAnOrdinaryWindow_data()
{
    QTest::addColumn<MouseSteps>("steps");
    QTest::addColumn<QString>("outcome");
    // Whether the outcome depends on how fast the steps follow each other.
    QTest::addColumn<bool>("quick");

    MouseSteps farTap = clickAt({300, 120});
    farTap.insert(2, {QEvent::MouseMove, {340, 120}, Qt::NoButton});
    MouseSteps shakyTap = clickAt({300, 120});
    shakyTap.insert(2, {QEvent::MouseMove, {303, 120}, Qt::NoButton});
    MouseSteps longPress = clickAt({450, 120});
    longPress.insert(2, {QEvent::MouseMove, {453, 120}, Qt::NoButton});
    longPress.insert(3, MouseStep{});
    const auto twoButtons = [](QPoint at) {
        MouseSteps steps = clickAt(at);
        steps.insert(2, {QEvent::MouseButtonPress, at, Qt::RightButton});
        steps.append({QEvent::MouseButtonRelease, at, Qt::RightButton});
        return steps;
    };

    QTest::newRow("slider") << dragFrom({40, 40}, {200, 40}, 8) << "slider let go at 0.9;" << false;
    QTest::newRow("scroll bar") << dragFrom({210, 90}, {210, 170}, 8) << "bar let go" << false;
    QTest::newRow("list") << dragFrom({100, 260}, {100, 160}, 5) << "flick;" << true;
    QTest::newRow("text") << dragFrom({262, 30}, {550, 30}, 6) << "selected 'some words';" << false;
    QTest::newRow("word") << clickAt({280, 30}) + clickAt({280, 30}) << "selected 'some';" << false;
    QTest::newRow("tap") << clickAt({300, 120}) << "1 tap;" << false;
    QTest::newRow("shaky tap") << shakyTap << "1 tap;" << false;
    QTest::newRow("tap that becomes a drag") << farTap << "no tap;" << false;
    QTest::newRow("long press") << longPress << "1 long press;" << false;
    QTest::newRow("two buttons") << twoButtons({300, 250}) << "pressed 2 of 3;" << false;
    QTest::newRow("two taps at once") << twoButtons({450, 250}) << "tap left; 2 tap right;" << false;
    QTest::newRow("let go outside") << dragFrom({750, 450}, {850, 450}, 4) << "let go outside;" << false;
    QTest::newRow("box") << dragFrom({410, 330}, {510, 430}, 5) << "box let go at 500,420;" << false;
    QTest::newRow("box, too little to move it") << dragFrom({410, 330}, {413, 330}, 1) << "1 end;" << false;
    QTest::newRow("drawer") << dragFrom({3, 300}, {183, 300}, 9) << "drawer open;" << false;
    QTest::newRow("drawer, a short quick pull") << dragFrom({3, 300}, {83, 300}, 4) << "drawer open;" << true;
}

void TestFormAE2E::formAMouseIsAsInAnOrdinaryWindow()
{
    // The measure is Qt itself: a page in a view must say what it says in an ordinary window.
    QFETCH(MouseSteps, steps);
    QFETCH(const QString, outcome);
    QFETCH(const bool, quick);
    steps += clickAt({780, 580});  // The page says "end".

    const QString inWindow = saidInWindow(kMouseView, steps);
    QVERIFY2(inWindow.contains(outcome), qPrintable(inWindow));

    // The time between the steps counts for a quick gesture. A machine that is too slow for it does it again.
    for (;;) {
        HostedPage page;
        QVERIFY(page.open(kMouseView));
        QElapsedTimer sending;
        sending.start();
        play(page.window(), steps, [&page](const char* words) { (void)page.proc.waitForStatusContains(words); });
        if (quick && sending.elapsed() > 90) continue;
        QVERIFY2(page.proc.waitForStatusContains(" end;"), page.proc.statusAccum.c_str());
        QCOMPARE(page.said(), inWindow);
        break;
    }
}

void TestFormAE2E::formAHoverEndsAsThePointerLeaves()
{
    HostedPage page;
    QVERIFY(page.open(kHoverView));
    const std::string& heard = page.proc.statusAccum;
    QWindow* window = page.window();
    const QPoint beside(900, 500);

    QTest::mouseMove(window, {20, 10});
    QVERIFY2(page.says("row lit;"), heard.c_str());
    QTest::mouseMove(window, beside);
    QVERIFY2(page.says("row dark;"), heard.c_str());
    // Back to where it was.
    QTest::mouseMove(window, {20, 10});
    QVERIFY2(page.says("row lit;"), heard.c_str());
    page.leaveWindow();
    QVERIFY2(page.says("row dark;"), heard.c_str());
    page.enterWindow({20, 10});
    QVERIFY2(page.says("row lit;"), heard.c_str());

    QTest::mouseMove(window, {20, 110});
    QVERIFY2(page.says("tip;"), heard.c_str());
    QTest::mouseMove(window, beside);
    QVERIFY2(page.says("tip closed;"), heard.c_str());

    // An open menu stays, and its entry can be chosen.
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, {400, 100});
    QVERIFY2(page.says("menu at 400,100;"), heard.c_str());
    QTest::mouseMove(window, beside);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, {420, 120});
    QVERIFY2(page.proc.waitForStatusContains("menu closed;"), heard.c_str());
    QVERIFY2(heard.find("chosen;") < heard.find("menu closed;"), heard.c_str());

    // The window loses the pointer while a button is held. The view keeps it, and its drag goes on.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, {320, 320});
    QTest::mouseMove(window, {400, 400});
    QVERIFY2(page.says("box dragged;"), heard.c_str());
    page.leaveWindow();
    QTest::mouseMove(window, {420, 420});
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, {420, 420});
    QVERIFY2(page.proc.waitForStatusContains("box let go at 400,400;"), heard.c_str());
    QVERIFY2(heard.find("pointer out;") == std::string::npos, heard.c_str());

    // It goes on beside the view too, and there the pointer has left when the button is let go.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, {420, 420});
    QTest::mouseMove(window, {500, 450});
    QTest::mouseMove(window, beside);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, beside);
    QVERIFY2(page.proc.waitForStatusContains("box let go at 880,480;"), heard.c_str());
    QVERIFY2(page.proc.waitForStatusContains("pointer out;"), heard.c_str());
}

void TestFormAE2E::formAHoverEndsWhenLetGoOutsideTheWindow_data()
{
    QTest::addColumn<bool>("ownWindow");
    QTest::newRow("part of a window") << false;
    // A widget with a native window of its own does not hear a second time that the pointer has left.
    QTest::newRow("a window of its own") << true;
}

void TestFormAE2E::formAHoverEndsWhenLetGoOutsideTheWindow()
{
    QFETCH(const bool, ownWindow);
    HostedPage page;
    QVERIFY(page.open(kHoverView, ownWindow));
    const std::string& heard = page.proc.statusAccum;
    QWindow* window = page.window();
    const QPoint outside(1100, 500);

    // The window loses the pointer as it goes out with the button held, and the pointer does not come back.
    QTest::mouseMove(window, {320, 320});
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, {320, 320});
    QTest::mouseMove(window, {400, 400});
    QVERIFY2(page.says("box dragged;"), heard.c_str());
    page.leaveWindow();
    QTest::mouseMove(window, outside);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, outside);
    QVERIFY2(page.says("box let go at 1080,480;"), heard.c_str());
    QVERIFY2(page.says("pointer out;"), heard.c_str());
}

void TestFormAE2E::formAWheelIsAsInAnOrdinaryWindow_data()
{
    QTest::addColumn<MouseSteps>("steps");
    QTest::addColumn<QString>("outcome");

    const auto notch = [](const char* words) {
        return MouseSteps{
            {QEvent::Wheel, {100, 200}, Qt::NoButton, {0, -120}}, {QEvent::None, {}, Qt::NoButton, {}, words}};
    };
    // As a touchpad makes them. No turn is rounded or put together with another: a list would go further by it.
    MouseSteps smallSteps;
    for (int i = 0; i < 100; ++i) smallSteps.append({QEvent::Wheel, {500, 100}, Qt::NoButton, {0, -8}});
    MouseSteps backAndForth;
    for (int i = 0; i < 80; ++i) {
        backAndForth.append({QEvent::Wheel, {500, 100}, Qt::NoButton, {0, i % 2 == 0 ? -8 : 5}});
    }

    QTest::newRow("notch by notch") << notch("1 list rests") + notch("2 list rests") + notch("3 list rests")
                                    << "3 list rests at ";
    QTest::newRow("after a click") << clickAt({100, 200}) + notch("1 list rests") + notch("2 list rests")
                                   << "2 list rests at ";
    const MouseSteps bothWays{
        {QEvent::Wheel, {300, 100}, Qt::NoButton, {-120, -120}}, {QEvent::None, {}, Qt::NoButton, {}, "sheet rests"}};
    QTest::newRow("both ways") << bothWays << "1 sheet rests at ";
    QTest::newRow("small steps") << smallSteps << "6 turned by -720 in 90;";
    QTest::newRow("back and forth") << backAndForth << "1 turned by -120 in 80;";
}

void TestFormAE2E::formAWheelIsAsInAnOrdinaryWindow()
{
    QFETCH(MouseSteps, steps);
    QFETCH(const QString, outcome);
    steps += clickAt({780, 580});  // The page says "end".

    const QString inWindow = saidInWindow(kWheelView, steps);
    QVERIFY2(inWindow.contains(outcome), qPrintable(inWindow));

    HostedPage page;
    QVERIFY(page.open(kWheelView));
    play(page.window(), steps, [&page](const char* words) { (void)page.proc.waitForStatusContains(words); });
    QVERIFY2(page.proc.waitForStatusContains(" end;"), page.proc.statusAccum.c_str());
    QCOMPARE(page.said(), inWindow);
}

void TestFormAE2E::formAWheelScrollsTheViewThatThePointerCameInto()
{
    HostedPage page;
    QVERIFY(page.open(kWheelView));
    page.enterWindow({100, 200});  // It does not move after that.
    turnWheel(page.window(), {100, 200}, {0, -120});
    QVERIFY2(page.says("1 list rests at "), page.proc.statusAccum.c_str());
}

void TestFormAE2E::formAWheelTakesEachTurnOfABurst()
{
    HostedPage page;
    QVERIFY(page.open(kWheelView));
    // Sideways and then down, within a millisecond or two.
    turnWheel(page.window(), {300, 100}, {-120, 0});
    turnWheel(page.window(), {300, 100}, {0, -120});
    QVERIFY2(page.says("1 sheet rests at 72,72;"), page.proc.statusAccum.c_str());
}

// The numbers and signs are those of a German keyboard.
void TestFormAE2E::formAKeysAreAsInAnOrdinaryWindow_data()
{
    QTest::addColumn<KeySteps>("steps");
    QTest::addColumn<QString>("hears");
    const KeySteps a = typed(Qt::Key_A, 38, 'a', "a");
    const auto row = [](const char* name, const KeySteps& steps, const char* hears) {
        QTest::newRow(name) << steps << QString::fromUtf8(hears);
    };
    row("a letter that only this layout has", typed(Qt::Key_Odiaeresis, 47, 0xf6, "ö"), "text ö;");
    row("a sign by AltGr", whileHeld(Qt::Key_AltGr, 108, 0xfe03, Qt::NoModifier, typed(Qt::Key_At, 24, '@', "@")),
        "text @;");
    row("a capital by Shift", withShift(typed(Qt::Key_A, 38, 'A', "A", Qt::ShiftModifier)), "text A;");
    row("a capital by Caps Lock", typed(Qt::Key_CapsLock, 66, 0xffe5, "") + typed(Qt::Key_A, 38, 'A', "A"), "text A;");
    KeySteps longA = a;
    for (int i = 0; i < 2; ++i) {
        longA.insert(1, {QEvent::KeyPress, Qt::Key_A, 38, 'a', QStringLiteral("a"), {}, true});
        longA.insert(1, {QEvent::KeyRelease, Qt::Key_A, 38, 'a', QStringLiteral("a"), {}, true});
    }
    row("a key held down", longA, "text aaa;");
    row("undo, by the key that says Z", a + withCtrl(typed(Qt::Key_Z, 29, 'z', "\x1a", Qt::ControlModifier)), "text ;");
    row("copy and paste, on a Russian keyboard",
        a
            + withCtrl(typed(Qt::Key_A, 38, 0x6c6, "\x01", Qt::ControlModifier)
                + typed(Qt::Key_C, 54, 0x6d3, "\x03", Qt::ControlModifier))
            + typed(Qt::Key_End, 115, 0xff57, "") + withCtrl(typed(Qt::Key_V, 55, 0x6cd, "\x16", Qt::ControlModifier)),
        "text aa;");
    row("a shortcut", withCtrl(typed(Qt::Key_F, 41, 'f', "\x06", Qt::ControlModifier)), "find;");
    // Where the layout needs Shift for a "+", this is the way: "Ctrl++" does not start in a view there (profile, §9).
    row("a shortcut, by the number pad",
        withCtrl(typed(Qt::Key_Plus, 86, 0xffab, "+", Qt::ControlModifier | Qt::KeypadModifier)), "larger;");
    row("keys without a letter", typed(Qt::Key_PageDown, 117, 0xff56, "") + typed(Qt::Key_F5, 71, 0xffc2, ""),
        "down 16777268/0");
    row("the number pad", typed(Qt::Key_5, 84, 0xffb5, "5", Qt::KeypadModifier), "down 53/536870912 \"5\"");
    row("Tab, and back",
        typed(Qt::Key_Tab, 23, 0xff09, "\t") + withShift(typed(Qt::Key_Backtab, 23, 0xfe20, "", Qt::ShiftModifier)),
        "second field false;");
}

void TestFormAE2E::formAKeysAreAsInAnOrdinaryWindow()
{
    QFETCH(const KeySteps, steps);
    QFETCH(const QString, hears);
    const auto act = [&steps](QWindow* window) {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, {700, 300});
        type(window, steps);
        play(window, clickAt({780, 580}), {});
    };
    const QString asked = saidInWindow(kKeyView, [&](QWindow* window, const auto& waitFor) {
        act(window);
        waitFor("end;");
    });
    QVERIFY2(asked.contains(hears), qPrintable(asked));

    HostedPage page;
    QLineEdit embedders(&page.frame);  // Tab stays in the view.
    embedders.setGeometry(850, 100, 100, 40);
    QVERIFY(page.open(kKeyView));
    act(page.window());
    QVERIFY2(page.proc.waitForStatusContains("end;"), page.proc.statusAccum.c_str());
    QCOMPARE(page.said(), asked);
}

// What takes a person without a mouse out of a view rests on this. The view has a shortcut of its own for Ctrl+F.
void TestFormAE2E::formATheEmbeddersShortcutsComeFirst()
{
    HostedPage page;
    QStringList taken;
    for (const QString& keys : {QStringLiteral("F6"), QStringLiteral("Ctrl+F")}) {
        auto* shortcut = new QShortcut(QKeySequence(keys), &page.frame);
        connect(shortcut, &QShortcut::activated, this, [&taken, keys] { taken << keys; });
    }
    QVERIFY(page.open(kKeyView));
    QTest::mouseClick(page.window(), Qt::LeftButton, Qt::NoModifier, {700, 300});
    type(page.window(),
        typed(Qt::Key_F6, 72, 0xffc3, "") + withCtrl(typed(Qt::Key_F, 41, 'f', "\x06", Qt::ControlModifier))
            + typed(Qt::Key_A, 38, 'a', "a"));
    play(page.window(), clickAt({780, 580}), {});
    QVERIFY2(page.proc.waitForStatusContains("end;"), page.proc.statusAccum.c_str());
    QCOMPARE(taken, (QStringList{QStringLiteral("F6"), QStringLiteral("Ctrl+F")}));
    const QString heard = page.said();
    QVERIFY2(heard.contains(QStringLiteral("text a;")), qPrintable(heard));
    for (const QString& key : {QString::number(Qt::Key_F6), QString::number(Qt::Key_F), QStringLiteral("find")})
        QVERIFY2(!heard.contains(QLatin1Char(' ') + key), qPrintable(heard));
}

// Qt composes only in a field that takes input methods, and an app's field is none to it: what is typed there reaches
// no input method.
void TestFormAE2E::formADeadKeys_data()
{
    QTest::addColumn<QByteArray>("variable");
    QTest::addColumn<KeySteps>("steps");
    QTest::addColumn<QString>("hears");
    const KeySteps acute = typed(Qt::Key_Dead_Acute, 21, 0xfe51, "");
    const KeySteps compose = typed(Qt::Key_Multi_key, 135, 0xff20, "");
    const KeySteps c = typed(Qt::Key_C, 54, 'c', "c");
    const KeySteps o = typed(Qt::Key_O, 32, 'o', "o");
    const auto row = [](const char* name, const char* variable, const KeySteps& steps, const char* hears) {
        QTest::newRow(name) << QByteArray(variable) << steps << QString::fromUtf8(hears);
    };
    row("accent and letter", "LC_ALL=de_DE.UTF-8", acute + typed(Qt::Key_E, 26, 'e', "e"),
        "1 down 69/0 \"é\"; 2 text é; 3 up 69;");
    row("accent and capital", "LC_ALL=de_DE.UTF-8",
        acute + withShift(typed(Qt::Key_E, 26, 'E', "E", Qt::ShiftModifier)),
        "1 down 16777248/33554432 \"\"; 2 down 69/33554432 \"É\"; 3 text É; 4 up 69; 5 up 16777248;");
    row("accent and a letter without one", "LC_ALL=de_DE.UTF-8", acute + typed(Qt::Key_T, 28, 't', "t"),
        "1 down 84/0 \"t\"; 2 text t; 3 up 84;");
    row("the Compose key", "LC_ALL=de_DE.UTF-8", compose + o + o, "1 down 79/0 \"°\"; 2 text °; 3 up 79;");
    row("in Brazil", "LC_ALL=pt_BR.UTF-8", acute + c, "1 down 67/0 \"ç\"; 2 text ç; 3 up 67;");
    row("in Germany", "LC_ALL=de_DE.UTF-8", acute + c, "1 down 67/0 \"ć\"; 2 text ć; 3 up 67;");
    row("a language that has no table", "LC_ALL=xx_XX.UTF-8", acute + c, "1 down 67/0 \"ć\"; 2 text ć; 3 up 67;");
    row("no table at all", "XLOCALEDIR=/nowhere", acute + c,
        "1 down 16781905/0 \"\"; 2 up 16781905; 3 down 67/0 \"c\"; 4 text c; 5 up 67;");
}

void TestFormAE2E::formADeadKeys()
{
    QFETCH(const QByteArray, variable);
    QFETCH(const KeySteps, steps);
    QFETCH(const QString, hears);
    const QByteArray name = variable.first(variable.indexOf('='));
    const QByteArray before = qgetenv(name);
    const auto putBack = qScopeGuard([&] { before.isNull() ? qunsetenv(name) : qputenv(name, before); });
    qputenv(name, variable.sliced(name.size() + 1));
    HostedPage page;
    QVERIFY(page.open(kKeyView));
    QTest::mouseClick(page.window(), Qt::LeftButton, Qt::NoModifier, {700, 300});
    type(page.window(), steps);
    play(page.window(), clickAt({780, 580}), {});
    QVERIFY2(page.proc.waitForStatusContains("end;"), page.proc.statusAccum.c_str());
    QCOMPARE(page.said().section(QLatin1Char(' '), 0, -3), hears);
}

// Ctrl was pressed before the view had the keyboard, and the wheel turns in a view that does not have it.
void TestFormAE2E::formAClicksComeWithTheHeldKeys()
{
    HostedPage page;
    QVERIFY(page.open(kKeyView));
    const QPoint at{100, 200};
    QTest::mouseMove(page.window(), at);
    turnWheel(page.window(), at, {0, -120}, Qt::ControlModifier);
    QTest::mouseClick(page.window(), Qt::LeftButton, Qt::ControlModifier, at);
    QTest::mouseClick(page.window(), Qt::LeftButton, Qt::ShiftModifier, at);
    QTest::mouseClick(page.window(), Qt::LeftButton, Qt::NoModifier, at);
    QVERIFY2(page.proc.waitForStatusContains("4 "), page.proc.statusAccum.c_str());
    QCOMPARE(page.said(), QStringLiteral("1 wheel 67108864; 2 click 67108864; 3 click 33554432; 4 click 0;"));
}

void TestFormAE2E::formAInputForAViewThatHasJustEnded_data()
{
    QTest::addColumn<QEvent::Type>("type");
    QTest::newRow("move") << QEvent::MouseMove;
    QTest::newRow("press") << QEvent::MouseButtonPress;
    QTest::newRow("release") << QEvent::MouseButtonRelease;
    QTest::newRow("wheel") << QEvent::Wheel;
    QTest::newRow("key") << QEvent::KeyPress;
    QTest::newRow("leave") << QEvent::Leave;
}

void TestFormAE2E::formAInputForAViewThatHasJustEnded()
{
    QFETCH(const QEvent::Type, type);
    HostedPage page;
    QVERIFY(page.open(kWheelView));
    QWindow* window = page.window();
    // The pointer rests there: for a press at another place Qt sends a move first.
    const QPoint at{100, 200};
    QTest::mouseMove(window, at);
    if (type == QEvent::KeyPress) QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at);
    if (type == QEvent::MouseButtonRelease) QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at);

    // The compositor finds out as it sends this, and its widget goes in the middle of its own event.
    page.proc.kill();
    if (type == QEvent::MouseMove) QTest::mouseMove(window, {110, 210});
    if (type == QEvent::MouseButtonPress) QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at);
    if (type == QEvent::MouseButtonRelease) QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at);
    if (type == QEvent::Wheel) turnWheel(window, at, {-120, -120});
    if (type == QEvent::KeyPress) QTest::keyClick(window, Qt::Key_A);
    if (type == QEvent::Leave) page.leaveWindow();
    QTRY_VERIFY(page.comp.surfaceWidget(page.mod, page.inst) == nullptr);
}

// The person said "Save" on a file that exists, and Qt runs an event loop of its own for the question. No bad will is
// needed: an app that crashes just then ends its dialog too.
void TestFormAE2E::formAViewMayCrashWhileItsDialogAsks()
{
    HostedPage page;
    QVERIFY(page.open(kWheelView));
    QFile old(page.dir.filePath(QStringLiteral("e2e-out.txt")));
    QVERIFY(old.open(QIODevice::WriteOnly));
    page.host.setActiveView(page.mod, page.inst);
    page.proc.sendCmd("save");
    QPointer<QFileDialog> dialog;
    QTRY_VERIFY((dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())));
    dialog->setDirectory(page.dir.path());

    bool asked = false;
    QTimer look;
    connect(&look, &QTimer::timeout, this, [&] {
        if (asked || qobject_cast<QMessageBox*>(QApplication::activeModalWidget()) == nullptr) return;
        asked = true;
        page.proc.kill();
    });
    look.start(10);
    QTest::mouseClick(dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save), Qt::LeftButton);
    QTRY_VERIFY(asked);
    QTRY_VERIFY(!dialog);
    QVERIFY(QApplication::activeModalWidget() == nullptr);
    QVERIFY(page.takesTheNext());
}

void TestFormAE2E::formAViewEndedByAListener_data()
{
    QTest::addColumn<QString>("when");
    QTest::addColumn<bool>("waits");
    QTest::newRow("as it is mounted") << QStringLiteral("mounted") << false;
    QTest::newRow("as it is mounted, and waits") << QStringLiteral("mounted") << true;
    QTest::newRow("as a frame arrives") << QStringLiteral("frame") << false;
    QTest::newRow("as a frame arrives, and waits") << QStringLiteral("frame") << true;
    QTest::newRow("as it gets the focus") << QStringLiteral("focus") << false;
    QTest::newRow("as it gets the focus, and waits") << QStringLiteral("focus") << true;
    QTest::newRow("as it ends") << QStringLiteral("unmounted") << false;
}

void TestFormAE2E::formAViewEndedByAListener()
{
    QFETCH(const QString, when);
    QFETCH(const bool, waits);
    bool stayed = true;
    HostedPage page;
    QStringList heard;
    QPointer<QWidget> widget;
    const auto hears = [&](const QString& what) {
        heard.append(what);
        if (what != when) return;
        if (when == QLatin1String("mounted") && !waits) {
            // As Basecamp does it: the view has gone, and the embedder hears of it by a write to its channel.
            page.proc.kill();
            page.host.setActiveView(page.mod, page.inst);
        } else {
            page.comp.detachClient(page.mod, page.inst);
        }
        if (waits) {
            // As a dialog's exec() does it. The header asks for no loop here; the widget is in use all the same until
            // this returns.
            QEventLoop loop;
            QTimer::singleShot(50, &loop, &QEventLoop::quit);
            loop.exec();
            stayed = !widget.isNull();
        }
    };
    auto listener = std::make_unique<QObject>();
    connect(&page.comp, &FormACompositor::viewSurfaceMounted, listener.get(),
        [&](const QString&, const QString&, QWidget* w) {
            widget = w;
            hears(QStringLiteral("mounted"));
        });
    connect(&page.comp, &FormACompositor::viewSurfaceUnmounted, listener.get(),
        [&] { hears(QStringLiteral("unmounted")); });
    // Whoever hears of it after that still finds the names and the widget.
    connect(&page.comp, &FormACompositor::viewSurfaceMounted, listener.get(),
        [&](const QString& mod, const QString& inst, QWidget* w) {
            w->setParent(&page.frame);
            heard.append(mod + QLatin1Char('/') + inst);
        });
    if (when == QLatin1String("frame")) {
        connect(&page.comp, &FormACompositor::viewFrameUpdated, listener.get(), [&] { hears(when); });
    }

    std::function<void()> act = [] {};
    if (when == QLatin1String("mounted") || when == QLatin1String("frame")) {
        QVERIFY(page.start(kWheelView));
    } else {
        QVERIFY(page.open(kWheelView));
        page.view->clearFocus();  // It got the focus with the window.
    }
    if (when == QLatin1String("focus")) {
        connect(qApp, &QApplication::focusChanged, listener.get(), [&](QWidget*, QWidget* now) {
            if (now != nullptr && now == widget) hears(when);
        });
        act = [&page] { QTest::mouseClick(page.window(), Qt::LeftButton, Qt::NoModifier, {100, 200}); };
    }
    if (when == QLatin1String("unmounted")) {
        act = [&page] {
            page.proc.kill();
            QTest::mouseMove(page.window(), {110, 210});  // The compositor hears of it by its own write.
        };
    }
    QTimer::singleShot(0, listener.get(), act);
    QVERIFY(runUntil([&] { return heard.contains(QLatin1String("unmounted")) && widget.isNull(); }));
    QVERIFY(stayed);
    QVERIFY(page.comp.surfaceWidget(page.mod, page.inst) == nullptr);

    QStringList expected{QStringLiteral("mounted"), QStringLiteral("page/inst_page")};
    if (when == QLatin1String("frame") || when == QLatin1String("focus")) expected.append(when);
    expected.append(QStringLiteral("unmounted"));
    QCOMPARE(heard, expected);

    listener.reset();
    QVERIFY(page.takesTheNext());
}

void TestFormAE2E::formAViewThatReadsNothingMore()
{
    HostedPage page;
    QVERIFY(page.open(kWheelView));
    QStringList heard;
    auto listener = std::make_unique<QObject>();
    connect(&page.comp, &FormACompositor::viewFrameUpdated, listener.get(),
        [&](const QString& mod) { heard.append(mod + QStringLiteral(" frame")); });
    connect(&page.comp, &FormACompositor::viewSurfaceUnmounted, listener.get(),
        [&](const QString& mod) { heard.append(mod + QStringLiteral(" ended")); });

    // The answer to the frame cannot be written, and the view ends: after the frame, not in the middle of it.
    page.proc.sendCmd("deaf");
    QTRY_VERIFY(page.comp.surfaceWidget(page.mod, page.inst) == nullptr);
    QTRY_VERIFY(heard.size() > 1);
    QCOMPARE(heard.takeLast(), QStringLiteral("page ended"));
    QCOMPARE(heard.takeLast(), QStringLiteral("page frame"));

    listener.reset();
    QVERIFY(page.takesTheNext());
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
        QTRY_COMPARE_WITH_TIMEOUT(connSpy.count(), 1, kStartMs);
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
