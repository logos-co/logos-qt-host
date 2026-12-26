#pragma once
// ViewContext.hpp: per-engine `Logos.View 1.0` registration (`Backend` + `Host`,
// `qmlProtectModule("Logos.View", 1)`) and ordered `G1109` shutdown [B2-C1].

#include "QtMainExecutor.hpp"
#include "RouteSession.hpp"
#include "Surface.hpp"
#include "ViewHost.hpp"

#include <QJSEngine>
#include <QJSValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lcn::qt_host::view {

class ViewBackend;
class ViewCall;

inline constexpr const char* kViewModuleUri = "Logos.View";

// Registers `Logos.View 1.0` (`Backend`, `Host`) and protects the module (`qmlProtectModule`).
// Idempotent; call before any view QML loads.
void registerLogosView();

class ViewContext final : public QObject {
    Q_OBJECT

public:
    ViewContext(QJSEngine* engine, std::shared_ptr<const Surface> surface, std::shared_ptr<IRouteSession> session,
        HostServices* host, QObject* parent = nullptr);
    ~ViewContext() override;

    static ViewContext* forEngine(QJSEngine* engine);

    QJSEngine* engine() const { return engine_; }
    ViewBackend* backend() const { return backend_; }
    ViewHost* host() const { return host_; }
    HostServices* services() const { return services_; }
    const std::shared_ptr<const Surface>& surface() const { return surface_; }

    void setActive(bool active);
    void setDensity(const QString& density);
    // What the session tells of the route [ROUTE-LEASE; RouteKeeper.hpp], on the GUI thread.
    void backendOpened(std::uint64_t opening);
    void backendLost(const QString& code, const QString& message);
    void backendStopped(const QString& code, const QString& message);

    // [G1109] Runs on the GUI thread BEFORE `RouteSet::close()`, `engine->setInterrupted(true)`,
    // and `onWithdraw`: bumps generation, cancels all pending calls & file transfers, closes
    // picked files & aborts uncommitted saves, stops Backend subscriptions, and closes executor.
    void beginShutdown();

    std::uint64_t generation() const { return generation_->load(std::memory_order_acquire); }
    std::shared_ptr<std::atomic<std::uint64_t>> generationToken() const { return generation_; }
    QtMainExecutor* executor() const { return executor_.get(); }
    bool makePromise(QJSValue& promise, QJSValue& resolve, QJSValue& reject);
    ViewCall* newCall(const QString& member, bool sensitive);
    void callSettled(ViewCall* call);
    void adoptFile(ViewFile* file);
    void fileClosed(ViewFile* file);
    std::size_t openReadFileCount() const;
    void adoptTarget(ViewSaveTarget* target);

private:
    void releaseAll();

    QPointer<QJSEngine> engine_;
    std::shared_ptr<const Surface> surface_;
    std::shared_ptr<IRouteSession> session_;
    HostServices* services_ = nullptr;
    std::unique_ptr<QtMainExecutor> executor_;
    std::shared_ptr<std::atomic<std::uint64_t>> generation_;
    ViewBackend* backend_ = nullptr;
    ViewHost* host_ = nullptr;
    QJSValue promiseKit_;
    QSet<ViewCall*> calls_;
    QList<QPointer<ViewFile>> files_;
    QList<QPointer<ViewSaveTarget>> targets_;
    bool shutdownStarted_ = false;
};

}  // namespace lcn::qt_host::view
