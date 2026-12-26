# The route keeper (route-keeper/): a header-only CMake package without Qt, for this repository's view host and for
# Basecamp's shell, and its test over a played Runtime.
{
  hostPkgs,
  src,
  version,
  commonSrc,
  sdkCppSrc,
}:
let
  buildWith =
    {
      tests,
      sanitize ? null,
    }:
    pname:
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/route-keeper";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      cmakeFlags = [
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
        "-DLCN_TYPES_DIR=${commonSrc}/logos_sdk_common/testing/generated"
        "-DLCN_SDK_CPP_DIR=${sdkCppSrc}/include"
      ];
      env = hostPkgs.lib.optionalAttrs (sanitize != null) {
        NIX_CFLAGS_COMPILE = "-fsanitize=${sanitize} -fno-omit-frame-pointer -g";
        NIX_CFLAGS_LINK = "-fsanitize=${sanitize}";
      };
      doCheck = tests;
      checkPhase = ''
        runHook preCheck
        export TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1
        export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ctest --output-on-failure
        runHook postCheck
      '';
    };
  isLinux = hostPkgs.stdenv.hostPlatform.isLinux;
in
{
  routeKeeper = buildWith { tests = false; } "lcn-route-keeper";
  routeKeeperTests = buildWith { tests = true; } "lcn-route-keeper-tests";
  routeKeeperTsan =
    if isLinux then
      buildWith {
        tests = true;
        sanitize = "thread";
      } "lcn-route-keeper-tsan"
    else
      null;
  routeKeeperAsan =
    if isLinux then
      buildWith {
        tests = true;
        sanitize = "address,undefined";
      } "lcn-route-keeper-asan"
    else
      null;
}
