#include "ChannelWire.hpp"

#include "CborMin.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <set>
#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace lcn::qt_host {
namespace {

using Bytes = std::vector<std::uint8_t>;

void setErr(std::string* errOut, std::string msg)
{
    if (errOut != nullptr) *errOut = std::move(msg);
}

// Deterministic RFC 8949 §4.2.1 CBOR encoding helpers.
void appendHead(Bytes& out, std::uint8_t major, std::uint64_t val)
{
    const auto m = static_cast<std::uint8_t>(major << 5u);
    if (val < 24u) {
        out.push_back(static_cast<std::uint8_t>(m | val));
    } else if (val <= 0xFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 24u));
        out.push_back(static_cast<std::uint8_t>(val));
    } else if (val <= 0xFFFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 25u));
        out.push_back(static_cast<std::uint8_t>(val >> 8u));
        out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
    } else if (val <= 0xFFFFFFFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 26u));
        for (int shift = 24; shift >= 0; shift -= 8) {
            out.push_back(static_cast<std::uint8_t>((val >> static_cast<unsigned>(shift)) & 0xFFu));
        }
    } else {
        out.push_back(static_cast<std::uint8_t>(m | 27u));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<std::uint8_t>((val >> static_cast<unsigned>(shift)) & 0xFFu));
        }
    }
}

void appendUint(Bytes& out, std::uint64_t v) { appendHead(out, 0u, v); }

