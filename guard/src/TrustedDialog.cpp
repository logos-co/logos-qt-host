#include <lcn/qt/TrustedDialog.h>

#include <lcn/qt/SandboxLogging.h>
#include <lcn/qt/ViewWindows.h>

#include <QAbstractButton>
#include <QApplication>
#include <QBasicTimer>
#include <QContextMenuEvent>
#include <QDialog>
#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QHash>
#include <QInputMethod>
#include <QInputMethodQueryEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QList>
#include <QMouseEvent>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSet>
#include <QSignalBlocker>

#include <algorithm>
#include <utility>

// QShortcutMap is Qt's private API, tied to the one Qt this library builds against. On macOS its headers
// bring in CoreFoundation, whose ConditionalMacros.h defines `pascal` as nothing: included last.
#include <private/qguiapplication_p.h>
#include <private/qshortcutmap_p.h>

namespace lcn::qt {

namespace {

// After this many bounces of one view window within kBounceWindowMs, the window is hidden until the
// last trusted dialog closes [G1166].
constexpr int kBouncesBeforeHiding = 5;
constexpr qint64 kBounceWindowMs = 1000;

class ActivationGuard;
void tellSecretCaret();

// The process's trusted dialogs and what the guard changed while one is open. One per process (the
// library is linked once per process, README).
struct State {
    // Shown trusted dialogs, the newest last. QObject: a dialog being destroyed is a QWidget by then,
    // and a QPointer<QDialog> would cast it (UBSan, Linux run 4).
    QList<QPointer<QObject>> open;
    bool active = false;            // what the first dialog changed is in force
    bool offForTesting = false;
    ActivationGuard* guard = nullptr;
    bool inputMethodWasBlocked = false;
    // The view windows given Qt::WindowDoesNotAcceptFocus while a dialog is open (the bit was not set).
    QList<QPointer<QWindow>> unfocusable;
    // Bounce times per view window, the windows hidden for bouncing too often (shown again when the last
    // dialog closes: a host that ends such a view meanwhile deletes its window, TrustedDialog.h), and those
    // named in the log. Keyed by address: a window is forgotten in all three when it is deleted (Fable's
    // code review §5).
    QHash<const QWindow*, QList<qint64>> bounces;
    QHash<const QWindow*, QPointer<QWindow>> hidden;
    QSet<const QWindow*> hiddenLogged;
    QSet<const QWindow*> watched;  // a window whose QObject::destroyed forgets it
    QElapsedTimer clock;
};

State& state()
{
    static State s;
    return s;
}

void settle();

bool anyOpen()
{
    settle();
    return !state().open.isEmpty();
}

// A trusted dialog is open and the guard acts.
bool engaged()
{
    settle();
    return state().active;
}

bool isViewEngine(const QQmlEngine* engine)
{
    return engine && !engine->property(sandbox::kViewFolderProperty).toString().isEmpty();
}

// The engine of the QQuickWidget whose own window is `window`, if one shows it.
QQmlEngine* engineOfWidgetShowing(const QQuickWindow* window)
{
    if (!window) return nullptr;
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidget* widget : widgets) {
        auto* quick = qobject_cast<QQuickWidget*>(widget);
        if (quick && quick->quickWindow() == window) return quick->engine();
    }
    return nullptr;
}

// Whether `obj`, the receiver of an event, is a view's: a window the host named, an item in one, a
// QQuickWidget showing a view's engine (the first receiver of a key there), or any object a view's
// engine made (a `Window` of its own, an item, a `Shortcut`, an `Action`: the last two receive
// QEvent::Shortcut themselves). An item Qt makes in C++ has no QML context, and a view can give one an
// `Action` (MenuBar's placeholder with `delegate: null`, `itemAt(0)`: Fable's code review §1): it is the
// view's of the QQuickWidget that shows its window, and with none, a view's (fail closed: an embedder's
// own C++-made item in a window of its own loses its shortcuts while a dialog is open).
bool belongsToView(QObject* obj)
{
    if (!obj) return false;
    if (auto* window = qobject_cast<QWindow*>(obj); window && sandbox::detail::isNamedViewWindow(window)) return true;
    if (auto* widget = qobject_cast<QQuickWidget*>(obj)) return isViewEngine(widget->engine());
    if (auto* item = qobject_cast<QQuickItem*>(obj)) {
        QQuickWindow* window = item->window();
        if (window && sandbox::detail::isNamedViewWindow(window)) return true;
        if (const QQmlEngine* engine = qmlEngine(item)) return isViewEngine(engine);
        const QQmlEngine* shown = engineOfWidgetShowing(window);
        return shown == nullptr || isViewEngine(shown);
    }
    return isViewEngine(qmlEngine(obj));
}

// Internal marker set alongside `kSecretFieldProperty` when `TrustedDialog` automatically marked a
// `QLineEdit` from its echo mode, so closing the dialog resets only auto-marked line edits while
// preserving `lcnSecretField = true` explicitly set on custom undo-free secret QWidgets [B1-C2].
constexpr char kSecretFieldAutoProperty[] = "lcnSecretFieldAuto";

// Whether `obj` is a secret field of an open trusted dialog: either any QWidget explicitly marked
// with `lcnSecretField = true` or a QLineEdit seen with an echo mode other than Normal [G1166, B1-C2].
bool isSecretField(QObject* obj)
{
    auto* widget = qobject_cast<QWidget*>(obj);
    if (!widget) return false;
    auto* dialog = qobject_cast<QDialog*>(widget->window());
    if (!dialog || !state().open.contains(dialog)) return false;
    if (auto* field = qobject_cast<QLineEdit*>(widget); field && field->echoMode() != QLineEdit::Normal) {
        field->setProperty(kSecretFieldProperty, true);
        field->setProperty(kSecretFieldAutoProperty, true);
    }
    return widget->property(kSecretFieldProperty).toBool();
}

// At each opening the dialog's QLineEdit fields are secret as their echo mode says, and stay so until
// it closes. Widgets explicitly marked `lcnSecretField = true` keep their property across reopens.
void markSecretFields(QDialog* dialog, bool open)
{
    const QList<QLineEdit*> fields = dialog->findChildren<QLineEdit*>();
    for (QLineEdit* field : fields) {
        if (!open) {
            if (field->property(kSecretFieldAutoProperty).toBool()) {
                field->setProperty(kSecretFieldProperty, QVariant());
                field->setProperty(kSecretFieldAutoProperty, QVariant());
            }
        } else if (field->echoMode() != QLineEdit::Normal) {
            field->setProperty(kSecretFieldProperty, true);
            field->setProperty(kSecretFieldAutoProperty, true);
        }
    }
}

// The input method's signals are blocked while a secret field of an open trusted dialog has the focus,
// and only then: the platform's own input context listens to them too (on Windows and with IBus they
// place the candidate window), so an ordinary field of a dialog keeps them, and there a view sees the
// caret as by polling anyway (Fable's code review §2).
void updateInputMethodBlock()
{
    State& s = state();
    if (!qGuiApp || !s.active) return;
    const bool secret = isSecretField(QGuiApplication::focusObject());
    QGuiApplication::inputMethod()->blockSignals(s.inputMethodWasBlocked || secret);
}

// The view's label, for a log line: as the host named the view's engine.
QString labelOf(QWindow* window)
{
    QQmlEngine* engine = nullptr;
    if (auto* view = qobject_cast<QQuickView*>(window)) engine = view->engine();
    if (!engine) engine = qmlEngine(window);
    if (!engine) {
        if (auto* quick = qobject_cast<QQuickWindow*>(window)) {
            const QList<QQuickItem*> items
                = quick->contentItem() ? quick->contentItem()->childItems() : QList<QQuickItem*>();
            for (QQuickItem* item : items) {
                engine = qmlEngine(item);
                if (engine) break;
            }
        }
    }
    const QString label = engine ? engine->property(sandbox::kViewLabelProperty).toString() : QString();
    return label.isEmpty() ? QStringLiteral("a view") : QStringLiteral("the view %1").arg(sandbox::quoted(label));
}

QDialog* newestOpen() { return anyOpen() ? qobject_cast<QDialog*>(state().open.last().data()) : nullptr; }

void makeUnfocusable(QWindow* window)
{
    State& s = state();
    if (!window || (window->flags() & Qt::WindowDoesNotAcceptFocus)) return;
    window->setFlag(Qt::WindowDoesNotAcceptFocus, true);
    s.unfocusable << window;
}

// Forgets `window` in the bounce state when it is deleted: a new window at the same address starts
// clean (Fable's code review §5).
void forgetWhenDestroyed(QWindow* window)
{
    State& s = state();
    if (!window || s.watched.contains(window) || !QCoreApplication::instance()) return;
    s.watched.insert(window);
    QObject::connect(window, &QObject::destroyed, QCoreApplication::instance(), [window] {
        State& st = state();
        st.bounces.remove(window);
        st.hidden.remove(window);
        st.hiddenLogged.remove(window);
        st.watched.remove(window);
    });
}

// A view window took the focus while a trusted dialog is open: give it back to the newest dialog.
// Queued, so it runs after Qt has finished the activation. Too many in a second and the window is
// hidden until the last dialog closes.
void bounce(const QPointer<QWindow>& window)
{
    State& s = state();
    QDialog* dialog = engaged() ? newestOpen() : nullptr;
    if (!window || !dialog) return;
    if (!s.clock.isValid()) s.clock.start();
    const qint64 now = s.clock.elapsed();
    forgetWhenDestroyed(window.data());
    QList<qint64>& times = s.bounces[window.data()];
    times.erase(std::remove_if(times.begin(), times.end(), [now](qint64 t) { return now - t >= kBounceWindowMs; }),
        times.end());
    times << now;
    if (times.size() > kBouncesBeforeHiding && !s.hidden.contains(window.data())) {
        if (!s.hiddenLogged.contains(window.data())) {
            s.hiddenLogged.insert(window.data());
            qCWarning(sandbox::lcLcnSandbox).noquote()
                << QStringLiteral("Hid the window of %1 until the trusted dialog closes: it took the focus %2 times "
                                  "in one second while the dialog was open")
                       .arg(labelOf(window), QString::number(times.size()));
        }
        s.hidden.insert(window.data(), window);
        const QSignalBlocker quiet(window.data());  // no handler of the view's shows it again here
        // Destroyed, not only hidden: a hidden native window can still be activated (Fable's addendum to
        // the code review). Shown again, it is made again.
        window->destroy();
    }
    dialog->activateWindow();
    dialog->raise();
}

class ActivationGuard final : public QObject {
public:
    explicit ActivationGuard(QObject* parent) : QObject(parent)
    {
        qApp->installEventFilter(this);
        connect(qApp, &QGuiApplication::focusWindowChanged, this, [](QWindow* window) {
            if (!engaged() || !window || !sandbox::detail::isNamedViewWindow(window)) return;
            QMetaObject::invokeMethod(
                state().guard, [w = QPointer<QWindow>(window)] { bounce(w); }, Qt::QueuedConnection);
        });
        connect(qApp, &QGuiApplication::focusObjectChanged, this, [] {
            updateInputMethodBlock();
            tellSecretCaret();
        });
    }

