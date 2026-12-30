# The Logos Qt View Kit

The view kit builds, checks, and packages Logos Qt view modules for `qt-host.presentation.2` (`docs/PRESENTATION-PROFILE.md`), and provides in-view `Popup.Item` text controls (`Logos.ViewKit`) for Qt 6.12.1.

## 1. Two Strictly Layered Outputs (`G1213`, `Q2-C7`)

| Output | Contents | Qt Dependency |
|---|---|---|
| `packages.<sys>.lcn-view-kit` | `bin/logos-qml-check`, `bin/lcn-view-kit`, `lib/liblcn_view_kit_core.a`, `include/lcn/qt/qml_imports.hpp` (+ compat `include/logos/qt/view/qml_imports.hpp`), `share/lcn-view-kit/qt_view_config.cddl` | **None** (pure C++17 + C11; verified by `checks.<sys>.view-kit-no-qt`) |
| `packages.<sys>.lcn-view-kit-qml` | `LcnQt::view_kit_qml` static library embedding `qrc:/qt/qml/Logos/ViewKit/` | Qt 6.12.1 `Core`, `Qml`, `Quick`, `QuickControls2` ONLY (**zero Qt Widgets**; verified by `checks.<sys>.view-kit-qml-no-widgets`) |

Headless consumers (`packages.<sys>.default` and `packages.<sys>.lcn-view-kit`) never pull Qt6.

## 2. Single Source of Truth for Allowed QML Imports (`G1210`)

`include/lcn/qt/qml_imports.hpp` (with compatibility alias `include/logos/qt/view/qml_imports.hpp`) is the ONE canonical list read by both run-time `LcnQt::guard` (`AllowedQtModules.h`, `SharedLogosModules.h`) and build-time `logos-qml-check`. It retires `G1160`'s temporary `logos-view-module-runtime` flake input and adds `"ViewKit"` to `kReservedLogosModules` (`{"View", "ViewKit", "Testing"}`), preventing any untrusted view tree from shadowing `Logos.ViewKit`.

## 3. Build-Time QML & Resource Checker (`logos-qml-check`, `G1212`)

```sh
logos-qml-check [--tests] [--module <uri>]... [--view-dir <dir>]
                [--exempt-backend <rel>] [--no-resource-check] <file or folder>...
logos-qml-check --list
```

