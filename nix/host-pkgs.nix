# [G1142, G1158] hostPkgs: the one nixpkgs for everything that goes into the Qt host's process. Qt
# comes only from here: Basecamp's shell library and the port run in the same process and must link
# exactly the same Qt.
#
# `nixpkgs` is this repository's own pin, release-26.11 (flake.nix, flake.lock): Qt 6.12.1. A
# consumer never sets `follows` on it (README): the assertion below stops one that does, and a lock
# update that moves Qt, until this line moves with it in a reviewed change.
#
# The Windows cross set is `hostPkgs.pkgsCross.mingw-ucrt-x86_64`: UCRT, the C runtime of
# logos-nix's Windows Qt, so one process has one C runtime. It has no Qt yet: nixpkgs' Qt does not
# build for Windows by itself. Phase 6 adds logos-nix's cross overlay, from a logos-nix input, never
# copied (G1158).
{ nixpkgs }:
system:
let
  pkgs = nixpkgs.legacyPackages.${system};
  qt = "6.12.1"; # moved only together with flake.lock, in a reviewed change
in
assert nixpkgs.lib.assertMsg (pkgs.qt6.qtbase.version == qt)
  "logos-qt-host: hostPkgs must have Qt ${qt}, not ${pkgs.qt6.qtbase.version}; do not override this repository's nixpkgs";
pkgs
