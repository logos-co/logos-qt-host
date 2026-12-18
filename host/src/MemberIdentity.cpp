#include "MemberIdentity.hpp"

#include <atomic>

namespace lcn::qt_host {
namespace {

std::atomic<CurrentMemberResolver> g_resolver{nullptr};

}  // namespace

void setCurrentMemberResolver(CurrentMemberResolver fn) { g_resolver.store(fn, std::memory_order_release); }

bool resolveCurrentMember(CurrentMemberInfo& out)
{
    const CurrentMemberResolver fn = g_resolver.load(std::memory_order_acquire);
    if (fn == nullptr) return false;
    return fn(out);
}

}  // namespace lcn::qt_host