    bool eventFilter(QObject* obj, QEvent* e) override
    {
        switch (e->type()) {
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::InputMethod:
        case QEvent::Shortcut:
            if (!engaged() || !belongsToView(obj)) return false;
            return true;  // dropped: no view takes a key while a trusted dialog is open
        case QEvent::ShortcutOverride: {
            if (!engaged() || !belongsToView(obj)) return false;
            // Claimed, so no shortcut runs on it, except as promptKeepsKey lets one through (the menu
            // bar's Cmd+Q on macOS); its Shortcut event, if a view's, is dropped above.
            if (keepsKey(static_cast<QKeyEvent*>(e))) e->accept();
            return true;
        }
        case QEvent::InputMethodQuery:
            return answerForSecretField(obj, static_cast<QInputMethodQueryEvent*>(e));
        case QEvent::Move:
            // A secret field with the focus moved (an error line shown above it): IBus is told its new place.
            if (engaged() && obj == QGuiApplication::focusObject() && isSecretField(obj)) tellSecretCaret();
            return false;
        case QEvent::Show:
            // A view window the host shows while a dialog is open takes no focus either, and one hidden
            // for bouncing stays hidden until the last dialog closes.
            if (auto* window = qobject_cast<QWindow*>(obj);
                window && engaged() && sandbox::detail::isNamedViewWindow(window)) {
                makeUnfocusable(window);
                if (state().hidden.contains(window)) {
                    const QSignalBlocker quiet(window);
                    window->destroy();
                    return true;
                }
            }
            return false;
        default:
            return false;
        }
    }

private:
    // As promptKeepsKey, for a key a view's window would get: everything but the macOS menu bar's ask.
    static bool keepsKey(const QKeyEvent* e)
    {
#ifdef Q_OS_MACOS
        return !(e->text().isEmpty() && (e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)));
#else
        Q_UNUSED(e);
        return true;
#endif
    }

