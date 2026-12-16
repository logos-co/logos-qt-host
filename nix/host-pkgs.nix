# [G1142] hostPkgs: the one nixpkgs for everything that goes into the Qt host's process, the
# Windows cross set included (hostPkgs.pkgsCross.mingwW64). Qt comes only from here: Basecamp's
# shell library and the port run in the same process and must link exactly the same Qt.
#
# Today `nixpkgs` follows logos-sdk-common's (Qt 6.10.2). Plan §6 option (c) is one change in
# flake.nix: drop the `follows` and pin a nixpkgs of this repository's own. Nothing here changes.
{ nixpkgs }:
system: nixpkgs.legacyPackages.${system}
