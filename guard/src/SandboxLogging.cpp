#include <lcn/qt/SandboxLogging.h>

#include <lcn/qt/Embedder.h>

namespace lcn::qt::sandbox {

// Named by the embedder (Embedder.h): made at its first use, which freezes the names.
const QLoggingCategory& lcLcnSandbox()
{
    static const QLoggingCategory category(embedderNames().sandboxCategory.constData());
    return category;
}

} // namespace lcn::qt::sandbox
