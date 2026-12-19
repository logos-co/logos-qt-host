#include <lcn/qt/ViewResources.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace lcn::qt::resources {

namespace {

// The long s (U+017F, UTF-8 C5 BF) as `s`: macOS opens `a.j<U+017F>c` for `a.jsc`. By Unicode's case
// folding it is the only character outside ASCII that folds to a letter of the names checked here.
std::string foldLongS(std::string_view name)
{
    std::string out;
    out.reserve(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (i + 1 < name.size() && static_cast<unsigned char>(name[i]) == 0xC5
            && static_cast<unsigned char>(name[i + 1]) == 0xBF) {
            out += 's';
            ++i;
        } else {
            out += name[i];
        }
    }
    return out;
}

std::string lowerAscii(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool endsWith(std::string_view s, std::string_view tail)
{
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

// The last element of `path`, without trailing dots and spaces (which Windows drops from a name).
std::string_view lastElementTrimmed(std::string_view path)
{
    const std::size_t slash = path.rfind('/');
    std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.remove_suffix(1);
    return name;
}

// Nim's Whitespace, which logosd splits a qmldir's words at: space, tab, vertical tab, carriage
// return, line feed, form feed.
bool isAsciiSpace(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\r' || c == '\n' || c == '\f'; }

std::vector<std::string_view> words(std::string_view line)
{
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && isAsciiSpace(line[i])) ++i;
        const std::size_t start = i;
        while (i < line.size() && !isAsciiSpace(line[i])) ++i;
        if (i > start) out.push_back(line.substr(start, i - start));
    }
    return out;
}

}  // namespace

bool isNativeCode(std::string_view path, std::string_view head)
{
    const std::string lower = lowerAscii(foldLongS(path));
    for (std::string_view ext : {".so", ".dylib", ".dll", ".bundle"})
        if (endsWith(lower, ext)) return true;
    // A versioned shared library: `.so` then only dot-separated numbers (`libfoo.so.1.2`); not any
    // name holding `.so.` (`a.so.js`), whose bytes still say so if it is one.
    const std::size_t at = lower.rfind(".so.");
    if (at != std::string::npos) {
        const std::string_view tail = std::string_view(lower).substr(at + 4);
        if (!tail.empty() && tail.front() != '.' && tail.back() != '.'
            && std::all_of(tail.begin(), tail.end(), [](char c) { return (c >= '0' && c <= '9') || c == '.'; })
            && tail.find("..") == std::string_view::npos)
            return true;
    }
    auto byte = [&head](std::size_t i) { return static_cast<unsigned char>(head[i]); };
    if (head.size() >= 4) {
        static constexpr unsigned char kMagics[][4] = {
            {0x7F, 0x45, 0x4C, 0x46},  // ELF
            {0xFE, 0xED, 0xFA, 0xCE},  // Mach-O 32, big end first
            {0xFE, 0xED, 0xFA, 0xCF},  // Mach-O 64, big end first
            {0xCE, 0xFA, 0xED, 0xFE},  // Mach-O 32
            {0xCF, 0xFA, 0xED, 0xFE},  // Mach-O 64
            {0xCA, 0xFE, 0xBA, 0xBE},  // fat
            {0xBE, 0xBA, 0xFE, 0xCA},  // fat, swapped
            {0xCA, 0xFE, 0xBA, 0xBF},  // fat 64 [Fable's item 5 plan review §8; logosd lacks it]
            {0xBF, 0xBA, 0xFE, 0xCA},  // fat 64, swapped
        };
        for (const auto& m : kMagics)
            if (byte(0) == m[0] && byte(1) == m[1] && byte(2) == m[2] && byte(3) == m[3]) return true;
    }
    return head.size() >= 2 && head[0] == 'M' && head[1] == 'Z';
}

bool isQmldir(std::string_view path) { return lowerAscii(std::string(lastElementTrimmed(path))) == "qmldir"; }

bool hasPluginLine(std::string_view qmldir)
{
    // Lines end at "\r\n", "\n" or "\r" (Nim's splitLines); Qt ends one only at "\n", so this finds at
    // least every line Qt reads.
    std::size_t i = 0;
    while (i <= qmldir.size()) {
        std::size_t end = i;
        while (end < qmldir.size() && qmldir[end] != '\n' && qmldir[end] != '\r') ++end;
        const std::vector<std::string_view> w = words(qmldir.substr(i, end - i));
        if (!w.empty() && (w[0] == "plugin" || (w[0] == "optional" && w.size() > 1 && w[1] == "plugin"))) return true;
        if (end >= qmldir.size()) break;
        i = end + ((qmldir[end] == '\r' && end + 1 < qmldir.size() && qmldir[end + 1] == '\n') ? 2 : 1);
    }
    return false;
}

std::optional<std::string> hfsIgnoredChar(std::string_view path)
{
    for (std::size_t i = 0; i + 2 < path.size(); ++i) {
        const auto a = static_cast<unsigned char>(path[i]);
        const auto b = static_cast<unsigned char>(path[i + 1]);
        const auto c = static_cast<unsigned char>(path[i + 2]);
        int cp = 0;
        if (a == 0xE2 && b == 0x80 && ((c >= 0x8C && c <= 0x8F) || (c >= 0xAA && c <= 0xAE)))
            cp = 0x2000 + (c - 0x80);
        else if (a == 0xE2 && b == 0x81 && c >= 0xAA && c <= 0xAF)
            cp = 0x2040 + (c - 0x80);
        else if (a == 0xEF && b == 0xBB && c == 0xBF)
            cp = 0xFEFF;
        if (cp != 0) {
            char text[8];
            std::snprintf(text, sizeof text, "U+%04X", cp);
            return std::string(text);
        }
    }
    return std::nullopt;
}

bool isCompiledQml(std::string_view path)
{
    const std::string lower = lowerAscii(foldLongS(lastElementTrimmed(path)));
    for (std::string_view ext : {".qmlc", ".jsc", ".mjsc"})
        if (endsWith(lower, ext)) return true;
    return false;
}

std::optional<std::string> qmldirProblem(std::string_view qmldir)
{
    for (char c : qmldir)
        if (static_cast<unsigned char>(c) >= 0x80)
            return std::string("holds a byte outside ASCII, which Qt may read as a space");
    if (hasPluginLine(qmldir)) return std::string("loads a native plugin");
    return std::nullopt;
}

namespace {

bool isQtIdentChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Decodes the first UTF-8 scalar value of `s` and classifies whether Qt's `QChar::isUpper()` can
// consider it uppercase (exact for ASCII, Latin-1, Latin Extended-A, and Cyrillic U+0400..U+045F;
// conservative fail-closed `true` for other non-ASCII codepoints >= U+0180).
bool startsWithQtUpper(std::string_view s)
{
    if (s.empty()) return false;
    const auto b0 = static_cast<unsigned char>(s[0]);
    if (b0 < 0x80u) return b0 >= 'A' && b0 <= 'Z';

    std::uint32_t cp = 0;
    if (b0 >= 0xC2u && b0 <= 0xDFu && s.size() >= 2u) {
        const auto b1 = static_cast<unsigned char>(s[1]);
        if ((b1 & 0xC0u) != 0x80u) return true;
        cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6) | static_cast<std::uint32_t>(b1 & 0x3Fu);
    } else if (b0 >= 0xE0u && b0 <= 0xEFu && s.size() >= 3u) {
        const auto b1 = static_cast<unsigned char>(s[1]);
        const auto b2 = static_cast<unsigned char>(s[2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return true;
        cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) | ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6)
            | static_cast<std::uint32_t>(b2 & 0x3Fu);
    } else {
        return true;
    }