    // A secret field of an open trusted dialog answers the caret, anchor, position and text queries with
    // fixed values, so a view reading Qt.inputMethod or InputMethod sees no caret move [Fable's item 5
    // plan review §3.2]. The rest as QWidget::event answers them.
    static bool answerForSecretField(QObject* obj, QInputMethodQueryEvent* query)
    {
        auto* field = qobject_cast<QWidget*>(obj);
        if (!field || !engaged() || !isSecretField(field)) return false;
        updateInputMethodBlock();  // a field made secret after it took the focus
        const QRectF fixed(
            field->contentsRect().left(), field->contentsRect().top(), 1, field->contentsRect().height());
        const Qt::InputMethodQueries queries = query->queries();
        for (uint bit = 0; bit < 32; ++bit) {
            const uint mask = 1u << bit;
            if (!(uint(queries) & mask)) continue;
            const auto q = Qt::InputMethodQuery(mask);
            QVariant v;
            switch (q) {
            case Qt::ImCursorRectangle:
            case Qt::ImAnchorRectangle:
                v = fixed;
                break;
            case Qt::ImCursorPosition:
            case Qt::ImAnchorPosition:
            case Qt::ImAbsolutePosition:
                v = 0;
                break;
            case Qt::ImSurroundingText:
            case Qt::ImCurrentSelection:
            case Qt::ImTextBeforeCursor:
            case Qt::ImTextAfterCursor:
                v = QString();
                break;
            default:
                v = field->inputMethodQuery(q);
                if (q == Qt::ImEnabled && !v.isValid() && field->isEnabled()) v = true;  // as QWidget::event
                break;
            }
            query->setValue(q, v);
        }
        query->accept();
        return true;
    }
};

