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
