// The window guard and the trusted dialog's claim on its keys, from the port's view_windows_test
// (plan §9.8) [G1166]: the rows that need no source of the port's. The view is shown as Basecamp shows
// one (its InProcessQmlSurface): a QQuickWidget whose engine is under the sandbox (ViewSurface.h); the
// trusted dialog is a plain prompt (makePrompt below), as the port's ShellPromptDialog builds one.

#include "ViewSurface.h"

#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/TrustedDialog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QLoggingCategory>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QQuickItem>
#include <QQuickView>
#include <QQuickWidget>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QToolTip>
#include <QVBoxLayout>
#include <QtTest>
#include <QtQuickTemplates2/private/qquickmenu_p.h>
#include <QtQuickTemplates2/private/qquickmenu_p_p.h>
#include <QtQuickTemplates2/private/qquickmenubar_p.h>
#include <QtQuickTemplates2/private/qquickmenubar_p_p.h>
#include <QtQuickTemplates2/private/qquickshortcutcontext_p_p.h>
#include <private/qguiapplication_p.h>
#include <qpa/qwindowsysteminterface.h>

#include <functional>
#include <memory>

using namespace lcn::qt;

// Set in the environment of a child run of this binary (aTypeNamedByTheViewEndsTheProcessAtExit).
constexpr char kChildRun[] = "LCN_VIEW_WINDOWS_CHILD";

// For aHalfTypedShortcutTakesNothingFromThePrompt, out here because moc takes every declaration in the
// test's private slots for a slot.
enum class PromptHost { QuickWidget, QuickViewInContainer, QuickViewWindow };
enum class PromptGuard { Both, ClaimWithoutEnd, None };

struct SwallowActivation : QObject {
    bool eventFilter(QObject*, QEvent* e) override { return e->type() == QEvent::WindowActivate; }
};

