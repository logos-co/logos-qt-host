#include <lcn/view_kit/CborWriter.hpp>
#include <lcn/view_kit/ViewPackager.hpp>

#include "CborMin.hpp"
#include "QtViewConfigRoots.hpp"
#include "ViewFiles.hpp"

#include <lcn/viewstub.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

std::string makeTempDir()
{
    char tmpl[] = "/tmp/lcn_view_pkg_test_XXXXXX";
    char* p = ::mkdtemp(tmpl);
    if (p == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        std::exit(2);
    }
    char realBuf[PATH_MAX];
    if (::realpath(p, realBuf) != nullptr) return std::string(realBuf);
    return std::string(p);
}

void writeFile(const std::string& path, std::string_view content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void writeBytes(const std::string& path, const std::vector<std::uint8_t>& data)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::string readText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Valid minimal 1x1 PNG with 13-byte IHDR chunk (width=1, height=1).
std::vector<std::uint8_t> minimalPng()
{
    return {
        0x89u,
        'P',
        'N',
        'G',
        0x0Du,
        0x0Au,
        0x1Au,
        0x0Au,  // signature
        0x00u,
        0x00u,
        0x00u,
        0x0Du,                        // IHDR len = 13
        'I',
        'H',
        'D',
        'R',                                // chunk type
        0x00u,
        0x00u,
        0x00u,
        0x01u,                        // width = 1
        0x00u,
        0x00u,
        0x00u,
        0x01u,                        // height = 1
        0x08u,
        0x02u,
        0x00u,
        0x00u,
        0x00u,                 // depth/color/comp/filter/interlace
        0x90u,
        0x77u,
        0x53u,
        0xDEu,                        // CRC
    };
}

void testStageFourPlatforms()
{
    const std::string work = makeTempDir();
    const std::string qmlDir = work + "/qml";
    ::mkdir(qmlDir.c_str(), 0755);
    writeFile(qmlDir + "/Main.qml",
        "import QtQuick\nimport Logos.ViewKit\nItem { width: 200; height: 100; ViewTextField {} }\n");
    writeBytes(qmlDir + "/icon.png", minimalPng());

    lcn::view_kit::ViewStageOptions opts;
    opts.packageName = "demo-view-pkg";
    opts.version = "0.1.0";
    opts.moduleName = "demo_view";
    opts.qmlDir = qmlDir;
    opts.entry = "Main.qml";
    opts.title = "Demo View";
    opts.icon = std::string("icon.png");
    opts.schemaCddlPath = LCN_SCHEMA_CDDL_PATH;
    opts.platforms = {"linux-x86_64", "linux-aarch64", "darwin-arm64", "windows-x86_64"};
    opts.outDir = work + "/stage";

    std::string err;
    expect(lcn::view_kit::stageViewPackage(opts, err), ("stageViewPackage failed: " + err).c_str());

    // Verify manifest.edn uses exact Q5-C1 literals and 4-key logos.schema_commitment (NO schema_subtree_root,
    // NO default_artifact, NO live_reconfiguration, darwin-aarch64 [G73]).
    const std::string edn = readText(opts.outDir + "/manifest.edn");
    expect(edn.find(lcn::qt_host::kQtViewConfigCommitmentModel) != std::string::npos, "Q5-C1 commitment_model");
    expect(edn.find(lcn::qt_host::kQtViewConfigHashProfile) != std::string::npos, "Q5-C1 hash_profile");
    expect(edn.find(lcn::qt_host::kQtViewConfigHashSuite) != std::string::npos, "Q5-C1 hash_suite");
    expect(edn.find(lcn::qt_host::kQtViewConfigSchemaRootHex) != std::string::npos, "schema_root hex");
    expect(edn.find("schema_subtree_root") == std::string::npos, "manifest.edn has NO schema_subtree_root [Q5-C1]");
    expect(edn.find("default_artifact") == std::string::npos, "manifest.edn has NO default_artifact");
    expect(edn.find("live_reconfiguration") == std::string::npos, "manifest.edn has NO live_reconfiguration");
    expect(edn.find("primary_contract") == std::string::npos, "manifest.edn has NO primary_contract");
    expect(edn.find("\"darwin-aarch64\"") != std::string::npos, "darwin-aarch64 variant id [G73]");
    expect(edn.find("\"logos-core-nim.display\"") != std::string::npos, "requests display permission");
    expect(edn.find("\"logos-core-nim.host-ambient\"") != std::string::npos, "requests host-ambient permission");

    // Verify staged view folder validates with host's ViewFiles::validateViewResourceFolder.
    const auto vf = lcn::qt_host::validateViewResourceFolder(opts.outDir + "/variants/linux-x86_64/demo_view");
    expect(vf.ok(), "staged linux-x86_64/demo_view passes validateViewResourceFolder");
    if (vf.ok()) {
        expect(vf.value->iconWidth == 1u && vf.value->iconHeight == 1u, "PNG icon IHDR verified");
    }

    // Verify all 4 stubs exist and match liblcn_viewstub byte-for-byte.
    struct ExpectStub {
        const char* vid;
        const char* rel;
        lcn_vs_platform plat;
    };
    const ExpectStub checks[] = {
        {"linux-x86_64", "lib/libdemo_view.view.so", LCN_VS_LINUX_X86_64},
        {"linux-aarch64", "lib/libdemo_view.view.so", LCN_VS_LINUX_AARCH64},
        {"darwin-aarch64", "lib/libdemo_view.view.dylib", LCN_VS_DARWIN_ARM64},
        {"windows-x86_64", "lib/libdemo_view.view.dll", LCN_VS_WINDOWS_X86_64},
    };
    for (const auto& c : checks) {
        std::vector<std::uint8_t> want(LCN_VS_MAX_SIZE);
        std::size_t wantLen = 0;
        char vsErr[256] = {};
        expect(
            lcn_vs_emit("demo_view", LCN_VS_FORMAT_1, c.plat, want.data(), want.size(), &wantLen, vsErr, sizeof vsErr)
                == 0,
            "lcn_vs_emit");
        want.resize(wantLen);
        const std::string gotText = readText(opts.outDir + "/variants/" + c.vid + "/" + c.rel);
        expect(gotText.size() == want.size()
                && std::equal(want.begin(), want.end(), reinterpret_cast<const std::uint8_t*>(gotText.data())),
            "staged stub matches emitter byte-for-byte");
    }

    // Verify `--requires` emits PM §4 `provider_requirement` with required `cardinality` ("single" default
    // and explicit "all-runtime-visible") and rejects invalid/conflicting cardinalities.
    auto makeCommitHex = [&](std::uint8_t fillByte) -> std::string {
        lcn::view_kit::Bytes root(32u, fillByte);
        lcn::view_kit::Bytes cm;
        std::string cerr;
        expect(lcn::view_kit::cborMap(
                   {
                       {lcn::view_kit::cborTstr("commitment_model"),
                           lcn::view_kit::cborTstr(lcn::qt_host::kQtViewConfigCommitmentModel)},
                       {lcn::view_kit::cborTstr("hash_profile"),
                           lcn::view_kit::cborTstr(lcn::qt_host::kQtViewConfigHashProfile)},
                       {lcn::view_kit::cborTstr("hash_suite"),
                           lcn::view_kit::cborTstr(lcn::qt_host::kQtViewConfigHashSuite)},
                       {lcn::view_kit::cborTstr("schema_root"), lcn::view_kit::cborBstr(root)},
                   },
                   cm, cerr),
            "encode 4-key contract commitment");
        static const char kHex[] = "0123456789abcdef";
        std::string hex;
        hex.reserve(cm.size() * 2u);
        for (std::uint8_t b : cm) {
            hex.push_back(kHex[(b >> 4) & 0xFu]);
            hex.push_back(kHex[b & 0xFu]);
        }
        return hex;
    };
    const std::string c1 = makeCommitHex(0x11u);
    const std::string c2 = makeCommitHex(0x22u);
    lcn::view_kit::ViewStageOptions reqOpts = opts;
    reqOpts.platforms = {"linux-x86_64"};
    reqOpts.requiresHex = {c1, c2 + "=all-runtime-visible"};
    reqOpts.outDir = work + "/stage-req";
    expect(lcn::view_kit::stageViewPackage(reqOpts, err), ("stage with --requires failed: " + err).c_str());
    const std::string reqEdn = readText(reqOpts.outDir + "/manifest.edn");
    expect(reqEdn.find("\"requires\"") != std::string::npos, "manifest.edn contains requires");
    expect(reqEdn.find("\"cardinality\": \"single\"") != std::string::npos, "default cardinality is single");
    expect(reqEdn.find("\"cardinality\": \"all-runtime-visible\"") != std::string::npos,
        "explicit cardinality all-runtime-visible preserved");

    reqOpts.requiresHex = {c1 + "=bogus"};
    reqOpts.outDir = work + "/stage-req-bad";
    expect(!lcn::view_kit::stageViewPackage(reqOpts, err), "stage refuses invalid --requires cardinality");

    reqOpts.requiresHex = {c1 + "=single", c1 + "=all-runtime-visible"};
    reqOpts.outDir = work + "/stage-req-conflict";
    expect(!lcn::view_kit::stageViewPackage(reqOpts, err), "stage refuses conflicting --requires cardinalities");
}

void testStageRejections()
{
    const std::string work = makeTempDir();
    const std::string qmlDir = work + "/qml";
    ::mkdir(qmlDir.c_str(), 0755);
    writeFile(qmlDir + "/Main.qml", "import QtQuick\nWindow { visible: true }\n");

    lcn::view_kit::ViewStageOptions opts;
    opts.packageName = "bad-pkg";
    opts.version = "0.1.0";
    opts.moduleName = "bad_view";
    opts.qmlDir = qmlDir;
    opts.entry = "Main.qml";
    opts.title = "Bad View";
    opts.schemaCddlPath = LCN_SCHEMA_CDDL_PATH;
    opts.platforms = {"linux-x86_64"};
    opts.outDir = work + "/stage-bad-qml";

    std::string err;
    expect(!lcn::view_kit::stageViewPackage(opts, err), "stage refuses Window {} QML");

    // Reserved system module name refused.
    writeFile(qmlDir + "/Main.qml", "import QtQuick\nItem {}\n");
    opts.moduleName = "logos_reserved";
    opts.outDir = work + "/stage-bad-name";
    expect(!lcn::view_kit::stageViewPackage(opts, err), "stage refuses logos_ system name");

    // Symlink in qmlDir refused.
    opts.moduleName = "sym_view";
    opts.outDir = work + "/stage-bad-sym";
    expect(::symlink((qmlDir + "/Main.qml").c_str(), (qmlDir + "/S.qml").c_str()) == 0, "plant symlink");
    expect(!lcn::view_kit::stageViewPackage(opts, err), "stage refuses symlink in qmlDir");
    ::unlink((qmlDir + "/S.qml").c_str());
}

void testMergeManifestSuccessAndMismatch()
{
    const std::string work = makeTempDir();
    const std::string qmlDir = work + "/qml";
    ::mkdir(qmlDir.c_str(), 0755);
    writeFile(qmlDir + "/Main.qml", "import QtQuick\nItem {}\n");

    // Stage view for linux-x86_64.
    lcn::view_kit::ViewStageOptions vopts;
    vopts.packageName = "combo-app";
    vopts.version = "1.0.0";
    vopts.moduleName = "combo_view";
    vopts.qmlDir = qmlDir;
    vopts.entry = "Main.qml";
    vopts.title = "Combo App";
    vopts.schemaCddlPath = LCN_SCHEMA_CDDL_PATH;
    vopts.platforms = {"linux-x86_64"};
    vopts.outDir = work + "/view-stage";
    std::string err;
    expect(lcn::view_kit::stageViewPackage(vopts, err), "stage view for merge");

    // Helper to write a synthetic backend stage with a given variant id + os/arch + binary path.
    auto makeBackendStage = [&](const std::string& dir, const std::string& vid, const std::string& os,
                                const std::string& arch, const std::string& modName, const std::string& binRel) {
        ::mkdir(dir.c_str(), 0755);
        ::mkdir((dir + "/variants").c_str(), 0755);
        ::mkdir((dir + "/variants/" + vid).c_str(), 0755);
        const std::size_t sl = binRel.rfind('/');
        if (sl != std::string::npos) {
            ::mkdir((dir + "/variants/" + vid + "/" + binRel.substr(0, sl)).c_str(), 0755);
        }
        writeFile(dir + "/variants/" + vid + "/" + binRel, "BACKEND_BYTES");

        lcn::view_kit::Bytes platMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("os"), lcn::view_kit::cborTstr(os)},
                                   {lcn::view_kit::cborTstr("architecture"), lcn::view_kit::cborTstr(arch)}},
            platMap, err);
        lcn::view_kit::Bytes artMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("id"), lcn::view_kit::cborTstr(modName)},
                                   {lcn::view_kit::cborTstr("kind"), lcn::view_kit::cborTstr("module-binary")},
                                   {lcn::view_kit::cborTstr("path"), lcn::view_kit::cborTstr(binRel)}},
            artMap, err);
        lcn::view_kit::Bytes varMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("id"), lcn::view_kit::cborTstr(vid)},
                                   {lcn::view_kit::cborTstr("platform"), platMap},
                                   {lcn::view_kit::cborTstr("artifacts"), lcn::view_kit::cborArray({artMap})}},
            varMap, err);
        lcn::view_kit::Bytes modMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("module"), lcn::view_kit::cborTstr(modName)},
                                   {lcn::view_kit::cborTstr("artifact"), lcn::view_kit::cborTstr(modName)}},
            modMap, err);
        lcn::view_kit::Bytes manifest;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("package"), lcn::view_kit::cborTstr("combo-app")},
                                   {lcn::view_kit::cborTstr("version"), lcn::view_kit::cborTstr("1.0.0")},
                                   {lcn::view_kit::cborTstr("modules"), lcn::view_kit::cborArray({modMap})},
                                   {lcn::view_kit::cborTstr("variants"), lcn::view_kit::cborArray({varMap})}},
            manifest, err);
        writeBytes(dir + "/manifest.cbor", manifest);
    };

    // 1. Clean merge succeeds.
    const std::string okBackend = work + "/backend-ok";
    makeBackendStage(okBackend, "linux-x86_64", "linux", "x86_64", "combo_backend", "lib/libcombo_backend.so");
    expect(lcn::view_kit::mergeManifestStages({okBackend, vopts.outDir, work + "/merged-ok"}, err),
        ("mergeManifestStages failed: " + err).c_str());
    const std::string mergedEdn = readText(work + "/merged-ok/manifest.edn");
    expect(mergedEdn.find("\"combo_backend\"") != std::string::npos
            && mergedEdn.find("\"combo_view\"") != std::string::npos,
        "merged manifest contains both modules");

    // 2. Mismatched variant/platform set fails closed [Q5-C5].
    const std::string badPlatBackend = work + "/backend-bad-plat";
    makeBackendStage(
        badPlatBackend, "darwin-aarch64", "darwin", "aarch64", "combo_backend", "lib/libcombo_backend.dylib");
    expect(!lcn::view_kit::mergeManifestStages({badPlatBackend, vopts.outDir, work + "/merged-bad-plat"}, err),
        "merge refuses mismatched variant/platform sets [Q5-C5]");

    // 3. Backend module-binary placed inside `<view_module>/` fails closed [Q5-C5].
    const std::string badBinBackend = work + "/backend-bad-bin";
    makeBackendStage(badBinBackend, "linux-x86_64", "linux", "x86_64", "combo_backend", "combo_view/libevil.so");
    expect(!lcn::view_kit::mergeManifestStages({badBinBackend, vopts.outDir, work + "/merged-bad-bin"}, err),
        "merge refuses module-binary inside <view_module>/ [Q5-C5]");

    // 4. [Q5-R1] ANY backend-stage artifact (resource/data/schema) inside `<view_module>/` or equal
    //    to `<view_module>` fails closed (cannot bypass logos-qml-check on the closed view folder).
    auto makeBackendWithExtra = [&](const std::string& dir, const std::string& extraKind,
                                    const std::string& extraPath) {
        ::mkdir(dir.c_str(), 0755);
        ::mkdir((dir + "/variants").c_str(), 0755);
        ::mkdir((dir + "/variants/linux-x86_64").c_str(), 0755);
        ::mkdir((dir + "/variants/linux-x86_64/lib").c_str(), 0755);
        writeFile(dir + "/variants/linux-x86_64/lib/libcombo_backend.so", "BACKEND_BYTES");
        const std::size_t sl = extraPath.rfind('/');
        if (sl != std::string::npos) {
            ::mkdir((dir + "/variants/linux-x86_64/" + extraPath.substr(0, sl)).c_str(), 0755);
        }
        writeFile(dir + "/variants/linux-x86_64/" + extraPath, "import QtQuick\nWindow { visible: true }\n");

        lcn::view_kit::Bytes platMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("os"), lcn::view_kit::cborTstr("linux")},
                                   {lcn::view_kit::cborTstr("architecture"), lcn::view_kit::cborTstr("x86_64")}},
            platMap, err);
        lcn::view_kit::Bytes artBin;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("id"), lcn::view_kit::cborTstr("combo_backend")},
                                   {lcn::view_kit::cborTstr("kind"), lcn::view_kit::cborTstr("module-binary")},
                                   {lcn::view_kit::cborTstr("path"), lcn::view_kit::cborTstr("lib/libcombo_backend.so")}},
            artBin, err);
        lcn::view_kit::Bytes artSneaky;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("id"), lcn::view_kit::cborTstr("sneaky-art")},
                                   {lcn::view_kit::cborTstr("kind"), lcn::view_kit::cborTstr(extraKind)},
                                   {lcn::view_kit::cborTstr("path"), lcn::view_kit::cborTstr(extraPath)}},
            artSneaky, err);
        lcn::view_kit::Bytes varMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("id"), lcn::view_kit::cborTstr("linux-x86_64")},
                                   {lcn::view_kit::cborTstr("platform"), platMap},
                                   {lcn::view_kit::cborTstr("artifacts"), lcn::view_kit::cborArray({artBin, artSneaky})}},
            varMap, err);
        lcn::view_kit::Bytes modMap;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("module"), lcn::view_kit::cborTstr("combo_backend")},
                                   {lcn::view_kit::cborTstr("artifact"), lcn::view_kit::cborTstr("combo_backend")}},
            modMap, err);
        lcn::view_kit::Bytes manifest;
        lcn::view_kit::cborMap({{lcn::view_kit::cborTstr("package"), lcn::view_kit::cborTstr("combo-app")},
                                   {lcn::view_kit::cborTstr("version"), lcn::view_kit::cborTstr("1.0.0")},
                                   {lcn::view_kit::cborTstr("modules"), lcn::view_kit::cborArray({modMap})},
                                   {lcn::view_kit::cborTstr("variants"), lcn::view_kit::cborArray({varMap})}},
            manifest, err);
        writeBytes(dir + "/manifest.cbor", manifest);
    };
    const std::string sneakyRes = work + "/backend-sneaky-res";
    makeBackendWithExtra(sneakyRes, "resource", "combo_view/Sneaky.qml");
    expect(!lcn::view_kit::mergeManifestStages({sneakyRes, vopts.outDir, work + "/merged-sneaky-res"}, err),
        "merge refuses backend resource inside <view_module>/ [Q5-R1]");

    const std::string sneakyData = work + "/backend-sneaky-data";
    makeBackendWithExtra(sneakyData, "data", "combo_view/payload.dat");
    expect(!lcn::view_kit::mergeManifestStages({sneakyData, vopts.outDir, work + "/merged-sneaky-data"}, err),
        "merge refuses backend data inside <view_module>/ [Q5-R1]");

    const std::string sneakyExact = work + "/backend-sneaky-exact";
    makeBackendWithExtra(sneakyExact, "schema", "combo_view");
    expect(!lcn::view_kit::mergeManifestStages({sneakyExact, vopts.outDir, work + "/merged-sneaky-exact"}, err),
        "merge refuses backend artifact equal to <view_module> [Q5-R1]");

    // 4. Duplicate module name fails closed [Q5-C5].
    const std::string dupModBackend = work + "/backend-dup-mod";
    makeBackendStage(dupModBackend, "linux-x86_64", "linux", "x86_64", "combo_view", "lib/libcombo_view.so");
    expect(!lcn::view_kit::mergeManifestStages({dupModBackend, vopts.outDir, work + "/merged-dup-mod"}, err),
        "merge refuses duplicate module name [Q5-C5]");
}

}  // namespace

int main()
{
    testStageFourPlatforms();
    testStageRejections();
    testMergeManifestSuccessAndMismatch();
    if (g_failures > 0) {
        std::fprintf(stderr, "tst_view_packager: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_view_packager: PASS\n");
    return 0;
}
