#include <lcn/view_kit/QmlChecker.hpp>

#include "ViewFiles.hpp"

#include <lcn/qt/ViewResources.h>
#include <lcn/qt/qml_imports.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
#include <vector>

namespace lcn::view_kit {
namespace qi = lcn::qt::qml_imports;
namespace qr = lcn::qt::resources;

namespace {

enum class K { Ident, Str, Num, Punct, Regex };

struct Tok {
    K k;
    std::string text;
    int line;
    int col;
    bool line_start;
};

bool identStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$'; }
bool identPart(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; }
bool hasUnderscore(std::string_view s) { return s.find('_') != std::string_view::npos; }

std::string asciiLower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool hasUriScheme(std::string_view s, std::string& schemeLowerOut)
{
    if (s.empty() || !std::isalpha(static_cast<unsigned char>(s[0]))) return false;
    std::size_t i = 1u;
    while (i < s.size()) {
        const char c = s[i];
        if (c == ':') {
            schemeLowerOut = asciiLower(s.substr(0, i));
            return true;
        }
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.')) return false;
        ++i;
    }
    return false;
}

// Refuses `..`, `\`, leading `/`, leading `:/`, or any URI scheme (including `qrc:`) [Q5-C2].
std::string checkImportStringPath(std::string_view p)
{
    if (p.empty()) return "empty string import path";
    if (p.find('\\') != std::string_view::npos) return "string import contains '\\'";
    if (p[0] == '/') return "absolute path in string import";
    if (p.size() >= 2u && p[0] == ':' && p[1] == '/') return "Qt resource shorthand ':/' is forbidden in view imports";
    std::string scheme;
    if (hasUriScheme(p, scheme)) return "URI scheme '" + scheme + ":' is forbidden in view string imports";
    std::size_t pos = 0;
    while (pos <= p.size()) {
        const std::size_t slash = p.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos) ? p.substr(pos) : p.substr(pos, slash - pos);
        if (seg == "..") return "parent-directory traversal '..' in string import";
        if (slash == std::string_view::npos) break;
        pos = slash + 1u;
    }
    return {};
}

// Refuses `qrc:`, leading `:/`, and external/file URL schemes in source/loader/component URLs [Q5-C2].
std::string checkForbiddenUrlLiteral(std::string_view u)
{
    if (u.size() >= 2u && u[0] == ':' && u[1] == '/') {
        return "Qt resource shorthand ':/' URL is forbidden in view QML";
    }
    std::string scheme;
    if (hasUriScheme(u, scheme)) {
        if (scheme == "qrc" || scheme == "http" || scheme == "https" || scheme == "ftp" || scheme == "ws"
            || scheme == "wss" || scheme == "file") {
            return "scheme '" + scheme + ":' is forbidden in view URLs (use relative view paths or Host.imageSource)";
        }
    }
    return {};
}

int hexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Lexer {
public:
    Lexer(std::string_view src, const std::string& path, std::vector<Finding>& findings)
        : s_(src),
          path_(path),
          findings_(findings)
    {
    }

    std::vector<Tok> run()
    {
        std::vector<int> templ;
        int braces = 0;
        while (i_ < s_.size()) {
            const char c = s_[i_];
            if (c == '\n') {
                ++line_;
                col0_ = i_ + 1u;
                at_start_ = true;
                ++i_;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++i_;
                continue;
            }
            if (c == '/' && peek(1) == '/') {
                while (i_ < s_.size() && s_[i_] != '\n') ++i_;
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                i_ += 2u;
                while (i_ < s_.size() && !(s_[i_] == '*' && peek(1) == '/')) newlineAware();
                if (i_ + 1u < s_.size()) {
                    i_ += 2u;
                } else {
                    i_ = s_.size();
                }
                continue;
            }
            const int line = line_;
            const int col = static_cast<int>(i_ - col0_) + 1;
            if (c == '"' || c == '\'') {
                push(K::Str, quoted(c, line, col), line, col);
                continue;
            }
            if (c == '`' || (c == '}' && !templ.empty() && templ.back() == braces)) {
                if (c == '}') templ.pop_back();
                ++i_;
                std::string text;
                bool opened = false;
                while (i_ < s_.size()) {
                    if (s_[i_] == '\\') {
                        unescapeAfterBackslash(text, line, col);
                        continue;
                    }
                    if (s_[i_] == '`') {
                        ++i_;
                        break;
                    }
                    if (s_[i_] == '$' && peek(1) == '{') {
                        i_ += 2u;
                        opened = true;
                        break;
                    }
                    text += s_[i_];
                    newlineAware();
                }
                push(K::Str, std::move(text), line, col);
                if (opened) templ.push_back(braces);
                continue;
            }
            if (identStart(c)) {
                const std::size_t b = i_;
                while (i_ < s_.size() && identPart(s_[i_])) ++i_;
                push(K::Ident, std::string(s_.substr(b, i_ - b)), line, col);
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(c))
                || (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1))))) {
                const std::size_t b = i_;
                while (i_ < s_.size() && (identPart(s_[i_]) || s_[i_] == '.')) ++i_;
                push(K::Num, std::string(s_.substr(b, i_ - b)), line, col);
                continue;
            }
            if (c == '/' && regexAllowed()) {
                push(K::Regex, regex(), line, col);
                continue;
            }
            std::string p(1, c);
            if (c == '=' && peek(1) == '>') {
                p = "=>";
            } else if (c == '?' && peek(1) == '.' && !std::isdigit(static_cast<unsigned char>(peek(2)))) {
                p = ".";
            } else if (c == '.' && peek(1) == '.' && peek(2) == '.') {
                p = "...";
            }
            i_ += (p == "." && c == '?') ? 2u : p.size();
            if (c == '{') ++braces;
            if (c == '}') --braces;
            push(K::Punct, std::move(p), line, col);
        }
        return std::move(out_);
    }

