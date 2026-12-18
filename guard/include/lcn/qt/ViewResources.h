#pragma once
// What a view's folder may not hold [G1163]: the QML resource checks of the refactor plan §1.3, run by
// the Qt host before a view's engine exists. Qt-free (the installer can run them too).
//
// The pure functions are logosd's (logos_daemon/ui_views/uiresource.nim), line by line, plus the 64-bit
// fat Mach-O magics, which logosd's list lacks. Until logosd's view code goes (phase 6) these checks are
// made twice: a fix to one is made in both.
//
// Names are bytes, read as UTF-8 where it matters, as the file system gives them.
//
// Known limit: the files can change between this check and the engine's reads of them. The check
// stops what a folder holds when the view starts; the URL interceptor (RestrictedUrlInterceptor.h)
// still refuses a native plugin's qmldir at every load.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::qt::resources {

// A shared library by its first bytes (ELF, Mach-O thin or fat in either byte order, 32 or 64 bit, PE's
// `MZ`) or by its name: `.so`, `.dylib`, `.dll`, `.bundle`, or `.so` followed by dot-separated numbers;
// without ASCII case, and with the long s (U+017F) read as `s`.
bool isNativeCode(std::string_view path, std::string_view head);

// A file Qt reads as a `qmldir`: its last element without ASCII case and trailing dots and spaces.
bool isQmldir(std::string_view path);

// A `qmldir` line that loads a native plugin (`plugin`, `optional plugin`), split at ASCII spaces.
bool hasPluginLine(std::string_view qmldir);

// A character HFS+ ignores in a name, as "U+XXXX" (U+200C-200F, U+202A-202E, U+206A-206F, U+FEFF).
std::optional<std::string> hfsIgnoredChar(std::string_view path);

// Compiled QML Qt's disk cache could load in place of a source: `.qmlc`, `.jsc`, `.mjsc`, compared as
// isQmldir compares, with the long s read as `s`.
bool isCompiledQml(std::string_view path);

// Why a `qmldir` is refused, if it is: a byte outside ASCII (Qt splits words at Unicode spaces), then
// a line that loads a native plugin.
std::optional<std::string> qmldirProblem(std::string_view qmldir);

// A QML/JS/MJS document filename whose generated QML type name Qt 6.12.1 cannot unregister (pointer
// or list type differs under QMetaObject::normalizedType), which ends the process when the view is
// opened a second time [G1165, Q5-C3]. Pure C++17, zero Qt dependency.
bool isQt612UnregisterCrashName(std::string_view fileName);

// How one folder is checked.
struct FolderRules {
    // The backend library the app declares, relative to the folder with `/` between elements (as
    // logosd exempts its `module-binary`): not refused as native code. Empty: none.
    std::string exemptBackend;
    // A developer's source folder (a QML source given on the command line, a new engine per save): a
    // link is skipped and named in `skippedLinks`, not refused (an editor's lock link), unless its own
    // name is a `qmldir`'s, native code's or compiled QML's (`qmldir -> notes.txt` would else pass, its
    // target checked as an ordinary file) [Fable's item 5 plan review, addendum to §9.11]. In an
    // install folder a link refuses.
    bool developerFolder = false;
};

struct FolderVerdict {
    // Empty when the folder passes. Else the path refused, relative to the folder ("" for the folder
    // itself), and why.
    std::optional<std::string> refusedPath;
    std::string reason;
    std::vector<std::string> skippedLinks;  // developerFolder only, relative paths
    bool refused() const { return refusedPath.has_value(); }
};

// Bounds of the walk [IMPL].
inline constexpr int kMaxDepth = 64;
inline constexpr std::size_t kMaxEntries = 65536;
inline constexpr std::size_t kMaxQmldirBytes = std::size_t{1024} * 1024;

// Walks `folder` by descriptor, never following a link: only folders and regular files; each file but
// a `qmldir` read up to 4 bytes, each `qmldir` whole. Refused: a link (unless developerFolder), any
// other kind of file, native code by name or bytes, compiled QML by name, a `qmldir` with a problem, a
// name with a character HFS+ ignores, more than the bounds above. The folder itself must be a folder,
// not a link.
FolderVerdict checkFolder(const std::string& folder, const FolderRules& rules = {});

}  // namespace lcn::qt::resources
