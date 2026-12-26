// tst_route_keeper.cpp: `RouteKeeper` over a Runtime that is played, on a clock that the test moves.

#include <lcn/route_keeper/RouteKeeper.hpp>

#include "mock_runtime.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using lcn::route_keeper::RouteKeeper;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;
const char* g_test = "";

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            ++g_failures;                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_test, #cond);                          \
        }                                                                                                              \
    } while (0)
#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        const auto a_ = (a);                                                                                           \
        const auto b_ = (b);                                                                                           \
        if (!(a_ == b_)) {                                                                                             \
            ++g_failures;                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d [%s] %s is %s, not %s\n", __FILE__, __LINE__, g_test, #a,                 \
                text(a_).c_str(), text(b_).c_str());                                                                   \
        }                                                                                                              \
    } while (0)

std::string text(const std::string& s) { return "\"" + s + "\""; }
std::string text(int n) { return std::to_string(n); }

struct Kept {
    mock::Runtime runtime;
    std::atomic<int> readings{0};
    ::logos::sdk::LazyServiceThread service;
    std::shared_ptr<::logos::sdk::ReleaseSet> releases = std::make_shared<::logos::sdk::ReleaseSet>();
    ::logos::sdk::RouteSet routes
        = ::logos::sdk::RouteSet::from_raw(&runtime.binding, releases, &service, nullptr);
    std::mutex mu;
    std::string told;  // "opened 1, lost NOT_READY, down NOT_READY, ..."
    std::unique_ptr<RouteKeeper> keeper;
    bool serve = true;  // the user starts on each opening
    bool always = false;

    ~Kept() { close(); }

    void start()
    {
        RouteKeeper::Events ev;
        ev.opened = [this](const RouteKeeper::Opening& o) {
            say("opened " + std::to_string(o.number));
            CHECK(static_cast<bool>(o.route));
            if (serve) keeper_serves(o.number);
        };
        ev.lost = [this](const ::logos::sdk::Failure& f) { say("lost " + name(f.code)); };
        ev.down = [this](const ::logos::sdk::Failure& f) { say("down " + name(f.code)); };
        ::logos::sdk::RouteRequest req;
        req.schema_cbor = {0xA0};
        RouteKeeper::Options opts;
        opts.always = always;
        opts.clock = [this] {
            ++readings;
            return runtime.now.load();
        };
        opts.tick = 1ms;
        const std::lock_guard<std::mutex> lock(made);
        keeper = std::make_unique<RouteKeeper>(routes, std::move(req), std::move(ev), std::move(opts));
    }
    void close()
    {
        if (!keeper) return;
        keeper->close();
        const ::logos::sdk::NonBlockingThreadGuard never_waits;
        routes.close();
        releases->sweep_all();
        service.close();
        keeper.reset();
        CHECK_EQ(runtime.blocking_calls.load(), 0);
    }

    static std::string name(::logos::sdk::ErrorCode c)
    {
        using enum ::logos::sdk::ErrorCode;
        switch (c) {
        case MethodNotFound: return "METHOD_NOT_FOUND";
        case InvalidParams: return "INVALID_PARAMS";
        case NotAuthorised: return "NOT_AUTHORISED";
        case Module: return "MODULE_ERROR";
        case Transport: return "TRANSPORT_ERROR";
        case Timeout: return "TIMEOUT";
        case NotReady: return "NOT_READY";
        default: return "code " + std::to_string(static_cast<int>(c));
        }
    }
    void fail(std::uint64_t number, ::logos::sdk::ErrorCode code)
    {
        keeper->failed(number, ::logos::sdk::Failure(code, "it does not serve"));
    }
    void say(const std::string& what)
    {
        const std::lock_guard<std::mutex> lock(mu);
        told += (told.empty() ? "" : ", ") + what;
    }
    // What was told since the last look.
    std::string heard()
    {
        settle();
        const std::lock_guard<std::mutex> lock(mu);
        return std::exchange(told, {});
    }

    // Everything that follows from what happened until now, at the present time, has happened.
    void settle()
    {
        for (int round = 0; round < 3; ++round) {
            const int before = readings;
            const auto until = std::chrono::steady_clock::now() + 5s;
            while (readings < before + 3 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(200us);
            runtime.settle();
            std::atomic<bool> done{false};
            if (service.post(::logos::sdk::Closure([&done] { done = true; }))) {
                while (!done) std::this_thread::sleep_for(200us);
            }
        }
    }
    void pass(std::uint64_t ms)
    {
        while (ms > 0) {
            const std::uint64_t step = (std::min<std::uint64_t>)(ms, 500);
            runtime.now += step;
            ms -= step;
            settle();
        }
    }
    int opens_in(std::uint64_t ms)
    {
        const int before = runtime.establishes;
        pass(ms);
        return runtime.establishes - before;
    }

private:
    std::mutex made;
    void keeper_serves(std::uint64_t number)
    {
        const std::lock_guard<std::mutex> lock(made);  // the first opening may come before `start` returned
        keeper->serves(number);
    }
};

// Four times the validity: one route and one handle, and the user hears of nothing.
void a_renewal_is_not_told()
{
    Kept k;
    k.start();
    CHECK_EQ(k.heard(), std::string("opened 1"));
    k.pass(240'000);
    CHECK_EQ(k.heard(), std::string(""));
    CHECK_EQ(k.runtime.establishes.load(), 1);
    CHECK_EQ(k.runtime.newest(), 1);
    CHECK(k.runtime.renews >= 4 && k.runtime.renews < 40);
}

void an_end_opens_again_at_once()
{
    Kept k;
    k.start();
    k.settle();
    k.runtime.end(1);
    CHECK_EQ(k.heard(), std::string("opened 1, lost TRANSPORT_ERROR, opened 2"));
    CHECK_EQ(k.runtime.newest(), 2);
    k.pass(10'000);
    CHECK_EQ(k.heard(), std::string(""));
}

// The clock passes the end, the renewal was refused, and no end is reported. The late report changes nothing.
void the_clock_passes_the_end()
{
    Kept k;
    k.start();
    k.settle();
    k.runtime.renew_code = LOGOS_ERR_NOT_AUTHORISED;
    k.pass(59'000);
    CHECK_EQ(k.heard(), std::string("opened 1"));
    k.pass(3'000);
    CHECK_EQ(k.heard(), std::string("lost NOT_AUTHORISED, opened 2"));
    k.runtime.end(1, LOGOS_ERR_NOT_AUTHORISED);
    k.pass(3'000);
    CHECK_EQ(k.heard(), std::string(""));
    CHECK_EQ(k.runtime.newest(), 2);
}

void a_provider_that_stays_away()
{
    Kept k;
    k.start();
    k.settle();
    k.runtime.establish_code = LOGOS_ERR_NOT_READY;
    k.runtime.end(1);
    CHECK_EQ(k.heard(), std::string("opened 1, lost TRANSPORT_ERROR"));
    k.pass(1'500);
    CHECK_EQ(k.heard(), std::string(""));
    k.pass(500);
    CHECK_EQ(k.heard(), std::string("down NOT_READY"));
    CHECK_EQ(k.runtime.establishes.load(), 3);  // the first one, then 0 and 1 s after the end
    CHECK_EQ(k.opens_in(29'000), 4);            // 3, 7, 15 and 31 s after it
    CHECK_EQ(k.opens_in(60'000), 2);            // every 30 s
    CHECK_EQ(k.heard(), std::string(""));       // once per outage
    k.runtime.establish_code = LOGOS_OK;
    k.pass(30'000);
    CHECK_EQ(k.heard(), std::string("opened 2"));
    // The next outage is told again.
    k.runtime.establish_code = LOGOS_ERR_NOT_READY;
    k.runtime.end(2);
    k.settle();
    k.pass(2'000);
    CHECK_EQ(k.heard(), std::string("lost TRANSPORT_ERROR, down NOT_READY"));
}

void a_grant_that_is_gone()
{
    Kept k;
    k.runtime.establish_code = LOGOS_ERR_NOT_AUTHORISED;
    k.start();
    CHECK_EQ(k.heard(), std::string("down NOT_AUTHORISED"));  // at once, and at the first open too
    CHECK_EQ(k.opens_in(60'000), 2);                          // 2 and 12 s after the first
    CHECK_EQ(k.opens_in(140'000), 2);                         // 72 and 192 s, in front
    k.keeper->in_front(false);
    CHECK_EQ(k.opens_in(600'000), 0);
    k.keeper->in_front(true);
    k.settle();
    CHECK_EQ(k.runtime.establishes.load(), 6);  // the person is back: one at once
    // Not one for each time that they look away.
    for (int i = 0; i < 8; ++i) {
        k.keeper->in_front(false);
        k.pass(500);
        k.keeper->in_front(true);
        k.settle();
    }
    CHECK_EQ(k.runtime.establishes.load(), 6);
    k.pass(1'500);
    CHECK_EQ(k.runtime.establishes.load(), 7);
    k.runtime.establish_code = LOGOS_OK;
    k.pass(300'000);
    CHECK_EQ(k.heard(), std::string("opened 1"));  // given back, without a restart
}

void a_shell_asks_on_behind()
{
    Kept k;
    k.always = true;
    k.runtime.establish_code = LOGOS_ERR_NOT_AUTHORISED;
    k.start();
    k.settle();
    k.keeper->in_front(false);
    CHECK_EQ(k.opens_in(1'100'000), 7);  // 2, 12, 72, 192, 432, 732 and 1032 s
    k.keeper->ask_again();
    k.settle();
    CHECK_EQ(k.runtime.establishes.load(), 9);
}

void a_contract_error_is_final()
{
    Kept k;
    k.runtime.establish_code = LOGOS_ERR_INVALID_PARAMS;
    k.start();
    CHECK_EQ(k.heard(), std::string("down INVALID_PARAMS"));
    CHECK_EQ(k.opens_in(600'000), 0);
    k.keeper->in_front(false);
    k.keeper->in_front(true);
    k.settle();
    k.keeper->in_front(false);
    k.settle();
    k.keeper->in_front(true);
    k.settle();
    CHECK_EQ(k.runtime.establishes.load(), 2);
    CHECK_EQ(k.heard(), std::string(""));
}

// The handle lives, and what the user made on it ended.
void an_opening_that_does_not_serve()
{
    using ::logos::sdk::ErrorCode;
    Kept k;
    k.start();
    k.settle();
    k.fail(1, ErrorCode::Transport);
    CHECK_EQ(k.heard(), std::string("opened 1, lost TRANSPORT_ERROR, opened 2"));
    CHECK_EQ(k.runtime.newest(), 1);  // the same handle
    k.fail(1, ErrorCode::Transport);
    CHECK_EQ(k.heard(), std::string(""));  // a late word about the old one
    // One that ends again and again does not become a loop.
    int openings = 0;
    for (int s = 0; s < 120; ++s) {
        const std::string now = k.heard();
        for (std::size_t at = 0; (at = now.find("opened", at)) != std::string::npos; ++at) ++openings;
        k.fail(static_cast<std::uint64_t>(2 + openings), ErrorCode::Module);
        k.pass(500);
    }
    CHECK(openings >= 4 && openings <= 14);
    CHECK_EQ(k.runtime.establishes.load(), 1);
}

void a_first_start_that_fails()
{
    using ::logos::sdk::ErrorCode;
    Kept k;
    k.serve = false;
    k.start();
    CHECK_EQ(k.heard(), std::string("opened 1"));
    k.fail(1, ErrorCode::NotReady);
    CHECK_EQ(k.heard(), std::string("lost NOT_READY"));
    k.pass(1'000);
    CHECK_EQ(k.heard(), std::string("opened 2"));
    k.fail(2, ErrorCode::Module);  // no passing one: told at once
    CHECK_EQ(k.heard(), std::string("lost MODULE_ERROR, down MODULE_ERROR"));
    k.pass(2'000);
    CHECK_EQ(k.heard(), std::string("opened 3"));
    k.fail(3, ErrorCode::MethodNotFound);
    CHECK_EQ(k.heard(), std::string("lost METHOD_NOT_FOUND"));  // the same outage
    k.pass(120'000);
    CHECK_EQ(k.heard(), std::string(""));
}

// The Runtime never answers: a close is prompt, and `down` was told although no answer came.
void a_close_waits_for_no_answer()
{
    for (int i = 0; i < 50; ++i) {
        Kept k;
        const bool renewal = i % 2 == 0;
        if (renewal) {
            k.start();
            k.settle();
            k.runtime.hold_renew = true;
            k.pass(58'000 - (i % 5) * 100);
        } else {
            k.runtime.hold_establish = true;
            k.start();
            if (i % 5 != 0) k.settle();
            if (i == 1) {
                k.pass(2'000);
                CHECK_EQ(k.heard(), std::string("down NOT_READY"));
            }
        }
        const auto began = std::chrono::steady_clock::now();
        k.close();
        CHECK(std::chrono::steady_clock::now() - began < 2s);
        if (renewal) CHECK_EQ(k.runtime.held.load(), 1);
    }
}

// Ends, words, looks and a close at the same time, for the thread sanitizer.
void everything_at_once()
{
    for (int i = 0; i < 20; ++i) {
        Kept k;
        k.start();
        std::atomic<bool> go{true};
        std::thread ends([&] {
            while (go) {
                if (const int n = k.runtime.newest(); n > 0) k.runtime.end(n);
                k.runtime.now += 700;
                std::this_thread::sleep_for(1ms);
            }
        });
        std::thread words([&] {
            for (std::uint64_t n = 1; go; ++n) {
                k.fail(n / 4, ::logos::sdk::ErrorCode::Transport);
                k.keeper->in_front(n % 2 == 0);
                k.keeper->ask_again();
                std::this_thread::sleep_for(500us);
            }
        });
        std::this_thread::sleep_for(20ms);
        std::thread closer([&] { k.keeper->close(); });
        k.keeper->close();
        closer.join();
        const auto after = [&] {
            const std::lock_guard<std::mutex> lock(k.mu);
            return k.told;
        };
        const std::string told = after();
        std::this_thread::sleep_for(5ms);
        CHECK_EQ(after(), told);  // nothing is told after a close
        go = false;
        ends.join();
        words.join();
        // Strictly by turns, beginning with `opened`.
        bool open = false;
        for (std::size_t at = 0; at < told.size();) {
            const std::size_t end = (std::min)(told.find(", ", at), told.size());
            const std::string one = told.substr(at, end - at);
            if (one.starts_with("opened")) {
                CHECK(!open);
                open = true;
            } else if (one.starts_with("lost")) {
                CHECK(open);
                open = false;
            } else {
                CHECK(!open);
            }
            at = end + 2;
        }
    }
}

}  // namespace

int main()
{
    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"a renewal is not told", a_renewal_is_not_told},
        {"an end opens again at once", an_end_opens_again_at_once},
        {"the clock passes the end", the_clock_passes_the_end},
        {"a provider that stays away", a_provider_that_stays_away},
        {"a grant that is gone", a_grant_that_is_gone},
        {"a shell asks on behind", a_shell_asks_on_behind},
        {"a contract error is final", a_contract_error_is_final},
        {"an opening that does not serve", an_opening_that_does_not_serve},
        {"a first start that fails", a_first_start_that_fails},
        {"a close waits for no answer", a_close_waits_for_no_answer},
        {"everything at once", everything_at_once},
    };
    for (const auto& t : tests) {
        g_test = t.name;
        const int before = g_failures;
        t.run();
        std::printf("%s: %s\n", g_failures == before ? "ok" : "FAIL", t.name);
        std::fflush(stdout);
    }
    std::printf("%d failures\n", g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
