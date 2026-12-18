#include "EmbedderPolicy.hpp"

#include <cstring>

namespace lcn::qt_host {

bool EmbedderPolicy::loadBesideProgram(EmbedderPolicy& out, std::string& errOut)
{
    out.configuredModule.reset();
    errOut.clear();
    char modBuf[65] = "";
    char errBuf[512] = "";
    const int rc = lcn_em_load_beside_program(modBuf, sizeof(modBuf), errBuf, sizeof(errBuf));
    if (rc < 0) {
        errOut = errBuf[0] != '\0' ? std::string(errBuf) : std::string("failed to load embedder-module");
        return false;
    }
    if (rc == 1 && modBuf[0] != '\0') {
        out.configuredModule = std::string(modBuf);
    }
    return true;
}

bool EmbedderPolicy::isAuthorized(const char* module, int loadKind, const lcn_tn_list* trustedList) const
{
    if (module == nullptr || module[0] == '\0') return false;
    if (loadKind != static_cast<int>(LCN_SC_TRUSTED_NATIVE)) return false;

    if (configuredModule.has_value()) {
        return *configuredModule == module;
    }

    const char* soleModule = nullptr;
    const std::size_t distinct = lcn_tn_distinct_modules(trustedList, &soleModule);
    return distinct == 1u && soleModule != nullptr && std::strcmp(soleModule, module) == 0;
}

}  // namespace lcn::qt_host
