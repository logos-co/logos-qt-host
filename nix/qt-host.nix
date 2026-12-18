# The Qt host programs (`bin/lcn-qt-view-host`, `bin/lcn-qt-host`) and zero-Qt pure-C forwarding
# adapter shim (`libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`) [G1180-G1188, Q2-C1..Q2-C7].
#
# Built with hostPkgs' Qt (nix/host-pkgs.nix), LcnQt::guard / LcnQt::guard_widgets (nix/guard.nix),
# liblcn_stubcheck / liblcn_viewstub (nix/packages.nix), and liblcn_member from logos-core-nim
# (`mkLcnMember { pkgs = hostPkgs; }`). Kept strictly separate from `packages.<sys>.default` so
# headless consumers like `logosd` (D1) never pull Qt6 [Q2-C7].
{
  hostPkgs,
  src,
  version,
  commonSrc,
  stubcheckPkg,
  guardPkg,
  lcnMemberPkg,
}:
let
  inherit (hostPkgs) lib;
  qt6 = hostPkgs.qt6;
  typesDir = "${commonSrc}/logos_sdk_common/testing/generated";
  qtQmlDir = "${qt6.qtdeclarative}/${qt6.qtbase.qtQmlPrefix}";
  qtPluginsDir = "${qt6.qtbase}/${qt6.qtbase.qtPluginPrefix}";
  ext = if hostPkgs.stdenv.hostPlatform.isDarwin then "dylib" else "so";

  buildWith =
    {
      tests,
      sanitize ? false,
    }:
    pname:
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/host";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [
        guardPkg
        stubcheckPkg
        lcnMemberPkg
        qt6.qtbase
        qt6.qtdeclarative
      ];
      cmakeFlags = [
        "-DLCN_QT_VERSION=${qt6.qtbase.version}"
        "-DLCN_TYPES_DIR=${typesDir}"
        "-DLCN_MEMBER_DIR=${lcnMemberPkg}"
        "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
        "-DLCN_GUARD_DIR=${guardPkg}"
        "-DLCN_QT_QML_DIR=${qtQmlDir}"
        "-DLCN_QT_PLUGINS_DIR=${qtPluginsDir}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ];
      env = lib.optionalAttrs sanitize {
        NIX_CFLAGS_COMPILE = "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer";
        NIX_CFLAGS_LINK = "-fsanitize=address,undefined";
      };
      dontWrapQtApps = true;
      # Keep `@rpath/liblcn_qml_adapter.dylib` install name intact on macOS.
      dontFixDarwinDylibNames = true;
      doCheck = tests;
      checkPhase = ''
        runHook preCheck
        export QT_QPA_PLATFORM=offscreen
        export HOME=$TMPDIR
        export QML2_IMPORT_PATH=${qtQmlDir}
        export QML_IMPORT_PATH=$QML2_IMPORT_PATH
        ${lib.optionalString hostPkgs.stdenv.hostPlatform.isLinux ''
          export QT_PLUGIN_PATH=${qtPluginsDir}
        ''}
        ${lib.optionalString sanitize ''
          export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ''}
        ctest --output-on-failure
        runHook postCheck
      '';
    };

  qtHost = buildWith { tests = false; } "lcn-qt-host-programs";
  qtHostTests = buildWith { tests = true; } "lcn-qt-host-programs-tests";

  # [Q2-C1, Q2-C5, NC6] Verify:
  #   1. `bin/lcn-qt-view-host` has ZERO Qt Widgets library dependencies or undefined symbols;
  #   2. `libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}` has ZERO Qt library dependencies;
  #   3. Positive control: `bin/lcn-qt-host` DOES link Qt Widgets and QApplication.
  noWidgetsCheck =
    hostPkgs.runCommandCC "lcn-qt-host-no-widgets"
      {
        nativeBuildInputs = lib.optional hostPkgs.stdenv.hostPlatform.isLinux hostPkgs.binutils;
      }
      ''
        set -euo pipefail
        viewHost=${qtHost}/bin/lcn-qt-view-host
        sharedHost=${qtHost}/bin/lcn-qt-host
        shim=${qtHost}/libexec/lcn-qt-host/liblcn_qml_adapter.${ext}

        widgetsLib='Qt6?Widgets|QtWidgets|Qt6?QuickWidgets|QtQuickWidgets'
        widgetsSym='QWidget|QApplication|QDialog|QQuickWidget'
        anyQtLib='Qt6?Core|Qt6?Gui|Qt6?Qml|Qt6?Quick|Qt6?Widgets'

        ${
          if hostPkgs.stdenv.hostPlatform.isDarwin then
            ''
              otool -L "$sharedHost" | grep -E "$widgetsLib" > /dev/null
              nm -u "$sharedHost" | grep -E "$widgetsSym" > /dev/null
              if otool -L "$viewHost" | grep -E "$widgetsLib"; then
                echo "FAIL: lcn-qt-view-host dynamically links Qt Widgets" >&2; exit 1
              fi
              if nm -u "$viewHost" | grep -E "$widgetsSym"; then
                echo "FAIL: lcn-qt-view-host needs a Qt Widgets symbol" >&2; exit 1
              fi
              if otool -L "$shim" | grep -E "$anyQtLib"; then
                echo "FAIL: liblcn_qml_adapter links Qt (violates Q2-C1 single-image rule)" >&2; exit 1
              fi
              otool -D "$shim" | grep -q '@rpath/liblcn_qml_adapter.dylib'
            ''
          else
            ''
              readelf -d "$sharedHost" | grep -E "$widgetsLib" > /dev/null
              nm -u "$sharedHost" | grep -E "$widgetsSym" > /dev/null
              if readelf -d "$viewHost" | grep -E "$widgetsLib"; then
                echo "FAIL: lcn-qt-view-host dynamically links Qt Widgets" >&2; exit 1
              fi
              if nm -u "$viewHost" | grep -E "$widgetsSym"; then
                echo "FAIL: lcn-qt-view-host needs a Qt Widgets symbol" >&2; exit 1
              fi
              if readelf -d "$shim" | grep -E "$anyQtLib"; then
                echo "FAIL: liblcn_qml_adapter links Qt (violates Q2-C1 single-image rule)" >&2; exit 1
              fi
              readelf -d "$shim" | grep -E 'SONAME.*\[liblcn_qml_adapter\.so\]' > /dev/null
            ''
        }
        echo "qt-host-no-widgets: lcn-qt-view-host is Widgets-free, liblcn_qml_adapter is Qt-free, lcn-qt-host positive control matched" | tee $out
      '';
