#include "HostPaths.hpp"

#include "CborMin.hpp"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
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

constexpr std::size_t kMaxEmbedderNameBytes = 128u;
constexpr std::size_t kMaxEmbedderNameFileBytes = 256u;
constexpr std::size_t kMaxInfoPlistBytes = 65536u;

#if defined(_WIN32)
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
#endif

std::string parentDir(const std::string& path)
{
#if defined(_WIN32)
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) return {};
    if (slash == 2u && path.size() >= 3u && path[1] == ':') {
        return path.substr(0, 3u);
    }
    if (slash == 0u) return "/";
    return path.substr(0, slash);
#else
    const std::size_t slash = path.rfind('/');
    if (slash == std::string::npos || slash == 0u) return "/";
    return path.substr(0, slash);
#endif
}

bool dirExists(const std::string& p)
{
#if defined(_WIN32)
    auto w = utf8ToWide(p);
    if (!w.has_value() || w->empty()) return false;
    const DWORD attrs = ::GetFileAttributesW(w->c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

#if !defined(_WIN32)
bool fileExists(const std::string& p)
{
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool pathIsUnder(const std::string& p, const char* root)
{
    const std::size_t rlen = std::strlen(root);
    if (p.size() < rlen) return false;
    if (p.compare(0, rlen, root) != 0) return false;
    return p.size() == rlen || p[rlen] == '/';
}
#endif

// Matches `check/src/beside.c`'s exact G1153 bundle check: `.../X.app/Contents/MacOS`.
bool isMacBundleExeDir(std::string_view exeDir)
{
    constexpr std::string_view kTail = "/Contents/MacOS";
    if (exeDir.size() <= kTail.size() + 4u) return false;
    if (exeDir.substr(exeDir.size() - kTail.size()) != kTail) return false;
    const std::size_t appPos = exeDir.size() - kTail.size() - 4u;
    return exeDir.substr(appPos, 4u) == ".app";
}

// Reads a bounded regular file using the same non-blocking open + fstat check as `beside.c`.
std::optional<std::string> readBoundedRegularFile(const std::string& path, std::size_t maxBytes)
{
#if defined(_WIN32)
    auto w = utf8ToWide(path);
    if (!w.has_value() || w->empty()) return std::nullopt;
    HANDLE h = ::CreateFileW(w->c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    if (::GetFileType(h) != FILE_TYPE_DISK) {
        ::CloseHandle(h);
        return std::nullopt;
    }
    FILE_BASIC_INFO binfo{};
    if (!::GetFileInformationByHandleEx(h, FileBasicInfo, &binfo, sizeof(binfo))
        || (binfo.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))
            != 0) {
        ::CloseHandle(h);
        return std::nullopt;
    }
    LARGE_INTEGER fsize{};
    if (!::GetFileSizeEx(h, &fsize) || fsize.QuadPart < 0 || static_cast<std::uint64_t>(fsize.QuadPart) > maxBytes) {
        ::CloseHandle(h);
        return std::nullopt;
    }
    std::string out;
    out.reserve(static_cast<std::size_t>(fsize.QuadPart));
    char buf[1024];
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, buf, sizeof(buf), &got, nullptr)) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(h);
            if (err == ERROR_HANDLE_EOF) return out;
            return std::nullopt;
        }
        if (got == 0) break;
        if (out.size() + static_cast<std::size_t>(got) > maxBytes) {
            ::CloseHandle(h);
            return std::nullopt;
        }
        out.append(buf, static_cast<std::size_t>(got));
    }
    ::CloseHandle(h);
    return out;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return std::nullopt;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0
        || static_cast<std::uint64_t>(st.st_size) > maxBytes) {
        ::close(fd);
        return std::nullopt;
    }
    std::string out;
    out.reserve(static_cast<std::size_t>(st.st_size));
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return std::nullopt;
        }
        if (n == 0) break;
        if (out.size() + static_cast<std::size_t>(n) > maxBytes) {
            ::close(fd);
            return std::nullopt;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
#endif
}

std::optional<std::string> readEmbedderNameFile(const std::string& path)
{
    auto raw = readBoundedRegularFile(path, kMaxEmbedderNameFileBytes);
    if (!raw.has_value()) return std::nullopt;
    // Strip at most one trailing LF (reject embedded newlines/CR via validateOneLineText).
    if (!raw->empty() && raw->back() == '\n') raw->pop_back();
    if (!validateOneLineText(*raw, kMaxEmbedderNameBytes)) return std::nullopt;
    return raw;
}