void appendTstr(Bytes& out, std::string_view s)
{
    appendHead(out, 3u, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void appendBool(Bytes& out, bool v) { out.push_back(v ? 0xF5u : 0xF4u); }

void appendFilters(Bytes& out, const std::vector<FileFilter>& filters)
{
    appendHead(out, 4u, filters.size());
    for (const FileFilter& f : filters) {
        // Exact wire key order: "name" (len 4) < "patterns" (len 8).
        appendHead(out, 5u, 2u);
        appendTstr(out, "name");
        appendTstr(out, f.name);
        appendTstr(out, "patterns");
        appendHead(out, 4u, f.patterns.size());
        for (const std::string& p : f.patterns) {
            appendTstr(out, p);
        }
    }
}

// Minimal strict deterministic CBOR reader (same RFC 8949 §4.2.1 rules as CborMin.cpp).
class WireReader {
public:
    WireReader(const std::uint8_t* data, std::size_t len) : data_(data), len_(len) {}

    bool eof() const { return pos_ == len_; }
    const std::uint8_t* ptrAt(std::size_t off) const { return data_ + off; }

    bool readHead(std::uint8_t& majorOut, std::uint64_t& argOut, std::string* err)
    {
        if (pos_ >= len_) {
            setErr(err, "unexpected EOF in CBOR head");
            return false;
        }
        const std::uint8_t b = data_[pos_++];
        const std::uint8_t major = static_cast<std::uint8_t>(b >> 5u);
        const std::uint8_t ai = static_cast<std::uint8_t>(b & 0x1Fu);
        if (ai == 31u || (ai >= 28u && ai <= 30u)) {
            setErr(err, "indefinite or reserved CBOR additional info");
            return false;
        }
        std::uint64_t arg = 0;
        if (ai < 24u) {
            arg = ai;
        } else if (ai == 24u) {
            if (len_ - pos_ < 1u) {
                setErr(err, "truncated 1-byte CBOR arg");
                return false;
            }
            arg = data_[pos_++];
            if (arg < 24u) {
                setErr(err, "non-minimal 1-byte CBOR integer");
                return false;
            }
        } else if (ai == 25u) {
            if (len_ - pos_ < 2u) {
                setErr(err, "truncated 2-byte CBOR arg");
                return false;
            }
            arg = (static_cast<std::uint64_t>(data_[pos_]) << 8u) | static_cast<std::uint64_t>(data_[pos_ + 1u]);
            pos_ += 2u;
            if (arg <= 0xFFu) {
                setErr(err, "non-minimal 2-byte CBOR integer");
                return false;
            }
        } else if (ai == 26u) {
            if (len_ - pos_ < 4u) {
                setErr(err, "truncated 4-byte CBOR arg");
                return false;
            }
            for (std::size_t i = 0; i < 4u; ++i) {
                arg = (arg << 8u) | static_cast<std::uint64_t>(data_[pos_++]);
            }
            if (arg <= 0xFFFFu) {
                setErr(err, "non-minimal 4-byte CBOR integer");
                return false;
            }
        } else {
            if (len_ - pos_ < 8u) {
                setErr(err, "truncated 8-byte CBOR arg");
                return false;
            }
            for (std::size_t i = 0; i < 8u; ++i) {
                arg = (arg << 8u) | static_cast<std::uint64_t>(data_[pos_++]);
            }
            if (arg <= 0xFFFFFFFFu) {
                setErr(err, "non-minimal 8-byte CBOR integer");
                return false;
            }
        }
        majorOut = major;
        argOut = arg;
        return true;
    }

    bool readUint(std::uint64_t& out, std::string* err)
    {
        std::uint8_t major = 0;
        if (!readHead(major, out, err)) return false;
        if (major != 0u) {
            setErr(err, "expected CBOR unsigned integer");
            return false;
        }
        return true;
    }

    bool readBool(bool& out, std::string* err)
    {
        if (pos_ >= len_) {
            setErr(err, "unexpected EOF reading CBOR bool");
            return false;
        }
        const std::uint8_t b = data_[pos_++];
        if (b == 0xF4u) {
            out = false;
            return true;
        }
        if (b == 0xF5u) {
            out = true;
            return true;
        }
        setErr(err, "expected CBOR bool");
        return false;
    }

    bool readTstr(std::string_view& out, std::size_t& rawBegin, std::size_t& rawEnd, std::string* err)
    {
        rawBegin = pos_;
        std::uint8_t major = 0;
        std::uint64_t n = 0;
        if (!readHead(major, n, err)) return false;
        if (major != 3u) {
            setErr(err, "expected CBOR text string");
            return false;
        }
        if (n > len_ - pos_) {
            setErr(err, "truncated CBOR text string");
            return false;
        }
        std::string_view sv(reinterpret_cast<const char*>(data_ + pos_), static_cast<std::size_t>(n));
        if (!isValidUtf8(sv)) {
            setErr(err, "CBOR text string is not valid UTF-8");
            return false;
        }
        pos_ += static_cast<std::size_t>(n);
        rawEnd = pos_;
        out = sv;
        return true;
    }

    bool readFilters(std::vector<FileFilter>& out, std::string* err)
    {
        std::uint8_t major = 0;
        std::uint64_t count = 0;
        if (!readHead(major, count, err)) return false;
        if (major != 4u || count > kFormAMaxFilters) {
            setErr(err, "filters must be an array of at most 8 items");
            return false;
        }
        out.clear();
        out.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            std::uint8_t fm = 0;
            std::uint64_t fLen = 0;
            if (!readHead(fm, fLen, err)) return false;
            if (fm != 5u || fLen != 2u) {
                setErr(err, "file_filter must be a 2-key CBOR map");
                return false;
            }
            FileFilter ff;
            std::string_view k1;
            std::size_t k1b = 0;
            std::size_t k1e = 0;
            if (!readTstr(k1, k1b, k1e, err)) return false;
            if (k1 != "name") {
                setErr(err, "file_filter key 0 must be 'name'");
                return false;
            }
            std::string_view nameSv;
            std::size_t nb = 0;
            std::size_t ne = 0;
            if (!readTstr(nameSv, nb, ne, err)) return false;
            ff.name = std::string(nameSv);

            std::string_view k2;
            std::size_t k2b = 0;
            std::size_t k2e = 0;
            if (!readTstr(k2, k2b, k2e, err)) return false;
            if (!wireKeyStrictlyLess(ptrAt(k1b), k1e - k1b, ptrAt(k2b), k2e - k2b) || k2 != "patterns") {
                setErr(err, "file_filter key 1 must be 'patterns'");
                return false;
            }
            std::uint8_t pm = 0;
            std::uint64_t pCount = 0;
            if (!readHead(pm, pCount, err)) return false;
            if (pm != 4u || pCount == 0u || pCount > kFormAMaxPatternsPerFilter) {
                setErr(err, "file_filter.patterns must contain 1..8 entries");
                return false;
            }
            ff.patterns.reserve(static_cast<std::size_t>(pCount));
            for (std::uint64_t j = 0; j < pCount; ++j) {
                std::string_view pat;
                std::size_t pb = 0;
                std::size_t pe = 0;
                if (!readTstr(pat, pb, pe, err)) return false;
                ff.patterns.emplace_back(pat);
            }
            out.push_back(std::move(ff));
        }
        return validateFileFilters(out, err);
    }

private:
    const std::uint8_t* data_;
    std::size_t len_;
    std::size_t pos_ = 0;
};

struct RawField {
    std::string_view key;
    const std::uint8_t* valPtr = nullptr;
    std::size_t valLen = 0;
};

// Skips one well-formed deterministic CBOR value (bounded depth <= 4) so we can decode `"kind"`
// regardless of where `"kind"` sits in the RFC 8949 length-first key order, while verifying
// strict wire key order across the entire top-level map.
bool skipDeterministicValue(const std::uint8_t* data, std::size_t len, std::size_t& pos, int depth, std::string* err)
{
    if (depth > 4) {
        setErr(err, "CBOR nesting too deep");
        return false;
    }
    WireReader r(data + pos, len - pos);
    if (pos >= len) {
        setErr(err, "unexpected EOF");
        return false;
    }
    const std::uint8_t first = data[pos];
    if (first == 0xF4u || first == 0xF5u) {
        pos += 1u;
        return true;
    }
    std::uint8_t major = 0;
    std::uint64_t arg = 0;
    const std::size_t startPos = pos;
    if (!r.readHead(major, arg, err)) return false;
    // Compute head size consumed by r.
    // Re-read using direct byte inspection for exact offset:
    const std::uint8_t ai = static_cast<std::uint8_t>(first & 0x1Fu);
    std::size_t headBytes = 1u;
    if (ai == 24u) {
        headBytes = 2u;
    } else if (ai == 25u) {
        headBytes = 3u;
    } else if (ai == 26u) {
        headBytes = 5u;
    } else if (ai == 27u) {
        headBytes = 9u;
    }
    pos = startPos + headBytes;

    if (major == 0u) {
        return true;
    }
    if (major == 2u || major == 3u) {
        if (arg > len - pos) {
            setErr(err, "truncated CBOR string");
            return false;
        }
        if (major == 3u) {
            std::string_view sv(reinterpret_cast<const char*>(data + pos), static_cast<std::size_t>(arg));
            if (!isValidUtf8(sv)) {
                setErr(err, "invalid UTF-8 in CBOR text string");
                return false;
            }
        }
        pos += static_cast<std::size_t>(arg);
        return true;
    }
    if (major == 4u) {
        if (arg > 64u) {
            setErr(err, "CBOR array too large");
            return false;
        }
        for (std::uint64_t i = 0; i < arg; ++i) {
            if (!skipDeterministicValue(data, len, pos, depth + 1, err)) return false;
        }
        return true;
    }
    if (major == 5u) {
        if (arg > 16u) {
            setErr(err, "CBOR map too large");
            return false;
        }
        bool hasPrev = false;
        std::size_t prevKb = 0;
        std::size_t prevKe = 0;
        for (std::uint64_t i = 0; i < arg; ++i) {
            const std::size_t kb = pos;
            if (!skipDeterministicValue(data, len, pos, depth + 1, err)) return false;
            const std::size_t ke = pos;
            if (hasPrev && !wireKeyStrictlyLess(data + prevKb, prevKe - prevKb, data + kb, ke - kb)) {
                setErr(err, "nested CBOR map keys out of deterministic order");
                return false;
            }
            hasPrev = true;
            prevKb = kb;
            prevKe = ke;
            if (!skipDeterministicValue(data, len, pos, depth + 1, err)) return false;
        }
        return true;
    }
    setErr(err, "unsupported CBOR major type in channel message");
    return false;
}

std::optional<ChannelMsgKind> parseKind(std::string_view s)
{
    if (s == "hello") return ChannelMsgKind::Hello;
    if (s == "welcome") return ChannelMsgKind::Welcome;
    if (s == "refused") return ChannelMsgKind::Refused;
    if (s == "active") return ChannelMsgKind::Active;
    if (s == "density") return ChannelMsgKind::Density;
    if (s == "ping") return ChannelMsgKind::Ping;
    if (s == "pick_ok") return ChannelMsgKind::PickOk;
    if (s == "pick_err") return ChannelMsgKind::PickErr;
    if (s == "save_ok") return ChannelMsgKind::SaveOk;
    if (s == "save_err") return ChannelMsgKind::SaveErr;
    if (s == "save_commit_ok") return ChannelMsgKind::SaveCommitOk;
    if (s == "save_commit_err") return ChannelMsgKind::SaveCommitErr;
    if (s == "withdraw_ack") return ChannelMsgKind::WithdrawAck;
    if (s == "pong") return ChannelMsgKind::Pong;
    if (s == "pick_req") return ChannelMsgKind::PickReq;
    if (s == "pick_close") return ChannelMsgKind::PickClose;
    if (s == "save_req") return ChannelMsgKind::SaveReq;
    if (s == "save_done") return ChannelMsgKind::SaveDone;
    if (s == "save_failed") return ChannelMsgKind::SaveFailed;
    if (s == "withdraw") return ChannelMsgKind::Withdraw;
    return std::nullopt;
}

#if !defined(_WIN32)
void closeAll(std::vector<int>& fds) noexcept
{
    for (int f : fds) {
        if (f >= 0) ::close(f);
    }
    fds.clear();
}
#endif

}  // namespace