private:
    char peek(std::size_t n) const { return i_ + n < s_.size() ? s_[i_ + n] : '\0'; }
    void newlineAware()
    {
        if (s_[i_] == '\n') {
            ++line_;
            col0_ = i_ + 1u;
        }
        ++i_;
    }
    void push(K k, std::string text, int line, int col)
    {
        out_.push_back(Tok{k, std::move(text), line, col, at_start_});
        at_start_ = false;
    }
    // Decodes a JS/QML escape or line continuation starting at `s_[i_] == '\\'` into UTF-8 [Q5-R2].
    // Fails closed with a `string-escape` finding on malformed `\x` or `\u` escapes.
    void unescapeAfterBackslash(std::string& out, int tokLine, int tokCol)
    {
        ++i_;  // consume '\\'
        if (i_ >= s_.size()) {
            findings_.push_back(Finding{path_, tokLine, tokCol, "string-escape", "unterminated escape in string"});
            return;
        }
        // Line continuations: \\\r\n, \\\n, \\\r, \\\u2028, \\\u2029.
        if (s_[i_] == '\r') {
            ++i_;
            if (i_ < s_.size() && s_[i_] == '\n') ++i_;
            ++line_;
            col0_ = i_;
            return;
        }
        if (s_[i_] == '\n') {
            ++i_;
            ++line_;
            col0_ = i_;
            return;
        }
        if (i_ + 2u < s_.size() && static_cast<unsigned char>(s_[i_]) == 0xE2u
            && static_cast<unsigned char>(s_[i_ + 1u]) == 0x80u
            && (static_cast<unsigned char>(s_[i_ + 2u]) == 0xA8u || static_cast<unsigned char>(s_[i_ + 2u]) == 0xA9u)) {
            i_ += 3u;
            ++line_;
            col0_ = i_;
            return;
        }

        const char esc = s_[i_++];
        switch (esc) {
        case 'n':
            out.push_back('\n');
            return;
        case 'r':
            out.push_back('\r');
            return;
        case 't':
            out.push_back('\t');
            return;
        case 'b':
            out.push_back('\b');
            return;
        case 'f':
            out.push_back('\f');
            return;
        case 'v':
            out.push_back('\v');
            return;
        case '\\':
        case '\'':
        case '"':
        case '`':
            out.push_back(esc);
            return;
        case 'x': {
            if (i_ + 1u >= s_.size()) {
                findings_.push_back(
                    Finding{path_, tokLine, tokCol, "string-escape", "malformed \\xHH escape in string literal"});
                return;
            }
            const int h0 = hexVal(s_[i_]);
            const int h1 = hexVal(s_[i_ + 1u]);
            if (h0 < 0 || h1 < 0) {
                findings_.push_back(
                    Finding{path_, tokLine, tokCol, "string-escape", "malformed \\xHH escape in string literal"});
                return;
            }
            i_ += 2u;
            appendUtf8(out, static_cast<std::uint32_t>((h0 << 4) | h1));
            return;
        }
        case 'u': {
            if (i_ < s_.size() && s_[i_] == '{') {
                ++i_;
                std::uint32_t cp = 0;
                std::size_t digits = 0;
                bool overflow = false;
                while (i_ < s_.size() && s_[i_] != '}') {
                    const int hv = hexVal(s_[i_]);
                    if (hv < 0) {
                        findings_.push_back(Finding{
                            path_, tokLine, tokCol, "string-escape", "malformed \\u{...} escape in string literal"});
                        return;
                    }
                    if (cp > 0x10FFFFu) {
                        overflow = true;
                    } else {
                        cp = (cp << 4) | static_cast<std::uint32_t>(hv);
                    }
                    ++digits;
                    ++i_;
                }
                if (digits == 0u || i_ >= s_.size() || s_[i_] != '}' || overflow || cp > 0x10FFFFu) {
                    findings_.push_back(Finding{
                        path_, tokLine, tokCol, "string-escape", "malformed \\u{...} escape in string literal"});
                    return;
                }
                ++i_;  // consume '}'
                appendUtf8(out, cp);
                return;
            }
            if (i_ + 3u >= s_.size()) {
                findings_.push_back(
                    Finding{path_, tokLine, tokCol, "string-escape", "malformed \\uHHHH escape in string literal"});
                return;
            }
            std::uint32_t u16 = 0;
            for (std::size_t k = 0; k < 4u; ++k) {
                const int hv = hexVal(s_[i_ + k]);
                if (hv < 0) {
                    findings_.push_back(
                        Finding{path_, tokLine, tokCol, "string-escape", "malformed \\uHHHH escape in string literal"});
                    return;
                }
                u16 = (u16 << 4) | static_cast<std::uint32_t>(hv);
            }
            i_ += 4u;
            // Combine UTF-16 surrogate pair if immediately followed by a low surrogate \uDC00..\uDFFF.
            if (u16 >= 0xD800u && u16 <= 0xDBFFu && i_ + 5u < s_.size() && s_[i_] == '\\' && s_[i_ + 1u] == 'u') {
                const int d0 = hexVal(s_[i_ + 2u]);
                const int d1 = hexVal(s_[i_ + 3u]);
                const int d2 = hexVal(s_[i_ + 4u]);
                const int d3 = hexVal(s_[i_ + 5u]);
                if (d0 >= 0 && d1 >= 0 && d2 >= 0 && d3 >= 0) {
                    const std::uint32_t lo = static_cast<std::uint32_t>((d0 << 12) | (d1 << 8) | (d2 << 4) | d3);
                    if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                        i_ += 6u;
                        const std::uint32_t cp = 0x10000u + ((u16 - 0xD800u) << 10) + (lo - 0xDC00u);
                        appendUtf8(out, cp);
                        return;
                    }
                }
            }
            appendUtf8(out, u16);
            return;
        }
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7': {
            std::uint32_t val = static_cast<std::uint32_t>(esc - '0');
            const int maxMore = (esc <= '3') ? 2 : 1;
            for (int m = 0; m < maxMore && i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '7'; ++m) {
                val = (val << 3) | static_cast<std::uint32_t>(s_[i_++] - '0');
            }
            appendUtf8(out, val);
            return;
        }
        default:
            out.push_back(esc);
            return;
        }
    }

    std::string quoted(char q, int tokLine, int tokCol)
    {
        ++i_;
        std::string text;
        while (i_ < s_.size() && s_[i_] != q && s_[i_] != '\n' && s_[i_] != '\r') {
            if (s_[i_] == '\\') {
                unescapeAfterBackslash(text, tokLine, tokCol);
                continue;
            }
            text += s_[i_++];
        }
        if (i_ < s_.size() && s_[i_] == q) ++i_;
        return text;
    }
    bool regexAllowed() const
    {
        if (out_.empty()) return true;
        const Tok& p = out_.back();
        if (p.k == K::Punct) return p.text != ")" && p.text != "]" && p.text != "}";
        if (p.k == K::Ident) {
            static const std::set<std::string_view> kw = {
                "return", "typeof", "case", "do", "else", "in", "of", "new", "delete", "void", "throw", "instanceof"};
            return kw.count(p.text) > 0u;
        }
        return false;
    }
    std::string regex()
    {
        const std::size_t b = i_++;
        bool cls = false;
        while (i_ < s_.size() && s_[i_] != '\n') {
            const char c = s_[i_];
            if (c == '\\') {
                i_ += (i_ + 1u < s_.size()) ? 2u : 1u;
                continue;
            }
            if (c == '[') {
                cls = true;
            } else if (c == ']') {
                cls = false;
            } else if (c == '/' && !cls) {
                ++i_;
                break;
            }
            ++i_;
        }
        while (i_ < s_.size() && identPart(s_[i_])) ++i_;
        return std::string(s_.substr(b, i_ - b));
    }

    std::string_view s_;
    const std::string& path_;
    std::vector<Finding>& findings_;
    std::size_t i_ = 0;
    std::size_t col0_ = 0;
    int line_ = 1;
    bool at_start_ = true;
    std::vector<Tok> out_;
};

