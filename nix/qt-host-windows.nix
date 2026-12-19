# Windows UCRT (x86_64-w64-mingw32 / Qt 6.12.1) cross-build derivations, portable Form B test
# bundle, and build-time PE / UCRT / export / single-image gates [G1315, G1316, G1317, P6-C3].
#
# Built on x86_64-linux using `hostPkgsWindowsFor "x86_64-linux"` (single UCRT runtime,
# GCC 16.2.0 MCF thread model `libmcfgthread-2.dll`, zero `msvcrt.dll`).
{
  hostPkgs,
  hostPkgsWin,
  src,
  version,
  revision,
  commonSrc,
  sdkCppSrc,
  designSystemSrc,
  lcnMemberWin ? null,
  liblogosRuntimeWin ? null,
  logosModuleHostWin ? null,
  lcnGenPkg ? null,
}:
let
  inherit (hostPkgs) lib;
  qt6Win = hostPkgsWin.qt6;
  blake3Dir = "${commonSrc}/logos_sdk_common/crypto/blake3";
  typesDir = "${commonSrc}/logos_sdk_common/testing/generated";
  sdkCppIncludeDir = "${sdkCppSrc}/include";
  qtCrossFlags = hostPkgsWin.logosQtCrossCmakeFlags or [ ];
  hasHostPrograms = lcnMemberWin != null;
  hasCoreE2E = hasHostPrograms && liblogosRuntimeWin != null && logosModuleHostWin != null && lcnGenPkg != null;

  # 1. C stub emitter + before-load check static libs + CLI (UCRT Windows).
  stubcheckWin = hostPkgsWin.stdenv.mkDerivation {
    pname = "lcn-qt-host-stubcheck-windows";
    inherit version src;
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    cmakeFlags = [
      "-DBLAKE3_DIR=${blake3Dir}"
      "-DLCN_TYPES_DIR=${typesDir}"
      "-DLCN_BUILD_TESTS=OFF"
    ];
    doCheck = false;
  };

  # 2. `LcnQt::guard`, `LcnQt::guard_widgets`, `LcnQt::guard_headers` (Qt 6.12.1 UCRT).
  guardWin = hostPkgsWin.stdenv.mkDerivation {
    pname = "lcn-qt-guard-windows";
    inherit version src;
    sourceRoot = "${src.name}/guard";
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    buildInputs = [
      qt6Win.qtbase
      qt6Win.qtdeclarative
    ];
    dontWrapQtApps = true;
    cmakeFlags = qtCrossFlags ++ [
      "-DLCN_QT_VERSION=${qt6Win.qtbase.version}"
      "-DLCN_BUILD_TESTS=OFF"
    ];
    doCheck = false;
  };

  # 3. `Logos::DesignSystem` static QML modules (Qt 6.12.1 UCRT, zero Widgets).
  designSystemWin = hostPkgsWin.stdenv.mkDerivation {
    pname = "logos-design-system-windows";
    version = "1.0.0";
    src = designSystemSrc;
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    buildInputs = [
      qt6Win.qtbase
      qt6Win.qtdeclarative
    ];
    dontWrapQtApps = true;
    cmakeFlags = qtCrossFlags ++ [
      "-DCMAKE_BUILD_TYPE=Release"
    ];
    doCheck = false;
  };

  # 4. `LcnQt::view_kit_qml` (`Logos.ViewKit`, QtQuick-only, zero Widgets, Qt 6.12.1 UCRT).
  viewKitQmlWin = hostPkgsWin.stdenv.mkDerivation {
    pname = "lcn-view-kit-qml-windows";
    inherit version src;
    sourceRoot = "${src.name}/view-kit-qml";
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    buildInputs = [
      qt6Win.qtbase
      qt6Win.qtdeclarative
    ];
    dontWrapQtApps = true;
    cmakeFlags = qtCrossFlags ++ [
      "-DLCN_QT_VERSION=${qt6Win.qtbase.version}"
      "-DLCN_BUILD_TESTS=OFF"
    ];
    doCheck = false;
  };

  # 5. `LcnQt::embed` (Form B + FormAFileService, `LcnQt::guard_headers` ONLY) + Windows tests.
  buildEmbedWin =
    { tests }:
    pname:
    hostPkgsWin.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/embed";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [
        guardWin
        viewKitQmlWin
        qt6Win.qtbase
        qt6Win.qtdeclarative
      ];
      dontWrapQtApps = true;
      cmakeFlags = qtCrossFlags ++ [
        "-DLCN_QT_VERSION=${qt6Win.qtbase.version}"
        "-DLCN_GUARD_DIR=${guardWin}"
        "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlWin}"
        "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
      ];
      doCheck = false;
    };

  qtEmbedWin = buildEmbedWin { tests = false; } "lcn-qt-embed-windows";
  qtEmbedTestsWin = buildEmbedWin { tests = true; } "lcn-qt-embed-tests-windows";

  # 6. `lcn-qt-host.exe` (when `lcnMemberWin != null`), `libexec/lcn-qt-host/lcn_qml_adapter.dll`,
  #    and Windows Form B host test executables.
  buildHostWin =
    { tests }:
    pname:
    hostPkgsWin.stdenv.mkDerivation {
      inherit pname version src;
      sourceRoot = "${src.name}/host";
      nativeBuildInputs = [
        hostPkgs.cmake
        hostPkgs.ninja
      ];
      buildInputs = [
        guardWin
        viewKitQmlWin
        designSystemWin
        stubcheckWin
        qt6Win.qtbase
        qt6Win.qtdeclarative
      ] ++ lib.optional hasHostPrograms lcnMemberWin;
      dontWrapQtApps = true;
      cmakeFlags =
        qtCrossFlags
        ++ [
          "-DLCN_QT_VERSION=${qt6Win.qtbase.version}"
          "-DLCN_TYPES_DIR=${typesDir}"
          "-DLCN_SDK_CPP_DIR=${sdkCppIncludeDir}"
          "-DLCN_STUBCHECK_DIR=${stubcheckWin}"
          "-DLCN_GUARD_DIR=${guardWin}"
          "-DLCN_VIEW_KIT_QML_DIR=${viewKitQmlWin}"
          "-DLCN_DESIGN_SYSTEM_DIR=${designSystemWin}"
          # Never bake Linux /nix/store paths into Windows binaries: HostPaths resolves bundle-local
          # `<prefix>/lib/qt-6/{qml,plugins}` at runtime.
          "-DLCN_QT_QML_DIR="
          "-DLCN_QT_PLUGINS_DIR="
          "-DLCN_BUILD_HOST_PROGRAMS=${if hasHostPrograms then "ON" else "OFF"}"
          "-DLCN_BUILD_TESTS=${if tests then "ON" else "OFF"}"
        ]
        ++ lib.optional hasHostPrograms "-DLCN_MEMBER_DIR=${lcnMemberWin}";
      doCheck = false;
    };

  qtHostWin = buildHostWin { tests = false; } "lcn-qt-host-windows-programs";
  qtHostTestsWin = buildHostWin { tests = true; } "lcn-qt-host-windows-programs-tests";

  # 7. Optional live `logos-core-nim` Windows shared-host group E2E driver + mock_embedder.dll +
  #    evil_unlisted.dll (enabled automatically once WS6-1 supplies Windows `lcn_member` +
  #    `liblogos_runtime` + `logos-module-host`).
  qtHostSharedCoreE2EWin =
    if !hasCoreE2E then
      null
    else
      hostPkgsWin.stdenv.mkDerivation {
        pname = "lcn-qt-host-shared-core-e2e-windows";
        inherit version src;
        sourceRoot = "${src.name}/host/tests/core_e2e";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          lcnGenPkg
        ];
        buildInputs = [
          qtEmbedWin
          guardWin
          stubcheckWin
          liblogosRuntimeWin
          qt6Win.qtbase
          qt6Win.qtdeclarative
        ];
        dontWrapQtApps = true;
        preConfigure = ''
          mkdir -p "$TMPDIR/gen-inc"
          lcn-gen logos-runtime > "$TMPDIR/gen-inc/logos_runtime.h"
          cmakeFlagsArray+=(
            "-DLCN_RUNTIME_HDR_DIR=$TMPDIR/gen-inc"
          )
        '';
        cmakeFlags = qtCrossFlags ++ [
          "-DLCN_QT_VERSION=${qt6Win.qtbase.version}"
          "-DLCN_TYPES_DIR=${typesDir}"
          "-DLCN_BLAKE3_DIR=${blake3Dir}"
          "-DLCN_RUNTIME_LIB=${liblogosRuntimeWin}/lib/liblogos_runtime.dll.a"
          "-DLCN_EMBED_DIR=${qtEmbedWin}"
          "-DLCN_GUARD_DIR=${guardWin}"
          "-DLCN_STUBCHECK_DIR=${stubcheckWin}"
        ];
        doCheck = false;
        installPhase = ''
          mkdir -p $out/libexec/lcn-qt-host-core-e2e
          cp tst_qt_host_shared_core_e2e.exe libmock_embedder.dll libevil_unlisted.dll \
            $out/libexec/lcn-qt-host-core-e2e/
        '';
      };

  # Search roots for closed-set transitive PE runtime DLL collection (Qt 6.12.1 + MinGW UCRT
  # GCC 16.2.0 MCF runtime `libmcfgthread-2.dll`, `libstdc++-6.dll`, `libgcc_s_seh-1.dll`, etc.).
  dllSearchClosure = hostPkgs.closureInfo {
    rootPaths = [
      qt6Win.qtbase
      qt6Win.qtdeclarative
      qt6Win.qtsvg
      (lib.getBin hostPkgsWin.libjpeg)
      hostPkgsWin.stdenv.cc.cc.lib
      hostPkgsWin.windows.mcfgthreads
    ]
    ++ lib.optional hasHostPrograms lcnMemberWin
    ++ lib.optional (liblogosRuntimeWin != null) liblogosRuntimeWin;
  };

  # 8. Self-contained portable Windows Form B bundle (dereferenced, zero symlinks, closed-set DLLs).
  windowsFormBBundle =
    hostPkgs.runCommand "lcn-qt-host-windows-bundle-${version}"
      {
        nativeBuildInputs = [
          hostPkgs.python3
          hostPkgs.llvm
        ];
      }
      ''
        set -euo pipefail
        mkdir -p $out/bin $out/libexec/lcn-qt-host $out/lib/qt-6/plugins $out/lib/qt-6/qml $out/schema

        # Private zero-Qt adapter shim strictly under `libexec/lcn-qt-host/` (NEVER in `bin/`).
        cp -L ${qtHostWin}/libexec/lcn-qt-host/lcn_qml_adapter.dll $out/libexec/lcn-qt-host/

        ${lib.optionalString hasHostPrograms ''
          cp -L ${qtHostWin}/bin/lcn-qt-host.exe $out/bin/
          cp -L ${lcnMemberWin}/bin/lcn_member.dll $out/bin/
        ''}

        # Host & embed Form B test executables staged in `bin/` so they resolve Qt/MinGW DLLs
        # directly from their own application directory without ambient PATH.
        cp -L ${qtHostTestsWin}/libexec/lcn-qt-host-tests/*.exe $out/bin/
        cp -L ${qtEmbedTestsWin}/libexec/lcn-qt-embed-tests/*.exe $out/bin/
        cp -L ${stubcheckWin}/bin/lcn-viewstub.exe $out/bin/

        ${lib.optionalString hasCoreE2E ''
          cp -L ${qtHostSharedCoreE2EWin}/libexec/lcn-qt-host-core-e2e/tst_qt_host_shared_core_e2e.exe $out/bin/
          cp -L ${qtHostSharedCoreE2EWin}/libexec/lcn-qt-host-core-e2e/libmock_embedder.dll $out/libexec/lcn-qt-host/
          cp -L ${qtHostSharedCoreE2EWin}/libexec/lcn-qt-host-core-e2e/libevil_unlisted.dll $out/libexec/lcn-qt-host/
          cp -L ${logosModuleHostWin}/bin/logos-module-host.exe $out/bin/
          cp -L ${liblogosRuntimeWin}/bin/*.dll $out/bin/
        ''}

        # Stage Qt 6.12.1 plugins & QML modules needed by Form B views and tests.
        for pdir in ${qt6Win.qtbase}/lib/qt-6/plugins ${qt6Win.qtdeclarative}/lib/qt-6/plugins ${qt6Win.qtsvg}/lib/qt-6/plugins; do
          if [ -d "$pdir" ]; then
            for sub in platforms styles imageformats iconengines tls; do
              if [ -d "$pdir/$sub" ]; then
                mkdir -p "$out/lib/qt-6/plugins/$sub"
                cp -rL "$pdir/$sub"/* "$out/lib/qt-6/plugins/$sub/"
              fi
            done
          fi
        done
        if [ -d "${qt6Win.qtdeclarative}/lib/qt-6/qml" ]; then
          cp -rL ${qt6Win.qtdeclarative}/lib/qt-6/qml/* $out/lib/qt-6/qml/
        fi
        chmod -R u+w $out

        # Write qt.conf beside binaries so Qt locates bundle-local plugins & QML without registry/env.
        cat > $out/bin/qt.conf <<'EOF'
        [Paths]
        Prefix = ..
        Plugins = lib/qt-6/plugins
        QmlImports = lib/qt-6/qml
        EOF

        cp ${src}/schema/qt_view_config.cddl $out/schema/
        cp ${src}/tests/windows/run-form-b-win.ps1 $out/
        echo "${version} ${revision}" > $out/REVISION

        # Closed-set transitive PE import resolver: copy every non-OS DLL needed by any `.exe` or
        # `.dll` in `$out` into `$out/bin/` (never copying `lcn_qml_adapter.dll` into `bin/`).
        python3 - "${dllSearchClosure}/store-paths" "$out" <<'PY'
        import os, shutil, subprocess, sys
        from pathlib import Path

        store_paths_file, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
        bin_dir = out_dir / "bin"

        # Index all available DLLs across the Nix Windows cross closure (case-insensitive map).
        dll_index = {}
        for line in store_paths_file.read_text().splitlines():
            p = Path(line.strip())
            if not p.is_dir():
                continue
            for sub in ("bin", "lib"):
                d = p / sub
                if not d.is_dir():
                    continue
                for entry in d.iterdir():
                    if entry.is_file() and entry.name.lower().endswith(".dll"):
                        key = entry.name.lower()
                        if key not in dll_index:
                            dll_index[key] = entry

        def pe_imports(pe_path: Path):
            out = subprocess.check_output(
                ["llvm-readobj", "--coff-imports", str(pe_path)], text=True
            )
            imps = []
            for ln in out.splitlines():
                s = ln.strip()
                if s.startswith("Name: "):
                    imps.append(s[6:].strip())
            return imps

        visited = set()
        queue = [
            p for p in out_dir.rglob("*")
            if p.is_file() and p.suffix.lower() in (".exe", ".dll")
        ]
        copied = []
        while queue:
            cur = queue.pop(0)
            if cur in visited:
                continue
            visited.add(cur)
            for dll in pe_imports(cur):
                low = dll.lower()
                if low == "lcn_qml_adapter.dll":
                    continue
                dst = bin_dir / dll
                if any(p.name.lower() == low for p in bin_dir.glob("*.dll")):
                    continue
                if low in dll_index:
                    src_dll = dll_index[low]
                    dst = bin_dir / src_dll.name
                    shutil.copy2(src_dll, dst)
                    os.chmod(dst, 0o644)
                    copied.append(src_dll.name)
                    queue.append(dst)

        print(f"qt-host-windows-bundle: collected {len(copied)} transitive runtime DLL(s): {', '.join(sorted(copied))}")
        PY

        chmod -R u+w $out
      '';

  # 9. Build-time PE single-CRT, closed-set import, adapter-isolation, GUI subsystem, and PE
  #    export table gate [G1316, P6-C3, NC-P6-2, NC-P6-12].
  windowsUcrtGate =
    hostPkgs.runCommand "lcn-qt-host-windows-ucrt-gate"
      {
        nativeBuildInputs = [
          hostPkgs.python3
          hostPkgs.llvm
        ];
      }
      ''
        set -euo pipefail
        python3 - "${windowsFormBBundle}" "${if hasHostPrograms then "1" else "0"}" <<'PY'
        import re, subprocess, sys
        from pathlib import Path

        bundle = Path(sys.argv[1])
        has_host = sys.argv[2] == "1"
        bin_dir = bundle / "bin"
        adapter = bundle / "libexec/lcn-qt-host/lcn_qml_adapter.dll"

        errors = []
        def fail(msg):
            errors.append(msg)

        # 1. Verify zero symlinks in portable bundle.
        for p in bundle.rglob("*"):
            if p.is_symlink():
                fail(f"symlink found in portable bundle: {p}")

        # 2. Adapter isolation [STUB-FORMAT.md §1, NC-P6-2]: MUST sit in libexec/lcn-qt-host/,
        #    MUST be absent from bin/, and MUST import ZERO Qt DLLs.
        if not adapter.is_file():
            fail(f"missing {adapter}")
        if (bin_dir / "lcn_qml_adapter.dll").exists():
            fail("lcn_qml_adapter.dll MUST NOT be placed in bin/ (NC-P6-2)")

        # Known Windows OS system DLLs (never bundled).
        win_sys_dlls = {
            "advapi32.dll", "authz.dll", "bcrypt.dll", "bcryptprimitives.dll",
            "cfgmgr32.dll", "combase.dll", "comctl32.dll", "comdlg32.dll",
            "crypt32.dll", "d2d1.dll", "d3d11.dll", "d3d12.dll", "d3d9.dll",
            "dcomp.dll", "dnsapi.dll", "dwmapi.dll", "dwrite.dll", "dxgi.dll",
            "gdi32.dll", "imm32.dll", "iphlpapi.dll", "kernel32.dll", "mpr.dll",
            "mscms.dll", "ncrypt.dll", "netapi32.dll", "normaliz.dll", "ntdll.dll", "ole32.dll",
            "oleaut32.dll", "opengl32.dll", "powrprof.dll", "propsys.dll",
            "psapi.dll", "rpcrt4.dll", "runtimeobject.dll", "secur32.dll",
            "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll",
            "synchronization.dll", "ucrtbase.dll", "uiautomationcore.dll",
            "user32.dll", "userenv.dll", "uxtheme.dll", "version.dll",
            "winhttp.dll", "winmm.dll", "winspool.drv", "wldap32.dll",
            "ws2_32.dll", "wtsapi32.dll",
        }
        bundled_bin_dlls = {p.name.lower() for p in bin_dir.glob("*.dll")}

        def read_imports(pe: Path):
            out = subprocess.check_output(
                ["llvm-readobj", "--coff-imports", str(pe)], text=True
            )
            return [ln.strip()[6:].strip() for ln in out.splitlines() if ln.strip().startswith("Name: ")]

        def read_exports(pe: Path):
            out = subprocess.check_output(
                ["llvm-readobj", "--coff-exports", str(pe)], text=True
            )
            return set(re.findall(r"^\s*Name:\s*(\S+)\s*$", out, re.MULTILINE))

        def read_subsystem(pe: Path):
            out = subprocess.check_output(
                ["llvm-readobj", "--file-headers", str(pe)], text=True
            )
            m = re.search(r"Subsystem:\s*([A-Z0-9_]+)\s*\((0x[0-9a-fA-F]+)\)", out)
            return (m.group(1), m.group(2)) if m else ("UNKNOWN", "0x0")

        pe_files = sorted(
            p for p in bundle.rglob("*")
            if p.is_file() and p.suffix.lower() in (".exe", ".dll")
        )
        if not pe_files:
            fail("no PE files found in bundle")

        # 3. Single-CRT UCRT check + closed-set transitive PE import check across EVERY .exe/.dll!
        for pe in pe_files:
            imps = read_imports(pe)
            low_imps = [d.lower() for d in imps]
            if "msvcrt.dll" in low_imps:
                fail(f"{pe.relative_to(bundle)} imports forbidden msvcrt.dll (NC-P6-2)")
            for d in low_imps:
                if d.startswith("api-ms-win-") or d.startswith("ext-ms-win-"):
                    continue
                if d in win_sys_dlls or d in bundled_bin_dlls:
                    continue
                fail(f"{pe.relative_to(bundle)} imports unresolved non-OS DLL '{d}' not in bin/")

        # 4. Adapter must link ZERO Qt DLLs and export its 4 C symbols.
        adapter_imps = [d.lower() for d in read_imports(adapter)]
        for d in adapter_imps:
            if d.startswith("qt6"):
                fail(f"lcn_qml_adapter.dll imports Qt DLL '{d}' (violates single-image rule)")
        adapter_exps = read_exports(adapter)
        for sym in ("lcn_qml_adapter_bind_host", "lcn_qml_adapter_unbind_host",
                    "lcn_qml_adapter_init", "lcn_qml_adapter_destroy"):
            if sym not in adapter_exps:
                fail(f"lcn_qml_adapter.dll missing PE export '{sym}'")

        # 5. Confirm MCF GCC 16.2.0 thread runtime DLL is bundled alongside libstdc++-6 / libgcc_s_seh-1.
        for rt_dll in ("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libmcfgthread-2.dll"):
            if rt_dll not in bundled_bin_dlls:
                fail(f"missing expected GCC 16.2.0 MCF runtime DLL '{rt_dll}' in bin/")

        # 6. [P6-C3] Confirm PE Export Table retention on Form B executables!
        for test_exe in ("tst_form_b_registry.exe", "tst_form_b_trusted_dialog.exe"):
            tp = bin_dir / test_exe
            if not tp.is_file():
                fail(f"missing {test_exe}")
            else:
                exps = read_exports(tp)
                if "lcn_form_b_host_v1" not in exps:
                    fail(f"{test_exe} PE Export Table missing lcn_form_b_host_v1 (P6-C3)")

        if has_host:
            host_exe = bin_dir / "lcn-qt-host.exe"
            if not host_exe.is_file():
                fail("missing bin/lcn-qt-host.exe")
            else:
                exps = read_exports(host_exe)
                for sym in ("lcn_form_b_host_v1", "lcn_trusted_qt_host_v1"):
                    if sym not in exps:
                        fail(f"lcn-qt-host.exe PE Export Table missing '{sym}' (P6-C3)")
                sub_name, sub_hex = read_subsystem(host_exe)
                if sub_hex.lower() != "0x2":
                    fail(f"lcn-qt-host.exe subsystem is {sub_name} ({sub_hex}), expected IMAGE_SUBSYSTEM_WINDOWS_GUI (0x2)")

        if errors:
            for e in errors:
                print(f"FAIL: {e}", file=sys.stderr)
            sys.exit(1)

        summary = (
            f"qt-host-windows-ucrt-gate: PASS ({len(pe_files)} PE binaries, zero msvcrt.dll, "
            f"closed-set transitive imports OK, adapter isolated & Qt-free, "
            f"PE exports verified [has_host={int(has_host)}])"
        )
        print(summary)
        Path("${builtins.placeholder "out"}").write_text(summary + "\n")
        PY
      '';

  # 10. Single-image check on Windows `LcnQt::embed` archive (`liblcn_qt_embed.a`).
  windowsSingleImageCheck =
    hostPkgs.runCommand "lcn-qt-host-windows-single-image"
      {
        nativeBuildInputs = [ hostPkgsWin.stdenv.cc.bintools.bintools ];
      }
      ''
        set -euo pipefail
        archive=${qtEmbedWin}/lib/liblcn_qt_embed.a
        targets=${qtEmbedWin}/lib/cmake/LcnQtEmbed/LcnQtEmbedTargets.cmake

        if ${hostPkgsWin.stdenv.cc.bintools.targetPrefix}nm "$archive" \
            | grep -E 'trustDialog|installWindowGuard|installSandbox|setEmbedderNames|refuseDrops'; then
          echo "FAIL: Windows liblcn_qt_embed.a references static LcnQt::guard/guard_widgets symbols" >&2
          exit 1
        fi
        if grep -E 'LcnQt::guard([^_]|$|_widgets)' "$targets"; then
          echo "FAIL: Windows LcnQtEmbedTargets.cmake links static LcnQt::guard or LcnQt::guard_widgets" >&2
          exit 1
        fi
        grep -q 'LcnQt::guard_headers' "$targets"
        ${lib.optionalString hasCoreE2E ''
          mock_dll=${qtHostSharedCoreE2EWin}/libexec/lcn-qt-host-core-e2e/libmock_embedder.dll
          if ${hostPkgsWin.stdenv.cc.bintools.targetPrefix}nm "$mock_dll" 2>/dev/null \
              | grep -E 'trustDialog|installWindowGuard|installSandbox|setEmbedderNames|refuseDrops|qml_register_types_Logos_'; then
            echo "FAIL: Windows libmock_embedder.dll links second copy of LcnQt::guard or Logos::DesignSystem" >&2
            exit 1
          fi
        ''}
        echo "qt-host-windows-single-image: Windows LcnQt::embed links LcnQt::guard_headers only" | tee $out
      '';
in
{
  inherit
    stubcheckWin
    guardWin
    designSystemWin
    viewKitQmlWin
    qtEmbedWin
    qtEmbedTestsWin
    qtHostWin
    qtHostTestsWin
    qtHostSharedCoreE2EWin
    windowsFormBBundle
    windowsUcrtGate
    windowsSingleImageCheck
    ;
}
