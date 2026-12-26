// tst_qt_host_e2e.cpp: live process E2E tests for `lcn-qt-view-host` and `lcn-qt-host`:
//   1. CLI flag injection refusal (`-platformpluginpath`, `-plugin`, unknown flags) [Q2-C3];
//   2. `host-qml-no-debug`: `-qmljsdebugger=port:18999,block` with a real carrier socketpair
//      prints `Ignoring "-qmljsdebugger=` and exits cleanly without hanging [Q2-C3];
//   3. Early carrier-close exit race check (`QTimer::singleShot(0, ...)` prevents app.exec() hang)
//      on BOTH `lcn-qt-view-host` and `lcn-qt-host` [Q2-C3];
//   4. Malformed `trusted-native.list` beside a copied host binary refuses startup with exit 70;
//   5. `before_load` `lcn_sc_check` verification: emitted view stub passes, unlisted native dylib
//      is refused [NC2].

#include <lcn/stubcheck.h>
#include <lcn/viewstub.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <signal.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_qt_host_e2e.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

struct RunResult {
    int exitCode = -1;
    bool timedOut = false;
    std::string stderrText;
};

// Spawns `exe` with `args`. If `withCarrierFd` is true, passes a connected AF_UNIX SOCK_STREAM
// socketpair on fd 3. If `closeCarrierAfterMs == 0`, closes the parent end immediately; otherwise
// keeps it open until `closeTrigger` appears on stderr or `closeCarrierAfterMs` elapses, then
// closes it so `lcn_member_run` observes EOF after Qt has initialized [Q2-C3].
RunResult runHostProcess(const std::string& exe, const std::vector<std::string>& args, bool withCarrierFd,
    int timeoutSec = 10, int closeCarrierAfterMs = 0, const char* closeTrigger = nullptr)
{
    RunResult res;
    int errPipe[2] = {-1, -1};
    if (::pipe(errPipe) != 0) return res;

    int carrier[2] = {-1, -1};
    if (withCarrierFd) {
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, carrier) != 0) {
            ::close(errPipe[0]);
            ::close(errPipe[1]);
            return res;
        }
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        if (withCarrierFd) {
            ::close(carrier[0]);
            ::close(carrier[1]);
        }
        return res;
    }

    if (pid == 0) {
        ::unsetenv("QT_FORCE_STDERR_LOGGING");  // the host sends Qt's messages here by itself
        ::close(errPipe[0]);
        ::dup2(errPipe[1], STDERR_FILENO);
        ::close(errPipe[1]);
        if (withCarrierFd) {
            ::close(carrier[0]);
            if (carrier[1] != 3) {
                ::dup2(carrier[1], 3);
                ::close(carrier[1]);
            }
      // Clear FD_CLOEXEC on fd 3 so the child inherits the carrier socket.
            const int fl = ::fcntl(3, F_GETFD);
            if (fl >= 0) ::fcntl(3, F_SETFD, fl & ~FD_CLOEXEC);
        }

        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const std::string& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(exe.c_str(), argv.data());
        _exit(127);
    }

    ::close(errPipe[1]);
    bool carrierOpen = false;
    if (withCarrierFd) {
        ::close(carrier[1]);
        if (closeCarrierAfterMs <= 0) {
            ::close(carrier[0]);
        } else {
            carrierOpen = true;
        }
    }

  // Non-blocking read of stderr while waiting with bounded timeout.
    const int fl = ::fcntl(errPipe[0], F_GETFL);
    if (fl >= 0) ::fcntl(errPipe[0], F_SETFL, fl | O_NONBLOCK);

    const int maxIters = timeoutSec * 50;  // 20 ms steps
    int status = 0;
    bool exited = false;
    for (int i = 0; i < maxIters; ++i) {
        char buf[1024];
        for (;;) {
            const ssize_t n = ::read(errPipe[0], buf, sizeof(buf));
            if (n > 0) {
                res.stderrText.append(buf, static_cast<std::size_t>(n));
            } else {
                break;
            }
        }
        if (carrierOpen) {
            const bool triggered = (closeTrigger != nullptr && res.stderrText.find(closeTrigger) != std::string::npos);
            if (triggered || (i * 20 >= closeCarrierAfterMs)) {
                ::close(carrier[0]);
                carrierOpen = false;
            }
        }
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            exited = true;
            break;
        }
        ::usleep(20000);
    }

    if (carrierOpen) {
        ::close(carrier[0]);
        carrierOpen = false;
    }

    if (!exited) {
        res.timedOut = true;
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }

  // Drain any remaining stderr bytes.
    for (;;) {
        char buf[1024];
        const ssize_t n = ::read(errPipe[0], buf, sizeof(buf));
        if (n > 0) {
            res.stderrText.append(buf, static_cast<std::size_t>(n));
        } else {
            break;
        }
    }
    ::close(errPipe[0]);

    if (exited && WIFEXITED(status)) {
        res.exitCode = WEXITSTATUS(status);
    }
    return res;
}

}  // namespace

