# The Qt host programs (`bin/lcn-qt-view-host`, `bin/lcn-qt-host`), zero-Qt pure-C forwarding
# adapter shim (`libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`), and Linux Form A embedder
# library (`LcnQt::embed`) [G1180-G1189, Q2-C1..Q2-C7, Q3-C1..Q3-C7].
#
# Kept strictly separate from `packages.<sys>.default` so headless consumers like `logosd` (D1)
# never pull Qt6 or Wayland [Q2-C7].
{
  hostPkgs,
  src,
  version,
  commonSrc,
  sdkCppSrc,
  designSystemSrc,
  stubcheckPkg,
  guardPkg,
  viewKitQmlPkg,
  lcnMemberPkg,
  liblogosRuntimePkg,
  lcnGenPkg,
  logosModuleHostPkg,
}:
let
  inherit (hostPkgs) lib;
  isLinux = hostPkgs.stdenv.hostPlatform.isLinux;
  qt6 = hostPkgs.qt6;
  typesDir = "${commonSrc}/logos_sdk_common/testing/generated";
  sdkCppIncludeDir = "${sdkCppSrc}/include";
  qtQmlDir = "${qt6.qtdeclarative}/${qt6.qtbase.qtQmlPrefix}";
  qtPluginsDir = "${qt6.qtbase}/${qt6.qtbase.qtPluginPrefix}:${qt6.qtsvg}/${qt6.qtbase.qtPluginPrefix}";
  ext = if hostPkgs.stdenv.hostPlatform.isDarwin then "dylib" else "so";

  # [B2-C2] Build `Logos::DesignSystem` (`Logos.Theme`, `Logos.Icons`, `Logos.Controls`,
  # `Logos.Layouts`) strictly against `hostPkgs`'s exact Qt 6.12.1 (zero `Qt6::Widgets`,
  # static `/qt/qml` `RESOURCE_PREFIX` + `WHOLE_ARCHIVE` umbrella matching `QmlSandbox.cpp:109-112`).
  designSystemPkg = hostPkgs.stdenv.mkDerivation {
    pname = "logos-design-system";
    version = "1.0.0";
    src = designSystemSrc;
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    buildInputs = [
      qt6.qtbase
      qt6.qtdeclarative
    ];
    dontWrapQtApps = true;
    cmakeFlags = [
      "-DCMAKE_BUILD_TYPE=Release"
    ];
  };

  linuxWaylandNative = lib.optionals isLinux [
    hostPkgs.pkg-config
    hostPkgs.wayland-scanner
  ];
  linuxWaylandHostInputs = lib.optionals isLinux [
    hostPkgs.wayland
    hostPkgs.wayland-protocols
    hostPkgs.libxkbcommon
  ];
  linuxWaylandFlags = lib.optionals isLinux [
    "-DLCN_WAYLAND_PROTOCOLS_DIR=${hostPkgs.wayland-protocols}/share/wayland-protocols"
  ];

  buildHostWith =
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
      ] ++ linuxWaylandNative;
      buildInputs = [
        guardPkg
        viewKitQmlPkg
        designSystemPkg
        stubcheckPkg
        lcnMemberPkg
        qt6.qtbase
        qt6.qtdeclarative
      ] ++ linuxWaylandHostInputs;
      cmakeFlags = [
        "-DLCN_QT_VERSION=${qt6.qtbase.version}"
        "-DLCN_TYPES_DIR=${typesDir}"
        "-DLCN_SDK_CPP_DIR=${sdkCppIncludeDir}"
        "-DLCN_MEMBER_DIR=${lcnMemberPkg}"
        "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
        "-DLCN_GUARD_DIR=${guardPkg}"
        "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlPkg}"
        "-DLCN_DESIGN_SYSTEM_DIR=${designSystemPkg}"
        "-DLCN_QT_QML_DIR=${qtQmlDir}"
        "-DLCN_QT_PLUGINS_DIR=${qtPluginsDir}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ] ++ linuxWaylandFlags;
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
        ${lib.optionalString isLinux ''
          export QT_PLUGIN_PATH=${qtPluginsDir}
        ''}
        ${lib.optionalString sanitize ''
          export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ''}
        ctest --output-on-failure
        runHook postCheck
      '';
    };

  qtHost = buildHostWith { tests = false; } "lcn-qt-host-programs";
  qtHostTests = buildHostWith { tests = true; } "lcn-qt-host-programs-tests";

  buildEmbedWith =
    {
      tests,
      sanitize ? false,
      enableWayland ? isLinux,
    }:
    pname:
    let
      withWayland = isLinux && enableWayland;
    in
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/embed";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ] ++ lib.optionals withWayland linuxWaylandNative
        ++ lib.optional (tests && isLinux) hostPkgs.xvfb-run;
      buildInputs = [
        guardPkg
        viewKitQmlPkg
        qt6.qtbase
        qt6.qtdeclarative
      ] ++ lib.optionals withWayland ([
        qt6.qtwayland
      ] ++ linuxWaylandHostInputs);
      cmakeFlags = [
        "-DLCN_QT_VERSION=${qt6.qtbase.version}"
        "-DLCN_GUARD_DIR=${guardPkg}"
        "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlPkg}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
        "-DLCN_EMBED_FORM_A_WAYLAND=${if withWayland then "ON" else "OFF"}"
      ] ++ lib.optionals withWayland linuxWaylandFlags;
      env = lib.optionalAttrs sanitize {
        NIX_CFLAGS_COMPILE = "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer";
        NIX_CFLAGS_LINK = "-fsanitize=address,undefined";
      };
      dontWrapQtApps = true;
      doCheck = tests;
      checkPhase = ''
        runHook preCheck
        export QT_QPA_PLATFORM=offscreen
        export HOME=$TMPDIR
        export XDG_RUNTIME_DIR=$TMPDIR/xdg-runtime
        mkdir -p "$XDG_RUNTIME_DIR"
        chmod 700 "$XDG_RUNTIME_DIR"
        export QML2_IMPORT_PATH=${qtQmlDir}
        export QML_IMPORT_PATH=$QML2_IMPORT_PATH
        ${lib.optionalString isLinux ''
          export QT_PLUGIN_PATH=${qtPluginsDir}
          # tst_file_dialogs starts itself once more as a program on a GTK desktop, whose dialog needs its settings.
          export GSETTINGS_SCHEMA_DIR=${hostPkgs.glib.getSchemaPath hostPkgs.gtk3}
        ''}
        ${lib.optionalString sanitize ''
          export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ''}
        ${lib.optionalString isLinux "xvfb-run -a "}ctest --output-on-failure
        runHook postCheck
      '';
    };

  # [G1226, Q4-C5] LcnQt::embed builds cross-platform on BOTH Linux (Form A + Form B) and macOS (Form B).
  qtEmbed = buildEmbedWith { tests = false; } "lcn-qt-embed";
  qtEmbedTests = buildEmbedWith { tests = true; } "lcn-qt-embed-tests";

  # [LFB-C2] Linux non-Wayland Form B `LcnQt::embed` (`LCN_EMBED_FORM_A_WAYLAND=OFF`):
  # Form B embedder + §8 file service ONLY, zero Qt6::WaylandCompositor / libwayland-server.
  qtEmbedFormB =
    if isLinux then
      buildEmbedWith {
        tests = false;
        enableWayland = false;
      } "lcn-qt-embed-form-b"
    else
      qtEmbed;
  qtEmbedFormBTests =
    if isLinux then
      buildEmbedWith {
        tests = true;
        enableWayland = false;
      } "lcn-qt-embed-form-b-tests"
    else
      null;

  # [Q2-C1, Q2-C5, Q3, NC6] Verify:
  #   1. `bin/lcn-qt-view-host` has ZERO Qt Widgets library dependencies or undefined symbols
  #      (and on Linux ZERO QtWaylandCompositor / libqwayland dependencies);
  #   2. `libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}` has ZERO Qt library dependencies;
  #   3. Positive control: `bin/lcn-qt-host` DOES link Qt Widgets and QApplication.
  noWidgetsCheck =
    hostPkgs.runCommandCC "lcn-qt-host-no-widgets"
      {
        nativeBuildInputs = lib.optional isLinux hostPkgs.binutils;
      }
      ''
        set -euo pipefail
        viewHost=${qtHost}/bin/lcn-qt-view-host
        sharedHost=${qtHost}/bin/lcn-qt-host
        shim=${qtHost}/libexec/lcn-qt-host/liblcn_qml_adapter.${ext}

        widgetsLib='Qt6?Widgets|QtWidgets|Qt6?QuickWidgets|QtQuickWidgets'
        widgetsSym='QWidget|QApplication|QDialog|QQuickWidget'
        formBSym='lcn_form_b_host_v1|FormBSurfaceRegistry'
        anyQtLib='Qt6?Core|Qt6?Gui|Qt6?Qml|Qt6?Quick|Qt6?Widgets'
        forbiddenWlLib='Qt6?WaylandCompositor|QtWaylandCompositor|libqwayland'

        ${
          if hostPkgs.stdenv.hostPlatform.isDarwin then
            ''
              otool -L "$sharedHost" | grep -E "$widgetsLib" > /dev/null
              nm -u "$sharedHost" | grep -E "$widgetsSym" > /dev/null
              nm -g "$sharedHost" | grep -E 'T _*lcn_form_b_host_v1' > /dev/null
              if otool -L "$viewHost" | grep -E "$widgetsLib"; then
                echo "FAIL: lcn-qt-view-host dynamically links Qt Widgets" >&2; exit 1
              fi
              if nm -u "$viewHost" | grep -E "$widgetsSym"; then
                echo "FAIL: lcn-qt-view-host needs a Qt Widgets symbol" >&2; exit 1
              fi
              if nm "$viewHost" | grep -E "$formBSym"; then
                echo "FAIL: lcn-qt-view-host references or exports Form B symbols" >&2; exit 1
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
              nm -D "$sharedHost" | grep -E 'T _*lcn_form_b_host_v1' > /dev/null
              if readelf -d "$sharedHost" | grep -i 'wayland'; then
                echo "FAIL: lcn-qt-host dynamically links Wayland" >&2; exit 1
              fi
              if readelf -d "$viewHost" | grep -E "$widgetsLib"; then
                echo "FAIL: lcn-qt-view-host dynamically links Qt Widgets" >&2; exit 1
              fi
              if nm -u "$viewHost" | grep -E "$widgetsSym"; then
                echo "FAIL: lcn-qt-view-host needs a Qt Widgets symbol" >&2; exit 1
              fi
              if nm "$viewHost" | grep -E "$formBSym"; then
                echo "FAIL: lcn-qt-view-host references or exports Form B symbols" >&2; exit 1
              fi
              if readelf -d "$viewHost" | grep -E "$forbiddenWlLib"; then
                echo "FAIL: lcn-qt-view-host links QtWaylandCompositor or libqwayland" >&2; exit 1
              fi
              if readelf -d "$shim" | grep -E "$anyQtLib"; then
                echo "FAIL: liblcn_qml_adapter links Qt (violates Q2-C1 single-image rule)" >&2; exit 1
              fi
              readelf -d "$shim" | grep -E 'SONAME.*\[liblcn_qml_adapter\.so\]' > /dev/null
            ''
        }
        echo "qt-host-no-widgets: lcn-qt-view-host is Widgets/FormB/QtWayland-free, liblcn_qml_adapter is Qt-free, lcn-qt-host positive control matched" | tee $out
      '';

  # [Q3-C4, G1226] Verify `LcnQt::embed` links ONLY header-only `LcnQt::guard_headers` and defines
  # or imports ZERO static `LcnQt::guard` / `LcnQt::guard_widgets` symbols or CMake target
  # references on BOTH Linux and macOS!
  qtEmbedSingleImageCheck =
    hostPkgs.runCommandCC "lcn-qt-embed-single-image"
      {
        nativeBuildInputs = lib.optional isLinux hostPkgs.binutils;
      }
      ''
        set -euo pipefail
        archive=${qtEmbed}/lib/liblcn_qt_embed.a
        targets=${qtEmbed}/lib/cmake/LcnQtEmbed/LcnQtEmbedTargets.cmake

        if nm "$archive" | grep -E 'trustDialog|installWindowGuard|installSandbox|setEmbedderNames|refuseDrops'; then
          echo "FAIL: liblcn_qt_embed.a references static LcnQt::guard/guard_widgets symbols (violates Q3-C4)" >&2
          exit 1
        fi
        if grep -E 'LcnQt::guard([^_]|$|_widgets)' "$targets"; then
          echo "FAIL: LcnQtEmbedTargets.cmake links static LcnQt::guard or LcnQt::guard_widgets (violates Q3-C4)" >&2
          exit 1
        fi
        grep -q 'LcnQt::guard_headers' "$targets"
        echo "qt-embed-single-image: LcnQt::embed links LcnQt::guard_headers only (zero static guard/guard_widgets)" | tee $out
      '';

  # [LFB-C2] Verify Linux Form B `lcn-qt-embed-form-b` has ZERO Wayland / Form A symbols,
  # ZERO Wayland CMake references, and ZERO static `LcnQt::guard` / `guard_widgets` (`Q3-C4`),
  # PLUS a planted negative control proving the exact same audit rejects Form A `qtEmbed`!
  qtEmbedFormBNoWaylandCheck =
    if isLinux then
      hostPkgs.runCommandCC "lcn-qt-embed-form-b-no-wayland"
        {
          nativeBuildInputs = [ hostPkgs.binutils ];
        }
        ''
          set -euo pipefail
          check_embed() {
            local dir="$1"
            local archive="$dir/lib/liblcn_qt_embed.a"
            local targets="$dir/lib/cmake/LcnQtEmbed/LcnQtEmbedTargets.cmake"
            local cfg="$dir/lib/cmake/LcnQtEmbed/LcnQtEmbedConfig.cmake"
            if nm "$archive" | grep -E 'trustDialog|installWindowGuard|installSandbox|setEmbedderNames|refuseDrops'; then
              echo "FAIL: static guard symbol in $archive" >&2
              return 1
            fi
            if nm "$archive" | grep -iE 'FormACompositor|FormAChannelHost|WaylandCompositor|wl_display|wl_surface'; then
              echo "FAIL: Wayland or Form A symbol in $archive" >&2
              return 1
            fi
            if grep -iE 'WaylandCompositor|wayland-server|WAYLAND_SERVER' "$targets" "$cfg"; then
              echo "FAIL: Wayland reference in $targets or $cfg" >&2
              return 1
            fi
            if [ -e "$dir/include/lcn/qt/embed/FormACompositor.hpp" ] || [ -e "$dir/include/lcn/qt/embed/FormAChannelHost.hpp" ]; then
              echo "FAIL: Form A header installed in $dir" >&2
              return 1
            fi
            grep -q 'LcnQt::guard_headers' "$targets"
            return 0
          }

          # Positive assertion: Form B embedder passes with zero Wayland & zero static guard.
          check_embed "${qtEmbedFormB}"

          # Also verify `bin/lcn-qt-host` itself carries zero Wayland DT_NEEDED.
          if readelf -d "${qtHost}/bin/lcn-qt-host" | grep -i 'wayland'; then
            echo "FAIL: bin/lcn-qt-host links Wayland" >&2
            exit 1
          fi

          # Planted negative control: the exact same audit MUST reject Form A `qtEmbed`.
          if check_embed "${qtEmbed}" 2>/dev/null; then
            echo "FAIL: planted negative control — audit failed to reject Form A Wayland qtEmbed!" >&2
            exit 1
          fi

          echo "qt-embed-form-b-no-wayland: lcn-qt-embed-form-b & lcn-qt-host are Wayland-free (planted negative control against Form A qtEmbed rejected as expected)" | tee $out
        ''
    else
      null;
  # Live `logos-core-nim` C3 Runtime multi-member E2E check (`bin/lcn-qt-host --group` +
  # real format-1 stubs + trusted-native `mock_embedder` linked against installed `LcnQt::embed`
  # + `evil_unlisted` NC-Q4-1 + view upgrade + short stop deadline & shared fate) [G1220-G1227].
  qtHostSharedCoreE2E = hostPkgs.stdenv.mkDerivation {
    pname = "lcn-qt-host-shared-core-e2e";
    inherit version src;
    sourceRoot = "${src.name}/host/tests/core_e2e";
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
      lcnGenPkg
    ] ++ linuxWaylandNative;
    buildInputs = [
      qtEmbed
      guardPkg
      stubcheckPkg
      liblogosRuntimePkg
      qt6.qtbase
      qt6.qtdeclarative
    ] ++ lib.optionals isLinux [
      qt6.qtwayland
    ] ++ linuxWaylandHostInputs;
    dontWrapQtApps = true;
    preConfigure = ''
      mkdir -p "$TMPDIR/gen-inc"
      lcn-gen logos-runtime > "$TMPDIR/gen-inc/logos_runtime.h"
      cmakeFlagsArray+=(
        "-DLCN_RUNTIME_HDR_DIR=$TMPDIR/gen-inc"
      )
    '';
    cmakeFlags = [
      "-DLCN_QT_VERSION=${qt6.qtbase.version}"
      "-DLCN_TYPES_DIR=${typesDir}"
      "-DLCN_BLAKE3_DIR=${commonSrc}/logos_sdk_common/crypto/blake3"
      "-DLCN_RUNTIME_LIB=${liblogosRuntimePkg}/lib/liblogos_runtime.${ext}"
      "-DLCN_EMBED_DIR=${qtEmbed}"
      "-DLCN_GUARD_DIR=${guardPkg}"
      "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
    ];
    doCheck = true;
    checkPhase = ''
      runHook preCheck
      export QT_QPA_PLATFORM=offscreen
      export HOME=$TMPDIR
      export QML2_IMPORT_PATH=${qtQmlDir}
      export QML_IMPORT_PATH=$QML2_IMPORT_PATH
      ${lib.optionalString isLinux ''
        export QT_PLUGIN_PATH=${qtPluginsDir}
      ''}
      ./tst_qt_host_shared_core_e2e \
        "${qtHost}/bin/lcn-qt-host" \
        "${qtHost}/libexec/lcn-qt-host/liblcn_qml_adapter.${ext}" \
        "${logosModuleHostPkg}/bin/logos-module-host" \
        "$PWD/libmock_embedder.${ext}" \
        "$PWD/libevil_unlisted.${ext}" \
        "${src}/schema/qt_view_config.cddl" | tee "$TMPDIR/e2e.log"
      runHook postCheck
    '';
    installPhase = ''
      mkdir -p $out/libexec/lcn-qt-host-core-e2e
      cp "$TMPDIR/e2e.log" $out/result
      cp tst_qt_host_shared_core_e2e libmock_embedder.${ext} libevil_unlisted.${ext} $out/libexec/lcn-qt-host-core-e2e/
    '';
  };
