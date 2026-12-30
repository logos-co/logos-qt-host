#pragma once
// ChannelWire.hpp: pure C++17 (zero Qt) Form A control channel wire codec & exact-slice
// `sendmsg`/`recvmsg` framing over C2's Unix stream socket (`docs/FORM-A-CHANNEL.md`)
// [PRESENTATION-PROFILE.md §4, §6, §8; G1186; Q3-C2; Q3-C7].

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::qt_host {

// Profile 2: the view's keys come by `lcn_view_keyboard_v1`; in 1 it was `wl_keyboard` [G1484].
inline constexpr std::uint32_t kFormAChannelVersion2 = 2u;
inline constexpr std::size_t kFormAMaxFrameBytes = 65536u;  // 64 KiB [PRESENTATION-PROFILE.md §4]
inline constexpr std::size_t kFormAMaxQueueFrames = 64u;
inline constexpr std::size_t kFormAMaxQueueBytes = 256u * 1024u;
inline constexpr std::size_t kFormAMaxFilters = 8u;
inline constexpr std::size_t kFormAMaxPatternsPerFilter = 8u;
inline constexpr std::size_t kFormAMaxTitleBytes = 128u;
inline constexpr std::size_t kFormAMaxFilterNameBytes = 64u;
inline constexpr std::size_t kFormAMaxFileNameBytes = 255u;
inline constexpr std::size_t kFormAMaxMessageBytes = 256u;
inline constexpr std::size_t kFormAMaxOpenPickFds = 8u;
inline constexpr std::uint64_t kFormAMaxSaveBytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;  // 64 GiB

// RAII owned POSIX file descriptor (`-1` means empty).
class ScopedFd {
public:
    ScopedFd() = default;
    explicit ScopedFd(int fd) noexcept : fd_(fd) {}
    ~ScopedFd();

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    ScopedFd(ScopedFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept;

    int get() const noexcept { return fd_; }
    bool valid() const noexcept { return fd_ >= 0; }
    int release() noexcept
    {
        const int f = fd_;
        fd_ = -1;
        return f;
    }
    void reset(int newFd = -1) noexcept;

private:
    int fd_ = -1;
};

struct FileFilter {
    std::string name;
    std::vector<std::string> patterns;
};

enum class ChannelRole {
    Embedder,  // Accepts ZERO SCM_RIGHTS fds from peer [PRESENTATION-PROFILE.md §4 l.144]
    View,      // Accepts 1 fd ONLY on `welcome`, `pick_ok`, `save_ok`
};

enum class ChannelMsgKind {
    // Handshake
    Hello,
    Welcome,
    Refused,
    // Embedder -> View
    Active,
    Density,
    Ping,
    PickOk,
    PickErr,
    SaveOk,
    SaveErr,
    SaveCommitOk,
    SaveCommitErr,
    WithdrawAck,
    // View -> Embedder
    Pong,
    PickReq,
    PickClose,
    SaveReq,
    SaveDone,
    SaveFailed,
    Withdraw,
};

struct ChannelMessage {
    ChannelMsgKind kind = ChannelMsgKind::Withdraw;
    std::vector<std::uint32_t> versions;  // Hello
    std::uint32_t version = 0;            // Welcome
    std::string reason;                   // Refused
    bool active = false;                  // Active
    std::string density;                  // Density
    std::uint64_t seq = 0;                // Ping, Pong, Pick*, Save*
    std::uint64_t nonce = 0;              // Ping, Pong
    std::uint64_t id = 0;                 // PickOk, PickClose, SaveOk, SaveDone, SaveFailed, SaveCommit*
    std::string name;                     // PickOk, SaveReq, SaveOk
    std::string title;                    // PickReq, SaveReq
    std::vector<FileFilter> filters;      // PickReq, SaveReq
    std::uint64_t size = 0;               // PickOk
    std::uint64_t maxBytes = 0;           // SaveOk
    std::uint64_t bytes = 0;              // SaveDone
    std::string code;                     // PickErr, SaveErr, SaveCommitErr
    std::string message;                  // PickErr, SaveErr, SaveCommitErr
    ScopedFd fd;                          // Welcome, PickOk, SaveOk (Embedder -> View only)
};

// Validation helpers (`docs/FORM-A-CHANNEL.md §3.4`, `PRESENTATION-PROFILE.md §8.1`).
bool isValidDensity(std::string_view s);
bool isValidErrorCode(std::string_view s);
bool validateFileFilterPattern(std::string_view pat, std::string* errOut = nullptr);
bool validateFileFilters(const std::vector<FileFilter>& filters, std::string* errOut = nullptr);
bool validateSuggestedFileName(std::string_view name, std::string* errOut = nullptr);
bool messageExpectsFd(ChannelMsgKind kind);
bool messageAllowedFromView(ChannelMsgKind kind);
bool messageAllowedFromEmbedder(ChannelMsgKind kind);

// Encodes `msg` as deterministic RFC 8949 §4.2.1 CBOR (without 4-byte length prefix).
// Returns false on invalid fields or if encoded payload exceeds `kFormAMaxFrameBytes`.
bool encodeChannelMessage(const ChannelMessage& msg, std::vector<std::uint8_t>& out, std::string* errOut = nullptr);

// Decodes deterministic RFC 8949 §4.2.1 CBOR payload into `out` (does not set `out.fd`).
bool decodeChannelMessage(
    const std::uint8_t* data, std::size_t len, ChannelMessage& out, std::string* errOut = nullptr);

enum class RecvStatus {
    Again,    // Need more data (EAGAIN / EWOULDBLOCK)
    Message,  // Complete validated message available in `out`
    Eof,      // Clean peer EOF at frame boundary
    Error,    // Fatal protocol/transport/SCM_RIGHTS error (close channel immediately!)
};

// Two-step exact-slice `recvmsg` reader (`4 - hdrHave`, then `L - bodyHave`) with zero cross-frame
// read-ahead and complete multi-`cmsghdr` / multi-fd `SCM_RIGHTS` close-all [Q3-C2].
class ChannelStreamReader {
public:
    explicit ChannelStreamReader(ChannelRole role) noexcept : role_(role) {}

    // Reads at most one complete message from non-blocking `fd`.
    // Returns `Message` when `out` is populated, `Again` when socket would block, `Eof` on clean
    // boundary EOF, or `Error` on any violation (all received fds are closed before returning).
    RecvStatus readNext(int fd, ChannelMessage& out, std::string* errOut = nullptr);

private:
    enum class Phase {
        Header,
        Body,
    };

    ChannelRole role_;
    Phase phase_ = Phase::Header;
    std::uint8_t hdr_[4] = {0, 0, 0, 0};
    std::size_t hdrHave_ = 0;
    std::vector<std::uint8_t> body_;
    std::size_t bodyHave_ = 0;
    ScopedFd pendingFd_;
};

enum class FlushStatus {
    Done,   // All queued frames flushed
    Again,  // Socket write buffer full; wait for POLLOUT and call flush() again
    Error,  // Peer closed (EPIPE/ECONNRESET) or fatal error
};

// Non-blocking bounded outbound frame queue (`<= 64` frames / `<= 256 KiB` payload) that flushes
// all prior frames before starting an fd-bearing frame and attaches `SCM_RIGHTS` only at byte 0
// of the frame header [Q3-C2].
class ChannelStreamWriter {
public:
    bool enqueue(const ChannelMessage& msg, ScopedFd attachedFd, std::string* errOut = nullptr);
    bool enqueue(const ChannelMessage& msg, std::string* errOut = nullptr) { return enqueue(msg, ScopedFd{}, errOut); }
    FlushStatus flush(int fd, std::string* errOut = nullptr);
    bool hasPending() const noexcept { return !queue_.empty(); }
    void clear() noexcept;

private:
    struct PendingFrame {
        std::vector<std::uint8_t> wire;  // 4-byte BE length + CBOR payload
        std::size_t sent = 0;
        ScopedFd fd;
        bool fdSent = false;
    };

    std::deque<PendingFrame> queue_;
    std::size_t queuedBytes_ = 0;
};

// Sets O_NONBLOCK and FD_CLOEXEC on `fd`.
bool setNonBlockingCloExec(int fd);

}  // namespace lcn::qt_host
