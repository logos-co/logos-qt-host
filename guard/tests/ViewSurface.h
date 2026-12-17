#pragma once
// A view as Basecamp's InProcessQmlSurface shows one, for the tests the library took from the port: a
// QQuickWidget, drops refused, its engine under the sandbox and named for the log lines.

#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/ViewDrops.h>

#include <QDebug>
#include <QQmlEngine>
#include <QQuickWidget>
#include <QUrl>

#include <memory>

class Surface {
public:
    void load(const QString& installDir, const QString& qmlViewPath, const QString& label)
    {
        m_widget = std::make_unique<QQuickWidget>();
        lcn::qt::sandbox::refuseDrops(m_widget.get());
        QQmlEngine* engine = m_widget->engine();
        lcn::qt::sandbox::configure(engine, installDir, qmlViewPath, QString(), label);
        engine->setBaseUrl(QUrl::fromLocalFile(installDir + QLatin1Char('/')));
        if (const QStringList inProcess = lcn::qt::sandbox::refusedModulesInProcess(engine); !inProcess.isEmpty()) {
            qWarning() << "refused modules already in the process:" << inProcess;
            return;
        }
        m_widget->setSource(QUrl::fromLocalFile(qmlViewPath));
    }
    QQuickWidget* quickWidget() const { return m_widget.get(); }
    void unload() { m_widget.reset(); }

private:
    std::unique_ptr<QQuickWidget> m_widget;
};