in
{
  inherit qtHost qtHostTests noWidgetsCheck;

  qtHostSanitized =
    if hostPkgs.stdenv.hostPlatform.isLinux then
      buildWith {
        tests = true;
        sanitize = true;
      } "lcn-qt-host-programs-sanitized"
    else
      null;

  qtHostTidy =
    if hostPkgs.stdenv.hostPlatform.isLinux then
      hostPkgs.stdenv.mkDerivation {
        pname = "lcn-qt-host-programs-tidy";
        inherit version src;
        sourceRoot = "${src.name}/host";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          hostPkgs.clang-tools
        ];
        buildInputs = [
          guardPkg
          stubcheckPkg
          lcnMemberPkg
          qt6.qtbase
          qt6.qtdeclarative
        ];
        dontWrapQtApps = true;
        cmakeFlags = [
          "-DLCN_QT_VERSION=${qt6.qtbase.version}"
          "-DLCN_TYPES_DIR=${typesDir}"
          "-DLCN_MEMBER_DIR=${lcnMemberPkg}"
          "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
          "-DLCN_GUARD_DIR=${guardPkg}"
          "-DLCN_QT_QML_DIR=${qtQmlDir}"
          "-DLCN_QT_PLUGINS_DIR=${qtPluginsDir}"
          "-DLCN_BUILD_TESTS=OFF"
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
        ];
        installPhase = ''
          cd ..
          files=$(ls src/*.cpp adapter_shim/*.c)
          clang-tidy -p build --quiet $files
          mkdir -p $out
          echo "qt-host tidy: $(echo $files | wc -w) files, no finding" | tee $out/result
        '';
      }
    else
      null;
}
