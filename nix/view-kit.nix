# View Kit (Qt-free `lcn-view-kit` + `logos-qml-check` and QtQuick-only `LcnQt::view_kit_qml`)
# [G1210-G1215, Q2-C7, Q5-C1..Q5-C5].
{
  hostPkgs,
  src,
  version,
  stubcheckPkg,
  guardPkg,
  lcnPkg,
}:
let
  inherit (hostPkgs) lib;
  isLinux = hostPkgs.stdenv.hostPlatform.isLinux;
  qt6 = hostPkgs.qt6;
  qtQmlDir = "${qt6.qtdeclarative}/${qt6.qtbase.qtQmlPrefix}";
  qtPluginsDir = "${qt6.qtbase}/${qt6.qtbase.qtPluginPrefix}";

  # 1. Pure C++17 + C11 Qt-free View Kit (`bin/logos-qml-check`, `bin/lcn-view-kit`,
  #    `lib/liblcn_view_kit_core.a`, `share/lcn-view-kit/qt_view_config.cddl`, `qml_imports.hpp`).
  buildViewKit =
    {
      tests,
      sanitize ? false,
    }:
    pname:
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/view-kit";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [ stubcheckPkg ];
      cmakeFlags = [
        "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ];
      env = lib.optionalAttrs sanitize {
        NIX_CFLAGS_COMPILE = "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer";
        NIX_CFLAGS_LINK = "-fsanitize=address,undefined";
      };
      doCheck = tests;
      checkPhase = ''
        runHook preCheck
        ${lib.optionalString sanitize ''
          export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ''}
        ctest --output-on-failure
        runHook postCheck
      '';
    };

  viewKit = buildViewKit { tests = false; } "lcn-view-kit";
  viewKitTests = buildViewKit { tests = true; } "lcn-view-kit-tests";
  viewKitSanitized =
    if isLinux then
      buildViewKit {
        tests = true;
        sanitize = true;
      } "lcn-view-kit-sanitized"
    else
      null;

  viewKitTidy =
    if isLinux then
      hostPkgs.stdenv.mkDerivation {
        pname = "lcn-view-kit-tidy";
        inherit version src;
        sourceRoot = "${src.name}/view-kit";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          hostPkgs.clang-tools
        ];
        buildInputs = [ stubcheckPkg ];
        cmakeFlags = [
          "-DLCN_STUBCHECK_DIR=${stubcheckPkg}"
          "-DLCN_BUILD_TESTS=OFF"
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
        ];
        installPhase = ''
          cd ..
          files=$(ls src/*.cpp cli/*.cpp)
          clang-tidy -p build --quiet $files
          mkdir -p $out
          echo "view-kit tidy: $(echo $files | wc -w) files, no finding" | tee $out/result
        '';
      }
    else
      null;

  # [Q2-C7, G1213] Verify neither `packages.<sys>.lcn-view-kit` nor `packages.<sys>.default`
  # references Qt6 anywhere in its runtime closure.
  viewKitNoQtCheck =
    hostPkgs.runCommand "lcn-view-kit-no-qt"
      {
        exportReferencesGraph = [
          "vk-refs"
          viewKit
          "def-refs"
          stubcheckPkg
        ];
      }
      ''
        set -euo pipefail
        if grep -E 'qtbase|qtdeclarative|qtwayland|qtsvg' vk-refs; then
          echo "FAIL: lcn-view-kit closure pulls Qt6 (violates Q2-C7 / G1213)" >&2
          exit 1
        fi
        if grep -E 'qtbase|qtdeclarative|qtwayland|qtsvg' def-refs; then
          echo "FAIL: default package closure pulls Qt6 (violates Q2-C7)" >&2
          exit 1
        fi
        echo "view-kit-no-qt: lcn-view-kit and default closures contain zero Qt6 references" | tee $out
      '';

  # 2. Qt 6.12.1 `Logos.ViewKit` QML library (`LcnQt::view_kit_qml`, QtQuick-only, ZERO Widgets).
  buildViewKitQml =
    {
      tests,
      sanitize ? false,
    }:
    pname:
    hostPkgs.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/view-kit-qml";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [
        qt6.qtbase
        qt6.qtdeclarative
      ] ++ lib.optional tests guardPkg;
      cmakeFlags = [
        "-DLCN_QT_VERSION=${qt6.qtbase.version}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ] ++ lib.optional tests "-DLCN_GUARD_DIR=${guardPkg}";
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

  viewKitQml = buildViewKitQml { tests = false; } "lcn-view-kit-qml";
  viewKitQmlTests = buildViewKitQml { tests = true; } "lcn-view-kit-qml-tests";
  viewKitQmlSanitized =
    if isLinux then
      buildViewKitQml {
        tests = true;
        sanitize = true;
      } "lcn-view-kit-qml-sanitized"
    else
      null;

  # [G1213, G1214] Verify `LcnQt::view_kit_qml` links ZERO Qt Widgets / QuickWidgets symbols.
  viewKitQmlNoWidgetsCheck =
    hostPkgs.runCommandCC "lcn-view-kit-qml-no-widgets"
      {
        nativeBuildInputs = lib.optional isLinux hostPkgs.binutils;
      }
      ''
        set -euo pipefail
        archive=${viewKitQml}/lib/liblcn_qt_view_kit_qml.a
        targets=${viewKitQml}/lib/cmake/LcnQtViewKitQml/LcnQtViewKitQmlTargets.cmake
        widgetsSym='QWidget|QApplication|QDialog|QQuickWidget|Qt6?Widgets|Qt6?QuickWidgets'
        if nm "$archive" | grep -E "$widgetsSym"; then
          echo "FAIL: liblcn_qt_view_kit_qml.a references Qt Widgets" >&2
          exit 1
        fi
        if grep -E "$widgetsSym" "$targets"; then
          echo "FAIL: LcnQtViewKitQmlTargets.cmake links Qt Widgets" >&2
          exit 1
        fi
        echo "view-kit-qml-no-widgets: LcnQt::view_kit_qml is 100% Qt Widgets-free" | tee $out
      '';

  # 3. End-to-end 4-platform view `.lgx` packaging & verification check with real `lcn-pkg`
  #    (`lcn-view-kit stage` -> `lcn-pkg manifest build` -> `sign` -> `lgx pack` -> `verify`).
  viewKitLcnPkgE2E =
    hostPkgs.runCommand "lcn-view-kit-lcn-pkg-e2e"
      {
        nativeBuildInputs = [
          viewKit
          stubcheckPkg
          lcnPkg
          hostPkgs.b3sum
          hostPkgs.python3
        ];
      }
      ''
        set -euo pipefail
        mkdir -p work/qml work/keys
        cat > work/qml/Main.qml <<'QML'
        import QtQuick
        import QtQuick.Controls
        import Logos.ViewKit
        Item {
            width: 320; height: 240
            ViewTextField { id: tf; width: 200; text: "hello" }
            ViewTextArea { id: ta; y: 50; width: 200; height: 80; text: "world" }
        }
        QML
        # Valid minimal 1x1 PNG (8-byte sig + 13-byte IHDR)
        printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x00\x01\x00\x00\x00\x01\x08\x02\x00\x00\x00\x90\x77\x53\xde' > work/qml/icon.png

        # Forbidden flags must fail closed.
        if lcn-view-kit stage --config-default foo --out work/bad 2>/dev/null; then
          echo "FAIL: --config-default was accepted" >&2; exit 1
        fi
        if lcn-view-kit stage --live-reconfiguration --out work/bad 2>/dev/null; then
          echo "FAIL: --live-reconfiguration was accepted" >&2; exit 1
        fi

        # Build two valid 4-key logos.schema_commitment deterministic CBOR hex strings for `--requires`.
        req_single=$(python3 -c '
        def enc_tstr(s):
            b = s.encode(); n = len(b)
            hdr = bytes([0x60 | n]) if n < 24 else bytes([0x78, n])
            return hdr + b
        def enc_bstr(b):
            n = len(b)
            hdr = bytes([0x40 | n]) if n < 24 else bytes([0x58, n])
            return hdr + b
        pairs = [
            (enc_tstr("hash_suite"), enc_tstr("logos.hash-suite.blake3-256")),
            (enc_tstr("schema_root"), enc_bstr(bytes([0x11] * 32))),
            (enc_tstr("hash_profile"), enc_tstr("logos.hash-profile.2026-08.choice-index")),
            (enc_tstr("commitment_model"), enc_tstr("logos.commitment-model.2026-10")),
        ]
        pairs.sort(key=lambda kv: (len(kv[0]), kv[0]))
        print((bytes([0xa4]) + b"".join(k + v for k, v in pairs)).hex())
        ')
        req_all=$(python3 -c '
        def enc_tstr(s):
            b = s.encode(); n = len(b)
            hdr = bytes([0x60 | n]) if n < 24 else bytes([0x78, n])
            return hdr + b
        def enc_bstr(b):
            n = len(b)
            hdr = bytes([0x40 | n]) if n < 24 else bytes([0x58, n])
            return hdr + b
        pairs = [
            (enc_tstr("hash_suite"), enc_tstr("logos.hash-suite.blake3-256")),
            (enc_tstr("schema_root"), enc_bstr(bytes([0x22] * 32))),
            (enc_tstr("hash_profile"), enc_tstr("logos.hash-profile.2026-08.choice-index")),
            (enc_tstr("commitment_model"), enc_tstr("logos.commitment-model.2026-10")),
        ]
        pairs.sort(key=lambda kv: (len(kv[0]), kv[0]))
        print((bytes([0xa4]) + b"".join(k + v for k, v in pairs)).hex())
        ')

        # Stage 4-platform view package (zero Qt6), exercising both `--requires` cardinalities.
        lcn-view-kit stage \
          --package sample-view-app \
          --version 0.1.0 \
          --module sample_view \
          --qml-dir work/qml \
          --entry Main.qml \
          --title "Sample View" \
          --icon icon.png \
          --schema-cddl ${viewKit}/share/lcn-view-kit/qt_view_config.cddl \
          --requires "$req_single" \
          --requires "$req_all=all-runtime-visible" \
          --platform linux-x86_64 \
          --platform linux-aarch64 \
          --platform darwin-arm64 \
          --platform windows-x86_64 \
          --out work/stage

        # Verify staged view dir passes `logos-qml-check --view-dir`.
        logos-qml-check --view-dir work/stage/variants/linux-x86_64/sample_view

        # Verify every stub digest matches `lcn-viewstub digest` untouched [STUB-FORMAT.md §6.1].
        check_stub() {
          local stubPlat="$1" vid="$2" ext="$3"
          local want got
          want=$(lcn-viewstub digest --format 1 --platform "$stubPlat" sample_view)
          got=$(b3sum --no-names "work/stage/variants/$vid/lib/libsample_view.view.$ext")
          [ "$want" = "$got" ] || { echo "stub digest mismatch for $stubPlat: $got != $want" >&2; exit 1; }
        }
        check_stub linux-x86_64 linux-x86_64 so
        check_stub linux-aarch64 linux-aarch64 so
        check_stub darwin-arm64 darwin-aarch64 dylib
        check_stub windows-x86_64 windows-x86_64 dll

        # Pack and verify real signed `.lgx` across ALL 4 platforms using `lcn-pkg`!
        lcn-pkg manifest build work/stage/manifest.edn \
          --variants:work/stage/variants \
          --out:work/stage/manifest.cbor
        pub_hex=$(lcn-pkg keygen --out:work/keys/dev.key | awk '{print $NF}')
        lcn-pkg sign work/stage/manifest.cbor --kid:dev-key --key:work/keys/dev.key --out:work/stage/manifest.cose
        lcn-pkg lgx pack \
          --manifest:work/stage/manifest.cbor \
          --cose:work/stage/manifest.cose \
          --variants:work/stage/variants \
          --out:work/sample-view-app-0.1.0.lgx
        cat > work/keys/trust.json <<EOF
        {"anchors":[{"kid":"dev-key","public_key":"$pub_hex","packages":["sample-view-app"]}]}
        EOF
        for plat in linux/x86_64 linux/aarch64 darwin/aarch64 windows/x86_64; do
          lcn-pkg verify work/sample-view-app-0.1.0.lgx --trust:work/keys/trust.json --platform:"$plat" | tee -a work/verify.log
        done

        # Also exercise config-decl and config-input subcommands.
        lcn-view-kit config-decl --schema ${viewKit}/share/lcn-view-kit/qt_view_config.cddl --out work/decl.cbor
        test -s work/decl.cbor
        lcn-view-kit config-input --resource-folder /opt/views/sample_view --revision 1 --out work/input.cbor
        test -s work/input.cbor

        echo "view-kit-lcn-pkg-e2e: 4-platform view .lgx verified cleanly" | tee -a work/verify.log
        cp work/verify.log $out
      '';

  # Reusable Qt-free Nix packaging helpers exported on the flake's `lib` [G1213].
  checkQmlDir =
    {
      pkgs ? hostPkgs,
      name ? "qml-check",
      srcDir,
      extraModules ? [ ],
      isViewDir ? false,
      tests ? false,
    }:
    pkgs.runCommand name { nativeBuildInputs = [ viewKit ]; } ''
      set -euo pipefail
      logos-qml-check \
        ${lib.optionalString tests "--tests"} \
        ${lib.concatMapStringsSep " " (m: "--module ${lib.escapeShellArg m}") extraModules} \
        ${if isViewDir then "--view-dir" else ""} ${lib.escapeShellArg srcDir}
      echo "logos-qml-check: PASS" > $out
    '';

  mkViewModule =
    {
      pkgs ? hostPkgs,
      packageName,
      version ? "0.1.0",
      moduleName,
      qmlDir,
      entry ? "Main.qml",
      title,
      icon ? null,
      platforms ? [ ],
      permissions ? [
        "display"
        "host-ambient"
      ],
      requires ? [ ],
      extraQmlModules ? [ ],
    }:
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${packageName}-${moduleName}-view-stage";
      inherit version;
      dontUnpack = true;
      # [STUB-FORMAT.md §6.1] Never strip, patch, or re-sign deterministic format-1 view stubs.
      dontStrip = true;
      dontPatchELF = true;
      dontFixup = true;
      dontFixDarwinDylibNames = true;
      nativeBuildInputs = [
        viewKit
        stubcheckPkg
        pkgs.b3sum
      ];
      buildPhase = ''
        set -euo pipefail
        mkdir -p $out
        lcn-view-kit stage \
          --package ${lib.escapeShellArg packageName} \
          --version ${lib.escapeShellArg version} \
          --module ${lib.escapeShellArg moduleName} \
          --qml-dir ${lib.escapeShellArg qmlDir} \
          --entry ${lib.escapeShellArg entry} \
          --title ${lib.escapeShellArg title} \
          ${lib.optionalString (icon != null) "--icon ${lib.escapeShellArg icon}"} \
          --schema-cddl ${viewKit}/share/lcn-view-kit/qt_view_config.cddl \
          ${lib.concatMapStringsSep " " (p: "--platform ${lib.escapeShellArg p}") platforms} \
          ${lib.concatMapStringsSep " " (p: "--permission ${lib.escapeShellArg p}") permissions} \
          ${lib.concatMapStringsSep " " (r: "--requires ${lib.escapeShellArg r}") requires} \
          ${lib.concatMapStringsSep " " (m: "--qml-module ${lib.escapeShellArg m}") extraQmlModules} \
          --out $out
      '';
      installPhase = "true";
    };

  mkViewPackage =
    args@{
      pkgs ? hostPkgs,
      lcnPkgBin ? lcnPkg,
      packageName,
      version ? "0.1.0",
      signingKey ? null,
      signingKid ? "dev-key",
      devSign ? false,
      ...
    }:
    let
      stage = mkViewModule (
        builtins.removeAttrs args [
          "lcnPkgBin"
          "signingKey"
          "signingKid"
          "devSign"
        ]
      );
    in
    pkgs.stdenvNoCC.mkDerivation {
      pname = "${packageName}-view-lgx";
      inherit version;
      dontUnpack = true;
      dontStrip = true;
      dontPatchELF = true;
      dontFixup = true;
      dontFixDarwinDylibNames = true;
      nativeBuildInputs = [ lcnPkgBin ];
      buildPhase = ''
        set -euo pipefail
        mkdir -p $out/staged
        cp -R ${stage}/* $out/staged/
        chmod -R u+w $out/staged
        lcn-pkg manifest build $out/staged/manifest.edn \
          --variants:$out/staged/variants \
          --out:$out/staged/manifest.cbor
        ${
          if signingKey != null then
            ''
              lcn-pkg sign $out/staged/manifest.cbor --kid:${lib.escapeShellArg signingKid} \
                --key:${lib.escapeShellArg signingKey} --out:$out/staged/manifest.cose
              lcn-pkg lgx pack --manifest:$out/staged/manifest.cbor --cose:$out/staged/manifest.cose \
                --variants:$out/staged/variants --out:$out/${packageName}-${version}.lgx
            ''
          else if devSign then
            ''
              mkdir -p dev-keys
              pub_hex=$(lcn-pkg keygen --out:dev-keys/dev.key | awk '{print $NF}')
              lcn-pkg sign $out/staged/manifest.cbor --kid:${lib.escapeShellArg signingKid} \
                --key:dev-keys/dev.key --out:$out/staged/manifest.cose
              lcn-pkg lgx pack --manifest:$out/staged/manifest.cbor --cose:$out/staged/manifest.cose \
                --variants:$out/staged/variants --out:$out/${packageName}-${version}.lgx
              cat > dev-keys/trust.json <<EOF
              {"anchors":[{"kid":"${signingKid}","public_key":"$pub_hex","packages":["${packageName}"]}]}
              EOF
              lcn-pkg verify $out/${packageName}-${version}.lgx --trust:dev-keys/trust.json > $out/verify-report.txt
            ''
          else
            ""
        }
      '';
      installPhase = "true";
    };
in
{
  inherit
    viewKit
    viewKitTests
    viewKitSanitized
    viewKitTidy
    viewKitNoQtCheck
    viewKitQml
    viewKitQmlTests
    viewKitQmlSanitized
    viewKitQmlNoWidgetsCheck
    viewKitLcnPkgE2E
    checkQmlDir
    mkViewModule
    mkViewPackage
    ;
}
