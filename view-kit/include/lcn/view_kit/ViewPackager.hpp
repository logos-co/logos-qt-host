#pragma once
// ViewPackager.hpp: view module declaration validation, deterministic format-1 stub emission,
// `view.cbor` + `qt_view.config` staging, `manifest.edn` generation, and multi-module
// `merge-manifest` for `lcn-pkg` & D1 integration [G1211, G1215, Q5-C1, Q5-C5].
// Pure C++17 + C11, zero Qt dependency.

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::view_kit {

struct ViewPlatformInfo {
    std::string stubPlatform;   // e.g. "darwin-arm64"
    std::string variantId;      // e.g. "darwin-aarch64" [G73]
    std::string os;             // e.g. "darwin"
    std::string architecture;   // e.g. "aarch64"
    std::string dylibExt;       // e.g. "dylib"
    int stubPlatformEnum = 0;   // lcn_vs_platform_t
};

bool resolveViewPlatform(std::string_view name, ViewPlatformInfo& out);
std::string defaultHostStubPlatform();

struct ViewStageOptions {
    std::string packageName;
    std::string version;
    std::string moduleName;
    std::string qmlDir;
    std::string entry = "Main.qml";
    std::string title;
    std::optional<std::string> icon;
    std::uint8_t stubFormat = 1u;
    std::string schemaCddlPath;
    std::vector<std::string> platforms;      // empty => current host platform
    std::vector<std::string> permissions;    // empty => {"display", "host-ambient"}
    std::vector<std::string>
        requiresHex;    // deterministic CBOR hex of logos.schema_commitment[=single|all-runtime-visible]
    std::set<std::string> extraQmlModules;
    bool tests = false;
    std::string outDir;
};

struct MergeManifestOptions {
    std::string backendStageDir;  // from `lcn-pkg pack --stage-only` (contains manifest.cbor + variants/)
    std::string viewStageDir;     // from `lcn-view-kit stage` (contains view-stage.cbor + variants/)
    std::string outDir;
};

// Stages a validated view module package tree (`manifest.edn`, `view-stage.cbor`, and
// `variants/<vid>/{lib,config,<module>}/...`). Fails closed on any QML, resource, symlink,
// metadata, stub, or declaration error.
bool stageViewPackage(const ViewStageOptions& opts, std::string& err);

// Merges a backend module stage (`manifest.cbor`) with a view module stage (`view-stage.cbor`)
// into a combined multi-module `manifest.edn` + `variants/` tree ready for `lcn-pkg manifest build`
// [G1215, Q5-C5]. Fails closed on mismatched (variant id, platform) sets, duplicate modules/IDs/paths,
// or any module-binary placed inside `<view_module>/`.
bool mergeManifestStages(const MergeManifestOptions& opts, std::string& err);

}  // namespace lcn::view_kit
