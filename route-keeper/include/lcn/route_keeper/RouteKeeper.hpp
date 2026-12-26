#pragma once
// RouteKeeper.hpp: keeps one route usable for as long as its user lives, over the C++ SDK's `RouteLease`
// (logos-sdk-common docs/ROUTE-LEASE.md). Header-only, no Qt: a Qt view and Basecamp's shell use the same one.
//
// The lease renews a route and opens a new one, but only when somebody uses it, and it has no pause between two opens
// that are refused. The keeper is that somebody:
//
// - Its thread is only a ticker. It asks the lease once a second (R6) and never waits for the Runtime: it holds a
//   `NonBlockingThreadGuard` for its whole life, so a renewal or an open runs in the background (R8) and `close` is
//   prompt although the Runtime may never answer.
// - A renewal keeps the handle, and the user hears nothing of it.
// - `lost` and `opened` alternate strictly, beginning with `opened`. The first handle after a `lost` is an `opened`,
//   whatever its id. One with another id while no `lost` was told brings `lost` first. The end of a handle that is not
//   the current one is dropped.
// - `down` comes at most once per outage: 2 s after its beginning when the route's end or refusal is of the kind that
//   often passes by itself, at once after any other refusal. An outage ends when the user says that it `serves`.
//
// The keeper carries no subscription over an end: its user makes them new at each `opened`, and says `failed` when the
// opening does not serve although its handle lives. Nobody else uses the lease, and calls go to the handle itself.
//
// It is for a route set over the Runtime's own binding. A lease over a remote one ends for good with its admission
// (R11), and the keeper makes no second lease.

#include <logos/sdk/consumer.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

// Hidden, as everything of the SDK that it holds: each library that uses it has its own.
namespace lcn {
namespace route_keeper LOGOS_SDK_HIDDEN {

// When an open that was refused is tried again. All in milliseconds.
struct Pauses {
    static constexpr std::uint64_t kTick = 1'000;       // the lease is asked this often while a handle lives
    static constexpr std::uint64_t kDown = 2'000;       // an outage may last this long before `down`
    static constexpr std::uint64_t kBeginAgain = 30'000;  // the pauses begin again at most this often
    static constexpr std::uint64_t kCameBack = 5'000;   // between two tries, when the person comes back

    enum class After : std::uint8_t {
        Later,   // the provider is down or starting, or the transport failed
        Slowly,  // not authorised: the grant is gone, or the authority cannot be asked for a moment
        Never,   // a contract error, which another try does not repair
    };

    // What a refused open says.
    static After open_refused(::logos::sdk::ErrorCode code) noexcept
    {
        using enum ::logos::sdk::ErrorCode;
        switch (code) {
        case NotReady:
        case Transport:
        case Timeout:
            return After::Later;
        case NotAuthorised:
            return After::Slowly;
        default:
            return After::Never;
        }
    }
    // What the user's `failed`, or a handle's end, says: a method or an event of an open route refused, or ended.
    static After use_failed(::logos::sdk::ErrorCode code) noexcept
    {
        using enum ::logos::sdk::ErrorCode;
        switch (code) {
        case NotAuthorised:
            return After::Slowly;
        case MethodNotFound:
        case InvalidParams:
        case VersionMismatch:
            return After::Never;
        default:
            return After::Later;
        }
    }

    static constexpr std::uint64_t later(unsigned tries) noexcept { return tries < 5u ? 1'000ull << tries : 30'000u; }
    static constexpr unsigned kQuickDenied = 2;  // the tries after a denial that nobody need be in front for
    static constexpr std::uint64_t denied(unsigned tries) noexcept
    {
        constexpr std::uint64_t kSteps[] = {2'000, 10'000, 60'000, 120'000, 240'000};
        return tries < std::size(kSteps) ? kSteps[tries] : 300'000u;
    }
};

class RouteKeeper {
public:
    // One route handle, and its number among those that this keeper told of. `serves` and `failed` name it, so that a
    // late word about an old one changes nothing.
    struct Opening {
        ::logos::sdk::Route route;
        std::uint64_t number = 0;
    };

