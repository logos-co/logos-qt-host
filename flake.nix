{
  description = "logos-qt-host: the Qt host's pieces for Logos views: the view-stub emitter and the before-load check";

  inputs = {
    # v0.1.12: its vendored BLAKE3, its logos_types.h, and its name rules (the name test, which builds
    # common's code with common's own nixpkgs).
    logos-sdk-common.url = "github:logos-co/logos-sdk-common/0f4605ad1d5441dc4fafc3f3b1ad0ccb17b66483";
    # [G1142, G1158] Qt and everything in the Qt host's process come from this nixpkgs
    # (nix/host-pkgs.nix): this repository's own, the stable release-26.11 (Qt 6.12.1), its revision in
    # flake.lock. logos-sdk-common keeps its own nixpkgs for what it builds (the name test's reference).
    nixpkgs.url = "github:NixOS/nixpkgs/release-26.11";
    # [G1160] TEMPORARY: the one list of QML modules a view may load,
    # qt-sdk/include/logos/qt/view/qml_imports.hpp, which logos-qml-check reads too. Source only. A
    # consumer that has its own logos-view-module-runtime input makes this one follow it, so the guard
    # and logos-qml-check read one revision. Ends when the view kit moves into this repository.
    logos-view-module-runtime = {
      url = "github:logos-co/logos-view-module-runtime/4db03cdabb584faa8730282c826909ba38f0fb30";
      flake = false;
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      logos-sdk-common,
      logos-view-module-runtime,
    }:
    let
      inherit (nixpkgs) lib;
      inherit (logos-sdk-common.lib) systems;
      forAllSystems = lib.genAttrs systems;
      version = lib.fileContents ./VERSION;
      revision = self.shortRev or self.dirtyShortRev or "unknown";
      hostPkgsFor = import ./nix/host-pkgs.nix { inherit nixpkgs; };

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
            qmlImportsDir = "${logos-view-module-runtime}/qt-sdk/include";
          };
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
            }
            // lib.optionalAttrs (g.guardSanitized != null) { guard-sanitizers = g.guardSanitized; }
            // lib.optionalAttrs (g.guardTidy != null) { guard-tidy = g.guardTidy; };
        in
        {
          inherit hostPkgs p g checks;
        };
      bySystem = forAllSystems perSystem;
    in
    {
      # [G1142] The Qt host's nixpkgs, for Basecamp and the port: they take Qt only from here.
      lib.hostPkgsFor = hostPkgsFor;
      legacyPackages = forAllSystems (system: {
        inherit (bySystem.${system}) hostPkgs;
      });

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
