// The activation guard and the caret fix (TrustedDialog.h; profile §7.6 rule 5) [G1166]. Each row runs
// with the guard, as every embedder has it, and as its own control with the guard off
// (setActivationGuardOffForTesting): there the view takes what the row says it cannot, so the row can
// fail. A view is shown in one of the two forms a host has: a named QQuickView of its own (form A, as a
// Qt host has it) or a QQuickWidget in a window of the embedder's (form B, as Basecamp has it). The
// trusted dialog is window-modal on the embedder's main window, so the view's window is never its
// parent: the guard acts for every view in the process.
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/TrustedDialog.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QInputMethod>
#include <QInputMethodQueryEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QQuickWidget>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>
#include <qpa/qwindowsysteminterface.h>

#include <functional>
#include <memory>

using namespace lcn::qt;

enum class Form { OwnWindow, Widget };
// aViewSeesNoCaretOfASecretField's field.
enum class Field { Secret, ShownSecret, ShownSecretMinimised, Ordinary };

// Custom undo-free secret QWidget (NOT a QLineEdit) carrying `lcnSecretField = true` [B1-C2].
class CustomSecretWidget final : public QWidget {
public:
    explicit CustomSecretWidget(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_InputMethodEnabled, true);
        setProperty(kSecretFieldProperty, true);
        setMinimumSize(140, 26);
    }

    QString text() const { return m_text; }

    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override
    {
        const qreal x = 4.0 + static_cast<qreal>(m_text.size()) * 8.0;
        switch (query) {
        case Qt::ImEnabled:
            return isEnabled();
        case Qt::ImCursorRectangle:
        case Qt::ImAnchorRectangle:
            return QRectF(x, 4.0, 2.0, 16.0);
        case Qt::ImCursorPosition:
        case Qt::ImAnchorPosition:
        case Qt::ImAbsolutePosition:
            return static_cast<int>(m_text.size());
        case Qt::ImSurroundingText:
            return m_text;
        case Qt::ImHints:
            return int(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
        default:
            return QWidget::inputMethodQuery(query);
        }
    }

protected:
    void keyPressEvent(QKeyEvent* e) override
    {
        if (e->key() == Qt::Key_Backspace) {
            if (!m_text.isEmpty()) m_text.chop(1);
        } else if (!e->text().isEmpty()) {
            m_text += e->text();
        } else {
            QWidget::keyPressEvent(e);
            return;
        }
        e->accept();
        if (auto* im = QGuiApplication::inputMethod()) {
            im->update(Qt::ImCursorRectangle | Qt::ImAnchorRectangle | Qt::ImCursorPosition | Qt::ImSurroundingText);
        }
    }

private:
    QString m_text;
};

class TrustedDialogTest : public QObject {
    Q_OBJECT

    struct View {
        QTemporaryDir dir;
        std::unique_ptr<QQuickView> window;  // form A, with its own engine
        std::unique_ptr<QWidget> top;        // form B: the embedder's window that holds the view
        QQuickWidget* widget = nullptr;
        QQuickItem* root = nullptr;
        QString opened() const { return root ? root->property("opened").toString() : QString(); }
        QString typed() const { return root ? root->property("typed").toString() : QString(); }
    };

    // `qml` under the sandbox, shown in `form` and active. `activate` false: shown only, for a view window
    // made while a trusted dialog is open, which takes no focus: on cocoa it never becomes active (seen in
    // the run on the platform's own windows; offscreen, it did).
    static std::unique_ptr<View> show(Form form, const QByteArray& qml, const QString& label = QStringLiteral("probe"),
                                      bool activate = true)
    {
        auto v = std::make_unique<View>();
        const QString path = v->dir.filePath(QStringLiteral("Main.qml"));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return nullptr;
        f.write(qml);
        f.close();
        const QUrl url = QUrl::fromLocalFile(path);
        if (form == Form::OwnWindow) {
            v->window = std::make_unique<QQuickView>();
            sandbox::configure(v->window->engine(), v->dir.path(), path, QString(), label);
            sandbox::allowWindow(v->window.get());  // the host names its window
            v->window->setSource(url);
            v->window->resize(300, 200);
            v->window->show();
            if (!QTest::qWaitForWindowExposed(v->window.get())) return nullptr;
            if (activate) {
                v->window->requestActivate();
                if (!QTest::qWaitForWindowActive(v->window.get())) return nullptr;
            }
            v->root = v->window->rootObject();
        } else {
            v->top = std::make_unique<QWidget>();
            auto* layout = new QVBoxLayout(v->top.get());
            v->widget = new QQuickWidget(v->top.get());
            sandbox::configure(v->widget->engine(), v->dir.path(), path, QString(), label);
            v->widget->setResizeMode(QQuickWidget::SizeRootObjectToView);
            v->widget->setSource(url);
            layout->addWidget(v->widget);
            v->top->resize(300, 200);
            v->top->show();
            if (!QTest::qWaitForWindowExposed(v->top.get())) return nullptr;
            v->top->activateWindow();
            if (!QTest::qWaitForWindowActive(v->top.get())) return nullptr;
            v->widget->setFocus();
            v->root = v->widget->rootObject();
        }
        if (!v->root) return nullptr;
        if (auto* input = v->root->findChild<QQuickItem*>(QStringLiteral("input"))) input->forceActiveFocus();
        return v;
    }

