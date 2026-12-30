#pragma once
// The trusted-dialog helper (profile §7.6 rules 2, 3 and 5) [G1166], in LcnQt::guard_widgets. The
// embedder's trusted dialogs (a password prompt, a confirmation) are Qt Widgets; a view is QML in the
// same process. A dialog the embedder passes to trustDialog():
//
// - claims every key typed into it from every shortcut (rule 3): a view's Controls `Action`, and so a
//   `Button`'s or a `MenuItem`'s, registers its shortcut with QtQuick.Templates' own matcher, which
//   says yes while the focus is in a transient child of the view's window, the dialog. A key reaches
//   the shortcut map only if the focused widget and its parents up to the window leave its
//   ShortcutOverride ignored (QApplication::notify), so the dialog, the last parent, claims it, with
//   one exception on each platform:
//   - macOS: a ShortcutOverride with no text and Cmd or Ctrl held, which is how the menu bar asks
//     before it takes a key equivalent (qcocoansmenu.mm): Cmd+Q and Cmd+M still work. A key typed
//     with Cmd or Ctrl carries text, so the dialog claims it.
//   - elsewhere: Alt with the letter of one of the dialog's own visible, enabled buttons (its
//     mnemonic). The dialog claims AltGr (Windows reports it as Ctrl+Alt) and Alt with any other
//     letter.
//   The claim also covers arrows, F-keys and macOS dead keys, which carry no text.
// - ends a half-typed shortcut whenever it becomes the active window (rule 2): while a shortcut of
//   several keys is half typed (`Action { shortcut: "W, S" }`), Qt sends no ShortcutOverride at all and
//   the next key goes straight to the shortcut map (qwindowsysteminterface.cpp). Qt's own reset is
//   private, so the helper offers the map a key no shortcut can name (Key_Dead_Greek).
// - counts as an open trusted dialog while it is shown (rule 5): then, in the whole process, no view
//   takes a key (the activation guard): key, input-method and shortcut events for a view are dropped, a
//   view's window that takes the focus gives it back to the newest open dialog, and the windows the host
//   names do not accept the focus. A view's receiver is an object its engine made, an item in a window
//   the host named, or an item Qt made in C++ (a view can give MenuBar's placeholder an `Action`) in a
//   QQuickWidget that shows a view or in no QQuickWidget at all [Fable's code review §1]. Mouse events
//   are not covered. A view window that takes the focus more than 5 times in a second loses its platform
//   window (QWindow::destroy()) until the last dialog closes, then is shown again: a host that ends the
//   view meanwhile deletes the window (hide() or close() alone leave it to come back).
// - keeps a secret field's caret from the views [Fable's item 5 plan review §3.2; code review §2, §6]:
//   Qt.inputMethod and the InputMethod singleton describe the whole program's focused field, so a view
//   would see the caret of a password move (its length, deletions and timing). While a secret field of an
//   open dialog has the focus — either a QLineEdit with an echo mode other than Normal, or any QWidget
//   with the dynamic Qt property `lcnSecretField` (`kSecretFieldProperty`) set to true (for custom
//   undo-free secret inputs per CONSENT-PROMPT.md §2.3) — the signals of
//   QGuiApplication::inputMethod() are blocked (only then: the platform's own input context listens to
//   them too, and places the candidate window by them on Windows and with IBus), and the field answers
//   the caret, anchor, position and text queries of QInputMethodQueryEvent with fixed values. As the focus
//   enters such a field, and as the field moves, the signal goes out once more, with the fixed answer:
//   IBus places the candidate window only by it, and would keep the caret of the field the focus came
//   from, or the field's old place. A QLineEdit stays secret while its dialog is open once it was, through
//   a "show password" switch; a widget explicitly carrying `lcnSecretField = true` keeps it across reopens.
// - has a first moment, if one of its buttons is named as the one that says no (`kCancelProperty`). An app can
//   choose when a dialog comes up, so a press that was meant for the app must not be a yes. Until the dialog was on
//   the screen for firstMomentMs() and a little more, it refuses a press of the mouse anywhere but on that button,
//   Return and Enter but in a secret field, and on any other button every key but Tab and Esc. A refused press of the
//   mouse is refused up to its release and brings no menu, and the focus stays where it was. The moment begins again
//   with a refused press, when the dialog is active again, and, for the buttons and Return only, when another button
//   comes or moves. No button is switched off, since that is the dialog's own rule, and click() counts at once. The C
//   table's trust_dialog does the same.
//
// What a view can still do: Qt.inputMethod's commit(), reset(), hide() and show() act on the dialog's
// input method, so a view can disturb an input method in use in the dialog, though it learns nothing from
// that. Without rule 5 (a host that does not count its dialogs), off macOS, Alt with the letter of one of
// the dialog's own buttons reaches a view's shortcut on the same key every other press: Qt hands each
// press of a key two shortcuts share to the next of them in turn (qshortcutmap.cpp, ambigCount), and the
// button only takes the focus. Under rule 5 the view's turn is dropped.
//
// The helper uses Qt's private shortcut map (Qt6::GuiPrivate), tied to the one Qt the library builds
// against.

#include <QGuiApplication>
#include <QObject>
#include <QStyleHints>

#include <algorithm>

class QDialog;
class QKeyEvent;

namespace lcn::qt {

// The helper is `dialog`'s child with this name (a test takes it away for its controls).
inline constexpr char kTrustedDialogHelper[] = "lcnTrustedDialog";

// Dynamic Qt property marking any QWidget child of an open trusted QDialog as a secret field
// protected by G1166 input-method caret/signal isolation (also set automatically on QLineEdit
// children with echoMode() != QLineEdit::Normal).
inline constexpr char kSecretFieldProperty[] = "lcnSecretField";

// Dynamic Qt property, true on the button of a trusted dialog that says no. A dialog that has one when it is shown has
// a first moment (above). The default button says nothing about it: in a dialog to save it is "Save".
inline constexpr char kCancelProperty[] = "lcnCancel";

// Dynamic Qt property of a dialog with a first moment while it is shown: whether the moment is over. To be read.
inline constexpr char kTakesYesProperty[] = "lcnTakesYes";

// How long the first moment is: the time in which the system still takes a second click for a part of the first one,
// and at least half a second.
inline int firstMomentMs() { return std::max(500, QGuiApplication::styleHints()->mouseDoubleClickInterval()); }

// Makes `dialog` a trusted dialog, before it is shown. Once per dialog: a second call returns the
// helper already there. Needs the application object.
QObject* trustDialog(QDialog* dialog);

// Whether a trusted dialog is shown anywhere in the process.
bool anyTrustedDialogOpen();

// What the helper does, for the tests and for an embedder that claims keys elsewhere.
// Whether the dialog claims the key of `e`, a ShortcutOverride that reached it.
bool promptKeepsKey(const QDialog* dialog, const QKeyEvent* e);
// Ends a shortcut of several keys that is half typed.
void endHalfTypedShortcut();

// For the tests' controls only, while no trusted dialog is open: with `off`, the next dialogs claim
// their keys and end a half-typed shortcut, but the activation guard and the caret fix do nothing.
void setActivationGuardOffForTesting(bool off);

}  // namespace lcn::qt
