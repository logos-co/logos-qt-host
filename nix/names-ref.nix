# names_ref: logos-sdk-common's own `checkModuleName` and `projectModule`, compiled from the common
# input's sources with its locked Nim dependencies, for the name test (nix/checks.nix).
{
  common,
  system,
  src,
}:
let
  t = common.lib.forSystem system;
  deps = common.lib.mkDeps {
    inherit (t) pkgs;
    lockFile = "${common}/nimble.lock";
    hashesFile = "${common}/nix/nimble-deps.json";
  };
in
t.mkNimDerivation
  {
    inherit (t) nim;
    inherit deps;
  }
  {
    pname = "lcn-qt-host-names-ref";
    version = "0";
    inherit src;
    buildPhase = ''
      runHook preBuild
      echo 'include "nimble.paths"' >config.nims
      nim c --hints:off -d:release --path:${common} --nimcache:$TMPDIR/nimcache \
        -o:names_ref tests/names/names_ref.nim
      nim c --hints:off -d:release --path:${common} --nimcache:$TMPDIR/nimcache-cfg \
        -o:config_roots_ref tests/names/config_roots_ref.nim
      runHook postBuild
    '';
    installPhase = ''
      install -D names_ref $out/bin/names_ref
      install -D config_roots_ref $out/bin/config_roots_ref
    '';
  }
