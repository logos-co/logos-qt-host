#include <lcn/qt/QmlSandbox.h>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickImageProvider>

#include <algorithm>
#include <memory>

#include <lcn/qt/AllowedQtModules.h>
#include <lcn/qt/DenyAllNAMFactory.h>
#include <lcn/qt/Embedder.h>
#include <lcn/qt/RestrictedUrlInterceptor.h>
#include <lcn/qt/SandboxImages.h>
#include <lcn/qt/SandboxLogging.h>
#include <lcn/qt/ViewResources.h>
#include <lcn/qt/ViewConsoleFrames.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewDrops.h>
#include <lcn/qt/ViewWindows.h>

namespace lcn::qt::sandbox {

namespace {

// Every Qt QML module under Qt's import roots that is not on the allowed list, by its import name: the
// refused ones first, in their order, then the rest sorted (Fable's code review §3: the refused six are
// too few, any off-list module the process has loaded would import past the sandbox). Read once per
// process. Every import root outside the program's own folders counts as Qt's: the embedder's own
// modules there (QML_IMPORT_PATH) are here too, and then no view loads; in the program's folder,
// configure()'s appLibDir or qrc: they are not, and a view can import them (README).
const QStringList& offListQtModules(const QStringList& qtRoots)
{
    static const QStringList v = [&qtRoots] {
        QStringList refused;
        for (const RefusedQtModule& module : kRefusedQtModules()) refused << module.uri;
        QStringList rest;
        for (const QString& root : qtRoots) {
            const QDir base(root);
            // Links followed, as configure() resolves them: a root of linked folders (Nix's buildEnv)
            // holds its modules there [Fable's second code review §2].
            QDirIterator it(root, {QStringLiteral("qmldir")}, QDir::Files,
                QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
            while (it.hasNext()) {
                const QString folder = base.relativeFilePath(QFileInfo(it.next()).path());
                if (folder.isEmpty() || folder == QLatin1String(".") || folder.startsWith(QLatin1String(".."))
                    || kAllowedQtModules().contains(folder))
                    continue;
                QString uri = folder;
                uri.replace(QLatin1Char('/'), QLatin1Char('.'));
                if (!refused.contains(uri) && !rest.contains(uri)) rest << uri;
            }
        }
        rest.sort();
        return refused + rest;
    }();
    return v;
}

// [Fable's second code review §1 and its addendum 2] Qt 6.12.1 names a document's type after its file,
// when the file's name less its last four characters starts with a capital (qqmlpropertycachecreator.cpp,
// processUrlForClassName; four for a .js file too), and registers two types by that name, a pointer
// and a list (qqmlmetatype.cpp l.163-164). It stores each under the normalized form of its name and
// unregisters it by the name as made (qmetatype.cpp l.144, l.180), reading past the lookup's end when
// the two differ. Qt unregisters a URL's types when the URL gets new ones: the second engine that
// opens such a file (a view closed and opened again) ends the process. Qt 6.10.2 searched by the type
// itself. The names that differ: a space next to anything but an ASCII letter, digit or `_`
// (`Main - Copy.qml`, `Main (1).qml`), two spaces in a row, a line break, and in the list's name
// only, a comma before a C++ word (`Shapes,class-a.qml`). Qt's own normalizedType decides.
bool qtEndsTheProcessOnTheTypeOf(const QString& fileName)
{
    // Strip the exact document suffix length (4 for .qml/.mjs, 3 for .js) [Q5-C3].
    qsizetype suffixLen = 0;
    if (fileName.endsWith(QStringLiteral(".qml"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral(".mjs"), Qt::CaseInsensitive))
        suffixLen = 4;
    else if (fileName.endsWith(QStringLiteral(".js"), Qt::CaseInsensitive))
        suffixLen = 3;
    else
        return false;
    if (fileName.size() <= suffixLen) return false;
    const QString base = fileName.chopped(suffixLen);
    if (!base.at(0).isUpper()) return false;
    const QByteArray name = base.toUtf8() + QByteArrayLiteral("_QMLTYPE_0");
    const QByteArray pointer = name + '*';
    const QByteArray list = QByteArrayLiteral("QQmlListProperty<") + name + '>';
    return QMetaObject::normalizedType(pointer.constData()) != pointer
        || QMetaObject::normalizedType(list.constData()) != list;
}

} // namespace

QStringList configure(QQmlEngine* engine, const QString& installDir, const QString& qmlViewPath,
    const QString& appLibDir, const QString& pluginLabel)
{
    const QStringList qtDefaultPaths = engine->importPathList();

    // Import paths: the module's own dir(s) first, then Qt's defaults. The module
    // needs its install dir on the import path so its own QML/JS resolves; the
    // interceptor below is what keeps that from being abused to load native code.
    // The shared Logos.* modules are the program's own resources (the design system
    // linked in: qrc:/qt/qml/Logos/…, on Qt's defaults), never a folder: one source
    // (Fable's conditions on the design system in the view host). So the app lib
    // dir is not an import path, and no Logos/<module> folder under it is a root.
    QStringList importPaths = qtDefaultPaths;
    importPaths.prepend(installDir);
    const QString qmlEntryDir = QFileInfo(qmlViewPath).absolutePath();
    if (!qmlEntryDir.isEmpty() && qmlEntryDir != installDir) importPaths.prepend(qmlEntryDir);
    engine->setImportPathList(importPaths);

    // SECURITY: Qt looks for a qmldir's plugin only beside the qmldir ("."),
    // which is how QtQuick and friends load theirs. That is the only place the
    // qmldir check in RestrictedUrlInterceptor below looks, so nothing else may
    // be searched: not the module's own dir (once prepended here, it let a
    // qmldir 'plugin' line load arbitrary native code), nor a dir from
    // $QML_PLUGIN_PATH, which Qt adds to every engine.
    engine->setPluginPathList({QStringLiteral(".")});
    // The engine's refusals, network and import alike, logged at most so many times (SandboxLogging.h).
    const auto refusals = std::make_shared<RefusalBudget>(pluginLabel);
    engine->setNetworkAccessManagerFactory(new DenyAllNAMFactory(pluginLabel, refusals));

    // Every ui_qml engine has a private, bounded, in-memory image provider.
    // It accepts only raster data supplied by this plugin and returns opaque
    // image IDs; no arbitrary network or filesystem access is introduced.
    auto* sandboxImages = new SandboxImages(engine);
    engine->addImageProvider(QStringLiteral("sandbox-media"), sandboxImages->createProvider());
    engine->rootContext()->setContextProperty(QStringLiteral("SandboxImages"), sandboxImages);

    // allowedRoots gate ALL local file/qmldir resolution. untrustedRoots is the
    // subset (the module's own dirs) where a qmldir may not declare a native
    // plugin — Qt would otherwise dlopen it without consulting this interceptor.
    // One computation for this and the folder check (refuseViewFolders).
    const QStringList untrusted = untrustedRoots(installDir, qmlViewPath);
    const QStringList& allowedRoots = untrusted;
    // Of Qt's own modules, only the listed ones (AllowedQtModules.h, the view runtime's list). The
    // app's own dirs are on the import path too, but hold no Qt modules.
    const QStringList appRoots = {appLibDir.isEmpty() ? QString() : QDir(appLibDir).canonicalPath(),
        QDir(QCoreApplication::applicationDirPath()).canonicalPath()};
    QStringList qtRoots;
    QStringList exactDirs;
    QHash<QString, QString> refusedDirs;
    for (const QString& p : qtDefaultPaths) {
        if (p.startsWith(QStringLiteral("qrc:"))) continue;
        const QString root = QDir(p).canonicalPath();
        if (root.isEmpty() || appRoots.contains(root) || qtRoots.contains(root)) continue;
        qtRoots << root;
        // Each listed module's own folder, exact (F10): QtQml does not let QtQml/XmlListModel in.
        for (const QString& module : kAllowedQtModules()) {
            const QString dir = QDir(root + QLatin1Char('/') + module).canonicalPath();
            if (!dir.isEmpty() && !exactDirs.contains(dir)) exactDirs << dir;
        }
        // Named in the log, and refused even if a listed folder held them.
        for (const RefusedQtModule& refused : kRefusedQtModules()) {
            const QString dir = QDir(root + QLatin1Char('/') + refused.dir).canonicalPath();
            if (!dir.isEmpty()) refusedDirs.insert(dir, refused.uri);
        }
    }
    // Drops hand a view a dropped file's path (DropArea): turned off on every window of this engine.
    refuseDropsOfEngine(engine);
    // The window guard's log line names the view as the host names it here, not by a URL the view
    // can choose (ViewWindows.h).
    nameViewEngine(engine, installDir, pluginLabel);
    // A console call Qt makes itself (Qt.callLater(console.count)) reads a frame that is not there:
    // every console call gets one (ViewConsoleFrames.h).
    giveConsoleCallsAFrame(engine);

    auto* interceptor
        = new RestrictedUrlInterceptor(allowedRoots, untrusted, pluginLabel, qtRoots, refusedDirs, exactDirs);
    interceptor->setRefusalBudget(refusals);
    engine->addUrlInterceptor(interceptor);

    // One-line summary so a post-mortem log always shows what the sandbox
    // was configured with for this plugin (install/entry dirs, whether the
    // vetted appLibDir is present). Individual block/redirect events are
    // logged at Warning by the interceptor / DenyAllReply.
    qCInfo(lcLcnSandbox).noquote() << QStringLiteral("Sandbox configured%1: install=\"%2\" entry=\"%3\" "
                                                     "appLibDir=%4 untrustedRoots=%5")
                                          .arg(pluginLabel.isEmpty()
                                                  ? QString()
                                                  : QStringLiteral(" for plugin=%1").arg(pluginLabel),
                                              installDir, qmlEntryDir,
                                              appLibDir.isEmpty() ? QStringLiteral("(none)") : appLibDir,
                                              QString::number(untrusted.size()));
    // Last, outside script: what the view logs is named, one line each, bounded (ViewLog.h).
    logViewEngine(engine, pluginLabel.isEmpty() ? QFileInfo(installDir).fileName() : pluginLabel);
    return untrusted;
}

QStringList untrustedRoots(const QString& installDir, const QString& qmlViewPath)
{
    QStringList roots{installDir};
    const QString qmlEntryDir = QFileInfo(qmlViewPath).absolutePath();
    if (!qmlEntryDir.isEmpty() && qmlEntryDir != installDir) roots << qmlEntryDir;
    return roots;
}

QString refuseViewFolders(const QString& installDir, const QString& qmlViewPath, const QString& exemptBackend,
    bool qmlSourceIsDevelopers, const QString& pluginLabel)
{
    const QString who = pluginLabel.isEmpty() ? QString() : QStringLiteral(" of ") + quoted(pluginLabel);
    const QStringList roots = untrustedRoots(installDir, qmlViewPath);
    QStringList checked;
    for (const QString& root : roots) {
        const bool install = root == installDir;
        resources::FolderRules rules;
        if (install) rules.exemptBackend = exemptBackend.toStdString();
        rules.developerFolder = !install && qmlSourceIsDevelopers;
        // A folder inside one already checked the same way is checked already.
        const QString inside = QDir::cleanPath(root);
        if (!rules.developerFolder && std::any_of(checked.cbegin(), checked.cend(), [&inside](const QString& done) {
                return inside.startsWith(done + QLatin1Char('/'));
            }))
            continue;
        const resources::FolderVerdict verdict = resources::checkFolder(QFile::encodeName(root).toStdString(), rules);
        auto inRoot = [&root](const std::string& rel) {
            return rel.empty() ? root : root + QLatin1Char('/') + QFile::decodeName(QByteArray::fromStdString(rel));
        };
        for (const std::string& link : verdict.skippedLinks)
            qCInfo(lcLcnSandbox).noquote()
                << QStringLiteral("Skipped the link %1 in the QML source folder%2: a developer's folder, links "
                                  "are not followed")
                       .arg(quoted(inRoot(link)), who);
        if (verdict.refusedPath) {
            const QString path = inRoot(*verdict.refusedPath);
            const QString line = QStringLiteral("Refused the view%1: %2 %3, so the view is not loaded")
                                     .arg(who, quoted(path), QString::fromStdString(verdict.reason));
            qCWarning(lcLcnSandbox).noquote() << line;
            return line;
        }
        // Every name, links' included (Qt names the type after the name in the URL), in every folder.
        QDirIterator names(root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (names.hasNext()) {
            const QString path = names.next();
            if (!qtEndsTheProcessOnTheTypeOf(names.fileName())) continue;
            const QString line
                = QStringLiteral("Refused the view%1: %2 has a name Qt %3 cannot unregister a type by (a space "
                                 "next to a sign or another space, a line break, or a comma before a C++ word), "
                                 "and the process would end when the view is opened again, so the view is not "
                                 "loaded")
                      .arg(who, quoted(path), QString::fromLatin1(qVersion()));
            qCWarning(lcLcnSandbox).noquote() << line;
            return line;
        }
        if (!rules.developerFolder) checked << inside;
    }
    return QString();
}

QStringList refusedModulesInProcess(QQmlEngine* engine)
{
    QStringList reachable;
    if (!engine) return reachable;
    RestrictedUrlInterceptor* interceptor = nullptr;
    for (QQmlAbstractUrlInterceptor* i : engine->urlInterceptors()) {
        interceptor = dynamic_cast<RestrictedUrlInterceptor*>(i);
        if (interceptor) break;
    }
    if (!interceptor) {
        // Not a sandboxed engine: nothing here refuses anything, so every module counts.
        for (const RefusedQtModule& refused : kRefusedQtModules()) reachable << refused.uri;
        return reachable;
    }
    // Each import is refused at its qmldir, so it resolves only when the process already has the
    // module's types: the bypass AllowedQtModules.h describes. Every off-list module under Qt's roots,
    // by import, not Qt's type registry: that misses a module linked in and not registered yet.
    static int serial = 0;
    interceptor->setQuiet(true);
    for (const QString& uri : offListQtModules(interceptor->qtRoots())) {
        QQmlComponent probe(engine);
        probe.setData(QStringLiteral("import QtQml\nimport %1\nQtObject {}\n").arg(uri).toUtf8(),
            QUrl(QStringLiteral("qrc:/lcn-sandbox-check/%1.qml").arg(++serial)));
        QElapsedTimer waited;
        waited.start();
        while (probe.isLoading() && waited.elapsed() < 2000) QCoreApplication::processEvents();
        // Fail closed: one that is still loading counts as reachable.
        if (!probe.isError()) reachable << uri;
    }
    interceptor->setQuiet(false);
    if (!reachable.isEmpty())
        qCWarning(lcLcnSandbox).noquote()
            << QStringLiteral("%2's process has loaded %1, which no view may use: a view would "
                              "import it past the sandbox, so none is loaded.")
                   .arg(reachable.join(QStringLiteral(", ")), embedderNames().displayName);
    return reachable;
}

} // namespace lcn::qt::sandbox
