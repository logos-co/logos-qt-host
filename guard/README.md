# The guard library

`liblcn_qt_guard` (`LcnQt::guard`, static, C++17) holds what a Qt program needs to show views it does not trust
in its own process: the QML sandbox, the window guard, the trusted-dialog helper and its activation guard, a
view's log lines and console calls, and the QML resource checks [G1159]. It is the same code in every Qt host,
and it holds no program's name: the program that shows views (the embedder) names itself at start [G1161].
The trusted-dialog helper and its activation guard, the library's only Qt Widgets code, are
`liblcn_qt_guard_widgets` (`LcnQt::guard_widgets`, which links `LcnQt::guard`): a program that links only
`LcnQt::guard`, as a view host, loads no Qt Widgets, so none of Qt Widgets' resources (its styles' images) is
a `qrc:` address a view can load there. `LcnQt::guard_headers` is header-only, for a module that only refuses Qt's path-handing modules on engines of
its own (`RefusedModulesInterceptor.h`) [G1162].

The rules a view is held to are `docs/PRESENTATION-PROFILE.md` §7. The decisions are `docs/DECISIONS.md`
G1159–G1169.

## Building with it

- **Qt 6.12.1 from `hostPkgs` only.** The library uses Qt's private API, and its CMake refuses any other
  version.
- **One image per process.** The window guard, the drop refuser, the shortcut matcher, the trusted-dialog
  guard, the image limits, the view log and the opener's provider are one per process. The view log tells the
  embedder's lines by the module the library is linked into. Link the static library into one image only:
  the program, or one shared library of its own.
- **No QML debugging in the process.** Nothing linked into a program that shows views is built with
  `QT_QML_DEBUG` or makes a `QQmlDebuggingEnabler`. The switch is process-wide, and with it Qt's debug
  connector and its preview service (the QML reload) reach every view's engine. Programs made with
  `qt_add_executable` pass `-DQT_QML_NO_QML_PREVIEW=ON`, so Qt 6.12 adds no `<program>_qmlpreview` target.
  Test each released program: started with `-qmljsdebugger=port:<n>,block`, it must print Qt's line
  `Ignoring "-qmljsdebugger=` and must not wait (`tst_qml_sandbox`'s `qmlDebuggingStaysOff` checks this for
  the library's own test program).
- **The embedder's own QML loads none of Qt's QML modules that views may not use.** Qt imports a module
  whose types the process already has without reading its qmldir, so the module list no longer holds for
  it. `refusedModulesInProcess()` checks this before each view loads, for every module under Qt's import roots
  that is off the list (`AllowedQtModules.h`): the six path-handing ones and the rest. Every import root outside
  the program's own folders counts as Qt's: the embedder's own QML modules on `QML_IMPORT_PATH` are counted, and
  then no view loads. Kept in the program's folder, the `appLibDir` given to `configure()` or `qrc:`, they are
  not counted, and a view can import them, the embedder's choice.

## What an embedder calls

At start, in this order:

1. `lcn::qt::setEmbedderNames()`, before anything else of the library's (`Embedder.h`).
2. `lcn::qt::clearViewWideningVariables()` and `lcn::qt::sandbox::refuseNativeMenus()`, before the
   application object.
3. After the application: `QQuickStyle::setStyle("Basic")`, `lcn::qt::sandbox::installViewLog()`,
   `lcn::qt::installQmlOpenUrlRefusal()`, `lcn::qt::sandbox::installCombinedShortcutMatcher()` (before any
   QML loads) and `lcn::qt::sandbox::refuseViewWindows()`. The style is Basic because a view may import only
   that one: with macOS's default style or Fusion in the embedder's QML, the process has that style's types,
   `refusedModulesInProcess()` names it, and no view loads.

For each view, before its engine loads anything:

1. `refuseViewFolders()`: the resource checks on its folders. Load nothing if it refuses.
2. `configure()`.
3. `refusedModulesInProcess()`: load nothing unless it is empty.
4. `allowWindow()` for the host's own window, and `refuseDrops()` on the surface.

For each trusted dialog (a password prompt, a confirmation), `lcn::qt::trustDialog()` once. Custom non-`QLineEdit` undo-free secret `QWidget` inputs inside a trusted dialog may set `widget->setProperty(lcn::qt::kSecretFieldProperty, true)` (`"lcnSecretField"`) to receive the same `G1166` caret, focus, and input-method protection (`G1217`, `B1-C2`).
If something other than the person can bring the dialog about, name the button that says no first: `cancel->setProperty(lcn::qt::kCancelProperty, true)`. The dialog then takes no press as a yes in its first moment (`G1166`).

## Known limits

- **A view can end the process it runs in.** For one, `Component.setData` or `loadUrl` on a declared `Component`, then
  `createObject`, uses an object index of the old document: it crashes, or makes the wrong object, on Qt 6.12.1
  (`setData` on 6.10.2 as well; `tst_qml_sandbox` pins both crashes). Another, new in Qt 6.12.1: Qt unregisters
  the types it named after a file by names they were not registered by, when the file's name (starting with a
  capital) has a space next to a sign or another space, a line break, or a comma before a C++ word, which ends
  the process when the file is opened a second time. `refuseViewFolders()` refuses such a file, so a package named so gets a line instead
  of a crash; a view can still do it on purpose, with two `Qt.createQmlObject` calls on one URL that each have
  an inline component (`tst_qml_sandbox` pins the file's case) [G1165]. On Linux the process is the view's own
  host; on macOS and Windows it is the embedder's. Only one process per view changes that.
- **Writes Qt hands a view** (`textDocument.saveAs`, `Canvas.save`, `grabToImage`) **and a worker's reads**
  get through in an unconfined process. A view host confined by the operating system refuses them.
- **The activation guard** keeps keys and focus from a view while a trusted dialog is open, the mnemonic of
  one of the dialog's own buttons included. It does not cover the mouse, nor `Qt.inputMethod`'s `commit()`,
  `reset()`, `hide()` and `show()`, which act on the dialog's input method (the view learns nothing from them).
  In a field switched to show a password, an input method's candidate list does not follow the caret: it shows
  where the fixed answer puts the caret, at the field's left edge (checked by hand on macOS with `ime_probe`;
  on Windows and with IBus expected the same).
  A view window it hides is shown again when the last dialog closes: a host that ends such a view meanwhile
  deletes its window.
- **Qt's own text-editing menu** is a window of its own, so the window guard refuses it in a view [G1167].
  A view can imitate it, so it is not told apart to keep quiet: a view gets one warning for a window that
  looks like that menu and one for any other, and neither uses up the other.
- **The resource checks see a folder once.** Its files can change between the check and the engine's
  reads. Until logosd's view code goes (phase 6), the checks exist twice, here and in logosd: a fix to one
  is made in both.

## Tests

`nix build .#lcn-qt-guard-tests` builds the library and runs every test offscreen. The guard's rows
(`tst_view_windows`, `tst_trusted_dialog`) are installed under `libexec/lcn-qt-guard-tests/`. Run them once
more with `QT_QPA_PLATFORM` set to the platform's own (`cocoa`, `windows`, `wayland`) in a logged-in session:
the platform's windows behave differently from offscreen ones.