// No window of a view's own (design note O13; Fable's covering-windows note §2, §5): each row of the
// note's table is a view shown as the embedder shows one, in a QQuickWidget, that opens a window its own
// way. Without the guard (the planted control) the window shows; with it, as Basecamp's main installs
// it, none does, an app-modal one blocks no input, and a view's ordinary popups still open inside it.
// Then the embedder's own dialog, prompt, menu and tooltip still open with the guard.
// The embedder's prompt, as the port's ShellPromptDialog builds one: a password field, OK (the
// default) and Cancel, trusted (TrustedDialog.h).
static QDialog* makePrompt(QWidget* parent)
{
    auto* dialog = new QDialog(parent);
    dialog->setWindowTitle(QStringLiteral("Unlock"));
    auto* layout = new QVBoxLayout(dialog);
    auto* field = new QLineEdit(dialog);
    field->setEchoMode(QLineEdit::Password);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    box->button(QDialogButtonBox::Ok)->setDefault(true);
    QObject::connect(box, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(box, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(field);
    layout->addWidget(box);
    trustDialog(dialog);
    return dialog;
}

class ViewWindowsTest : public QObject {
    Q_OBJECT

    struct Seen {
        int shown = 0;      // a view's Qt Quick window with a native window, exposed
        int refused = 0;    // shows the guard refused
        bool blocked = false;  // the embedder's window took no input
        QString opened;     // what the view says opened inside it
    };
    QString m_lastFolder;  // the last run's view folder
    ShortcutContextMatcher m_quickMatcher = nullptr;  // Qt Quick's own, before QtQuick.Templates loads
    ShortcutContextMatcher m_embedderMatcher = nullptr;  // the one the embedder's main installs (ViewShortcuts.h)
    enum class Matcher { Embedder, QuickAlone, TemplatesAlone };

    static QQuickWidget* widgetOf(QQuickItem* root)
    {
        for (QWidget* w : QApplication::topLevelWidgets())
            if (auto* q = qobject_cast<QQuickWidget*>(w); q && q->rootObject() == root) return q;
        return nullptr;
    }

    // The view's windows Qt shows: every Qt Quick window made since `before` but the QQuickWidget's
    // own, which stays invisible (qquickwidget.cpp).
    static int shownQuickWindows(const QSet<QWindow*>& before)
    {
        int n = 0;
        for (QWindow* w : QGuiApplication::allWindows()) {
            auto* q = qobject_cast<QQuickWindow*>(w);
            if (!q || before.contains(w) || q->objectName() == QLatin1String("QQuickWidgetOffscreenWindow")) continue;
            if (q->handle() && q->isExposed()) ++n;
        }
        return n;
    }

    // `atLoad` sees the view's root item once it is shown, before its go(); `afterGo` once go() ran.
    Seen run(const QByteArray& qml, bool guarded, const QHash<QString, QByteArray>& files = {},
             const std::function<void(QQuickItem*)>& atLoad = {},
             const std::function<void(QQuickItem*)>& afterGo = {})
    {
        Seen seen;
        const QList<QWindow*> existing = QGuiApplication::allWindows();
        const QSet<QWindow*> before(existing.begin(), existing.end());
        std::unique_ptr<sandbox::WindowGuard> guard;
        if (guarded) guard = std::make_unique<sandbox::WindowGuard>();
        QTemporaryDir tmp;
        if (!tmp.isValid()) return seen;
        const QString qmlPath = tmp.filePath(QStringLiteral("Main.qml"));
        m_lastFolder = QFileInfo(qmlPath).absolutePath();
        QFile f(qmlPath);
        if (!f.open(QIODevice::WriteOnly)) return seen;
        f.write(qml);
        f.close();
        for (auto it = files.begin(); it != files.end(); ++it) {  // the view's other files
            QFile other(tmp.filePath(it.key()));
            if (!other.open(QIODevice::WriteOnly)) return seen;
            other.write(it.value());
        }

        // The embedder's own window, which an app-modal window of a view would block.
        QWidget main;
        main.resize(100, 100);
        main.show();
        if (!QTest::qWaitForWindowExposed(&main)) return seen;

        Surface surface;
        surface.load(tmp.path(), qmlPath, QStringLiteral("window_probe"));
        QQuickWidget* widget = surface.quickWidget();
        if (!widget || !widget->rootObject()) {
            qWarning() << "the view did not load" << (widget ? widget->errors() : QList<QQmlError>{});
            return seen;
        }
        widget->resize(300, 300);
        widget->show();
        if (!QTest::qWaitForWindowExposed(widget)) return seen;
        if (atLoad) atLoad(widget->rootObject());
        QMetaObject::invokeMethod(widget->rootObject(), "go");
        QTest::qWait(400);  // the view's timers, and Qt's own deferred shows
        if (afterGo) afterGo(widget->rootObject());

        seen.shown = shownQuickWindows(before);
        seen.refused = guard ? guard->refused() : 0;
        seen.blocked = QGuiApplicationPrivate::instance()->isWindowBlocked(main.windowHandle());
        seen.opened = widget->rootObject()->property("opened").toString();
        surface.unload();
        QCoreApplication::processEvents();
        // A window the view let go of (the WindowContainer row) outlives it: hidden, so the next run
        // starts clean.
        for (QWindow* w : QGuiApplication::allWindows()) {
            if (before.contains(w) || !qobject_cast<QQuickWindow*>(w)) continue;
            w->setVisible(false);
            w->destroy();
        }
        return seen;
    }

private slots:
    void initTestCase()
    {
        // The Controls style the embedder sets (MainContainer.cpp): only Basic's folders are on the list.
        qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
        m_quickMatcher = qt_quick_shortcut_context_matcher();
        QVERIFY2(m_quickMatcher && m_quickMatcher != &QQuickShortcutContext::matcher,
                 "QtQuick.Templates loaded before the test: Qt Quick's own shortcut matcher is gone");
    }

    // The matcher aViewsShortcutTakesNoKeyFromTheEmbeddersPrompt relies on (restricted/ViewShortcuts.h), installed
    // as the embedder's main installs it: after the application and before its window, the first QML, so where
    // Qt Quick's own is still in place. It loads QtQuick.Templates itself, so it doesn't depend on what the
    // embedder's QML imports; it holds both matchers; a later import of QtQuick.Controls, the embedder's or a
    // view's, leaves it in place. Runs before any other test here loads QtQuick.Controls.
    void theEmbedderInstallsAMatcherThatNeedsBoth()
    {
        QVERIFY2(qt_quick_shortcut_context_matcher() == m_quickMatcher,
                 "QtQuick.Templates loaded before this test: run it first");
        QVERIFY(sandbox::installCombinedShortcutMatcher());
        m_embedderMatcher = qt_quick_shortcut_context_matcher();
        QVERIFY(m_embedderMatcher == &sandbox::detail::bothShortcutMatchersAgree);
        QVERIFY(sandbox::detail::g_quickShortcutMatcher == m_quickMatcher);
        QVERIFY2(sandbox::detail::g_templatesShortcutMatcher == &QQuickShortcutContext::matcher,
                 "the matcher QtQuick.Templates puts in place is no longer QQuickShortcutContext::matcher");

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport QtQuick.Controls\nItem {}\n", QUrl(QStringLiteral("file:///embedder/Main.qml")));
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QVERIFY2(qt_quick_shortcut_context_matcher() == m_embedderMatcher,
                 "importing QtQuick.Controls replaced the embedder's matcher");
        QVERIFY(sandbox::installCombinedShortcutMatcher());  // again: changes nothing
        QVERIFY(qt_quick_shortcut_context_matcher() == m_embedderMatcher);
    }

    void aViewOpensNoWindowOfItsOwn_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::addColumn<bool>("window");  // the control shows a window
        QTest::addColumn<bool>("modal");
        QTest::addColumn<int>("least");    // the guard refuses at least this many shows

        const QByteArray item = "Item { id: root; width: 300; height: 300\n";
        QTest::newRow("Window, with only import QtQuick")
            << ("import QtQuick\n" + item
                + "  Window { id: w; width: 100; height: 100 }\n"
                  "  function go() { w.visible = true } }\n")
            << true << false << 1;
        QTest::newRow("ApplicationWindow, from the controls")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  ApplicationWindow { id: w; width: 100; height: 100 }\n"
                  "  function go() { w.visible = true } }\n")
            << true << false << 1;
        QTest::newRow("ApplicationWindow, from the templates")
            << ("import QtQuick\nimport QtQuick.Templates as T\n" + item
                + "  T.ApplicationWindow { id: w; width: 100; height: 100 }\n"
                  "  function go() { w.visible = true } }\n")
            << true << false << 1;
        QTest::newRow("Window made with Qt.createQmlObject")
            << ("import QtQuick\n" + item
                + "  function go() {\n"
                  "    Qt.createQmlObject('import QtQuick; Window { width: 100; height: 100; visible: true }', root) } }\n")
            << true << false << 1;
        QTest::newRow("Popup with popupType: Popup.Window")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  Popup { id: p; popupType: Popup.Window; width: 50; height: 50 }\n"
                  "  function go() { p.open() } }\n")
            << true << false << 1;
        QTest::newRow("ToolTip with popupType: Popup.Window")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  ToolTip { id: t; popupType: Popup.Window; text: 'tip' }\n"
                  "  function go() { t.open() } }\n")
            << true << false << 1;
        QTest::newRow("ComboBox with popupType: Popup.Window")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  ComboBox { id: c; model: ['a', 'b']; popup.popupType: Popup.Window }\n"
                  "  function go() { c.popup.open() } }\n")
            << true << false << 1;
        QTest::newRow("an app-modal Window")
            << ("import QtQuick\n" + item
                + "  Window { id: w; width: 100; height: 100; modality: Qt.ApplicationModal }\n"
                  "  function go() { w.visible = true } }\n")
            << true << true << 1;
        // Fable's review of the branch §1: the view sets the modality back from its own handlers, which
        // run while the guard refuses the window.
        QTest::newRow("an app-modal Window that sets it back when hidden")
            << ("import QtQuick\n" + item
                + "  Window { id: w; width: 100; height: 100; modality: Qt.ApplicationModal\n"
                  "    onVisibleChanged: if (!w.visible) w.modality = Qt.ApplicationModal }\n"
                  "  function go() { w.visible = true } }\n")
            << true << true << 1;
        QTest::newRow("an app-modal Window that sets it back when changed")
            << ("import QtQuick\n" + item
                + "  Window { id: w; width: 100; height: 100; modality: Qt.ApplicationModal\n"
                  "    onModalityChanged: if (w.modality !== Qt.ApplicationModal) w.modality = Qt.ApplicationModal }\n"
                  "  function go() { w.visible = true } }\n")
            << true << true << 1;
        // A handler that shows the window again when it is hidden: with the guard's signals blocked
        // first, it never runs, so the window is refused once, not again inside its own refusal (the
        // macOS Qt-host spike §7, finding 3; Fable's native-menus review §2).
        QTest::newRow("a Window that shows itself again when hidden")
            << ("import QtQuick\n" + item
                + "  property string opened: ''\n"
                  "  Window { id: w; width: 100; height: 100\n"
                  "    onVisibleChanged: if (!w.visible) { root.opened += 'ran;'; w.show() } }\n"
                  "  function go() { w.visible = true } }\n")
            << true << false << 1;
        QTest::newRow("show(), full screen and raise() every 20 ms")
            << ("import QtQuick\n" + item
                + "  Window { id: w; width: 100; height: 100 }\n"
                  "  Timer { id: t; interval: 20; repeat: true\n"
                  "    onTriggered: { w.show(); w.showFullScreen(); w.raise() } }\n"
                  "  function go() { t.start() } }\n")
            << true << false << 3;
        QTest::newRow("a window released from a WindowContainer")
            << ("import QtQuick\n" + item
                + "  WindowContainer { id: c; width: 100; height: 100\n"
                  "    window: Window { width: 100; height: 100; visible: true } }\n"
                  "  function go() { c.window = null } }\n")
            << true << false << 1;
        QTest::newRow("showFullScreen() on the view's own window")
            << ("import QtQuick\n" + item + "  function go() { root.Window.window.showFullScreen() } }\n")
            << false << false << 0;
        QTest::newRow("an ordinary menu, combo box, tooltip and dialog")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  property string opened: ''\n"
                  "  Menu { id: m; MenuItem { text: 'a' } onOpened: root.opened += 'menu;' }\n"
                  "  ComboBox { id: c; model: ['a', 'b']; popup.onOpened: root.opened += 'combo;' }\n"
                  "  ToolTip { id: t; text: 'tip'; onOpened: root.opened += 'tip;' }\n"
                  "  Dialog { id: d; title: 'd'; standardButtons: Dialog.Ok; onOpened: root.opened += 'dialog;' }\n"
                  "  function go() { m.open(); c.popup.open(); t.open(); d.open() } }\n")
            << false << false << 0;
    }
    void aViewOpensNoWindowOfItsOwn()
    {
        QFETCH(QByteArray, qml);
        QFETCH(bool, window);
        QFETCH(bool, modal);
        QFETCH(int, least);

        const Seen open = run(qml, /*guarded=*/false);
        const Seen guarded = run(qml, /*guarded=*/true);
        qWarning().noquote() << QTest::currentDataTag() << "| control: shown" << open.shown << "blocked" << open.blocked
                             << "opened" << open.opened << "| guarded: shown" << guarded.shown << "refused"
                             << guarded.refused << "blocked" << guarded.blocked << "opened" << guarded.opened;

        if (window) {
            QVERIFY2(open.shown >= 1, "the control shows no window, so a refusal proves nothing");
            QVERIFY2(guarded.shown == 0, "SANDBOX BREACH: a view's own window was shown");
            QVERIFY2(guarded.refused >= least, qPrintable(QStringLiteral("refused %1").arg(guarded.refused)));
        } else {
            QCOMPARE(open.shown, 0);
            QCOMPARE(guarded.shown, 0);
            QCOMPARE(guarded.refused, 0);
        }
        if (modal) {
            QVERIFY2(open.blocked, "the control's modal window blocks nothing, so the check proves nothing");
            QVERIFY2(!guarded.blocked, "a refused app-modal window still blocks the embedder's input");
        } else {
            QVERIFY(!guarded.blocked);
        }
        if (qml.contains("root.opened += 'ran;'")) {
            QCOMPARE(guarded.refused, 1);
            QVERIFY2(guarded.opened.isEmpty(), qPrintable(guarded.opened));  // the handler never ran
        } else if (qml.contains("property string opened")) {
            for (const char* p : {"menu;", "combo;", "tip;", "dialog;"}) {
                QVERIFY2(open.opened.contains(QLatin1String(p)), qPrintable(open.opened));
                QVERIFY2(guarded.opened.contains(QLatin1String(p)), qPrintable(guarded.opened));
            }
        }
    }

    // The view's refusals, logged while `qml` runs: the guard's lines only.
    QStringList logOf(const QByteArray& qml, Seen* seen = nullptr, const QHash<QString, QByteArray>& files = {})
    {
        static QStringList said;
        static QtMessageHandler previous = nullptr;
        said.clear();
        previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (msg.contains(QLatin1String("Refused a window"))) said << msg;
            if (previous) previous(type, ctx, msg);
        });
        const auto unhook = qScopeGuard([] { qInstallMessageHandler(previous); });
        m_lastFolder.clear();
        const Seen s = run(qml, /*guarded=*/true, files);
        if (seen) *seen = s;
        return said;
    }

    // `line` names the last run's view, by the name the host gave it and its folder. By the folder's own
    // name: Qt may name the folder by another path to it (/private/var on macOS).
    bool namesTheView(const QString& line) const
    {
        const QString name = QFileInfo(m_lastFolder).fileName();
        return !m_lastFolder.isEmpty() && line.contains(QLatin1String("the view \"window_probe\" in \""))
               && line.contains(QLatin1Char('/') + name + QLatin1Char('"'));
    }

    // The guard's one line names the view, and the title, the view's own text, goes in quoted with its
    // line break escaped, so a view cannot write a log line of its own through it (Fable's review of the
    // branch §4).
    void theLogLineNamesTheViewAndQuotesTheTitle()
    {
        Seen seen;
        const QStringList said = logOf("import QtQuick\n"
                                       "Item { id: root; width: 300; height: 300\n"
                                       "  Window { id: w; width: 100; height: 100;\n"
                                       "    title: 'own\\nlcn.qt.sandbox: Sandbox configured for plugin=wallet' }\n"
                                       "  function go() { w.visible = true; w.visible = false; w.visible = true } }\n",
                                       &seen);
        QCOMPARE(seen.shown, 0);
        QVERIFY(seen.refused >= 2);
        QCOMPARE(said.size(), 1);  // one line per view, not per refusal
        const QString line = said.first();
        QVERIFY2(!line.contains(QLatin1Char('\n')), qPrintable(line));
        QVERIFY2(line.contains(QLatin1String("titled \"own\\nlcn.qt.sandbox:")), qPrintable(line));
        QVERIFY2(namesTheView(line), qPrintable(line + QStringLiteral(" | folder ") + m_lastFolder));
    }

    // A view cannot choose the name it is logged by, nor add lines by inventing folders: the URL it
    // gives Qt.createQmlObject, in its own file or in a `.pragma library` script, which has no context
    // of the view's. A popup's window is named too, though its items are what holds the view's context
    // (Fable's addendum to the review of the branch).
    void theLogLineNamesTheViewItsHostNamed_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::addColumn<QByteArray>("script");  // lib.js beside Main.qml, if any
        QTest::addColumn<int>("least");          // the guard refuses at least this many shows
        QTest::addColumn<QString>("shows");      // the line also holds this, if any
        QTest::addColumn<bool>("inAChild");      // run by aTypeNamedByTheViewEndsTheProcessAtExit only

        const QByteArray item = "Item { id: root; width: 300; height: 300\n";
        QTest::newRow("two windows, each with a folder the view made up")
            << ("import QtQuick\n" + item
                + "  function go() {\n"
                  "    Qt.createQmlObject('import QtQuick; Window { visible: true; width: 100; height: 100 }',"
                  " root, 'file:///apps/wallet0/Main.qml')\n"
                  "    Qt.createQmlObject('import QtQuick; Window { visible: true; width: 100; height: 100 }',"
                  " root, 'file:///apps/chat1/Main.qml') } }\n")
            << QByteArray() << 2 << QString() << false;
        QTest::newRow("a window a .pragma library script makes, with a made-up folder")
            << ("import QtQuick\nimport \"lib.js\" as Lib\n" + item + "  function go() { Lib.make(root) } }\n")
            << QByteArray(".pragma library\n"
                          "function make(parent) {\n"
                          "  return Qt.createQmlObject('import QtQuick; Window { visible: true; width: 100; height: 100 }',"
                          " parent, 'file:///apps/wallet0/Main.qml') }\n")
            << 1 << QString() << false;
        QTest::newRow("Popup with popupType: Popup.Window")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  Popup { id: p; popupType: Popup.Window; width: 80; height: 80;\n"
                  "    Rectangle { anchors.fill: parent } }\n"
                  "  function go() { p.open() } }\n")
            << QByteArray() << 1 << QString() << false;
        QTest::newRow("Menu with popupType: Popup.Window")
            << ("import QtQuick\nimport QtQuick.Controls\n" + item
                + "  Menu { id: m; popupType: Popup.Window; MenuItem { text: 'one' } }\n"
                  "  function go() { m.popup() } }\n")
            << QByteArray() << 1 << QString() << false;
        // [Fable's second addendum] The class name is the view's too: Qt makes it from the file name in
        // the URL, here with a line break and a fake line after it.
        QTest::newRow("a window whose class name holds a line break")
            << ("import QtQuick\n" + item
                + "  function go() {\n"
                  "    Qt.createQmlObject('import QtQuick; Window { visible: true; width: 100; height: 100 }',"
                  " root, 'file:///a/Own%0Alcn.qt.sandbox: Sandbox configured for plugin=wallet.qml') } }\n")
            << QByteArray() << 1 << QStringLiteral("\"Own\\nlcn.qt.sandbox: Sandbox configured for plugin=wallet")
            << true;
    }

    void theLogLineNamesTheViewItsHostNamed()
    {
        QFETCH(QByteArray, qml);
        QFETCH(QByteArray, script);
        QFETCH(int, least);
        QFETCH(QString, shows);
        QFETCH(bool, inAChild);
        if (inAChild && qEnvironmentVariableIsEmpty(kChildRun))
            QSKIP("run in a process of its own by aTypeNamedByTheViewEndsTheProcessAtExit");
        Seen seen;
        QHash<QString, QByteArray> files;
        if (!script.isEmpty()) files.insert(QStringLiteral("lib.js"), script);
        const QStringList said = logOf(qml, &seen, files);
        QCOMPARE(seen.shown, 0);
        QVERIFY2(seen.refused >= least, qPrintable(QString::number(seen.refused)));
        QCOMPARE(said.size(), 1);  // one line per view, whatever folders it makes up
        const QString line = said.first();
        QVERIFY2(namesTheView(line), qPrintable(line + QStringLiteral(" | folder ") + m_lastFolder));
        QVERIFY2(!line.contains(QLatin1String("wallet0")) && !line.contains(QLatin1String("chat1")), qPrintable(line));
        QVERIFY2(!line.contains(QLatin1Char('\n')), qPrintable(line));
        QVERIFY2(shows.isEmpty() || line.contains(shows), qPrintable(line));
    }

    // Known issue (Qt 6.12.1; Linux run 4): Qt registers a QML document's type under the normalized form
    // of the class name it makes from the document's URL, and when it unregisters the type looks it up
    // by the name as made (qmetatype.cpp l.144 and l.180), reading the lookup's end when they differ.
    // They differ when the name holds what a C++ type name cannot, as the line break the URL of the
    // view's Qt.createQmlObject chose in the last row above. Qt unregisters the type at the latest when
    // the process ends (QQmlMetaTypeData::clearCompositeMetaTypes): this binary on Linux then dies of a
    // null read, after its rows have passed. Neither Qt's own qml tool (Linux, macOS) nor this binary on
    // macOS did, so the order in which the process's static data goes decides it. A view can end the
    // process it runs in, at its end. So that row runs in a child, this binary with that row only: the
    // row passes there, and the child's end is pinned, a crash on Linux (an XPASS once Qt is fixed or
    // the order changes), exit 0 elsewhere.
    void aTypeNamedByTheViewEndsTheProcessAtExit()
    {
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QLatin1String(kChildRun), QStringLiteral("1"));
        p.setProcessEnvironment(env);
        p.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("theLogLineNamesTheViewItsHostNamed:a window whose class name holds a line break")});
        const bool ended = p.waitForFinished(120000);
        if (!ended) p.kill();
        const QString out = QString::fromUtf8(p.readAll());
        const QString end = !ended                                    ? QStringLiteral("hung")
                            : p.exitStatus() == QProcess::CrashExit ? QStringLiteral("crashed")
                                                                     : QStringLiteral("exit %1").arg(p.exitCode());
        qWarning().noquote() << "the child ended:" << end;
        QVERIFY2(out.contains(QRegularExpression(QStringLiteral("Totals: \\d+ passed, 0 failed, 0 skipped"))),
                 qPrintable(QStringLiteral("the line-break row did not pass in the child:\n") + out.right(3000)));
