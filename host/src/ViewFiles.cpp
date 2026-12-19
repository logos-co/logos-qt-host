#include "ViewFiles.hpp"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace lcn::qt_host {
namespace {

#if defined(_WIN32)

class ScopedHandle {
public:
    explicit ScopedHandle(HANDLE h = INVALID_HANDLE_VALUE) : h_(h) {}
    ~ScopedHandle() { reset(); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ScopedHandle(ScopedHandle&& o) noexcept : h_(o.h_) { o.h_ = INVALID_HANDLE_VALUE; }
    ScopedHandle& operator=(ScopedHandle&& o) noexcept
    {
        if (this != &o) {
            reset();
            h_ = o.h_;
            o.h_ = INVALID_HANDLE_VALUE;
        }
        return *this;
    }
    HANDLE get() const { return h_; }
    bool valid() const { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    void reset(HANDLE h = INVALID_HANDLE_VALUE)
    {
        if (valid()) ::CloseHandle(h_);
        h_ = h;
    }

private:
    HANDLE h_;
};

std::optional<std::wstring> utf8ToWide(std::string_view s)
{
    if (s.empty()) return std::wstring();
    const int need
        = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return std::nullopt;
    std::wstring out(static_cast<std::size_t>(need), L'\0');
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), out.data(), need)
        <= 0)
        return std::nullopt;
    return out;
}

std::optional<std::string> wideToUtf8(std::wstring_view ws)
{
    if (ws.empty()) return std::string();
    const int need = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return std::nullopt;
    std::string out(static_cast<std::size_t>(need), '\0');
    if (::WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, ws.data(), static_cast<int>(ws.size()), out.data(), need, nullptr, nullptr)
        <= 0)
        return std::nullopt;
    return out;
}

bool isAsciiAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

char upperAscii(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c; }

// Validates that `p` is a normalized Windows drive-letter non-root path (`X:/...` or `X:\...`)
// without empty, `.`, or `..` segments, and outputs forward-slash normalized form plus components.
bool parseWinAbsoluteFolder(const std::string& p, std::string& normFwd, std::vector<std::string>& segments)
{
    segments.clear();
    normFwd.clear();
    if (p.size() < 4u || !isAsciiAlpha(p[0]) || p[1] != ':' || (p[2] != '/' && p[2] != '\\')) return false;
    if (p.find('\0') != std::string::npos) return false;
    if (p.back() == '/' || p.back() == '\\') return false;

    normFwd.push_back(upperAscii(p[0]));
    normFwd.push_back(':');

    std::size_t pos = 3u;
    while (pos < p.size()) {
        std::size_t sep = p.find_first_of("/\\", pos);
        const bool isLast = (sep == std::string::npos);
        const std::string seg = isLast ? p.substr(pos) : p.substr(pos, sep - pos);
        if (seg.empty() || seg == "." || seg == ".." || seg.find(':') != std::string::npos) return false;
        segments.push_back(seg);
        normFwd.push_back('/');
        normFwd += seg;
        if (isLast) break;
        pos = sep + 1u;
    }
    return !segments.empty();
}

