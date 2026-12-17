# logos-qt-host

The Qt pieces of Logos Basecamp that sit between Logos Core and Basecamp itself: the view-stub emitter and
the before-load stub check, the trusted-native list, and later the Qt host program, its QML adapter, the QML
sandbox and window guard, and the view kit. Logos Core, the SDKs and logosd hold no Qt code; this repository
holds all of it, and nothing Basecamp-named.

The repository's name is provisional (RELEASING.md lists where it appears).

## What is here

| Piece | What | Docs |
|---|---|---|
| `stub/` | `liblcn_viewstub` and `lcn-viewstub`: the view-stub emitter, the only one (the Qt host's check, the view kit and Basecamp's installer all use it) | `docs/STUB-FORMAT.md` |
| `check/` | `liblcn_stubcheck`: the before-load check (a view stub of this platform, or a pair on the trusted-native list) and the list, found only beside the program | `docs/TRUSTED-NATIVE.md` |
| `include/lcn/qml_adapter.h` | the QML adapter's two entry points, part of stub format 1 | `docs/STUB-FORMAT.md` §1 |
| `guard/` | `liblcn_qt_guard` (`LcnQt::guard`, static): the QML sandbox, the window guard, a view's log and console, the QML resource checks; `LcnQt::guard_widgets`: the trusted-dialog helper and its activation guard (Qt Widgets); `LcnQt::guard_headers` for a module that only refuses Qt's path-handing modules on its own engines | `guard/README.md`, `docs/PRESENTATION-PROFILE.md` §7 |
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
