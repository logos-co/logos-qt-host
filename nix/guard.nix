# The guard library (guard/, G1159), built with hostPkgs' Qt, the only Qt it accepts: its CMake refuses
# any other version, since it uses Qt's private API. `qmlImportsDir` is logos-view-module-runtime's
# qt-sdk/include, the one list of QML modules a view may load (G1160).
{
  hostPkgs,
  src,
  version,
  qmlImportsDir,
}:
let
  qt6 = hostPkgs.qt6;
  buildWith =
    { tests }:
    pname:
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/guard";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [
        qt6.qtbase
        qt6.qtdeclarative
      ];
      cmakeFlags = [
        "-DLCN_QT_VERSION=${qt6.qtbase.version}"
        "-DLCN_QML_IMPORTS_DIR=${qmlImportsDir}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ];
      dontWrapQtApps = true;
      doCheck = tests;
      # The tests show no window: Qt's offscreen platform, and no session settings. They run before
      # any install, so Qt's QML modules and (Linux) plugins are named here; the sandbox test stages
      # its plugin under $TMPDIR, which the builder can execute from.
      checkPhase = ''
        runHook preCheck
        export QT_QPA_PLATFORM=offscreen
        export HOME=$TMPDIR
        export SANDBOX_TEST_TMPDIR=$TMPDIR
        export QML2_IMPORT_PATH=${qt6.qtdeclarative}/${qt6.qtbase.qtQmlPrefix}
        export QML_IMPORT_PATH=$QML2_IMPORT_PATH
        ${hostPkgs.lib.optionalString hostPkgs.stdenv.isLinux ''
          export QT_PLUGIN_PATH=${qt6.qtbase}/${qt6.qtbase.qtPluginPrefix}
        ''}
        ctest --output-on-failure
        runHook postCheck
      '';
    };
in
{
  guard = buildWith { tests = false; } "lcn-qt-guard";
  guardTests = buildWith { tests = true; } "lcn-qt-guard-tests";
}
