#include <lcn/qt/DenyAllNAMFactory.h>

#include <lcn/qt/DenyAllNetworkAccessManager.h>

namespace lcn::qt::sandbox {

DenyAllNAMFactory::DenyAllNAMFactory(const QString& pluginLabel,
                                     std::shared_ptr<lcn::qt::sandbox::RefusalBudget> budget)
    : m_pluginLabel(pluginLabel)
    , m_budget(std::move(budget))
{
}

QNetworkAccessManager* DenyAllNAMFactory::create(QObject* parent)
{
    return new DenyAllNetworkAccessManager(parent, m_pluginLabel, m_budget);
}

} // namespace lcn::qt::sandbox