Absorbs both `logos-view-module-runtime`'s T1 source scanner and `logos-module-builder`'s resource checks on top of `lcn::qt::resources::checkFolder` (`O_NOFOLLOW`) and `lcn::qt_host::validateViewResourceFolder`:
- **`[import]` / `[import-path]`**: enforces `lcn/qt/qml_imports.hpp`, refuses `Use::Dependency` & `kRefusedQtModules`, refuses `..`, `\`, leading `/`, leading `:/`, and any URI scheme (`qrc:`, `http:`, `https:`, `file:`, etc.) in string imports, and refuses `--module` or `qmldir` `module` claiming `QML`, `Qt*`, or reserved/shared `Logos.<X>`.
- **`[window]` / `[popup-type]`** (`PRESENTATION-PROFILE.md` §7.4): refuses `Window {}`, `ApplicationWindow {}`, and any `popupType` other than `Popup.Item`.
- **`[type]` / `[net]` / `[url]` / `[open-url]` / `[dynamic-qml]` / `[file-write]` / `[string-escape]`**: refuses `DropArea`, `FileDialog`, `FolderDialog`, `MessageDialog`, `ColorDialog`, `FontDialog`, `FolderListModel`, `Settings`, `StandardPaths`, `WorkerScript`, `XMLHttpRequest`, `WebSocket`, `fetch()`, external/`qrc:`/`:` URLs in `source:`/`setSource`/`Qt.createComponent`/`Qt.include`/`Qt.resolvedUrl` (after full JS/QML `\xHH`/`\uHHHH`/`\u{H...}`/octal/line-continuation unescaping across strings and template literals, failing closed on malformed `\x`/`\u` escapes), `Qt.openUrlExternally`, `Qt.createQmlObject`, `.setData()`, `.loadUrl()`, `textDocument`, `saveToFile`, and `save(<arg>)`.
- **`[symlink]` / `[resource]` / `[qmldir]` / `[filename]` / `[view-cbor]`**: refuses symlinks (`O_NOFOLLOW`, even under `--no-resource-check`), non-regular files, native code by name or magic bytes (ELF, Mach-O 32/64 thin & fat32/fat64, PE `MZ`), compiled QML (`.qmlc`/`.jsc`/`.mjsc`), HFS+-ignored Unicode characters, non-ASCII or plugin-loading `qmldir` (`isQmldir`), Qt 6.12.1 type-unregistration crash filenames (`G1165`, exact `.js`/`.qml`/`.mjs` and Long-S `.jſ`/`.mjſ` suffixes), and invalid `view.cbor` / `entry` / PNG `icon`. Also scans Long-S `.jſ`/`.mjſ` script files.

## 4. Packaging & D1 Integration (`lcn-view-kit`, `G1211`, `G1215`)

- `lcn-view-kit emit-meta` encodes deterministic RFC 8949 §4.2.1 `view.cbor` (`qt_view.metadata` format 1).
- `lcn-view-kit stage` validates the view folder with `logos-qml-check`, emits untouched format-1 stubs via `liblcn_viewstub` (`lib/lib<mod>.view.{so,dylib,dll}`), copies `schema/qt_view_config.cddl`, isolates all view resources under `<module>/`, supports `--requires <cbor-hex>[=single|all-runtime-visible]` (emitting PM §4 `provider_requirement` with required `cardinality`, default `"single"`), and writes `manifest.edn` (4-key `logos.schema_commitment`, consumer-only, NO `default_artifact`, NO `live_reconfiguration`, exact `G73` platform mapping including `darwin-arm64` -> `darwin-aarch64`) + `view-stage.cbor`.
- `lcn-view-kit merge-manifest` combines a backend stage (`manifest.cbor` from `lcn-pkg pack --stage-only`) with a view stage (`view-stage.cbor`) into a single multi-module `manifest.edn` + `variants/`, failing closed on mismatched `(variant id, platform)` sets, duplicate modules/IDs/paths, unsafe paths, **any** backend-stage artifact targeting `<view_module>` or `<view_module>/...` regardless of `kind`, or any view-stage `module-binary` under `<view_module>/`.
- `lcn-view-kit config-decl` / `config-input` emit 5-key `logos.module_configuration` CBOR envelopes using the single-source-of-truth roots in `host/src/QtViewConfigRoots.hpp`.
- Flake `lib.{checkQmlDirFor,mkViewModuleFor,mkViewPackageFor}` expose Qt-free Nix builders with `dontStrip`/`dontPatchELF`/`dontFixup`/`dontFixDarwinDylibNames` (`STUB-FORMAT.md` §6.1).
- Integrates with `logosd` D1 via `configure-module-install`: `resource = { subdir: "<mod>", config_field: "resource_folder" }`, `host_channels = [{ name: "surface", target_module: "<embedder>", require_display: true }]` (Form A), and `logos-core-nim.display` (`{}`) / `logos-core-nim.host-ambient` (`{}`).

## 5. In-View Text-Control Context Menu (`Logos.ViewKit`, `G1214`)

Qt 6.12.1's `Basic/impl/TextEditingContextMenu.qml` sets `popupType: Qt.platform.pluginName !== "wayland" ? Popup.Window : Popup.Item`, which `LcnQt::guard` refuses in both Form B (`cocoa`/`windows`) and Linux Form A (`QT_QPA_PLATFORM=offscreen`, `G1185`).

`Logos.ViewKit` (embedded at `qrc:/qt/qml/Logos/ViewKit/` in `lcn-qt-view-host` and `lcn-qt-host`) provides:
- `ViewTextContextMenu`: `Menu` with `popupType: Popup.Item`, `property Item editor: null`, plain `MenuItem`s (zero `Action` shortcuts in `QShortcutMap`), password `echoMode` Cut/Copy disable, `readOnly` guards, and null-`editor` teardown safety.
- Drop-in controls: `ViewTextField`, `ViewTextArea`, `ViewSpinBox`, `ViewDoubleSpinBox`, `ViewComboBox`, and `ViewSearchField`.
- On Linux Form A, `WaylandViewSurface::handlePointerButton` forwards `wl_pointer` right-click (`BTN_RIGHT`) as `QMouseEvent(Qt::RightButton)` to the offscreen `QQuickRenderControl` `QQuickWindow`, where Qt 6.12.1's `QQuickWindowPrivate::maybeSynthesizeContextMenuEvent` opens `ViewTextContextMenu` inside the `wl_shm` surface (`TestFormAE2E::formARightClickOpensInViewContextMenu`). Unadapted plain `TextField`/`TextArea` controls continue to be refused and logged under `G1167`.

## 6. Runtime `Logos.View 1.0` & Shared `Logos::DesignSystem` (`G1219`)

- `QmlAdapter` registers `Logos.View 1.0` (`Backend` + `Host`, protected with `qmlProtectModule("Logos.View", 1)`) backed by `S1` `logos-sdk-cpp` `RouteSet` over optional paired `<view_module>/backend.lcnbd` + `<view_module>/backend.schema.cbor` (`O_NOFOLLOW`), with async route open off the GUI thread, `G1109` route cut before `engine->setInterrupted(true)` and `onWithdraw`, `[G1035]` sensitive CBOR wiping, `CONSENT-PROMPT.md` §2.2 control/bidi enforcement in `ViewHost`, and complete removal of `Host.prompt` (`O4`).
- Both `lcn-qt-view-host` and `lcn-qt-host` statically link `Logos::DesignSystem` (`Logos.Theme`, `Logos.Icons`, `Logos.Controls`, `Logos.Layouts` at `qrc:/qt/qml/Logos/...`, zero `Qt6::Widgets`), built against `hostPkgs`'s exact Qt 6.12.1. Because `lcn-qt-host` statically embeds `Logos::DesignSystem` with `WHOLE_ARCHIVE`, Form B trusted-native shell modules loaded into `lcn-qt-host` MUST NOT link a second static copy of `Logos::DesignSystem` (`B2-C2` single-image invariant).
- **The backend's route is kept for as long as the view lives.** It is renewed before its end, and the view hears nothing of that. When the backend goes away (`Backend.ready` turns false), calls and file transfers under way fail once with the Runtime's code and nothing is sent again; the host opens the route again when the backend is back, reads the view state and the models anew, and `ready` turns true. `Backend.stopped(error)` comes when the outage lasts longer than 2 seconds, or at once when the route was refused for another reason than a backend that is down or starting. **It is not final:** load your data whenever `ready` turns true, not once at the start, and do not close the view on `stopped`.
- A signal whose event is refused for good, because the app's rules do not grant it for example, is never raised; its name is in the log, and the view works without it.
- **On Linux every view is drawn by Qt Quick's software renderer (`G1487`).** It draws no effect and says nothing about
  it: a `MultiEffect`, a `ShaderEffect`, a `RectangularShadow` or a particle leaves a hole, and an item with a
  `layer.effect` is gone as a whole. `Canvas`, `Shape`, gradients, opacity and transforms are drawn. So a view shows
  nothing by an effect alone. The design system's `LogosIcon`, `LogosArtwork` and cards draw without one there
  (`GraphicsInfo.api === GraphicsInfo.Software`). An icon has its full colour then, also from a gray file, which the
  effect would darken.
- **F6 and Shift+F6 are the embedder's.** In Basecamp they take a person who uses no mouse out of the view and back into
  it, and the view never hears them. Another embedder may use another key (`docs/PRESENTATION-PROFILE.md` §4). So a view
  gives F6 no meaning of its own.
- Qt's messages, the view's `console.log()` among them, go to the host's stderr, which `logosd` keeps in the module's log.
