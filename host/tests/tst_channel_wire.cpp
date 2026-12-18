// tst_channel_wire.cpp: pure C++17 unit tests for Form A control channel wire codec, RFC 8949
// §4.2.1 wire key ordering, exact-slice SOCK_STREAM framing, and multi-fd SCM_RIGHTS close-all
// [docs/FORM-A-CHANNEL.md; G1186; Q3-C2; Q3-C7].

#include "ChannelWire.hpp"
#include "CborMin.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace lcn::qt_host;

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #expr << "\n";                      \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (false)

namespace {

int countOpenFds()
{
#if defined(__linux__)
    const char* dirPath = "/proc/self/fd";
#else
    const char* dirPath = "/dev/fd";
#endif
    DIR* d = ::opendir(dirPath);
    CHECK(d != nullptr);
    int count = 0;
    while (struct dirent* ent = ::readdir(d)) {
        if (ent->d_name[0] == '.') continue;
        ++count;
    }
    ::closedir(d);
    return count;
}

void roundTrip(const ChannelMessage& in, ChannelMessage& out)
{
    std::vector<std::uint8_t> bytes;
    std::string err;
    const bool encOk = encodeChannelMessage(in, bytes, &err);
    if (!encOk) {
        std::cerr << "encode failed: " << err << "\n";
        CHECK(false);
    }
    CHECK(!bytes.empty() && bytes.size() <= kFormAMaxFrameBytes);
    const bool decOk = decodeChannelMessage(bytes.data(), bytes.size(), out, &err);
    if (!decOk) {
        std::cerr << "decode failed: " << err << "\n";
        CHECK(false);
    }
    CHECK(out.kind == in.kind);
}

void testAllMessageRoundTrips()
{
    // 1. hello
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Hello;
        m.versions = {1, 2};
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.versions == m.versions);
    }
    // 2. welcome
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Welcome;
        m.version = 1;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.version == 1);
    }
    // 3. refused
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Refused;
        m.reason = "no common protocol version";
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.reason == m.reason);
    }
    // 4. active
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Active;
        m.active = true;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.active == true);
    }
    // 5. density
    {
        for (const char* d : {"", "compact", "comfortable", "touch"}) {
            ChannelMessage m;
            m.kind = ChannelMsgKind::Density;
            m.density = d;
            ChannelMessage out;
            roundTrip(m, out);
            CHECK(out.density == d);
        }
    }
    // 6. ping / 7. pong
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Ping;
        m.seq = 42;
        m.nonce = 0xDEADBEEFCAFEBABEULL;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 42 && out.nonce == 0xDEADBEEFCAFEBABEULL);

        m.kind = ChannelMsgKind::Pong;
        roundTrip(m, out);
        CHECK(out.seq == 42 && out.nonce == 0xDEADBEEFCAFEBABEULL);
    }
    // 8. pick_req
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::PickReq;
        m.seq = 7;
        m.title = "Select document";
        m.filters = {FileFilter{"Text", {"*.txt", "*.md"}}};
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 7 && out.title == "Select document" && out.filters.size() == 1
            && out.filters[0].patterns.size() == 2);
    }
    // 9. pick_ok
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::PickOk;
        m.seq = 7;
        m.id = 99;
        m.name = "notes.txt";
        m.size = 123456;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 7 && out.id == 99 && out.name == "notes.txt" && out.size == 123456);
    }
    // 10. pick_err
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::PickErr;
        m.seq = 7;
        m.code = "not-active";
        m.message = "view is not active";
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 7 && out.code == "not-active" && out.message == "view is not active");
    }
    // 11. pick_close
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::PickClose;
        m.id = 99;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.id == 99);
    }
    // 12. save_req
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveReq;
        m.seq = 10;
        m.title = "Save report";
        m.name = "report.pdf";
        m.filters = {FileFilter{"PDF", {"*.pdf"}}};
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 10 && out.title == "Save report" && out.name == "report.pdf");
    }
    // 13. save_ok
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveOk;
        m.seq = 10;
        m.id = 55;
        m.name = "report.pdf";
        m.maxBytes = kFormAMaxSaveBytes;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 10 && out.id == 55 && out.name == "report.pdf" && out.maxBytes == kFormAMaxSaveBytes);
    }
    // 14. save_err
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveErr;
        m.seq = 10;
        m.code = "cancelled";
        m.message = "user cancelled";
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 10 && out.code == "cancelled" && out.message == "user cancelled");
    }
    // 15. save_done
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveDone;
        m.seq = 11;
        m.id = 55;
        m.bytes = 4096;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 11 && out.id == 55 && out.bytes == 4096);
    }
    // 16. save_failed
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveFailed;
        m.id = 55;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.id == 55);
    }
    // 17. save_commit_ok
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveCommitOk;
        m.seq = 11;
        m.id = 55;
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 11 && out.id == 55);
    }
    // 18. save_commit_err
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::SaveCommitErr;
        m.seq = 11;
        m.id = 55;
        m.code = "size-mismatch";
        m.message = "extra bytes";
        ChannelMessage out;
        roundTrip(m, out);
        CHECK(out.seq == 11 && out.id == 55 && out.code == "size-mismatch" && out.message == "extra bytes");
    }
    // 19. withdraw / 20. withdraw_ack
    {
        ChannelMessage m;
        m.kind = ChannelMsgKind::Withdraw;
        ChannelMessage out;
        roundTrip(m, out);
        m.kind = ChannelMsgKind::WithdrawAck;
        roundTrip(m, out);
    }
}

