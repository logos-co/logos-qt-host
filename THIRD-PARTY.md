# Third-party code

## BLAKE3

The emitter and its command compile BLAKE3's official C implementation (the portable files only: `blake3.c`,
`blake3_dispatch.c`, `blake3_portable.c`). They come from logos-sdk-common's vendored copy,
`logos_sdk_common/crypto/blake3/`, taken from the flake input at build time and not copied into this repository.

- Version: BLAKE3 1.8.7, upstream commit `f3149ec5bb5449af877ba20377a11008ff499fa2` (the copy's `VERSION` file).
- Licence: BLAKE3 is offered under CC0 1.0, the Apache License 2.0, or the Apache License 2.0 with LLVM
  exceptions. The vendored copy carries `LICENSE_CC0` and `LICENSE_A2`.
- Copyright: the BLAKE3 authors (Jack O'Connor, Jean-Philippe Aumasson, Samuel Neves, Zooko Wilcox-O'Hearn and
  contributors).

A binary of this repository that contains BLAKE3 ships this notice with it.

## logos_types.h

The test adapter and `include/lcn/qml_adapter.h` include `logos_types.h`, the C mapping of INTERFACE §5.2, from
logos-sdk-common (the same licences as this repository).