in
{
  inherit
    qtHost
    qtHostTests
    noWidgetsCheck
    qtEmbed
    qtEmbedTests
    qtEmbedFormB
    qtEmbedFormBTests
    qtEmbedSingleImageCheck
    qtEmbedFormBNoWaylandCheck
    qtHostSharedCoreE2E
    ;

  qtHostSanitized =
    if isLinux then
      buildHostWith {
        tests = true;
        sanitize = true;
      } "lcn-qt-host-programs-sanitized"
    else
      null;

  qtEmbedSanitized =
    if isLinux then
      buildEmbedWith {
        tests = true;
        sanitize = true;
      } "lcn-qt-embed-sanitized"
    else
      null;

  qtHostTidy =
    if isLinux then
      hostPkgs.stdenv.mkDerivation {
        pname = "lcn-qt-host-programs-tidy";
        inherit version src;
        sourceRoot = "${src.name}/host";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          hostPkgs.clang-tools
        ] ++ linuxWaylandNative;
        buildInputs = [
          guardPkg
          viewKitQmlPkg
          designSystemPkg
          stubcheckPkg
          lcnMemberPkg
          qt6.qtbase
          qt6.qtdeclarative
        ] ++ linuxWaylandHostInputs;
        dontWrapQtApps = true;
        cmakeFlags = [
          "-DLCN_QT_VERSION=${qt6.qtbase.version}"
          "-DLCN_TYPES_DIR=${typesDir}"
          "-DLCN_SDK_CPP_DIR=${sdkCppIncludeDir}"
          "-DLCN_MEMBER_DIR=${lcnMemberPkg}"
          "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
          "-DLCN_GUARD_DIR=${guardPkg}"
          "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlPkg}"
          "-DLCN_DESIGN_SYSTEM_DIR=${designSystemPkg}"
          "-DLCN_QT_QML_DIR=${qtQmlDir}"
          "-DLCN_QT_PLUGINS_DIR=${qtPluginsDir}"
          "-DLCN_BUILD_TESTS=OFF"
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
        ] ++ linuxWaylandFlags;
        installPhase = ''
          cd ..
          files=$(find src -name '*.cpp' | sort)
          files="$files adapter_shim/lcn_qml_adapter.c"
          clang-tidy -p build --quiet $files
          mkdir -p $out
          echo "qt-host tidy: $(echo $files | wc -w) files, no finding" | tee $out/result
        '';
      }
    else
      null;

  qtEmbedTidy =
    if isLinux then
      hostPkgs.stdenv.mkDerivation {
        pname = "lcn-qt-embed-tidy";
        inherit version src;
        sourceRoot = "${src.name}/embed";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          hostPkgs.clang-tools
          hostPkgs.pkg-config
          hostPkgs.wayland-scanner
        ];
        buildInputs = [
          guardPkg
          viewKitQmlPkg
          qt6.qtbase
          qt6.qtdeclarative
          qt6.qtwayland
          hostPkgs.wayland
          hostPkgs.wayland-protocols
          hostPkgs.libxkbcommon
        ];
        dontWrapQtApps = true;
        cmakeFlags = [
          "-DLCN_QT_VERSION=${qt6.qtbase.version}"
          "-DLCN_GUARD_DIR=${guardPkg}"
          "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlPkg}"
          "-DLCN_WAYLAND_PROTOCOLS_DIR=${hostPkgs.wayland-protocols}/share/wayland-protocols"
          "-DLCN_BUILD_TESTS=OFF"
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
        ];
        installPhase = ''
          cd ..
          files=$(ls src/*.cpp)
          clang-tidy -p build --quiet $files
          mkdir -p $out
          echo "qt-embed tidy: $(echo $files | wc -w) files, no finding" | tee $out/result
        '';
      }
    else
      null;
}
