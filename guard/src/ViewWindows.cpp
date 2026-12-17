#include <lcn/qt/ViewWindows.h>

#include <QLibraryInfo>
#include <QPointer>
#include <QQmlContext>
#include <QSet>

#include <QtQuickTemplates2/private/qquickpopup_p.h>
#include <QtQuickTemplates2/private/qquickpopupwindow_p_p.h>

namespace lcn::qt::sandbox::detail {

namespace {
QSet<const QWindow*>& named()
{
    static QSet<const QWindow*> windows;
    return windows;
}
}  // namespace

void nameViewWindow(QWindow* window)
{
    if (!window || named().contains(window)) return;
    named().insert(window);
    viewWindowNamed(window);
    QObject::connect(window, &QObject::destroyed, window, [window] { named().remove(window); });
}

bool isNamedViewWindow(const QWindow* window)
{
    return window && named().contains(window);
}

QList<QWindow*> namedViewWindows()
{
    QList<QWindow*> out;
    for (const QWindow* w : named()) out << const_cast<QWindow*>(w);
    return out;
}

bool isQtTextEditingMenu(QQuickWindow* window)
{
    auto* popupWindow = qobject_cast<QQuickPopupWindow*>(window);
    QQuickPopup* popup = popupWindow ? popupWindow->popup() : nullptr;
    if (!popup || !QByteArray(popup->metaObject()->className()).startsWith("TextEditingContextMenu_QMLTYPE")) return false;
    // Made by one of Qt's own Controls files (a style's TextField.qml, TextArea.qml, ...): the context
    // an object is made in is that file's. Qt's styles are resources of their plugins; a Qt built
    // without them reads the files from its QML folder.
    QQmlContext* context = qmlContext(popup);
    if (!context) return false;
    const QUrl made = context->baseUrl();
    if (made.scheme() == QLatin1String("qrc"))
        return made.path().startsWith(QLatin1String("/qt-project.org/imports/QtQuick/Controls/"));
    const QString controls = QLibraryInfo::path(QLibraryInfo::QmlImportsPath) + QLatin1String("/QtQuick/Controls/");
    return made.isLocalFile() && made.toLocalFile().startsWith(controls);
}

}  // namespace lcn::qt::sandbox::detail