// Walks every directory component from drive root `X:\` down to `segments`, refusing any
// NTFS symlink / junction (`FILE_ATTRIBUTE_REPARSE_POINT`) or non-directory, and checks
// `GetFinalPathNameByHandleW` against `normFwd` to guarantee canonical form.
bool verifyCanonicalWinDirectory(
    const std::string& resourceFolder, std::string& canonicalFwdOut, std::wstring& canonicalWinOut, std::string& err)
{
    std::string normFwd;
    std::vector<std::string> segments;
    if (!parseWinAbsoluteFolder(resourceFolder, normFwd, segments)) {
        err = "resource_folder must be an absolute non-root path";
        return false;
    }

    std::wstring curW;
    curW.push_back(static_cast<wchar_t>(normFwd[0]));
    curW += L":";

    ScopedHandle finalDir;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        auto segW = utf8ToWide(segments[i]);
        if (!segW.has_value()) {
            err = "resource_folder contains invalid UTF-8";
            return false;
        }
        curW += L"\\";
        curW += *segW;
        ScopedHandle dh(
            ::CreateFileW(curW.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!dh.valid()) {
            err = "resource_folder cannot be opened as directory";
            return false;
        }
        FILE_BASIC_INFO binfo{};
        if (!::GetFileInformationByHandleEx(dh.get(), FileBasicInfo, &binfo, sizeof(binfo))) {
            err = "resource_folder attributes could not be queried";
            return false;
        }
        if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            err = "resource_folder is not canonical (contains symlinks or non-normal components)";
            return false;
        }
        if ((binfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            err = "resource_folder is not a directory";
            return false;
        }
        if (i + 1u == segments.size()) finalDir = std::move(dh);
    }

    const DWORD need = ::GetFinalPathNameByHandleW(finalDir.get(), nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (need == 0) {
        err = "resource_folder cannot be resolved";
        return false;
    }
    std::wstring finalW(need, L'\0');
    const DWORD got
        = ::GetFinalPathNameByHandleW(finalDir.get(), finalW.data(), need, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (got == 0 || got >= need) {
        err = "resource_folder cannot be resolved";
        return false;
    }
    finalW.resize(got);
    if (finalW.rfind(L"\\\\?\\", 0) == 0) {
        finalW.erase(0, 4u);
    }
    // Every directory segment of `curW` was already opened with
    // `FILE_FLAG_OPEN_REPARSE_POINT` and verified to have zero
    // `FILE_ATTRIBUTE_REPARSE_POINT`. Expand any Windows 8.3 short-path
    // components (e.g. `RUNNER~1` -> `runneradmin` from `%TEMP%`) via
    // `GetLongPathNameW` (which does NOT follow symlinks/junctions or resolve
    // `subst` drives) and compare case-insensitively with `CompareStringOrdinal`
    // to match NTFS semantics while still rejecting `subst` aliases.
    const DWORD longNeed = ::GetLongPathNameW(curW.c_str(), nullptr, 0);
    if (longNeed == 0) {
        err = "resource_folder cannot be resolved";
        return false;
    }
    std::wstring longCurW(longNeed, L'\0');
    const DWORD longGot = ::GetLongPathNameW(curW.c_str(), longCurW.data(), longNeed);
    if (longGot == 0 || longGot >= longNeed) {
        err = "resource_folder cannot be resolved";
        return false;
    }
    longCurW.resize(longGot);
    if (::CompareStringOrdinal(
            longCurW.c_str(), static_cast<int>(longCurW.size()), finalW.c_str(), static_cast<int>(finalW.size()), TRUE)
        != CSTR_EQUAL) {
        err = "resource_folder is not canonical (contains symlinks or non-normal components)";
        return false;
    }
    auto finalUtf8 = wideToUtf8(finalW);
    if (!finalUtf8.has_value()) {
        err = "resource_folder canonical path is not valid UTF-8";
        return false;
    }
    std::string finalFwd = *finalUtf8;
    for (char& c : finalFwd) {
        if (c == '\\') c = '/';
    }
    if (!finalFwd.empty() && isAsciiAlpha(finalFwd[0])) finalFwd[0] = upperAscii(finalFwd[0]);

    canonicalFwdOut = std::move(finalFwd);
    canonicalWinOut = std::move(finalW);
    return true;
}

ScopedHandle openRegularAtNoFollowWin(const std::wstring& rootWin, std::string_view relPath, std::uint64_t& sizeOut,
    std::string& err, bool* notFoundOut = nullptr)
{
    if (notFoundOut != nullptr) *notFoundOut = false;
    std::string relErr;
    if (!validateRelativePath(relPath, &relErr)) {
        err = "invalid relative path: " + relErr;
        return ScopedHandle{};
    }

    std::wstring curW = rootWin;
    std::size_t pos = 0;
    while (pos < relPath.size()) {
        const std::size_t slash = relPath.find('/', pos);
        const bool isLast = (slash == std::string_view::npos);
        const std::string_view comp = isLast ? relPath.substr(pos) : relPath.substr(pos, slash - pos);
        auto compW = utf8ToWide(comp);
        if (!compW.has_value()) {
            err = "invalid UTF-8 in relative path '" + std::string(relPath) + "'";
            return ScopedHandle{};
        }
        curW += L"\\";
        curW += *compW;

        if (!isLast) {
            ScopedHandle dh(::CreateFileW(curW.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            if (!dh.valid()) {
                const DWORD e = ::GetLastError();
                if (notFoundOut != nullptr && (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)) {
                    *notFoundOut = true;
                }
                err = "cannot open '" + std::string(relPath) + "'";
                return ScopedHandle{};
            }
            FILE_BASIC_INFO binfo{};
            if (!::GetFileInformationByHandleEx(dh.get(), FileBasicInfo, &binfo, sizeof(binfo))) {
                err = "cannot inspect directory component in '" + std::string(relPath) + "'";
                return ScopedHandle{};
            }
            if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                err = "symlink refused while resolving '" + std::string(relPath) + "'";
                return ScopedHandle{};
            }
            if ((binfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                err = "path component is not a directory in '" + std::string(relPath) + "'";
                return ScopedHandle{};
            }
            pos = slash + 1u;
            continue;
        }

        ScopedHandle fh(::CreateFileW(curW.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!fh.valid()) {
            const DWORD e = ::GetLastError();
            if (notFoundOut != nullptr && (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)) {
                *notFoundOut = true;
            }
            err = "cannot open '" + std::string(relPath) + "'";
            return ScopedHandle{};
        }
        if (::GetFileType(fh.get()) != FILE_TYPE_DISK) {
            err = "'" + std::string(relPath) + "' is not a regular file";
            return ScopedHandle{};
        }
        FILE_BASIC_INFO binfo{};
        if (!::GetFileInformationByHandleEx(fh.get(), FileBasicInfo, &binfo, sizeof(binfo))) {
            err = "cannot inspect '" + std::string(relPath) + "'";
            return ScopedHandle{};
        }
        if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            err = "symlink refused while resolving '" + std::string(relPath) + "'";
            return ScopedHandle{};
        }
        if ((binfo.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
            err = "'" + std::string(relPath) + "' is not a regular file";
            return ScopedHandle{};
        }
        LARGE_INTEGER fsize{};
        if (!::GetFileSizeEx(fh.get(), &fsize) || fsize.QuadPart < 0) {
            err = "cannot stat '" + std::string(relPath) + "'";
            return ScopedHandle{};
        }
        sizeOut = static_cast<std::uint64_t>(fsize.QuadPart);
        return fh;
    }
    err = "empty relative path";
    return ScopedHandle{};
}

bool readAllBoundedWin(HANDLE h, std::size_t maxBytes, std::vector<std::uint8_t>& out, std::string& err)
{
    out.clear();
    std::uint8_t buf[4096];
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, buf, sizeof(buf), &got, nullptr)) {
            const DWORD e = ::GetLastError();
            if (e == ERROR_HANDLE_EOF) break;
            err = "read failed";
            return false;
        }
        if (got == 0) break;
        const auto un = static_cast<std::size_t>(got);
        if (out.size() + un > maxBytes) {
            err = "file exceeds maximum allowed size";
            return false;
        }
        out.insert(out.end(), buf, buf + un);
    }
    return true;
}

bool readExactHeadWin(HANDLE h, std::uint8_t* dst, std::size_t need, std::string& err)
{
    std::size_t gotTotal = 0;
    while (gotTotal < need) {
        DWORD got = 0;
        if (!::ReadFile(h, dst + gotTotal, static_cast<DWORD>(need - gotTotal), &got, nullptr)) {
            const DWORD e = ::GetLastError();
            if (e == ERROR_HANDLE_EOF) {
                err = "file is shorter than required header";
                return false;
            }
            err = "read failed";
            return false;
        }
        if (got == 0) {
            err = "file is shorter than required header";
            return false;
        }
        gotTotal += static_cast<std::size_t>(got);
    }
    return true;
}

#else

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

#endif

std::uint32_t readBe32(const std::uint8_t* p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
        | (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

bool validatePngHeaderBytes(const std::uint8_t hdr[24], std::uint32_t& wOut, std::uint32_t& hOut, std::string& err)
{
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

#if defined(_WIN32)
bool validatePngIconWin(HANDLE h, std::uint64_t fileSize, std::uint32_t& wOut, std::uint32_t& hOut, std::string& err)
{
    if (fileSize == 0u || fileSize > kMaxViewIconBytes) {
        err = "icon file size must be 1..262144 bytes";
        return false;
    }
    std::uint8_t hdr[24];
    if (!readExactHeadWin(h, hdr, sizeof(hdr), err)) {
        err = "icon PNG header truncated";
        return false;
    }
    return validatePngHeaderBytes(hdr, wOut, hOut, err);
}
#else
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
    return validatePngHeaderBytes(hdr, wOut, hOut, err);
}
#endif

}  // namespace

ParseResult<ValidatedViewFiles> validateViewResourceFolder(const std::string& resourceFolder)
{
    ParseResult<ValidatedViewFiles> res;
#if defined(_WIN32)
    std::string canonical;
    std::wstring canonicalWin;
    if (!verifyCanonicalWinDirectory(resourceFolder, canonical, canonicalWin, res.error)) {
        return res;
    }

    std::uint64_t cborSize = 0;
    ScopedHandle cborH = openRegularAtNoFollowWin(canonicalWin, "view.cbor", cborSize, res.error);
    if (!cborH.valid()) return res;
    if (cborSize == 0u || cborSize > kMaxViewCborBytes) {
        res.error = "view.cbor size must be 1..4096 bytes";
        return res;
    }
    std::vector<std::uint8_t> cborBytes;
    if (!readAllBoundedWin(cborH.get(), kMaxViewCborBytes, cborBytes, res.error)) return res;

    auto mdRes = decodeViewMetadata(cborBytes.data(), cborBytes.size());
    if (!mdRes.value.has_value()) {
        res.error = mdRes.error;
        return res;
    }
    ViewMetadata md = std::move(*mdRes.value);

    std::uint64_t entrySize = 0;
    ScopedHandle entryH = openRegularAtNoFollowWin(canonicalWin, md.entry, entrySize, res.error);
    if (!entryH.valid()) return res;
    if (entrySize == 0u) {
        res.error = "view entry QML file is empty";
        return res;
    }

    ValidatedViewFiles out;
    out.canonicalResourceFolder = canonical;
    out.entryAbsPath = canonical + "/" + md.entry;
    if (md.icon.has_value()) {
        std::uint64_t iconSize = 0;
        ScopedHandle iconH = openRegularAtNoFollowWin(canonicalWin, *md.icon, iconSize, res.error);
        if (!iconH.valid()) return res;
        if (!validatePngIconWin(iconH.get(), iconSize, out.iconWidth, out.iconHeight, res.error)) {
            return res;
        }
        out.iconAbsPath = canonical + "/" + *md.icon;
    }
    out.metadata = std::move(md);
    res.value = std::move(out);
    return res;
#else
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
#endif
}

ParseResult<ViewBackendFiles> loadOptionalViewBackendFiles(const std::string& canonicalResourceFolder)
{
    ParseResult<ViewBackendFiles> res;
#if defined(_WIN32)
    std::string canonical;
    std::wstring canonicalWin;
    if (!verifyCanonicalWinDirectory(canonicalResourceFolder, canonical, canonicalWin, res.error)) {
        return res;
    }
    enum class OptionalStatus { Missing, Present, Error };
    auto readOptional = [&](const char* name, std::vector<std::uint8_t>& out, std::string& err) -> OptionalStatus {
        std::uint64_t fsize = 0;
        bool notFound = false;
        ScopedHandle fh = openRegularAtNoFollowWin(canonicalWin, name, fsize, err, &notFound);
        if (!fh.valid()) {
            if (notFound) {
                err.clear();
                return OptionalStatus::Missing;
            }
            return OptionalStatus::Error;
        }
        if (fsize == 0u || fsize > kMaxBackendDescBytes) {
            err = std::string("'") + name + "' size must be 1..4194304 bytes";
            return OptionalStatus::Error;
        }
        if (!readAllBoundedWin(fh.get(), kMaxBackendDescBytes, out, err)) {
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
#else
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
#endif
}

}  // namespace lcn::qt_host
