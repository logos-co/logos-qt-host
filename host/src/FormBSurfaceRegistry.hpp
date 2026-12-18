#pragma once
// FormBSurfaceRegistry.hpp: Form B multi-member QQuickWidget surface registry, G1222 embedder-role
// gate, revised G1109 withdraw & 25 ms deferred deletion, and `lcn_form_b_host_v1()` export
// [PRESENTATION-PROFILE.md §5-§8; G1222, G1223, G1224, G1225; Q4-C1..Q4-C5].
//
// Compiled ONLY into `bin/lcn-qt-host` (`LCN_QT_HOST_WITH_WIDGETS == 1`) and Form B unit tests.
// NEVER compiled into `bin/lcn-qt-view-host`.

#include "EmbedderPolicy.hpp"
#include "FormBViewBridge.hpp"
#include "QmlAdapter.hpp"
#include "lcn/form_b_host.h"

#include <lcn/stubcheck.h>

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class QQmlEngine;
class QQuickWidget;
class QWidget;

namespace lcn::qt_host {

class FormBSurfaceRegistry final : public QObject, public IFormBSurfaceSink {
    Q_OBJECT

public:
    FormBSurfaceRegistry(const lcn_tn_list* trustedList, EmbedderPolicy embedderPolicy,
        const std::atomic<bool>* workerDone = nullptr, QObject* parent = nullptr);
    ~FormBSurfaceRegistry() override;

    FormBSurfaceRegistry(const FormBSurfaceRegistry&) = delete;
    FormBSurfaceRegistry& operator=(const FormBSurfaceRegistry&) = delete;

    // Publishes / clears the process-wide `lcn_form_b_host_v1()` table pointing to this registry.
    void publishGlobalTable();
    void unpublishGlobalTable();
    const lcn_form_b_host_v1_t* table() const noexcept { return &table_; }

    // Revised G1109 deletion safety predicate (`loopLevel <= 1 && !hasActiveJsFrame(engine)`).
    static bool isSafeToDeleteNow(const QQmlEngine* engine);

    // IFormBSurfaceSink (Qt GUI thread only).
    std::unique_ptr<view::HostServices> onEngineCreated(
        const ViewInstanceKey& key, void* ownerSlot, QQmlEngine* engine) override;
    void onEngineCreateFailed(const ViewInstanceKey& key) override;
    bool onViewCreated(FormBViewMountPayload payload) override;
    void onBeginShutdown(const ViewInstanceKey& key) override;
    void onViewDestroy(const ViewInstanceKey& key) override;

    // C-table / host-lifecycle operations (Qt GUI thread only).
    int getCurrentMember(lcn_member_identity_t* out) const;
    int registerEmbedder(const lcn_form_b_embedder_callbacks_t* cbs, void* user);
    QWidget* acquireSurface(std::uint64_t surfaceId);
    int releaseSurface(std::uint64_t surfaceId);
    int setSurfaceActive(std::uint64_t surfaceId, bool active);
    int setDensity(const char* density);
    int replyFilePick(std::uint64_t surfaceId, std::uint64_t reqSeq, bool ok, std::uint64_t pickId, const char* name,
        std::uint64_t fileSize, int fd, const char* errCode, const char* errMessage);
    int replyFileSaveStart(std::uint64_t surfaceId, std::uint64_t reqSeq, bool ok, std::uint64_t saveId,
        const char* name, std::uint64_t maxBytes, int pipeWrFd, const char* errCode, const char* errMessage);
    int replyFileSaveCommit(std::uint64_t surfaceId, std::uint64_t reqSeq, std::uint64_t saveId, bool ok,
        const char* errCode, const char* errMessage);
    void teardownEmbedder(QWidget* embedderWindow, QQmlEngine* embedderQmlEngine);

    // Safety-net cleanup invoked on GUI thread from `on_member_remove` [Q4-C3].
    void onEmbedderEnded(void* memberSlot);
    void withdrawViewsByMember(void* memberSlot);

    // Bounded shutdown drain (`<= maxMs`, default 250 ms) [G1225].
    void drainDeferredDeletions(int maxMs = 250);