    // Latin-1 Supplement (U+0080..U+00FF)
    if (cp <= 0x00FFu) return (cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu);
    // Latin Extended-A (U+0100..U+017F)
    if (cp <= 0x017Fu) {
        if (cp <= 0x0137u) return (cp & 1u) == 0u;
        if (cp == 0x0138u) return false;
        if (cp <= 0x0148u) return (cp & 1u) == 1u;
        if (cp == 0x0149u) return false;
        if (cp <= 0x0177u) return (cp & 1u) == 0u;
        if (cp == 0x0178u) return true;
        if (cp <= 0x017Eu) return (cp & 1u) == 1u;
        return false;
    }
    // Cyrillic (U+0400..U+045F)
    if (cp >= 0x0400u && cp <= 0x045Fu) return cp <= 0x042Fu;
    // Conservative fail-closed for remaining Unicode scripts (including Greek & Coptic U+0370..U+03FF).
    return true;
}

}  // namespace

bool isQt612UnregisterCrashName(std::string_view fileName)
{
    const std::size_t slash = fileName.rfind('/');
    const std::string_view leaf = (slash == std::string_view::npos) ? fileName : fileName.substr(slash + 1u);
    const std::string lower = lowerAscii(std::string(leaf));
    std::size_t suffixLen = 0;
    if (endsWith(lower, ".mj\xc5\xbf")) {
        suffixLen = 5u;
    } else if (endsWith(lower, ".qml") || endsWith(lower, ".mjs") || endsWith(lower, ".j\xc5\xbf")) {
        suffixLen = 4u;
    } else if (endsWith(lower, ".js")) {
        suffixLen = 3u;
    } else {
        return false;
    }
    if (leaf.size() <= suffixLen) return false;
    const std::string_view base = leaf.substr(0, leaf.size() - suffixLen);
    if (!startsWithQtUpper(base)) return false;

    // 1. Any ASCII whitespace that Qt's qNormalizeType alters or drops:
    //    - non-' ' whitespace (\t, \n, \r, \v, \f),
    //    - leading space,
    //    - space whose left or right neighbor is not an ASCII identifier char
    //      (note: `_QMLTYPE_0` immediately follows `base`, so right neighbor at end is '_').
    for (std::size_t i = 0; i < base.size(); ++i) {
        const char c = base[i];
        if (!isAsciiSpace(c)) continue;
        if (c != ' ' || i == 0u) return true;
        const char prev = base[i - 1u];
        const char next = (i + 1u < base.size()) ? base[i + 1u] : '_';
        if (!isQtIdentChar(prev) || !isQtIdentChar(next)) return true;
    }

    // 2. Standalone C++ type keywords rewritten by QMetaObject::normalizedType inside
    //    `<base>_QMLTYPE_0*` or `QQmlListProperty<<base>_QMLTYPE_0>` (after `,` or `<`, or `const`).
    for (std::size_t i = 0; i < base.size();) {
        if (!isQtIdentChar(base[i])) {
            ++i;
            continue;
        }
        const std::size_t start = i;
        while (i < base.size() && isQtIdentChar(base[i])) ++i;
        // `_QMLTYPE_0` starts with '_' (an ident char), so a token reaching the end of `base`
        // merges into `<tok>_QMLTYPE_0` and is NOT a standalone C++ keyword.
        if (i == base.size()) break;
        const std::string_view tok = base.substr(start, i - start);
        if (tok == "const") return true;
        if (start > 0u && (base[start - 1u] == ',' || base[start - 1u] == '<')) {
            if (tok == "class" || tok == "struct" || tok == "enum" || tok == "unsigned" || tok == "signed") return true;
            if ((tok == "int" || tok == "char" || tok == "short" || tok == "long") && base[i] == ' ') {
                const std::string_view rest = base.substr(i + 1u);
                if (rest.rfind("unsigned", 0) == 0 && rest.size() > 8u && !isQtIdentChar(rest[8])) return true;
                if (rest.rfind("signed", 0) == 0 && rest.size() > 6u && !isQtIdentChar(rest[6])) return true;
                if ((tok == "short" || tok == "long") && rest.rfind("int", 0) == 0 && rest.size() > 3u
                    && !isQtIdentChar(rest[3]))
                    return true;
                if (tok == "long" && rest.rfind("long", 0) == 0 && rest.size() > 4u && !isQtIdentChar(rest[4]))
                    return true;
            }
        }
    }
    return false;
}