std::string unescapeXmlEntities(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '&') {
            if (s.substr(i, 5u) == "&amp;") {
                out.push_back('&');
                i += 5u;
                continue;
            }
            if (s.substr(i, 4u) == "&lt;") {
                out.push_back('<');
                i += 4u;
                continue;
            }
            if (s.substr(i, 4u) == "&gt;") {
                out.push_back('>');
                i += 4u;
                continue;
            }
            if (s.substr(i, 6u) == "&quot;") {
                out.push_back('"');
                i += 6u;
                continue;
            }
            if (s.substr(i, 6u) == "&apos;") {
                out.push_back('\'');
                i += 6u;
                continue;
            }
        }
        out.push_back(s[i]);
        ++i;
    }
    return out;
}

std::optional<std::string> findPlistStringKey(std::string_view xml, std::string_view keyName)
{
    const std::string needle = "<key>" + std::string(keyName) + "</key>";
    std::size_t pos = 0;
    while ((pos = xml.find(needle, pos)) != std::string_view::npos) {
        pos += needle.size();
        while (pos < xml.size() && (xml[pos] == ' ' || xml[pos] == '\t' || xml[pos] == '\n' || xml[pos] == '\r')) {
            ++pos;
        }
        constexpr std::string_view kStrOpen = "<string>";
        constexpr std::string_view kStrClose = "</string>";
        if (xml.substr(pos, kStrOpen.size()) != kStrOpen) continue;
        pos += kStrOpen.size();
        const std::size_t end = xml.find(kStrClose, pos);
        if (end == std::string_view::npos) return std::nullopt;
        std::string val = unescapeXmlEntities(xml.substr(pos, end - pos));
        if (validateOneLineText(val, kMaxEmbedderNameBytes)) return val;
        return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

ResolvedHostPaths resolveHostPaths(
    const std::string& selfPath, std::string_view fallbackQmlDir, std::string_view fallbackPluginsDir)
{
    ResolvedHostPaths out;
    out.exeDir = parentDir(selfPath);
    out.prefixDir = parentDir(out.exeDir);
    out.isMacBundle = isMacBundleExeDir(out.exeDir);

#if defined(_WIN32)
    const std::string adapterLibName = "lcn_qml_adapter.dll";
#elif defined(__APPLE__)
    const std::string adapterLibName = "liblcn_qml_adapter.dylib";
#else
    const std::string adapterLibName = "liblcn_qml_adapter.so";
#endif

#if !defined(_WIN32)
    if (out.isMacBundle) {
        // `prefixDir` is `<App>.app/Contents`.
        const std::string frameworksDir = out.prefixDir + "/Frameworks";
        out.appLibDir = dirExists(frameworksDir) ? frameworksDir : (out.prefixDir + "/lib");
        const std::string libexecAdapterDir = out.prefixDir + "/libexec/lcn-qt-host";
        if (!fileExists(libexecAdapterDir + "/" + adapterLibName) && fileExists(frameworksDir + "/" + adapterLibName)) {
            out.adapterDir = frameworksDir;
        } else {
            out.adapterDir = libexecAdapterDir;
        }
        out.adapterPath = out.adapterDir + "/" + adapterLibName;

        const std::string bundleQml = out.prefixDir + "/Resources/qt/qml";
        const std::string bundlePlugins = out.prefixDir + "/PlugIns";
        if (dirExists(bundleQml)) {
            out.resolvedQmlDir = bundleQml;
            out.usingBundleQml = true;
        } else {
            out.resolvedQmlDir = std::string(fallbackQmlDir);
        }
        if (dirExists(bundlePlugins)) {
            out.resolvedPluginsDir = bundlePlugins;
            out.usingBundlePlugins = true;
        } else {
            out.resolvedPluginsDir = std::string(fallbackPluginsDir);
        }
    } else
#endif
    {
        out.appLibDir = out.prefixDir + "/lib";
        out.adapterDir = out.prefixDir + "/libexec/lcn-qt-host";
        out.adapterPath = out.adapterDir + "/" + adapterLibName;

        const std::string bundleQml = out.prefixDir + "/lib/qt-6/qml";
        const std::string bundlePlugins = out.prefixDir + "/lib/qt-6/plugins";
        if (dirExists(bundleQml)) {
            out.resolvedQmlDir = bundleQml;
            out.usingBundleQml = true;
#if defined(_WIN32)
        } else if (dirExists(out.prefixDir + "/qml")) {
            out.resolvedQmlDir = out.prefixDir + "/qml";
            out.usingBundleQml = true;
        } else if (dirExists(out.exeDir + "/qml")) {
            out.resolvedQmlDir = out.exeDir + "/qml";
            out.usingBundleQml = true;
#endif
        } else {
            out.resolvedQmlDir = std::string(fallbackQmlDir);
        }
        if (dirExists(bundlePlugins)) {
            out.resolvedPluginsDir = bundlePlugins;
            out.usingBundlePlugins = true;
#if defined(_WIN32)
        } else if (dirExists(out.prefixDir + "/plugins")) {
            out.resolvedPluginsDir = out.prefixDir + "/plugins";
            out.usingBundlePlugins = true;
        } else if (dirExists(out.exeDir + "/plugins")) {
            out.resolvedPluginsDir = out.exeDir + "/plugins";
            out.usingBundlePlugins = true;
#endif
        } else {
            out.resolvedPluginsDir = std::string(fallbackPluginsDir);
        }
    }

    return out;
}

std::vector<std::string> buildSandboxExtraReadOnly(const ResolvedHostPaths& paths)
{
#if defined(_WIN32)
    (void)paths;
    return {};
#else
    std::vector<std::string> raw;
    auto pushColonList = [&](std::string_view sv) {
        if (sv.empty()) return;
        std::size_t pos = 0;
        while (pos <= sv.size()) {
            const std::size_t colon = sv.find(':', pos);
            const std::string_view part
                = colon == std::string_view::npos ? sv.substr(pos) : sv.substr(pos, colon - pos);
            if (!part.empty()) raw.emplace_back(part);
            if (colon == std::string_view::npos) break;
            pos = colon + 1u;
        }
    };

    if (!paths.adapterDir.empty()) raw.push_back(paths.adapterDir);
    if (!paths.appLibDir.empty()) raw.push_back(paths.appLibDir);
    pushColonList(paths.resolvedQmlDir);
    pushColonList(paths.resolvedPluginsDir);
#if defined(__APPLE__)
    raw.emplace_back("/Library/Fonts");
#endif

    std::vector<std::string> out;
    constexpr std::size_t kMaxExtraRo = 16u;
    for (const std::string& cand : raw) {
        if (out.size() >= kMaxExtraRo) break;
        char realBuf[PATH_MAX];
        if (::realpath(cand.c_str(), realBuf) == nullptr) continue;
        const std::string canon(realBuf);
        if (canon.empty() || canon == "/" || canon == "/nix/store") continue;
        if (!dirExists(canon)) continue;
#if defined(__APPLE__)
        if (pathIsUnder(canon, "/System") || pathIsUnder(canon, "/usr/lib")) continue;
#else
        if (pathIsUnder(canon, "/usr/lib") || pathIsUnder(canon, "/usr/lib64") || pathIsUnder(canon, "/lib")
            || pathIsUnder(canon, "/lib64")) {
            continue;
        }
#endif
        bool dup = false;
        for (const std::string& existing : out) {
            if (existing == canon) {
                dup = true;
                break;
            }
        }
        if (!dup) out.push_back(canon);
    }
    return out;
#endif
}

std::optional<std::string> parseMacInfoPlistDisplayName(std::string_view xmlText)
{
    if (auto display = findPlistStringKey(xmlText, "CFBundleDisplayName"); display.has_value()) {
        return display;
    }
    return findPlistStringKey(xmlText, "CFBundleName");
}

std::optional<std::string> resolveBesideEmbedderName(const std::string& selfPath)
{
    const std::string exeDir = parentDir(selfPath);
    if (isMacBundleExeDir(exeDir)) {
        const std::string contentsDir = parentDir(exeDir);
        if (auto fromTxt = readEmbedderNameFile(contentsDir + "/Resources/embedder-name.txt"); fromTxt.has_value()) {
            return fromTxt;
        }
        if (auto plist = readBoundedRegularFile(contentsDir + "/Info.plist", kMaxInfoPlistBytes); plist.has_value()) {
            return parseMacInfoPlistDisplayName(*plist);
        }
        return std::nullopt;
    }
    return readEmbedderNameFile(exeDir + "/embedder-name.txt");
}

}  // namespace lcn::qt_host