void testValidationAndWireOrder()
{
    // RFC 8949 §4.2.1 length-first key order: "seq" (3) must precede "kind" (4).
    auto cborKeyLess = [](std::string_view a, std::string_view b) {
        std::vector<std::uint8_t> ea{static_cast<std::uint8_t>(0x60u | a.size())};
        ea.insert(ea.end(), a.begin(), a.end());
        std::vector<std::uint8_t> eb{static_cast<std::uint8_t>(0x60u | b.size())};
        eb.insert(eb.end(), b.begin(), b.end());
        return wireKeyStrictlyLess(ea.data(), ea.size(), eb.data(), eb.size());
    };
    CHECK(cborKeyLess("id", "seq"));
    CHECK(cborKeyLess("seq", "kind"));
    CHECK(cborKeyLess("code", "kind"));
    CHECK(cborKeyLess("kind", "name"));
    CHECK(cborKeyLess("version", "versions"));
    CHECK(!cborKeyLess("kind", "seq"));

    // Hand-craft a ping map with WRONG key order ("kind" before "seq"): must be rejected!
    // Map(3): "kind":"ping", "seq":1, "nonce":2
    const std::vector<std::uint8_t> badOrder = {
        0xA3,
        0x64, 'k', 'i', 'n', 'd', 0x64, 'p', 'i', 'n', 'g',
        0x63, 's', 'e', 'q', 0x01,
        0x65, 'n', 'o', 'n', 'c', 'e', 0x02,
    };
    ChannelMessage out;
    std::string err;
    CHECK(!decodeChannelMessage(badOrder.data(), badOrder.size(), out, &err));

    // CONSENT-PROMPT.md §2.2 one-line text rejections: C0, DEL, C1, U+2028, bidi RLO U+202E.
    CHECK(!validateOneLineText("hello\nworld", 128));
    CHECK(!validateOneLineText("hello\rworld", 128));
    CHECK(!validateOneLineText(std::string("a\0b", 3), 128));
    CHECK(!validateOneLineText("del\x7F", 128));
    CHECK(!validateOneLineText("c1\xC2\x85x", 128));           // U+0085 NEL
    CHECK(!validateOneLineText("ls\xE2\x80\xA8x", 128));       // U+2028
    CHECK(!validateOneLineText("bidi\xE2\x80\xAEx", 128));     // U+202E RLO
    CHECK(!validateOneLineText("lri\xE2\x81\xA6x", 128));      // U+2066 LRI
    CHECK(validateOneLineText("Open file — café 日本語", 128));

    // Suggested filename rules.
    CHECK(validateSuggestedFileName("report.txt"));
    CHECK(!validateSuggestedFileName(""));
    CHECK(!validateSuggestedFileName("."));
    CHECK(!validateSuggestedFileName(".."));
    CHECK(!validateSuggestedFileName("a/b.txt"));
    CHECK(!validateSuggestedFileName("a\\b.txt"));
    CHECK(!validateSuggestedFileName(std::string(256, 'a')));

    // Filter pattern rules: ^\*\.[A-Za-z0-9]{1,16}$
    CHECK(validateFileFilterPattern("*.txt"));
    CHECK(validateFileFilterPattern("*.tar2"));
    CHECK(!validateFileFilterPattern("*.*"));
    CHECK(!validateFileFilterPattern("*"));
    CHECK(!validateFileFilterPattern("*.txt;rm"));
    CHECK(!validateFileFilterPattern("*.12345678901234567"));
    CHECK(!validateFileFilterPattern("foo.txt"));

    // Invalid density and error code.
    CHECK(!isValidDensity("huge"));
    CHECK(!isValidErrorCode("bogus"));
}