ScopedFd::~ScopedFd() { reset(); }

ScopedFd& ScopedFd::operator=(ScopedFd&& other) noexcept
{
    if (this != &other) {
        reset(other.fd_);
        other.fd_ = -1;
    }
    return *this;
}

void ScopedFd::reset(int newFd) noexcept
{
    if (fd_ >= 0 && fd_ != newFd) {
#if defined(_WIN32)
        ::_close(fd_);
#else
        ::close(fd_);
#endif
    }
    fd_ = newFd;
}

bool setNonBlockingCloExec(int fd)
{
#if defined(_WIN32)
    (void)fd;
    return false;
#else
    if (fd < 0) return false;
    const int fdFlags = ::fcntl(fd, F_GETFD, 0);
    if (fdFlags < 0 || ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) return false;
    const int flFlags = ::fcntl(fd, F_GETFL, 0);
    if (flFlags < 0 || ::fcntl(fd, F_SETFL, flFlags | O_NONBLOCK) != 0) return false;
    return true;
#endif
}

bool isValidDensity(std::string_view s) { return s.empty() || s == "compact" || s == "comfortable" || s == "touch"; }

bool isValidErrorCode(std::string_view s)
{
    return s == "cancelled" || s == "not-active" || s == "busy" || s == "invalid-params" || s == "limit-reached"
        || s == "unavailable" || s == "io-error" || s == "size-mismatch" || s == "too-large" || s == "timeout";
}

bool validateFileFilterPattern(std::string_view pat, std::string* errOut)
{
    // PRESENTATION-PROFILE.md §8.1 l.405: each pattern is `*.` followed by 1..16 ASCII letters/digits.
    if (pat.size() < 3u || pat.size() > 18u || pat[0] != '*' || pat[1] != '.') {
        setErr(errOut, "filter pattern must match '*.<1..16 alnum>'");
        return false;
    }
    for (std::size_t i = 2u; i < pat.size(); ++i) {
        const char ch = pat[i];
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
        if (!ok) {
            setErr(errOut, "filter pattern extension must be ASCII alphanumeric");
            return false;
        }
    }
    return true;
}

bool validateFileFilters(const std::vector<FileFilter>& filters, std::string* errOut)
{
    if (filters.size() > kFormAMaxFilters) {
        setErr(errOut, "too many file filters (max 8)");
        return false;
    }
    for (const FileFilter& f : filters) {
        if (!validateOneLineText(f.name, kFormAMaxFilterNameBytes, errOut)) return false;
        if (f.patterns.empty() || f.patterns.size() > kFormAMaxPatternsPerFilter) {
            setErr(errOut, "file filter must have 1..8 patterns");
            return false;
        }
        for (const std::string& p : f.patterns) {
            if (!validateFileFilterPattern(p, errOut)) return false;
        }
    }
    return true;
}

bool validateSuggestedFileName(std::string_view name, std::string* errOut)
{
    if (!validateOneLineText(name, kFormAMaxFileNameBytes, errOut)) return false;
    if (name == "." || name == "..") {
        setErr(errOut, "file name must not be '.' or '..'");
        return false;
    }
    if (name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos) {
        setErr(errOut, "file name must be a single path element");
        return false;
    }
    return true;
}

bool messageExpectsFd(ChannelMsgKind kind)
{
    return kind == ChannelMsgKind::Welcome || kind == ChannelMsgKind::PickOk || kind == ChannelMsgKind::SaveOk;
}

bool messageAllowedFromView(ChannelMsgKind kind)
{
    switch (kind) {
    case ChannelMsgKind::Hello:
    case ChannelMsgKind::Pong:
    case ChannelMsgKind::PickReq:
    case ChannelMsgKind::PickClose:
    case ChannelMsgKind::SaveReq:
    case ChannelMsgKind::SaveDone:
    case ChannelMsgKind::SaveFailed:
    case ChannelMsgKind::Withdraw:
        return true;
    default:
        return false;
    }
}

