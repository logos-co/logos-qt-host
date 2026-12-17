#include <lcn/qt/QmlOpenUrlRefusal.h>

#include <lcn/qt/Embedder.h>
#include <lcn/qt/SandboxLogging.h>

#include <QStringList>
#include <QUrl>

#include <memory>

// The library's first private Qt header (QmlOpenUrlRefusal.h): QQmlGuiProvider and QQml_setGuiProvider,
// exported from QtQml (Qt 6.10.2, private/qqmlglobal_p.h l.248-260).
#include <QtQml/private/qqmlglobal_p.h>

namespace lcn::qt {

namespace {

// The scheme in a refusal's line: a view makes it as long as it likes. QUrl keeps a scheme to ASCII
// letters, digits, '+', '-' and '.', so a byte is a character.
constexpr qsizetype kSchemeShown = 64;

class RefusingGuiProvider final : public QQmlGuiProvider {
public:
    QQmlGuiProvider* inner = nullptr;
    // One limit for the process: the call doesn't say which engine made it (Fable's view-log review §3).
    std::unique_ptr<lcn::qt::sandbox::RefusalBudget> budget = newBudget();

    static std::unique_ptr<lcn::qt::sandbox::RefusalBudget> newBudget()
    {
        return std::make_unique<lcn::qt::sandbox::RefusalBudget>(QString(), QStringLiteral("Qt.openUrlExternally refusals"));
    }

    QQmlApplication* application(QObject* parent) override
    {
        return inner ? inner->application(parent) : QQmlGuiProvider::application(parent);
    }
    QObject* inputMethod() override { return inner ? inner->inputMethod() : QQmlGuiProvider::inputMethod(); }
    QObject* styleHints() override { return inner ? inner->styleHints() : QQmlGuiProvider::styleHints(); }
    QStringList fontFamilies() override
    {
        return inner ? inner->fontFamilies() : QQmlGuiProvider::fontFamilies();
    }
    bool openUrlExternally(const QUrl& url) override
    {
        if (!budget->take()) return false;
        // The scheme only: a mailto: or an address can carry what a view put in it.
        const QString scheme = url.scheme();
        const QString cut = scheme.size() > kSchemeShown
                                ? QStringLiteral(" (the scheme cut, %1 bytes more)").arg(scheme.size() - kSchemeShown)
                                : QString();
        qCWarning(sandbox::lcLcnSandbox).noquote()
            << "Blocked Qt.openUrlExternally of a" << (scheme.left(kSchemeShown) + QLatin1Char(':'))
            << QStringLiteral("URL: no QML in %2 opens a link through Qt%1").arg(cut, embedderNames().displayName);
        return false;
    }
    QString pluginName() const override { return inner ? inner->pluginName() : QQmlGuiProvider::pluginName(); }
};

// Lives for the process: QtQml keeps a plain pointer to it.
RefusingGuiProvider* refusing()
{
    static RefusingGuiProvider* p = new RefusingGuiProvider;
    return p;
}

bool g_installed = false;

}  // namespace

void installQmlOpenUrlRefusal()
{
    if (g_installed) return;
    RefusingGuiProvider* p = refusing();
    QQmlGuiProvider* previous = QQml_setGuiProvider(p);
    if (previous != p) p->inner = previous;
    g_installed = true;
}

bool qmlOpenUrlRefusalInstalled()
{
    return g_installed;
}

void resetQmlOpenUrlRefusalBudgetForTesting()
{
    refusing()->budget = RefusingGuiProvider::newBudget();
}

void removeQmlOpenUrlRefusalForTesting()
{
    if (!g_installed) return;
    QQml_setGuiProvider(refusing()->inner);
    g_installed = false;
}

}  // namespace lcn::qt