// A window the host names while a trusted dialog is open takes no focus either. Windows named before
// the guard exists are all in namedViewWindows() when the first dialog opens.
void viewWindowNamed(QWindow* window)
{
    if (engaged()) makeUnfocusable(window);
}

ActivationGuard* guard()
{
    State& s = state();
    if (!s.guard && qApp) {
        s.guard = new ActivationGuard(qApp);
        sandbox::detail::setViewWindowNamedHook(&viewWindowNamed);
    }
    return s.guard;
}

// A trusted dialog opened. At the first, every view window stops taking the focus; at each, the input
// method's signals stop while a secret field has the focus.
void opened(QDialog* dialog)
{
    State& s = state();
    s.open.removeAll(dialog);
    s.open << dialog;
    markSecretFields(dialog, true);
    if (s.offForTesting) return;
    if (!s.active) {
        s.active = true;
        s.inputMethodWasBlocked = QGuiApplication::inputMethod()->signalsBlocked();
        for (QWindow* window : sandbox::detail::namedViewWindows()) makeUnfocusable(window);
    }
    updateInputMethodBlock();
}

// No trusted dialog is open any more (the last one hidden, or destroyed while shown): everything
// back as it was.
void settle()
{
    State& s = state();
    s.open.removeAll(QPointer<QObject>());
    if (!s.active || !s.open.isEmpty()) return;
    s.active = false;
    if (qGuiApp) QGuiApplication::inputMethod()->blockSignals(s.inputMethodWasBlocked);
    for (const QPointer<QWindow>& window : std::as_const(s.unfocusable)) {
        if (window) window->setFlag(Qt::WindowDoesNotAcceptFocus, false);
    }
    s.unfocusable.clear();
    const auto hidden = s.hidden;
    s.hidden.clear();
    s.bounces.clear();
    for (const QPointer<QWindow>& window : hidden) {
        if (window) window->show();
    }
}

