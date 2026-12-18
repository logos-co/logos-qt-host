#pragma once
// HostPaths.hpp: pre-sandbox bundle-local Qt path resolution, sandbox read-only allowlist
// construction, and beside-program embedder display name lookup [B1 §0.3, B1-C4, Q2-C4, G1153].
//
// Pure C++17 + POSIX, zero Qt dependency.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::qt_host {

struct ResolvedHostPaths {
    std::string exeDir;
    std::string prefixDir;
    std::string appLibDir;
    std::string adapterDir;
    std::string adapterPath;
    std::string resolvedQmlDir;
    std::string resolvedPluginsDir;
    bool isMacBundle = false;
    bool usingBundleQml = false;
    bool usingBundlePlugins = false;
};

// Resolves bundle-local Qt QML/plugin dirs, `appLibDir`, and adapter paths from the canonical
// executable path `selfPath`, strictly BEFORE `lcn_member_sandbox` [B1-C4, B1 §0.3 #1].
//
// Bundle layouts checked on disk:
//   - macOS `.app` bundle (`.../X.app/Contents/MacOS/<exe>`):
//       `<Contents>/Resources/qt/qml` and `<Contents>/PlugIns`
//   - Portable Linux/prefix layout (`<prefix>/bin/<exe>`):
//       `<prefix>/lib/qt-6/qml` and `<prefix>/lib/qt-6/plugins`
//
// Falls back to `fallbackQmlDir` / `fallbackPluginsDir` ONLY for whichever directory does not
// exist locally inside the bundle.
ResolvedHostPaths resolveHostPaths(
    const std::string& selfPath, std::string_view fallbackQmlDir, std::string_view fallbackPluginsDir);

// Builds minimal, canonicalized, deduplicated `extra.read_only` entries for `--sandbox`
// [Q2-C4, B1-C4]. Includes ONLY `adapterDir`, `appLibDir`, `resolvedQmlDir`, `resolvedPluginsDir`
// (plus `/Library/Fonts` on macOS). NEVER reads ambient `QML_IMPORT_PATH` / `QML2_IMPORT_PATH` /
// `QT_PLUGIN_PATH`, NEVER includes `"/nix/store"`, and skips OS roots already granted by sandbox.
std::vector<std::string> buildSandboxExtraReadOnly(const ResolvedHostPaths& paths);

// Reads an optional one-line embedder display name beside the program under the G1153 rule
// (NEVER from argv, env, or daemon configuration) [B1 §0.3 #2]:
//   - Inside macOS `.app` bundle (`.../X.app/Contents/MacOS/<exe>`):
//       1) `<Contents>/Resources/embedder-name.txt`
//       2) `CFBundleDisplayName` (or `CFBundleName`) from `<Contents>/Info.plist`
//   - Outside a bundle: `<exeDir>/embedder-name.txt`
// Returns `std::nullopt` when absent or malformed (caller falls back to default host name).
std::optional<std::string> resolveBesideEmbedderName(const std::string& selfPath);

// Exposed for unit testing: extracts `CFBundleDisplayName` (preferred) or `CFBundleName` from an
// XML macOS `Info.plist` document and validates it as one-line text (1..128 UTF-8 bytes).
std::optional<std::string> parseMacInfoPlistDisplayName(std::string_view xmlText);

}  // namespace lcn::qt_host