bool messageAllowedFromEmbedder(ChannelMsgKind kind)
{
    switch (kind) {
    case ChannelMsgKind::Welcome:
    case ChannelMsgKind::Refused:
    case ChannelMsgKind::Active:
    case ChannelMsgKind::Density:
    case ChannelMsgKind::Ping:
    case ChannelMsgKind::PickOk:
    case ChannelMsgKind::PickErr:
    case ChannelMsgKind::SaveOk:
    case ChannelMsgKind::SaveErr:
    case ChannelMsgKind::SaveCommitOk:
    case ChannelMsgKind::SaveCommitErr:
    case ChannelMsgKind::WithdrawAck:
        return true;
    default:
        return false;
    }
}

bool encodeChannelMessage(const ChannelMessage& msg, std::vector<std::uint8_t>& out, std::string* errOut)
{
    out.clear();
    // Exact RFC 8949 §4.2.1 length-first wire key order documented in docs/FORM-A-CHANNEL.md §3!
    switch (msg.kind) {
    case ChannelMsgKind::Hello: {
        if (msg.versions.empty() || msg.versions.size() > 8u) {
            setErr(errOut, "hello.versions must have 1..8 entries");
            return false;
        }
        std::set<std::uint32_t> seen;
        for (std::uint32_t v : msg.versions) {
            if (v == 0u || !seen.insert(v).second) {
                setErr(errOut, "hello.versions must contain distinct positive uint32 values");
                return false;
            }
        }
        appendHead(out, 5u, 2u);
        appendTstr(out, "kind");
        appendTstr(out, "hello");
        appendTstr(out, "versions");
        appendHead(out, 4u, msg.versions.size());
        for (std::uint32_t v : msg.versions) appendUint(out, v);
        break;
    }
    case ChannelMsgKind::Welcome: {
        if (msg.version == 0u) {
            setErr(errOut, "welcome.version must be positive");
            return false;
        }
        appendHead(out, 5u, 2u);
        appendTstr(out, "kind");
        appendTstr(out, "welcome");
        appendTstr(out, "version");
        appendUint(out, msg.version);
        break;
    }
    case ChannelMsgKind::Refused: {
        if (!validateOneLineText(msg.reason, kFormAMaxMessageBytes, errOut)) return false;
        appendHead(out, 5u, 2u);
        appendTstr(out, "kind");
        appendTstr(out, "refused");
        appendTstr(out, "reason");
        appendTstr(out, msg.reason);
        break;
    }
    case ChannelMsgKind::Active: {
        appendHead(out, 5u, 2u);
        appendTstr(out, "kind");
        appendTstr(out, "active");
        appendTstr(out, "active");
        appendBool(out, msg.active);
        break;
    }
    case ChannelMsgKind::Density: {
        if (!isValidDensity(msg.density)) {
            setErr(errOut, "invalid density value");
            return false;
        }
        appendHead(out, 5u, 2u);
        appendTstr(out, "kind");
        appendTstr(out, "density");
        appendTstr(out, "density");
        appendTstr(out, msg.density);
        break;
    }
    case ChannelMsgKind::Ping: {
        appendHead(out, 5u, 3u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "ping");
        appendTstr(out, "nonce");
        appendUint(out, msg.nonce);
        break;
    }
    case ChannelMsgKind::Pong: {
        appendHead(out, 5u, 3u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "pong");
        appendTstr(out, "nonce");
        appendUint(out, msg.nonce);
        break;
    }
    case ChannelMsgKind::PickReq: {
        if (!validateOneLineText(msg.title, kFormAMaxTitleBytes, errOut)) return false;
        if (!validateFileFilters(msg.filters, errOut)) return false;
        appendHead(out, 5u, 4u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "pick_req");
        appendTstr(out, "title");
        appendTstr(out, msg.title);
        appendTstr(out, "filters");
        appendFilters(out, msg.filters);
        break;
    }
    case ChannelMsgKind::PickOk: {
        if (!validateSuggestedFileName(msg.name, errOut)) return false;
        appendHead(out, 5u, 5u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "pick_ok");
        appendTstr(out, "name");
        appendTstr(out, msg.name);
        appendTstr(out, "size");
        appendUint(out, msg.size);
        break;
    }
    case ChannelMsgKind::PickErr: {
        if (!isValidErrorCode(msg.code)) {
            setErr(errOut, "invalid pick_err code");
            return false;
        }
        if (!validateOneLineText(msg.message, kFormAMaxMessageBytes, errOut)) return false;
        appendHead(out, 5u, 4u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "code");
        appendTstr(out, msg.code);
        appendTstr(out, "kind");
        appendTstr(out, "pick_err");
        appendTstr(out, "message");
        appendTstr(out, msg.message);
        break;
    }
    case ChannelMsgKind::PickClose: {
        appendHead(out, 5u, 2u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "kind");
        appendTstr(out, "pick_close");
        break;
    }
    case ChannelMsgKind::SaveReq: {
        if (!validateSuggestedFileName(msg.name, errOut)) return false;
        if (!validateOneLineText(msg.title, kFormAMaxTitleBytes, errOut)) return false;
        if (!validateFileFilters(msg.filters, errOut)) return false;
        appendHead(out, 5u, 5u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "save_req");
        appendTstr(out, "name");
        appendTstr(out, msg.name);
        appendTstr(out, "title");
        appendTstr(out, msg.title);
        appendTstr(out, "filters");
        appendFilters(out, msg.filters);
        break;
    }
    case ChannelMsgKind::SaveOk: {
        if (!validateSuggestedFileName(msg.name, errOut)) return false;
        if (msg.maxBytes == 0u || msg.maxBytes > kFormAMaxSaveBytes) {
            setErr(errOut, "save_ok.max_bytes out of range");
            return false;
        }
        appendHead(out, 5u, 5u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "save_ok");
        appendTstr(out, "name");
        appendTstr(out, msg.name);
        appendTstr(out, "max_bytes");
        appendUint(out, msg.maxBytes);
        break;
    }
    case ChannelMsgKind::SaveErr: {
        if (!isValidErrorCode(msg.code)) {
            setErr(errOut, "invalid save_err code");
            return false;
        }
        if (!validateOneLineText(msg.message, kFormAMaxMessageBytes, errOut)) return false;
        appendHead(out, 5u, 4u);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "code");
        appendTstr(out, msg.code);
        appendTstr(out, "kind");
        appendTstr(out, "save_err");
        appendTstr(out, "message");
        appendTstr(out, msg.message);
        break;
    }
    case ChannelMsgKind::SaveDone: {
        if (msg.bytes > kFormAMaxSaveBytes) {
            setErr(errOut, "save_done.bytes exceeds maximum save bound");
            return false;
        }
        appendHead(out, 5u, 4u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "save_done");
        appendTstr(out, "bytes");
        appendUint(out, msg.bytes);
        break;
    }
    case ChannelMsgKind::SaveFailed: {
        appendHead(out, 5u, 2u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "kind");
        appendTstr(out, "save_failed");
        break;
    }
    case ChannelMsgKind::SaveCommitOk: {
        appendHead(out, 5u, 3u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "kind");
        appendTstr(out, "save_commit_ok");
        break;
    }
    case ChannelMsgKind::SaveCommitErr: {
        if (!isValidErrorCode(msg.code)) {
            setErr(errOut, "invalid save_commit_err code");
            return false;
        }
        if (!validateOneLineText(msg.message, kFormAMaxMessageBytes, errOut)) return false;
        appendHead(out, 5u, 5u);
        appendTstr(out, "id");
        appendUint(out, msg.id);
        appendTstr(out, "seq");
        appendUint(out, msg.seq);
        appendTstr(out, "code");
        appendTstr(out, msg.code);
        appendTstr(out, "kind");
        appendTstr(out, "save_commit_err");
        appendTstr(out, "message");
        appendTstr(out, msg.message);
        break;
    }
    case ChannelMsgKind::Withdraw: {
        appendHead(out, 5u, 1u);
        appendTstr(out, "kind");
        appendTstr(out, "withdraw");
        break;
    }
    case ChannelMsgKind::WithdrawAck: {
        appendHead(out, 5u, 1u);
        appendTstr(out, "kind");
        appendTstr(out, "withdraw_ack");
        break;
    }
    }

    if (out.empty() || out.size() > kFormAMaxFrameBytes) {
        setErr(errOut, "encoded channel message exceeds 64 KiB frame limit");
        out.clear();
        return false;
    }
    return true;
}