    // Called on the keeper's own thread, one at a time and never under a lock. They must not wait for the thread that
    // closes the keeper, nor for the Runtime, must not close the keeper, and must not throw.
    struct Events {
        std::function<void(const Opening&)> opened;
        std::function<void(const ::logos::sdk::Failure&)> lost;
        std::function<void(const ::logos::sdk::Failure&)> down;
    };

    struct Options {
        // Also when nobody is in front the slow tries after a denial go on. For a shell, not for a screen.
        bool always = false;
        // A test's clock, for the lease and for the pauses; empty: the system's. Then `tick` is short.
        ::logos::sdk::WallClock clock{};
        // The longest time that the thread sleeps, in real time.
        std::chrono::milliseconds tick{Pauses::kTick};
    };

    // The first open is tried at once. `set` must live until `close` returned, and is closed after it.
    RouteKeeper(const ::logos::sdk::RouteSet& set, ::logos::sdk::RouteRequest request, Events events, Options options)
        : state_(std::make_shared<State>(set, std::move(request), std::move(events), std::move(options)))
    {
        thread_ = std::thread([s = state_] { s->run(); });
    }
    ~RouteKeeper() { close(); }
    RouteKeeper(const RouteKeeper&) = delete;
    RouteKeeper& operator=(const RouteKeeper&) = delete;

    // The user has started on this opening: the outage is over.
    void serves(std::uint64_t number)
    {
        state_->tell([&](Mail& m) { m.words.push_back({number, std::nullopt}); });
    }
    // This opening does not serve, though its handle may live: a subscription on it was refused or ended, or the first
    // call failed. It is `lost`, and tried again after the pauses.
    void failed(std::uint64_t number, ::logos::sdk::Failure why)
    {
        state_->tell([&](Mail& m) { m.words.push_back({number, std::move(why)}); });
    }
    // Whether the person looks at the screen. When they come back, a route that is gone is tried at once.
    void in_front(bool front)
    {
        state_->tell([&](Mail& m) { m.front = front; });
    }
    // Something changed that may let the open succeed now, for example the provider was started.
    void ask_again()
    {
        state_->tell([](Mail& m) { m.again = true; });
    }

    // Ends the thread and closes the lease. No event comes after it returned. It never waits for the Runtime: what a
    // renewal or an open still has to do belongs to the route set's release set, which the caller sweeps after it closed
    // the route set. A second close, on another thread, returns after the first.
    void close() noexcept
    {
        {
            const std::lock_guard<std::mutex> lock(state_->mu);
            state_->stopping = true;
        }
        state_->cv.notify_all();
        const std::lock_guard<std::mutex> lock(join_mu_);
        if (!thread_.joinable()) return;
        if (thread_.get_id() == std::this_thread::get_id()) {  // against the rule above: nobody else is left to join it
            thread_.detach();
            return;
        }
        thread_.join();
        const ::logos::sdk::NonBlockingThreadGuard never_waits;
        state_->lease.close();
    }

private:
    using Clock = std::uint64_t;
    using ErrorCode = ::logos::sdk::ErrorCode;
    using Failure = ::logos::sdk::Failure;
    using Route = ::logos::sdk::Route;

    // What other threads leave for the keeper's.
    struct Mail {
        struct End {
            std::uint64_t route_id;
            ErrorCode code;
        };
        struct Word {
            std::uint64_t number;
            std::optional<Failure> failed;  // none: it serves
        };
        std::vector<Word> words;
        std::vector<End> ends;
        std::optional<::logos::sdk::Result<Route>> answer;  // the lease's
        std::optional<bool> front;
        bool again = false;

        bool empty() const noexcept { return words.empty() && ends.empty() && !answer && !front && !again; }
    };

