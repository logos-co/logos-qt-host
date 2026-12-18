# logos-qt-host

The Qt pieces of Logos Basecamp that sit between Logos Core and Basecamp itself: the view-stub emitter,
the before-load stub check and trusted-native list, the QML sandbox and window guard, the single-image Qt
host programs (`lcn-qt-view-host`, `lcn-qt-host`) and pure-C `liblcn_qml_adapter` shim, the Linux Form A
compositor and channel embedder library (`LcnQt::embed`), and later the Form B shared-host registry (Q4)
and view kit (Q5). Logos Core, the SDKs and logosd
hold no Qt code; this repository holds all of it, and nothing Basecamp-named.

The repository's name is provisional (RELEASING.md lists where it appears).

## What is here

| Piece | What | Docs |
|---|---|---|
| `stub/` | `liblcn_viewstub` and `lcn-viewstub`: the view-stub emitter, the only one (the Qt host's check, the view kit and Basecamp's installer all use it) | `docs/STUB-FORMAT.md` |
| `check/` | `liblcn_stubcheck`: the before-load check (a view stub of this platform, or a pair on the trusted-native list), distinct-module query (`lcn_tn_distinct_modules`), and beside-program `trusted-native.list` / `embedder-module` loaders | `docs/TRUSTED-NATIVE.md` |
| `include/lcn/qml_adapter.h` | the QML adapter's two entry points, part of stub format 1 | `docs/STUB-FORMAT.md` §1 |
| `include/lcn/trusted_qt_host.h` | pure-C single-image host table (`lcn_trusted_qt_host_v1`) exported by the Qt host executable for trusted-native modules | `docs/DECISIONS.md` G1180 |
| `include/lcn/form_b_host.h` | pure-C Form B shared-host surface registry ABI (`lcn_form_b_host_v1`) exported by `lcn-qt-host` (absent from `lcn-qt-view-host`) | `docs/PRESENTATION-PROFILE.md` §5, `docs/DECISIONS.md` G1223 |
| `schema/qt_view_config.cddl` | canonical CDDL configuration schema (`qt_view.config`) verified against `logos-sdk-common` | `docs/PRESENTATION-PROFILE.md` §2.3 |
| `guard/` | `liblcn_qt_guard` (`LcnQt::guard`, static): the QML sandbox, the window guard, a view's log and console (incl. `hasActiveJsFrame`), the QML resource checks; `LcnQt::guard_widgets`: the trusted-dialog helper (`QLineEdit` echo modes plus custom `lcnSecretField` `QWidget`s, `G1217`) and its activation guard (Qt Widgets); `LcnQt::guard_headers` for a module that only refuses Qt's path-handing modules on its own engines | `guard/README.md`, `docs/PRESENTATION-PROFILE.md` §7 |
| `host/` | single-image Qt host programs (`bin/lcn-qt-view-host` with `QGuiApplication` + `LcnQt::guard` + `Logos::DesignSystem` + `Logos.ViewKit`, zero Qt Widgets, `trustedList = nullptr`, refuses `--group`, plus Linux Form A `WaylandViewSurface` + `FormAViewHost`; `bin/lcn-qt-host` with `QApplication` + `LcnQt::guard_widgets` + `Logos::DesignSystem` + `Logos.ViewKit` + `--group` multi-member `liblcn_member` v3 host + `FormBSurfaceRegistry` + `EmbedderPolicy`), pure-C zero-Qt forwarding shim `libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`, pre-sandbox bundle path & beside-program `embedder-name.txt` resolver (`HostPaths`), strict RFC 8949 deterministic CBOR decoder (`CborMin`), Form A control channel wire codec (`ChannelWire`), `O_NOFOLLOW` view-file validator (`ViewFiles`), `Logos.View 1.0` runtime over `S1` `RouteSet` (`src/view/`, zero `Host.prompt`), and multi-member `QmlAdapter` | `docs/PRESENTATION-PROFILE.md` §2–§6, `docs/FORM-A-CHANNEL.md`, `docs/DECISIONS.md` G1180–G1187, G1217–G1227 |
| `embed/` | (Linux & macOS) `LcnQt::embed` static library (linking `LcnQt::guard_headers` only): Form B `FormBEmbedder` + `FormBSurfaceHandle` (`lcn_form_b_host_v1()` wrapper), POSIX-portable `FormAFileService` (§8 `O_NOFOLLOW` pick & `dirFd`-anchored atomic pipe save with `F_FULLFSYNC` on macOS), plus Linux Form A socketless `FormACompositor` (6-global allowlist, first-toplevel-only, `wl_shm_buffer_begin_access` `SIGBUS` guard, trusted-dialog keyboard focus revocation) and `FormAChannelHost` (`qt-host.presentation.1` + 2 s heartbeat) | `docs/PRESENTATION-PROFILE.md` §4–§5, §7–§9, `docs/FORM-A-CHANNEL.md`, `docs/DECISIONS.md` G1185–G1189, G1226 |
| `view-kit/` | Qt-free view kit (`bin/logos-qml-check`, `bin/lcn-view-kit`, `lcn_view_kit_core`): canonical `<lcn/qt/qml_imports.hpp>` (retiring `G1160`), unified build-time QML/resource/`view.cbor` checker, deterministic stub & `manifest.edn` packager, multi-module `merge-manifest`, and Qt-free flake `lib` helpers | `docs/VIEW-KIT.md`, `docs/PRESENTATION-PROFILE.md` §2, §7.4, `docs/DECISIONS.md` G1210–G1216 |
| `view-kit-qml/` | QtQuick-only `LcnQt::view_kit_qml` (`Logos.ViewKit` at `qrc:/qt/qml/Logos/ViewKit/`, zero Qt Widgets): `ViewTextContextMenu` (`Popup.Item`) and drop-in text controls (`ViewTextField`, `ViewTextArea`, `ViewSpinBox`, `ViewDoubleSpinBox`, `ViewComboBox`, `ViewSearchField`) | `docs/VIEW-KIT.md`, `docs/DECISIONS.md` G1214 |
| `nix/host-pkgs.nix` | `hostPkgs`: the one nixpkgs for everything in the Qt host's process, Windows cross set included | `docs/DECISIONS.md` G1142 |
| `tests/` | units, the name test against logos-sdk-common, the vectors, loader tests on every platform, W1 for Windows | `docs/STUB-FORMAT.md` §7 |

