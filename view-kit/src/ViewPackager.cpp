#include <lcn/view_kit/ViewPackager.hpp>

#include <lcn/view_kit/CborWriter.hpp>
#include <lcn/view_kit/QmlChecker.hpp>

#include "CborMin.hpp"
#include "QtViewConfigRoots.hpp"
#include "ViewFiles.hpp"

#include <lcn/viewstub.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

namespace lcn::view_kit {
namespace {

class ScopedFd {
public:
    explicit ScopedFd(int fd = -1) : fd_(fd) {}
    ~ScopedFd()
    {
        if (fd_ >= 0) ::close(fd_);
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    int get() const { return fd_; }
    bool valid() const { return fd_ >= 0; }

private:
    int fd_;
};

bool ensureDir(const std::string& path, std::string& err)
{
    if (path.empty()) return true;
    std::string cur;
    std::size_t pos = 0;
    if (path[0] == '/') {
        cur = "/";
        pos = 1u;
    }
    while (pos <= path.size()) {
        const std::size_t slash = path.find('/', pos);
        const std::string seg = (slash == std::string::npos) ? path.substr(pos) : path.substr(pos, slash - pos);
        if (!seg.empty()) {
            if (!cur.empty() && cur.back() != '/') cur += '/';
            cur += seg;
            struct stat st{};
            const bool isLeaf = (slash == std::string::npos);
            if (!isLeaf && ::stat(cur.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                pos = slash + 1u;
                continue;
            }
            if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
                err = "mkdir(" + cur + "): " + std::strerror(errno);
                return false;
            }
            if (::lstat(cur.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                err = cur + " exists and is not a directory";
                return false;
            }
        }
        if (slash == std::string::npos) break;
        pos = slash + 1u;
    }
    return true;
}

bool writeFileBytes(const std::string& path, const std::uint8_t* data, std::size_t len, std::string& err)
{
    const std::size_t slash = path.rfind('/');
    if (slash != std::string::npos) {
        if (!ensureDir(path.substr(0, slash), err)) return false;
    }
    struct stat st{};
    if (::lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
        err = "refusing to overwrite symlink: " + path;
        return false;
    }
    const ScopedFd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (!fd.valid()) {
        err = "cannot write " + path + ": " + std::strerror(errno);
        return false;
    }
    std::size_t off = 0;
    while (off < len) {
        const ssize_t n = ::write(fd.get(), data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = "write failed for " + path + ": " + std::strerror(errno);
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

bool writeFileText(const std::string& path, std::string_view text, std::string& err)
{
    return writeFileBytes(path, reinterpret_cast<const std::uint8_t*>(text.data()), text.size(), err);
}

bool readFileBytesNoFollow(const std::string& path, Bytes& out, std::string& err)
{
    const ScopedFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!fd.valid()) {
        err = "cannot read " + path + ": " + std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
        err = path + " is not a regular file";
        return false;
    }
    out.clear();
    std::uint8_t buf[8192];
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = "read failed for " + path + ": " + std::strerror(errno);
            return false;
        }
        if (n == 0) break;
        out.insert(out.end(), buf, buf + n);
    }
    return true;
}

struct RelFile {
    std::string relPath;  // relative to source root, '/' separated
    Bytes data;
};

// Recursively reads regular files from `dirFd` without following ANY symlink [O_NOFOLLOW].
bool collectRegularFilesNoFollow(
    int dirFd, const std::string& prefix, int depth, std::vector<RelFile>& out, std::string& err)
{
    if (depth > 64) {
        err = "source tree exceeds maximum depth 64";
        return false;
    }
    const int listFd = ::openat(dirFd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (listFd < 0) {
        err = "cannot open directory: " + std::string(std::strerror(errno));
        return false;
    }
    DIR* dir = ::fdopendir(listFd);
    if (dir == nullptr) {
        err = "fdopendir failed: " + std::string(std::strerror(errno));
        ::close(listFd);
        return false;
    }
    std::vector<std::string> names;
    errno = 0;
    while (const dirent* e = ::readdir(dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        names.push_back(name);
        errno = 0;
    }
    const int rdErr = errno;
    ::closedir(dir);
    if (rdErr != 0) {
        err = "readdir failed: " + std::string(std::strerror(rdErr));
        return false;
    }
    std::sort(names.begin(), names.end());

    for (const std::string& name : names) {
        std::string rel = prefix;
        if (!rel.empty()) rel.push_back('/');
        rel.append(name);
        struct stat st{};
        if (::fstatat(dirFd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            err = "fstatat(" + rel + "): " + std::strerror(errno);
            return false;
        }
        if (S_ISLNK(st.st_mode)) {
            err = "symbolic link refused in source tree: " + rel;
            return false;
        }
        if (S_ISDIR(st.st_mode)) {
            const ScopedFd sub(::openat(dirFd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (!sub.valid()) {
                err = "cannot descend into " + rel + ": " + std::strerror(errno);
                return false;
            }
            if (!collectRegularFilesNoFollow(sub.get(), rel, depth + 1, out, err)) return false;
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            err = "non-regular file refused in source tree: " + rel;
            return false;
        }
        int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
#ifdef O_NONBLOCK
        flags |= O_NONBLOCK;
#endif
        const ScopedFd fd(::openat(dirFd, name.c_str(), flags));
        if (!fd.valid()) {
            err = "cannot open " + rel + ": " + std::strerror(errno);
            return false;
        }
        struct stat fst{};
        if (::fstat(fd.get(), &fst) != 0 || !S_ISREG(fst.st_mode)) {
            err = "not a regular file: " + rel;
            return false;
        }
        Bytes data;
        std::uint8_t buf[8192];
        for (;;) {
            const ssize_t n = ::read(fd.get(), buf, sizeof buf);
            if (n < 0) {
                if (errno == EINTR) continue;
                err = "read failed for " + rel + ": " + std::strerror(errno);
                return false;
            }
            if (n == 0) break;
            data.insert(data.end(), buf, buf + n);
        }
        out.push_back(RelFile{rel, std::move(data)});
    }
    return true;
}

bool isValidArtifactId(std::string_view id)
{
    if (id.empty() || id.size() > 128u || !lcn::qt_host::isValidUtf8(id)) return false;
    for (char c : id) {
        if (c == '\0') return false;
    }
    return true;
}

// Deterministic, collision-free resource artifact ID (`<module>-res-NNNN`).
std::string makeResourceArtifactId(const std::string& mod, std::size_t index)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "-res-%04zu", index);
    return mod + buf;
}

// Builds the 4-key PM §4 `logos.schema_commitment` CBOR bytes for `qt_view.config` [Q5-C1].
bool encodeFourKeyManifestCommitment(Bytes& out, std::string& err)
{
    std::vector<std::pair<Bytes, Bytes>> entries;
    entries.emplace_back(cborTstr("commitment_model"), cborTstr(lcn::qt_host::kQtViewConfigCommitmentModel));
    entries.emplace_back(cborTstr("hash_profile"), cborTstr(lcn::qt_host::kQtViewConfigHashProfile));
    entries.emplace_back(cborTstr("hash_suite"), cborTstr(lcn::qt_host::kQtViewConfigHashSuite));
    entries.emplace_back(cborTstr("schema_root"),
        cborBstr(lcn::qt_host::kQtViewConfigSchemaRoot.data(), lcn::qt_host::kQtViewConfigSchemaRoot.size()));
    return cborMap(std::move(entries), out, err);
}

struct PermEntry {
    std::string permission;
    std::string reason;
};

bool resolvePermissions(const std::vector<std::string>& requested, std::vector<PermEntry>& out, std::string& err)
{
    std::map<std::string, std::string> byName;
    if (requested.empty()) {
        byName["logos-core-nim.display"] = "Display surface channel for sandboxed Form A view rendering";
        byName["logos-core-nim.host-ambient"] = "Shared Form B host group placement when explicitly trusted";
    } else {
        for (const std::string& p : requested) {
            if (p == "display" || p == "logos-core-nim.display") {
                if (byName.count("logos-core-nim.display") > 0u) {
                    err = "duplicate permission: logos-core-nim.display";
                    return false;
                }
                byName["logos-core-nim.display"] = "Display surface channel for sandboxed Form A view rendering";
            } else if (p == "host-ambient" || p == "logos-core-nim.host-ambient") {
                if (byName.count("logos-core-nim.host-ambient") > 0u) {
                    err = "duplicate permission: logos-core-nim.host-ambient";
                    return false;
                }
                byName["logos-core-nim.host-ambient"] = "Shared Form B host group placement when explicitly trusted";
            } else if (p == "none") {
                if (requested.size() != 1u) {
                    err = "--permission none cannot be combined with other permissions";
                    return false;
                }
                return true;
            } else {
                err = "unsupported view permission '" + p + "' (allowed: display, host-ambient, none)";
                return false;
            }
        }
    }
    for (const auto& [k, v] : byName) out.push_back(PermEntry{k, v});
    return true;
}

struct ArtifactSpec {
    std::string id;
    std::string kind;
    std::string path;
};

struct VariantSpec {
    ViewPlatformInfo plat;
    std::vector<ArtifactSpec> artifacts;
};

struct PlatformKey {
    std::string id;
    std::string os;
    std::string arch;
    std::string abi;

    bool operator<(const PlatformKey& o) const
    {
        return std::tie(id, os, arch, abi) < std::tie(o.id, o.os, o.arch, o.abi);
    }
    bool operator==(const PlatformKey& o) const { return id == o.id && os == o.os && arch == o.arch && abi == o.abi; }
};

bool extractPlatformKey(const CborNode& variantNode, PlatformKey& out, std::string& err)
{
    const CborNode* idNode = variantNode.lookup("id");
    const CborNode* platNode = variantNode.lookup("platform");
    if (idNode == nullptr || idNode->kind != CborNode::Kind::Tstr || platNode == nullptr
        || platNode->kind != CborNode::Kind::Map) {
        err = "variant missing id or platform map";
        return false;
    }
    out.id = idNode->text;
    if (const CborNode* n = platNode->lookup("os")) {
        if (n->kind != CborNode::Kind::Tstr) {
            err = "variant platform.os must be text";
            return false;
        }
        out.os = n->text;
    }
    if (const CborNode* n = platNode->lookup("architecture")) {
        if (n->kind != CborNode::Kind::Tstr) {
            err = "variant platform.architecture must be text";
            return false;
        }
        out.arch = n->text;
    }
    if (const CborNode* n = platNode->lookup("abi")) {
        if (n->kind != CborNode::Kind::Tstr) {
            err = "variant platform.abi must be text";
            return false;
        }
        out.abi = n->text;
    }
    return true;
}

}  // namespace

bool resolveViewPlatform(std::string_view name, ViewPlatformInfo& out)
{
    if (name == "linux-x86_64") {
        out = {"linux-x86_64", "linux-x86_64", "linux", "x86_64", "so", LCN_VS_LINUX_X86_64};
        return true;
    }
    if (name == "linux-aarch64") {
        out = {"linux-aarch64", "linux-aarch64", "linux", "aarch64", "so", LCN_VS_LINUX_AARCH64};
        return true;
    }
    if (name == "darwin-arm64" || name == "darwin-aarch64") {
        // [G73] PM §4 uses architecture "aarch64" and variant id "darwin-aarch64"; stub emitter uses darwin-arm64.
        out = {"darwin-arm64", "darwin-aarch64", "darwin", "aarch64", "dylib", LCN_VS_DARWIN_ARM64};
        return true;
    }
    if (name == "windows-x86_64") {
        out = {"windows-x86_64", "windows-x86_64", "windows", "x86_64", "dll", LCN_VS_WINDOWS_X86_64};
        return true;
    }
    return false;
}

std::string defaultHostStubPlatform()
{
#if defined(__APPLE__)
    return "darwin-arm64";
#elif defined(_WIN32)
    return "windows-x86_64";
#elif defined(__aarch64__)
    return "linux-aarch64";
#else
    return "linux-x86_64";
#endif
}

bool stageViewPackage(const ViewStageOptions& opts, std::string& err)
{
    if (opts.packageName.empty() || !lcn::qt_host::isValidUtf8(opts.packageName)) {
        err = "package name is required";
        return false;
    }
    if (opts.version.empty() || !lcn::qt_host::isValidUtf8(opts.version)) {
        err = "package version is required";
        return false;
    }
    char nameErr[256] = {};
    if (lcn_vs_check_module_name(opts.moduleName.c_str(), 0, nameErr, sizeof nameErr) != 0) {
        err = "invalid view module name '" + opts.moduleName + "': " + nameErr;
        return false;
    }
    if (opts.stubFormat != 1u) {
        err = "only stub format 1 is supported";
        return false;
    }
    if (opts.qmlDir.empty() || opts.schemaCddlPath.empty() || opts.outDir.empty()) {
        err = "--qml-dir, --schema-cddl, and --out are required";
        return false;
    }

    // Resolve and deduplicate target platforms.
    std::vector<std::string> rawPlats = opts.platforms;
    if (rawPlats.empty()) rawPlats.push_back(defaultHostStubPlatform());
    std::vector<ViewPlatformInfo> plats;
    std::set<std::string> seenVids;
    for (const std::string& p : rawPlats) {
        ViewPlatformInfo info;
        if (!resolveViewPlatform(p, info)) {
            err = "unsupported platform '" + p
                + "' (supported: linux-x86_64, linux-aarch64, darwin-arm64, windows-x86_64)";
            return false;
        }
        if (!seenVids.insert(info.variantId).second) {
            err = "duplicate platform '" + p + "'";
            return false;
        }
        plats.push_back(std::move(info));
    }

    // Resolve requested permissions.
    std::vector<PermEntry> perms;
    if (!resolvePermissions(opts.permissions, perms, err)) return false;

    // Validate optional `requires` commitment CBOR blobs (must be valid 4-key logos.schema_commitment maps).
    struct ReqEntry {
        Bytes contractCbor;
        std::string cardinality;
    };
    std::vector<ReqEntry> reqCommitments;
    for (const std::string& rawSpec : opts.requiresHex) {
        std::string hexPart = rawSpec;
        std::string cardinality = "single";
        const std::size_t eq = rawSpec.find('=');
        if (eq != std::string::npos) {
            hexPart = rawSpec.substr(0, eq);
            cardinality = rawSpec.substr(eq + 1u);
            if (cardinality != "single" && cardinality != "all-runtime-visible") {
                err = "invalid cardinality '" + cardinality + "' in --requires (allowed: single, all-runtime-visible)";
                return false;
            }
        }
        Bytes raw;
        if (!hexDecode(hexPart, raw)) {
            err = "invalid hex in --requires: " + rawSpec;
            return false;
        }
        CborNode node;
        std::string decErr;
        if (!decodeCborTree(raw.data(), raw.size(), node, decErr) || node.kind != CborNode::Kind::Map
            || node.map.size() != 4u || node.lookup("commitment_model") == nullptr
            || node.lookup("hash_profile") == nullptr || node.lookup("hash_suite") == nullptr
            || node.lookup("schema_root") == nullptr) {
            err = "--requires value must be a valid 4-key logos.schema_commitment deterministic CBOR map";
            return false;
        }
        reqCommitments.push_back(ReqEntry{std::move(raw), std::move(cardinality)});
    }
    std::sort(reqCommitments.begin(), reqCommitments.end(), [](const ReqEntry& a, const ReqEntry& b) {
        return std::tie(a.contractCbor, a.cardinality) < std::tie(b.contractCbor, b.cardinality);
    });
    for (std::size_t i = 1u; i < reqCommitments.size(); ++i) {
        if (reqCommitments[i].contractCbor == reqCommitments[i - 1u].contractCbor
            && reqCommitments[i].cardinality != reqCommitments[i - 1u].cardinality) {
            err = "conflicting cardinality for duplicate --requires contract";
            return false;
        }
    }
    reqCommitments.erase(std::unique(reqCommitments.begin(), reqCommitments.end(),
                             [](const ReqEntry& a, const ReqEntry& b) {
                                 return a.contractCbor == b.contractCbor && a.cardinality == b.cardinality;
                             }),
        reqCommitments.end());

    // Read schema/qt_view_config.cddl without following symlinks.
    Bytes schemaBytes;
    if (!readFileBytesNoFollow(opts.schemaCddlPath, schemaBytes, err)) return false;
    const std::string_view schemaSv(reinterpret_cast<const char*>(schemaBytes.data()), schemaBytes.size());
    if (schemaSv.empty() || !lcn::qt_host::isValidUtf8(schemaSv)
        || schemaSv.find("qt_view.config") == std::string_view::npos
        || schemaSv.find("resource_folder") == std::string_view::npos) {
        err = opts.schemaCddlPath + " does not appear to declare qt_view.config { resource_folder }";
        return false;
    }

    // Encode deterministic view.cbor first (validates entry, title, optional icon path syntax, format 1).
    lcn::qt_host::ViewMetadata meta;
    meta.format = 1u;
    meta.entry = opts.entry;
    meta.title = opts.title;
    meta.icon = opts.icon;
    meta.stubFormat = opts.stubFormat;
    Bytes viewCborBytes;
    if (!encodeViewMetadata(meta, viewCborBytes, err)) return false;

    // Collect regular files from --qml-dir with O_NOFOLLOW (rejecting symlinks & special files).
    const ScopedFd srcDirFd(::open(opts.qmlDir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!srcDirFd.valid()) {
        err = "cannot open --qml-dir " + opts.qmlDir + ": " + std::strerror(errno);
        return false;
    }
    std::vector<RelFile> srcFiles;
    if (!collectRegularFilesNoFollow(srcDirFd.get(), std::string(), 0, srcFiles, err)) return false;
    for (const RelFile& rf : srcFiles) {
        if (rf.relPath == "view.cbor") {
            err = "--qml-dir must not already contain view.cbor (lcn-view-kit generates it deterministically)";
            return false;
        }
    }

    // Prepare output directory and stage the first variant's `<module>/` resource folder, then run
    // FULL `checkPaths` (including `validateViewResourceFolder`, `checkFolder`, `isQt612UnregisterCrashName`,
    // `qmldir`, and all QML static rules) BEFORE emitting any manifest!
    if (!ensureDir(opts.outDir, err)) return false;
    const std::string firstViewDir = opts.outDir + "/variants/" + plats[0].variantId + "/" + opts.moduleName;
    if (!ensureDir(firstViewDir, err)) return false;
    if (!writeFileBytes(firstViewDir + "/view.cbor", viewCborBytes.data(), viewCborBytes.size(), err)) return false;
    for (const RelFile& rf : srcFiles) {
        if (!writeFileBytes(firstViewDir + "/" + rf.relPath, rf.data.data(), rf.data.size(), err)) return false;
    }

    QmlCheckOptions checkOpts;
    checkOpts.tests = opts.tests;
    checkOpts.isViewDir = true;
    checkOpts.noResourceCheck = false;
    checkOpts.extraModules = opts.extraQmlModules;
    const QmlCheckReport checkRep = checkPaths({firstViewDir}, checkOpts);
    if (!checkRep.ioError.empty()) {
        err = "view check I/O error: " + checkRep.ioError;
        return false;
    }
    if (!checkRep.findings.empty()) {
        std::ostringstream os;
        os << "view check refused (" << checkRep.findings.size() << " finding(s)):\n";
        for (const Finding& f : checkRep.findings) {
            os << "  " << f.path << ":" << f.line << ":" << f.col << ": [" << f.rule << "] " << f.what << "\n";
        }
        err = os.str();
        return false;
    }

    // Build all variants: deterministic stub + config schema + `<module>/view.cbor` + `<module>/...`.
    const std::string cfgSchemaId = opts.moduleName + "-config-schema";
    const std::string cfgSchemaRel = "config/" + opts.moduleName + "_qt_view_config.cddl";
    const std::string viewMetaId = opts.moduleName + "-view-meta";
    const std::string viewMetaRel = opts.moduleName + "/view.cbor";
    if (!isValidArtifactId(cfgSchemaId) || !isValidArtifactId(viewMetaId)) {
        err = "derived artifact id exceeds PM §4 128-byte limit";
        return false;
    }

    std::vector<VariantSpec> variants;
    variants.reserve(plats.size());
    for (std::size_t pi = 0; pi < plats.size(); ++pi) {
        const ViewPlatformInfo& p = plats[pi];
        const std::string vDir = opts.outDir + "/variants/" + p.variantId;
        if (!ensureDir(vDir, err)) return false;

        // Emit format-1 stub via liblcn_viewstub and verify lcn_vs_digest succeeds for the module/platform.
        std::vector<std::uint8_t> stubBuf(LCN_VS_MAX_SIZE);
        std::size_t stubLen = 0;
        char vsErr[256] = {};
        const auto vsPlat = static_cast<lcn_vs_platform>(p.stubPlatformEnum);
        const int rc = lcn_vs_emit(opts.moduleName.c_str(), LCN_VS_FORMAT_1, vsPlat, stubBuf.data(), stubBuf.size(),
            &stubLen, vsErr, sizeof vsErr);
        if (rc != 0 || stubLen == 0u) {
            err = "lcn_vs_emit failed for " + opts.moduleName + " (" + p.stubPlatform
                + "): " + (vsErr[0] ? std::string(vsErr) : ("code " + std::to_string(rc)));
            return false;
        }
        std::uint8_t expectedDigest[32] = {};
        if (lcn_vs_digest(opts.moduleName.c_str(), LCN_VS_FORMAT_1, vsPlat, expectedDigest, vsErr, sizeof vsErr) != 0) {
            err = "lcn_vs_digest failed for " + opts.moduleName + " (" + p.stubPlatform
                + "): " + (vsErr[0] ? std::string(vsErr) : "error");
            return false;
        }
        const std::string stubRel = "lib/lib" + opts.moduleName + ".view." + p.dylibExt;
        std::string stubPath = vDir;
        stubPath.push_back('/');
        stubPath.append(stubRel);
        if (!writeFileBytes(stubPath, stubBuf.data(), stubLen, err)) return false;

        // Copy schema/qt_view_config.cddl.
        std::string schemaDest = vDir;
        schemaDest.push_back('/');
        schemaDest.append(cfgSchemaRel);
        if (!writeFileBytes(schemaDest, schemaBytes.data(), schemaBytes.size(), err)) return false;

        // Stage `<module>/` resources (variant 0 already written and checked above).
        if (pi > 0u) {
            const std::string viewDir = vDir + "/" + opts.moduleName;
            if (!ensureDir(viewDir, err)) return false;
            if (!writeFileBytes(viewDir + "/view.cbor", viewCborBytes.data(), viewCborBytes.size(), err)) return false;
            for (const RelFile& rf : srcFiles) {
                if (!writeFileBytes(viewDir + "/" + rf.relPath, rf.data.data(), rf.data.size(), err)) return false;
            }
        }

        VariantSpec vs;
        vs.plat = p;
        vs.artifacts.push_back(ArtifactSpec{opts.moduleName, "module-binary", stubRel});
        vs.artifacts.push_back(ArtifactSpec{cfgSchemaId, "schema", cfgSchemaRel});
        vs.artifacts.push_back(ArtifactSpec{viewMetaId, "resource", viewMetaRel});
        for (std::size_t ri = 0; ri < srcFiles.size(); ++ri) {
            const std::string rid = makeResourceArtifactId(opts.moduleName, ri);
            if (!isValidArtifactId(rid)) {
                err = "derived resource artifact id exceeds 128 bytes";
                return false;
            }
            vs.artifacts.push_back(ArtifactSpec{rid, "resource", opts.moduleName + "/" + srcFiles[ri].relPath});
        }
        std::sort(vs.artifacts.begin(), vs.artifacts.end(),
            [](const ArtifactSpec& a, const ArtifactSpec& b) { return a.id < b.id; });
        variants.push_back(std::move(vs));
    }

    // Construct CBOR representation of the view module declaration (4-key logos.schema_commitment [Q5-C1]).
    Bytes fourKeyCommit;
    if (!encodeFourKeyManifestCommitment(fourKeyCommit, err)) return false;

    std::vector<std::pair<Bytes, Bytes>> cfgEntries;
    cfgEntries.emplace_back(cborTstr("root"), cborTstr(lcn::qt_host::kQtViewConfigRootRule));
    cfgEntries.emplace_back(cborTstr("schema_artifact"), cborTstr(cfgSchemaId));
    cfgEntries.emplace_back(cborTstr("schema_commitment"), fourKeyCommit);
    Bytes cfgMap;
    if (!cborMap(std::move(cfgEntries), cfgMap, err)) return false;

    std::vector<std::pair<Bytes, Bytes>> modEntries;
    modEntries.emplace_back(cborTstr("module"), cborTstr(opts.moduleName));
    modEntries.emplace_back(cborTstr("artifact"), cborTstr(opts.moduleName));
    modEntries.emplace_back(cborTstr("configuration"), std::move(cfgMap));
    if (!reqCommitments.empty()) {
        std::vector<Bytes> reqItems;
        for (const ReqEntry& req : reqCommitments) {
            std::vector<std::pair<Bytes, Bytes>> rEntries;
            rEntries.emplace_back(cborTstr("contract"), req.contractCbor);
            rEntries.emplace_back(cborTstr("cardinality"), cborTstr(req.cardinality));
            Bytes rMap;
            if (!cborMap(std::move(rEntries), rMap, err)) return false;
            reqItems.push_back(std::move(rMap));
        }
        modEntries.emplace_back(cborTstr("requires"), cborArray(reqItems));
    }
    if (!perms.empty()) {
        std::vector<Bytes> permItems;
        const Bytes emptyMapBstr = cborBstr(Bytes{0xA0u});
        for (const PermEntry& pe : perms) {
            std::vector<std::pair<Bytes, Bytes>> pEntries;
            pEntries.emplace_back(cborTstr("permission"), cborTstr(pe.permission));
            pEntries.emplace_back(cborTstr("constraints"), emptyMapBstr);
            pEntries.emplace_back(cborTstr("reason"), cborTstr(pe.reason));
            Bytes pMap;
            if (!cborMap(std::move(pEntries), pMap, err)) return false;
            permItems.push_back(std::move(pMap));
        }
        modEntries.emplace_back(cborTstr("requested_permissions"), cborArray(permItems));
    }
    Bytes modDeclCbor;
    if (!cborMap(std::move(modEntries), modDeclCbor, err)) return false;

    // Construct CBOR representation of the variants array (without hashes; `lcn-pkg manifest build` fills hashes).
    std::vector<Bytes> varCborItems;
    for (const VariantSpec& vs : variants) {
        std::vector<std::pair<Bytes, Bytes>> platEntries;
        platEntries.emplace_back(cborTstr("os"), cborTstr(vs.plat.os));
        platEntries.emplace_back(cborTstr("architecture"), cborTstr(vs.plat.architecture));
        Bytes platMap;
        if (!cborMap(std::move(platEntries), platMap, err)) return false;

        std::vector<Bytes> artItems;
        for (const ArtifactSpec& a : vs.artifacts) {
            std::vector<std::pair<Bytes, Bytes>> aEntries;
            aEntries.emplace_back(cborTstr("id"), cborTstr(a.id));
            aEntries.emplace_back(cborTstr("kind"), cborTstr(a.kind));
            aEntries.emplace_back(cborTstr("path"), cborTstr(a.path));
            Bytes aMap;
            if (!cborMap(std::move(aEntries), aMap, err)) return false;
            artItems.push_back(std::move(aMap));
        }
        std::vector<std::pair<Bytes, Bytes>> vEntries;
        vEntries.emplace_back(cborTstr("id"), cborTstr(vs.plat.variantId));
        vEntries.emplace_back(cborTstr("platform"), std::move(platMap));
        vEntries.emplace_back(cborTstr("artifacts"), cborArray(artItems));
        Bytes vMap;
        if (!cborMap(std::move(vEntries), vMap, err)) return false;
        varCborItems.push_back(std::move(vMap));
    }
    const Bytes variantsArrCbor = cborArray(varCborItems);

    // Emit `<outDir>/manifest.edn` (ready for `lcn-pkg manifest build`).
    std::vector<std::pair<Bytes, Bytes>> manifestEntries;
    manifestEntries.emplace_back(cborTstr("package"), cborTstr(opts.packageName));
    manifestEntries.emplace_back(cborTstr("version"), cborTstr(opts.version));
    manifestEntries.emplace_back(cborTstr("modules"), cborArray({modDeclCbor}));
    manifestEntries.emplace_back(cborTstr("variants"), variantsArrCbor);
    Bytes manifestStubCbor;
    if (!cborMap(std::move(manifestEntries), manifestStubCbor, err)) return false;

    CborNode manifestTree;
    if (!decodeCborTree(manifestStubCbor.data(), manifestStubCbor.size(), manifestTree, err)) return false;
    const std::string manifestEdn = toEdn(manifestTree) + "\n";
    if (!writeFileText(opts.outDir + "/manifest.edn", manifestEdn, err)) return false;

    // Emit `<outDir>/view-stage.cbor` for structured `merge-manifest` [Q5-C5].
    std::vector<std::pair<Bytes, Bytes>> stageEntries;
    stageEntries.emplace_back(cborTstr("format"), cborUint(1u));
    stageEntries.emplace_back(cborTstr("package"), cborTstr(opts.packageName));
    stageEntries.emplace_back(cborTstr("version"), cborTstr(opts.version));
    stageEntries.emplace_back(cborTstr("module"), cborTstr(opts.moduleName));
    stageEntries.emplace_back(cborTstr("module_decl"), modDeclCbor);
    stageEntries.emplace_back(cborTstr("variants"), variantsArrCbor);
    Bytes stageCbor;
    if (!cborMap(std::move(stageEntries), stageCbor, err)) return false;
    if (!writeFileBytes(opts.outDir + "/view-stage.cbor", stageCbor.data(), stageCbor.size(), err)) return false;

    return true;
}

bool mergeManifestStages(const MergeManifestOptions& opts, std::string& err)
{
    if (opts.backendStageDir.empty() || opts.viewStageDir.empty() || opts.outDir.empty()) {
        err = "--backend-stage, --view-stage, and --out are required";
        return false;
    }

    // 1. Decode backend `manifest.cbor` and view `view-stage.cbor`.
    Bytes backendRaw;
    if (!readFileBytesNoFollow(opts.backendStageDir + "/manifest.cbor", backendRaw, err)) return false;
    CborNode backendManifest;
    if (!decodeCborTree(backendRaw.data(), backendRaw.size(), backendManifest, err)) {
        err = "backend manifest.cbor decode failed: " + err;
        return false;
    }

    Bytes viewRaw;
    if (!readFileBytesNoFollow(opts.viewStageDir + "/view-stage.cbor", viewRaw, err)) return false;
    CborNode viewStage;
    if (!decodeCborTree(viewRaw.data(), viewRaw.size(), viewStage, err)) {
        err = "view-stage.cbor decode failed: " + err;
        return false;
    }

    const CborNode* bPkg = backendManifest.lookup("package");
    const CborNode* bVer = backendManifest.lookup("version");
    const CborNode* bMods = backendManifest.lookup("modules");
    const CborNode* bVars = backendManifest.lookup("variants");
    if (bPkg == nullptr || bPkg->kind != CborNode::Kind::Tstr || bVer == nullptr || bVer->kind != CborNode::Kind::Tstr
        || bMods == nullptr || bMods->kind != CborNode::Kind::Array || bVars == nullptr
        || bVars->kind != CborNode::Kind::Array) {
        err = "backend manifest.cbor is missing required top-level fields";
        return false;
    }

    const CborNode* vPkg = viewStage.lookup("package");
    const CborNode* vVer = viewStage.lookup("version");
    const CborNode* vModName = viewStage.lookup("module");
    const CborNode* vModDecl = viewStage.lookup("module_decl");
    const CborNode* vVars = viewStage.lookup("variants");
    if (vPkg == nullptr || vPkg->kind != CborNode::Kind::Tstr || vVer == nullptr || vVer->kind != CborNode::Kind::Tstr
        || vModName == nullptr || vModName->kind != CborNode::Kind::Tstr || vModDecl == nullptr
        || vModDecl->kind != CborNode::Kind::Map || vVars == nullptr || vVars->kind != CborNode::Kind::Array) {
        err = "view-stage.cbor is missing required fields";
        return false;
    }

    if (bPkg->text != vPkg->text || bVer->text != vVer->text) {
        err = "package identity mismatch: backend is " + bPkg->text + "@" + bVer->text + ", view is " + vPkg->text + "@"
            + vVer->text;
        return false;
    }

    // 2. Check for duplicate module names.
    const std::string viewMod = vModName->text;
    const std::string viewPrefix = viewMod + "/";
    std::set<std::string> seenModules;
    for (const CborNode& m : bMods->array) {
        const CborNode* mn = m.lookup("module");
        if (mn == nullptr || mn->kind != CborNode::Kind::Tstr) {
            err = "backend module entry missing 'module'";
            return false;
        }
        if (!seenModules.insert(mn->text).second) {
            err = "duplicate module in backend manifest: " + mn->text;
            return false;
        }
    }
    if (!seenModules.insert(viewMod).second) {
        err = "duplicate module name across backend and view stages: " + viewMod;
        return false;
    }

    // 3. Enforce exact matching `(variant id, platform)` sets between backend and view [Q5-C5].
    std::map<PlatformKey, const CborNode*> bByKey;
    for (const CborNode& bv : bVars->array) {
        PlatformKey k;
        if (!extractPlatformKey(bv, k, err)) return false;
        if (bByKey.count(k) > 0u) {
            err = "duplicate backend variant: " + k.id;
            return false;
        }
        bByKey[k] = &bv;
    }
    std::map<PlatformKey, const CborNode*> vByKey;
    for (const CborNode& vv : vVars->array) {
        PlatformKey k;
        if (!extractPlatformKey(vv, k, err)) return false;
        if (vByKey.count(k) > 0u) {
            err = "duplicate view variant: " + k.id;
            return false;
        }
        vByKey[k] = &vv;
    }
    if (bByKey.size() != vByKey.size()) {
        err = "variant set mismatch between backend stage (" + std::to_string(bByKey.size())
            + " variants) and view stage (" + std::to_string(vByKey.size()) + " variants)";
        return false;
    }
    for (const auto& [k, _] : bByKey) {
        if (vByKey.count(k) == 0u) {
            err = "variant/platform mismatch: backend variant '" + k.id + "' (" + k.os + "/" + k.arch
                + (k.abi.empty() ? "" : "/" + k.abi) + ") is not matched by view stage";
            return false;
        }
    }

    // 4. Merge artifacts per variant (preserving backend variant order), checking collisions and
    //    ensuring ZERO `module-binary` artifacts sit inside `<view_module>/` [Q5-C5].
    if (!ensureDir(opts.outDir, err)) return false;
    CborNode mergedVariants;
    mergedVariants.kind = CborNode::Kind::Array;

    for (const CborNode& bv : bVars->array) {
        PlatformKey k;
        if (!extractPlatformKey(bv, k, err)) return false;
        const CborNode& vv = *vByKey.at(k);
        const CborNode* bArts = bv.lookup("artifacts");
        const CborNode* vArts = vv.lookup("artifacts");
        if (bArts == nullptr || bArts->kind != CborNode::Kind::Array || vArts == nullptr
            || vArts->kind != CborNode::Kind::Array) {
            err = "variant '" + k.id + "' missing artifacts array";
            return false;
        }

        std::set<std::string> seenIds;
        std::set<std::string> seenPaths;
        CborNode combinedArts;
        combinedArts.kind = CborNode::Kind::Array;

        auto isSafeRelArtifactPath = [](std::string_view p) -> bool {
            if (p.empty() || p.front() == '/' || p.back() == '/') return false;
            std::size_t pos = 0;
            while (pos < p.size()) {
                const std::size_t sl = p.find('/', pos);
                const std::string_view seg = (sl == std::string_view::npos) ? p.substr(pos) : p.substr(pos, sl - pos);
                if (seg.empty() || seg == "." || seg == "..") return false;
                if (seg.find('\\') != std::string_view::npos) return false;
                if (sl == std::string_view::npos) break;
                pos = sl + 1u;
            }
            return true;
        };

        auto ingestArts = [&](const CborNode& arr, const std::string& stageRoot, bool isBackendStage) -> bool {
            for (const CborNode& a : arr.array) {
                const CborNode* idN = a.lookup("id");
                const CborNode* kindN = a.lookup("kind");
                const CborNode* pathN = a.lookup("path");
                if (idN == nullptr || idN->kind != CborNode::Kind::Tstr || kindN == nullptr
                    || kindN->kind != CborNode::Kind::Tstr || pathN == nullptr || pathN->kind != CborNode::Kind::Tstr) {
                    err = "artifact entry missing id/kind/path in variant '" + k.id + "'";
                    return false;
                }
                if (!isSafeRelArtifactPath(pathN->text)) {
                    err = "unsafe artifact path '" + pathN->text + "' in variant '" + k.id + "'";
                    return false;
                }
                if (!seenIds.insert(idN->text).second) {
                    err = "duplicate artifact id '" + idN->text + "' in variant '" + k.id + "'";
                    return false;
                }
                if (!seenPaths.insert(pathN->text).second) {
                    err = "duplicate artifact path '" + pathN->text + "' in variant '" + k.id + "'";
                    return false;
                }
                const bool insideViewFolder = (pathN->text == viewMod || pathN->text.rfind(viewPrefix, 0) == 0);
                if (isBackendStage && insideViewFolder) {
                    err = "backend-stage artifact '" + pathN->text + "' (kind '" + kindN->text
                        + "') cannot live inside view resource folder '" + viewPrefix + "'";
                    return false;
                }
                if (!isBackendStage && kindN->text == "module-binary" && insideViewFolder) {
                    err = "module-binary artifact '" + pathN->text + "' cannot live inside view resource folder '"
                        + viewPrefix + "'";
                    return false;
                }
                // Copy file with O_NOFOLLOW into `<outDir>/variants/<vid>/<path>`.
                Bytes fileData;
                const std::string srcPath = stageRoot + "/variants/" + k.id + "/" + pathN->text;
                if (!readFileBytesNoFollow(srcPath, fileData, err)) return false;
                const std::string dstPath = opts.outDir + "/variants/" + k.id + "/" + pathN->text;
                if (!writeFileBytes(dstPath, fileData.data(), fileData.size(), err)) return false;

                // Strip `hash` so `lcn-pkg manifest build` recomputes every hash cleanly from disk.
                CborNode cleanArt;
                cleanArt.kind = CborNode::Kind::Map;
                for (const auto& [ak, av] : a.map) {
                    if (ak.kind == CborNode::Kind::Tstr && ak.text == "hash") continue;
                    cleanArt.map.emplace_back(ak, av);
                }
                combinedArts.array.push_back(std::move(cleanArt));
            }
            return true;
        };

        if (!ingestArts(*bArts, opts.backendStageDir, true)) return false;
        if (!ingestArts(*vArts, opts.viewStageDir, false)) return false;

        CborNode mergedVar;
        mergedVar.kind = CborNode::Kind::Map;
        bool replacedArts = false;
        for (const auto& [vk, vval] : bv.map) {
            if (vk.kind == CborNode::Kind::Tstr && vk.text == "artifacts") {
                if (replacedArts) {
                    err = "backend variant has duplicate artifacts key";
                    return false;
                }
                replacedArts = true;
                mergedVar.map.emplace_back(vk, combinedArts);
            } else {
                mergedVar.map.emplace_back(vk, vval);
            }
        }
        mergedVariants.array.push_back(std::move(mergedVar));
    }

    // 5. Assemble merged manifest map and write `<outDir>/manifest.edn`.
    CborNode mergedModules = *bMods;
    mergedModules.array.push_back(*vModDecl);

    CborNode mergedManifest;
    mergedManifest.kind = CborNode::Kind::Map;
    bool replacedModules = false;
    bool replacedVariants = false;
    for (const auto& [mk, mv] : backendManifest.map) {
        if (mk.kind == CborNode::Kind::Tstr && mk.text == "modules") {
            if (replacedModules) {
                err = "backend manifest has duplicate modules key";
                return false;
            }
            replacedModules = true;
            mergedManifest.map.emplace_back(mk, mergedModules);
        } else if (mk.kind == CborNode::Kind::Tstr && mk.text == "variants") {
            if (replacedVariants) {
                err = "backend manifest has duplicate variants key";
                return false;
            }
            replacedVariants = true;
            mergedManifest.map.emplace_back(mk, mergedVariants);
        } else {
            mergedManifest.map.emplace_back(mk, mv);
        }
    }

    const std::string edn = toEdn(mergedManifest) + "\n";
    return writeFileText(opts.outDir + "/manifest.edn", edn, err);
}

}  // namespace lcn::view_kit
