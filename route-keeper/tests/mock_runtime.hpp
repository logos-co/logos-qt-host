#pragma once
// mock_runtime.hpp: a Runtime Control binding and its route handles for the tests of whoever keeps a route, on a clock
// that the test moves. Every answer, event and end comes on the mock's own thread, as they come from the Runtime's
// threads. A route ends at its `expires_at`; a renewal after that is refused. No Qt.

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/consumer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mock {

using Bytes = std::vector<std::uint8_t>;
namespace cbor = ::logos::sdk::cbor;

inline logos_result_t status(logos_error_code_t code) { return logos_result_t{code, nullptr, nullptr, 0}; }

inline cbor::Value map(std::vector<std::pair<std::string, cbor::Value>> fields)
{
    std::vector<cbor::Entry> out;
    for (auto& [k, v] : fields) out.push_back(cbor::Entry{cbor::Value::text(k), std::move(v)});
    return cbor::Value::map(std::move(out));
}

class Runtime {
public:
    struct Answer {
        logos_error_code_t code = LOGOS_OK;
        Bytes bytes;
        const char* message = nullptr;
        bool never = false;  // no answer comes until the call is released
    };

    // One handle that `materialize_route` made.
    struct Handle {
        Runtime* runtime = nullptr;
        std::string route;
        int number = 0;  // 1, 2, ...

        // Under the runtime's lock.
        logos_route_end_handler_t end_cb = nullptr;
        void* end_ud = nullptr;
        logos_subscription_end_handler_t sub_end_cb = nullptr;
        void* sub_end_ud = nullptr;
        struct Sub {
            logos_subscription_id_t id;
            std::string event;
            logos_event_handler_t handler;
            void* ud;
        };
        std::vector<Sub> subs;
        bool ended = false;
        bool released = false;
    };

    explicit Runtime(std::array<std::uint8_t, 32> schema_root = {}) : thread_([this] { run(); })
    {
        vtable_ = make_vtable();
        std::memcpy(vtable_.schema_root, schema_root.data(), schema_root.size());
        binding = logos_runtime_control_binding_t{&vtable_, this};
    }
    ~Runtime()
    {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // The clock, in Unix milliseconds, and how long a route lives by it (0: no end).
    std::atomic<std::uint64_t> now{1'767'225'600'000u};
    std::atomic<std::uint64_t> validity{60'000};
    std::atomic<int> establish_code{LOGOS_OK};
    std::atomic<int> renew_code{LOGOS_OK};
    std::atomic<int> subscribe_code{LOGOS_OK};
    std::atomic<bool> hold_establish{false};  // no answer to it comes
    std::atomic<bool> hold_renew{false};
    std::atomic<int> establishes{0};
    std::atomic<int> renews{0};
    std::atomic<int> closes{0};
    std::atomic<int> held{0};  // calls that got no answer so far
    std::string subscribe_refused;  // an event that the rules do not grant; set before the first use
    logos_runtime_control_binding_t binding{};

    // Answers a call on a route handle, on the mock's thread.
    std::function<Answer(Handle&, const std::string& method, const Bytes& params)> on_call;

    // The newest handle's number; 0: none was made.
    int newest()
    {
        const std::lock_guard<std::mutex> lock(mu_);
        return static_cast<int>(handles_.size());
    }
    // The subscriptions to `event` that are open on the handle; all of them with an empty name.
    int subscriptions(int number, std::string_view event = {})
    {
        const std::lock_guard<std::mutex> lock(mu_);
        const Handle& h = handles_.at(static_cast<std::size_t>(number - 1));
        return static_cast<int>(std::count_if(
            h.subs.begin(), h.subs.end(), [&](const Handle::Sub& s) { return event.empty() || s.event == event; }));
    }
    bool released(int number)
    {
        const std::lock_guard<std::mutex> lock(mu_);
        return handles_.at(static_cast<std::size_t>(number - 1)).released;
    }

    // The handle's end is reported; its route is over too.
    void end(int number, logos_error_code_t reason = LOGOS_ERR_TRANSPORT)
    {
        post([this, number, reason](std::unique_lock<std::mutex>& lock) {
            Handle& h = handles_.at(static_cast<std::size_t>(number - 1));
            expiry_[h.route] = 0;
            if (h.ended || h.released) return;
            h.ended = true;
            h.subs.clear();
            // Its open calls end with it.
            auto open = std::move(open_);
            open_.clear();
            for (const auto& c : open) {
                if (c->on == &h) {
                    complete(*c, Answer{reason, {}}, lock);
                } else {
                    open_.push_back(c);
                }
            }
            const auto cb = h.end_cb;
            void* const ud = h.end_ud;
            lock.unlock();
            if (cb != nullptr) cb(reason, ud);
            lock.lock();
        });
    }
    // The Runtime ends the subscriptions to `event`; the handle lives.
    void end_subscription(int number, const std::string& event, logos_error_code_t reason)
    {
        post([this, number, event, reason](std::unique_lock<std::mutex>& lock) {
            Handle& h = handles_.at(static_cast<std::size_t>(number - 1));
            std::vector<logos_subscription_id_t> ids;
            std::erase_if(h.subs, [&](const Handle::Sub& s) {
                if (s.event == event) ids.push_back(s.id);
                return s.event == event;
            });
            const auto cb = h.sub_end_cb;
            void* const ud = h.sub_end_ud;
            lock.unlock();
            for (const auto id : ids) {
                if (cb != nullptr) cb(id, reason, ud);
            }
            lock.lock();
        });
    }
    // An event on each subscription to it on that handle.
    void send(int number, const std::string& event, Bytes payload)
    {
        post([this, number, event, payload = std::move(payload)](std::unique_lock<std::mutex>& lock) {
            const Handle& h = handles_.at(static_cast<std::size_t>(number - 1));
            const auto subs = h.subs;
            lock.unlock();
            for (const auto& s : subs) {
                if (s.event == event) s.handler(event.c_str(), payload.data(), payload.size(), s.ud);
            }
            lock.lock();
        });
    }
    // Waits until what was posted before is done.
    void settle()
    {
        std::atomic<bool> done{false};
        post([&](std::unique_lock<std::mutex>&) { done = true; });
        while (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

private:
    struct Call {
        Runtime* runtime = nullptr;
        Handle* on = nullptr;  // none: Runtime Control
        std::string method;
        Bytes params;
        logos_async_callbacks_t cb{};
        // Under the runtime's lock.
        bool answered = false;
        bool released = false;
        bool answering = false;
    };
    using Task = std::function<void(std::unique_lock<std::mutex>&)>;

    void post(Task task)
    {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            tasks_.push_back(std::move(task));
        }
        cv_.notify_all();
    }
    void run()
    {
        std::unique_lock<std::mutex> lock(mu_);
        for (;;) {
            cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
            if (tasks_.empty()) return;
            Task task = std::move(tasks_.front());
            tasks_.pop_front();
            busy_ = true;
            task(lock);
            task = {};
            busy_ = false;
            idle_.notify_all();
        }
    }
    // A release returns only when no callback of the released thing runs any more [SPEC INTERFACE l.1436]. All of them
    // run on the mock's thread.
    void wait_idle(std::unique_lock<std::mutex>& lock)
    {
        if (std::this_thread::get_id() == thread_.get_id()) return;
        idle_.wait(lock, [this] { return !busy_; });
    }

    static Runtime& of(const logos_runtime_control_binding_t* b) { return *static_cast<Runtime*>(b->state); }
    static Handle& of(logos_route_handle_t* r) { return *static_cast<Handle*>(r->state); }

    static std::string text_of(const Bytes& params, std::string_view key)
    {
        const auto v = cbor::decode(params);
        const cbor::Value* f = v ? v->find(key) : nullptr;
        return f != nullptr && f->is(cbor::Kind::Text) ? std::string(f->text_view()) : std::string();
    }
    cbor::Value record(const std::string& route)
    {
        std::vector<std::pair<std::string, cbor::Value>> f{{"route", cbor::Value::text(route)},
            {"module", cbor::Value::text("demo_backend")}, {"state", cbor::Value::text("ready")}};
        if (validity > 0) f.push_back({"expires_at", cbor::Value::uint(expiry_[route])});
        return map(std::move(f));
    }
    // Under the lock.
    Answer control(const std::string& method, const Bytes& params)
    {
        if (method == "establish_route") {
            ++establishes;
            if (hold_establish) return Answer{LOGOS_OK, {}, nullptr, true};
            if (establish_code != LOGOS_OK) {
                return Answer{static_cast<logos_error_code_t>(establish_code.load()), {}, "no backend for this route"};
            }
            const std::string route = "route-" + std::to_string(++routes_);
            expiry_[route] = validity > 0 ? now + validity : ~std::uint64_t{0};
            return Answer{LOGOS_OK,
                cbor::encode(map({{"routes", cbor::Value::array({record(route)})},
                    {"partial", cbor::Value::boolean(false)}, {"continuations", cbor::Value::array({})}}))};
        }
        if (method == "renew_route") {
            ++renews;
            if (hold_renew) return Answer{LOGOS_OK, {}, nullptr, true};
            const std::string route = text_of(params, "route");
            if (renew_code != LOGOS_OK) return Answer{static_cast<logos_error_code_t>(renew_code.load()), {}};
            if (now >= expiry_[route]) return Answer{LOGOS_ERR_NOT_AUTHORISED, {}};
            if (validity > 0) expiry_[route] = now + validity;
            return Answer{LOGOS_OK, cbor::encode(map({{"route", record(route)}}))};
        }
        if (method == "close_route") {
            ++closes;
            expiry_[text_of(params, "route")] = 0;
            return Answer{LOGOS_OK, cbor::encode(map({{"state", cbor::Value::text("closed")}}))};
        }
        return Answer{LOGOS_ERR_METHOD_NOT_FOUND, {}};
    }

    // --- Prepared calls -------------------------------------------------------------------------------

    static void complete(Call& call, const Answer& a, std::unique_lock<std::mutex>& lock)
    {
        if (call.answered || call.released) return;
        call.answered = true;
        lock.unlock();
        logos_result_t r = status(a.code);
        r.message = a.message;
        auto* bytes = a.bytes.empty() ? nullptr : new Bytes(a.bytes);
        logos_response_owner_t owner{};
        if (bytes != nullptr) {
            owner.state = bytes;
            owner.release = [](void* p) { delete static_cast<Bytes*>(p); };
        }
        call.cb.complete(call.cb.user_data, r, bytes ? bytes->data() : nullptr, bytes ? bytes->size() : 0, owner);
        lock.lock();
    }
    static std::shared_ptr<Call>& held_by(logos_async_call_t* c) { return *static_cast<std::shared_ptr<Call>*>(c->state); }

    static const logos_async_call_vtable_t* call_vtable()
    {
        static const logos_async_call_vtable_t vt{LOGOS_ASYNC_CALL_ABI_VERSION, sizeof(logos_async_call_vtable_t),
            [](logos_async_call_t* c) {
                const std::shared_ptr<Call> call = held_by(c);
                call->runtime->post([call](std::unique_lock<std::mutex>& lock) {
                    if (call->released) return;
                    Runtime& rt = *call->runtime;
                    Answer a;
                    if (call->on == nullptr) {
                        a = rt.control(call->method, call->params);
                    } else if (call->on->ended || call->on->released) {
                        a.code = LOGOS_ERR_NOT_READY;
                    } else if (rt.on_call) {
                        lock.unlock();
                        a = rt.on_call(*call->on, call->method, call->params);
                        lock.lock();
                    }
                    if (a.never) {
                        ++rt.held;
                        rt.open_.push_back(call);
                        return;
                    }
                    complete(*call, a, lock);
                });
            },
            [](logos_async_call_t* c) {
                const std::shared_ptr<Call> call = held_by(c);
                call->runtime->post([call](std::unique_lock<std::mutex>& lock) {
                    complete(*call, Answer{LOGOS_ERR_CANCELLED, {}}, lock);
                });
            },
            [](logos_async_call_t* c) {
                const std::shared_ptr<Call> call = held_by(c);
                {
                    std::unique_lock<std::mutex> lock(call->runtime->mu_);
                    call->released = true;
                    call->runtime->wait_idle(lock);
                }
                delete static_cast<std::shared_ptr<Call>*>(c->state);
                c->state = nullptr;
            }};
        return &vt;
    }
    static logos_result_t prepare(Runtime& rt, Handle* on, const char* method, const std::uint8_t* params,
        std::size_t len, const logos_async_callbacks_t* cb, logos_async_call_t* out)
    {
        auto call = std::make_shared<Call>();
        call->runtime = &rt;
        call->on = on;
        call->method = method;
        if (len > 0) call->params.assign(params, params + len);
        call->cb = *cb;
        *out = logos_async_call_t{call_vtable(), new std::shared_ptr<Call>(std::move(call))};
        return status(LOGOS_OK);
    }

    // --- Route handles ----------------------------------------------------------------------------------

    static const logos_route_vtable_t* route_vtable()
    {
        static const logos_route_vtable_t vt{LOGOS_ROUTE_VTABLE_ABI_VERSION, sizeof(logos_route_vtable_t),
            [](logos_route_handle_t*, const char*, const std::uint8_t*, std::size_t, std::uint8_t**, std::size_t*) {
                return status(LOGOS_ERR_MODULE);  // nobody here may block
            },
            [](logos_route_handle_t*, std::uint8_t*, std::size_t) {},
            [](logos_route_handle_t* r, const char* event, logos_event_handler_t h, void* ud,
                logos_subscription_id_t* out) {
                Handle& on = of(r);
                Runtime& rt = *on.runtime;
                const std::lock_guard<std::mutex> lock(rt.mu_);
                if (rt.subscribe_code != LOGOS_OK) {
                    return status(static_cast<logos_error_code_t>(rt.subscribe_code.load()));
                }
                if (rt.subscribe_refused == event) return status(LOGOS_ERR_NOT_AUTHORISED);
                if (on.ended) return status(LOGOS_ERR_NOT_READY);
                *out = ++rt.subscriptions_;
                on.subs.push_back(Handle::Sub{*out, event, h, ud});
                return status(LOGOS_OK);
            },
            [](logos_route_handle_t* r, logos_subscription_id_t id) {
                Handle& on = of(r);
                std::unique_lock<std::mutex> lock(on.runtime->mu_);
                std::erase_if(on.subs, [id](const Handle::Sub& s) { return s.id == id; });
                on.runtime->wait_idle(lock);
                return status(LOGOS_OK);
            },
            [](logos_route_handle_t* r) {
                Handle& on = of(r);
                std::unique_lock<std::mutex> lock(on.runtime->mu_);
                on.released = true;
                on.subs.clear();
                on.runtime->wait_idle(lock);
            },
            [](logos_route_handle_t* r, const char* method, const std::uint8_t* params, std::size_t len,
                const logos_async_options_t*, const logos_async_callbacks_t* cb, logos_async_call_t* out) {
                return prepare(*of(r).runtime, &of(r), method, params, len, cb, out);
            },
            [](logos_route_handle_t* r, logos_route_end_handler_t cb, void* ud) {
                Handle& on = of(r);
                const std::lock_guard<std::mutex> lock(on.runtime->mu_);
                on.end_cb = cb;
                on.end_ud = ud;
                return status(LOGOS_OK);
            },
            [](logos_route_handle_t* r, logos_subscription_end_handler_t cb, void* ud) {
                Handle& on = of(r);
                const std::lock_guard<std::mutex> lock(on.runtime->mu_);
                on.sub_end_cb = cb;
                on.sub_end_ud = ud;
                return status(LOGOS_OK);
            }};
        return &vt;
    }

    // --- The binding --------------------------------------------------------------------------------------

    static logos_runtime_control_vtable_t make_vtable()
    {
        logos_runtime_control_vtable_t vt{};
        vt.abi_version = LOGOS_RUNTIME_CONTROL_VTABLE_ABI_VERSION;
        vt.struct_size = sizeof(vt);
        // A blocking call: the keeper and the session make none.
        vt.call = [](const logos_runtime_control_binding_t* b, const char*, const std::uint8_t*, std::size_t,
                      std::uint8_t**, std::size_t*) {
            ++of(b).blocking_calls;
            return status(LOGOS_ERR_MODULE);
        };
        vt.release_response = [](const logos_runtime_control_binding_t*, std::uint8_t*, std::size_t) {};
        vt.subscribe = [](const logos_runtime_control_binding_t*, const char*, logos_event_handler_t, void*,
                           logos_subscription_id_t*) { return status(LOGOS_ERR_NOT_READY); };
        vt.unsubscribe
            = [](const logos_runtime_control_binding_t*, logos_subscription_id_t) { return status(LOGOS_OK); };
        vt.materialize_route = [](const logos_runtime_control_binding_t* b, const char* route, const std::uint8_t[32],
                                   const std::uint8_t*, std::size_t, logos_route_handle_t* out) {
            Runtime& rt = of(b);
            const std::lock_guard<std::mutex> lock(rt.mu_);
            Handle& h = rt.handles_.emplace_back();
            h.runtime = &rt;
            h.route = route;
            h.number = static_cast<int>(rt.handles_.size());
            *out = logos_route_handle_t{route_vtable(), &h};
            return status(LOGOS_OK);
        };
        vt.connect_remote = [](const logos_runtime_control_binding_t*, const std::uint8_t*, std::size_t,
                                const std::uint8_t[32], logos_runtime_control_binding_t*,
                                std::uint64_t*) { return status(LOGOS_ERR_NOT_READY); };
        vt.release = [](logos_runtime_control_binding_t*) {};
        vt.prepare_call = [](const logos_runtime_control_binding_t* b, const char* method, const std::uint8_t* params,
                              std::size_t len, const logos_async_options_t*, const logos_async_callbacks_t* cb,
                              logos_async_call_t* out) { return prepare(of(b), nullptr, method, params, len, cb, out); };
        vt.observe_subscription_end = [](const logos_runtime_control_binding_t*, logos_subscription_end_handler_t,
                                          void*) { return status(LOGOS_OK); };
        return vt;
    }

public:
    std::atomic<int> blocking_calls{0};

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_;
    std::deque<Task> tasks_;
    bool busy_ = false;
    bool stopping_ = false;
    std::deque<Handle> handles_;
    std::vector<std::shared_ptr<Call>> open_;  // the calls that got no answer
    std::map<std::string, std::uint64_t> expiry_;
    int routes_ = 0;
    logos_subscription_id_t subscriptions_ = 0;
    logos_runtime_control_vtable_t vtable_{};
    std::thread thread_;  // last: it uses the others
};

}  // namespace mock
