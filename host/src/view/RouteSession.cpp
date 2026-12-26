#include "RouteSession.hpp"

#include <system_error>

namespace lcn::qt_host::view {

using route_keeper::Pauses;
using route_keeper::RouteKeeper;

struct RuntimeRouteSession::Shared {
    std::unique_ptr<::logos::sdk::LazyServiceThread> handoffExec;
    std::shared_ptr<::logos::sdk::ReleaseSet> releaseSet;
    ::logos::sdk::RouteSet routeSet;

    mutable std::mutex mu;
    bool closed = false;
    bool inFront = true;
    std::shared_ptr<RouteKeeper> keeper;
    RouteKeeper::Opening opening;             // the last one, empty once it is lost
    std::optional<::logos::sdk::Route> route;  // the one that calls go to, from `use` until it is lost
    std::unordered_map<std::uint64_t, std::shared_ptr<::logos::sdk::PreparedCall>> inflight;
    std::unordered_map<std::uint64_t, ::logos::sdk::Subscription> subs;
    std::atomic<std::uint64_t> nextId{1u};

    std::shared_ptr<RouteKeeper> keeperNow()
    {
        const std::lock_guard<std::mutex> lock(mu);
        return closed ? nullptr : keeper;
    }
    // Under `mu`. A route whose end the view was not told yet is closed too.
    std::optional<::logos::sdk::Route> openRoute() const
    {
        return closed || !route || route->end_reason().has_value() ? std::nullopt : route;
    }
};

route_keeper::RouteKeeper::Options& sessionKeeperOptions()
{
    static route_keeper::RouteKeeper::Options options;
    return options;
}

RuntimeRouteSession::RuntimeRouteSession(const logos_runtime_control_binding_t* rc)
    : shared_(std::make_shared<Shared>())
{
    shared_->handoffExec = std::make_unique<::logos::sdk::LazyServiceThread>();
    shared_->releaseSet = std::make_shared<::logos::sdk::ReleaseSet>();
    if (rc != nullptr) {
        shared_->routeSet
            = ::logos::sdk::RouteSet::from_raw(rc, shared_->releaseSet, shared_->handoffExec.get(), nullptr);
    }
}

RuntimeRouteSession::~RuntimeRouteSession() { close(); }

void RuntimeRouteSession::start(
    const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor, Events events)
{
    auto sh = shared_;
    if (!sh) return;
    if (!sh->routeSet) {
        if (events.down) events.down("UNAVAILABLE", "runtime control binding is unavailable");
        return;
    }

    ::logos::sdk::RouteRequest req;
    req.cardinality = ::logos::sdk::RouteCardinality::Single;
    req.contract_root = contractRoot;
    req.schema_cbor = std::move(schemaCbor);

    const auto tell = [](const std::function<void(std::string, std::string)>& to, const ::logos::sdk::Failure& why) {
        const std::string code = errorCodeName(why.code);
        if (to) to(code.empty() ? std::string("UNAVAILABLE") : code, why.message.value_or(std::string()));
    };
    std::weak_ptr<Shared> weak = sh;
    RouteKeeper::Events kept;
    kept.opened = [weak, opened = std::move(events.opened)](const RouteKeeper::Opening& o) {
        if (auto s = weak.lock()) {
            const std::lock_guard<std::mutex> l(s->mu);
            s->opening = o;
        }
        if (opened) opened(o.number);
    };
    kept.lost = [weak, tell, lost = std::move(events.lost)](const ::logos::sdk::Failure& why) {
        if (auto s = weak.lock()) {
            const std::lock_guard<std::mutex> l(s->mu);
            s->opening = {};
            s->route.reset();
        }
        tell(lost, why);
    };
    kept.down = [tell, down = events.down](const ::logos::sdk::Failure& why) { tell(down, why); };
    try {
        const std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed || sh->keeper) return;
        sh->keeper
            = std::make_shared<RouteKeeper>(sh->routeSet, std::move(req), std::move(kept), sessionKeeperOptions());
        sh->keeper->in_front(sh->inFront);
    } catch (const std::system_error&) {
        if (events.down) events.down("UNAVAILABLE", "no thread to keep the backend's route");
    }
}

bool RuntimeRouteSession::use(std::uint64_t opening)
{
    auto sh = shared_;
    if (!sh) return false;
    const std::lock_guard<std::mutex> lock(sh->mu);
    if (sh->closed || !sh->opening.route || sh->opening.number != opening) return false;
    sh->route = sh->opening.route;
    return sh->openRoute().has_value();
}

void RuntimeRouteSession::serves(std::uint64_t opening)
{
    if (const auto k = shared_->keeperNow()) k->serves(opening);
}

