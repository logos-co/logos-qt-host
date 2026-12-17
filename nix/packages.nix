# The repository's builds for one system, all with hostPkgs (nix/host-pkgs.nix).
{
  hostPkgs,
  src,
  version,
  # The checkout's revision, written into the Windows bundle for its report.
  revision,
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
    buildWith { tests = true; } pkgs pname;
  buildWith =
    { tests }:
    pkgs: pname:
    pkgs.stdenv.mkDerivation {
      inherit pname version src;
      nativeBuildInputs = [ pkgs.buildPackages.cmake ];
      cmakeFlags = [
        "-DBLAKE3_DIR=${blake3Dir}"
        "-DLCN_TYPES_DIR=${typesDir}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ];
      doCheck = tests && pkgs.stdenv.buildPlatform.canExecute pkgs.stdenv.hostPlatform;
      # The test adapter's install name stays @rpath/liblcn_qml_adapter.dylib.
      dontFixDarwinDylibNames = true;
    };

  native = build hostPkgs "lcn-qt-host-tests";
  release = buildWith { tests = false; } hostPkgs "lcn-qt-host";

  linux = hostPkgs.stdenv.hostPlatform.isLinux;
in
{
  inherit native release build;

  # W1's programs for Windows 11 (plan §2.2), cross-built from Linux, laid out so that the adapter
  # is neither beside the hosts nor beside the stubs.
  windowsBundle =
    if !linux then
      null
    else
      let
        w = build hostPkgs.pkgsCross.mingw-ucrt-x86_64 "lcn-qt-host-windows";
        t = "${w}/libexec/lcn-tests";
      in
      hostPkgs.runCommand "lcn-qt-host-w1-${version}" { } ''
        mkdir -p $out/bin $out/adapter $out/plain
        cp ${w}/bin/lcn-viewstub.exe $out/bin/
        cp ${t}/stubhost.exe ${t}/stubwin.exe ${t}/vs-units.exe ${t}/vs-hash.exe $out/bin/
        cp ${t}/sc-units.exe ${t}/sc-tool.exe ${t}/sc-beside.exe $out/bin/
        cp ${t}/adapter/lcn_qml_adapter.dll $out/adapter/
        cp ${t}/adapter/plain.dll $out/plain/
        cp ${src}/tests/windows/run-w1.ps1 ${src}/tests/vectors/format1.txt $out/
        echo "${version} ${revision}" >$out/REVISION
        mkdir $out/licences
        cp ${w}/share/doc/*/* $out/licences/
        chmod -R u+w $out
      '';

  # The test programs built with -fcf-protection=full, for the shadow-stack run (nix/checks.nix).
  cetTests =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      (build hostPkgs "lcn-qt-host-cet").overrideAttrs { env.NIX_CFLAGS_COMPILE = "-fcf-protection=full"; };

  # The test programs under AddressSanitizer and UndefinedBehaviorSanitizer (Linux x86-64), for
  # the `sanitizers` check; their units already run in the build.
  sanTests =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      (build hostPkgs "lcn-qt-host-san").overrideAttrs {
        env.NIX_CFLAGS_COMPILE = "-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer";
        env.NIX_CFLAGS_LINK = "-fsanitize=address,undefined";
        dontStrip = true;
      };

  # libFuzzer on the list's parser and the check (check/fuzz/fuzz_list.c), with clang.
  fuzzList =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      hostPkgs.runCommand "lcn-qt-host-fuzz-list" { nativeBuildInputs = [ hostPkgs.clang ]; } ''
        mkdir -p $out/bin
        clang -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
          -DLCN_STUBCHECK_TESTING -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 \
          -DBLAKE3_USE_NEON=0 -I${src}/check/include -I${src}/stub/include -I${src}/stub/src -I${blake3Dir} \
          ${src}/check/fuzz/fuzz_list.c ${src}/check/src/*.c ${src}/stub/src/*.c \
          ${blake3Dir}/blake3.c ${blake3Dir}/blake3_dispatch.c ${blake3Dir}/blake3_portable.c \
          -o $out/bin/fuzz-list
      '';

  # clang-tidy on the library code with .clang-tidy's checks, as errors (Linux; a check).
  tidy =
    if !linux then
      null
    else
      hostPkgs.runCommandCC "lcn-qt-host-tidy"
        {
          nativeBuildInputs = [
            hostPkgs.cmake
            hostPkgs.clang-tools
          ];
        }
        ''
          cp -r ${src} s
          chmod -R u+w s
          cd s
          cmake -S . -B b -DBLAKE3_DIR=${blake3Dir} -DLCN_TYPES_DIR=${typesDir} \
            -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null
          files=$(ls stub/src/*.c stub/cli/*.c check/src/*.c)
          clang-tidy -p b --quiet $files
          echo "tidy: $(echo $files | wc -w) files, no finding" | tee $out
        '';

  # The linux-aarch64 test programs, for qemu (nix/checks.nix) and a native aarch64 kernel.
  aarch64Tests =
    if hostPkgs.stdenv.hostPlatform.system != "x86_64-linux" then
      null
    else
      build hostPkgs.pkgsCross.aarch64-multiplatform "lcn-qt-host-aarch64";
}
