#pragma once
// QtMainExecutor.hpp: `logos::sdk::Executor` marshaling posted closures onto a Qt QObject's
// thread via `Qt::QueuedConnection` (never inline) [B2-C1].

#include <logos/sdk/executor.hpp>

#include <QObject>
#include <QPointer>

#include <atomic>
#include <mutex>

namespace lcn::qt_host::view {

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif

class QtMainExecutor final : public ::logos::sdk::Executor {
public:
    explicit QtMainExecutor(QObject* target = nullptr) noexcept;
    QtMainExecutor(const QtMainExecutor&) = delete;
    QtMainExecutor& operator=(const QtMainExecutor&) = delete;
    ~QtMainExecutor() override;

    bool post(::logos::sdk::Closure fn) noexcept override;
    bool runs_on_this_thread() const noexcept override;
    void close() noexcept;

private:
    QPointer<QObject> target_;
    std::atomic<bool> closed_{false};
    mutable std::mutex mu_;
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

}  // namespace lcn::qt_host::view