bool decodeChannelMessage(const std::uint8_t* data, std::size_t len, ChannelMessage& out, std::string* errOut)
{
    out = ChannelMessage{};
    if (data == nullptr || len == 0u || len > kFormAMaxFrameBytes) {
        setErr(errOut, "channel payload size out of bounds");
        return false;
    }
    WireReader r(data, len);
    std::uint8_t major = 0;
    std::uint64_t mapLen = 0;
    if (!r.readHead(major, mapLen, errOut)) return false;
    if (major != 5u || mapLen == 0u || mapLen > 8u) {
        setErr(errOut, "channel payload must be a non-empty CBOR map (1..8 keys)");
        return false;
    }

    // First pass: walk map keys in strict RFC 8949 §4.2.1 raw wire order and record each raw value slice.
    std::vector<RawField> fields;
    fields.reserve(static_cast<std::size_t>(mapLen));
    std::size_t pos = 0;
    {
        const std::uint8_t ai = static_cast<std::uint8_t>(data[0] & 0x1Fu);
        pos = ai < 24u ? 1u : (ai == 24u ? 2u : 0u);
        if (pos == 0u) {
            setErr(errOut, "invalid channel map header");
            return false;
        }
    }

    bool hasPrev = false;
    std::size_t prevKb = 0;
    std::size_t prevKe = 0;
    std::optional<ChannelMsgKind> kind;

    for (std::uint64_t i = 0; i < mapLen; ++i) {
        WireReader kr(data + pos, len - pos);
        std::string_view key;
        std::size_t relKb = 0;
        std::size_t relKe = 0;
        if (!kr.readTstr(key, relKb, relKe, errOut)) return false;
        const std::size_t kb = pos + relKb;
        const std::size_t ke = pos + relKe;
        if (hasPrev && !wireKeyStrictlyLess(data + prevKb, prevKe - prevKb, data + kb, ke - kb)) {
            setErr(errOut, "channel map keys out of deterministic CBOR order or duplicated");
            return false;
        }
        hasPrev = true;
        prevKb = kb;
        prevKe = ke;
        pos = ke;

        const std::size_t vb = pos;
        if (!skipDeterministicValue(data, len, pos, 0, errOut)) return false;
        const std::size_t ve = pos;
        fields.push_back(RawField{key, data + vb, ve - vb});

        if (key == "kind") {
            WireReader vr(data + vb, ve - vb);
            std::string_view kv;
            std::size_t dummy1 = 0;
            std::size_t dummy2 = 0;
            if (!vr.readTstr(kv, dummy1, dummy2, errOut) || !vr.eof()) {
                setErr(errOut, "channel message 'kind' must be a text string");
                return false;
            }
            kind = parseKind(kv);
            if (!kind.has_value()) {
                setErr(errOut, "unknown channel message kind");
                return false;
            }
        }
    }
    if (pos != len) {
        setErr(errOut, "trailing bytes after channel CBOR map");
        return false;
    }
    if (!kind.has_value()) {
        setErr(errOut, "channel message missing 'kind'");
        return false;
    }

    out.kind = *kind;

    auto findField = [&](std::string_view key) -> const RawField* {
        for (const RawField& f : fields) {
            if (f.key == key) return &f;
        }
        return nullptr;
    };
    auto readUintField = [&](std::string_view key, std::uint64_t& dst) -> bool {
        const RawField* f = findField(key);
        if (f == nullptr) {
            setErr(errOut, "missing uint field");
            return false;
        }
        WireReader vr(f->valPtr, f->valLen);
        return vr.readUint(dst, errOut) && vr.eof();
    };
    auto readTstrField = [&](std::string_view key, std::string& dst) -> bool {
        const RawField* f = findField(key);
        if (f == nullptr) {
            setErr(errOut, "missing text field");
            return false;
        }
        WireReader vr(f->valPtr, f->valLen);
        std::string_view sv;
        std::size_t d1 = 0;
        std::size_t d2 = 0;
        if (!vr.readTstr(sv, d1, d2, errOut) || !vr.eof()) return false;
        dst = std::string(sv);
        return true;
    };
    auto readBoolField = [&](std::string_view key, bool& dst) -> bool {
        const RawField* f = findField(key);
        if (f == nullptr) {
            setErr(errOut, "missing bool field");
            return false;
        }
        WireReader vr(f->valPtr, f->valLen);
        return vr.readBool(dst, errOut) && vr.eof();
    };
    auto readFiltersField = [&](std::vector<FileFilter>& dst) -> bool {
        const RawField* f = findField("filters");
        if (f == nullptr) {
            setErr(errOut, "missing filters field");
            return false;
        }
        WireReader vr(f->valPtr, f->valLen);
        return vr.readFilters(dst, errOut) && vr.eof();
    };

    switch (*kind) {
    case ChannelMsgKind::Hello: {
        if (fields.size() != 2u) {
            setErr(errOut, "hello must have exactly 2 keys");
            return false;
        }
        const RawField* vf = findField("versions");
        if (vf == nullptr) {
            setErr(errOut, "hello missing versions");
            return false;
        }
        WireReader vr(vf->valPtr, vf->valLen);
        std::uint8_t am = 0;
        std::uint64_t n = 0;
        if (!vr.readHead(am, n, errOut) || am != 4u || n == 0u || n > 8u) {
            setErr(errOut, "hello.versions must be an array of 1..8 uint32 values");
            return false;
        }
        std::set<std::uint32_t> seen;
        out.versions.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t i = 0; i < n; ++i) {
            std::uint64_t v = 0;
            if (!vr.readUint(v, errOut) || v == 0u || v > 0xFFFFFFFFu) {
                setErr(errOut, "hello.versions entry out of uint32 range");
                return false;
            }
            const auto u32 = static_cast<std::uint32_t>(v);
            if (!seen.insert(u32).second) {
                setErr(errOut, "hello.versions contains duplicate version");
                return false;
            }
            out.versions.push_back(u32);
        }
        return vr.eof();
    }
    case ChannelMsgKind::Welcome: {
        if (fields.size() != 2u) {
            setErr(errOut, "welcome must have exactly 2 keys");
            return false;
        }
        std::uint64_t v = 0;
        if (!readUintField("version", v) || v == 0u || v > 0xFFFFFFFFu) {
            setErr(errOut, "welcome.version invalid");
            return false;
        }
        out.version = static_cast<std::uint32_t>(v);
        return true;
    }
    case ChannelMsgKind::Refused:
        if (fields.size() != 2u || !readTstrField("reason", out.reason)) return false;
        return validateOneLineText(out.reason, kFormAMaxMessageBytes, errOut);
    case ChannelMsgKind::Active:
        return fields.size() == 2u && readBoolField("active", out.active);
    case ChannelMsgKind::Density:
        if (fields.size() != 2u || !readTstrField("density", out.density)) return false;
        if (!isValidDensity(out.density)) {
            setErr(errOut, "invalid density value");
            return false;
        }
        return true;
    case ChannelMsgKind::Ping:
    case ChannelMsgKind::Pong:
        return fields.size() == 3u && readUintField("seq", out.seq) && readUintField("nonce", out.nonce);
    case ChannelMsgKind::PickReq:
        if (fields.size() != 4u || !readUintField("seq", out.seq) || !readTstrField("title", out.title)
            || !readFiltersField(out.filters)) {
            return false;
        }
        return validateOneLineText(out.title, kFormAMaxTitleBytes, errOut);
    case ChannelMsgKind::PickOk:
        if (fields.size() != 5u || !readUintField("id", out.id) || !readUintField("seq", out.seq)
            || !readTstrField("name", out.name) || !readUintField("size", out.size)) {
            return false;
        }
        return validateSuggestedFileName(out.name, errOut);
    case ChannelMsgKind::PickErr:
    case ChannelMsgKind::SaveErr:
        if (fields.size() != 4u || !readUintField("seq", out.seq) || !readTstrField("code", out.code)
            || !readTstrField("message", out.message)) {
            return false;
        }
        if (!isValidErrorCode(out.code)) {
            setErr(errOut, "invalid error code");
            return false;
        }
        return validateOneLineText(out.message, kFormAMaxMessageBytes, errOut);
    case ChannelMsgKind::PickClose:
    case ChannelMsgKind::SaveFailed:
        return fields.size() == 2u && readUintField("id", out.id);
    case ChannelMsgKind::SaveReq:
        if (fields.size() != 5u || !readUintField("seq", out.seq) || !readTstrField("name", out.name)
            || !readTstrField("title", out.title) || !readFiltersField(out.filters)) {
            return false;
        }
        return validateSuggestedFileName(out.name, errOut)
            && validateOneLineText(out.title, kFormAMaxTitleBytes, errOut);
    case ChannelMsgKind::SaveOk:
        if (fields.size() != 5u || !readUintField("id", out.id) || !readUintField("seq", out.seq)
            || !readTstrField("name", out.name) || !readUintField("max_bytes", out.maxBytes)) {
            return false;
        }
        if (out.maxBytes == 0u || out.maxBytes > kFormAMaxSaveBytes) {
            setErr(errOut, "save_ok.max_bytes out of range");
            return false;
        }
        return validateSuggestedFileName(out.name, errOut);
    case ChannelMsgKind::SaveDone:
        if (fields.size() != 4u || !readUintField("id", out.id) || !readUintField("seq", out.seq)
            || !readUintField("bytes", out.bytes)) {
            return false;
        }
        if (out.bytes > kFormAMaxSaveBytes) {
            setErr(errOut, "save_done.bytes exceeds maximum save bound");
            return false;
        }
        return true;
    case ChannelMsgKind::SaveCommitOk:
        return fields.size() == 3u && readUintField("id", out.id) && readUintField("seq", out.seq);
    case ChannelMsgKind::SaveCommitErr:
        if (fields.size() != 5u || !readUintField("id", out.id) || !readUintField("seq", out.seq)
            || !readTstrField("code", out.code) || !readTstrField("message", out.message)) {
            return false;
        }
        if (!isValidErrorCode(out.code)) {
            setErr(errOut, "invalid save_commit_err code");
            return false;
        }
        return validateOneLineText(out.message, kFormAMaxMessageBytes, errOut);
    case ChannelMsgKind::Withdraw:
    case ChannelMsgKind::WithdrawAck:
        return fields.size() == 1u;
    }
    return false;
}