void closed(const QObject* dialog)
{
    state().open.removeAll(dialog);
    settle();
}

// The first moment of a dialog that names its Cancel (TrustedDialog.h). In front of all the program's events while the
// dialog is shown: its fields and lists take presses too, and some of them are made late.
class FirstMoment final : public QObject {
public:
    explicit FirstMoment(QDialog* dialog) : QObject(dialog), m_dialog(dialog) {}

    void dialogShown()
    {
        const QList<QAbstractButton*> buttons = m_dialog->findChildren<QAbstractButton*>();
        const auto cancel = std::find_if(buttons.begin(), buttons.end(),
            [](const QAbstractButton* button) { return button->property(kCancelProperty).toBool(); });
        if (cancel == buttons.end()) return;
        m_cancel = *cancel;
        m_seen = false;
        m_onlyButtons = false;
        m_pressRefused = false;
        m_time.stop();
        m_dialog->setProperty(kTakesYesProperty, false);
        qApp->installEventFilter(this);
    }

    void dialogHidden()
    {
        m_time.stop();
        qApp->removeEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* e) override
    {
        switch (e->type()) {
        case QEvent::Paint:
        case QEvent::Show:
        case QEvent::Move:
        case QEvent::WindowActivate:
        case QEvent::WindowUnblocked:
        case QEvent::Shortcut:
        case QEvent::KeyPress:
        case QEvent::ContextMenu:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
            if (watched->isWindowType()) m_focus = m_dialog->focusWidget();
            break;
        default:
            return false;
        }
        auto* widget = qobject_cast<QWidget*>(watched);
        if (!widget || !isOfTheDialog(widget->window())) return false;
        const bool isButton = qobject_cast<QAbstractButton*>(widget) != nullptr;
        switch (e->type()) {
        case QEvent::Paint:
            // Not before: a dialog can wait behind another one until it is on the screen.
            if (!m_seen && widget->window() == m_dialog) {
                m_seen = true;
                begin();
            }
            return false;
        case QEvent::Show:
        case QEvent::Move:
            // What is under the mouse is new again, but in a list or a field it is not.
            if (isButton && widget != m_cancel) begin(m_onlyButtons || takesYes());
            return false;
        case QEvent::WindowActivate:
        case QEvent::WindowUnblocked:
            if (widget == m_dialog) begin();
            return false;
        case QEvent::Shortcut:
            if (!isButton) return false;
            break;
        case QEvent::KeyPress:
            if (!mayBeYes(static_cast<QKeyEvent*>(e), isButton)) return false;
            break;
        // What belongs to a refused press: a list marks a file for the one, and can open it for the other. Where the
        // menu comes with the release, that can be after the moment.
        case QEvent::MouseMove:
            return m_pressRefused && static_cast<QMouseEvent*>(e)->buttons() != Qt::NoButton;
        case QEvent::MouseButtonRelease:
            return m_pressRefused;
        case QEvent::ContextMenu:
            if (m_pressRefused && static_cast<QContextMenuEvent*>(e)->reason() == QContextMenuEvent::Mouse) return true;
            break;
        default:
            m_pressRefused = false;
            break;
        }
        if (widget == m_cancel || takesYes()) return false;
        if (m_onlyButtons && !isButton && e->type() != QEvent::KeyPress) return false;
        begin(m_onlyButtons);  // somebody who clicks on and on gets through only after a pause
        if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick) {
            m_pressRefused = true;
            giveFocusBack();
        }
        return true;
    }

    // After the time a last round: a press that waited while the program stood still comes after the timer on some
    // platforms, and must still be too early.
    void timerEvent(QTimerEvent*) override
    {
        if (std::exchange(m_lastRound, true)) {
            m_time.stop();
            m_dialog->setProperty(kTakesYesProperty, true);
        } else {
            m_time.start(kLastRoundMs, this);
        }
    }

