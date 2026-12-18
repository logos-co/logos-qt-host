#pragma once
// MemberIdentity.hpp: process-internal bridge for Runtime-authenticated member identity
// (`lcn_current_member_host_data()` with GUI-thread `ScopedMemberSlot` fallback) [C3-C6, G1220].

#include <cstdint>
#include <string>

namespace lcn::qt_host {

struct CurrentMemberInfo {
    std::uint64_t memberSeq = 0;  // 0 in solo/unit-test mode; >= 1 in `--group` mode
    std::string module;
    std::string instanceId;
    int loadKind = -1;            // -1 = unchecked, LCN_SC_STUB, LCN_SC_TRUSTED_NATIVE
    void* opaqueSlot = nullptr;   // MemberSlot* for identity comparison
    bool inGroupMode = false;
};

using CurrentMemberResolver = bool (*)(CurrentMemberInfo& out);

void setCurrentMemberResolver(CurrentMemberResolver fn);
bool resolveCurrentMember(CurrentMemberInfo& out);

}  // namespace lcn::qt_host