struct Scanner {
    const std::set<std::string>& app_modules;
    bool tests;
    std::vector<Finding>& out;

    std::string path;
    std::vector<Tok> t;
    std::set<std::size_t> reported;

    void report(std::size_t i, std::string rule, std::string what)
    {
        if (!reported.insert(i).second) return;
        out.push_back(Finding{path, t[i].line, t[i].col, std::move(rule), std::move(what)});
    }
    bool is(std::size_t i, std::string_view text) const
    {
        return i < t.size() && t[i].k != K::Str && t[i].text == text;
    }
    bool ident(std::size_t i) const { return i < t.size() && t[i].k == K::Ident; }
    bool str(std::size_t i) const { return i < t.size() && t[i].k == K::Str; }
    bool afterDot(std::size_t i) const { return i > 0u && is(i - 1u, "."); }

    std::size_t closing(std::size_t open) const
    {
        const std::string o = t[open].text;
        const std::string c = o == "(" ? ")" : o == "[" ? "]" : "}";
        int depth = 0;
        for (std::size_t i = open; i < t.size(); ++i) {
            if (t[i].k != K::Punct) continue;
            if (t[i].text == o)
                ++depth;
            else if (t[i].text == c && --depth == 0)
                return i + 1u;
        }
        return t.size();
    }

    void scan(const std::string& file, std::string_view src, bool qml)
    {
        path = file;
        t = Lexer(src, path, out).run();
        reported.clear();
        imports(qml);
        names(qml);
        backendCalls();
        hostFiles();
    }