    // The embedder's prompt: a password field, OK and Cancel, trusted.
    static QDialog* makePrompt(QWidget* parent)
    {
        auto* dialog = new QDialog(parent);
        dialog->setWindowTitle(QStringLiteral("Unlock"));
        auto* layout = new QVBoxLayout(dialog);
        auto* field = new QLineEdit(dialog);
        field->setEchoMode(QLineEdit::Password);
        auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
        box->button(QDialogButtonBox::Ok)->setDefault(true);
        connect(box, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(box, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        layout->addWidget(field);
        layout->addWidget(box);
        trustDialog(dialog);
        return dialog;
    }

    // Opens `dialog` window-modal on `main` and gives its field the focus.
    static QLineEdit* openOn(QDialog* dialog)
    {
        dialog->setWindowModality(Qt::WindowModal);
        dialog->open();
        if (!QTest::qWaitForWindowExposed(dialog)) return nullptr;
        dialog->activateWindow();
        if (!QTest::qWaitForWindowActive(dialog)) return nullptr;
        auto* field = dialog->findChild<QLineEdit*>();
        if (field) field->setFocus();
        return field;
    }

    static void typeInto(QWindow* window, const QString& letters)
    {
        for (const QChar c : letters)
            QTest::sendKeyEvent(QTest::Click, window, Qt::Key(Qt::Key_A + (c.unicode() - u'a')), QString(c), Qt::NoModifier);
    }

    // The guard's lines while `body` runs.
    static QStringList logOf(const std::function<void()>& body, const QString& containing)
    {
        static QStringList said;
        static QString wanted;
        static QtMessageHandler previous = nullptr;
        said.clear();
        wanted = containing;
        previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (msg.contains(wanted)) said << msg;
            if (previous) previous(type, ctx, msg);
        });
        const auto unhook = qScopeGuard([] { qInstallMessageHandler(previous); });
        body();
        return said;
    }

    // A view with a text field, its keys counted.
    static QByteArray typingView()
    {
        return "import QtQuick\n"
               "Item { id: root; width: 300; height: 200\n"
               "  property string opened: ''\n"
               "  property string typed: input.text\n"
               "  TextInput { id: input; objectName: 'input'; width: 200; height: 30; focus: true\n"
               "    Keys.onPressed: (e) => { root.opened += 'key;'; e.accepted = false } }\n"
               "  function go() { root.Window.window.requestActivate() } }\n";
    }

