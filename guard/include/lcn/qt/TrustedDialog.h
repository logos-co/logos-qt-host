#pragma once
// The trusted-dialog helper (profile §7.6 rules 2, 3 and 5) [G1166]. The embedder's trusted dialogs (a
// password prompt, a confirmation) are Qt Widgets; a view is QML in the same process. A dialog the
// embedder passes to trustDialog():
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
//   takes a key (ViewWindows.h, the activation guard): key, input-method and shortcut events for a
//   view are dropped, a view's window that takes the focus gives it back to the newest open dialog,
//   and the windows the host names do not accept the focus. Mouse events are not covered.
// - keeps a secret field's caret from the views [Fable's item 5 plan review §3.2]: Qt.inputMethod and
//   the InputMethod singleton describe the whole program's focused field, so a view would see the
//   caret of a password move (its length, deletions and timing). While a dialog is open the signals
//   of QGuiApplication::inputMethod() are blocked, and a field of the dialog with an echo mode other
//   than Normal answers the caret, anchor, position and text queries of QInputMethodQueryEvent with
//   fixed values.
//
// What a view can still take: off macOS, Alt with a letter of the dialog's own buttons, when the view
// has a `Button` with the same `&` letter; Qt runs the view's action and only moves the focus to the
// dialog's button. It types nothing.
//
// The helper uses Qt's private shortcut map (Qt6::GuiPrivate), tied to the one Qt the library builds
// against.

#include <QObject>

class QDialog;
class QKeyEvent;

namespace lcn::qt {

// The helper is `dialog`'s child with this name (a test takes it away for its controls).
inline constexpr char kTrustedDialogHelper[] = "lcnTrustedDialog";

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
