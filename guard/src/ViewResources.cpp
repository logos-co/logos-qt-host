#include <lcn/qt/ViewResources.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <system_error>

#if defined(_WIN32)
#error "lcn::qt::resources::checkFolder has no Windows walk yet (phase 6)"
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
bool isAsciiSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\v' || c == '\r' || c == '\n' || c == '\f';
}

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

bool isQmldir(std::string_view path)
{
    return lowerAscii(std::string(lastElementTrimmed(path))) == "qmldir";
}

bool hasPluginLine(std::string_view qmldir)
{
    // Lines end at "\r\n", "\n" or "\r" (Nim's splitLines); Qt ends one only at "\n", so this finds at
    // least every line Qt reads.
    std::size_t i = 0;
    while (i <= qmldir.size()) {
        std::size_t end = i;
        while (end < qmldir.size() && qmldir[end] != '\n' && qmldir[end] != '\r') ++end;
        const std::vector<std::string_view> w = words(qmldir.substr(i, end - i));
        if (!w.empty() && (w[0] == "plugin" || (w[0] == "optional" && w.size() > 1 && w[1] == "plugin")))
            return true;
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
        if (static_cast<unsigned char>(c) >= 0x80) return std::string("holds a byte outside ASCII, which Qt may read as a space");
    if (hasPluginLine(qmldir)) return std::string("loads a native plugin");
    return std::nullopt;
}

#if !defined(_WIN32)

namespace {

std::string errorText(int err)
{
    return std::system_category().message(err);
}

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
            const std::string path = rel.empty() ? name : rel + "/" + name;
            if (const std::optional<std::string> cp = hfsIgnoredChar(name))
                return refuse(path, "has " + *cp + " in its name, which HFS+ ignores");
            struct stat st {};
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
        struct stat st {};
        if (::fstatat(dirFd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode))
            return "is a link";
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
        struct stat st {};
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
        struct stat st {};
        const bool stated = ::lstat(folder.c_str(), &st) == 0;
        walk.verdict.refusedPath = std::string();
        walk.verdict.reason = stated && S_ISLNK(st.st_mode)    ? std::string("is a link")
                              : stated && !S_ISDIR(st.st_mode) ? std::string("is not a folder")
                                                               : "cannot be read: " + errorText(err);
        return walk.verdict;
    }
    walk.folder(root.get(), std::string(), 0);
    return walk.verdict;
}

#endif

}  // namespace lcn::qt::resources