    void imports(bool qml)
    {
        int braces = 0;
        for (std::size_t i = 0; i < t.size(); ++i) {
            if (t[i].k == K::Punct && t[i].text == "{") ++braces;
            if (t[i].k == K::Punct && t[i].text == "}") --braces;
            std::size_t u = 0;
            if (qml && braces == 0 && t[i].line_start && is(i, "import")) {
                u = i + 1u;
            } else if (!qml && t[i].line_start && is(i, ".") && is(i + 1u, "import")) {
                u = i + 2u;
            } else {
                continue;
            }
            if (u >= t.size()) continue;
            if (t[u].k == K::Str) {
                const std::string bad = checkImportStringPath(t[u].text);
                if (!bad.empty()) report(u, "import-path", "import \"" + t[u].text + "\": " + bad);
                continue;
            }
            std::string uri;
            std::size_t j = u;
            while (ident(j)) {
                uri += t[j].text;
                if (!is(j + 1u, ".") || !ident(j + 2u) || t[j + 2u].line != t[u].line) break;
                uri += '.';
                j += 2u;
            }
            if (!uri.empty()) checkImport(u, uri);
        }
    }

    void checkImport(std::size_t i, const std::string& uri)
    {
        if (const auto* r = qi::findRefused(uri)) {
            report(
                i, "import", "import " + uri + ": refused, " + std::string(r->why) + " (Host.pickFile, Host.saveFile)");
            return;
        }
        if (const auto* a = qi::findAllowed(uri)) {
            if (a->use == qi::Use::Dependency) {
                report(i, "import",
                    "import " + uri + ": loaded by a listed module itself (" + std::string(a->why)
                        + "); a view does not import it");
            }
            return;
        }
        if (uri.rfind("Logos.", 0) == 0) {
            const std::string_view rest = std::string_view(uri).substr(6);
            if (rest == "View" || rest == "ViewKit") return;
            if (rest == "Testing" && tests) return;
            for (auto m : qi::kSharedLogosModules) {
                if (m == rest) return;
            }
        }
        if (tests && uri == "QtTest") return;
        if (app_modules.count(uri) > 0u) return;
        report(i, "import", "import " + uri + ": not on the sandbox's list (lcn/qt/qml_imports.hpp)");
    }

    void checkPopupType(std::size_t i)
    {
        // Matches `popupType: <expr>` or `.popupType = <expr>` [PRESENTATION-PROFILE.md §7.4].
        std::size_t v = 0;
        if (is(i + 1u, ":") || (is(i + 1u, "=") && !is(i + 2u, "="))) {
            v = i + 2u;
        } else {
            return;
        }
        if (v >= t.size()) return;
        // Allow ONLY `Popup.Item` or `<Alias>.Popup.Item` (terminated cleanly on the same line/statement).
        std::size_t endIdx = v;
        bool ok = false;
        if (is(v, "Popup") && is(v + 1u, ".") && is(v + 2u, "Item")) {
            ok = true;
            endIdx = v + 3u;
        } else if (ident(v) && is(v + 1u, ".") && is(v + 2u, "Popup") && is(v + 3u, ".") && is(v + 4u, "Item")) {
            ok = true;
            endIdx = v + 5u;
        }
        if (ok && endIdx < t.size() && t[endIdx].line == t[v].line
            && !(is(endIdx, ";") || is(endIdx, "}") || is(endIdx, ")"))) {
            ok = false;
        }
        if (!ok) {
            report(i, "popup-type",
                "popupType must be Popup.Item (Popup.Window, Popup.Native, and dynamic popupType values are refused by "
                "LcnQt::guard)");
        }
    }

    void checkUrlArg(std::size_t argIdx, const std::string& ctx)
    {
        if (argIdx < t.size() && str(argIdx)) {
            const std::string bad = checkForbiddenUrlLiteral(t[argIdx].text);
            if (!bad.empty()) report(argIdx, "url", ctx + ": " + bad);
        }
    }

