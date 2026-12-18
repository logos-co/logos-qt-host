#include <lcn/view_kit/CborWriter.hpp>
#include <lcn/view_kit/QmlChecker.hpp>
#include <lcn/view_kit/ViewPackager.hpp>

#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void usage(std::ostream& os)
{
    os << "Usage:\n"
          "  lcn-view-kit emit-meta --entry <rel.qml> --title <text> [--icon <rel.png>] [--stub-format 1] --out "
          "<view.cbor>\n"
          "  lcn-view-kit check-view <view-dir> [--module <uri>]... [--tests]\n"
          "  lcn-view-kit stage --package <name> --version <semver> --module <mod> --qml-dir <dir>\n"
          "                     --entry <rel.qml> --title <text> [--icon <rel.png>] [--stub-format 1]\n"
          "                     --schema-cddl <qt_view_config.cddl> [--platform <p>]... [--permission <perm>]...\n"
          "                     [--requires <commitment-cbor-hex>[=single|all-runtime-visible]]... [--qml-module "
          "<uri>]... [--tests] --out <dir>\n"
          "  lcn-view-kit merge-manifest --backend-stage <dir> --view-stage <dir> --out <dir>\n"
          "  lcn-view-kit config-decl --schema <qt_view_config.cddl> --out <decl.cbor>\n"
          "  lcn-view-kit config-input --resource-folder <abs-path> [--revision <n>] --out <input.cbor>\n";
}

bool writeBytesFile(const std::string& path, const lcn::view_kit::Bytes& bytes, std::string& err)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "cannot open output file: " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool readTextFile(const std::string& path, std::string& out, std::string& err)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

int cmdEmitMeta(int argc, char** argv)
{
    lcn::qt_host::ViewMetadata meta;
    meta.format = 1u;
    meta.stubFormat = 1u;
    std::string outPath;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--entry" && i + 1 < argc) {
            meta.entry = argv[++i];
        } else if (a == "--title" && i + 1 < argc) {
            meta.title = argv[++i];
        } else if (a == "--icon" && i + 1 < argc) {
            meta.icon = std::string(argv[++i]);
        } else if (a == "--stub-format" && i + 1 < argc) {
            const unsigned long v = std::stoul(argv[++i]);
            if (v == 0ul || v > 255ul) {
                std::cerr << "lcn-view-kit: --stub-format must be 1..255\n";
                return 2;
            }
            meta.stubFormat = static_cast<std::uint8_t>(v);
        } else if (a == "--out" && i + 1 < argc) {
            outPath = argv[++i];
        } else {
            std::cerr << "lcn-view-kit emit-meta: unknown or incomplete option " << a << "\n";
            return 2;
        }
    }
    if (meta.entry.empty() || meta.title.empty() || outPath.empty()) {
        std::cerr << "lcn-view-kit emit-meta: --entry, --title, and --out are required\n";
        return 2;
    }
    lcn::view_kit::Bytes bytes;
    std::string err;
    if (!lcn::view_kit::encodeViewMetadata(meta, bytes, err) || !writeBytesFile(outPath, bytes, err)) {
        std::cerr << "lcn-view-kit emit-meta: " << err << "\n";
        return 1;
    }
    return 0;
}

int cmdCheckView(int argc, char** argv)
{
    lcn::view_kit::QmlCheckOptions opts;
    opts.isViewDir = true;
    std::vector<std::string> dirs;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--tests") {
            opts.tests = true;
        } else if (a == "--module" && i + 1 < argc) {
            opts.extraModules.insert(argv[++i]);
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "lcn-view-kit check-view: unknown option " << a << "\n";
            return 2;
        } else {
            dirs.emplace_back(a);
        }
    }
    if (dirs.empty()) {
        std::cerr << "lcn-view-kit check-view: <view-dir> is required\n";
        return 2;
    }
    const auto rep = lcn::view_kit::checkPaths(dirs, opts);
    if (!rep.ioError.empty()) {
        std::cerr << "lcn-view-kit check-view: " << rep.ioError << "\n";
        return 2;
    }
    for (const auto& f : rep.findings) {
        std::cout << f.path << ":" << f.line << ":" << f.col << ": [" << f.rule << "] " << f.what << "\n";
    }
    return rep.findings.empty() ? 0 : 1;
}

