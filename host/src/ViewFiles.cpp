#include "ViewFiles.hpp"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace lcn::qt_host {
namespace {

class ScopedFd {
public:
    explicit ScopedFd(int fd = -1) : fd_(fd) {}
    ~ScopedFd() { reset(); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& o) noexcept
    {
        if (this != &o) {
            reset();
            fd_ = o.fd_;
            o.fd_ = -1;
        }
        return *this;
    }
    int get() const { return fd_; }
    bool valid() const { return fd_ >= 0; }
    void reset(int fd = -1)
    {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_;
};

// Opens a validated relative path inside `rootDirFd` without following ANY symlink at any
// component (`O_NOFOLLOW` on every directory and final component).
ScopedFd openRegularAtNoFollow(int rootDirFd, std::string_view relPath, struct stat& stOut, std::string& err)
{
    std::string relErr;
    if (!validateRelativePath(relPath, &relErr)) {
        err = "invalid relative path: " + relErr;
        return ScopedFd{};
    }

    int curFd = rootDirFd;
    ScopedFd ownedDir;
    std::size_t pos = 0;
    while (pos < relPath.size()) {
        const std::size_t slash = relPath.find('/', pos);
        const bool isLast = (slash == std::string_view::npos);
        const std::string comp(isLast ? relPath.substr(pos) : relPath.substr(pos, slash - pos));

        int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
#ifdef O_NONBLOCK
        flags |= O_NONBLOCK;
#endif
        if (!isLast) {
            flags |= O_DIRECTORY;
        }
        const int nextFd = ::openat(curFd, comp.c_str(), flags);
        if (nextFd < 0) {
            if (errno == ELOOP) {
                err = "symlink refused while resolving '" + std::string(relPath) + "'";
            } else {
                err = "cannot open '" + std::string(relPath) + "': " + std::strerror(errno);
            }
            return ScopedFd{};
        }

        if (isLast) {
            ScopedFd fileFd(nextFd);
            if (::fstat(fileFd.get(), &stOut) != 0) {
                err = "fstat failed for '" + std::string(relPath) + "'";
                return ScopedFd{};
            }
            if (!S_ISREG(stOut.st_mode)) {
                err = "'" + std::string(relPath) + "' is not a regular file";
                return ScopedFd{};
            }
            return fileFd;
        } else {
            struct stat dst{};
            if (::fstat(nextFd, &dst) != 0 || !S_ISDIR(dst.st_mode)) {
                ::close(nextFd);
                err = "path component is not a directory in '" + std::string(relPath) + "'";
                return ScopedFd{};
            }
            ownedDir.reset(nextFd);
            curFd = ownedDir.get();
            pos = slash + 1u;
        }
    }
    err = "empty relative path";
    return ScopedFd{};
}

bool readAllBounded(int fd, std::size_t maxBytes, std::vector<std::uint8_t>& out, std::string& err)
{
    out.clear();
    std::uint8_t buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::string("read failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) break;
        const auto un = static_cast<std::size_t>(n);
        if (out.size() + un > maxBytes) {
            err = "file exceeds maximum allowed size";
            return false;
        }
        out.insert(out.end(), buf, buf + un);
    }
    return true;
}

bool readExactHead(int fd, std::uint8_t* dst, std::size_t need, std::string& err)
{
    std::size_t got = 0;
    while (got < need) {
        const ssize_t n = ::read(fd, dst + got, need - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::string("read failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            err = "file is shorter than required header";
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

std::uint32_t readBe32(const std::uint8_t* p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
        | (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

bool validatePngIconFd(int fd, const struct stat& st, std::uint32_t& wOut, std::uint32_t& hOut, std::string& err)
{
    if (st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > kMaxViewIconBytes) {
        err = "icon file size must be 1..262144 bytes";
        return false;
    }
  // 8-byte PNG signature + 4-byte length + 4-byte "IHDR" + 4-byte width + 4-byte height = 24 bytes.
    std::uint8_t hdr[24];
    if (!readExactHead(fd, hdr, sizeof(hdr), err)) {
        err = "icon PNG header truncated";
        return false;
    }
    static constexpr std::uint8_t kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(hdr, kPngSig, 8) != 0) {
        err = "icon does not start with valid PNG signature";
        return false;
    }
    const std::uint32_t ihdrLen = readBe32(hdr + 8);
    if (ihdrLen != 13u || std::memcmp(hdr + 12, "IHDR", 4) != 0) {
        err = "icon first PNG chunk is not valid 13-byte IHDR";
        return false;
    }
    const std::uint32_t w = readBe32(hdr + 16);
    const std::uint32_t h = readBe32(hdr + 20);
    if (w == 0u || h == 0u || w > kMaxViewIconDim || h > kMaxViewIconDim) {
        err = "icon PNG dimensions out of 1..1024 bounds";
        return false;
    }
    wOut = w;
    hOut = h;
    return true;
}

}  // namespace

ParseResult<ValidatedViewFiles> validateViewResourceFolder(const std::string& resourceFolder)
{
    ParseResult<ValidatedViewFiles> res;
    if (resourceFolder.empty() || resourceFolder[0] != '/' || resourceFolder == "/") {
        res.error = "resource_folder must be an absolute non-root path";
        return res;
    }

  // Canonicalize and require that the configured path is already canonical (no symlink in path).
    char realBuf[PATH_MAX];
    if (::realpath(resourceFolder.c_str(), realBuf) == nullptr) {
        res.error = std::string("resource_folder cannot be resolved: ") + std::strerror(errno);
        return res;
    }
    const std::string canonical(realBuf);
    if (canonical != resourceFolder) {
        res.error = "resource_folder is not canonical (contains symlinks or non-normal components)";
        return res;
    }

    const int dfd = ::open(canonical.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) {
        res.error = std::string("resource_folder cannot be opened as directory: ") + std::strerror(errno);
        return res;
    }
    ScopedFd rootFd(dfd);
    struct stat rootSt{};
    if (::fstat(rootFd.get(), &rootSt) != 0 || !S_ISDIR(rootSt.st_mode)) {
        res.error = "resource_folder is not a directory";
        return res;
    }

  // 1. Open and read `view.cbor` without following symlinks.
    struct stat cborSt{};
    ScopedFd cborFd = openRegularAtNoFollow(rootFd.get(), "view.cbor", cborSt, res.error);
    if (!cborFd.valid()) return res;
    if (cborSt.st_size <= 0 || static_cast<std::uint64_t>(cborSt.st_size) > kMaxViewCborBytes) {
        res.error = "view.cbor size must be 1..4096 bytes";
        return res;
    }
    std::vector<std::uint8_t> cborBytes;
    if (!readAllBounded(cborFd.get(), kMaxViewCborBytes, cborBytes, res.error)) return res;

    auto mdRes = decodeViewMetadata(cborBytes.data(), cborBytes.size());
    if (!mdRes.value.has_value()) {
        res.error = mdRes.error;
        return res;
    }
    ViewMetadata md = std::move(*mdRes.value);

  // 2. Verify `entry` via openat(..., O_NOFOLLOW) inside resource_folder.
    struct stat entrySt{};
    ScopedFd entryFd = openRegularAtNoFollow(rootFd.get(), md.entry, entrySt, res.error);
    if (!entryFd.valid()) return res;
    if (entrySt.st_size <= 0) {
        res.error = "view entry QML file is empty";
        return res;
    }

  // 3. Verify optional `icon` via openat(..., O_NOFOLLOW) + PNG signature + IHDR bounds.
    ValidatedViewFiles out;
    out.canonicalResourceFolder = canonical;
    out.entryAbsPath = canonical + "/" + md.entry;
    if (md.icon.has_value()) {
        struct stat iconSt{};
        ScopedFd iconFd = openRegularAtNoFollow(rootFd.get(), *md.icon, iconSt, res.error);
        if (!iconFd.valid()) return res;
        if (!validatePngIconFd(iconFd.get(), iconSt, out.iconWidth, out.iconHeight, res.error)) {
            return res;
        }
        out.iconAbsPath = canonical + "/" + *md.icon;
    }
    out.metadata = std::move(md);
    res.value = std::move(out);
    return res;
}

ParseResult<ViewBackendFiles> loadOptionalViewBackendFiles(const std::string& canonicalResourceFolder)
{
    ParseResult<ViewBackendFiles> res;
    if (canonicalResourceFolder.empty() || canonicalResourceFolder[0] != '/' || canonicalResourceFolder == "/") {
        res.error = "resource_folder must be an absolute non-root path";
        return res;
    }

    const int dfd = ::open(canonicalResourceFolder.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) {
        res.error = std::string("resource_folder cannot be opened as directory: ") + std::strerror(errno);
        return res;
    }
    ScopedFd rootFd(dfd);

    enum class OptionalStatus { Missing, Present, Error };
    auto readOptional = [&](const char* name, std::vector<std::uint8_t>& out, std::string& err) -> OptionalStatus {
        int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
#ifdef O_NONBLOCK
        flags |= O_NONBLOCK;
#endif
        const int fd = ::openat(rootFd.get(), name, flags);
        if (fd < 0) {
            if (errno == ENOENT) return OptionalStatus::Missing;
            if (errno == ELOOP) {
                err = std::string("symlink refused while resolving '") + name + "'";
            } else {
                err = std::string("cannot open '") + name + "': " + std::strerror(errno);
            }
            return OptionalStatus::Error;
        }
        ScopedFd fileFd(fd);
        struct stat st{};
        if (::fstat(fileFd.get(), &st) != 0) {
            err = std::string("fstat failed for '") + name + "'";
            return OptionalStatus::Error;
        }
        if (!S_ISREG(st.st_mode)) {
            err = std::string("'") + name + "' is not a regular file";
            return OptionalStatus::Error;
        }
        if (st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > kMaxBackendDescBytes) {
            err = std::string("'") + name + "' size must be 1..4194304 bytes";
            return OptionalStatus::Error;
        }
        if (!readAllBounded(fileFd.get(), kMaxBackendDescBytes, out, err)) {
            return OptionalStatus::Error;
        }
        if (out.empty()) {
            err = std::string("'") + name + "' is empty";
            return OptionalStatus::Error;
        }
        return OptionalStatus::Present;
    };

    ViewBackendFiles out;
    const OptionalStatus lcnbdSt = readOptional("backend.lcnbd", out.lcnbdBytes, res.error);
    if (lcnbdSt == OptionalStatus::Error) return res;

    const OptionalStatus schemaSt = readOptional("backend.schema.cbor", out.schemaCborBytes, res.error);
    if (schemaSt == OptionalStatus::Error) return res;

    if (lcnbdSt == OptionalStatus::Missing && schemaSt == OptionalStatus::Missing) {
        out.present = false;
        res.value = std::move(out);
        return res;
    }
    if (lcnbdSt != OptionalStatus::Present || schemaSt != OptionalStatus::Present) {
        res.error = "backend.lcnbd and backend.schema.cbor must both be present or both absent";
        return res;
    }
    out.present = true;
    res.value = std::move(out);
    return res;
}

}  // namespace lcn::qt_host