    struct State : std::enable_shared_from_this<State> {
        std::mutex mu;
        std::condition_variable cv;
        bool stopping = false;
        Mail mail;

        // Only the keeper's thread uses what follows, until it was joined.
        const ::logos::sdk::RouteSet& set;
        const ::logos::sdk::RouteRequest request;
        const Events events;
        const Options options;
        ::logos::sdk::RouteLease lease;

        Route route;              // the current handle; empty while the route is lost
        std::uint64_t number = 0;  // of the last opening
        bool serving = false;
        bool asking = false;  // the lease has not answered yet
        bool front = true;
        bool told = false;  // `down`, in this outage
        bool slow = false;  // the next try waits for the person
        bool again_later = false;  // `ask_again` came while the lease was asked
        Failure last{ErrorCode::NotReady};
        Clock outage = 0;                       // since when
        Clock last_try = 0;
        std::optional<Clock> next_try;          // while the route is lost; none: not by itself
        std::optional<Clock> begun;             // when the pauses last began again
        unsigned later_tries = 0;
        unsigned denied_tries = 0;

        State(const ::logos::sdk::RouteSet& s, ::logos::sdk::RouteRequest r, Events e, Options o)
            : set(s), request(std::move(r)), events(std::move(e)), options(std::move(o))
        {
        }

        template <class F>
        void tell(F&& f)
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                if (stopping) return;
                f(mail);
            }
            cv.notify_all();
        }

        Clock now() const { return options.clock ? options.clock() : ::logos::sdk::system_monotonic_ms(); }

        void run()
        {
            const ::logos::sdk::NonBlockingThreadGuard never_waits;
            Clock t = now();
            outage = t;
            next_try = t;
            for (;;) {
                Mail in;
                {
                    std::unique_lock<std::mutex> lock(mu);
                    if (stopping) return;
                    in = std::exchange(mail, Mail{});
                }
                t = now();
                read(in, t);
                if (!route && !told && t >= outage + Pauses::kDown) tell_down();
                if (const auto at = next_ask(); at && t >= *at) {
                    ask(t);
                    continue;  // the lease may have answered already
                }
                std::unique_lock<std::mutex> lock(mu);
                cv.wait_for(lock, rest(t), [this] { return stopping || !mail.empty(); });
            }
        }

        // When the lease is to be asked next, unless something happens before.
        std::optional<Clock> next_ask() const
        {
            if (asking) return std::nullopt;
            if (route) return last_try + Pauses::kTick;
            if (slow && !front && !options.always) return std::nullopt;
            return next_try;
        }
        std::chrono::milliseconds rest(Clock t) const
        {
            Clock until = t + Pauses::kTick;
            if (const auto at = next_ask()) until = (std::min)(until, *at);
            if (!route && !told) until = (std::min)(until, outage + Pauses::kDown);
            return (std::min)(options.tick, std::chrono::milliseconds(until > t ? until - t : 1u));
        }

        void ask(Clock t)
        {
            last_try = t;
            asking = true;
            if (!lease) {
                ::logos::sdk::LeaseOptions lo;
                lo.clock = options.clock;
                auto made = set.lease(request, std::move(lo));
                if (!made) {
                    asking = false;
                    const Pauses::After after = Pauses::open_refused(made.error().code);
                    refused(std::move(made).error(), after, t);
                    return;
                }
                lease = std::move(*made);
            }
            lease.route_async(std::nullopt, [weak = weak_from_this()](::logos::sdk::Result<Route> r) {
                if (const auto s = weak.lock()) s->tell([&](Mail& m) { m.answer.emplace(std::move(r)); });
            });
        }

