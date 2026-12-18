#pragma once
// RouteSession.hpp: abstract route session seam (`IRouteSession`) and `S1` `logos::sdk::RouteSet`
// implementation (`RuntimeRouteSession`) powering `Logos.View 1.0` `Backend` [B2-C1, G1109, G1035].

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
    using OpenCallback = std::function<void(bool ok, std::string errorCode, std::string message)>;
    using CallCallback = std::function<void(CallResult)>;
    using EventCallback = std::function<void(std::span<const std::uint8_t> payloadCbor)>;
    using SessionEndedCallback = std::function<void(std::string_view code, std::string_view message)>;

    static constexpr std::uint32_t kMaxFileChunkBytes = 1024u * 1024u;

    virtual ~IRouteSession() = default;

    // Opens the single route to the paired backend asynchronously off the GUI thread.
    // Must never block the calling thread.
    virtual void openAsync(
        const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor, OpenCallback onOpened)
        = 0;

    // Submits an async CBOR method call. Returns a non-zero callId usable with cancelCall().
    virtual std::uint64_t submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor,
        CallCallback onComplete, std::uint64_t timeoutMs = 0, bool sensitive = false)
        = 0;

    virtual void cancelCall(std::uint64_t callId) = 0;

    virtual std::uint64_t subscribe(std::string_view eventId, EventCallback onEvent) = 0;
    virtual void unsubscribe(std::uint64_t subId) = 0;

    virtual void setSessionEndedCallback(SessionEndedCallback cb) = 0;

    // Cuts the RouteSet / cancels pending route open, calls, and subscriptions [G1109].
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

// Live `S1` `logos::sdk::RouteSet`-backed route session for `QmlAdapter` [B2-C1, G1109].
class RuntimeRouteSession final : public IRouteSession {
public:
    explicit RuntimeRouteSession(const logos_runtime_control_binding_t* rc);
    ~RuntimeRouteSession() override;

    void openAsync(const std::array<std::uint8_t, 32>& contractRoot, std::vector<std::uint8_t> schemaCbor,
        OpenCallback onOpened) override;

    std::uint64_t submitCall(std::string_view method, std::span<const std::uint8_t> paramsCbor, CallCallback onComplete,
        std::uint64_t timeoutMs = 0, bool sensitive = false) override;

    void cancelCall(std::uint64_t callId) override;

    std::uint64_t subscribe(std::string_view eventId, EventCallback onEvent) override;
    void unsubscribe(std::uint64_t subId) override;

    void setSessionEndedCallback(SessionEndedCallback cb) override;

    void close() override;
    bool isOpen() const override;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

}  // namespace lcn::qt_host::view