    void names(bool qml)
    {
        for (std::size_t i = 0; i < t.size(); ++i) {
            if (t[i].k != K::Ident) continue;
            const std::string& n = t[i].text;
            const bool dot = afterDot(i);

            // Top-level window object declarations: `Window {` or `Alias.Window {` [§7.4].
            if (qml && (n == "Window" || n == "ApplicationWindow") && is(i + 1u, "{")) {
                report(i, "window",
                    n + ": a view may only show its own surface (top-level windows are refused by LcnQt::guard)");
                continue;
            }
            if (n == "popupType") {
                checkPopupType(i);
                continue;
            }
            // Network primitives [Q5].
            if (!dot && (n == "XMLHttpRequest" || n == "WebSocket")) {
                report(i, "net", n + ": a view has no network access (all network calls belong in the backend)");
                continue;
            }
            if (!dot && n == "fetch" && is(i + 1u, "(")) {
                report(i, "net", "fetch(): a view has no network access (all network calls belong in the backend)");
                continue;
            }
            // Qt.openUrlExternally / Qt.createQmlObject / Qt.createComponent / Qt.include [Q5-C2].
            if (!dot && n == "Qt" && is(i + 1u, ".") && ident(i + 2u)) {
                const std::string& m = t[i + 2u].text;
                if (m == "openUrlExternally" && is(i + 3u, "(")) {
                    report(
                        i + 2u, "open-url", "Qt.openUrlExternally: refused at runtime by installQmlOpenUrlRefusal()");
                    continue;
                }
                if (m == "createQmlObject" && is(i + 3u, "(")) {
                    report(i + 2u, "dynamic-qml",
                        "Qt.createQmlObject: dynamic QML compilation bypasses static checks and can trigger Qt 6.12.1 "
                        "type-unregistration crashes");
                    continue;
                }
                if ((m == "createComponent" || m == "include" || m == "resolvedUrl") && is(i + 3u, "(")) {
                    checkUrlArg(i + 4u, "Qt." + m);
                }
            }
            // Component.setData / Component.loadUrl [Q5-C2].
            if (dot && (n == "setData" || n == "loadUrl") && is(i + 1u, "(")) {
                report(i, "dynamic-qml",
                    n
                        + "(): dynamic QML loading bypasses static checks and triggers Qt 6.12.1 Component "
                          "object-index "
                          "crashes (G1165)");
                continue;
            }
            // Loader / Image / FontLoader external/qrc URL literals [Q5-C2].
            if (n == "source" && is(i + 1u, ":")) {
                checkUrlArg(i + 2u, "source");
            } else if (dot && n == "setSource" && is(i + 1u, "(")) {
                checkUrlArg(i + 2u, "setSource");
            }

            if (n == "logos" && !dot) {
                std::string m = ident(i + 2u) && is(i + 1u, ".") ? t[i + 2u].text : std::string();
                report(i, "logos", logosIdiom(m));
                continue;
            }
            if (n == "isActiveTab") {
                report(i, "old-name", "isActiveTab: use Host.active");
            } else if (n == "SandboxImages") {
                report(i, "old-name", "SandboxImages: use Host.imageSource(url) and Host.releaseImage(source)");
            } else if (n == "fileToken") {
                report(i, "old-name", "fileToken: a file is a File from Host.pickFile(), passed to a transfer");
            } else if (n == "onViewModuleReadyChanged") {
                report(i, "old-name", "onViewModuleReadyChanged: use Backend.ready and onReadyChanged");
            } else if (n == "onViewModuleCrashed") {
                report(i, "old-name", "onViewModuleCrashed: use Backend.onStopped(error)");
            } else if (n == "onIntentRequested") {
                report(i, "old-name", "onIntentRequested: none (§3.10)");
            } else if (!dot
                && (n == "DropArea" || n == "FileDialog" || n == "FolderDialog" || n == "MessageDialog"
                    || n == "ColorDialog" || n == "FontDialog" || n == "FolderListModel" || n == "Settings"
                    || n == "StandardPaths" || n == "WorkerScript")) {
                report(i, "type", n + ": " + typeAdvice(n));
            } else if (n == "textDocument" || n == "saveToFile") {
                report(
                    i, "file-write", n + ": writes a file where the view says; a view saves through Host.saveFile()");
            } else if (n == "save" && is(i + 1u, "(") && !is(i + 2u, ")")) {
                report(i, "file-write",
                    "save(…) with an argument (Canvas.save(filename)) writes a file where the view says; a view saves "
                    "through Host.saveFile()");
            } else if (n.size() > 2u && n[0] == 'o' && n[1] == 'n' && std::isupper(static_cast<unsigned char>(n[2]))
                && hasUnderscore(n) && !dot) {
                report(i, "snake", n + ": a handler takes the camelCase name");
            } else if (n == "Backend" && !dot && is(i + 1u, ".") && ident(i + 2u)) {
                backendMember(i + 2u);
            } else if (n == "Host" && !dot && is(i + 1u, ".") && ident(i + 2u)) {
                hostMember(i + 2u);
            } else if (n == "model" && !dot && is(i + 1u, ".") && ident(i + 2u) && hasUnderscore(t[i + 2u].text)) {
                report(i + 2u, "snake", "model." + t[i + 2u].text + ": a role takes the camelCase name");
            } else if (n == "required" && is(i + 1u, "property")) {
                requiredProperty(i + 2u);
            }
        }
    }

    static std::string logosIdiom(const std::string& m)
    {
        if (m == "module") return "logos.module(…): use Backend";
        if (m == "model") return "logos.model(…): use Backend.<model> (it starts on its first read)";
        if (m == "watch") return "logos.watch(…): use Backend.<method>({…}).then(ok, err) and .progress(cb)";
        if (m == "request") return "logos.request(…): use a typed request method, Host.pickFile() or a prompt form";
        if (m == "isViewModuleReady") return "logos.isViewModuleReady(…): use Backend.ready";
        if (m == "streamUpload") return "logos.streamUpload(…): use Backend.<transfer>(file, params)";
        if (m == "respond") return "logos.respond(…): none (§3.10)";
        return "logos: the old surface; a view has Backend and Host";
    }

    static std::string typeAdvice(const std::string& n)
    {
        if (n == "DropArea") return "a dropped file's path; drops are off on every view's window";
        if (n == "FileDialog") return "hands a view a path; use Host.pickFile() or Host.saveFile()";
        if (n == "FolderDialog") return "hands a view a path; a view reaches files by id";
        if (n == "MessageDialog" || n == "ColorDialog" || n == "FontDialog")
            return "QtQuick.Dialogs opens native dialogs; use in-view Popup.Item dialogs instead";
        if (n == "FolderListModel") return "lists any folder the process can read";
        if (n == "Settings") return "writes a file where a view says; use a view-state field and a backend method";
        if (n == "WorkerScript") {
            return "runs a script in an engine of its own, which the sandbox does not watch: from it Qt.include, "
                   "module imports and Qt.openUrlExternally reach past the view's folder";
        }
        return "names the person's folders; the embedder's dialog chooses its own";
    }

