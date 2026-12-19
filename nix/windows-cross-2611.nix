# [G1158, G1315] Thin nixpkgs release-26.11 compatibility overlay wrapping
# `logos-nix/nix/windows/cross-overlay.nix` without copying it.
#
# Applies only the 3 surgical 1-field overrides verified for release-26.11 (Qt 6.12.1 + GCC 16.2.0
# MCF thread model + UCRT):
#   1. `glib`: 26.11 renamed the callPackage argument `python3Packages` -> `python3` (and fixes
#      libsysprof-capture upstream on Windows).
#   2. `graphite2`: redirect build-script `python3` to `final.buildPackages.python3`.
#   3. `libwebp`: disable `gifSupport` (avoids pulling `giflib` on mingw-ucrt).
{ logos-nix }:
final: prev:
let
  fromLogosNix = import "${logos-nix}/nix/windows/cross-overlay.nix" final prev;
in
fromLogosNix
// {
  glib = prev.glib.override { python3 = final.buildPackages.python3; };
  graphite2 = prev.graphite2.override { python3 = final.buildPackages.python3; };
  libwebp = fromLogosNix.libwebp.override { gifSupport = false; };
}