RecvStatus ChannelStreamReader::readNext(int fd, ChannelMessage& out, std::string* errOut)
{
    out = ChannelMessage{};
#if defined(_WIN32)
    (void)fd;
    (void)role_;
    setErr(errOut, "Form A Unix socket channel is not supported on Windows");
    return RecvStatus::Error;
#else
    if (fd < 0) {
        setErr(errOut, "invalid channel descriptor");
        return RecvStatus::Error;
    }

    while (true) {
        std::uint8_t* dst = nullptr;
        std::size_t want = 0;
        const bool isFrameStart = (phase_ == Phase::Header && hdrHave_ == 0u);
        if (phase_ == Phase::Header) {
            dst = hdr_ + hdrHave_;
            want = 4u - hdrHave_;
        } else {
            dst = body_.data() + bodyHave_;
            want = body_.size() - bodyHave_;
        }

        struct iovec iov{};
        iov.iov_base = dst;
        iov.iov_len = want;

        // Room for up to 16 fds so we can detect and close multi-fd SCM_RIGHTS attacks [Q3-C2].
        alignas(struct cmsghdr) char cmsgBuf[CMSG_SPACE(sizeof(int) * 16u)];
        std::memset(cmsgBuf, 0, sizeof(cmsgBuf));

        struct msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cmsgBuf;
        mh.msg_controllen = sizeof(cmsgBuf);

        int flags = 0;
#ifdef MSG_CMSG_CLOEXEC
        flags |= MSG_CMSG_CLOEXEC;
#endif
        ssize_t n = 0;
        do {
            n = ::recvmsg(fd, &mh, flags);
        } while (n < 0 && errno == EINTR);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return RecvStatus::Again;
            }
            pendingFd_.reset();
            setErr(errOut, std::string("recvmsg failed: ") + std::strerror(errno));
            return RecvStatus::Error;
        }

        // Extract ALL descriptors across ALL cmsghdr entries immediately so nothing can ever leak [Q3-C2].
        std::vector<int> fds;
        for (struct cmsghdr* cm = CMSG_FIRSTHDR(&mh); cm != nullptr; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS && cm->cmsg_len >= CMSG_LEN(0)) {
                const std::size_t dataLen = cm->cmsg_len - CMSG_LEN(0);
                const std::size_t count = dataLen / sizeof(int);
                const unsigned char* base = CMSG_DATA(cm);
                for (std::size_t i = 0; i < count; ++i) {
                    int rfd = -1;
                    std::memcpy(&rfd, base + i * sizeof(int), sizeof(int));
                    if (rfd >= 0) {
#ifndef MSG_CMSG_CLOEXEC
                        const int f = ::fcntl(rfd, F_GETFD, 0);
                        if (f >= 0) (void)::fcntl(rfd, F_SETFD, f | FD_CLOEXEC);
#endif
                        fds.push_back(rfd);
                    }
                }
            }
        }

        if ((mh.msg_flags & MSG_CTRUNC) != 0) {
            closeAll(fds);
            pendingFd_.reset();
            setErr(errOut, "recvmsg MSG_CTRUNC control truncation");
            return RecvStatus::Error;
        }

        // [PRESENTATION-PROFILE.md §4 l.144, Q3-C2] Embedder NEVER accepts any fd from a view!
        if (role_ == ChannelRole::Embedder && !fds.empty()) {
            closeAll(fds);
            pendingFd_.reset();
            setErr(errOut, "embedder refused unexpected SCM_RIGHTS descriptor(s) from view");
            return RecvStatus::Error;
        }

        if (!fds.empty()) {
            if (!isFrameStart || fds.size() > 1u || pendingFd_.valid()) {
                closeAll(fds);
                pendingFd_.reset();
                setErr(errOut, "invalid SCM_RIGHTS placement or multiple descriptors");
                return RecvStatus::Error;
            }
            pendingFd_.reset(fds[0]);
            fds.clear();
        }

        if (n == 0) {
            pendingFd_.reset();
            if (isFrameStart) {
                return RecvStatus::Eof;
            }
            setErr(errOut, "unexpected EOF mid-frame");
            return RecvStatus::Error;
        }

        if (phase_ == Phase::Header) {
            hdrHave_ += static_cast<std::size_t>(n);
            if (hdrHave_ < 4u) continue;
            const std::uint32_t bodyLen = (static_cast<std::uint32_t>(hdr_[0]) << 24u)
                | (static_cast<std::uint32_t>(hdr_[1]) << 16u) | (static_cast<std::uint32_t>(hdr_[2]) << 8u)
                | static_cast<std::uint32_t>(hdr_[3]);
            if (bodyLen == 0u || bodyLen > kFormAMaxFrameBytes) {
                pendingFd_.reset();
                setErr(errOut, "frame length out of 1..65536 bounds");
                return RecvStatus::Error;
            }
            body_.assign(bodyLen, 0u);
            bodyHave_ = 0;
            phase_ = Phase::Body;
            continue;
        }

        bodyHave_ += static_cast<std::size_t>(n);
        if (bodyHave_ < body_.size()) continue;

        // Complete frame received: reset framing state before validating payload.
        ScopedFd frameFd = std::move(pendingFd_);
        std::vector<std::uint8_t> payload = std::move(body_);
        body_.clear();
        bodyHave_ = 0;
        hdrHave_ = 0;
        phase_ = Phase::Header;

        if (!decodeChannelMessage(payload.data(), payload.size(), out, errOut)) {
            return RecvStatus::Error;
        }

        // Direction check.
        if (role_ == ChannelRole::Embedder && !messageAllowedFromView(out.kind)) {
            setErr(errOut, "embedder received non-view message kind");
            return RecvStatus::Error;
        }
        if (role_ == ChannelRole::View && !messageAllowedFromEmbedder(out.kind)) {
            setErr(errOut, "view received non-embedder message kind");
            return RecvStatus::Error;
        }

        // Exact fd expectation check.
        const bool expectsFd = (role_ == ChannelRole::View) && messageExpectsFd(out.kind);
        if (expectsFd && !frameFd.valid()) {
            setErr(errOut, "expected SCM_RIGHTS descriptor missing on message");
            return RecvStatus::Error;
        }
        if (!expectsFd && frameFd.valid()) {
            setErr(errOut, "unexpected SCM_RIGHTS descriptor on message kind");
            return RecvStatus::Error;
        }
        out.fd = std::move(frameFd);
        return RecvStatus::Message;
    }
