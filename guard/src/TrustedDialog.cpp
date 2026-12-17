#include <lcn/qt/TrustedDialog.h>

#include <lcn/qt/SandboxLogging.h>
#include <lcn/qt/ViewWindows.h>

#include <QAbstractButton>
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
#include <QPointer>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSet>
#include <QSignalBlocker>

#include <algorithm>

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

// The process's trusted dialogs and what the guard changed while one is open. One per process (the
// library is linked once per process, README).
struct State {
    QList<QPointer<QDialog>> open;  // shown trusted dialogs, the newest last
    bool active = false;            // what the first dialog changed is in force
    bool offForTesting = false;
    ActivationGuard* guard = nullptr;
    bool inputMethodWasBlocked = false;
    // The view windows given Qt::WindowDoesNotAcceptFocus while a dialog is open (the bit was not set).
    QList<QPointer<QWindow>> unfocusable;
    // Bounce times per view window, and the windows hidden for bouncing too often (and whether each
    // was shown when hidden).
    QHash<const QWindow*, QList<qint64>> bounces;
    QHash<const QWindow*, QPointer<QWindow>> hidden;
    QSet<const QWindow*> hiddenLogged;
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

// Whether `obj`, the receiver of an event, is a view's: a window the host named, an item in one, a
// QQuickWidget showing a view's engine (the first receiver of a key there), or any object a view's
// engine made (a `Window` of its own, an item, a `Shortcut`, an `Action`: the last two receive
// QEvent::Shortcut themselves).
bool belongsToView(QObject* obj)
{
    if (!obj) return false;
    if (auto* window = qobject_cast<QWindow*>(obj); window && sandbox::detail::isNamedViewWindow(window)) return true;
    if (auto* widget = qobject_cast<QQuickWidget*>(obj)) return isViewEngine(widget->engine());
    if (auto* item = qobject_cast<QQuickItem*>(obj)) {
        if (item->window() && sandbox::detail::isNamedViewWindow(item->window())) return true;
    }
    return isViewEngine(qmlEngine(obj));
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
    return label.isEmpty() ? QStringLiteral("a view") : QStringLiteral("the view \"%1\"").arg(label);
}

QDialog* newestOpen() { return anyOpen() ? state().open.last().data() : nullptr; }

void makeUnfocusable(QWindow* window)
{
    State& s = state();
    if (!window || (window->flags() & Qt::WindowDoesNotAcceptFocus)) return;
    window->setFlag(Qt::WindowDoesNotAcceptFocus, true);
    s.unfocusable << window;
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
        window->hide();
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
        auto* field = qobject_cast<QLineEdit*>(obj);
        if (!field || field->echoMode() == QLineEdit::Normal || !engaged()) return false;
        auto* dialog = qobject_cast<QDialog*>(field->window());
        if (!dialog || !state().open.contains(dialog)) return false;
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

ActivationGuard* guard()
{
    State& s = state();
    if (!s.guard && qApp) s.guard = new ActivationGuard(qApp);
    return s.guard;
}

// The first trusted dialog opened: the input method's signals stop, and every view window stops
// taking the focus.
void opened(QDialog* dialog)
{
    State& s = state();
    s.open.removeAll(dialog);
    s.open << dialog;
    if (s.active || s.offForTesting) return;
    s.active = true;
    QInputMethod* im = QGuiApplication::inputMethod();
    s.inputMethodWasBlocked = im->signalsBlocked();
    im->blockSignals(true);
    for (QWindow* window : sandbox::detail::namedViewWindows()) makeUnfocusable(window);
}

// No trusted dialog is open any more (the last one hidden, or destroyed while shown): everything
// back as it was.
void settle()
{
    State& s = state();
    s.open.removeAll(QPointer<QDialog>());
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

void closed(QDialog* dialog)
{
    state().open.removeAll(dialog);
    settle();
}

// The helper: on the dialog, it claims the keys, ends a half-typed shortcut when the dialog becomes
// active, and counts the dialog as open while it is shown.
class Helper final : public QObject {
public:
    explicit Helper(QDialog* dialog) : QObject(dialog), m_dialog(dialog)
    {
        setObjectName(QLatin1String(kTrustedDialogHelper));
        dialog->installEventFilter(this);
        if (dialog->isVisible()) opened(dialog);
    }
    ~Helper() override
    {
        if (m_dialog)
            closed(m_dialog);
        else
            settle();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* e) override
    {
        if (watched != m_dialog) return false;
        switch (e->type()) {
        case QEvent::Show:
            opened(m_dialog);
            break;
        case QEvent::Hide:
            closed(m_dialog);
            break;
        case QEvent::WindowActivate:
            endHalfTypedShortcut();
            break;
        case QEvent::ShortcutOverride:
            if (promptKeepsKey(m_dialog, static_cast<QKeyEvent*>(e))) {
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
    QPointer<QDialog> m_dialog;
};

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

namespace sandbox::detail {
// A window the host names while a trusted dialog is open takes no focus either.
void viewWindowNamed(QWindow* window)
{
    if (engaged()) makeUnfocusable(window);
}
}  // namespace sandbox::detail

}  // namespace lcn::qt
