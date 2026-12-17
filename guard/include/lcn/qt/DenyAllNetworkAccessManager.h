#pragma once

#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QString>

#include <memory>

namespace lcn::qt::sandbox {
class RefusalBudget;
}

class QIODevice;

namespace lcn::qt::sandbox {

class DenyAllNetworkAccessManager : public QNetworkAccessManager {
public:
    explicit DenyAllNetworkAccessManager(QObject* parent = nullptr,
                                         const QString& pluginLabel = QString(),
                                         std::shared_ptr<lcn::qt::sandbox::RefusalBudget> budget = {});

protected:
    QNetworkReply* createRequest(Operation op,
                                 const QNetworkRequest& request,
                                 QIODevice* outgoingData = nullptr) override;

private:
    QString m_pluginLabel;
    std::shared_ptr<lcn::qt::sandbox::RefusalBudget> m_budget;
};

} // namespace lcn::qt::sandbox