#endif
}

bool ChannelStreamWriter::enqueue(const ChannelMessage& msg, ScopedFd attachedFd, std::string* errOut)
{
    if (queue_.size() >= kFormAMaxQueueFrames) {
        setErr(errOut, "outbound channel frame queue full");
        return false;
    }
    std::vector<std::uint8_t> payload;
    if (!encodeChannelMessage(msg, payload, errOut)) return false;

    const std::size_t wireLen = 4u + payload.size();
    if (queuedBytes_ + wireLen > kFormAMaxQueueBytes) {
        setErr(errOut, "outbound channel byte queue full");
        return false;
    }

    PendingFrame pf;
    pf.wire.reserve(wireLen);
    const auto n = static_cast<std::uint32_t>(payload.size());
    pf.wire.push_back(static_cast<std::uint8_t>((n >> 24u) & 0xFFu));
    pf.wire.push_back(static_cast<std::uint8_t>((n >> 16u) & 0xFFu));
    pf.wire.push_back(static_cast<std::uint8_t>((n >> 8u) & 0xFFu));
    pf.wire.push_back(static_cast<std::uint8_t>(n & 0xFFu));
    pf.wire.insert(pf.wire.end(), payload.begin(), payload.end());
    pf.fd = std::move(attachedFd);

    queuedBytes_ += wireLen;
    queue_.push_back(std::move(pf));
    return true;
}

