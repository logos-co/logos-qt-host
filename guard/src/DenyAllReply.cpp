#include <lcn/qt/DenyAllReply.h>

#include <QTimer>
#include <QUrl>

#include <lcn/qt/SandboxLogging.h>

namespace lcn::qt::sandbox {

namespace {
const char* operationName(QNetworkAccessManager::Operation op)
{
    switch (op) {
        case QNetworkAccessManager::HeadOperation:   return "HEAD";
        case QNetworkAccessManager::GetOperation:    return "GET";
        case QNetworkAccessManager::PutOperation:    return "PUT";
        case QNetworkAccessManager::PostOperation:   return "POST";
        case QNetworkAccessManager::DeleteOperation: return "DELETE";
        case QNetworkAccessManager::CustomOperation: return "CUSTOM";
        case QNetworkAccessManager::UnknownOperation: break;
    }
    return "UNKNOWN";
}
}

DenyAllReply::DenyAllReply(const QNetworkRequest& request,
                           QNetworkAccessManager::Operation op,
                           QObject* parent,
                           const QString& pluginLabel,
                           const std::shared_ptr<lcn::qt::sandbox::RefusalBudget>& budget)
    : QNetworkReply(parent)
{
    setRequest(request);
    setUrl(request.url());
    setOpenMode(QIODevice::ReadOnly);
    setError(QNetworkReply::ContentOperationNotPermittedError,
             QStringLiteral("Network access disabled for this QML engine"));

    if (!budget || budget->take())
        qCWarning(lcLcnSandbox).noquote()
            << QStringLiteral("Blocked network %1 %2%3: sandboxed ui_qml modules "
                              "may not use the network.")
                   .arg(QString::fromLatin1(operationName(op)),
                        lcn::qt::sandbox::quoted(request.url().toString(QUrl::RemoveUserInfo)),
                        pluginLabel.isEmpty()
                            ? QString()
                            : QStringLiteral(" [plugin=%1]").arg(pluginLabel));

    QTimer::singleShot(0, this, [this]() {
        emit errorOccurred(error());
        emit finished();
    });
}

void DenyAllReply::abort() {}

bool DenyAllReply::isSequential() const
{
    return true;
}

qint64 DenyAllReply::bytesAvailable() const
{
    return 0;
}

qint64 DenyAllReply::readData(char*, qint64)
{
    return -1;
}

qint64 DenyAllReply::writeData(const char*, qint64)
{
    return -1;
}

} // namespace lcn::qt::sandbox