void sendRawFrameWithFds(int sockFd, const std::vector<std::uint8_t>& frameBytes, const std::vector<int>& fds)
{
    struct iovec iov{};
    iov.iov_base = const_cast<std::uint8_t*>(frameBytes.data());
    iov.iov_len = frameBytes.size();

    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    std::vector<char> cmsgBuf;
    if (!fds.empty()) {
        cmsgBuf.assign(CMSG_SPACE(sizeof(int) * fds.size()), 0);
        msg.msg_control = cmsgBuf.data();
        msg.msg_controllen = static_cast<decltype(msg.msg_controllen)>(cmsgBuf.size());
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        CHECK(cmsg != nullptr);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = static_cast<decltype(cmsg->cmsg_len)>(CMSG_LEN(sizeof(int) * fds.size()));
        std::memcpy(CMSG_DATA(cmsg), fds.data(), sizeof(int) * fds.size());
    }

    const ssize_t n = ::sendmsg(sockFd, &msg, 0);
    CHECK(n == static_cast<ssize_t>(frameBytes.size()));
}

std::vector<std::uint8_t> frameWithHeader(const ChannelMessage& msg)
{
    std::vector<std::uint8_t> body;
    CHECK(encodeChannelMessage(msg, body));
    const auto len = static_cast<std::uint32_t>(body.size());
    std::vector<std::uint8_t> out;
    out.reserve(4 + body.size());
    out.push_back(static_cast<std::uint8_t>((len >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((len >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(len & 0xFFu));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

void testExactSliceAndScmRights()
{
    // 1. Valid fd-bearing welcome followed immediately by active (no fd) on SOCK_STREAM.
    {
        int sv[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        ScopedFd embFd(sv[0]);
        ScopedFd viewFd(sv[1]);
        CHECK(setNonBlockingCloExec(embFd.get()));
        CHECK(setNonBlockingCloExec(viewFd.get()));

        int pfd[2] = {-1, -1};
        CHECK(::pipe(pfd) == 0);
        ScopedFd pipeRd(pfd[0]);
        ScopedFd pipeWr(pfd[1]);
        const char marker[] = "ok!";
        CHECK(::write(pipeWr.get(), marker, 3) == 3);

        ChannelStreamWriter embWriter;
        ChannelMessage welcome;
        welcome.kind = ChannelMsgKind::Welcome;
        welcome.version = 1;
        CHECK(embWriter.enqueue(welcome, std::move(pipeRd)));

        ChannelMessage active;
        active.kind = ChannelMsgKind::Active;
        active.active = true;
        CHECK(embWriter.enqueue(active));

        CHECK(embWriter.flush(embFd.get()) == FlushStatus::Done);

        ChannelStreamReader viewReader(ChannelRole::View);
        ChannelMessage got1;
        std::string err;
        CHECK(viewReader.readNext(viewFd.get(), got1, &err) == RecvStatus::Message);
        CHECK(got1.kind == ChannelMsgKind::Welcome && got1.version == 1 && got1.fd.valid());
        char buf[4] = {};
        CHECK(::read(got1.fd.get(), buf, 3) == 3 && std::memcmp(buf, "ok!", 3) == 0);

        ChannelMessage got2;
        CHECK(viewReader.readNext(viewFd.get(), got2, &err) == RecvStatus::Message);
        CHECK(got2.kind == ChannelMsgKind::Active && got2.active && !got2.fd.valid());
    }

    // 2. [Q3-C2] Multi-fd SCM_RIGHTS DoS (3 fds in ONE cmsg) View -> Embedder AND Embedder -> View:
    //    must reject with RecvStatus::Error and close ALL 3 fds (zero open fd growth!).
    for (ChannelRole role : {ChannelRole::Embedder, ChannelRole::View}) {
        int sv[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        ScopedFd sender(sv[0]);
        ScopedFd receiver(sv[1]);
        CHECK(setNonBlockingCloExec(receiver.get()));

        int p1[2] = {-1, -1}, p2[2] = {-1, -1}, p3[2] = {-1, -1};
        CHECK(::pipe(p1) == 0 && ::pipe(p2) == 0 && ::pipe(p3) == 0);
        ScopedFd r1(p1[0]), w1(p1[1]), r2(p2[0]), w2(p2[1]), r3(p3[0]), w3(p3[1]);

        const int fdsBefore = countOpenFds();

        ChannelMessage msg;
        msg.kind = (role == ChannelRole::Embedder) ? ChannelMsgKind::Hello : ChannelMsgKind::Welcome;
        if (role == ChannelRole::Embedder) msg.versions = {1};
        else msg.version = 1;
        const std::vector<std::uint8_t> wire = frameWithHeader(msg);
        sendRawFrameWithFds(sender.get(), wire, {r1.get(), r2.get(), r3.get()});

        ChannelStreamReader reader(role);
        ChannelMessage out;
        std::string err;
        const RecvStatus st = reader.readNext(receiver.get(), out, &err);
        CHECK(st == RecvStatus::Error);
        CHECK(!out.fd.valid());

        const int fdsAfter = countOpenFds();
        if (fdsAfter != fdsBefore) {
            std::cerr << "FD LEAK on 3-fd SCM_RIGHTS! before=" << fdsBefore << " after=" << fdsAfter << "\n";
            CHECK(false);
        }
    }

    // 3. [Q3-C2] Single fd sent from View -> Embedder must be rejected and closed (NC1).
    {
        int sv[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        ScopedFd viewEnd(sv[0]);
        ScopedFd embEnd(sv[1]);
        CHECK(setNonBlockingCloExec(embEnd.get()));

        int p[2] = {-1, -1};
        CHECK(::pipe(p) == 0);
        ScopedFd pr(p[0]), pw(p[1]);
        const int fdsBefore = countOpenFds();

        ChannelMessage hello;
        hello.kind = ChannelMsgKind::Hello;
        hello.versions = {1};
        sendRawFrameWithFds(viewEnd.get(), frameWithHeader(hello), {pr.get()});

        ChannelStreamReader embReader(ChannelRole::Embedder);
        ChannelMessage out;
        std::string err;
        CHECK(embReader.readNext(embEnd.get(), out, &err) == RecvStatus::Error);
        CHECK(countOpenFds() == fdsBefore);
    }

    // 4. [Q3-C2] Mid-frame SCM_RIGHTS (fd attached after byte 0 of header) must be rejected and closed.
    {
        int sv[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        ScopedFd embEnd(sv[0]);
        ScopedFd viewEnd(sv[1]);
        CHECK(setNonBlockingCloExec(viewEnd.get()));

        int p[2] = {-1, -1};
        CHECK(::pipe(p) == 0);
        ScopedFd pr(p[0]), pw(p[1]);
        const int fdsBefore = countOpenFds();

        ChannelMessage welcome;
        welcome.kind = ChannelMsgKind::Welcome;
        welcome.version = 1;
        const std::vector<std::uint8_t> wire = frameWithHeader(welcome);
        // Send first 2 header bytes with NO fd.
        const std::vector<std::uint8_t> part1(wire.begin(), wire.begin() + 2);
        const std::vector<std::uint8_t> part2(wire.begin() + 2, wire.end());
        sendRawFrameWithFds(embEnd.get(), part1, {});

        ChannelStreamReader viewReader(ChannelRole::View);
        ChannelMessage out;
        std::string err;
        CHECK(viewReader.readNext(viewEnd.get(), out, &err) == RecvStatus::Again);

        // Now send remainder with 1 fd (hdrHave == 2 != 0!).
        sendRawFrameWithFds(embEnd.get(), part2, {pr.get()});
        CHECK(viewReader.readNext(viewEnd.get(), out, &err) == RecvStatus::Error);
        CHECK(countOpenFds() == fdsBefore);
    }

    // 5. Frame length 0 and length > 64 KiB rejected.
    for (std::uint32_t badLen : {0u, static_cast<std::uint32_t>(kFormAMaxFrameBytes + 1u)}) {
        int sv[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        ScopedFd s(sv[0]), r(sv[1]);
        CHECK(setNonBlockingCloExec(r.get()));
        std::uint8_t hdr[4] = {
            static_cast<std::uint8_t>((badLen >> 24) & 0xFFu),
            static_cast<std::uint8_t>((badLen >> 16) & 0xFFu),
            static_cast<std::uint8_t>((badLen >> 8) & 0xFFu),
            static_cast<std::uint8_t>(badLen & 0xFFu),
        };
        CHECK(::write(s.get(), hdr, 4) == 4);
        ChannelStreamReader reader(ChannelRole::Embedder);
        ChannelMessage out;
        std::string err;
        CHECK(reader.readNext(r.get(), out, &err) == RecvStatus::Error);
    }
}

}  // namespace

int main()
{
    testAllMessageRoundTrips();
    testValidationAndWireOrder();
    testExactSliceAndScmRights();
    std::cout << "tst_channel_wire: PASS\n";
    return 0;
}