int cmdStage(int argc, char** argv)
{
    lcn::view_kit::ViewStageOptions opts;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--package" && i + 1 < argc) {
            opts.packageName = argv[++i];
        } else if (a == "--version" && i + 1 < argc) {
            opts.version = argv[++i];
        } else if (a == "--module" && i + 1 < argc) {
            opts.moduleName = argv[++i];
        } else if (a == "--qml-dir" && i + 1 < argc) {
            opts.qmlDir = argv[++i];
        } else if (a == "--entry" && i + 1 < argc) {
            opts.entry = argv[++i];
        } else if (a == "--title" && i + 1 < argc) {
            opts.title = argv[++i];
        } else if (a == "--icon" && i + 1 < argc) {
            opts.icon = std::string(argv[++i]);
        } else if (a == "--stub-format" && i + 1 < argc) {
            const unsigned long v = std::stoul(argv[++i]);
            if (v != 1ul) {
                std::cerr << "lcn-view-kit stage: only --stub-format 1 is supported\n";
                return 1;
            }
            opts.stubFormat = 1u;
        } else if (a == "--schema-cddl" && i + 1 < argc) {
            opts.schemaCddlPath = argv[++i];
        } else if (a == "--platform" && i + 1 < argc) {
            opts.platforms.emplace_back(argv[++i]);
        } else if (a == "--permission" && i + 1 < argc) {
            opts.permissions.emplace_back(argv[++i]);
        } else if (a == "--requires" && i + 1 < argc) {
            opts.requiresHex.emplace_back(argv[++i]);
        } else if (a == "--qml-module" && i + 1 < argc) {
            opts.extraQmlModules.insert(argv[++i]);
        } else if (a == "--tests") {
            opts.tests = true;
        } else if (a == "--out" && i + 1 < argc) {
            opts.outDir = argv[++i];
        } else if (a == "--config-default" || a == "--live-reconfiguration") {
            std::cerr << "lcn-view-kit stage: " << a
                      << " is forbidden for view modules (PRESENTATION-PROFILE.md §2.3, STUB-FORMAT.md §1)\n";
            return 1;
        } else {
            std::cerr << "lcn-view-kit stage: unknown or incomplete option " << a << "\n";
            return 2;
        }
    }
    std::string err;
    if (!lcn::view_kit::stageViewPackage(opts, err)) {
        std::cerr << "lcn-view-kit stage: " << err << "\n";
        return 1;
    }
    return 0;
}

int cmdMergeManifest(int argc, char** argv)
{
    lcn::view_kit::MergeManifestOptions opts;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--backend-stage" && i + 1 < argc) {
            opts.backendStageDir = argv[++i];
        } else if (a == "--view-stage" && i + 1 < argc) {
            opts.viewStageDir = argv[++i];
        } else if (a == "--out" && i + 1 < argc) {
            opts.outDir = argv[++i];
        } else {
            std::cerr << "lcn-view-kit merge-manifest: unknown or incomplete option " << a << "\n";
            return 2;
        }
    }
    std::string err;
    if (!lcn::view_kit::mergeManifestStages(opts, err)) {
        std::cerr << "lcn-view-kit merge-manifest: " << err << "\n";
        return 1;
    }
    return 0;
}

int cmdConfigDecl(int argc, char** argv)
{
    std::string schemaPath;
    std::string outPath;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--schema" && i + 1 < argc) {
            schemaPath = argv[++i];
        } else if (a == "--out" && i + 1 < argc) {
            outPath = argv[++i];
        } else {
            std::cerr << "lcn-view-kit config-decl: unknown or incomplete option " << a << "\n";
            return 2;
        }
    }
    if (schemaPath.empty() || outPath.empty()) {
        std::cerr << "lcn-view-kit config-decl: --schema and --out are required\n";
        return 2;
    }
    std::string doc;
    std::string err;
    lcn::view_kit::Bytes bytes;
    if (!readTextFile(schemaPath, doc, err) || !lcn::view_kit::encodeViewConfigDeclaration(doc, bytes, err)
        || !writeBytesFile(outPath, bytes, err)) {
        std::cerr << "lcn-view-kit config-decl: " << err << "\n";
        return 1;
    }
    return 0;
}

int cmdConfigInput(int argc, char** argv)
{
    std::string resourceFolder;
    std::uint64_t revision = 1u;
    std::string outPath;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--resource-folder" && i + 1 < argc) {
            resourceFolder = argv[++i];
        } else if (a == "--revision" && i + 1 < argc) {
            revision = std::stoull(argv[++i]);
        } else if (a == "--out" && i + 1 < argc) {
            outPath = argv[++i];
        } else {
            std::cerr << "lcn-view-kit config-input: unknown or incomplete option " << a << "\n";
            return 2;
        }
    }
    if (resourceFolder.empty() || outPath.empty()) {
        std::cerr << "lcn-view-kit config-input: --resource-folder and --out are required\n";
        return 2;
    }
    lcn::view_kit::Bytes bytes;
    std::string err;
    if (!lcn::view_kit::encodeViewConfigInput(resourceFolder, revision, bytes, err)
        || !writeBytesFile(outPath, bytes, err)) {
        std::cerr << "lcn-view-kit config-input: " << err << "\n";
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        usage(std::cerr);
        return 2;
    }
    const std::string_view cmd = argv[1];
    if (cmd == "-h" || cmd == "--help") {
        usage(std::cout);
        return 0;
    }
    if (cmd == "emit-meta") return cmdEmitMeta(argc, argv);
    if (cmd == "check-view") return cmdCheckView(argc, argv);
    if (cmd == "stage") return cmdStage(argc, argv);
    if (cmd == "merge-manifest") return cmdMergeManifest(argc, argv);
    if (cmd == "config-decl") return cmdConfigDecl(argc, argv);
    if (cmd == "config-input") return cmdConfigInput(argc, argv);
    std::cerr << "lcn-view-kit: unknown subcommand '" << cmd << "'\n";
    usage(std::cerr);
    return 2;
}
