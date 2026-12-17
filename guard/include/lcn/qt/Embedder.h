#pragma once
// The program that shows views (the embedder) names itself to the library once, at start [G1161]: the
// library is the same code in every Qt host and holds no program's name. Its log lines name the
// embedder, and its two log categories are the embedder's.
//
// One image of the library per process [G1159]: the window guard, the drop refuser, the shortcut
// matcher, the trusted-dialog guard, the image limits, the view log and the opener's provider are each
// one per process, and the view log tells the embedder's lines by the module the library is linked
// into. Link the static library into one image only (the program, or one shared library of its own);
// a module that needs only the refusal on its own engines links LcnQt::guard_headers [G1162].

#include <QByteArray>
#include <QString>

namespace lcn::qt {

struct EmbedderNames {
    // In the library's messages ("... through Logos Basecamp."). Default: "this program".
    QString displayName = QStringLiteral("this program");
    // The category of the sandbox's own lines (SandboxLogging.h). Default: "lcn.qt.sandbox".
    QByteArray sandboxCategory = QByteArrayLiteral("lcn.qt.sandbox");
    // The category a view's own output is logged under (ViewLog.h). Default: "lcn.qt.view".
    QByteArray viewCategory = QByteArrayLiteral("lcn.qt.view");
};

// The longest category name, in bytes.
inline constexpr qsizetype kMaxCategoryBytes = 127;

// Call once in main, before the first engine and before anything else of the library's. The names are
// frozen at their first read (the first log line, the first engine): a call after that changes nothing
// and returns false, as does a category longer than kMaxCategoryBytes or holding a NUL. An empty
// category keeps the default. The library keeps the categories' bytes in its own storage: the view log
// tells the embedder's lines from a view's by the module that holds a line's category name (ViewLog.h).
bool setEmbedderNames(EmbedderNames names);

// The names in use. The first call freezes them.
const EmbedderNames& embedderNames();

}  // namespace lcn::qt