#if !defined(_WIN32)

namespace {

std::string errorText(int err) { return std::system_category().message(err); }

class Fd {
public:
    explicit Fd(int fd = -1) : m_fd(fd) {}
    ~Fd()
    {
        if (m_fd >= 0) ::close(m_fd);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return m_fd; }
    bool ok() const { return m_fd >= 0; }

private:
    int m_fd;
};

class Walk {
public:
    explicit Walk(const FolderRules& rules) : m_rules(rules) {}

    FolderVerdict verdict;

    // False once something is refused.
    bool folder(int fd, const std::string& rel, int depth)
    {
        std::vector<std::string> names;
        {
            // An open file description of its own for the listing; `fd` stays for the *at calls.
            const int listFd = ::openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (listFd < 0) return refuse(rel, "cannot be read: " + errorText(errno));
            DIR* dir = ::fdopendir(listFd);
            if (!dir) {
                const int err = errno;
                ::close(listFd);
                return refuse(rel, "cannot be read: " + errorText(err));
            }
            errno = 0;
            while (const dirent* e = ::readdir(dir)) {
                const std::string name = e->d_name;
                if (name == "." || name == "..") continue;
                if (++m_entries > kMaxEntries) {
                    ::closedir(dir);
                    return refuse("", "holds more than " + std::to_string(kMaxEntries) + " files and folders");
                }
                names.push_back(name);
                errno = 0;
            }
            const int err = errno;
            ::closedir(dir);
            if (err != 0) return refuse(rel, "cannot be read: " + errorText(err));
        }
        // In a fixed order, so the same folder is refused for the same file every time.
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            std::string path = rel;
            if (!path.empty()) path += '/';
            path += name;
            if (const std::optional<std::string> cp = hfsIgnoredChar(name))
                return refuse(path, "has " + *cp + " in its name, which HFS+ ignores");
            struct stat st{};
            if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
                return refuse(path, "cannot be read: " + errorText(errno));
            if (S_ISLNK(st.st_mode)) {
                if (!m_rules.developerFolder) return refuse(path, "is a link");
                // Judged by its own name: Qt reads a link as the file it names.
                if (isQmldir(path)) return refuse(path, "is a link named qmldir");
                if (isCompiledQml(path)) return refuse(path, "is a link named as compiled QML");
                if (isNativeCode(path, {})) return refuse(path, "is a link named as native code");
                verdict.skippedLinks.push_back(path);
            } else if (S_ISDIR(st.st_mode)) {
                if (depth + 1 > kMaxDepth)
                    return refuse(path, "is more than " + std::to_string(kMaxDepth) + " folders deep");
                const Fd sub(::openat(fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
                if (!sub.ok()) return refuse(path, openError(fd, name, errno));
                if (!folder(sub.get(), path, depth + 1)) return false;
            } else if (S_ISREG(st.st_mode)) {
                if (!file(fd, name, path)) return false;
            } else {
                return refuse(path, "is neither a file nor a folder");
            }
        }
        return true;
    }

private:
    bool refuse(const std::string& path, std::string reason)
    {
        verdict.refusedPath = path;
        verdict.reason = std::move(reason);
        return false;
    }

    // Why `name` did not open. A link put in place after fstatat: O_NOFOLLOW refuses it, with ELOOP on
    // Linux, with ENOTDIR on macOS when O_DIRECTORY is set too; so it is asked again.
    static std::string openError(int dirFd, const std::string& name, int err)
    {
        struct stat st{};
        if (::fstatat(dirFd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode)) return "is a link";
        return "cannot be read: " + errorText(err);
    }

    bool file(int dirFd, const std::string& name, const std::string& path)
    {
        if (isCompiledQml(path))
            return refuse(path, "is compiled QML, which Qt's disk cache could load in place of its source");
        const bool qmldir = isQmldir(path);
        if (!qmldir && !m_rules.exemptBackend.empty() && path == m_rules.exemptBackend) return true;
        // O_NONBLOCK: a fifo put in place after fstatat does not block the open.
        const Fd fd(::openat(dirFd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (!fd.ok()) return refuse(path, openError(dirFd, name, errno));
        struct stat st{};
        if (::fstat(fd.get(), &st) != 0) return refuse(path, "cannot be read: " + errorText(errno));
        if (!S_ISREG(st.st_mode)) return refuse(path, "is neither a file nor a folder");
        const std::size_t limit = qmldir ? kMaxQmldirBytes + 1 : 4;
        std::string bytes;
        bytes.resize(limit);
        std::size_t have = 0;
        while (have < limit) {
            const ssize_t n = ::read(fd.get(), bytes.data() + have, limit - have);
            if (n < 0) {
                if (errno == EINTR) continue;
                return refuse(path, "cannot be read: " + errorText(errno));
            }
            if (n == 0) break;
            have += static_cast<std::size_t>(n);
        }
        bytes.resize(have);
        if (isNativeCode(path, std::string_view(bytes).substr(0, 4))) return refuse(path, "is native code");
        if (qmldir) {
            if (have > kMaxQmldirBytes) return refuse(path, "is a qmldir larger than 1 MiB");
            if (const std::optional<std::string> problem = qmldirProblem(bytes))
                return refuse(path, "is a qmldir that " + *problem);
        }
        return true;
    }

    const FolderRules& m_rules;
    std::size_t m_entries = 0;
};

}  // namespace

FolderVerdict checkFolder(const std::string& folder, const FolderRules& rules)
{
    Walk walk(rules);
    const Fd root(::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!root.ok()) {
        const int err = errno;
        struct stat st{};
        const bool stated = ::lstat(folder.c_str(), &st) == 0;
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = stated && S_ISLNK(st.st_mode) ? std::string("is a link")
            : stated && !S_ISDIR(st.st_mode)                ? std::string("is not a folder")
                                                            : "cannot be read: " + errorText(err);
        return walk.verdict;
    }
    walk.folder(root.get(), std::string(), 0);
    return walk.verdict;
}

#else

namespace {

std::string winErrorText(DWORD err) { return std::system_category().message(static_cast<int>(err)); }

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

class WinHandle {
public:
    explicit WinHandle(HANDLE h = INVALID_HANDLE_VALUE) : m_h(h) {}
    ~WinHandle()
    {
        if (m_h != INVALID_HANDLE_VALUE && m_h != nullptr) ::CloseHandle(m_h);
    }
    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;
    HANDLE get() const { return m_h; }
    bool ok() const { return m_h != INVALID_HANDLE_VALUE && m_h != nullptr; }

private:
    HANDLE m_h;
};

class WinWalk {
public:
    explicit WinWalk(const FolderRules& rules) : m_rules(rules) {}

    FolderVerdict verdict;

    bool folder(const std::wstring& dirW, const std::string& rel, int depth)
    {
        std::wstring pattern = dirW;
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern += L'\\';
        pattern += L'*';

        WIN32_FIND_DATAW ffd{};
        HANDLE findH = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd, FindExSearchNameMatch, nullptr, 0);
        if (findH == INVALID_HANDLE_VALUE) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) return true;
            return refuse(rel, "cannot be read: " + winErrorText(err));
        }

        std::vector<std::pair<std::string, std::wstring>> entries;
        for (;;) {
            const std::wstring nameW(ffd.cFileName);
            if (nameW != L"." && nameW != L"..") {
                if (++m_entries > kMaxEntries) {
                    ::FindClose(findH);
                    return refuse("", "holds more than " + std::to_string(kMaxEntries) + " files and folders");
                }
                auto nameUtf8 = wideToUtf8(nameW);
                if (!nameUtf8.has_value()) {
                    ::FindClose(findH);
                    return refuse(rel, "contains an invalid UTF-16 filename");
                }
                entries.emplace_back(std::move(*nameUtf8), nameW);
            }
            if (!::FindNextFileW(findH, &ffd)) {
                const DWORD err = ::GetLastError();
                ::FindClose(findH);
                if (err != ERROR_NO_MORE_FILES) return refuse(rel, "cannot be read: " + winErrorText(err));
                break;
            }
        }

        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        for (const auto& [name, nameW] : entries) {
            std::string path = rel;
            if (!path.empty()) path += '/';
            path += name;
            if (const std::optional<std::string> cp = hfsIgnoredChar(name))
                return refuse(path, "has " + *cp + " in its name, which HFS+ ignores");

            std::wstring fullW = dirW;
            if (!fullW.empty() && fullW.back() != L'\\' && fullW.back() != L'/') fullW += L'\\';
            fullW += nameW;

            const WinHandle probe(::CreateFileW(fullW.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            if (!probe.ok()) return refuse(path, "cannot be read: " + winErrorText(::GetLastError()));

            FILE_BASIC_INFO binfo{};
            if (!::GetFileInformationByHandleEx(probe.get(), FileBasicInfo, &binfo, sizeof(binfo)))
                return refuse(path, "cannot be read: " + winErrorText(::GetLastError()));

            if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                if (!m_rules.developerFolder) return refuse(path, "is a link");
                if (isQmldir(path)) return refuse(path, "is a link named qmldir");
                if (isCompiledQml(path)) return refuse(path, "is a link named as compiled QML");
                if (isNativeCode(path, {})) return refuse(path, "is a link named as native code");
                verdict.skippedLinks.push_back(path);
            } else if ((binfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (depth + 1 > kMaxDepth)
                    return refuse(path, "is more than " + std::to_string(kMaxDepth) + " folders deep");
                if (!folder(fullW, path, depth + 1)) return false;
            } else if ((binfo.FileAttributes & FILE_ATTRIBUTE_DEVICE) == 0) {
                if (!file(fullW, path)) return false;
            } else {
                return refuse(path, "is neither a file nor a folder");
            }
        }
        return true;
    }

private:
    bool refuse(const std::string& path, std::string reason)
    {
        verdict.refusedPath = path;
        verdict.reason = std::move(reason);
        return false;
    }

    bool file(const std::wstring& fullW, const std::string& path)
    {
        if (isCompiledQml(path))
            return refuse(path, "is compiled QML, which Qt's disk cache could load in place of its source");
        const bool qmldir = isQmldir(path);
        if (!qmldir && !m_rules.exemptBackend.empty() && path == m_rules.exemptBackend) return true;

        const WinHandle fh(
            ::CreateFileW(fullW.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!fh.ok()) return refuse(path, "cannot be read: " + winErrorText(::GetLastError()));
        if (::GetFileType(fh.get()) != FILE_TYPE_DISK) return refuse(path, "is neither a file nor a folder");

        FILE_BASIC_INFO binfo{};
        if (!::GetFileInformationByHandleEx(fh.get(), FileBasicInfo, &binfo, sizeof(binfo)))
            return refuse(path, "cannot be read: " + winErrorText(::GetLastError()));
        if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return refuse(path, "is a link");
        if ((binfo.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0)
            return refuse(path, "is neither a file nor a folder");

        const std::size_t limit = qmldir ? kMaxQmldirBytes + 1 : 4;
        std::string bytes;
        bytes.resize(limit);
        std::size_t have = 0;
        while (have < limit) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(limit - have);
            if (!::ReadFile(fh.get(), bytes.data() + have, want, &got, nullptr)) {
                const DWORD err = ::GetLastError();
                if (err == ERROR_HANDLE_EOF) break;
                return refuse(path, "cannot be read: " + winErrorText(err));
            }
            if (got == 0) break;
            have += static_cast<std::size_t>(got);
        }
        bytes.resize(have);
        if (isNativeCode(path, std::string_view(bytes).substr(0, 4))) return refuse(path, "is native code");
        if (qmldir) {
            if (have > kMaxQmldirBytes) return refuse(path, "is a qmldir larger than 1 MiB");
            if (const std::optional<std::string> problem = qmldirProblem(bytes))
                return refuse(path, "is a qmldir that " + *problem);
        }
        return true;
    }

    const FolderRules& m_rules;
    std::size_t m_entries = 0;
};

}  // namespace

FolderVerdict checkFolder(const std::string& folder, const FolderRules& rules)
{
    WinWalk walk(rules);
    auto rootW = utf8ToWide(folder);
    if (!rootW.has_value() || rootW->empty()) {
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = "cannot be read: invalid path";
        return walk.verdict;
    }
    const WinHandle root(
        ::CreateFileW(rootW->c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!root.ok()) {
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = "cannot be read: " + winErrorText(::GetLastError());
        return walk.verdict;
    }
    FILE_BASIC_INFO binfo{};
    if (!::GetFileInformationByHandleEx(root.get(), FileBasicInfo, &binfo, sizeof(binfo))) {
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = "cannot be read: " + winErrorText(::GetLastError());
        return walk.verdict;
    }
    if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = "is a link";
        return walk.verdict;
    }
    if ((binfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = "is not a folder";
        return walk.verdict;
    }
    walk.folder(*rootW, std::string(), 0);
    return walk.verdict;
}

#endif

}  // namespace lcn::qt::resources