void RuntimeRouteSession::failed(std::uint64_t opening, std::string_view code, std::string message)
{
    const ::logos::sdk::ErrorCode c = errorCodeOf(code);
    if (errorCodeName(c) != code) message.insert(0, std::string(code) + (message.empty() ? "" : ": "));
    if (const auto k = shared_->keeperNow()) k->failed(opening, ::logos::sdk::Failure(c, std::move(message)));
}

void RuntimeRouteSession::setInFront(bool inFront)
{
    {
        const std::lock_guard<std::mutex> lock(shared_->mu);
        shared_->inFront = inFront;
    }
    if (const auto k = shared_->keeperNow()) k->in_front(inFront);
}

std::uint64_t RuntimeRouteSession::submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor,
    CallCallback onComplete, std::uint64_t timeoutMs, bool sensitive)
{
    auto sh = shared_;
    const std::uint64_t callId = sh ? sh->nextId.fetch_add(1u, std::memory_order_relaxed) : 0u;
    if (!sh) return callId;

    std::optional<::logos::sdk::Route> route;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        route = sh->openRoute();
    }
    if (!route) {
        if (onComplete) {
            CallResult r;
            r.errorCode = "NOT_READY";
            r.message = "route is not open";
            r.sensitive = sensitive;
            onComplete(std::move(r));
        }
        return callId;
    }

    std::weak_ptr<Shared> weak = sh;
    auto cbBox = std::make_shared<CallCallback>(std::move(onComplete));
    ::logos::sdk::CompletionCallback cb(
        [weak, callId, sensitive, cbBox](::logos::sdk::Result<std::vector<std::uint8_t>> raw) mutable {
            std::shared_ptr<::logos::sdk::PreparedCall> finished;
            if (auto s = weak.lock()) {
                std::lock_guard<std::mutex> lock(s->mu);
                auto it = s->inflight.find(callId);
                if (it != s->inflight.end()) {
                    finished = std::move(it->second);
                    s->inflight.erase(it);
                }
            }
            // Destroy PreparedCall AFTER unlocking `s->mu`; `~PreparedCall` hands off `vtable->release`
            // to `handoffExec` when inside its own completion callback [IF l.2043].
            finished.reset();
            CallResult out;
            out.sensitive = sensitive;
            if (!raw) {
                out.errorCode = errorCodeName(raw.error().code);
                if (out.errorCode.empty()) out.errorCode = "MODULE_ERROR";
                out.message = raw.error().message.value_or(std::string());
            } else {
                out.payloadCbor = std::move(*raw);
            }
            if (cbBox && *cbBox) (*cbBox)(std::move(out));
        });

    const std::optional<std::uint64_t> timeoutOpt
        = timeoutMs > 0u ? std::optional<std::uint64_t>(timeoutMs) : std::nullopt;
    auto prep = route->prepare_raw(method, paramsCbor, timeoutOpt, std::move(cb), sensitive);
    if (!prep) {
        if (cbBox && *cbBox) {
            CallResult out;
            out.sensitive = sensitive;
            out.errorCode = errorCodeName(prep.error().code);
            if (out.errorCode.empty()) out.errorCode = "MODULE_ERROR";
            out.message = prep.error().message.value_or(std::string());
            (*cbBox)(std::move(out));
        }
        return callId;
    }

    auto callHandle = std::make_shared<::logos::sdk::PreparedCall>(std::move(*prep));
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed) {
            callHandle->release();
            if (cbBox && *cbBox) {
                CallResult out;
                out.sensitive = sensitive;
                out.errorCode = "CANCELLED";
                out.message = "route session closed";
                (*cbBox)(std::move(out));
            }
            return callId;
        }
        sh->inflight.emplace(callId, callHandle);
    }

    // NEVER hold `sh->mu` across `submit()`: synchronous completion inside `submit()` re-enters
    // `CompletionCallback` on this thread and locks `sh->mu`.
    const ::logos::sdk::Result<void> subRes = callHandle->submit();
    if (!subRes) {
        {
            std::lock_guard<std::mutex> lock(sh->mu);
            sh->inflight.erase(callId);
        }
        callHandle->release();
        if (cbBox && *cbBox) {
            CallResult out;
            out.sensitive = sensitive;
            out.errorCode = errorCodeName(subRes.error().code);
            if (out.errorCode.empty()) out.errorCode = "MODULE_ERROR";
            out.message = subRes.error().message.value_or(std::string());
            (*cbBox)(std::move(out));
        }
    }
    return callId;
}