private:
    static constexpr int kLastRoundMs = 50;

    // The popup of a field's completer too: it hands Return on to its field, and no event filter sees that.
    bool isOfTheDialog(const QWidget* window) const
    {
        const QWidget* field = window->windowType() == Qt::Popup ? window->focusProxy() : nullptr;
        return window == m_dialog || (field && field->window() == m_dialog);
    }

    bool mayBeYes(const QKeyEvent* key, bool onAButton) const
    {
        if (onAButton) {
            return key->key() != Qt::Key_Tab && key->key() != Qt::Key_Backtab && !key->matches(QKeySequence::Cancel);
        }
        // A field that does not use Return leaves it to the dialog: so it is the focus that counts, not the receiver.
        const bool enter = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
        return enter && !isSecretField(m_dialog->focusWidget());
    }

    // Qt gives the focus to what is pressed before that sees the press. On a button, Space would be the yes later.
    void giveFocusBack()
    {
        QWidget* before = m_focus ? m_focus : m_cancel;
        if (before && before != m_dialog->focusWidget()) before->setFocus();
    }

    bool takesYes() const { return m_dialog->property(kTakesYesProperty).toBool(); }

    void begin(bool onlyButtons = false)
    {
        if (!m_seen) return;
        m_onlyButtons = onlyButtons;
        m_dialog->setProperty(kTakesYesProperty, false);
        m_lastRound = false;
        m_time.start(firstMomentMs(), Qt::PreciseTimer, this);  // the others may end early
    }

    QDialog* const m_dialog;
    QPointer<QWidget> m_cancel;
    QPointer<QWidget> m_focus;  // when the mouse was pressed
    QBasicTimer m_time;
    bool m_seen = false;
    bool m_onlyButtons = false;  // and Return, which presses one
    bool m_lastRound = false;
    bool m_pressRefused = false;  // the last one of the mouse
};

