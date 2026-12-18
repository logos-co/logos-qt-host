#include "RouteSession.hpp"

namespace lcn::qt_host::view {

struct RuntimeRouteSession::Shared {
    std::unique_ptr<::logos::sdk::LazyServiceThread> handoffExec;
    std::shared_ptr<::logos::sdk::ReleaseSet> releaseSet;
    ::logos::sdk::RouteSet routeSet;

    mutable std::mutex mu;
    bool closed = false;
    bool open = false;
    std::shared_ptr<::logos::sdk::PreparedCall> openCall;
    std::optional<::logos::sdk::Route> route;
    std::unordered_map<std::uint64_t, std::shared_ptr<::logos::sdk::PreparedCall>> inflight;
    std::unordered_map<std::uint64_t, ::logos::sdk::Subscription> subs;
    SessionEndedCallback endedCb;
    std::atomic<std::uint64_t> nextId{1u};
};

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

void RuntimeRouteSession::openAsync(
    const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor, OpenCallback onOpened)
{
    auto sh = shared_;
    if (!sh) return;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed || !sh->routeSet) {
            if (onOpened) onOpened(false, "UNAVAILABLE", "runtime control binding is unavailable");
            return;
        }
    }

    ::logos::sdk::RouteRequest req;
    req.cardinality = ::logos::sdk::RouteCardinality::Single;
    req.contract_root = contractRoot;
    req.schema_cbor = std::move(schemaCbor);

    std::weak_ptr<Shared> weak = sh;
    ::logos::sdk::EndCallback onRouteEnd([weak](::logos::sdk::ErrorCode reason) {
        auto s = weak.lock();
        if (!s) return;
        SessionEndedCallback cb;
        {
            std::lock_guard<std::mutex> lock(s->mu);
            if (s->closed) return;
            s->open = false;
            cb = s->endedCb;
        }
        if (cb) {
            const std::string code = errorCodeName(reason);
            cb(code.empty() ? std::string_view("UNAVAILABLE") : std::string_view(code), "backend route ended");
        }
    });

    auto onOpenedBox = std::make_shared<OpenCallback>(std::move(onOpened));
    auto onDone = [weak, onOpenedBox](::logos::sdk::Result<::logos::sdk::OpenedRoutes> res) mutable {
        auto s = weak.lock();
        if (!s) return;
        auto clearOpen = [&]() {
            std::shared_ptr<::logos::sdk::PreparedCall> old;
            bool wasClosed = false;
            {
                std::lock_guard<std::mutex> lock(s->mu);
                old = std::move(s->openCall);
                wasClosed = s->closed;
            }
            old.reset();
            return wasClosed;
        };
        if (!res) {
            if (clearOpen()) return;
            const std::string code = errorCodeName(res.error().code);
            if (onOpenedBox && *onOpenedBox) {
                (*onOpenedBox)(false, code.empty() ? std::string("UNAVAILABLE") : code,
                    res.error().message.value_or(std::string()));
            }
            return;
        }

        ::logos::sdk::Route openedRoute;
        std::string failCode = "UNAVAILABLE";
        std::string failMsg = "no backend provider route was materialized";
        for (auto& entry : res->routes) {
            if (entry.route) {
                openedRoute = std::move(*entry.route);
                break;
            }
            failCode = errorCodeName(entry.route.error().code);
            if (failCode.empty()) failCode = "UNAVAILABLE";
            failMsg = entry.route.error().message.value_or(std::string());
        }

        if (!openedRoute) {
            if (clearOpen()) return;
            if (onOpenedBox && *onOpenedBox) (*onOpenedBox)(false, std::move(failCode), std::move(failMsg));
            return;
        }

        bool accepted = false;
        ::logos::sdk::Route rejectedRoute;
        std::shared_ptr<::logos::sdk::PreparedCall> oldOpen;
        {
            std::lock_guard<std::mutex> lock(s->mu);
            oldOpen = std::move(s->openCall);
            if (!s->closed) {
                s->route = std::move(openedRoute);
                s->open = true;
                accepted = true;
            } else {
                rejectedRoute = std::move(openedRoute);
            }
        }
        oldOpen.reset();
        if (!accepted) {
            rejectedRoute.release();
            return;
        }
        if (onOpenedBox && *onOpenedBox) (*onOpenedBox)(true, {}, {});
    };

    auto prep = sh->routeSet.prepare_open_route(req, std::nullopt, std::move(onDone), std::move(onRouteEnd));
    if (!prep) {
        const std::string code = errorCodeName(prep.error().code);
        if (onOpenedBox && *onOpenedBox) {
            (*onOpenedBox)(
                false, code.empty() ? std::string("UNAVAILABLE") : code, prep.error().message.value_or(std::string()));
        }
        return;
    }

    auto openHandle = std::make_shared<::logos::sdk::PreparedCall>(std::move(*prep));
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed) {
            openHandle->release();
            return;
        }
        sh->openCall = openHandle;
    }

    const auto subRes = openHandle->submit();
    if (!subRes) {
        {
            std::lock_guard<std::mutex> lock(sh->mu);
            if (sh->openCall == openHandle) sh->openCall.reset();
        }
        openHandle->release();
        const std::string code = errorCodeName(subRes.error().code);
        if (onOpenedBox && *onOpenedBox) {
            (*onOpenedBox)(false, code.empty() ? std::string("UNAVAILABLE") : code,
                subRes.error().message.value_or(std::string()));
        }
    }
}