        void read(Mail& in, Clock t)
        {
            if (in.front) {
                const bool back = *in.front && !front;
                front = *in.front;
                if (back && !route) try_by((std::max)(t, last_try + Pauses::kCameBack));
            }
            for (Mail::Word& w : in.words) {
                if (!route || w.number != number) continue;
                if (!w.failed) {
                    serving = true;
                    continue;
                }
                const bool started = serving;
                lose(*w.failed, t);
                // One that ended while the user was served is often back at once: then nobody need hear of it.
                if (!started && !told && Pauses::open_refused(w.failed->code) != Pauses::After::Later) tell_down();
            }
            for (const Mail::End& e : in.ends) {
                if (route && e.route_id == route.route_id()) lose(Failure(e.code, "the route ended"), t);
            }
            if (in.answer) {
                asking = false;
                if (*in.answer) {
                    got(std::move(**in.answer), t);
                } else {
                    const Pauses::After after = Pauses::open_refused(in.answer->error().code);
                    refused(std::move(*in.answer).error(), after, t);
                }
            }
            if (in.again) {
                if (asking) again_later = true;
                try_by(t);
            }
        }

        // A handle from the lease, which may be the one that is there already.
        void got(Route r, Clock t)
        {
            if (route) {
                if (r.route_id() == route.route_id()) return;
                over(Failure(route.end_reason().value_or(ErrorCode::NotAuthorised), "the route was replaced"), t);
            }
            if (const auto ended = r.end_reason()) {
                refused(Failure(*ended, "the route ended"), Pauses::use_failed(*ended), t);
                return;
            }
            route = std::move(r);
            ++number;
            serving = false;
            next_try.reset();
            again_later = false;
            // Before it is told: an end that was reported meanwhile comes at once, and is read after `opened`.
            route.set_on_end([weak = weak_from_this(), id = route.route_id()](ErrorCode code) {
                if (const auto s = weak.lock()) s->tell([&](Mail& m) { m.ends.push_back({id, code}); });
            });
            if (events.opened) events.opened(Opening{route, number});
        }

        // The lease has no handle: neither a renewal nor an open gave one.
        void refused(Failure why, Pauses::After after, Clock t)
        {
            if (route) over(Failure(route.end_reason().value_or(why.code), "the route ended"), t);
            last = std::move(why);
            schedule(after, t);
            if (!told && after != Pauses::After::Later) tell_down();
        }

        // The current handle serves no more. Asked again at once when the pauses begin again, else after the next one.
        void lose(const Failure& why, Clock t)
        {
            if (over(why, t)) {
                next_try = t;
                slow = false;
            } else {
                schedule(Pauses::use_failed(why.code), t);
            }
        }
        // Tells it, and whether the pauses begin again: when it had served, and at most every `kBeginAgain`.
        bool over(const Failure& why, Clock t)
        {
            const bool served = std::exchange(serving, false);
            route = Route{};
            last = why;
            if (served) {  // else the outage goes on
                outage = t;
                told = false;
            }
            const bool again = served && (!begun || t >= *begun + Pauses::kBeginAgain);
            if (again) {
                begun = t;
                later_tries = 0;
                denied_tries = 0;
            }
            if (events.lost) events.lost(why);
            return again;
        }

        void schedule(Pauses::After after, Clock t)
        {
            slow = false;
            switch (after) {
            case Pauses::After::Later:
                next_try = t + Pauses::later(later_tries++);
                break;
            case Pauses::After::Slowly:
                slow = denied_tries >= Pauses::kQuickDenied;
                next_try = t + Pauses::denied(denied_tries++);
                break;
            case Pauses::After::Never:
                next_try.reset();
                break;
            }
            if (std::exchange(again_later, false)) try_by(t);
        }

        void try_by(Clock at)
        {
            if (route) return;
            next_try = next_try ? (std::min)(at, *next_try) : at;
            slow = false;
        }

        void tell_down()
        {
            told = true;
            if (events.down) events.down(last);
        }
    };

    std::shared_ptr<State> state_;
    std::mutex join_mu_;
    std::thread thread_;
};

}  // namespace route_keeper
}  // namespace lcn