// The helper: on the dialog, it claims the keys, ends a half-typed shortcut when the dialog becomes
// active, and counts the dialog as open while it is shown.
class Helper final : public QObject {
public:
    explicit Helper(QDialog* dialog) : QObject(dialog), m_dialog(dialog), m_firstMoment(new FirstMoment(dialog))
    {
        setObjectName(QLatin1String(kTrustedDialogHelper));
        dialog->installEventFilter(this);
        if (dialog->isVisible()) {
            opened(dialog);
            m_firstMoment->dialogShown();
        }
    }
    // Deleted with its dialog (hidden by then: ~QDialog hides it) or alone, a test's control.
    ~Helper() override { closed(m_dialog); }

protected:
    bool eventFilter(QObject* watched, QEvent* e) override
    {
        if (watched != m_dialog) return false;
        // Events from ~QWidget, the dialog's children going: it is no QDialog any more.
        auto* dialog = qobject_cast<QDialog*>(watched);
        if (!dialog) return false;
        switch (e->type()) {
        case QEvent::Show:
            opened(dialog);
            m_firstMoment->dialogShown();
            break;
        case QEvent::Hide:
            // Minimised (a spontaneous Hide), a secret field switched to show its text stays marked, so
            // it is still secret once restored [Fable's second code review §3].
            if (!e->spontaneous()) markSecretFields(dialog, false);
            closed(dialog);
            if (m_firstMoment) m_firstMoment->dialogHidden();
            break;
        case QEvent::WindowActivate:
            endHalfTypedShortcut();
            break;
        case QEvent::ShortcutOverride:
            if (promptKeepsKey(dialog, static_cast<QKeyEvent*>(e))) {
                e->accept();
                return true;
            }
            break;
        default:
            break;
        }
        return false;
    }

private:
    // Its parent, so never dangling here; compared by address only, and read as a QDialog through
    // qobject_cast.
    QObject* const m_dialog;
    const QPointer<FirstMoment> m_firstMoment;
};

// IBus places the candidate window only when cursorRectangleChanged is emitted (qibusplatforminputcontext.cpp
// l.122), which is blocked while a secret field has the focus: it would keep the caret of the field or window
// that had the focus before, or the field's old place. So the signal goes out once more as the focus enters a
// secret field and as that field moves, with the fixed answer; a view learns no more from it. Queued: the
// field's place in the window is set after the focus change or the move [Fable's reviews of ff6a4b0 and
// 44faf9e].
void tellSecretCaret()
{
    QMetaObject::invokeMethod(
        state().guard,
        [] {
            State& s = state();
            if (!s.active || !isSecretField(QGuiApplication::focusObject())) return;
            QInputMethod* im = QGuiApplication::inputMethod();
            im->blockSignals(s.inputMethodWasBlocked);
            emit im->cursorRectangleChanged();
            updateInputMethodBlock();
        },
        Qt::QueuedConnection);
}

}  // namespace

bool promptKeepsKey(const QDialog* dialog, const QKeyEvent* e)
{
#ifdef Q_OS_MACOS
    Q_UNUSED(dialog);
    // Cmd is Qt's Control here, Ctrl its Meta.
    return !(e->text().isEmpty() && (e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)));
#else
    if ((e->modifiers() & ~Qt::KeypadModifier) != Qt::AltModifier) return true;
    const QKeySequence pressed(e->keyCombination());
    const QList<QAbstractButton*> buttons = dialog->findChildren<QAbstractButton*>();
    return std::none_of(buttons.begin(), buttons.end(), [&pressed](const QAbstractButton* b) {
        return b->isVisible() && b->isEnabled() && !b->shortcut().isEmpty() && b->shortcut() == pressed;
    });
#endif
}

// A sequence has at most four keys, and no shortcut can name Key_Dead_Greek, so one key ends any of
// them; the loop only bounds it.
void endHalfTypedShortcut()
{
    QGuiApplicationPrivate* app = QGuiApplicationPrivate::instance();
    if (!app) return;
    QShortcutMap& map = app->shortcutMap;
    for (int i = 0; i < 4 && map.state() == QKeySequence::PartialMatch; ++i) {
        QKeyEvent key(QEvent::ShortcutOverride, Qt::Key_Dead_Greek, Qt::NoModifier);
        map.tryShortcut(&key);
    }
}

QObject* trustDialog(QDialog* dialog)
{
    if (!dialog) return nullptr;
    if (QObject* helper = dialog->findChild<QObject*>(QLatin1String(kTrustedDialogHelper), Qt::FindDirectChildrenOnly))
        return helper;
    if (!guard()) return nullptr;
    return new Helper(dialog);
}

bool anyTrustedDialogOpen() { return anyOpen(); }

void setActivationGuardOffForTesting(bool off) { state().offForTesting = off; }

}  // namespace lcn::qt