    void backendMember(std::size_t m)
    {
        const std::string& n = t[m].text;
        if (n == "enums") {
            report(m, "enum", "Backend.enums: use Backend.<Enum>.<Member>");
        } else if (hasUnderscore(n)) {
            report(m, "snake", "Backend." + n + ": the camelCase name only");
        } else if (std::isupper(static_cast<unsigned char>(n[0])) && is(m + 1u, "[")) {
            report(m, "enum", "Backend." + n + "[…]: use Backend." + n + ".<Member>");
        }
    }

    void hostMember(std::size_t m)
    {
        static const std::set<std::string_view> known = {"active", "activeChanged", "density", "densityChanged",
            "pickFile", "saveFile", "imageSource", "releaseImage"};
        if (known.count(t[m].text) == 0u) {
            report(m, "host",
                "Host." + t[m].text + ": Host has active, density, pickFile, saveFile, imageSource, releaseImage");
        }
    }

    void requiredProperty(std::size_t i)
    {
        if (!ident(i)) return;
        ++i;
        while (is(i, ".") && ident(i + 1u)) i += 2u;
        if (is(i, "<")) {
            while (i < t.size() && !is(i, ">")) ++i;
            ++i;
        }
        if (ident(i) && hasUnderscore(t[i].text)) report(i, "snake", t[i].text + ": a role takes the camelCase name");
    }

    void backendCalls()
    {
        for (std::size_t i = 0; i + 3u < t.size(); ++i) {
            if (!is(i, "Backend") || afterDot(i) || !is(i + 1u, ".") || !ident(i + 2u) || !is(i + 3u, "(")) continue;
            const std::size_t end = closing(i + 3u);
            int braces = 0;
            for (std::size_t j = i + 4u; j + 1u < end; ++j) {
                if (t[j].k == K::Punct && t[j].text == "{") ++braces;
                if (t[j].k == K::Punct && t[j].text == "}") --braces;
                if (braces <= 0 || !(t[j].k == K::Ident || t[j].k == K::Str) || !is(j + 1u, ":")) continue;
                if (!(is(j - 1u, "{") || is(j - 1u, ","))) continue;
                if (hasUnderscore(t[j].text)) {
                    report(j, "snake", "{" + t[j].text + ": …}: a key takes the camelCase name");
                }
            }
        }
    }

    void hostFiles()
    {
        for (std::size_t i = 0; i + 3u < t.size(); ++i) {
            if (!is(i, "Host") || afterDot(i) || !is(i + 1u, ".") || !(is(i + 2u, "pickFile") || is(i + 2u, "saveFile"))
                || !is(i + 3u, "(")) {
                continue;
            }
            const std::size_t j = closing(i + 3u);
            if (!is(j, ".") || !is(j + 1u, "then") || !is(j + 2u, "(")) continue;
            const std::size_t thenEnd = closing(j + 2u);
            std::size_t k = j + 3u;
            std::string param;
            if (is(k, "function") && is(k + 1u, "(") && ident(k + 2u)) {
                param = t[k + 2u].text;
                k = closing(k + 1u);
            } else if (is(k, "(") && ident(k + 1u) && is(k + 2u, ")") && is(k + 3u, "=>")) {
                param = t[k + 1u].text;
                k += 4u;
            } else if (ident(k) && is(k + 1u, "=>")) {
                param = t[k].text;
                k += 2u;
            } else {
                continue;
            }
            std::size_t bodyEnd = thenEnd - 1u;
            if (is(k, "{")) bodyEnd = closing(k);
            for (std::size_t m = k; m + 2u < bodyEnd; ++m) {
                if (is(m, param) && !afterDot(m) && is(m + 1u, ".") && ident(m + 2u) && hasUnderscore(t[m + 2u].text)) {
                    report(m + 2u, "snake",
                        param + "." + t[m + 2u].text
                            + (is(i + 2u, "pickFile") ? ": a File has id, name, size and close()"
                                                      : ": a SaveTarget has id, name and close()"));
                }
            }
        }
    }
};

bool hasScannedExtension(std::string_view name)
{
    const std::string lower = asciiLower(name);
    auto endsWith = [&](std::string_view ext) {
        return lower.size() >= ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
    };
    // Match Long-S U+017F (UTF-8 C5 BF) variants `.jſ` / `.mjſ` alongside `.js` / `.mjs` [Q5-R2].
    return endsWith(".qml") || endsWith(".js") || endsWith(".mjs") || endsWith(".j\xc5\xbf") || endsWith(".mj\xc5\xbf");
}

bool isQmlExtension(std::string_view name)
{
    const std::string lower = asciiLower(name);
    return lower.size() >= 4u && lower.compare(lower.size() - 4u, 4u, ".qml") == 0;
}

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

