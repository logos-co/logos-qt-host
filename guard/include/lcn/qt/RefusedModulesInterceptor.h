#pragma once
// A4 on 8d64782: the six Qt modules that hand a view file paths (AllowedQtModules.h
// kRefusedQtModules) are refused on the embedder's own engines too, not only on a view's.
//
// Qt imports a module whose types the process already has without reading its qmldir, so a view's
// sandbox cannot refuse a module that another engine in the process has loaded. In a view host the
// sandboxed engine is the only one. In the embedder's process the embedder's own engines have no sandbox:
// a view loaded earlier keeps running, and if an embedder's engine loaded one of the six later, that view
// could import it then. With this on every engine of the embedder's, no engine in the process loads them
// through QML; lcn::qt::sandbox::refusedModulesInProcess(), run before each view loads, stays the check for
// what is linked in.
//
// Header-only, so an embedder's module (Basecamp's main_ui) uses it without linking the sandbox. It refuses
// nothing but the six modules' folders under the engine's import roots: the embedder's own QML and Qt's other
// modules load as before.
#include <lcn/qt/AllowedQtModules.h>

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QObject>
#include <QQmlAbstractUrlInterceptor>
#include <QQmlEngine>
#include <QString>
#include <QUrl>

namespace lcn::qt::sandbox {

class RefusedModulesInterceptor final : public QQmlAbstractUrlInterceptor {
public:
    // `refusedDirs`: canonical folder -> the module's URI.
    // `embedder`: the program's name in the log line (Embedder.h's displayName; this header is used
    // without the library's code, so it is passed here). No default: a caller that does not name the
    // program does not compile, so no line says "this program" in a program that has named itself.
    explicit RefusedModulesInterceptor(QHash<QString, QString> refusedDirs, QString embedder)
        : m_refusedDirs(std::move(refusedDirs)),
          m_embedder(std::move(embedder))
    {
    }

    QUrl intercept(const QUrl& url, DataType) override
    {
        if (m_refusedDirs.isEmpty() || !url.isLocalFile()) return url;
        const QString local = url.toLocalFile();
        QString path = QFileInfo(local).canonicalFilePath();
        if (path.isEmpty()) path = QDir::cleanPath(local);
        for (auto it = m_refusedDirs.cbegin(); it != m_refusedDirs.cend(); ++it) {
            if (path == it.key() || path.startsWith(it.key() + QLatin1Char('/'))) {
                qWarning().noquote() << QStringLiteral("Blocked \"%1\" on %3's own engine: %2 is refused in "
                                                       "this process (it hands a view file paths)")
                                            .arg(local, it.value(), m_embedder);
                return QUrl();
            }
        }
        return url;
    }

    // The folders of the six under `importRoots` (Qt's import paths) that exist. Roots inside the
    // program's resources (`qrc:`, `:`) are skipped (Fable's smaller point on f6fe657): every output
    // the flake builds links a shared Qt, whose modules are folders, and the resources hold only
    // the embedder's own static modules (Basecamp's qt_import_qml_plugins). A static Qt would
    // put the six there, out of this refusal's sight; qt-ios is the one such target, and no flake
    // output builds it. lcn::qt::sandbox::refusedModulesInProcess() still checks before each view loads.
    static QHash<QString, QString> refusedDirsUnder(const QStringList& importRoots)
    {
        QHash<QString, QString> dirs;
        for (const QString& p : importRoots) {
            if (p.startsWith(QStringLiteral("qrc:")) || p.startsWith(QLatin1Char(':'))) continue;
            const QString root = QDir(p).canonicalPath();
            if (root.isEmpty()) continue;
            for (const RefusedQtModule& refused : kRefusedQtModules()) {
                const QString dir = QDir(root + QLatin1Char('/') + refused.dir).canonicalPath();
                if (!dir.isEmpty()) dirs.insert(dir, refused.uri);
            }
        }
        return dirs;
    }

private:
    QHash<QString, QString> m_refusedDirs;
    QString m_embedder;
};

namespace detail {
// Owns the interceptor for the engine's lifetime (the engine does not take it).
class RefusedModulesHolder final : public QObject {
public:
    RefusedModulesHolder(QQmlEngine* engine, RefusedModulesInterceptor* i) : QObject(engine), m_interceptor(i) {}
    ~RefusedModulesHolder() override { delete m_interceptor; }
    RefusedModulesInterceptor* m_interceptor;
};
}  // namespace detail

// Puts the refusal on `engine`. Call it before the engine loads anything. `embedder` names the program in
// the refusal's line: Embedder.h's displayName where the library's code is linked, or the caller's own
// name in a module on LcnQt::guard_headers. Returns the interceptor (owned by the engine's lifetime), or
// nullptr for no engine.
inline RefusedModulesInterceptor* refuseHandingModules(QQmlEngine* engine, const QString& embedder)
{
    if (!engine) return nullptr;
    auto* interceptor = new RefusedModulesInterceptor(
        RefusedModulesInterceptor::refusedDirsUnder(engine->importPathList()), embedder);
    new detail::RefusedModulesHolder(engine, interceptor);
    engine->addUrlInterceptor(interceptor);
    return interceptor;
}

}  // namespace lcn::qt::sandbox
