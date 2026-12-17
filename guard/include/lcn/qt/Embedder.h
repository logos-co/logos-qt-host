#pragma once
// The program that shows views (the embedder) names itself to the library once, at start [G1161]: the
// library is the same code in every Qt host and holds no program's name. Its log lines name the
// embedder, and its two log categories are the embedder's.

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

// Call once in main, before the first engine and before anything else of the library's. The names are
// frozen at their first read (the first log line, the first engine): a call after that changes nothing
// and returns false. An empty category keeps the default.
bool setEmbedderNames(EmbedderNames names);

// The names in use. The first call freezes them.
const EmbedderNames& embedderNames();

}  // namespace lcn::qt
