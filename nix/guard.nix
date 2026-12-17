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
      # The tests show no window: Qt's offscreen platform, and no session settings.
      preCheck = ''
        export QT_QPA_PLATFORM=offscreen
        export HOME=$TMPDIR
      '';
    };
in
{
  guard = buildWith { tests = false; } "lcn-qt-guard";
  guardTests = buildWith { tests = true; } "lcn-qt-guard-tests";
}