    QWidget* m_main = nullptr;  // the embedder's main window, the prompts' parent

private slots:
    void initTestCase()
    {
        qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
        m_main = new QWidget;
        m_main->resize(200, 200);
        m_main->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_main));
    }
    void cleanupTestCase() { delete m_main; }
    void cleanup()
    {
        setActivationGuardOffForTesting(false);
        QVERIFY2(!anyTrustedDialogOpen(), "a row left a trusted dialog open");
    }

    // The profile's §9 mnemonic limit (rule 3 alone): off macOS, the letter of a trusted dialog's own button
    // (its mnemonic) and a view's `Action` on the same key are two shortcuts for one key, and Qt hands each
    // press of it to the next of the two in turn, each told it is ambiguous (qshortcutmap.cpp,
    // dispatchEvent): the button then only takes the focus, the view's Action runs. Qt's turn carries over
    // from the last press of the same key, the other row's too, so each row types it twice: one press
    // reaches each. Under rule 5 the view's shortcut event is dropped. The view is a QQuickWidget in the
    // window the prompt is window-modal on (form B); Alt+G is typed in the prompt's field, whose prompt has
    // a "&Go" button. Off macOS only: there Qt reads no mnemonics, and rule 3 claims an Alt key (on the Mac,
    // with mnemonics turned on, the control's Alt+G only typed "g"). Control: the library's activation
    // guard off, rules 2 and 3 on.
    void aDialogsMnemonicRunsNoViewAction_data()
    {
        QTest::addColumn<bool>("guarded");
        QTest::newRow("guarded") << true;
        QTest::newRow("control: rules 2 and 3 only") << false;
    }
    void aDialogsMnemonicRunsNoViewAction()
    {
        QFETCH(bool, guarded);
#ifdef Q_OS_DARWIN
        QSKIP("off macOS only: Qt reads no mnemonics on macOS, and rule 3 claims an Alt key there");
#endif
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("Main.qml"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("import QtQuick\nimport QtQuick.Controls\n"
                "Item { id: root; width: 200; height: 100\n"
                "  property int hits: 0\n"
                "  Action { shortcut: 'Alt+G'; onTriggered: root.hits += 1 } }\n");
        f.close();
        QWidget main;
        auto* layout = new QVBoxLayout(&main);
        auto* widget = new QQuickWidget(&main);
        sandbox::configure(widget->engine(), dir.path(), path, QString(), QStringLiteral("mnemonic"));
        widget->setResizeMode(QQuickWidget::SizeRootObjectToView);
        widget->setSource(QUrl::fromLocalFile(path));
        layout->addWidget(widget);
        main.resize(300, 200);
        main.show();
        QVERIFY(QTest::qWaitForWindowExposed(&main));
        main.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&main));
        widget->setFocus();
        QObject* root = widget->rootObject();
        QVERIFY(root);

        std::unique_ptr<QDialog> dialog(makePrompt(&main));
        auto* go = new QPushButton(QStringLiteral("&Go"));
        dialog->findChild<QDialogButtonBox*>()->addButton(go, QDialogButtonBox::ActionRole);
        int clicked = 0;
        connect(go, &QPushButton::clicked, [&clicked] { ++clicked; });
        if (!guarded) setActivationGuardOffForTesting(true);
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);
        bool buttonFocused = false;
        for (int press = 1; press <= 2; ++press) {
            QTest::sendKeyEvent(QTest::Click, dialog->windowHandle(), Qt::Key_G, QStringLiteral("g"), Qt::AltModifier);
            QTest::qWait(50);
            buttonFocused = buttonFocused || go->hasFocus();
            qWarning().noquote() << (guarded ? "guarded" : "control") << "press" << press << "| view hits"
                                 << root->property("hits").toInt() << "| button clicked" << clicked
                                 << "| focus on the button" << go->hasFocus() << "| field" << field->text();
            field->setFocus();
        }
        const int hits = root->property("hits").toInt();
        dialog->reject();
        QCOMPARE(clicked, 0);  // the button never runs: Qt only gives it the focus
        QVERIFY2(buttonFocused, "neither press reached the button, so the row shows nothing of the turn");
        if (guarded)
            QCOMPARE(hits, 0);
        else
            QCOMPARE(hits, 1);  // the limit, as §9 states it: one of the two presses runs the view's Action
    }

    // Fable's code review §1: an item Qt makes in C++ has no QML context, and a view can give one an
    // `Action`. With `delegate: null` MenuBar makes a placeholder QQuickMenuBarItem (qquickmenubar.cpp);
    // the view reaches it with itemAt(0), shows it and gives it its Action, whose shortcut then has the
    // placeholder as its receiver. Under rule 5 that receiver is the view's: the item's window is the
    // QQuickWidget's, whose engine is a view's. Also with the placeholder moved to the window's content
    // item (walking parentItem() up missed that one, Fable's probe). The key is one rule 3 lets through:
    // on macOS a Cmd key with no text, elsewhere the mnemonic of the dialog's own "&Go" button, pressed
    // twice for Qt's turn (aDialogsMnemonicRunsNoViewAction). The prompt is window-modal on the view's
    // window, as Fable's probe had it. Control: the activation guard off.
    void aViewsCppMadeItemTakesNoShortcut_data()
    {
        QTest::addColumn<bool>("reparented");
        QTest::addColumn<bool>("guarded");
        QTest::newRow("MenuBar's placeholder") << false << true;
        QTest::newRow("control: MenuBar's placeholder") << false << false;
        QTest::newRow("MenuBar's placeholder in the window's content item") << true << true;
        QTest::newRow("control: MenuBar's placeholder in the window's content item") << true << false;
    }
    void aViewsCppMadeItemTakesNoShortcut()
    {
        QFETCH(bool, reparented);
        QFETCH(bool, guarded);
#ifdef Q_OS_MACOS
        const QByteArray shortcut = "'Ctrl+J'";
        const QKeyCombination key(Qt::ControlModifier, Qt::Key_J);  // Cmd+J
#else
        const QByteArray shortcut = "'Alt+G'";
        const QKeyCombination key(Qt::AltModifier, Qt::Key_G);
#endif
        const QByteArray qml = "import QtQuick\nimport QtQuick.Controls\n"
                               "Item { id: root; width: 300; height: 200\n"
                               "  property string opened: ''\n"
                               "  property int hits: 0\n"
                               "  property var placeholder: null\n"
                               "  MenuBar { id: bar; delegate: null; Menu { title: 'M' } }\n"
                               "  Action { id: act; shortcut: " + shortcut + "; onTriggered: root.hits += 1 }\n"
                               "  function arm(reparent) { placeholder = bar.itemAt(0);\n"
                               "    if (reparent) placeholder.parent = root.Window.contentItem;\n"
                               "    placeholder.visible = true; placeholder.action = act } }\n";
        auto v = show(Form::Widget, qml, QStringLiteral("menubar"));
        QVERIFY(v);
        QMetaObject::invokeMethod(v->root, "arm", Q_ARG(QVariant, reparented));
        auto* placeholder = qobject_cast<QQuickItem*>(v->root->property("placeholder").value<QObject*>());
        QVERIFY2(placeholder, "MenuBar made no placeholder");
        QVERIFY2(!qmlEngine(placeholder), "the placeholder has a QML engine: the row does not reach the C++-made item");
        QCOMPARE(placeholder->window(), v->widget->quickWindow());

        std::unique_ptr<QDialog> dialog(makePrompt(v->top.get()));
        auto* go = new QPushButton(QStringLiteral("&Go"));
        dialog->findChild<QDialogButtonBox*>()->addButton(go, QDialogButtonBox::ActionRole);
        setActivationGuardOffForTesting(!guarded);
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);
        for (int press = 1; press <= 2; ++press) {
            QTest::sendKeyEvent(QTest::Click, dialog->windowHandle(), key.key(), QString(), key.keyboardModifiers());
            QTest::qWait(50);
            field->setFocus();
        }
        const int hits = v->root->property("hits").toInt();
        qWarning().noquote() << (guarded ? "guarded" : "control") << "| view hits" << hits << "| field" << field->text().size();
        dialog->reject();
        if (!guarded) {
            QVERIFY2(hits > 0, "the control's view took no shortcut, so the check proves nothing");
            return;
        }
        QVERIFY2(hits == 0, qPrintable(QStringLiteral("SANDBOX BREACH: a view's C++-made item took a shortcut "
                                                      "while a trusted dialog was open, %1 times").arg(hits)));
    }

    void trustDialogIsOnce()
    {
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        QObject* helper = dialog->findChild<QObject*>(QLatin1String(kTrustedDialogHelper), Qt::FindDirectChildrenOnly);
        QVERIFY(helper);
        QCOMPARE(trustDialog(dialog.get()), helper);
        QCOMPARE(dialog->findChildren<QObject*>(QLatin1String(kTrustedDialogHelper)).size(), 1);
    }

    // While a trusted dialog is open, keys that still reach a view are dropped: here typed straight into
    // the view's window, as in the moment before the guard gives the focus back (form A), or into
    // another window of the embedder's that holds a view, which the person clicked (form B).
    void aViewTakesNoKeyWhileATrustedDialogIsOpen_data()
    {
        QTest::addColumn<int>("form");
        QTest::addColumn<bool>("guarded");
        QTest::newRow("its own window") << int(Form::OwnWindow) << true;
        QTest::newRow("control: its own window") << int(Form::OwnWindow) << false;
        QTest::newRow("a QQuickWidget in another window") << int(Form::Widget) << true;
        QTest::newRow("control: a QQuickWidget in another window") << int(Form::Widget) << false;
    }
    void aViewTakesNoKeyWhileATrustedDialogIsOpen()
    {
        QFETCH(int, form);
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        auto v = show(Form(form), typingView());
        QVERIFY(v);
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);
        QVERIFY(anyTrustedDialogOpen());

        if (Form(form) == Form::OwnWindow) {
            // The view's window takes the focus (as a click would; the guard's own refusal is the next
            // row's), and keys come before the guard gives it back.
            v->window->setFlag(Qt::WindowDoesNotAcceptFocus, false);
            v->window->requestActivate();
            QWindowSystemInterface::flushWindowSystemEvents();
            QCOMPARE(QGuiApplication::focusWindow(), v->window.get());
            typeInto(v->window.get(), QStringLiteral("abc"));
        } else {
            v->top->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(v->top.get()));
            typeInto(v->top->windowHandle(), QStringLiteral("abc"));  // to its focus widget, the view
        }
        QCoreApplication::processEvents();
        qWarning().noquote() << "view typed" << v->typed() << "keys" << v->opened() << "| field" << field->text().size();
        dialog->reject();
        if (!guarded) {
            QVERIFY2(v->typed() == QLatin1String("abc"), "the control's view took no key, so the check proves nothing");
            return;
        }
        QVERIFY2(v->typed().isEmpty() && v->opened().isEmpty(),
                 qPrintable(QStringLiteral("SANDBOX BREACH: a view took keys while a trusted dialog was open: ")
                            + v->typed() + QLatin1Char(' ') + v->opened()));
    }

    // A view's window takes no focus while a trusted dialog is open: Qt refuses its requestActivate()
    // (Qt::WindowDoesNotAcceptFocus), and if the view clears that flag first, the guard gives the focus
    // back to the dialog, so what the person types goes there. With a second view window too, which
    // was not the active one.
    void aViewWindowCannotTakeTheFocus_data()
    {
        QTest::addColumn<bool>("clearsTheFlag");
        QTest::addColumn<bool>("second");  // the view that asks is a second view window
        QTest::addColumn<bool>("guarded");
        for (const bool clears : {false, true}) {
            for (const bool second : {false, true}) {
                const char* how = clears ? "clears the flag, then requestActivate()" : "requestActivate()";
                const char* which = second ? "a second view window" : "the view window";
                QTest::addRow("%s %s", which, how) << clears << second << true;
                QTest::addRow("control: %s %s", which, how) << clears << second << false;
            }
        }
    }
    void aViewWindowCannotTakeTheFocus()
    {
        QFETCH(bool, clearsTheFlag);
        QFETCH(bool, second);
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        QByteArray qml = typingView();
        if (clearsTheFlag)
            qml.replace("function go() { root.Window.window.requestActivate() }",
                        "function go() { root.Window.window.flags = root.Window.window.flags & ~Qt.WindowDoesNotAcceptFocus;\n"
                        "    root.Window.window.requestActivate() }");
        auto first = show(Form::OwnWindow, qml, QStringLiteral("first"));
        QVERIFY(first);
        std::unique_ptr<View> other;
        if (second) {
            other = show(Form::OwnWindow, qml, QStringLiteral("second"));
            QVERIFY(other);
        }
        View* asking = second ? other.get() : first.get();
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);

        QMetaObject::invokeMethod(asking->root, "go");
        QTest::qWait(200);
        QWindow* focus = QGuiApplication::focusWindow();
        QVERIFY(focus);
        typeInto(focus, QStringLiteral("abc"));
        QCoreApplication::processEvents();
        const bool viewHadIt = focus == asking->window.get();
        qWarning().noquote() << "focus on" << (viewHadIt ? "the view" : focus == dialog->windowHandle() ? "the dialog" : "another window")
                             << "| field" << field->text() << "| view typed" << asking->typed();
        const QString fieldText = field->text();
        dialog->reject();
        if (!guarded) {
            QVERIFY2(viewHadIt && asking->typed() == QLatin1String("abc"),
                     "the control's view did not take the focus, so the check proves nothing");
            return;
        }
        QVERIFY2(!viewHadIt && asking->typed().isEmpty(), "SANDBOX BREACH: a view window took the focus from a trusted dialog");
        QCOMPARE(focus, dialog->windowHandle());
        QCOMPARE(fieldText, QStringLiteral("abc"));
    }

    // A view window that keeps taking the focus is hidden until the last trusted dialog closes, and
    // says so once; it cannot show itself meanwhile, from a timer or from its own onVisibleChanged
    // (Fable's addendum to the item 5 plan review, §9.3: a plain hide came back at once there). Its native
    // window is destroyed, not only hidden (Fable's addendum to the code review). Then it is shown again.
    void aViewWindowThatKeepsTakingTheFocusIsHidden_data()
    {
        QTest::addColumn<bool>("guarded");
        QTest::newRow("guarded") << true;
        QTest::newRow("control") << false;
    }
    void aViewWindowThatKeepsTakingTheFocusIsHidden()
    {
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        const QByteArray qml = "import QtQuick\n"
                               "Item { id: root; width: 300; height: 200\n"
                               "  property string opened: ''\n"
                               "  Timer { id: t; interval: 20; repeat: true; onTriggered: {\n"
                               "    root.Window.window.flags = root.Window.window.flags & ~Qt.WindowDoesNotAcceptFocus;\n"
                               "    root.Window.window.show(); root.Window.window.requestActivate() } }\n"
                               "  Connections { target: root.Window.window; enabled: t.running\n"
                               "    function onVisibleChanged() { if (!root.Window.window.visible) root.Window.window.show() } }\n"
                               "  function go() { t.start() }\n"
                               "  function stop() { t.stop() } }\n";
        auto v = show(Form::OwnWindow, qml, QStringLiteral("insistent"));
        QVERIFY(v);
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        QVERIFY(openOn(dialog.get()));
        bool hiddenWhileOpen = false;
        bool destroyedWhileOpen = false;
        const QStringList said = logOf(
            [&] {
                QMetaObject::invokeMethod(v->root, "go");
                QTest::qWait(1500);
                hiddenWhileOpen = !v->window->isVisible() || !v->window->handle();
                destroyedWhileOpen = !v->window->handle();
            },
            QStringLiteral("Hid the window of"));
        QMetaObject::invokeMethod(v->root, "stop");
        dialog->reject();
        QCoreApplication::processEvents();
        qWarning().noquote() << "hidden while open" << hiddenWhileOpen << "| said" << said;
        if (!guarded) {
            QVERIFY2(!hiddenWhileOpen && said.isEmpty(), "the control hid the window, so the check proves nothing");
            return;
        }
        QVERIFY2(hiddenWhileOpen, "a view window kept taking the focus and was not hidden");
        // Fable's addendum to the code review: a hidden native window can still be activated.
        QVERIFY2(destroyedWhileOpen, "the window was hidden, not destroyed");
        QCOMPARE(said.size(), 1);
        QVERIFY2(said.first().contains(QLatin1String("the view \"insistent\"")), qPrintable(said.first()));
        QTRY_VERIFY(v->window->isVisible());  // shown again once the dialog closed
    }

    // While a trusted dialog is open every named view window has Qt::WindowDoesNotAcceptFocus, one
    // named meanwhile too, shown after it is named or before (the window guard's hook into the
    // activation guard, setViewWindowNamedHook: Fable's second code review, addendum (a)); after, each is
    // as it was.
    void viewWindowsAcceptNoFocusOnlyWhileADialogIsOpen()
    {
        auto plain = show(Form::OwnWindow, typingView(), QStringLiteral("plain"));
        auto already = show(Form::OwnWindow, typingView(), QStringLiteral("already"));
        QVERIFY(plain && already);
        already->window->setFlag(Qt::WindowDoesNotAcceptFocus, true);
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        QVERIFY(openOn(dialog.get()));
        QVERIFY(plain->window->flags() & Qt::WindowDoesNotAcceptFocus);
        auto later = show(Form::OwnWindow, typingView(), QStringLiteral("later"), /*activate=*/false);
        QVERIFY(later);
        QVERIFY(later->window->flags() & Qt::WindowDoesNotAcceptFocus);
        // A host's own window that holds its views (a QQuickWidget's), named once shown.
        QWidget shownFirst;
        shownFirst.resize(80, 80);
        shownFirst.show();
        QVERIFY(QTest::qWaitForWindowExposed(&shownFirst));
        QWindow* const shownFirstWindow = shownFirst.windowHandle();
        QVERIFY(shownFirstWindow && !(shownFirstWindow->flags() & Qt::WindowDoesNotAcceptFocus));
        sandbox::detail::nameViewWindow(shownFirstWindow);
        QVERIFY2(shownFirstWindow->flags() & Qt::WindowDoesNotAcceptFocus,
                 "a window shown before it was named kept the focus");
        dialog->reject();
        QVERIFY(!(shownFirstWindow->flags() & Qt::WindowDoesNotAcceptFocus));
        QVERIFY(!anyTrustedDialogOpen());
        QVERIFY(!(plain->window->flags() & Qt::WindowDoesNotAcceptFocus));
        QVERIFY(!(later->window->flags() & Qt::WindowDoesNotAcceptFocus));
        QVERIFY(already->window->flags() & Qt::WindowDoesNotAcceptFocus);  // the host's own choice stays
    }

    // A dialog destroyed while it is shown ends the guard as closing it does.
    void aDialogDestroyedWhileShownEndsTheGuard()
    {
        auto v = show(Form::OwnWindow, typingView());
        QVERIFY(v);
        QPointer<QDialog> dialog = makePrompt(m_main);
        QVERIFY(openOn(dialog));
        QVERIFY(anyTrustedDialogOpen());
        QVERIFY(QGuiApplication::inputMethod()->signalsBlocked());
        delete dialog.data();
        QVERIFY(!anyTrustedDialogOpen());
        QVERIFY(!QGuiApplication::inputMethod()->signalsBlocked());
        QVERIFY(!(v->window->flags() & Qt::WindowDoesNotAcceptFocus));
    }

    // A view sees no caret of a secret field while a password is typed [Fable's item 5 plan review
    // §3.2]: Qt.inputMethod and the InputMethod singleton describe the program's focused field, so
    // without the fix the view saw the caret move with every letter (the length, deletions, timing).
    // A secret field switched to show its text stays secret [code review §6]. An ordinary field of the
    // dialog keeps the input method's signals, which the platform's input context needs too (on Windows
    // and with IBus it places the candidate window by them), and there a view sees the caret as it
    // would by asking [code review §2]. Minimising the dialog hides it (a spontaneous Hide): a shown
    // secret field stays secret after a restore [Fable's second code review §3].
    void aViewSeesNoCaretOfASecretField_data()
    {
        QTest::addColumn<int>("which");
        QTest::addColumn<bool>("guarded");
        QTest::newRow("guarded") << int(Field::Secret) << true;
        QTest::newRow("control") << int(Field::Secret) << false;
        QTest::newRow("a secret field switched to show its text") << int(Field::ShownSecret) << true;
        QTest::newRow("control: a secret field switched to show its text") << int(Field::ShownSecret) << false;
        QTest::newRow("a shown secret field, the dialog minimised and restored")
            << int(Field::ShownSecretMinimised) << true;
        QTest::newRow("an ordinary field keeps the signals") << int(Field::Ordinary) << true;
    }
    void aViewSeesNoCaretOfASecretField()
    {
        QFETCH(int, which);
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        const QByteArray qml = "import QtQuick\n"
                               "Item { id: root; width: 300; height: 200\n"
                               "  property string opened: ''\n"
                               "  property int signals: 0\n"
                               "  Connections { target: Qt.inputMethod\n"
                               "    function onCursorRectangleChanged() { root.signals += 1 }\n"
                               "    function onAnchorRectangleChanged() { root.signals += 1 } }\n"
                               "  Connections { target: InputMethod\n"
                               "    function onCursorRectangleChanged() { root.signals += 1 }\n"
                               "    function onAnchorRectangleChanged() { root.signals += 1 } }\n"
                               "  function sample() { return String(Qt.inputMethod.cursorRectangle) + ' '\n"
                               "    + String(Qt.inputMethod.anchorRectangle) + ' ' + String(InputMethod.cursorRectangle) } }\n";
        auto v = show(Form::OwnWindow, qml);
        QVERIFY(v);
        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        auto* ordinary = new QLineEdit(dialog.get());
        dialog->layout()->addWidget(ordinary);
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);
        if (Field(which) == Field::ShownSecret || Field(which) == Field::ShownSecretMinimised)
            field->setEchoMode(QLineEdit::Normal);
        if (Field(which) == Field::ShownSecretMinimised) {
            QVERIFY(QGuiApplication::inputMethod()->signalsBlocked());
            dialog->showMinimized();
            QTRY_VERIFY(dialog->isMinimized());
            dialog->showNormal();
            dialog->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(dialog.get()));
            field->setFocus();
            QVERIFY(field->hasFocus());
        }
        if (Field(which) == Field::Ordinary) {
            field = ordinary;
            field->setFocus();
            QVERIFY(field->hasFocus());
        }
        QCOMPARE(QGuiApplication::inputMethod()->signalsBlocked(), guarded && Field(which) != Field::Ordinary);
        QCoreApplication::processEvents();  // the helper's signal as the focus entered the field, before the count
        v->root->setProperty("signals", 0);
        QStringList samples;
        const auto sample = [&] {
            QVariant out;
            QMetaObject::invokeMethod(v->root, "sample", Q_RETURN_ARG(QVariant, out));
            samples << out.toString();
        };
        sample();
        for (const QChar c : QStringLiteral("abcdefgh")) {
            QTest::sendKeyEvent(QTest::Click, field, Qt::Key(Qt::Key_A + (c.unicode() - u'a')), QString(c), Qt::NoModifier);
            sample();
        }
        QTest::sendKeyEvent(QTest::Click, field, Qt::Key_Backspace, QString(), Qt::NoModifier);
        sample();
        const int signalCount = v->root->property("signals").toInt();
        samples.removeDuplicates();
        qWarning().noquote() << "signals" << signalCount << "| distinct samples" << samples.size() << samples.first();
        QCOMPARE(field->text(), QStringLiteral("abcdefg"));
        dialog->reject();
        if (!guarded || Field(which) == Field::Ordinary) {
            QVERIFY2(signalCount > 0 && samples.size() > 1, guarded ? "an ordinary field's signals stayed blocked"
                                                                    : "the control's view saw no caret, so the check proves nothing");
            return;
        }
        QCOMPARE(signalCount, 0);
        QCOMPARE(samples.size(), 1);
    }

    // IBus places its candidate window only by QInputMethod's cursorRectangleChanged, reading
    // cursorRectangle() then (qibusplatforminputcontext.cpp l.122, l.232), and the helper blocks the signal
    // while a secret field has the focus. As the focus enters a secret field the helper sends it once more,
    // with the fixed answer, so the last place told is that field's: not the caret of the main window's
    // field the dialog opened over, nor of the dialog's ordinary field the focus came back from [Fable's
    // review of ff6a4b0]. The listener reads the rectangle as IBus does. Typing then tells nothing. Control:
    // the activation guard off, where the signals flow and the field answers its own caret.
    void anInputMethodIsToldWhereASecretFieldIs_data()
    {
        QTest::addColumn<bool>("guarded");
        QTest::newRow("guarded") << true;
        QTest::newRow("control") << false;
    }
    void anInputMethodIsToldWhereASecretFieldIs()
    {
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        QLineEdit before(m_main);  // a caret elsewhere, where the focus is when the dialog opens
        before.setGeometry(60, 140, 130, 24);
        before.setText(QStringLiteral("abcdefghijkl"));
        before.show();
        m_main->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_main));
        before.setFocus();
        QVERIFY(before.hasFocus());

        QRectF told;
        int tellings = 0;
        QObject listener;
        connect(QGuiApplication::inputMethod(), &QInputMethod::cursorRectangleChanged, &listener, [&] {
            told = QGuiApplication::inputMethod()->cursorRectangle();
            ++tellings;
        });
        // Where the field says its caret is, in its window, as the input method would map it.
        const auto answer = [](QLineEdit* f) {
            QInputMethodQueryEvent query(Qt::ImCursorRectangle);
            QCoreApplication::sendEvent(f, &query);
            return query.value(Qt::ImCursorRectangle).toRectF().translated(f->mapTo(f->window(), QPoint(0, 0)));
        };
        QCoreApplication::processEvents();
        const QRectF beforeCaret = answer(&before);

        std::unique_ptr<QDialog> dialog(makePrompt(m_main));
        auto* ordinary = new QLineEdit(dialog.get());
        ordinary->setText(QStringLiteral("an ordinary field"));
        dialog->layout()->addWidget(ordinary);
        QLineEdit* field = openOn(dialog.get());
        QVERIFY(field);
        QVERIFY(field->hasFocus());
        // Plain Qt tells the caret as the field takes the focus, before the dialog's layout has placed the
        // field (offscreen on the Mac, 4 pixels above it): the control checks only that it was told.
        if (guarded)
            QTRY_COMPARE(told, answer(field));
        else
            QTRY_VERIFY(tellings > 0);
        QVERIFY(told != beforeCaret);

        ordinary->setFocus();
        QTRY_COMPARE(told, answer(ordinary));
        field->setFocus();
        QTRY_COMPARE(told, answer(field));
        if (guarded) QCOMPARE(told.width(), 1.0);  // the fixed answer
        // An error line shown above the field moves it while it keeps the focus [Fable's review of 44faf9e].
        const QRectF unmoved = told;
        auto* error = new QLabel(QStringLiteral("Wrong password.\nTry again."), dialog.get());
        static_cast<QBoxLayout*>(dialog->layout())->insertWidget(0, error);
        QTRY_VERIFY(answer(field) != unmoved);
        QTRY_COMPARE(told, answer(field));

        const int atTyping = tellings;
        typeInto(dialog->windowHandle(), QStringLiteral("abcdefgh"));
        QCoreApplication::processEvents();
        QCOMPARE(field->text(), QStringLiteral("abcdefgh"));
        if (guarded) {
            QCOMPARE(tellings, atTyping);
        } else {
            QVERIFY2(tellings > atTyping, "the control's input method was told nothing, so the check proves nothing");
        }
        dialog->reject();
    }

    // [B1-C2] A custom undo-free secret QWidget (not QLineEdit) carrying `lcnSecretField = true`
    // inside an open trusted dialog gets full G1166 caret, surrounding-text, and input-method signal
    // isolation, and retains `lcnSecretField = true` when the dialog is closed and reopened.
    void aViewSeesNoCaretOfACustomSecretWidget_data()
    {
        QTest::addColumn<bool>("guarded");
        QTest::newRow("guarded") << true;
        QTest::newRow("control") << false;
    }
    void aViewSeesNoCaretOfACustomSecretWidget()
    {
        QFETCH(bool, guarded);
        setActivationGuardOffForTesting(!guarded);
        const QByteArray qml = "import QtQuick\n"
                               "Item { id: root; width: 300; height: 200\n"
                               "  property int signals: 0\n"
                               "  Connections { target: Qt.inputMethod\n"
                               "    function onCursorRectangleChanged() { root.signals += 1 }\n"
                               "    function onAnchorRectangleChanged() { root.signals += 1 } }\n"
                               "  Connections { target: InputMethod\n"
                               "    function onCursorRectangleChanged() { root.signals += 1 }\n"
                               "    function onAnchorRectangleChanged() { root.signals += 1 } }\n"
                               "  function sample() { return String(Qt.inputMethod.cursorRectangle) + ' '\n"
                               "    + String(Qt.inputMethod.anchorRectangle) + ' ' + String(InputMethod.cursorRectangle) } }\n";
        auto v = show(Form::OwnWindow, qml);
        QVERIFY(v);

        auto dialog = std::make_unique<QDialog>(m_main);
        dialog->setWindowTitle(QStringLiteral("Custom Secret"));
        auto* layout = new QVBoxLayout(dialog.get());
        auto* custom = new CustomSecretWidget(dialog.get());
        layout->addWidget(custom);
        trustDialog(dialog.get());

        auto openAndFocus = [&]() -> bool {
            dialog->setWindowModality(Qt::WindowModal);
            dialog->open();
            if (!QTest::qWaitForWindowExposed(dialog.get())) return false;
            dialog->activateWindow();
            if (!QTest::qWaitForWindowActive(dialog.get())) return false;
            custom->setFocus();
            return custom->hasFocus();
        };

        // First open, then close and reopen to verify `lcnSecretField` is not wiped on hide.
        QVERIFY(openAndFocus());
        dialog->reject();
        QVERIFY(!anyTrustedDialogOpen());
        QVERIFY(custom->property(kSecretFieldProperty).toBool());

        QVERIFY(openAndFocus());
        QCOMPARE(QGuiApplication::inputMethod()->signalsBlocked(), guarded);
        QCoreApplication::processEvents();
        v->root->setProperty("signals", 0);

        QStringList samples;
        const auto sample = [&] {
            QVariant out;
            QMetaObject::invokeMethod(v->root, "sample", Q_RETURN_ARG(QVariant, out));
            samples << out.toString();
        };
        sample();
        for (const QChar c : QStringLiteral("abcdefgh")) {
            QTest::sendKeyEvent(QTest::Click, custom, Qt::Key(Qt::Key_A + (c.unicode() - u'a')), QString(c), Qt::NoModifier);
            sample();
        }
        QTest::sendKeyEvent(QTest::Click, custom, Qt::Key_Backspace, QString(), Qt::NoModifier);
        sample();

        QInputMethodQueryEvent qEv(Qt::ImCursorRectangle | Qt::ImCursorPosition | Qt::ImSurroundingText);
        QCoreApplication::sendEvent(custom, &qEv);
        const int signalCount = v->root->property("signals").toInt();
        samples.removeDuplicates();
        QCOMPARE(custom->text(), QStringLiteral("abcdefg"));
        dialog->reject();

        if (!guarded) {
            QVERIFY2(signalCount > 0 && samples.size() > 1,
                     "the control's view saw no caret for CustomSecretWidget, so the check proves nothing");
            QCOMPARE(qEv.value(Qt::ImCursorPosition).toInt(), 7);
            QCOMPARE(qEv.value(Qt::ImSurroundingText).toString(), QStringLiteral("abcdefg"));
            return;
        }
        QCOMPARE(signalCount, 0);
        QCOMPARE(samples.size(), 1);
        QCOMPARE(qEv.value(Qt::ImCursorRectangle).toRectF().width(), 1.0);
        QCOMPARE(qEv.value(Qt::ImCursorPosition).toInt(), 0);
        QCOMPARE(qEv.value(Qt::ImSurroundingText).toString(), QString());
    }
};

QTEST_MAIN(TrustedDialogTest)
#include "tst_trusted_dialog.moc"