std::uint64_t RuntimeRouteSession::submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor,
    CallCallback onComplete, std::uint64_t timeoutMs, bool sensitive)
{
    auto sh = shared_;
    const std::uint64_t callId = sh ? sh->nextId.fetch_add(1u, std::memory_order_relaxed) : 0u;
    if (!sh) return callId;

    ::logos::sdk::Route routeCopy;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed || !sh->open || !sh->route.has_value()) {
            if (onComplete) {
                CallResult r;
                r.errorCode = "NOT_READY";
                r.message = "route is not open";
                r.sensitive = sensitive;
                onComplete(std::move(r));
            }
            return callId;
        }
        routeCopy = *sh->route;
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
    auto prep = routeCopy.prepare_raw(method, paramsCbor, timeoutOpt, std::move(cb), sensitive);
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

std::uint64_t RuntimeRouteSession::subscribe(std::string_view eventId, EventCallback onEvent)
{
    auto sh = shared_;
    if (!sh) return 0u;
    ::logos::sdk::Route routeCopy;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed || !sh->open || !sh->route.has_value()) return 0u;
        routeCopy = *sh->route;
    }
    auto cbBox = std::make_shared<EventCallback>(std::move(onEvent));
    auto subRes = routeCopy.subscribe_raw(eventId, [cbBox](std::vector<std::uint8_t> bytes) {
        if (cbBox && *cbBox) (*cbBox)(bytes);
    });
    if (!subRes) return 0u;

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

void RuntimeRouteSession::setSessionEndedCallback(SessionEndedCallback cb)
{
    auto sh = shared_;
    if (!sh) return;
    std::lock_guard<std::mutex> lock(sh->mu);
    sh->endedCb = std::move(cb);
}

void RuntimeRouteSession::close()
{
    auto sh = shared_;
    if (!sh) return;
    std::shared_ptr<::logos::sdk::PreparedCall> pendingOpen;
    std::unordered_map<std::uint64_t, std::shared_ptr<::logos::sdk::PreparedCall>> pendingCalls;
    std::unordered_map<std::uint64_t, ::logos::sdk::Subscription> pendingSubs;
    std::optional<::logos::sdk::Route> activeRoute;
    {
        std::lock_guard<std::mutex> lock(sh->mu);
        if (sh->closed) return;
        sh->closed = true;
        sh->open = false;
        sh->endedCb = {};
        pendingOpen = std::move(sh->openCall);
        sh->openCall.reset();
        pendingCalls.swap(sh->inflight);
        pendingSubs.swap(sh->subs);
        activeRoute = std::move(sh->route);
        sh->route.reset();
    }
    // Cancel pending calls first so providers & Runtime unwind promptly before RouteSet cuts the route.
    if (pendingOpen) (void)pendingOpen->cancel();
    for (auto& [_, call] : pendingCalls) {
        if (call) (void)call->cancel();
    }

    // Strict phase order: release calls -> subscriptions -> route via `RouteSet::close()` [G1109].
    pendingOpen.reset();
    pendingCalls.clear();
    pendingSubs.clear();
    activeRoute.reset();
    sh->routeSet.close();
    if (sh->handoffExec) sh->handoffExec->close();
}

bool RuntimeRouteSession::isOpen() const
{
    auto sh = shared_;
    if (!sh) return false;
    std::lock_guard<std::mutex> lock(sh->mu);
    return sh->open && !sh->closed;
}

}  // namespace lcn::qt_host::view
