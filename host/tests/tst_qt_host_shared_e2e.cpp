// tst_qt_host_shared_e2e.cpp: live process E2E tests for `lcn-qt-host --group` and
// `lcn-qt-view-host --group` refusal [G1220, G1222, NC-Q4-7]:
//   1. `lcn-qt-view-host --group` refuses with exit 2;
//   2. `lcn-qt-host --group --sandbox` refuses with exit 2;
//   3. `lcn-qt-host --group` with `-qmljsdebugger=port:18997,block` prints `Ignoring` and exits
//      cleanly on fd 3 EOF without hanging;
//   4. `lcn-qt-host --group` with malformed `embedder-module` beside binary exits 70;
//   5. `lcn-qt-host --group` with dangling symlink or FIFO `embedder-module` exits 70 without hang;
//   6. `lcn-qt-host --group` with valid `embedder-module` reaches Qt startup cleanly.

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
        std::fprintf(stderr, "FAIL [tst_qt_host_shared_e2e.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

struct RunResult {
    int exitCode = -1;
    bool timedOut = false;
    std::string stderrText;
};

RunResult runHostProcess(const std::string& exe, const std::vector<std::string>& args, bool withGroupFds,
    int timeoutSec = 10, int closeCarrierAfterMs = 0, const char* closeTrigger = nullptr)
{
    RunResult res;
    int errPipe[2] = {-1, -1};
    if (::pipe(errPipe) != 0) return res;

    int carrier[2] = {-1, -1};
    int lockFd = -1;
    char lockPath[] = "/tmp/lcn_shared_lock_XXXXXX";
    if (withGroupFds) {
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, carrier) != 0) {
            ::close(errPipe[0]);
            ::close(errPipe[1]);
            return res;
        }
        lockFd = ::mkstemp(lockPath);
        if (lockFd < 0) {
            ::close(carrier[0]);
            ::close(carrier[1]);
            ::close(errPipe[0]);
            ::close(errPipe[1]);
            return res;
        }
        ::unlink(lockPath);
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        if (withGroupFds) {
            ::close(carrier[0]);
            ::close(carrier[1]);
            ::close(lockFd);
        }
        return res;
    }

    if (pid == 0) {
        ::unsetenv("QT_FORCE_STDERR_LOGGING");  // the host sends Qt's messages here by itself
        ::close(errPipe[0]);
        ::dup2(errPipe[1], STDERR_FILENO);
        ::close(errPipe[1]);
        if (withGroupFds) {
            ::close(carrier[0]);
            if (carrier[1] != 3) {
                ::dup2(carrier[1], 3);
                ::close(carrier[1]);
            }
            if (lockFd != 5) {
                ::dup2(lockFd, 5);
                ::close(lockFd);
            }
            for (int fd : {3, 5}) {
                const int fl = ::fcntl(fd, F_GETFD);
                if (fl >= 0) ::fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC);
            }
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
    if (withGroupFds) {
        ::close(carrier[1]);
        ::close(lockFd);
        if (closeCarrierAfterMs <= 0) {
            ::close(carrier[0]);
        } else {
            carrierOpen = true;
        }
    }

    const int fl = ::fcntl(errPipe[0], F_GETFL);
    if (fl >= 0) ::fcntl(errPipe[0], F_SETFL, fl | O_NONBLOCK);

    const int maxIters = timeoutSec * 50;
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

    // 1. `lcn-qt-view-host --group` MUST refuse with exit 2 [G1220, NC-Q4-7].
    {
        const auto r = runHostProcess(LCN_VIEW_HOST_BIN, {"--group", parentFlag}, true, 10, 0);
        CHECK(!r.timedOut);
        CHECK(r.exitCode == 2);
        CHECK(r.stderrText.find("--group is not supported") != std::string::npos);
    }

    // 2. `lcn-qt-host --group --sandbox` MUST refuse with exit 2 [G1220].
    {
        const auto r = runHostProcess(LCN_QT_HOST_BIN, {"--group", "--sandbox", parentFlag}, true, 10, 0);
        CHECK(!r.timedOut);
        CHECK(r.exitCode == 2);
        CHECK(r.stderrText.find("--group cannot be combined with --sandbox") != std::string::npos);
    }

    // 3. `lcn-qt-host --group` with `-qmljsdebugger=...,block` prints `Ignoring` and exits
    //    cleanly on fd 3 EOF without hanging [G1220, Q2-C3].
    {
        const auto r = runHostProcess(LCN_QT_HOST_BIN, {"--group", parentFlag, "-qmljsdebugger=port:18997,block"},
            true, /*timeoutSec=*/15, /*closeCarrierAfterMs=*/2000, "Ignoring \"-qmljsdebugger=");
        CHECK(!r.timedOut);
        CHECK(r.stderrText.find("Ignoring \"-qmljsdebugger=port:18997,block\"") != std::string::npos);
    }

    // 4-6. `embedder-module` beside copied `lcn-qt-host`: malformed, dangling symlink, FIFO (all
    //      exit 70 without hanging), and valid (reaches Qt startup cleanly) [G1222].
    {
        char tmpl[] = "/tmp/lcn_shared_e2e_XXXXXX";
        char* rawTmp = ::mkdtemp(tmpl);
        CHECK(rawTmp != nullptr);
        if (rawTmp != nullptr) {
            const fs::path tmpRoot = fs::canonical(rawTmp);
            const fs::path binDir = tmpRoot / "bin";
            const fs::path libexecDir = tmpRoot / "libexec/lcn-qt-host";
            fs::create_directories(binDir);
            fs::create_directories(libexecDir);
            const fs::path copiedHost = binDir / "lcn-qt-host";
            fs::copy_file(LCN_QT_HOST_BIN, copiedHost, fs::copy_options::overwrite_existing);
            ::chmod(copiedHost.c_str(), 0755);
            fs::copy_file(LCN_ADAPTER_SHIM_BIN, libexecDir / fs::path(LCN_ADAPTER_SHIM_BIN).filename(),
                fs::copy_options::overwrite_existing);

            const fs::path emPath = binDir / "embedder-module";

            // (a) Malformed embedder-module -> exit 70
            {
                std::ofstream os(emPath, std::ios::binary | std::ios::trunc);
                os << "NotAValidName";
            }
            {
                const auto r = runHostProcess(copiedHost.string(), {"--group", parentFlag}, true, 10, 2000);
                CHECK(!r.timedOut);
                CHECK(r.exitCode == 70);
                CHECK(r.stderrText.find("embedder-module error") != std::string::npos);
            }

            // (b) Dangling symlink embedder-module -> exit 70
            fs::remove(emPath);
            fs::create_symlink(tmpRoot / "nonexistent_target", emPath);
            {
                const auto r = runHostProcess(copiedHost.string(), {"--group", parentFlag}, true, 10, 2000);
                CHECK(!r.timedOut);
                CHECK(r.exitCode == 70);
                CHECK(r.stderrText.find("embedder-module error") != std::string::npos);
            }

            // (c) FIFO embedder-module -> exit 70 immediately (non-blocking open!)
            fs::remove(emPath);
            CHECK(::mkfifo(emPath.c_str(), 0600) == 0);
            {
                const auto r = runHostProcess(copiedHost.string(), {"--group", parentFlag}, true, 10, 2000);
                CHECK(!r.timedOut);
                CHECK(r.exitCode == 70);
                CHECK(r.stderrText.find("embedder-module error") != std::string::npos);
            }

            // (d) Valid embedder-module -> passes startup and reaches Qt!
            fs::remove(emPath);
            {
                std::ofstream os(emPath, std::ios::binary | std::ios::trunc);
                os << "# Publisher embedder\nshell_ui\n";
            }
            {
                const auto r = runHostProcess(copiedHost.string(),
                    {"--group", parentFlag, "-qmljsdebugger=port:18996,block"}, true, 15, 2000,
                    "Ignoring \"-qmljsdebugger=");
                CHECK(!r.timedOut);
                CHECK(r.stderrText.find("embedder-module error") == std::string::npos);
                CHECK(r.stderrText.find("Ignoring \"-qmljsdebugger=port:18996,block\"") != std::string::npos);
            }

            std::error_code ec;
            fs::remove_all(tmpRoot, ec);
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_qt_host_shared_e2e: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_qt_host_shared_e2e: all checks passed\n");
    return 0;
}