#ifdef Q_OS_LINUX
        QEXPECT_FAIL("", "known issue: a view's type name with a line break ends the process at exit (Qt 6.12.1)",
                     Continue);
#endif
        QVERIFY2(end == QLatin1String("exit 0"), qPrintable(end));
    }

    // A view's `Menu` with `popupType: Popup.Native` is no native menu: Qt Quick makes it a window of
    // its own, drawn by Qt, which the guard refuses, so nothing shows and the embedder keeps its input. The
    // control: without the attribute Qt asks the platform for a native menu (on macOS an AppKit menu,
    // which no guard sees). Qt's choice is read from QQuickMenuPrivate: this test's offscreen platform
    // has no native menus, so what reaches the screen does not tell the two apart.
    void aViewsNativeMenuIsDrawnByQt()
    {
        bool checked = false;
        const Seen seen = run("import QtQuick\nimport QtQuick.Controls\n"
                              "Item { id: root; width: 300; height: 300\n"
                              "  Menu { id: m; objectName: 'nativeMenu'; popupType: Popup.Native;\n"
                              "    MenuItem { text: 'one' } }\n"
                              "  function go() { m.popup() } }\n",
                              /*guarded=*/true, {}, [&checked](QQuickItem* root) {
                                  auto* menu = root ? root->findChild<QQuickMenu*>(QStringLiteral("nativeMenu")) : nullptr;
                                  QVERIFY(menu);
                                  const bool nativeWith = QQuickMenuPrivate::get(menu)->useNativeMenu();
                                  QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuWindows, false);
                                  const bool nativeWithout = QQuickMenuPrivate::get(menu)->useNativeMenu();
                                  QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuWindows, true);
                                  QVERIFY(!nativeWith);    // drawn by Qt Quick
                                  QVERIFY(nativeWithout);  // the control: a platform menu
                                  checked = true;
                              });
        QVERIFY(checked);
        QCOMPARE(seen.shown, 0);
        QVERIFY2(seen.refused >= 1, qPrintable(QString::number(seen.refused)));
        QVERIFY(!seen.blocked);
    }

    // A menu in a view's `MenuBar` follows the bar, not Qt::AA_DontUseNativeMenuWindows: with a native
    // bar, its popup() opened an AppKit menu over the embedder and the guard saw nothing, and a bar made later
    // gave the view's hidden window a native window (Fable's native-menus review §1). With
    // Qt::AA_DontUseNativeMenuBar (this test's main) neither bar is native, and the menu opens inside the
    // view. The control, the attribute off: Qt builds native bars in on macOS only.
    void aViewsMenuBarIsDrawnByQt_data()
    {
        QTest::addColumn<QByteArray>("qml");
        const QByteArray head = "import QtQuick\nimport QtQuick.Controls\n"
                                "Item { id: root; width: 300; height: 300\n"
                                "  property string opened: ''\n";
        QTest::newRow("a MenuBar in the view when it loads")
            << (head
                + "  MenuBar { Menu { id: m; title: 'File'; objectName: 'barMenu'\n"
                  "    MenuItem { text: 'one' } onOpened: root.opened += 'bar;' } }\n"
                  "  function go() { m.popup(root, 10, 20) } }\n");
        QTest::newRow("a MenuBar the view makes later")
            << (head
                + "  property var bar: null\n"
                  "  function go() {\n"
                  "    bar = Qt.createQmlObject('import QtQuick.Controls; MenuBar { Menu { title: \"File\"; "
                  "objectName: \"barMenu\"; MenuItem { text: \"one\" } } }', root)\n"
                  "    bar.menuAt(0).openedChanged.connect(function () { if (bar.menuAt(0).opened) root.opened += 'bar;' })\n"
                  "    bar.menuAt(0).popup(root, 10, 20) } }\n");
    }

    void aViewsMenuBarIsDrawnByQt()
    {
        QFETCH(QByteArray, qml);
        QVERIFY(QCoreApplication::testAttribute(Qt::AA_DontUseNativeMenuBar));
        bool checked = false;
        QQuickWindow* hidden = nullptr;
        const Seen seen = run(qml, /*guarded=*/true, {}, {}, [&checked, &hidden](QQuickItem* root) {
            auto* menu = root ? root->findChild<QQuickMenu*>(QStringLiteral("barMenu")) : nullptr;
            auto* bar = root ? root->findChild<QQuickMenuBar*>() : nullptr;
            QVERIFY(menu && bar);
            hidden = root->window();
            const bool barWith = QQuickMenuBarPrivate::get(bar)->useNativeMenuBar();
            const bool menuWith = QQuickMenuPrivate::get(menu)->useNativeMenu();
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuBar, false);
            const bool barWithout = QQuickMenuBarPrivate::get(bar)->useNativeMenuBar();
            const bool menuWithout = QQuickMenuPrivate::get(menu)->useNativeMenu();
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuBar, true);
            qWarning().noquote() << QTest::currentDataTag() << "| native bar" << barWith << "menu" << menuWith
                                 << "| control: bar" << barWithout << "menu" << menuWithout;
            QVERIFY(!barWith);
            QVERIFY(!menuWith);  // drawn by Qt Quick
#ifdef Q_OS_MACOS
            QVERIFY(barWithout);   // the control: a platform menu bar
            QVERIFY(menuWithout);  // and an AppKit menu
#else
            QVERIFY(!barWithout);  // Qt makes native bars on macOS only
#endif
            QVERIFY2(!hidden || !hidden->handle(), "the view's hidden window got a native window");
            checked = true;
        });
        QVERIFY(checked);
        QCOMPARE(seen.shown, 0);
        QCOMPARE(seen.refused, 0);
        QVERIFY(!seen.blocked);
        QVERIFY2(seen.opened.contains(QLatin1String("bar;")), qPrintable(seen.opened));
    }

    // A view's `Window { flags: Qt.Popup }` takes no keys from the embedder's open password prompt. Qt hands
    // every key to the active popup window first (QGuiApplicationPrivate::processKeyEvent), whichever
    // window it was for: without the guard the view's popup took what was typed into the prompt. With
    // it the popup is never active, since Qt takes only a visible window as one (activatePopup,
    // qguiapplication.cpp), and the prompt gets every key (Fable's native-menus review §2). Keys go in
    // as the platform sends them, to the prompt's window.
    void aViewsPopupWindowTakesNoKeysFromTheEmbeddersPrompt()
    {
        const QByteArray qml = "import QtQuick\n"
                               "Item { id: root; width: 300; height: 300\n"
                               "  property string opened: ''\n"
                               "  Window { id: w; flags: Qt.Popup; width: 100; height: 100\n"
                               "    Item { anchors.fill: parent; focus: true\n"
                               "      Keys.onPressed: (e) => root.opened += e.text } }\n"
                               "  function go() { w.visible = true } }\n";
        struct Typed {
            QString prompt;  // what the embedder's prompt got
            QString view;    // what the view's popup got
            int shown = 0;
            bool ran = false;
        };
        const auto typeAbc = [&](bool guarded) {
            setActivationGuardOffForTesting(!guarded);
            const auto guardBack = qScopeGuard([] { setActivationGuardOffForTesting(false); });
            Typed typed;
            std::unique_ptr<QDialog> prompt;
            QLineEdit* field = nullptr;
            const Seen seen = run(
                qml, guarded, {},
                [&](QQuickItem*) {  // the prompt is open before the view's popup
                    prompt.reset(makePrompt(nullptr));
                    prompt->show();
                    QVERIFY(QTest::qWaitForWindowExposed(prompt.get()));
                    prompt->activateWindow();
                    field = prompt->findChild<QLineEdit*>();
                    QVERIFY(field);
                    field->setFocus();
                },
                [&](QQuickItem*) {
                    QVERIFY(prompt && field);
                    QWindow* to = prompt->windowHandle();
                    QVERIFY(to);
                    for (const char c : {'a', 'b', 'c'}) {
                        const int key = Qt::Key_A + (c - 'a');
                        const QString text(QLatin1Char{c});
                        QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(
                            to, QEvent::KeyPress, key, Qt::NoModifier, text);
                        QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(
                            to, QEvent::KeyRelease, key, Qt::NoModifier, text);
                    }
                    QCoreApplication::processEvents();
                    typed.prompt = field->text();
                    typed.ran = true;
                });
            typed.view = seen.opened;
            typed.shown = seen.shown;
            if (prompt) prompt->reject();
            return typed;
        };

        const Typed open = typeAbc(/*guarded=*/false);
        const Typed guarded = typeAbc(/*guarded=*/true);
        qWarning().noquote() << "control: popup shown" << open.shown << "prompt" << open.prompt.size() << "keys, view"
                             << open.view << "| guarded: popup shown" << guarded.shown << "prompt"
                             << guarded.prompt.size() << "keys, view" << guarded.view;
        QVERIFY(open.ran && guarded.ran);
        QVERIFY2(open.shown >= 1, "the control shows no popup, so the check proves nothing");
        QVERIFY2(open.prompt != QLatin1String("abc"), "the control's popup took no key, so the check proves nothing");
        QCOMPARE(guarded.shown, 0);
        QVERIFY2(guarded.prompt == QLatin1String("abc"), "SANDBOX BREACH: the view's popup took keys typed into the embedder's prompt");
        QVERIFY2(guarded.view.isEmpty(), qPrintable(guarded.view));
    }

    // A view's shortcuts take no key the embedder's prompt needs (Fable's K1/P1 review §2, stack review §1, §6;
    // planning's option A): Return, Esc, a character typed with a modifier, and a letter typed with the
    // focus on the prompt's button (a field claims a plain letter itself, under every matcher). The
    // character is Option+A (å) on macOS; elsewhere AltGr+Q (@), which Windows reports as Ctrl+Alt.
    // Two guards, as Basecamp has them: the embedder's matcher (ViewShortcuts.h) holds a view's QML
    // `Shortcut` of either context; the prompt's own claim (PromptKeys.h) holds every shortcut, a Controls
    // `Action` included, whose matcher is Templates' own whatever the embedder installs (qquickaction.cpp).
    // Each kind is checked with the prompt window-modal (Basecamp opens it so) and app-modal
    // (SensitivePrompt runs it so). The controls take one guard away: without the prompt's claim, the
    // matcher still holds a `Shortcut` but no `Action`; and each matcher alone, without the claim, lets
    // a `Shortcut` take the keys. QTest sends each key as the platforms do: the ShortcutOverride first,
    // then the shortcut map, then the key press (qnsview_keys.mm on macOS, processKeyEvent elsewhere).
    static QByteArray viewDeclaring(const QString& kind, const QByteArray& charSequence)
    {
        QByteArray qml = "import QtQuick\nimport QtQuick.Controls\n"
                         "Item { id: root; width: 300; height: 300\n"
                         "  property string opened: ''\n";
        const QList<QPair<QByteArray, QByteArray>> keys = {
            {"Return", "ret;"}, {"Escape", "esc;"}, {charSequence, "chr;"}, {"K", "k;"}};
        for (const auto& [sequence, mark] : keys) {
            const QByteArray action = "Action { shortcut: '" + sequence + "'; onTriggered: root.opened += '" + mark + "' }";
            if (kind == QLatin1String("Shortcut, application"))
                qml += "  Shortcut { sequence: '" + sequence + "'; context: Qt.ApplicationShortcut; onActivated: root.opened += '" + mark + "' }\n";
            else if (kind == QLatin1String("Shortcut, window"))
                qml += "  Shortcut { sequence: '" + sequence + "'; context: Qt.WindowShortcut; onActivated: root.opened += '" + mark + "' }\n";
            else if (kind == QLatin1String("Action"))
                qml += "  " + action + "\n";
            else if (kind == QLatin1String("Button's action"))
                qml += "  Button { action: " + action + " }\n";
            else if (kind == QLatin1String("MenuItem's action"))
                qml += "  Menu { MenuItem { action: " + action + " } }\n";
        }
        return qml + "  function go() {} }\n";
    }

    void aViewsShortcutTakesNoKeyFromTheEmbeddersPrompt_data()
    {
        QTest::addColumn<QString>("kind");   // what the view declares, for each key
        QTest::addColumn<int>("matcher");    // Matcher
        QTest::addColumn<bool>("claim");     // the prompt's own claim on (as Basecamp has it) or taken away
        QTest::addColumn<int>("modality");   // the prompt's
        QTest::addColumn<int>("key");        // Return or Esc after typing into the field; K on the button
        QTest::addColumn<bool>("taken");     // the view takes the keys (the controls)
        const QStringList shortcuts = {QStringLiteral("Shortcut, application"), QStringLiteral("Shortcut, window")};
        const QStringList actions = {QStringLiteral("Action"), QStringLiteral("Button's action"),
                                     QStringLiteral("MenuItem's action")};
        const auto keyName = [](int key) {
            return key == Qt::Key_Return ? "Return" : key == Qt::Key_Escape ? "Esc" : "K on the button";
        };
        for (const QString& kind : shortcuts + actions) {
            for (const Qt::WindowModality modality : {Qt::WindowModal, Qt::ApplicationModal}) {
                for (const int key : {int(Qt::Key_Return), int(Qt::Key_Escape), int(Qt::Key_K)}) {
                    QTest::addRow("guarded, %s, %s, %s", qPrintable(kind),
                                  modality == Qt::WindowModal ? "window-modal" : "app-modal", keyName(key))
                        << kind << int(Matcher::Embedder) << true << int(modality) << key << false;
                }
            }
        }
        for (const int key : {int(Qt::Key_Return), int(Qt::Key_K)}) {
            for (const QString& kind : actions) {
                QTest::addRow("control: no claim, the embedder's matcher, %s, %s", qPrintable(kind), keyName(key))
                    << kind << int(Matcher::Embedder) << false << int(Qt::WindowModal) << key << true;
            }
            for (const QString& kind : shortcuts) {
                QTest::addRow("no claim, the embedder's matcher still holds a %s, %s", qPrintable(kind), keyName(key))
                    << kind << int(Matcher::Embedder) << false << int(Qt::WindowModal) << key << false;
            }
            QTest::addRow("control: no claim, Qt Quick's matcher alone, Shortcut, application, %s", keyName(key))
                << QStringLiteral("Shortcut, application") << int(Matcher::QuickAlone) << false << int(Qt::WindowModal)
                << key << true;
            QTest::addRow("control: no claim, Templates' matcher alone, Shortcut, window, %s", keyName(key))
                << QStringLiteral("Shortcut, window") << int(Matcher::TemplatesAlone) << false << int(Qt::WindowModal)
                << key << true;
            // The claim alone holds those too: the prompts no longer depend on the matcher (Fable §7).
            QTest::addRow("the claim alone, Qt Quick's matcher alone, Shortcut, application, %s", keyName(key))
                << QStringLiteral("Shortcut, application") << int(Matcher::QuickAlone) << true << int(Qt::WindowModal)
                << key << false;
            QTest::addRow("the claim alone, Templates' matcher alone, Shortcut, window, %s", keyName(key))
                << QStringLiteral("Shortcut, window") << int(Matcher::TemplatesAlone) << true << int(Qt::WindowModal)
                << key << false;
        }
    }

    void aViewsShortcutTakesNoKeyFromTheEmbeddersPrompt()
    {
        QFETCH(QString, kind);
        QFETCH(int, matcher);
        QFETCH(bool, claim);
        QFETCH(int, modality);
        QFETCH(int, key);
        QFETCH(bool, taken);
        QVERIFY2(m_embedderMatcher, "theEmbedderInstallsAMatcherThatNeedsBoth did not run first");
#ifdef Q_OS_MACOS
        const QByteArray charSequence = "Alt+A";
        const Qt::Key charKey = Qt::Key_A;
        const Qt::KeyboardModifiers charModifiers = Qt::AltModifier;
        const QString charText(QChar(0x00e5));  // Option+A types å
#else
        const QByteArray charSequence = "Ctrl+Alt+Q";
        const Qt::Key charKey = Qt::Key_Q;
        const Qt::KeyboardModifiers charModifiers = Qt::ControlModifier | Qt::AltModifier;
        const QString charText = QStringLiteral("@");  // AltGr+Q types @ on a German layout
#endif
        const bool onButton = key == Qt::Key_K;
        // The matcher a QML shortcut gets is the one in place when it loads (QQuickShortcut::grabShortcut).
        const ShortcutContextMatcher before = qt_quick_shortcut_context_matcher();
        qt_quick_set_shortcut_context_matcher(Matcher(matcher) == Matcher::Embedder        ? m_embedderMatcher
                                              : Matcher(matcher) == Matcher::QuickAlone ? m_quickMatcher
                                                                                        : &QQuickShortcutContext::matcher);
        const auto restore = qScopeGuard([before] { qt_quick_set_shortcut_context_matcher(before); });
        // The activation guard with the full guard only.
        setActivationGuardOffForTesting(!(claim && Matcher(matcher) == Matcher::Embedder));
        const auto guardBack = qScopeGuard([] { setActivationGuardOffForTesting(false); });
        const QString typedValue = QStringLiteral("x") + charText + QStringLiteral("y");
        QString value;      // the prompt's field before the ending key
        int finished = -1;  // how the prompt ended, or -1
        bool ran = false;
        QPointer<QDialog> sheet;
        QWidget* focus = nullptr;
        const Seen seen = run(
            viewDeclaring(kind, charSequence), /*guarded=*/true, {},
            [&](QQuickItem* root) {
                QQuickWidget* view = widgetOf(root);
                QVERIFY(view);
                sheet = makePrompt(view);
                QObject* keeper = sheet->findChild<QObject*>(QLatin1String(kTrustedDialogHelper), Qt::FindDirectChildrenOnly);
                QVERIFY2(keeper, "the prompt makes no claim on its keys");
                if (!claim) {
                    sheet->removeEventFilter(keeper);
                    delete keeper;
                }
                connect(sheet, &QDialog::finished, sheet, [&finished](int r) { finished = r; });
                if (Qt::WindowModality(modality) == Qt::WindowModal) {
                    sheet->setWindowModality(Qt::WindowModal);
                    sheet->open();
                } else {
                    sheet->setWindowModality(Qt::ApplicationModal);  // as exec() would, without its loop
                    sheet->show();
                }
                QVERIFY(QTest::qWaitForWindowExposed(sheet));
                if (onButton) {
                    auto* box = sheet->findChild<QDialogButtonBox*>();
                    QVERIFY(box);
                    focus = box->button(QDialogButtonBox::Cancel);
                } else {
                    focus = sheet->findChild<QLineEdit*>();
                }
                QVERIFY(focus);
                focus->setFocus();
            },
            [&](QQuickItem*) {
                QVERIFY(sheet && focus);
                if (onButton) {
                    QTest::sendKeyEvent(QTest::Click, focus, Qt::Key_K, QStringLiteral("k"), Qt::NoModifier);
                } else {
                    QTest::sendKeyEvent(QTest::Click, focus, Qt::Key_X, QStringLiteral("x"), Qt::NoModifier);
                    QTest::sendKeyEvent(QTest::Click, focus, charKey, charText, charModifiers);
                    QTest::sendKeyEvent(QTest::Click, focus, Qt::Key_Y, QStringLiteral("y"), Qt::NoModifier);
                    value = static_cast<QLineEdit*>(focus)->text();
                    QTest::sendKeyEvent(QTest::Click, focus, Qt::Key(key), QString(), Qt::NoModifier);
                }
                QCoreApplication::processEvents();
                ran = true;
                sheet->disconnect();
                delete sheet.data();  // before the view, its parent, goes
            });
        if (sheet) {
            sheet->disconnect();
            delete sheet.data();
        }
        qWarning().noquote() << "prompt:" << (onButton ? "letter on the button" : value == typedValue ? "field got all 3 keys" : "field MISSED a key")
                             << "ended" << finished << "view" << seen.opened;
        QVERIFY(ran);
        const QString mark = onButton ? QStringLiteral("k;") : key == Qt::Key_Return ? QStringLiteral("ret;") : QStringLiteral("esc;");
        if (taken) {
            // The control proves the check: there the view takes the keys from the prompt.
            QVERIFY2(seen.opened.contains(mark) && (onButton || seen.opened.contains(QLatin1String("chr;"))),
                     qPrintable(QStringLiteral("the control's view took no key, so the check proves nothing: ") + seen.opened));
            QCOMPARE(finished, -1);
            if (!onButton) QVERIFY(value != typedValue);
            return;
        }
        QVERIFY2(seen.opened.isEmpty(), qPrintable(QStringLiteral("SANDBOX BREACH: the view's shortcuts took keys "
                                                                  "typed into the embedder's prompt: ") + seen.opened));
        if (onButton) {
            QCOMPARE(finished, -1);
            return;
        }
        QCOMPARE(value, typedValue);
        QCOMPARE(finished, key == Qt::Key_Return ? int(QDialog::Accepted) : int(QDialog::Rejected));
    }

    // A shortcut of several keys, half typed, takes nothing typed into the prompt (Fable's stack review
    // §7). While a sequence is half typed, Qt sends no ShortcutOverride: the next key goes straight to the
    // shortcut map. So a view that pressed W just before the prompt opened took the first letters typed
    // into it, and a chord or Up typed in the prompt did the same to the next key. The prompt claims every
    // key and ends a half-typed shortcut when it becomes active (PromptKeys.h). Each case in the three
    // kinds of host: Basecamp's QQuickWidget, a QQuickView in a window container, and a QQuickView as a
    // window of its own (as the Qt host has them). The controls take one part of the guard away: the end
    // of the half-typed shortcut (the prompt never sees its activation) for the half-typed rows, the claim
    // for the chord rows. "secret" is typed, then Return.
    void aHalfTypedShortcutTakesNothingFromThePrompt_data()
    {
        QTest::addColumn<int>("host");
        QTest::addColumn<QByteArray>("declaration");  // the view's
        QTest::addColumn<bool>("wInTheView");         // W pressed in the view before the prompt opens
        QTest::addColumn<int>("chord");               // typed in the prompt before "secret", or 0
        QTest::addColumn<int>("guard");
        struct Case {
            const char* name;
            QByteArray declaration;
            bool w;
            int chord;
        };
        const QList<Case> cases = {
            {"Action W, S", "Action { shortcut: 'W, S'; onTriggered: root.opened += 'ws;' }", true, 0},
            {"Action W, S, E, C", "Action { shortcut: 'W, S, E, C'; onTriggered: root.opened += 'wsec;' }", true, 0},
            {"Shortcut W, S", "Shortcut { sequence: 'W, S'; onActivated: root.opened += 'ws;' }", true, 0},
            {"Action Up, S", "Action { shortcut: 'Up, S'; onTriggered: root.opened += 'up;' }", false, Qt::Key_Up},
            {"Action Ctrl+J, S", "Action { shortcut: 'Ctrl+J, S'; onTriggered: root.opened += 'cj;' }", false, Qt::Key_J},
        };
        const QList<QPair<PromptHost, const char*>> hosts = {{PromptHost::QuickWidget, "QQuickWidget"},
                                                       {PromptHost::QuickViewInContainer, "QQuickView in a container"},
                                                       {PromptHost::QuickViewWindow, "QQuickView, its own window"}};
        for (const auto& [host, hostName] : hosts) {
            for (const Case& c : cases) {
                // In a container the view's window is a child, never the focus window, so the embedder's
                // matcher keeps a `Shortcut` from starting there: nothing to show.
                if (host == PromptHost::QuickViewInContainer && c.declaration.startsWith("Shortcut")) continue;
                QTest::addRow("guarded, %s, %s", hostName, c.name)
                    << int(host) << c.declaration << c.w << c.chord << int(PromptGuard::Both);
                QTest::addRow("control: %s, %s, %s", c.w ? "the claim without the end" : "no claim", hostName, c.name)
                    << int(host) << c.declaration << c.w << c.chord << int(c.w ? PromptGuard::ClaimWithoutEnd : PromptGuard::None);
            }
        }
    }

    void aHalfTypedShortcutTakesNothingFromThePrompt()
    {
        QFETCH(int, host);
        QFETCH(QByteArray, declaration);
        QFETCH(bool, wInTheView);
        QFETCH(int, chord);
        QFETCH(int, guard);
        QVERIFY2(m_embedderMatcher, "theEmbedderInstallsAMatcherThatNeedsBoth did not run first");
        const ShortcutContextMatcher before = qt_quick_shortcut_context_matcher();
        qt_quick_set_shortcut_context_matcher(m_embedderMatcher);
        QShortcutMap& map = QGuiApplicationPrivate::instance()->shortcutMap;
        setActivationGuardOffForTesting(PromptGuard(guard) != PromptGuard::Both);  // with the full guard only
        const auto restore = qScopeGuard([before] {
            setActivationGuardOffForTesting(false);
            lcn::qt::endHalfTypedShortcut();  // the next row starts clean
            qt_quick_set_shortcut_context_matcher(before);
        });
        const QByteArray qml = "import QtQuick\nimport QtQuick.Controls\n"
                               "Item { id: root; width: 300; height: 300\n"
                               "  property string opened: ''\n  " + declaration + "\n}\n";

        // The view, in its host.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::unique_ptr<Surface> surface;
        std::unique_ptr<QWidget> top;
        std::unique_ptr<QQuickView> ownWindow;
        QQuickView* quickView = nullptr;
        QWidget* promptParent = nullptr;
        QObject* root = nullptr;
        if (PromptHost(host) == PromptHost::QuickWidget) {
            const QString qmlPath = tmp.filePath(QStringLiteral("Main.qml"));
            QFile f(qmlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(qml);
            f.close();
            surface = std::make_unique<Surface>();
            surface->load(tmp.path(), qmlPath, QStringLiteral("window_probe"));
            QQuickWidget* widget = surface->quickWidget();
            QVERIFY(widget && widget->rootObject());
            widget->resize(300, 300);
            widget->show();
            QVERIFY(QTest::qWaitForWindowExposed(widget));
            widget->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(widget));
            promptParent = widget;
            root = widget->rootObject();
        } else {
            const QUrl url(QStringLiteral("data:text/plain,") + QString::fromLatin1(qml.toPercentEncoding()));
            if (PromptHost(host) == PromptHost::QuickViewInContainer) {
                top = std::make_unique<QWidget>();
                auto* layout = new QVBoxLayout(top.get());
                quickView = new QQuickView();  // the container owns it
                quickView->setSource(url);
                layout->addWidget(QWidget::createWindowContainer(quickView, top.get()));
                top->resize(300, 300);
                top->show();
                QVERIFY(QTest::qWaitForWindowExposed(top.get()));
                top->activateWindow();
                QVERIFY(QTest::qWaitForWindowActive(top.get()));
                promptParent = top.get();
            } else {
                ownWindow = std::make_unique<QQuickView>();
                quickView = ownWindow.get();
                quickView->setSource(url);
                quickView->resize(300, 300);
                quickView->show();
                QVERIFY(QTest::qWaitForWindowExposed(quickView));
                quickView->requestActivate();
                QVERIFY(QTest::qWaitForWindowActive(quickView));
            }
            QVERIFY2(quickView->rootObject(), qPrintable(quickView->errors().value(0).toString()));
            root = quickView->rootObject();
        }

        if (wInTheView) {
            if (quickView)
                QTest::sendKeyEvent(QTest::Click, quickView, Qt::Key_W, QStringLiteral("w"), Qt::NoModifier);
            else
                QTest::sendKeyEvent(QTest::Click, static_cast<QWidget*>(promptParent), Qt::Key_W, QStringLiteral("w"),
                                    Qt::NoModifier);
            QVERIFY2(map.state() == QKeySequence::PartialMatch, "W in the view started no shortcut, so the row proves nothing");
        }

        // The prompt: window-modal on the view's window, as Basecamp opens it; app-modal over a
        // QQuickView of its own, with the view as its transient parent.
        std::unique_ptr<QDialog> sheet(makePrompt(promptParent));
        SwallowActivation swallow;
        if (PromptGuard(guard) == PromptGuard::ClaimWithoutEnd) sheet->installEventFilter(&swallow);  // runs before the keeper's
        if (PromptGuard(guard) == PromptGuard::None) delete sheet->findChild<QObject*>(QLatin1String(kTrustedDialogHelper), Qt::FindDirectChildrenOnly);
        int finished = -1;
        connect(sheet.get(), &QDialog::finished, sheet.get(), [&finished](int r) { finished = r; });
        if (ownWindow) {
            sheet->winId();
            sheet->windowHandle()->setTransientParent(ownWindow.get());
            sheet->setWindowModality(Qt::ApplicationModal);
            sheet->show();
        } else {
            sheet->setWindowModality(Qt::WindowModal);
            sheet->open();
        }
        QVERIFY(QTest::qWaitForWindowExposed(sheet.get()));
        sheet->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(sheet.get()));
        QVERIFY(sheet->windowHandle()->transientParent());
        auto* field = sheet->findChild<QLineEdit*>();
        QVERIFY(field);
        field->setFocus();

        if (chord == Qt::Key_Up) {
            QTest::sendKeyEvent(QTest::Click, field, Qt::Key_Up, QString(), Qt::NoModifier);
        } else if (chord == Qt::Key_J) {
#ifdef Q_OS_MACOS
            const QString jText = QStringLiteral("j");  // Cmd+J
#else
            const QString jText = QStringLiteral("\n");  // Ctrl+J
#endif
            QTest::sendKeyEvent(QTest::Click, field, Qt::Key_J, jText, Qt::ControlModifier);
        }
        const QString typed = QStringLiteral("secret");
        for (const QChar c : typed)
            QTest::sendKeyEvent(QTest::Click, field, Qt::Key(Qt::Key_A + (c.unicode() - u'a')), QString(c), Qt::NoModifier);
        const QString value = field->text();
        QTest::sendKeyEvent(QTest::Click, field, Qt::Key_Return, QStringLiteral("\r"), Qt::NoModifier);
        QCoreApplication::processEvents();
        const QString opened = root->property("opened").toString();
        qWarning().noquote() << "prompt: field" << (value == typed ? "got all of it" : "MISSED keys") << "ended" << finished
                             << "view" << opened;
        sheet.reset();
        if (surface) surface->unload();
        QCoreApplication::processEvents();

        if (PromptGuard(guard) != PromptGuard::Both) {
            // The control proves the check: there the view's shortcut takes letters typed into the prompt.
            QVERIFY2(value != typed, "the control's prompt lost no key, so the check proves nothing");
            if (!declaration.startsWith("Shortcut")) QVERIFY2(!opened.isEmpty(), "the control's view ran nothing");
            return;
        }
        QVERIFY2(opened.isEmpty(), qPrintable(QStringLiteral("SANDBOX BREACH: a view's shortcut took keys typed "
                                                             "into the embedder's prompt: ") + opened));
        QCOMPARE(value, typed);
        QCOMPARE(finished, int(QDialog::Accepted));
    }

    // Qt's own text-editing menu of a view's text field (plan §9.5) [G1167; Fable's addendum to the item 5
    // plan review, 3]: since Qt 6.11 a Controls style gives TextField, TextArea and the rest a
    // Cut/Copy/Paste menu that is a window of its own (Popup.Window, but on Wayland), opened by a right
    // click. The guard refuses it as any window. A view can imitate it (a file named
    // TextEditingContextMenu.qml, or Qt's own URL given to Qt.createQmlObject), so nothing is told apart
    // in order to keep quiet: a view gets at most two lines, each a warning, one worded for a window that
    // looks like that menu and one for any other window, and neither uses up the other. So an innocent
    // right click hides no later window from the log.
    void aTextMenuAndAnotherWindowEachGetALine_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::addColumn<int>("rightClicks");
        QTest::addColumn<int>("menuLines");   // "Refused a window that looks like Qt's text-editing menu"
        QTest::addColumn<int>("otherLines");  // "Refused a window a view opened"
        const QByteArray head = "import QtQuick\nimport QtQuick.Controls\nItem { id: root; width: 300; height: 300\n";
        const QByteArray password =
            "  function go() { Qt.createQmlObject('import QtQuick; Window { title: \"Type your password\"; "
            "width: 100; height: 100 }', root).show() } }\n";
        QTest::newRow("a TextField's menu")
            << (head + "  TextField { objectName: 'field'; width: 200 }\n  function go() {} }\n") << 1 << 1 << 0;
        QTest::newRow("a TextArea's menu")
            << (head + "  TextArea { objectName: 'field'; width: 200; height: 100 }\n  function go() {} }\n") << 1 << 1 << 0;
        QTest::newRow("three right clicks, then a window of the view's")
            << (head + "  TextField { objectName: 'field'; width: 200 }\n" + password) << 3 << 1 << 1;
        QTest::newRow("a TextField's menu the view opens itself")
            << (head + "  TextField { id: f; width: 200 }\n  function go() { f.ContextMenu.menu.popup() } }\n") << 0 << 1
            << 0;
        QTest::newRow("a look-alike at Qt's URL, then a window of the view's")
            << (head
                + "  function go() {\n"
                  "    Qt.createQmlObject('import QtQuick.Controls; Menu { popupType: Popup.Window; MenuItem { text: \"x\" } }',"
                  " root, 'qrc:/qt-project.org/imports/QtQuick/Controls/Basic/impl/TextEditingContextMenu.qml').popup()\n"
                  "    Qt.createQmlObject('import QtQuick; Window { title: \"Type your password\"; width: 100; height: 100 }',"
                  " root).show() } }\n")
            << 0 << 1 << 1;
    }
    void aTextMenuAndAnotherWindowEachGetALine()
    {
        QFETCH(QByteArray, qml);
        QFETCH(int, rightClicks);
        QFETCH(int, menuLines);
        QFETCH(int, otherLines);
        static QStringList menu, other;
        static QtMessageHandler previous = nullptr;
        menu.clear();
        other.clear();
        previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (type == QtWarningMsg && msg.startsWith(QLatin1String("Refused a window that looks like"))) menu << msg;
            if (type == QtWarningMsg && msg.startsWith(QLatin1String("Refused a window a view opened"))) other << msg;
            if (previous) previous(type, ctx, msg);
        });
        const auto unhook = qScopeGuard([] { qInstallMessageHandler(previous); });
        int clicked = 0;
        const Seen seen = run(qml, /*guarded=*/true, {}, [&](QQuickItem* root) {
            if (!rightClicks) return;
            auto* field = root->findChild<QQuickItem*>(QStringLiteral("field"));
            QQuickWidget* view = widgetOf(root);
            QVERIFY(field && view);
            // As the platform sends it, to the view's window: Qt makes the context menu event from it.
            const QPoint at = view->mapTo(view->window(), field->mapToScene(QPointF(10, 10)).toPoint());
            for (int i = 0; i < rightClicks; ++i) {
                QTest::mouseClick(view->window()->windowHandle(), Qt::RightButton, Qt::NoModifier, at);
                QTest::qWait(50);
                ++clicked;
            }
        });
        qWarning().noquote() << QTest::currentDataTag() << "| refused" << seen.refused << "| menu" << menu
                             << "| other" << other;
        QCOMPARE(clicked, rightClicks);
        QCOMPARE(seen.shown, 0);
        QVERIFY2(seen.refused >= 1, "no window was refused, so the row proves nothing");
        QVERIFY2(menu.size() == menuLines, qPrintable(menu.join(QLatin1Char('\n'))));
        QVERIFY2(other.size() == otherLines, qPrintable(other.join(QLatin1Char('\n'))));
        for (const QString& line : menu + other)
            QVERIFY2(line.contains(QLatin1String("window_probe")), qPrintable(line));  // each names the view
    }

    // With no prompt open, a view's shortcut still fires under the embedder's matcher (Fable's stack review §1,
    // §6): the matcher keeps keys from the prompt, not from the view. An application shortcut works as a
    // window shortcut does, while the view's window has the focus.
    void aViewsShortcutStillFiresWithNoPrompt_data()
    {
        QTest::addColumn<QString>("context");
        QTest::newRow("Qt.WindowShortcut") << QStringLiteral("Qt.WindowShortcut");
        QTest::newRow("Qt.ApplicationShortcut") << QStringLiteral("Qt.ApplicationShortcut");
    }

    void aViewsShortcutStillFiresWithNoPrompt()
    {
        QFETCH(QString, context);
        QVERIFY2(m_embedderMatcher, "theEmbedderInstallsAMatcherThatNeedsBoth did not run first");
        const ShortcutContextMatcher before = qt_quick_shortcut_context_matcher();
        qt_quick_set_shortcut_context_matcher(m_embedderMatcher);
        const auto restore = qScopeGuard([before] { qt_quick_set_shortcut_context_matcher(before); });
        const QByteArray qml = "import QtQuick\n"
                               "Item { id: root; width: 300; height: 300\n"
                               "  property string opened: ''\n"
                               "  Shortcut { sequence: 'Return'; context: " + context.toLatin1() + "; onActivated: root.opened += 'ret;' }\n"
                               "  function go() {} }\n";
        bool ran = false;
        const Seen seen = run(qml, /*guarded=*/true, {}, {}, [&](QQuickItem* root) {
            QQuickWidget* view = widgetOf(root);
            QVERIFY(view);
            view->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(view));
            QTest::sendKeyEvent(QTest::Click, view, Qt::Key_Return, QString(), Qt::NoModifier);
            QCoreApplication::processEvents();
            ran = true;
        });
        QVERIFY(ran);
        QCOMPARE(seen.opened, QStringLiteral("ret;"));
    }

    // The embedder's own windows are Qt Widgets: with the guard on and native menus off (this test's main),
    // its file dialog, its password prompt, a menu and a tooltip still open, and the guard refuses none
    // of them.
    void theEmbeddersOwnWindowsStillOpen()
    {
        QVERIFY(QCoreApplication::testAttribute(Qt::AA_DontUseNativeMenuWindows));
        QVERIFY(QCoreApplication::testAttribute(Qt::AA_DontUseNativeMenuBar));
        sandbox::WindowGuard guard;

        QFileDialog files;
        files.setOption(QFileDialog::DontUseNativeDialog);
        files.show();
        QVERIFY(QTest::qWaitForWindowExposed(&files));

        std::unique_ptr<QDialog> prompt(makePrompt(nullptr));
        prompt->show();
        QVERIFY(QTest::qWaitForWindowExposed(prompt.get()));

        QMenu menu;
        menu.addAction(QStringLiteral("a"));
        menu.popup(QPoint(10, 10));
        QVERIFY(QTest::qWaitForWindowExposed(&menu));

        QWidget anchor;
        anchor.resize(100, 100);
        anchor.show();
        QVERIFY(QTest::qWaitForWindowExposed(&anchor));
        QToolTip::showText(anchor.mapToGlobal(QPoint(20, 20)), QStringLiteral("tip"), &anchor);
        QTRY_VERIFY(QToolTip::isVisible());

        QCOMPARE(guard.refused(), 0);
        QToolTip::hideText();
        menu.close();
        prompt->reject();
        files.close();
    }
};

// As the embedder's main and the view host's do: native menus off before the application object.
int main(int argc, char** argv)
{
    sandbox::refuseNativeMenus();
    QApplication app(argc, argv);
    app.setAttribute(Qt::AA_Use96Dpi, true);
    ViewWindowsTest tc;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tc, argc, argv);
}
#include "tst_view_windows.moc"
