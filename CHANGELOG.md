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