## Building

Everything builds through the flake:

```sh
nix build .#lcn-qt-host        # the libraries, headers, command and licences
nix build .#lcn-qt-host-tests  # the same with the test programs (never shipped)
nix flake check                # every check for this system
nix build .#w1-windows         # (Linux) the Windows bundle; run run-w1.ps1 on Windows 11
nix run .#apple-checks         # (macOS) the stubs read by Apple's own tools
nix run .#regen-vectors        # rewrite tests/vectors/format1.txt from the emitter
nix build .#lcn-qt-guard       # the guard library (guard/README.md)
nix build .#lcn-qt-guard-tests # the same, its tests run, the guard's rows installed for a run on real windows
nix build .#qt-host            # single-image lcn-qt-view-host, lcn-qt-host, and zero-Qt liblcn_qml_adapter shim
nix build .#qt-host-tests      # the same with Q2/Q3/Q4 unit & E2E tests run
nix build .#lcn-qt-embed       # (Linux & macOS) LcnQt::embed Form B embedder, §8 file service, and (Linux) Form A compositor/channel host
nix build .#lcn-qt-embed-tests # (Linux & macOS) the same with Form A/B unit, file service, and embedder tests run
nix build .#lcn-view-kit       # Qt-free view kit: logos-qml-check, lcn-view-kit, schema & canonical qml_imports.hpp
nix build .#lcn-view-kit-qml   # QtQuick-only Logos.ViewKit QML library (zero Qt Widgets)
```

**Qt and the libraries of the Qt host's process** come only from `hostPkgs`:
`legacyPackages.<system>.hostPkgs`, or `lib.hostPkgsFor system`. A consumer that links into that process, such
as Basecamp's shell library or the port, takes its Qt from there too. `hostPkgs` is this repository's own nixpkgs,
release-26.11 (Qt 6.12.1), with the revision in `flake.lock`. Its Windows set is UCRT.

- **A consumer never sets `follows` on this repository's `nixpkgs`.** It may take its own `nixpkgs` from here
  instead. `hostPkgs` asserts its Qt version, so an override that moves Qt fails at evaluation.
- **The libraries are built with `hostPkgs`** (gcc 16 and glibc 2.44 on Linux). Link them only into code built
  with `hostPkgs`: an older glibc may lack a symbol they use.

## Licence

Dual-licensed under the MIT licence (`LICENSE-MIT`) and the Apache License 2.0 (`LICENSE-APACHE-v2`), at
your option.
