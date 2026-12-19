# [G1142, G1158] hostPkgs: the one nixpkgs for everything that goes into the Qt host's process. Qt
# comes only from here: Basecamp's shell library and the port run in the same process and must link
# exactly the same Qt.
#
# `nixpkgs` is this repository's own pin, release-26.11 (flake.nix, flake.lock): Qt 6.12.1. A
# consumer never sets `follows` on it (README): the assertion below stops one that does, and a lock
# update that moves Qt, until this line moves with it in a reviewed change.
#
# The Windows cross set (`hostPkgsWindowsFor`) uses `crossSystem = { config = "x86_64-w64-mingw32";
# libc = "ucrt"; }` (UCRT, so one process has one C runtime) with `logos-nix`'s cross overlay
# imported via `crossOverlays` and wrapped with the thin 26.11 compatibility layer in
# `nix/windows-cross-2611.nix` — never copied verbatim (G1158, G1315) and never mutating
# `pkgsBuildBuild` hashes.
{
  nixpkgs,
  logos-nix ? null,
}:
let
  qt = "6.12.1"; # moved only together with flake.lock, in a reviewed change
  hostPkgsFor =
    system:
    let
      pkgs = nixpkgs.legacyPackages.${system};
    in
    assert nixpkgs.lib.assertMsg (pkgs.qt6.qtbase.version == qt)
      "logos-qt-host: hostPkgs must have Qt ${qt}, not ${pkgs.qt6.qtbase.version}; do not override this repository's nixpkgs";
    pkgs;

  hostPkgsWindowsFor =
    system:
    assert nixpkgs.lib.assertMsg (logos-nix != null)
      "logos-qt-host: hostPkgsWindowsFor requires the logos-nix input";
    let
      compat2611Overlay = import ./windows-cross-2611.nix { inherit logos-nix; };
      pkgs = import nixpkgs {
        localSystem = system;
        crossSystem = {
          config = "x86_64-w64-mingw32";
          libc = "ucrt";
        };
        crossOverlays = [ compat2611Overlay ];
      };
    in
    assert nixpkgs.lib.assertMsg (pkgs.qt6.qtbase.version == qt)
      "logos-qt-host: hostPkgsWindows must have Qt ${qt}, not ${pkgs.qt6.qtbase.version}; do not override this repository's nixpkgs";
    pkgs;
in
{
  inherit hostPkgsFor hostPkgsWindowsFor;
}