bool readRegularFileNoFollow(
    int dirFd, const std::string& leaf, std::size_t maxBytes, std::string& out, std::string& err)
{
    int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
#ifdef O_NONBLOCK
    flags |= O_NONBLOCK;
#endif
    const ScopedFd fd(::openat(dirFd, leaf.c_str(), flags));
    if (!fd.valid()) {
        err = std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
        err = "not a regular file";
        return false;
    }
    out.clear();
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::strerror(errno);
            return false;
        }
        if (n == 0) break;
        if (out.size() + static_cast<std::size_t>(n) > maxBytes) {
            err = "exceeds size bound";
            return false;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

// Descriptor-based walk (NEVER follows symlinks, even under `--no-resource-check` [Q5-C2]):
// collects scannable files, validates `qmldir` `module` declarations, and checks Qt 6.12.1 crash filenames.
void walkTreeNoFollow(int dirFd, const std::string& displayPrefix, int depth, std::set<std::string>& appModules,
    std::vector<std::string>& filesToScan, std::vector<Finding>& findings, std::string& ioError)
{
    if (!ioError.empty()) return;
    if (depth > qr::kMaxDepth) {
        findings.push_back(Finding{displayPrefix, 1, 1, "resource", "directory exceeds maximum nesting depth"});
        return;
    }
    const int listFd = ::openat(dirFd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (listFd < 0) {
        ioError = displayPrefix + ": " + std::strerror(errno);
        return;
    }
    DIR* dir = ::fdopendir(listFd);
    if (dir == nullptr) {
        ioError = displayPrefix + ": " + std::strerror(errno);
        ::close(listFd);
        return;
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
        ioError = displayPrefix + ": " + std::strerror(rdErr);
        return;
    }
    std::sort(names.begin(), names.end());

    for (const std::string& name : names) {
        std::string childPath = displayPrefix;
        if (!childPath.empty()) childPath.push_back('/');
        childPath.append(name);
        struct stat st{};
        if (::fstatat(dirFd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            ioError = childPath + ": " + std::strerror(errno);
            return;
        }
        if (S_ISLNK(st.st_mode)) {
            findings.push_back(Finding{childPath, 1, 1, "symlink", "symbolic link is forbidden in a view tree"});
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            const ScopedFd sub(::openat(dirFd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (!sub.valid()) {
                if (errno == ELOOP) {
                    findings.push_back(
                        Finding{childPath, 1, 1, "symlink", "symbolic link is forbidden in a view tree"});
                } else {
                    ioError = childPath + ": " + std::strerror(errno);
                }
                return;
            }
            walkTreeNoFollow(sub.get(), childPath, depth + 1, appModules, filesToScan, findings, ioError);
            if (!ioError.empty()) return;
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;

        if (qr::isQt612UnregisterCrashName(name)) {
            findings.push_back(Finding{
                childPath, 1, 1, "filename", "filename has a Qt 6.12.1 type-unregistration crash pattern (G1165)"});
        }
        if (qr::isQmldir(name)) {
            std::string body;
            std::string readErr;
            if (!readRegularFileNoFollow(dirFd, name, qr::kMaxQmldirBytes, body, readErr)) {
                findings.push_back(Finding{childPath, 1, 1, "qmldir", "cannot read qmldir: " + readErr});
                continue;
            }
            if (const auto prob = qr::qmldirProblem(body)) {
                findings.push_back(Finding{childPath, 1, 1, "qmldir", "qmldir " + *prob});
            }
            std::istringstream in(body);
            std::string line;
            int lineNo = 0;
            while (std::getline(in, line)) {
                ++lineNo;
                std::istringstream ls(line);
                std::string kw;
                std::string uri;
                if (ls >> kw >> uri && kw == "module") {
                    if (isReservedModuleUri(uri)) {
                        findings.push_back(Finding{
                            childPath, lineNo, 1, "qmldir", "qmldir cannot declare reserved module '" + uri + "'"});
                    } else {
                        appModules.insert(uri);
                    }
                }
            }
            continue;
        }
        if (hasScannedExtension(name)) {
            filesToScan.push_back(childPath);
        }
    }
}

}  // namespace

bool isReservedModuleUri(std::string_view uri)
{
    if (uri.empty()) return true;
    if (uri == "QML" || uri == "Qt" || uri.rfind("Qt.", 0) == 0 || uri.rfind("Qt", 0) == 0) {
        // Any `Qt` / `Qt*` module namespace is reserved for Qt itself.
        return true;
    }
    if (uri == "Logos") return true;
    if (uri.rfind("Logos.", 0) == 0) {
        const std::string_view rest = uri.substr(6);
        const std::size_t dot = rest.find('.');
        const std::string_view seg = (dot == std::string_view::npos) ? rest : rest.substr(0, dot);
        for (std::string_view m : qi::kSharedLogosModules) {
            if (seg == m) return true;
        }
        for (std::string_view m : qi::kReservedLogosModules) {
            if (seg == m) return true;
        }
    }
    return false;
}

void scanSource(const std::string& path, std::string_view src, bool isQml, const std::set<std::string>& appModules,
    bool tests, std::vector<Finding>& out)
{
    Scanner sc{appModules, tests, out, {}, {}, {}};
    sc.scan(path, src, isQml);
}

QmlCheckReport checkPaths(const std::vector<std::string>& roots, const QmlCheckOptions& opts)
{
    QmlCheckReport rep;
    std::set<std::string> appModules;
    for (const std::string& mod : opts.extraModules) {
        if (isReservedModuleUri(mod)) {
            rep.findings.push_back(
                Finding{"<cli>", 1, 1, "import", "--module cannot claim reserved module URI '" + mod + "'"});
        } else {
            appModules.insert(mod);
        }
    }

    std::vector<std::string> files;
    for (const std::string& root : roots) {
        struct stat st{};
        if (::lstat(root.c_str(), &st) != 0) {
            rep.ioError = root + ": " + std::strerror(errno);
            return rep;
        }
        if (S_ISLNK(st.st_mode)) {
            rep.findings.push_back(Finding{root, 1, 1, "symlink", "root path is a symbolic link"});
            continue;
        }
        if (S_ISREG(st.st_mode)) {
            if (qr::isQt612UnregisterCrashName(root)) {
                rep.findings.push_back(Finding{
                    root, 1, 1, "filename", "filename has a Qt 6.12.1 type-unregistration crash pattern (G1165)"});
            }
            files.push_back(root);
            continue;
        }
        if (!S_ISDIR(st.st_mode)) {
            rep.findings.push_back(Finding{root, 1, 1, "resource", "path is neither a regular file nor a directory"});
            continue;
        }

        if (!opts.noResourceCheck) {
            qr::FolderRules rules;
            rules.exemptBackend = opts.exemptBackend;
            rules.developerFolder = false;
            const qr::FolderVerdict v = qr::checkFolder(root, rules);
            if (v.refused()) {
                std::string full = root;
                if (v.refusedPath.has_value() && !v.refusedPath->empty()) {
                    full.push_back('/');
                    full.append(*v.refusedPath);
                }
                std::string rule = "resource";
                if (v.reason == "is a link") {
                    rule = "symlink";
                } else if (v.reason.rfind("is a qmldir", 0) == 0) {
                    rule = "qmldir";
                }
                rep.findings.push_back(Finding{full, 1, 1, std::move(rule), v.reason});
            }
        }

        // Check `view.cbor` if `--view-dir` was set OR `<root>/view.cbor` exists.
        struct stat vcSt{};
        const std::string vcPath = root + "/view.cbor";
        const bool hasViewCbor = (::lstat(vcPath.c_str(), &vcSt) == 0);
        if (opts.isViewDir || hasViewCbor) {
            char realBuf[PATH_MAX];
            if (::realpath(root.c_str(), realBuf) == nullptr) {
                rep.findings.push_back(Finding{
                    root, 1, 1, "view-cbor", std::string("cannot canonicalize view dir: ") + std::strerror(errno)});
            } else {
                const auto vr = lcn::qt_host::validateViewResourceFolder(std::string(realBuf));
                if (!vr.ok()) {
                    rep.findings.push_back(Finding{vcPath, 1, 1, "view-cbor", vr.error});
                }
            }
        }

        const ScopedFd rootFd(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!rootFd.valid()) {
            if (errno == ELOOP) {
                rep.findings.push_back(Finding{root, 1, 1, "symlink", "root path is a symbolic link"});
            } else {
                rep.ioError = root + ": " + std::strerror(errno);
                return rep;
            }
            continue;
        }
        walkTreeNoFollow(rootFd.get(), root, 0, appModules, files, rep.findings, rep.ioError);
        if (!rep.ioError.empty()) return rep;
    }

    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());

    for (const std::string& f : files) {
        // Open without following symlinks [Q5-C2].
        const ScopedFd fd(::open(f.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        if (!fd.valid()) {
            if (errno == ELOOP) {
                rep.findings.push_back(Finding{f, 1, 1, "symlink", "symbolic link is forbidden"});
                continue;
            }
            rep.ioError = "cannot read " + f + ": " + std::strerror(errno);
            return rep;
        }
        struct stat st{};
        if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
            rep.findings.push_back(Finding{f, 1, 1, "resource", "not a regular file"});
            continue;
        }
        std::string body;
        char buf[8192];
        for (;;) {
            const ssize_t n = ::read(fd.get(), buf, sizeof buf);
            if (n < 0) {
                if (errno == EINTR) continue;
                rep.ioError = "cannot read " + f + ": " + std::strerror(errno);
                return rep;
            }
            if (n == 0) break;
            body.append(buf, static_cast<std::size_t>(n));
        }
        ++rep.filesScanned;
        scanSource(f, body, isQmlExtension(f), appModules, opts.tests, rep.findings);
    }

    std::stable_sort(rep.findings.begin(), rep.findings.end(), [](const Finding& a, const Finding& b) {
        return std::tie(a.path, a.line, a.col, a.rule, a.what) < std::tie(b.path, b.line, b.col, b.rule, b.what);
    });
    // Deduplicate identical findings (e.g. symlink detected by both checkFolder and walkTreeNoFollow).
    rep.findings.erase(std::unique(rep.findings.begin(), rep.findings.end(),
                           [](const Finding& a, const Finding& b) {
                               return a.path == b.path && a.line == b.line && a.col == b.col && a.rule == b.rule;
                           }),
        rep.findings.end());
    return rep;
}

void printImportList(std::ostream& out)
{
    out << "Qt modules (exact folders):\n";
    for (const auto& a : qi::kAllowedQtModules) {
        out << "  " << a.uri << (a.use == qi::Use::Dependency ? "  [loaded by another, not imported]" : "") << "  — "
            << a.why << "\n";
    }
    out << "Refused:\n";
    for (const auto& r : qi::kRefusedQtModules) {
        out << "  " << r.uri << "  — " << r.why << "\n";
    }
    out << "Logos:\n";
    for (auto m : qi::kReservedLogosModules) {
        if (m != "Testing") out << "  Logos." << m << "\n";
    }
    for (auto m : qi::kSharedLogosModules) {
        out << "  Logos." << m << "\n";
    }
}

}  // namespace lcn::view_kit