    // Inspection helpers for unit tests.
    std::size_t activeSurfaceCount() const noexcept { return surfacesById_.size(); }
    std::size_t keptEmptyWidgetCount() const noexcept { return keptEmptyWidgets_.size(); }
    std::size_t pendingDeferredDeletionCount() const noexcept { return deferredDeletions_.size(); }
    bool isEmbedderActive() const noexcept { return embedderActive_; }
    std::uint64_t surfaceIdForKey(const ViewInstanceKey& key) const;
    QQmlEngine* surfaceEngineForTesting(std::uint64_t surfaceId) const;
    FormBViewBridge* surfaceBridgeForTesting(std::uint64_t surfaceId) const;
    QQuickWidget* keptEmptyWidgetForTesting(std::uint64_t surfaceId) const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct SurfaceRecord {
        std::uint64_t surfaceId = 0;
        ViewInstanceKey key;
        void* ownerSlot = nullptr;
        std::string resourceFolder;
        std::string entryPath;
        std::string title;
        std::optional<std::string> iconPath;
        std::unique_ptr<QQmlEngine> engine;  // Owned by registry, NOT QQuickWidget [G1109, Q4-C2]
        std::unique_ptr<view::HostServices> hostServices;
        std::unique_ptr<view::ViewContext> viewContext;
        std::unique_ptr<FormBViewBridge> viewBridge;
        QPointer<QQuickWidget> widget;       // Owns QQmlComponent + root item via setContent() [Q4-C2]
        int holdCount = 0;
        bool withdrawing = false;
        bool active = false;
    };

    struct KeptEmptyWidget {
        std::uint64_t surfaceId = 0;
        QPointer<QQuickWidget> widget;
        int holdCount = 0;
    };

    struct DeferredDeletion {
        std::uint64_t keptSurfaceId = 0;  // Non-zero if quickWidget is tracked in keptEmptyWidgets_
        QPointer<QQuickWidget> quickWidget;
        bool deleteQuickWidget = true;
        std::unique_ptr<view::ViewContext> viewContext;
        std::unique_ptr<view::HostServices> hostServices;
        std::unique_ptr<FormBViewBridge> viewBridge;
        std::unique_ptr<QQmlEngine> engine;
        QPointer<QWidget> embedderWidget;
        QPointer<QQmlEngine> embedderEngine;
    };

    static bool isOnGuiThread();
    bool isAuthorizedEmbedderCall() const;
    lcn_form_b_surface_info_t fillSurfaceInfo(const SurfaceRecord& rec) const;
    void wireBridgeCallbacks(std::uint64_t surfaceId, FormBViewBridge* bridge);
    void withdrawSurfaceRecord(std::uint64_t surfaceId);
    void detachEmbedderState(QWidget* embedderWindow, QQmlEngine* embedderQmlEngine);
    void enqueueDeferred(DeferredDeletion item);
    void processDeferredDeletions();
    void ensureQuitFilterInstalled(bool want);

    const lcn_tn_list* trustedList_ = nullptr;
    EmbedderPolicy embedderPolicy_;
    const std::atomic<bool>* workerDone_ = nullptr;

    lcn_form_b_host_v1_t table_{};
    bool published_ = false;

    bool embedderActive_ = false;
    void* embedderSlot_ = nullptr;
    std::uint64_t embedderSeq_ = 0;
    int embedderCallbackDepth_ = 0;
    lcn_form_b_embedder_callbacks_t callbacks_{};
    void* embedderUser_ = nullptr;
    bool quitFilterInstalled_ = false;

    QString currentDensity_;
    std::uint64_t activeSurfaceId_ = 0;
    std::uint64_t nextSurfaceId_ = 1;

    std::unordered_map<ViewInstanceKey, std::unique_ptr<FormBViewBridge>, ViewInstanceKeyHash> pendingBridges_;
    std::map<std::uint64_t, std::unique_ptr<SurfaceRecord>> surfacesById_;
    std::unordered_map<ViewInstanceKey, std::uint64_t, ViewInstanceKeyHash> surfaceIdByKey_;
    std::map<std::uint64_t, KeptEmptyWidget> keptEmptyWidgets_;

    std::vector<DeferredDeletion> deferredDeletions_;
    QTimer deferredTimer_;
};

}  // namespace lcn::qt_host
