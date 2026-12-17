#include <lcn/qt/ViewWindows.h>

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

ViewWindowNamedHook& namedHook()
{
    static ViewWindowNamedHook hook = nullptr;
    return hook;
}
}  // namespace

void setViewWindowNamedHook(ViewWindowNamedHook hook) { namedHook() = hook; }

void nameViewWindow(QWindow* window)
{
    if (!window || named().contains(window)) return;
    named().insert(window);
    if (ViewWindowNamedHook hook = namedHook()) hook(window);
    QObject::connect(window, &QObject::destroyed, window, [window] { named().remove(window); });
}

bool isNamedViewWindow(const QWindow* window) { return window && named().contains(window); }

QList<QWindow*> namedViewWindows()
{
    QList<QWindow*> out;
    for (const QWindow* w : named()) out << const_cast<QWindow*>(w);
    return out;
}

bool looksLikeQtTextEditingMenu(QQuickWindow* window)
{
    auto* popupWindow = qobject_cast<QQuickPopupWindow*>(window);
    QQuickPopup* popup = popupWindow ? popupWindow->popup() : nullptr;
    return popup && QByteArray(popup->metaObject()->className()).startsWith("TextEditingContextMenu_QMLTYPE");
}

}  // namespace lcn::qt::sandbox::detail