int main()
{
    const std::string parentFlag = "--parent=" + std::to_string(::getpid());

  // 1. CLI flag injection refusal on BOTH lcn-qt-view-host and lcn-qt-host [Q2-C3].
    for (const std::string& exe : {std::string(LCN_VIEW_HOST_BIN), std::string(LCN_QT_HOST_BIN)}) {
        {
            const auto r = runHostProcess(exe, {"-platformpluginpath", "/tmp/evil", parentFlag}, false);
            CHECK(!r.timedOut);
            CHECK(r.exitCode == 2);
            CHECK(r.stderrText.find("unknown argument") != std::string::npos);
        }
        {
            const auto r = runHostProcess(exe, {"-plugin", "evil", parentFlag}, false);
            CHECK(!r.timedOut);
            CHECK(r.exitCode == 2);
        }
        // [W0A-R2, G1153] `--embedder-name=` on argv MUST be refused fail-closed with exit 2.
        {
            const auto r = runHostProcess(exe, {"--embedder-name=Spoofed", parentFlag}, false);
            CHECK(!r.timedOut);
            CHECK(r.exitCode == 2);
            CHECK(r.stderrText.find("unknown argument") != std::string::npos);
        }
        // [P6-C1] Windows handle CLI flags MUST remain strictly rejected on POSIX with exit 2.
        for (const char* winFlag :
            {"--parent-handle=4", "--carrier=5", "--lock=6", "--listener=7", "--system=8"}) {
            const auto r = runHostProcess(exe, {winFlag, parentFlag}, false);
            CHECK(!r.timedOut);
            CHECK(r.exitCode == 2);
            CHECK(r.stderrText.find("unknown argument") != std::string::npos);
        }
    }

  // 2. `host-qml-no-debug` + early carrier-close exit (no app.exec() hang!) on BOTH hosts [Q2-C3].
    for (const std::string& exe : {std::string(LCN_VIEW_HOST_BIN), std::string(LCN_QT_HOST_BIN)}) {
        const auto r = runHostProcess(exe, {parentFlag, "-qmljsdebugger=port:18999,block"}, true,
            /*timeoutSec=*/15, /*closeCarrierAfterMs=*/2000, "Ignoring \"-qmljsdebugger=");
        CHECK(!r.timedOut);
        CHECK(r.stderrText.find("Ignoring \"-qmljsdebugger=port:18999,block\"") != std::string::npos);
        if (r.timedOut || r.stderrText.find("Ignoring \"-qmljsdebugger=port:18999,block\"") == std::string::npos) {
            std::fprintf(stderr, "exe=%s exit=%d timedOut=%d stderr:\n%s\n", exe.c_str(), r.exitCode, int(r.timedOut),
                r.stderrText.c_str());
        }
    }

  // 3. Malformed `trusted-native.list` beside a copied `lcn-qt-host` MUST stop startup with exit 70,
  //    while `lcn-qt-view-host` ignores `trusted-native.list` altogether (`trustedList = nullptr`
  //    defense-in-depth when both hosts share `<prefix>/bin/`) [B1 §0.3 #3].
    {
        char tmpl[] = "/tmp/lcn_e2e_badlist_XXXXXX";
        char* rawTmp = ::mkdtemp(tmpl);
        CHECK(rawTmp != nullptr);
        if (rawTmp) {
            const fs::path tmpRoot = fs::canonical(rawTmp);
            const fs::path binDir = tmpRoot / "bin";
            const fs::path libexecDir = tmpRoot / "libexec/lcn-qt-host";
            fs::create_directories(binDir);
            fs::create_directories(libexecDir);
            const fs::path copiedHost = binDir / "lcn-qt-host";
            const fs::path copiedViewHost = binDir / "lcn-qt-view-host";
            fs::copy_file(LCN_QT_HOST_BIN, copiedHost, fs::copy_options::overwrite_existing);
            fs::copy_file(LCN_VIEW_HOST_BIN, copiedViewHost, fs::copy_options::overwrite_existing);
            ::chmod(copiedHost.c_str(), 0755);
            ::chmod(copiedViewHost.c_str(), 0755);
            fs::copy_file(LCN_ADAPTER_SHIM_BIN,
                libexecDir / fs::path(LCN_ADAPTER_SHIM_BIN).filename(), fs::copy_options::overwrite_existing);
      // Place malformed trusted-native.list beside both binaries (missing LF, bad syntax).
            {
                std::ofstream os(binDir / "trusted-native.list", std::ios::binary | std::ios::trunc);
                os << "NOT_A_VALID_LINE";
            }
            // (a) `lcn-qt-host` MUST refuse malformed trusted-native.list with exit 70.
            {
                const auto r = runHostProcess(copiedHost.string(), {parentFlag}, true, 10, 2000);
                CHECK(!r.timedOut);
                CHECK(r.exitCode == 70);
                CHECK(r.stderrText.find("trusted-native list error") != std::string::npos);
            }
            // (b) `lcn-qt-view-host` MUST ignore trusted-native.list completely, honor beside-program
            //     `embedder-name.txt` (`G1153`, `W0A-R2`), and reach Qt startup cleanly!
            {
                std::ofstream os(binDir / "embedder-name.txt", std::ios::binary | std::ios::trunc);
                os << "Custom Shell\n";
            }
            {
                const auto r = runHostProcess(copiedViewHost.string(), {parentFlag, "-qmljsdebugger=port:18998,block"},
                    true, 15, 2000, "Ignoring \"-qmljsdebugger=");
                CHECK(!r.timedOut);
                CHECK(r.stderrText.find("trusted-native list error") == std::string::npos);
                CHECK(r.stderrText.find("Ignoring \"-qmljsdebugger=port:18998,block\"") != std::string::npos);
            }

            std::error_code ec;
            fs::remove_all(tmpRoot, ec);
        }
    }

  // 4. `before_load` `lcn_sc_check` verification: valid view stub accepted, unlisted native dylib
  //    rejected [NC2].
    {
        uint8_t stubDigest[32];
        char err[256] = "";
        const lcn_vs_platform plat = lcn_vs_host_platform();
        CHECK(lcn_vs_digest("wallet_view", LCN_VS_FORMAT_1, plat, stubDigest, err, sizeof(err)) == 0);

        lcn_sc_kind kind = LCN_SC_TRUSTED_NATIVE;
        char reason[256] = "";
        CHECK(lcn_sc_check(nullptr, "wallet_view", LCN_SC_HASH_SUITE, stubDigest, 32, &kind, reason, sizeof(reason))
            == 0);
        CHECK(kind == LCN_SC_STUB);

        uint8_t wrongDigest[32];
        std::memset(wrongDigest, 0xAB, sizeof(wrongDigest));
        CHECK(lcn_sc_check(nullptr, "wallet_view", LCN_SC_HASH_SUITE, wrongDigest, 32, &kind, reason, sizeof(reason))
            != 0);
        CHECK(std::strstr(reason, "not on the trusted-native list") != nullptr);
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_qt_host_e2e: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_qt_host_e2e: all checks passed\n");
    return 0;
}
