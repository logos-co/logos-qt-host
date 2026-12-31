# Changelog

## Unreleased

- The view-stub emitter, format 1, for darwin-arm64, linux-x86_64, linux-aarch64 and windows-x86_64
  (`liblcn_viewstub`, `lcn-viewstub`, docs/STUB-FORMAT.md).
- `liblcn_stubcheck`: the before-load check and the trusted-native list (docs/TRUSTED-NATIVE.md).
- The default package holds no test program; the licences, BLAKE3's included, are installed.
- On Windows, `lcn-viewstub` reads its arguments as UTF-16, so an output path outside the code page works.
- `tools/regen-vectors` checks each released file under the format its name gives (`format<N>.txt`).
- `hostPkgs`: the nixpkgs for the Qt host's process, exported for Basecamp and the port. It is this repository's
  own nixpkgs, release-26.11, with Qt 6.12.1 (asserted); its Windows set is UCRT.
- View kit (`view-kit/`, `view-kit-qml/`, `docs/VIEW-KIT.md`, `G1210`–`G1216`): canonical `include/lcn/qt/qml_imports.hpp`
  retiring the temporary `logos-view-module-runtime` flake input (`G1160`), Qt-free `logos-qml-check` and `lcn-view-kit`
  (view metadata, deterministic format-1 stub staging, `manifest.edn`, multi-module `merge-manifest`, Qt-free Nix packaging
  helpers), and QtQuick-only `Logos.ViewKit` in-view `Popup.Item` text-control context menus for Form A and Form B.
- Form B shared Qt host (`G1220`–`G1227`): `bin/lcn-qt-host --group` on `liblcn_member` v3 (`lcn_group_run`,
  `LCN_MEMBER_SHARED`, `lcn_current_member_host_data()`), multi-member `QmlAdapter`, beside-program `embedder-module`
  and `lcn_tn_distinct_modules` in `liblcn_stubcheck`, pure-C `include/lcn/form_b_host.h` (`lcn_form_b_host_v1()`),
  revised `G1109` synchronous withdraw with `hasActiveJsFrame(const QQmlEngine*)` and bounded shutdown drain,
  cross-platform `LcnQt::embed` (`FormBEmbedder` + macOS/Linux POSIX `FormAFileService`), and live `logos-core-nim`
  multi-member host-group E2E verification (`qt-host-shared-core-e2e`).
- Linux Form A: menus, dialogs, combo boxes and tooltips of a view open where they belong and at their full size. The
  view's window had an overlay of 0x0, so a popup that takes its width from it was drawn 0 pixels wide, others opened
  in the wrong place, and a modal dialog dimmed and blocked nothing.
- Linux Form A: a `TapHandler` in a view hears of taps, and with it the design system's right-click menu opens; double
  clicks arrive; and `Menu.popup()` opens at the pointer, not at 10,10. The view's mouse events went past the part of
  Qt that notes where and when a press was. For the same reason a list goes on after a flick, a drawer opens by a short
  quick pull, and a shaky hand neither ends a long press nor starts a drag.
- Linux Form A: hover ends when the pointer leaves a view. A tooltip stayed open and a row stayed lit until the pointer
  came back.
- Linux Form A: the wheel scrolls a view as it scrolls a window. A list moved for the first notch only, until it was
  clicked, and then not for the first notch after the click; a notch went two thirds of the way; and the small steps of
  a touchpad did nothing.
- Linux Form A: the program that embeds views, and the views in it, type by the person's own keyboard layout. Both typed
  by the US one, whatever the desktop's. In a view, dead keys and the Compose key work now, a held key repeats, Tab
  goes to the view's next field and not to the program's, the number pad, Page Up and Down and F1 to F12 arrive, and a
  click or a turn of the wheel comes with Shift and Ctrl. And the program no longer ends at the first key where its keyboard files are missing. The keys come by an interface of
  ours, `lcn_view_keyboard_v1`, so this is profile 2: a view host of an earlier version is refused, and the other way
  round (`G1484`). `FormACompositor` has to be started before any other `QWaylandCompositor` of the program, and does not
  start after one. An embedder needs a key of its own now that takes the keyboard out of a view (profile, §4). F6 is the
  usual one, so an app gives it no meaning.
- Linux Form A: a view that ends at a bad moment no longer takes the program that embeds it down, and all other views
  with it. The program used freed memory if a view ended while it was being mounted or showed a frame, or just before a
  click on it. All earlier versions with Form A have this fault, and it is set off from the sandboxed side: it was shown
  with view hosts made to end, or to stop reading, at such a moment. `FormACompositor::detachClient` may now be called
  from a slot of the compositor; the view's widget and its connection go by `deleteLater`. A slot of the compositor, or
  what an event of the view's widget calls (a listener of the focus, an event filter), must not run an event loop.
- Linux, both forms: an app that ends while the person is busy in its file dialog no longer takes the program that embeds
  it down. "Replace it?", "Delete it?", "File not found" and two of the dialog's menus are Qt's own event loops inside
  the dialog, and the dialog was deleted under them. All earlier versions with a file dialog that does not block have
  this fault; a crash of the app at such a moment is enough. A dialog that ended is deleted, hidden, once no event loop
  runs but the program's first: a program that stays in a loop within its loop keeps such dialogs until that one is over.
- Linux, both forms: the dialogs to open and to save a file that an app asks for are always Qt's own
  (`FormAFileServiceOptions::systemDialogs`). A desktop's dialog came up if the environment named the desktop.
- A trusted dialog that names its Cancel (`kCancelProperty`) takes no press as a yes in its first moment: the
  double-click time, and at least half a second. An app chooses when such a dialog comes up, so the second click of a
  double click or a held Return could be the yes. Cancel works at once. A dialog that names none is as before.
- Linux, both forms: "Save", "Open" and "Replace it?" in the file dialogs of an app have that first moment. The app
  suggests the name and "Save" was on from the start, so an app could get a file by a click that was meant for it.
- macOS, Windows: the system's dialog to open or to save a file for an app opens only when no button and no key is down
  and the last press or release was a double-click time ago, at least half a second. The app waits that long for its
  dialog. Where the system declines to draw it, the app is told that the person cancelled, and a line in the log says
  why.
- macOS: the system's dialog to open or to save a file says for which module it is, on its button ("Save for
  “notes_ui”"). Its title said so, but the dialog is a sheet and shows none.
- Linux, both programs: icons, an app's own picture and cards with a shadow show (`G1485`). The design system drew them by
  an effect, which Qt Quick's software renderer leaves out. No view has to be built again: the host has the controls.
- Built for the specs at `91b1e4cd`: C mapping revision 8, Runtime Control 6 (`G1496`). What is native and was built for
  an earlier revision has to be built again: the host, an embedder, a native module, an app's backend. It refuses the new
  Runtime. The package of a view alone stays as it is.
