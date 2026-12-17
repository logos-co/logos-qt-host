#pragma once

#include <QString>
#include <QStringList>

class QQmlEngine;

// The ui_qml sandbox policy, factored out of PluginLoader so it can be unit
// tested against a bare QQmlEngine (it depends only on Qt, never on the SDK,
// liblogos or the rest of basecamp).
namespace lcn::qt::sandbox {

// Applies the sandbox to a freshly-created QML engine:
//   * import paths  — module dir(s) first, then Qt's defaults, so the module's
//                     own QML/JS resolves;
//   * a deny-all QQmlNetworkAccessManagerFactory (no network);
//   * a RestrictedUrlInterceptor confining file/qmldir resolution to the
//     module's dir and Qt's allowlisted modules (AllowedQtModules.h),
//     forbidding a qmldir under the module's (untrusted) dir from declaring a
//     native C++ plugin, and keeping `import Logos.<Reserved>` from resolving in
//     the module's tree: the shared Logos.* modules are the program's own
//     resources (qrc:/qt/qml/Logos), never a folder.
//
// Deliberately does NOT add the untrusted installDir to the engine's native
// plugin search path, and keeps Qt's default pluginPathList intact.
//
// It also turns drops off (QML surface design §2 item 3, step 1): a DropArea hands a view a dropped
// file's path. Every window that shows the engine's view, or that the view makes (`Window {}`),
// refuses the drag events Qt delivers from outside; Qt Quick's own Drag inside the view still works
// (ViewDrops.h).
//
// `appLibDir` is the application library dir (in production <appDir>/../lib); tests
// pass an explicit value (often empty). It is kept off Qt's roots, and is no
// import path: nothing under it answers for a module. `pluginLabel`
// is an optional identifier (e.g. the module name) prefixed onto every sandbox
// diagnostic — omit in tests. Returns the set of import roots that were treated
// as untrusted — useful for assertions.
QStringList configure(QQmlEngine* engine, const QString& installDir, const QString& qmlViewPath,
    const QString& appLibDir, const QString& pluginLabel = QString());

// Which of Qt's modules off the allowed list (AllowedQtModules.h: the refused ones, QtCore,
// QtQuick.Dialogs and the rest that hand a view paths, first, then every other module under Qt's
// import roots) a view in `engine`, set up by configure(), could import anyway: Qt imports a module
// whose types the process already has without reading its qmldir, so the interceptor never sees it.
// Empty when none. The surfaces load no view while this is not empty. Every import root outside the
// program's own folders counts as Qt's: the embedder's own modules there (QML_IMPORT_PATH) are counted;
// in the program's folder, configure()'s appLibDir or qrc: they are not, and a view can import them.
QStringList refusedModulesInProcess(QQmlEngine* engine);

// The folders configure() treats as untrusted for the same arguments, in its order: the install
// folder, then the QML file's folder when it is another one [G1163].
QStringList untrustedRoots(const QString& installDir, const QString& qmlViewPath);

// The QML resource checks (ViewResources.h) on exactly those folders, before the view's engine exists
// [G1163]. `exemptBackend`: the backend library the app declares, relative to the install folder (not
// refused as native code). `qmlSourceIsDevelopers`: the QML file's folder is a developer's source tree
// (a new engine per save), where a link is skipped with one log line instead of refusing; it never
// applies to the install folder. A `.qml`, `.js` or `.mjs` file whose name Qt 6.12.1 cannot unregister
// its types by (a space next to a sign or another space, a line break, a comma before a C++ word) is
// refused: it would end the process when the view is opened again [G1165]. Returns the refusal, logged
// with `pluginLabel` (the host then loads no view), or an empty string when the folders pass.
QString refuseViewFolders(const QString& installDir, const QString& qmlViewPath,
    const QString& exemptBackend = QString(), bool qmlSourceIsDevelopers = false,
    const QString& pluginLabel = QString());

} // namespace lcn::qt::sandbox
