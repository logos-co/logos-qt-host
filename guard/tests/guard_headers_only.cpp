// Built as a module that links LcnQt::guard_headers and Qt only, with undefined symbols an error: the
// header-only target needs none of the library's code [G1162].
#include <lcn/qt/RefusedModulesInterceptor.h>

#include <QQmlEngine>

extern "C" Q_DECL_EXPORT int lcnGuardHeadersOnly(QQmlEngine* engine)
{
    return lcn::qt::sandbox::refuseHandingModules(engine, QStringLiteral("a plugin")) ? 1 : 0;
}
