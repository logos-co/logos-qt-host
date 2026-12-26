{
  description = "logos-qt-host: the Qt host's pieces for Logos views: the view-stub emitter and the before-load check";

  inputs = {
    # v0.2.0-rc: vendored BLAKE3, logos_types.h, name rules, and Nim 2.2.14 overlay for nixpkgs 26.11.
    logos-sdk-common.url = "github:logos-co/logos-sdk-common/84caacca556b7c3c7e0728796b6e78b8103cf553";
    # Logos Core host kit (`liblcn_member`, LCN_MEMBER_API_VERSION >= 3 from C3 `core-groups`).
    # Keeps its own logos-sdk-common input to match its nimble.lock; we supply Nim overlay via
    # `hostPkgs.extend logos-sdk-common.overlays.default` so mkLcnMember works on nixpkgs 26.11.
    logos-core-nim.url = "github:logos-co/logos-core-nim/f1f4a70028a7437799f957b1b5720422062f7bb6";
    # Header-only C++20 SDK (S1 async RC / RouteSet / CBOR / schema / wipe) powering `Logos.View 1.0`
    # in `QmlAdapter` (`B2-C1`). Source-only (`flake = false`) so headless packages pull zero extra nodes.
    logos-sdk-cpp = {
      url = "github:logos-co/logos-sdk-cpp/005e104b90bec30406f40e2687e7aef055a031af";
      flake = false;
    };
    # Static QML modules (`Logos.Theme`, `Logos.Icons`, `Logos.Controls`, `Logos.Layouts`) built
    # against `hostPkgs`'s exact Qt 6.12.1 and linked into `lcn-qt-view-host` & `lcn-qt-host` via
    # `Logos::DesignSystem` (`WHOLE_ARCHIVE`, zero `Qt6::Widgets`) [B2-C2]. Source-only
    # (`flake = false`) so headless packages pull zero Qt and `flake.lock` gets zero extra nixpkgs.
    logos-design-system = {
      url = "github:logos-co/logos-design-system/3154821d5eba598004b3e89208688183474e9c37";
      flake = false;
    };
    # Windows UCRT cross-overlay for Qt 6.12.1 [G1158, G1315]. Source-only (`flake = false`) so
    # `flake.lock` adds zero extra nixpkgs pins; imported via `crossOverlays` with thin 26.11
    # compatibility overrides in `nix/windows-cross-2611.nix` (never copied verbatim).
    logos-nix = {
      url = "github:logos-co/logos-nix/6e0f4a7120fced10829b0b3a698ff619a11d4605";
      flake = false;
    };
    # [G1142, G1158] Qt and everything in the Qt host's process come from this nixpkgs
    # (nix/host-pkgs.nix): this repository's own, the stable release-26.11 (Qt 6.12.1), its revision in
    # flake.lock. logos-sdk-common keeps its own nixpkgs for what it builds (the name test's reference).
    nixpkgs.url = "github:NixOS/nixpkgs/release-26.11";
  };

  outputs =
    {
      self,
      nixpkgs,
      logos-sdk-common,
      logos-core-nim,
      logos-sdk-cpp,
      logos-design-system,
      logos-nix,
    }:
    let
      inherit (nixpkgs) lib;
      inherit (logos-sdk-common.lib) systems;
      forAllSystems = lib.genAttrs systems;
      version = lib.fileContents ./VERSION;
      revision = self.shortRev or self.dirtyShortRev or "unknown";
      inherit (import ./nix/host-pkgs.nix { inherit nixpkgs logos-nix; }) hostPkgsFor hostPkgsWindowsFor;

      # What the builds see: the C sources, the tests and the tools, without the flake files and
      # the documents, so editing those rebuilds nothing.
      src = lib.fileset.toSource {
        root = ./.;
        fileset = lib.fileset.unions [
          ./VERSION
          ./LICENSE-APACHE-v2
          ./LICENSE-MIT
          ./THIRD-PARTY.md
          ./.clang-format
          ./.clang-tidy
          ./CMakeLists.txt
          ./include
          ./check
          ./stub
          ./tests
          ./tools
          ./guard
          ./route-keeper
          ./host
          ./embed
          ./view-kit
          ./view-kit-qml
          ./schema
        ];
      };

      perSystem =
        system:
        let
          hostPkgs = hostPkgsFor system;
          p = import ./nix/packages.nix {
            inherit hostPkgs src version revision;
            commonSrc = logos-sdk-common;
          };
          g = import ./nix/guard.nix {
            inherit hostPkgs src version;
          };
          rk = import ./nix/route-keeper.nix {
            inherit hostPkgs src version;
            commonSrc = logos-sdk-common;
            sdkCppSrc = logos-sdk-cpp;
          };
          vk = import ./nix/view-kit.nix {
            inherit hostPkgs src version;
            stubcheckPkg = p.release;
            guardPkg = g.guard;
            lcnPkg = logos-core-nim.packages.${system}.lcn-pkg;
          };
          lcnMemberPkg = logos-core-nim.lib.mkLcnMember {
            pkgs = hostPkgs.extend logos-sdk-common.overlays.default;
          };
          qh = import ./nix/qt-host.nix {
            inherit hostPkgs src version lcnMemberPkg;
            commonSrc = logos-sdk-common;
            sdkCppSrc = logos-sdk-cpp;
            designSystemSrc = logos-design-system;
            stubcheckPkg = p.release;
            guardPkg = g.guard;
            viewKitQmlPkg = vk.viewKitQml;
            liblogosRuntimePkg = logos-core-nim.packages.${system}.liblogos-runtime;
            lcnGenPkg = logos-core-nim.packages.${system}.lcn-gen;
            logosModuleHostPkg = logos-core-nim.packages.${system}.logos-module-host;
          };
          qhw =
            if system == "x86_64-linux" then
              let
                hostPkgsWin = hostPkgsWindowsFor system;
              in
              import ./nix/qt-host-windows.nix {
                inherit hostPkgs hostPkgsWin src version revision;
                commonSrc = logos-sdk-common;
                sdkCppSrc = logos-sdk-cpp;
                designSystemSrc = logos-design-system;
                lcnMemberWin = logos-core-nim.lib.mkLcnMember {
                  pkgs = hostPkgsWin;
                  buildPkgs = hostPkgs;
                };
                liblogosRuntimeWin = logos-core-nim.lib.mkLiblogosRuntime {
                  pkgs = hostPkgsWin;
                  buildPkgs = hostPkgs;
                };
                logosModuleHostWin = logos-core-nim.lib.mkLogosModuleHost {
                  pkgs = hostPkgsWin;
                  buildPkgs = hostPkgs;
                };
                lcnGenPkg = logos-core-nim.packages.${system}.lcn-gen;
              }
            else
              null;
          namesRef = import ./nix/names-ref.nix {
            common = logos-sdk-common;
            inherit system src;
          };
          checks =
            import ./nix/checks.nix {
              inherit hostPkgs src namesRef;
              inherit (p) native release aarch64Tests cetTests sanTests fuzzList tidy windowsBundle;
            }
            # The guard library (G1159; q1 item 5 plan §6): its tests offscreen, a consumer of the installed
            # package, and on Linux ASan and UBSan and clang-tidy (its format is in `format`).
            // {
              guard-tests = g.guardTests;
              guard-consumer = g.consumer;
              route-keeper = rk.routeKeeperTests;
              view-kit = vk.viewKitTests;
              view-kit-no-qt = vk.viewKitNoQtCheck;
              view-kit-qml = vk.viewKitQmlTests;
              view-kit-qml-no-widgets = vk.viewKitQmlNoWidgetsCheck;
              view-kit-lcn-pkg-e2e = vk.viewKitLcnPkgE2E;
              qt-host = qh.qtHostTests;
              qt-host-no-widgets = qh.noWidgetsCheck;
              qt-host-shared-core-e2e = qh.qtHostSharedCoreE2E;
            }
            // lib.optionalAttrs (rk.routeKeeperTsan != null) {
              route-keeper-tsan = rk.routeKeeperTsan;
              route-keeper-asan = rk.routeKeeperAsan;
            }
            // lib.optionalAttrs (g.guardSanitized != null) { guard-sanitizers = g.guardSanitized; }
            // lib.optionalAttrs (g.guardTidy != null) { guard-tidy = g.guardTidy; }
            // lib.optionalAttrs (vk.viewKitSanitized != null) { view-kit-asan = vk.viewKitSanitized; }
            // lib.optionalAttrs (vk.viewKitTidy != null) { view-kit-tidy = vk.viewKitTidy; }
            // lib.optionalAttrs (vk.viewKitQmlSanitized != null) { view-kit-qml-asan = vk.viewKitQmlSanitized; }
            // lib.optionalAttrs (qh.qtHostSanitized != null) { qt-host-asan = qh.qtHostSanitized; }
            // lib.optionalAttrs (qh.qtHostTidy != null) { qt-host-tidy = qh.qtHostTidy; }
            // lib.optionalAttrs (qh.qtEmbedTests != null) { qt-embed = qh.qtEmbedTests; }
            // lib.optionalAttrs (qh.qtEmbedFormBTests != null) {
              qt-embed-form-b = qh.qtEmbedFormBTests;
            }
            // lib.optionalAttrs (qh.qtEmbedSingleImageCheck != null) {
              qt-embed-single-image = qh.qtEmbedSingleImageCheck;
            }
            // lib.optionalAttrs (qh.qtEmbedFormBNoWaylandCheck != null) {
              qt-embed-form-b-no-wayland = qh.qtEmbedFormBNoWaylandCheck;
            }
            // lib.optionalAttrs (qh.qtEmbedSanitized != null) { qt-embed-asan = qh.qtEmbedSanitized; }
            // lib.optionalAttrs (qh.qtEmbedTidy != null) { qt-embed-tidy = qh.qtEmbedTidy; }
            // lib.optionalAttrs (qhw != null) {
              qt-host-windows-ucrt-gate = qhw.windowsUcrtGate;
              qt-host-windows-single-image = qhw.windowsSingleImageCheck;
            };
        in
        {
          inherit hostPkgs p g rk vk qh qhw checks;
        };
      bySystem = forAllSystems perSystem;
    in
    {
      # [G1142, G1315] The Qt host's nixpkgs (native and Windows UCRT cross), for downstream embedders.
      lib = {
        inherit hostPkgsFor hostPkgsWindowsFor;
        # [G1213] Qt-free view checking and packaging helpers, parameterized by system.
        checkQmlDirFor = system: bySystem.${system}.vk.checkQmlDir;
        mkViewModuleFor = system: bySystem.${system}.vk.mkViewModule;
        mkViewPackageFor = system: bySystem.${system}.vk.mkViewPackage;
      };
      legacyPackages = forAllSystems (
        system:
        {
          inherit (bySystem.${system}) hostPkgs;
        }
        // lib.optionalAttrs (system == "x86_64-linux") {
          hostPkgsWindows = hostPkgsWindowsFor system;
        }
      );

      packages = forAllSystems (
        system:
        let
          s = bySystem.${system};
        in
        {
          # The libraries, the headers and the command, with the licences; no test program.
          default = s.p.release;
          lcn-qt-host = s.p.release;
          # The same with the test programs (a test adapter named like the real one among them).
          lcn-qt-host-tests = s.p.native;
          # The guard library (G1159), and the same with its tests run.
          lcn-qt-guard = s.g.guard;
          lcn-qt-guard-tests = s.g.guardTests;
          # The route keeper: a header, for a view's session and for Basecamp's shell.
          lcn-route-keeper = s.rk.routeKeeper;
          # Qt-free view kit (`logos-qml-check`, `lcn-view-kit`, shared headers & schema) [G1210-G1213].
          lcn-view-kit = s.vk.viewKit;
          lcn-view-kit-tests = s.vk.viewKitTests;
          # QtQuick-only `Logos.ViewKit` QML library (zero Qt Widgets) [G1214].
          lcn-view-kit-qml = s.vk.viewKitQml;
          lcn-view-kit-qml-tests = s.vk.viewKitQmlTests;
          # The Qt host programs and pure-C adapter shim (Q2, G1180-G1188). Kept separate from
          # `default` so headless consumers (logosd, D1) never pull Qt6 [Q2-C7].
          qt-host = s.qh.qtHost;
          qt-host-tests = s.qh.qtHostTests;
        }
        // lib.optionalAttrs (s.qh.qtEmbed != null) {
          lcn-qt-embed = s.qh.qtEmbed;
          lcn-qt-embed-tests = s.qh.qtEmbedTests;
          lcn-qt-embed-form-b = s.qh.qtEmbedFormB;
        }
        // lib.optionalAttrs (s.qhw != null) {
          lcn-qt-guard-windows = s.qhw.guardWin;
          lcn-qt-embed-windows = s.qhw.qtEmbedWin;
          lcn-view-kit-qml-windows = s.qhw.viewKitQmlWin;
          qt-host-windows = s.qhw.qtHostWin;
          qt-host-windows-bundle = s.qhw.windowsFormBBundle;
        }
        // lib.optionalAttrs (s.p.windowsBundle != null) { w1-windows = s.p.windowsBundle; }
        // lib.optionalAttrs (s.p.aarch64Tests != null) { aarch64-tests = s.p.aarch64Tests; }
      );

      checks = forAllSystems (system: bySystem.${system}.checks);

      apps = forAllSystems (
        system:
        let
          s = bySystem.${system};
          pkgs = s.hostPkgs;
        in
        {
          # tools/regen-vectors with this flake's emitter, run in the checkout.
          regen-vectors = {
            type = "app";
            program = lib.getExe (
              pkgs.writeShellScriptBin "regen-vectors" ''
                exec sh ./tools/regen-vectors "$@" ${s.p.native}/bin/lcn-viewstub
              ''
            );
          };
          # The core revision this build names (RELEASING.md), read from flake.lock.
          release-info = {
            type = "app";
            program = lib.getExe (
              pkgs.writeShellScriptBin "release-info" ''
                exec sh ./tools/release-info ${lib.getExe pkgs.jq}
              ''
            );
          };
        }
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isDarwin {
          # tests/darwin/apple-checks.sh: the darwin-arm64 stubs read by Apple's own tools, and a
          # hardened host; outside Nix's builds, which have no codesign or dyld_info.
          apple-checks = {
            type = "app";
            program = lib.getExe (
              pkgs.writeShellScriptBin "apple-checks" ''
                exec sh ${src}/tests/darwin/apple-checks.sh ${s.p.native}
              ''
            );
          };
        }
      );

      devShells = forAllSystems (
        system:
        let
          pkgs = bySystem.${system}.hostPkgs;
        in
        {
          default = pkgs.mkShell {
            packages = [
              pkgs.cmake
              pkgs.b3sum
              pkgs.clang-tools
              pkgs.jq
            ];
            BLAKE3_DIR = "${logos-sdk-common}/logos_sdk_common/crypto/blake3";
            LCN_TYPES_DIR = "${logos-sdk-common}/logos_sdk_common/testing/generated";
          };
        }
      );
    };
}