FlushStatus ChannelStreamWriter::flush(int fd, std::string* errOut)
{
#if defined(_WIN32)
    (void)fd;
    clear();
    setErr(errOut, "Form A Unix socket channel is not supported on Windows");
    return FlushStatus::Error;
#else
    if (fd < 0) {
        setErr(errOut, "invalid channel descriptor");
        return FlushStatus::Error;
    }
    int sendFlags = 0;
#ifdef MSG_NOSIGNAL
    sendFlags |= MSG_NOSIGNAL;
#endif
    while (!queue_.empty()) {
        PendingFrame& pf = queue_.front();
        struct iovec iov{};
        iov.iov_base = pf.wire.data() + pf.sent;
        iov.iov_len = pf.wire.size() - pf.sent;

        struct msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;

        alignas(struct cmsghdr) char cmsgBuf[CMSG_SPACE(sizeof(int))];
        if (pf.fd.valid() && !pf.fdSent) {
            // [Q3-C2] Attach SCM_RIGHTS strictly at byte offset 0 of this frame!
            std::memset(cmsgBuf, 0, sizeof(cmsgBuf));
            mh.msg_control = cmsgBuf;
            mh.msg_controllen = sizeof(cmsgBuf);
            struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            const int rawFd = pf.fd.get();
            std::memcpy(CMSG_DATA(cm), &rawFd, sizeof(int));
        }

        ssize_t n = 0;
        do {
            n = ::sendmsg(fd, &mh, sendFlags);
        } while (n < 0 && errno == EINTR);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return FlushStatus::Again;
            }
            setErr(errOut, std::string("sendmsg failed: ") + std::strerror(errno));
            clear();
            return FlushStatus::Error;
        }
        if (n == 0) {
            setErr(errOut, "sendmsg wrote 0 bytes");
            clear();
            return FlushStatus::Error;
        }

        if (pf.fd.valid() && !pf.fdSent) {
            pf.fdSent = true;
            pf.fd.reset();  // Close sender's copy immediately once kernel accepted SCM_RIGHTS!
        }
        pf.sent += static_cast<std::size_t>(n);
        if (pf.sent >= pf.wire.size()) {
            queuedBytes_ -= pf.wire.size();
            queue_.pop_front();
        }
    }
    return FlushStatus::Done;
#endif
}

void ChannelStreamWriter::clear() noexcept
{
    queue_.clear();
    queuedBytes_ = 0;
}

}  // namespace lcn::qt_host
