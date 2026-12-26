#pragma once
// RouteSession.hpp: abstract route session seam (`IRouteSession`) and `S1` `logos::sdk::RouteSet`
// implementation (`RuntimeRouteSession`) powering `Logos.View 1.0` `Backend` [B2-C1, G1109, G1035].
// The route is kept by a `RouteKeeper`: it is renewed before its end, and opened again when the backend comes back.

#include <lcn/route_keeper/RouteKeeper.hpp>
#include <logos/sdk/consumer.hpp>
#include <logos/sdk/wipe.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lcn::qt_host::view {

inline std::string errorCodeName(::logos::sdk::ErrorCode c)
{
    switch (c) {
    case ::logos::sdk::ErrorCode::Ok:
        return {};
    case ::logos::sdk::ErrorCode::MethodNotFound:
        return "NOT_FOUND";
    case ::logos::sdk::ErrorCode::InvalidParams:
        return "INVALID_PARAMS";
    case ::logos::sdk::ErrorCode::Module:
        return "MODULE_ERROR";
    case ::logos::sdk::ErrorCode::NotAuthorised:
        return "NOT_AUTHORISED";
    case ::logos::sdk::ErrorCode::Transport:
        return "TRANSPORT_ERROR";
    case ::logos::sdk::ErrorCode::Timeout:
        return "TIMEOUT";
    case ::logos::sdk::ErrorCode::VersionMismatch:
        return "VERSION_MISMATCH";
    case ::logos::sdk::ErrorCode::NotReady:
        return "NOT_READY";
    case ::logos::sdk::ErrorCode::Cancelled:
        return "CANCELLED";
    }
    return "ABI_ERROR";
}

// The other way. A code that is none of the Runtime's (`SCHEMA_MISMATCH`) is the backend's fault: `Module`.
inline ::logos::sdk::ErrorCode errorCodeOf(std::string_view name)
{
    using enum ::logos::sdk::ErrorCode;
    for (const auto c :
        {MethodNotFound, InvalidParams, NotAuthorised, Transport, Timeout, VersionMismatch, NotReady, Cancelled}) {
        if (errorCodeName(c) == name) return c;
    }
    return Module;
}

struct CallResult {
    std::string errorCode;  // empty == OK; otherwise runtime/ABI error name (e.g. "CANCELLED", "NOT_READY")
    std::string message;
    std::vector<std::uint8_t> payloadCbor;
    bool sensitive = false;

    bool ok() const noexcept { return errorCode.empty(); }

    ~CallResult()
    {
        if (sensitive && !payloadCbor.empty()) {
            ::logos::sdk::wipe(payloadCbor);
        }
    }
    CallResult() = default;
    CallResult(const CallResult&) = default;
    CallResult& operator=(const CallResult&) = default;
    CallResult(CallResult&& o) noexcept
        : errorCode(std::move(o.errorCode)),
          message(std::move(o.message)),
          payloadCbor(std::move(o.payloadCbor)),
          sensitive(o.sensitive)
    {
        o.sensitive = false;
    }
    CallResult& operator=(CallResult&& o) noexcept
    {
        if (this != &o) {
            if (sensitive && !payloadCbor.empty()) ::logos::sdk::wipe(payloadCbor);
            errorCode = std::move(o.errorCode);
            message = std::move(o.message);
            payloadCbor = std::move(o.payloadCbor);
            sensitive = o.sensitive;
            o.sensitive = false;
        }
        return *this;
    }
};

struct FileReadResult {
    std::string errorCode;  // empty == OK
    std::string message;
    std::vector<std::uint8_t> data;
    bool ok() const noexcept { return errorCode.empty(); }

    ~FileReadResult()
    {
        if (!data.empty()) ::logos::sdk::wipe(data);
    }
    FileReadResult() = default;
    FileReadResult(const FileReadResult&) = default;
    FileReadResult& operator=(const FileReadResult&) = default;
    FileReadResult(FileReadResult&&) noexcept = default;
    FileReadResult& operator=(FileReadResult&&) noexcept = default;
};

