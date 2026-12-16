# The repository's builds for one system, all with hostPkgs (nix/host-pkgs.nix).
{
  hostPkgs,
  src,
  version,
  # logos-sdk-common's source tree: its vendored BLAKE3 and its logos_types.h.
  commonSrc,
}:
let
  inherit (hostPkgs) lib;
  blake3Dir = "${commonSrc}/logos_sdk_common/crypto/blake3";
  typesDir = "${commonSrc}/logos_sdk_common/testing/generated";

  # The emitter, its command and the tests' programs, built with `pkgs` (hostPkgs or one of its
  # cross sets). The units run where the build can run them.
  build =
    pkgs: pname:
    pkgs.stdenv.mkDerivation {
      inherit pname version src;
      nativeBuildInputs = [ pkgs.buildPackages.cmake ];
      cmakeFlags = [
        "-DBLAKE3_DIR=${blake3Dir}"
        "-DLCN_TYPES_DIR=${typesDir}"
        "-DLCN_BUILD_TESTS=ON"
      ];
      doCheck = pkgs.stdenv.buildPlatform.canExecute pkgs.stdenv.hostPlatform;
      # The test adapter's install name stays @rpath/liblcn_qml_adapter.dylib.
      dontFixDarwinDylibNames = true;
    };

  native = build hostPkgs "lcn-qt-host";

  linux = hostPkgs.stdenv.hostPlatform.isLinux;
in
{
  inherit native build;

  # W1's programs for Windows 11 (plan §2.2), cross-built from Linux, laid out so that the adapter
  # is neither beside the hosts nor beside the stubs.
  windowsBundle =
    if !linux then
      null
    else
      let
        w = build hostPkgs.pkgsCross.mingwW64 "lcn-qt-host-windows";
        t = "${w}/libexec/lcn-tests";
      in
      hostPkgs.runCommand "lcn-qt-host-w1-${version}" { } ''
        mkdir -p $out/bin $out/adapter $out/plain
        cp ${w}/bin/lcn-viewstub.exe $out/bin/
        cp ${t}/stubhost.exe ${t}/stubwin.exe ${t}/vs-units.exe ${t}/vs-hash.exe $out/bin/
        cp ${t}/adapter/lcn_qml_adapter.dll $out/adapter/
        cp ${t}/adapter/plain.dll $out/plain/
        cp ${src}/tests/windows/run-w1.ps1 ${src}/tests/vectors/format1.txt $out/
        chmod -R u+w $out
      '';

  # The test programs built with -fcf-protection=full, for the shadow-stack run (nix/checks.nix).
  cetTests =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      (build hostPkgs "lcn-qt-host-cet").overrideAttrs { env.NIX_CFLAGS_COMPILE = "-fcf-protection=full"; };

  # The linux-aarch64 test programs, for qemu (nix/checks.nix) and a native aarch64 kernel.
  aarch64Tests =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      build hostPkgs.pkgsCross.aarch64-multiplatform "lcn-qt-host-aarch64";
}
