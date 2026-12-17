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
    {
      tests,
      sanitize ? false,
    }:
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
      # ASan and UBSan on the library and its tests (plan §6); Qt itself is not instrumented. Through
      # the compiler wrapper, as the C core's sanitizer check (packages.nix): a cmakeFlags entry is
      # split at its spaces.
      env = hostPkgs.lib.optionalAttrs sanitize {
        NIX_CFLAGS_COMPILE = "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer";
        NIX_CFLAGS_LINK = "-fsanitize=address,undefined";
      };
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
        ${hostPkgs.lib.optionalString sanitize ''
          # Leaks are not asked: Qt's own caches and plugins are held to the end of the process.
          export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        ''}
        ctest --output-on-failure
        runHook postCheck
      '';
    };
  guard = buildWith { tests = false; } "lcn-qt-guard";

  # A consumer of the installed package (find_package(LcnQtGuard)): each target links, and a call runs.
  # A program that links only LcnQt::guard, as a view host, links no Qt Widgets (G1159): Qt loads a
  # library's resources with it, and each is a qrc: address a view can load.
  consumer = hostPkgs.stdenv.mkDerivation {
    pname = "lcn-qt-guard-consumer";
    inherit version;
    dontUnpack = true;
    nativeBuildInputs = [
      hostPkgs.cmake
      hostPkgs.ninja
    ];
    buildInputs = [
      guard
      qt6.qtbase
      qt6.qtdeclarative
    ];
    dontWrapQtApps = true;
    configurePhase = ''
      mkdir s
      cat >s/CMakeLists.txt <<'EOF'
      cmake_minimum_required(VERSION 3.21)
      project(consumer LANGUAGES CXX)
      set(CMAKE_CXX_STANDARD 17)
      set(CMAKE_CXX_STANDARD_REQUIRED ON)
      find_package(LcnQtGuard CONFIG REQUIRED)
      add_executable(uses_guard uses_guard.cpp)
      target_link_libraries(uses_guard PRIVATE LcnQt::guard_widgets)
      add_executable(uses_view_host uses_view_host.cpp)
      target_link_libraries(uses_view_host PRIVATE LcnQt::guard)
      add_library(uses_headers MODULE uses_headers.cpp)
      target_link_libraries(uses_headers PRIVATE LcnQt::guard_headers)
      EOF
      cat >s/uses_guard.cpp <<'EOF'
      #include <lcn/qt/Embedder.h>
      #include <lcn/qt/QmlSandbox.h>
      #include <lcn/qt/TrustedDialog.h>
      #include <lcn/qt/ViewResources.h>
      #include <cstdio>
      int main(int argc, char** argv)
      {
          // A call, not the function's address: a compiler folds `&f != nullptr` to true, and then
          // the linker takes no object of the library for it. trustDialog(nullptr) returns nullptr.
          const bool linked = lcn::qt::trustDialog(nullptr) == nullptr;
          const auto v = lcn::qt::resources::checkFolder(argc > 1 ? argv[1] : ".");
          std::printf("refused=%d linked=%d\n", int(v.refused()), int(linked));
          return 0;
      }
      EOF
      cat >s/uses_view_host.cpp <<'EOF'
      #include <lcn/qt/QmlSandbox.h>
      #include <lcn/qt/ViewResources.h>
      #include <lcn/qt/ViewWindows.h>
      #include <cstdio>
      int main(int argc, char** argv)
      {
          lcn::qt::sandbox::detail::nameViewWindow(nullptr);  // returns at once
          const auto v = lcn::qt::resources::checkFolder(argc > 1 ? argv[1] : ".");
          std::printf("refused=%d linked=%d\n", int(v.refused()), 1);
          return 0;
      }
      EOF
      cat >s/uses_headers.cpp <<'EOF'
      #include <lcn/qt/RefusedModulesInterceptor.h>
      lcn::qt::sandbox::RefusedModulesInterceptor* make() { return new lcn::qt::sandbox::RefusedModulesInterceptor({}, QStringLiteral("a consumer")); }
      EOF
      cmake -S s -B b -G Ninja
    '';
    buildPhase = "cmake --build b";
    installPhase = ''
      mkdir -p empty
      b/uses_guard empty | tee out
      grep -qx 'refused=0 linked=1' out
      b/uses_view_host empty | tee out-view-host
      grep -qx 'refused=0 linked=1' out-view-host
      # No Qt Widgets on the view host's link line (in any platform's spelling), nor a symbol of it. The
      # control: the same two tests find both in uses_guard, which links LcnQt::guard_widgets.
      widgetsLib='Qt6?Widgets|QtWidgets|Qt6?QuickWidgets|QtQuickWidgets'
      widgetsSym='QWidget|QApplication|QDialog|QQuickWidget'
      # (grep reads all its input: with pipefail, -q would fail the pipe when nm still writes.)
      ninja -C b -t commands uses_guard | tail -n 1 | grep -E "$widgetsLib" > /dev/null
      nm -u b/uses_guard | grep -E "$widgetsSym" > /dev/null
      ninja -C b -t commands uses_view_host | tail -n 1 > link-view-host
      if grep -E "$widgetsLib" link-view-host; then
        echo "uses_view_host links Qt Widgets" >&2; exit 1
      fi
      if nm -u b/uses_view_host | grep -E "$widgetsSym"; then
        echo "uses_view_host needs a Qt Widgets symbol" >&2; exit 1
      fi
      # Each object of LcnQt::guard's archive, not only those this program takes [Fable's second code
      # review §7]: a later call into another object would bring it in. The control: the widgets archive.
      nm -u ${guard}/lib/liblcn_qt_guard_widgets.a | grep -E "$widgetsSym" > /dev/null
      if nm -u ${guard}/lib/liblcn_qt_guard.a | grep -E "$widgetsSym"; then
        echo "an object of liblcn_qt_guard.a needs a Qt Widgets symbol" >&2; exit 1
      fi
      echo "view host: no Qt Widgets" | tee -a out
      mkdir -p $out
      cp out out-view-host link-view-host $out/
    '';
  };
in
{
  inherit guard consumer;
  guardTests = buildWith { tests = true; } "lcn-qt-guard-tests";
  # Linux only, as the repository's other sanitizer check.
  guardSanitized =
    if hostPkgs.stdenv.isLinux then
      buildWith {
        tests = true;
        sanitize = true;
      } "lcn-qt-guard-sanitized"
    else
      null;

  # clang-tidy on the library's sources with guard/.clang-tidy's checks, as errors (Linux, as the C
  # library's tidy). Built first, so the sources' moc files exist.
  guardTidy =
    if hostPkgs.stdenv.isLinux then
      hostPkgs.stdenv.mkDerivation {
        pname = "lcn-qt-guard-tidy";
        inherit version src;
        sourceRoot = "${src.name}/guard";
        nativeBuildInputs = [
          hostPkgs.cmake
          hostPkgs.ninja
          hostPkgs.clang-tools
        ];
        buildInputs = [
          qt6.qtbase
          qt6.qtdeclarative
        ];
        dontWrapQtApps = true;
        cmakeFlags = [
          "-DLCN_QT_VERSION=${qt6.qtbase.version}"
          "-DLCN_QML_IMPORTS_DIR=${qmlImportsDir}"
          "-DLCN_BUILD_TESTS=OFF"
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
        ];
        installPhase = ''
          cd ..
          files=$(ls src/*.cpp)
          clang-tidy -p build --quiet $files
          mkdir -p $out
          echo "guard tidy: $(echo $files | wc -w) files, no finding" | tee $out/result
        '';
      }
    else
      null;
}