struct FileWriteResult {
    std::string errorCode;  // empty == OK
    std::string message;
    bool hasWritten = false;
    std::uint64_t written = 0;
    bool ok() const noexcept { return errorCode.empty(); }
};

class IRouteSession {
public:
    using CallCallback = std::function<void(CallResult)>;
    using EventCallback = std::function<void(std::span<const std::uint8_t> payloadCbor)>;

    // What the route does, told on a thread of the session's own and never on the GUI thread. `opened` and `lost`
    // alternate strictly, beginning with `opened`; `down` comes at most once per outage (RouteKeeper.hpp).
    struct Events {
        // The backend can be reached. Nothing goes there before `use(opening)`.
        std::function<void(std::uint64_t opening)> opened;
        // From here on each call is refused with `NOT_READY`; those under way end with the Runtime's code.
        std::function<void(std::string code, std::string message)> lost;
        // The outage lasts, or was refused in a way that does not pass by itself.
        std::function<void(std::string code, std::string message)> down;
    };

    static constexpr std::uint32_t kMaxFileChunkBytes = 1024u * 1024u;

    virtual ~IRouteSession() = default;

    // Opens the single route to the paired backend off the calling thread, and keeps it open until `close`. Once.
    virtual void start(
        const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor, Events events)
        = 0;

    // Calls and subscriptions go to this opening from now on. False when it is over already: a `lost` follows then.
    virtual bool use(std::uint64_t opening) = 0;
    // The view has started on it: the outage is over.
    virtual void serves(std::uint64_t opening) = 0;
    // The view could not start on it, although it is open: it is `lost`, and opened again after a pause.
    virtual void failed(std::uint64_t opening, std::string_view code, std::string message) = 0;
    // Whether the person looks at the view.
    virtual void setInFront(bool inFront) = 0;

    // Submits an async CBOR method call. Returns a non-zero callId usable with cancelCall().
    virtual std::uint64_t submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor,
        CallCallback onComplete, std::uint64_t timeoutMs = 0, bool sensitive = false)
        = 0;

    virtual void cancelCall(std::uint64_t callId) = 0;

    // 0 when it is refused, with the code in `refused`. Unless that code stands for a refusal of this one event, the
    // opening is `lost`; so it is when the subscription ends later, though the route lives.
    virtual std::uint64_t subscribe(std::string_view eventId, EventCallback onEvent, std::string* refused = nullptr)
        = 0;
    virtual void unsubscribe(std::uint64_t subId) = 0;

    // Cuts the RouteSet / cancels pending route open, calls, and subscriptions [G1109]. It waits for no answer of the
    // Runtime's. No event is told after it.
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

// What a session's keeper is made with. A test gives it its own clock before it makes the session.
route_keeper::RouteKeeper::Options& sessionKeeperOptions();

// Live `S1` `logos::sdk::RouteSet`-backed route session for `QmlAdapter` [B2-C1, G1109].
class RuntimeRouteSession final : public IRouteSession {
public:
    explicit RuntimeRouteSession(const logos_runtime_control_binding_t* rc);
    ~RuntimeRouteSession() override;

    void start(
        const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor, Events events) override;
    bool use(std::uint64_t opening) override;
    void serves(std::uint64_t opening) override;
    void failed(std::uint64_t opening, std::string_view code, std::string message) override;
    void setInFront(bool inFront) override;

    std::uint64_t submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor, CallCallback onComplete,
        std::uint64_t timeoutMs = 0, bool sensitive = false) override;

    void cancelCall(std::uint64_t callId) override;

    std::uint64_t subscribe(std::string_view eventId, EventCallback onEvent, std::string* refused = nullptr) override;
    void unsubscribe(std::uint64_t subId) override;

    void close() override;
    bool isOpen() const override;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

}  // namespace lcn::qt_host::view
