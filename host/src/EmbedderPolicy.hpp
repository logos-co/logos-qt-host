#pragma once
// EmbedderPolicy.hpp: protected Form B embedder-role authorization policy [G1222, Q4-C4].
//
// Pure C++17 (zero Qt), delegating file loading and distinct-module queries directly to
// `liblcn_stubcheck` (`G1153`/`G1154` single source of truth).

#include <lcn/stubcheck.h>

#include <optional>
#include <string>

namespace lcn::qt_host {

struct EmbedderPolicy {
    // Optional explicit module name read from publisher-owned `embedder-module` beside
    // `trusted-native.list` (`X.app/Contents/Resources/embedder-module` in a macOS bundle).
    std::optional<std::string> configuredModule;

    // Loads optional `embedder-module` beside the host executable via `lcn_em_load_beside_program`.
    // Returns true when absent (configuredModule = nullopt) or valid; false on malformed,
    // unreadable, FIFO/non-regular, oversized, or dangling symlink (`errOut` populated; host MUST
    // refuse to start with exit 70).
    static bool loadBesideProgram(EmbedderPolicy& out, std::string& errOut);

    // Returns true iff `(module, loadKind)` is authorized to register as the Form B embedder:
    //   1. `loadKind == LCN_SC_TRUSTED_NATIVE` is ALWAYS required (`LCN_SC_STUB` always refused).
    //   2. If `configuredModule` is set, `module` MUST equal `*configuredModule`.
    //   3. Otherwise (`embedder-module` absent), `trustedList` MUST contain strictly ONE distinct
    //      module name (which may have multiple digests) matching `module`; zero or 2+ distinct
    //      modules fail closed (`false`).
    bool isAuthorized(const char* module, int loadKind, const lcn_tn_list* trustedList) const;
};

}  // namespace lcn::qt_host
