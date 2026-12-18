// tst_host_paths.cpp: unit tests for pre-sandbox bundle-local Qt path resolution, sandbox
// `extra.read_only` allowlist hygiene, and beside-program `embedder-name.txt` / macOS
// `Info.plist` display-name resolution [B1-C4, B1 §0.3, Q2-C4, G1153].

#include "HostPaths.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_host_paths.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

void writeText(const fs::path& p, std::string_view text)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(text.data(), static_cast<std::streamsize>(text.size()));
}

bool containsPath(const std::vector<std::string>& list, const std::string& target)
{
    return std::find(list.begin(), list.end(), target) != list.end();
}

}  // namespace

int main()
{
    char tmpl[] = "/tmp/lcn_host_paths_XXXXXX";
    char* rawRoot = ::mkdtemp(tmpl);
    CHECK(rawRoot != nullptr);
    if (!rawRoot) return 1;
    const fs::path root = fs::canonical(rawRoot);

    // 1. Portable Linux / prefix layout: `<prefix>/bin/lcn-qt-view-host` with bundle-local
    //    `<prefix>/lib`, `<prefix>/lib/qt-6/qml`, `<prefix>/lib/qt-6/plugins`, and
    //    `<prefix>/libexec/lcn-qt-host`. MUST prefer bundle-local dirs and NEVER include
    //    fallback dirs or ambient `QML_IMPORT_PATH` / `QML2_IMPORT_PATH` / `QT_PLUGIN_PATH`.
    {
        const fs::path prefix = root / "portable";
        const fs::path binDir = prefix / "bin";
        const fs::path libDir = prefix / "lib";
        const fs::path qmlDir = libDir / "qt-6/qml";
        const fs::path pluginsDir = libDir / "qt-6/plugins";
        const fs::path adapterDir = prefix / "libexec/lcn-qt-host";
        const fs::path fallbackQml = root / "fake-nix-store/qml";
        const fs::path fallbackPlugins = root / "fake-nix-store/plugins";
        const fs::path ambientQml = root / "ambient-qml";
        const fs::path ambientPlugins = root / "ambient-plugins";

        fs::create_directories(binDir);
        fs::create_directories(qmlDir);
        fs::create_directories(pluginsDir);
        fs::create_directories(adapterDir);
        fs::create_directories(fallbackQml);
        fs::create_directories(fallbackPlugins);
        fs::create_directories(ambientQml);
        fs::create_directories(ambientPlugins);

        // Pollute ambient env vars to confirm `buildSandboxExtraReadOnly` ignores them [B1-C4].
        ::setenv("QML_IMPORT_PATH", ambientQml.c_str(), 1);
        ::setenv("QML2_IMPORT_PATH", ambientQml.c_str(), 1);
        ::setenv("QT_PLUGIN_PATH", ambientPlugins.c_str(), 1);

        const auto resolved = lcn::qt_host::resolveHostPaths(
            (binDir / "lcn-qt-view-host").string(), fallbackQml.string(), fallbackPlugins.string());

        CHECK(!resolved.isMacBundle);
        CHECK(resolved.usingBundleQml);
        CHECK(resolved.usingBundlePlugins);
        CHECK(resolved.exeDir == binDir.string());
        CHECK(resolved.prefixDir == prefix.string());
        CHECK(resolved.appLibDir == libDir.string());
        CHECK(resolved.adapterDir == adapterDir.string());
        CHECK(resolved.resolvedQmlDir == qmlDir.string());
        CHECK(resolved.resolvedPluginsDir == pluginsDir.string());

        const auto extraRo = lcn::qt_host::buildSandboxExtraReadOnly(resolved);
        CHECK(containsPath(extraRo, fs::canonical(adapterDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(libDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(qmlDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(pluginsDir).string()));
        CHECK(!containsPath(extraRo, fs::canonical(fallbackQml).string()));
        CHECK(!containsPath(extraRo, fs::canonical(fallbackPlugins).string()));
        CHECK(!containsPath(extraRo, fs::canonical(ambientQml).string()));
        CHECK(!containsPath(extraRo, fs::canonical(ambientPlugins).string()));
        CHECK(!containsPath(extraRo, "/nix/store"));

        ::unsetenv("QML_IMPORT_PATH");
        ::unsetenv("QML2_IMPORT_PATH");
        ::unsetenv("QT_PLUGIN_PATH");
    }

    // 2. Fallback behavior when bundle-local Qt dirs do NOT exist: falls back to compile-time
    //    defaults, still ignores ambient `QML_IMPORT_PATH`, and still includes `appLibDir` when
    //    present on disk.
    {
        const fs::path prefix = root / "dev-prefix";
        const fs::path binDir = prefix / "bin";
        const fs::path libDir = prefix / "lib";
        const fs::path adapterDir = prefix / "libexec/lcn-qt-host";
        const fs::path fallbackQml = root / "fallback-qt/qml";
        const fs::path fallbackPlugins = root / "fallback-qt/plugins";
        const fs::path ambientQml = root / "ambient-dev-qml";

        fs::create_directories(binDir);
        fs::create_directories(libDir);
        fs::create_directories(adapterDir);
        fs::create_directories(fallbackQml);
        fs::create_directories(fallbackPlugins);
        fs::create_directories(ambientQml);

        ::setenv("QML_IMPORT_PATH", ambientQml.c_str(), 1);
        const auto resolved = lcn::qt_host::resolveHostPaths(
            (binDir / "lcn-qt-host").string(), fallbackQml.string(), fallbackPlugins.string());

        CHECK(!resolved.isMacBundle);
        CHECK(!resolved.usingBundleQml);
        CHECK(!resolved.usingBundlePlugins);
        CHECK(resolved.resolvedQmlDir == fallbackQml.string());
        CHECK(resolved.resolvedPluginsDir == fallbackPlugins.string());

        const auto extraRo = lcn::qt_host::buildSandboxExtraReadOnly(resolved);
        CHECK(containsPath(extraRo, fs::canonical(adapterDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(libDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(fallbackQml).string()));
        CHECK(containsPath(extraRo, fs::canonical(fallbackPlugins).string()));
        CHECK(!containsPath(extraRo, fs::canonical(ambientQml).string()));
        ::unsetenv("QML_IMPORT_PATH");
    }

    // 3. macOS `.app` bundle layout (`Demo.app/Contents/MacOS/lcn-qt-host`):
    //    `<Contents>/Resources/qt/qml`, `<Contents>/PlugIns`, `<Contents>/Frameworks`.
    {
        const fs::path contents = root / "Demo.app/Contents";
        const fs::path macosDir = contents / "MacOS";
        const fs::path frameworksDir = contents / "Frameworks";
        const fs::path qmlDir = contents / "Resources/qt/qml";
        const fs::path pluginsDir = contents / "PlugIns";
        const fs::path fallbackQml = root / "mac-fallback/qml";
        const fs::path fallbackPlugins = root / "mac-fallback/plugins";

        fs::create_directories(macosDir);
        fs::create_directories(frameworksDir);
        fs::create_directories(qmlDir);
        fs::create_directories(pluginsDir);
        fs::create_directories(fallbackQml);
        fs::create_directories(fallbackPlugins);

#if defined(__APPLE__)
        writeText(frameworksDir / "liblcn_qml_adapter.dylib", "");
#else
        writeText(frameworksDir / "liblcn_qml_adapter.so", "");
#endif

        const auto resolved = lcn::qt_host::resolveHostPaths(
            (macosDir / "lcn-qt-host").string(), fallbackQml.string(), fallbackPlugins.string());

        CHECK(resolved.isMacBundle);
        CHECK(resolved.usingBundleQml);
        CHECK(resolved.usingBundlePlugins);
        CHECK(resolved.appLibDir == frameworksDir.string());
        CHECK(resolved.adapterDir == frameworksDir.string());
        CHECK(resolved.resolvedQmlDir == qmlDir.string());
        CHECK(resolved.resolvedPluginsDir == pluginsDir.string());

        const auto extraRo = lcn::qt_host::buildSandboxExtraReadOnly(resolved);
        CHECK(containsPath(extraRo, fs::canonical(frameworksDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(qmlDir).string()));
        CHECK(containsPath(extraRo, fs::canonical(pluginsDir).string()));
        CHECK(!containsPath(extraRo, fs::canonical(fallbackQml).string()));
        CHECK(!containsPath(extraRo, fs::canonical(fallbackPlugins).string()));
    }

    // 4. Beside-program `embedder-name.txt` (G1153) outside a bundle:
    //    valid one-line name (with optional trailing LF), malformed/control/bidi/FIFO rejected.
    {
        const fs::path binDir = root / "embedder-bin";
        fs::create_directories(binDir);
        const std::string selfExe = (binDir / "lcn-qt-host").string();

        // Absent -> std::nullopt.
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // Valid name with trailing LF.
        writeText(binDir / "embedder-name.txt", "Logos Shell\n");
        const auto okName = lcn::qt_host::resolveBesideEmbedderName(selfExe);
        CHECK(okName.has_value() && *okName == "Logos Shell");

        // Valid name without trailing LF.
        writeText(binDir / "embedder-name.txt", "Logos Desktop");
        const auto okNoLf = lcn::qt_host::resolveBesideEmbedderName(selfExe);
        CHECK(okNoLf.has_value() && *okNoLf == "Logos Desktop");

        // Multiline -> rejected.
        writeText(binDir / "embedder-name.txt", "Line One\nLine Two\n");
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // Trailing CRLF -> rejected (`\r` is a C0 control).
        writeText(binDir / "embedder-name.txt", "Logos\r\n");
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // Bidi RLO (U+202E = E2 80 AE) -> rejected.
        writeText(binDir / "embedder-name.txt", "Logos \xE2\x80\xAE" "evil\n");
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // Empty -> rejected.
        writeText(binDir / "embedder-name.txt", "\n");
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // Oversized (>128 bytes) -> rejected.
        writeText(binDir / "embedder-name.txt", std::string(129u, 'A') + "\n");
        CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());

        // FIFO in place of `embedder-name.txt` MUST NOT block and MUST return std::nullopt.
        fs::remove(binDir / "embedder-name.txt");
        if (::mkfifo((binDir / "embedder-name.txt").c_str(), 0600) == 0) {
            CHECK(!lcn::qt_host::resolveBesideEmbedderName(selfExe).has_value());
            fs::remove(binDir / "embedder-name.txt");
        }
    }

    // 5. macOS `.app` bundle `embedder-name.txt` + `Info.plist` display-name resolution.
    {
        const fs::path contents = root / "Shell.app/Contents";
        const fs::path macosDir = contents / "MacOS";
        const fs::path resourcesDir = contents / "Resources";
        fs::create_directories(macosDir);
        fs::create_directories(resourcesDir);
        const std::string selfExe = (macosDir / "lcn-qt-host").string();

        // Info.plist with CFBundleName only.
        writeText(contents / "Info.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "  <key>CFBundleName</key>\n"
            "  <string>Logos &amp; Core</string>\n"
            "</dict></plist>\n");
        const auto fromBundleName = lcn::qt_host::resolveBesideEmbedderName(selfExe);
        CHECK(fromBundleName.has_value() && *fromBundleName == "Logos & Core");

        // CFBundleDisplayName takes precedence over CFBundleName.
        writeText(contents / "Info.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "  <key>CFBundleName</key><string>InternalName</string>\n"
            "  <key>CFBundleDisplayName</key><string>Logos App</string>\n"
            "</dict></plist>\n");
        const auto fromDisplayName = lcn::qt_host::resolveBesideEmbedderName(selfExe);
        CHECK(fromDisplayName.has_value() && *fromDisplayName == "Logos App");

        // `Contents/Resources/embedder-name.txt` takes precedence over `Info.plist`.
        writeText(resourcesDir / "embedder-name.txt", "Override Shell\n");
        const auto fromResourcesTxt = lcn::qt_host::resolveBesideEmbedderName(selfExe);
        CHECK(fromResourcesTxt.has_value() && *fromResourcesTxt == "Override Shell");

        // Direct `parseMacInfoPlistDisplayName` rejects bidi/control characters.
        CHECK(!lcn::qt_host::parseMacInfoPlistDisplayName(
                   "<dict><key>CFBundleDisplayName</key><string>Bad\nName</string></dict>")
                   .has_value());
        CHECK(!lcn::qt_host::parseMacInfoPlistDisplayName(
                   "<dict><key>CFBundleDisplayName</key><string>Bad\xE2\x80\xAE" "Name</string></dict>")
                   .has_value());
    }

    std::error_code ec;
    fs::remove_all(root, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_host_paths: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_host_paths: all checks passed\n");
    return 0;
}