void RuntimeRouteSession::cancelCall(std::uint64_t callId)
{
    auto sh = shared_;
    if (!sh || callId == 0u) return;
    std::shared_ptr<::logos::sdk::PreparedCall> callHandle;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        auto it = sh->inflight.find(callId);
        if (it != sh->inflight.end()) {
            callHandle = it->second;
        }
    }
    // NEVER hold `sh->mu` across `cancel()`: synchronous cancellation completion re-enters
    // `CompletionCallback` on this thread and locks `sh->mu`.
    if (callHandle) {
        (void)callHandle->cancel();
    }
}

std::uint64_t RuntimeRouteSession::subscribe(std::string_view eventId, EventCallback onEvent, std::string* refused)
{
    auto sh = shared_;
    if (!sh) return 0u;
    std::optional<::logos::sdk::Route> route;
    std::uint64_t opening = 0;
    std::shared_ptr<RouteKeeper> keeper;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        route = sh->openRoute();
        opening = sh->opening.number;
        keeper = sh->keeper;
    }
    if (!route) {
        if (refused) *refused = "NOT_READY";
        return 0u;
    }
    const auto fails = [name = std::string(eventId), opening](RouteKeeper& k, ::logos::sdk::ErrorCode code) {
        k.failed(opening, ::logos::sdk::Failure(code, "the subscription to " + name + " ended"));
    };
    auto cbBox = std::make_shared<EventCallback>(std::move(onEvent));
    auto subRes = route->subscribe_raw(
        eventId,
        [cbBox](std::vector<std::uint8_t> bytes) {
            if (cbBox && *cbBox) (*cbBox)(bytes);
        },
        [fails, weak = std::weak_ptr<RouteKeeper>(keeper)](::logos::sdk::ErrorCode code) {
            if (const auto k = weak.lock()) fails(*k, code);
        });
    if (!subRes) {
        const auto code = subRes.error().code;
        if (refused) *refused = errorCodeName(code);
        if (Pauses::open_refused(code) == Pauses::After::Later) fails(*keeper, code);
        return 0u;
    }

    const std::uint64_t id = sh->nextId.fetch_add(1u, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(sh->mu);
    if (sh->closed) {
        (void)subRes->unsubscribe();
        return 0u;
    }
    sh->subs.emplace(id, std::move(*subRes));
    return id;
}

void RuntimeRouteSession::unsubscribe(std::uint64_t subId)
{
    auto sh = shared_;
    if (!sh || subId == 0u) return;
    std::optional<::logos::sdk::Subscription> removed;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        auto it = sh->subs.find(subId);
        if (it != sh->subs.end()) {
            removed = std::move(it->second);
            sh->subs.erase(it);
        }
    }
    if (removed) (void)removed->unsubscribe();
}

void RuntimeRouteSession::close()
{
    auto sh = shared_;
    if (!sh) return;
    std::shared_ptr<RouteKeeper> keeper;
    std::unordered_map<std::uint64_t, std::shared_ptr<::logos::sdk::PreparedCall>> pendingCalls;
    std::unordered_map<std::uint64_t, ::logos::sdk::Subscription> pendingSubs;
    std::optional<::logos::sdk::Route> activeRoute;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed) return;
        sh->closed = true;
        keeper = sh->keeper;
        sh->opening = {};
        pendingCalls.swap(sh->inflight);
        pendingSubs.swap(sh->subs);
        activeRoute = std::move(sh->route);
        sh->route.reset();
    }
    // The answers to `close_route`, and to what a renewal or an open asked for, may never come: nothing here waits for
    // them.
    const ::logos::sdk::NonBlockingThreadGuard neverWaits;
    // Cancel pending calls first so providers & Runtime unwind promptly before RouteSet cuts the route.
    for (auto& [_, call] : pendingCalls) {
        if (call) (void)call->cancel();
    }

    // Strict phase order: release calls -> the keeper -> subscriptions -> route via `RouteSet::close()` [G1109].
    pendingCalls.clear();
    if (keeper) keeper->close();
    pendingSubs.clear();
    activeRoute.reset();
    sh->routeSet.close();
    // An open that was asked for goes on after that close, and the lease closes its route by name when the answer
    // comes. It belongs to the release set, which a module's destroy sweeps; this route set has no module instance
    // behind it.
    sh->releaseSet->sweep_all();
    if (sh->handoffExec) sh->handoffExec->close();
}

bool RuntimeRouteSession::isOpen() const
{
    auto sh = shared_;
    if (!sh) return false;
    std::lock_guard<std::mutex> lock(sh->mu);
    return sh->openRoute().has_value();
}

}  // namespace lcn::qt_host::view
