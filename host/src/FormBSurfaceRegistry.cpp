#include "FormBSurfaceRegistry.hpp"

#include "MemberIdentity.hpp"
#include "view/FormBHostServices.hpp"
#include "view/ViewContext.hpp"

#include <lcn/qt/SandboxLogging.h>
#include <lcn/qt/ViewConsoleFrames.h>
#include <lcn/qt/ViewDrops.h>

#include <QCoreApplication>
#include <QDialog>
#include <QDrag>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QMenu>
#include <QMetaObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QThread>
#include <QUrl>
#include <QWidget>

#include <algorithm>
#include <cstring>
#include <utility>

namespace lcn::qt_host {
namespace {

FormBSurfaceRegistry* g_activeFormBRegistry = nullptr;

// Helper to close open QMenu / QDialog descendants and Qt Quick Popups inside a widget tree
// without executing any JS (engine is already interrupted for views) [G1109].
void closeWidgetMenusAndDialogs(QWidget* root)
{
    if (root == nullptr) return;
    const auto menus = root->findChildren<QMenu*>();
    for (QMenu* m : menus) {
        if (m != nullptr && m->isVisible()) m->close();
    }
    const auto dialogs = root->findChildren<QDialog*>();
    for (QDialog* d : dialogs) {
        if (d != nullptr && d->isVisible()) d->reject();
    }
}

void closeOpenQuickPopups(QObject* root)
{
    if (root == nullptr) return;
    const auto children = root->findChildren<QObject*>();
    for (QObject* obj : children) {
        if (obj == nullptr) continue;
        if (obj->inherits("QQuickPopup")) {
            if (obj->property("opened").toBool() || obj->property("visible").toBool()) {
                (void)QMetaObject::invokeMethod(obj, "close", Qt::DirectConnection);
            }
        }
    }
}

int cGetCurrentMember(void* hostCtx, lcn_member_identity_t* out)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->getCurrentMember(out) : -1;
}

int cRegisterEmbedder(void* hostCtx, const lcn_form_b_embedder_callbacks_t* cbs, void* user)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->registerEmbedder(cbs, user) : -1;
}

void* cAcquireSurface(void* hostCtx, uint64_t surfaceId)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? static_cast<void*>(reg->acquireSurface(surfaceId)) : nullptr;
}

int cReleaseSurface(void* hostCtx, uint64_t surfaceId)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->releaseSurface(surfaceId) : -1;
}

int cSetSurfaceActive(void* hostCtx, uint64_t surfaceId, int active)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->setSurfaceActive(surfaceId, active != 0) : -1;
}

int cSetDensity(void* hostCtx, const char* density)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->setDensity(density) : -1;
}

int cReplyFilePick(void* hostCtx, uint64_t surfaceId, uint64_t reqSeq, int ok, uint64_t pickId, const char* name,
    uint64_t fileSize, int fd, const char* errCode, const char* errMessage)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    if (reg == nullptr) {
        ScopedFd closeOnErr(fd);
        return -1;
    }
    return reg->replyFilePick(surfaceId, reqSeq, ok != 0, pickId, name, fileSize, fd, errCode, errMessage);
}

int cReplyFileSaveStart(void* hostCtx, uint64_t surfaceId, uint64_t reqSeq, int ok, uint64_t saveId, const char* name,
    uint64_t maxBytes, int pipeWrFd, const char* errCode, const char* errMessage)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    if (reg == nullptr) {
        ScopedFd closeOnErr(pipeWrFd);
        return -1;
    }
    return reg->replyFileSaveStart(surfaceId, reqSeq, ok != 0, saveId, name, maxBytes, pipeWrFd, errCode, errMessage);
}

int cReplyFileSaveCommit(void* hostCtx, uint64_t surfaceId, uint64_t reqSeq, uint64_t saveId, int ok,
    const char* errCode, const char* errMessage)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    return reg != nullptr ? reg->replyFileSaveCommit(surfaceId, reqSeq, saveId, ok != 0, errCode, errMessage) : -1;
}

void cTeardownEmbedder(void* hostCtx, void* embedderQWidget, void* embedderQmlEngine)
{
    auto* reg = static_cast<FormBSurfaceRegistry*>(hostCtx);
    if (reg != nullptr) {
        reg->teardownEmbedder(static_cast<QWidget*>(embedderQWidget), static_cast<QQmlEngine*>(embedderQmlEngine));
    }
}

}  // namespace

FormBSurfaceRegistry::FormBSurfaceRegistry(
    const lcn_tn_list* trustedList, EmbedderPolicy embedderPolicy, const std::atomic<bool>* workerDone, QObject* parent)
    : QObject(parent),
      trustedList_(trustedList),
      embedderPolicy_(std::move(embedderPolicy)),
      workerDone_(workerDone)
{
    table_.size = sizeof(lcn_form_b_host_v1_t);
    table_.version = LCN_FORM_B_HOST_VERSION;
    table_.host_ctx = this;
    table_.get_current_member = &cGetCurrentMember;
    table_.register_embedder = &cRegisterEmbedder;
    table_.acquire_surface = &cAcquireSurface;
    table_.release_surface = &cReleaseSurface;
    table_.set_surface_active = &cSetSurfaceActive;
    table_.set_density = &cSetDensity;
    table_.reply_file_pick = &cReplyFilePick;
    table_.reply_file_save_start = &cReplyFileSaveStart;
    table_.reply_file_save_commit = &cReplyFileSaveCommit;
    table_.teardown_embedder = &cTeardownEmbedder;

    deferredTimer_.setInterval(25);
    connect(&deferredTimer_, &QTimer::timeout, this, &FormBSurfaceRegistry::processDeferredDeletions);
}

FormBSurfaceRegistry::~FormBSurfaceRegistry()
{
    unpublishGlobalTable();
    ensureQuitFilterInstalled(false);

    // Withdraw any remaining live views cleanly.
    std::vector<std::uint64_t> ids;
    ids.reserve(surfacesById_.size());
    for (const auto& [id, _] : surfacesById_) ids.push_back(id);
    for (std::uint64_t id : ids) {
        withdrawSurfaceRecord(id);
    }

    if (embedderActive_) {
        detachEmbedderState(nullptr, nullptr);
    }

    // Delete any remaining kept empty widgets.
    for (auto& [_, kept] : keptEmptyWidgets_) {
        if (kept.widget) {
            kept.widget->hide();
            kept.widget->setParent(nullptr);
            kept.widget->setSource(QUrl());
            delete kept.widget.data();
        }
    }
    keptEmptyWidgets_.clear();
    pendingBridges_.clear();

    drainDeferredDeletions(250);
}

void FormBSurfaceRegistry::publishGlobalTable()
{
    g_activeFormBRegistry = this;
    published_ = true;
}

void FormBSurfaceRegistry::unpublishGlobalTable()
{
    if (published_ && g_activeFormBRegistry == this) {
        g_activeFormBRegistry = nullptr;
    }
    published_ = false;
}

bool FormBSurfaceRegistry::isSafeToDeleteNow(const QQmlEngine* engine)
{
    const bool noNestedLoop = (QThread::currentThread()->loopLevel() <= 1);
    const bool noJsFrame = !lcn::qt::sandbox::hasActiveJsFrame(engine);
    return noNestedLoop && noJsFrame;
}

std::unique_ptr<view::HostServices> FormBSurfaceRegistry::onEngineCreated(
    const ViewInstanceKey& key, void* /*ownerSlot*/, QQmlEngine* engine)
{
    auto bridge = std::make_unique<FormBViewBridge>();
    if (!currentDensity_.isEmpty()) {
        bridge->setDensity(currentDensity_);
    }
    if (engine != nullptr && engine->rootContext() != nullptr) {
        engine->rootContext()->setContextProperty(QStringLiteral("_lcnViewHost"), bridge.get());
    }
    auto services = view::createFormBHostServices(bridge.get(), engine);
    pendingBridges_[key] = std::move(bridge);
    return services;
}

void FormBSurfaceRegistry::onEngineCreateFailed(const ViewInstanceKey& key) { pendingBridges_.erase(key); }

bool FormBSurfaceRegistry::onViewCreated(FormBViewMountPayload payload)
{
    if (!payload.engine || !payload.component || !payload.root) {
        pendingBridges_.erase(payload.key);
        return false;
    }

    auto rec = std::make_unique<SurfaceRecord>();
    rec->surfaceId = nextSurfaceId_++;
    rec->key = payload.key;
    rec->ownerSlot = payload.ownerSlot;
    rec->resourceFolder = std::move(payload.resourceFolder);
    rec->entryPath = std::move(payload.entryPath);
    rec->title = std::move(payload.title);
    rec->iconPath = std::move(payload.iconPath);
    rec->engine = std::move(payload.engine);
    rec->hostServices = std::move(payload.hostServices);
    rec->viewContext = std::move(payload.viewContext);

    auto pIt = pendingBridges_.find(rec->key);
    if (pIt != pendingBridges_.end()) {
        rec->viewBridge = std::move(pIt->second);
        pendingBridges_.erase(pIt);
    } else {
        rec->viewBridge = std::make_unique<FormBViewBridge>();
        if (!currentDensity_.isEmpty()) {
            rec->viewBridge->setDensity(currentDensity_);
        }
        if (rec->engine->rootContext() != nullptr) {
            rec->engine->rootContext()->setContextProperty(QStringLiteral("_lcnViewHost"), rec->viewBridge.get());
        }
    }

    // [G1102, G1109, Q4-C2] Registry owns `engine`; QQuickWidget receives `engine.get()` (non-owning
    // QPointer inside QQuickWidget) and takes ownership of `component.release()` + `root` via
    // `setContent()` so there is ZERO double-free of `QQmlComponent`!
    auto* widget = new QQuickWidget(rec->engine.get(), nullptr);
    widget->setResizeMode(QQuickWidget::SizeRootObjectToView);
    widget->setAcceptDrops(false);
    lcn::qt::sandbox::refuseDrops(widget);
    widget->setContent(
        QUrl::fromLocalFile(QString::fromStdString(rec->entryPath)), payload.component.release(), payload.root.data());
    rec->widget = widget;

    const std::uint64_t sid = rec->surfaceId;
    wireBridgeCallbacks(sid, rec->viewBridge.get());
    surfaceIdByKey_[rec->key] = sid;
    SurfaceRecord* recPtr = rec.get();
    surfacesById_.emplace(sid, std::move(rec));

    if (embedderActive_ && callbacks_.on_surface_registered != nullptr) {
        const lcn_form_b_surface_info_t info = fillSurfaceInfo(*recPtr);
        ++embedderCallbackDepth_;
        callbacks_.on_surface_registered(embedderUser_, &info);
        --embedderCallbackDepth_;
    }
    return true;
}

void FormBSurfaceRegistry::onBeginShutdown(const ViewInstanceKey& key)
{
    const auto it = surfaceIdByKey_.find(key);
    if (it == surfaceIdByKey_.end()) return;
    const auto sIt = surfacesById_.find(it->second);
    if (sIt == surfacesById_.end() || !sIt->second) return;
    if (sIt->second->viewBridge) {
        sIt->second->viewBridge->cut();
    }
    if (sIt->second->viewContext) {
        sIt->second->viewContext->beginShutdown();
    }
}

void FormBSurfaceRegistry::onViewDestroy(const ViewInstanceKey& key)
{
    pendingBridges_.erase(key);
    const auto it = surfaceIdByKey_.find(key);
    if (it == surfaceIdByKey_.end()) return;
    withdrawSurfaceRecord(it->second);
}

lcn_form_b_surface_info_t FormBSurfaceRegistry::fillSurfaceInfo(const SurfaceRecord& rec) const
{
    lcn_form_b_surface_info_t info{};
    info.size = sizeof(lcn_form_b_surface_info_t);
    info.surface_id = rec.surfaceId;
    info.member_seq = rec.key.memberSeq;
    info.module_name = rec.key.moduleName.c_str();
    info.instance_id = rec.key.instanceId.c_str();
    info.resource_folder = rec.resourceFolder.c_str();
    info.entry_path = rec.entryPath.c_str();
    info.title = rec.title.c_str();
    info.icon_path = rec.iconPath.has_value() ? rec.iconPath->c_str() : nullptr;
    return info;
}

void FormBSurfaceRegistry::wireBridgeCallbacks(std::uint64_t surfaceId, FormBViewBridge* bridge)
{
    if (bridge == nullptr) return;
    FormBViewBridgeCallbacks cbs;
    cbs.onPickReq = [this, surfaceId](
                        std::uint64_t seq, const std::string& title, const std::vector<FileFilter>& filters) -> bool {
        if (!embedderActive_ || callbacks_.on_file_pick_req == nullptr) return false;
        std::vector<std::vector<const char*>> patPtrs(filters.size());
        std::vector<lcn_form_b_file_filter_t> cFilters(filters.size());
        for (std::size_t i = 0; i < filters.size(); ++i) {
            patPtrs[i].reserve(filters[i].patterns.size());
            for (const std::string& p : filters[i].patterns) patPtrs[i].push_back(p.c_str());
            cFilters[i].name = filters[i].name.c_str();
            cFilters[i].patterns = patPtrs[i].empty() ? nullptr : patPtrs[i].data();
            cFilters[i].pattern_count = patPtrs[i].size();
        }
        ++embedderCallbackDepth_;
        callbacks_.on_file_pick_req(embedderUser_, surfaceId, seq, title.c_str(),
            cFilters.empty() ? nullptr : cFilters.data(), cFilters.size());
        --embedderCallbackDepth_;
        return true;
    };
    cbs.onPickClose = [this, surfaceId](std::uint64_t pickId) {
        if (embedderActive_ && callbacks_.on_file_pick_close != nullptr) {
            ++embedderCallbackDepth_;
            callbacks_.on_file_pick_close(embedderUser_, surfaceId, pickId);
            --embedderCallbackDepth_;
        }
    };
    cbs.onSaveReq = [this, surfaceId](std::uint64_t seq, const std::string& title, const std::string& suggestedName,
                        const std::vector<FileFilter>& filters) -> bool {
        if (!embedderActive_ || callbacks_.on_file_save_req == nullptr) return false;
        std::vector<std::vector<const char*>> patPtrs(filters.size());
        std::vector<lcn_form_b_file_filter_t> cFilters(filters.size());
        for (std::size_t i = 0; i < filters.size(); ++i) {
            patPtrs[i].reserve(filters[i].patterns.size());
            for (const std::string& p : filters[i].patterns) patPtrs[i].push_back(p.c_str());
            cFilters[i].name = filters[i].name.c_str();
            cFilters[i].patterns = patPtrs[i].empty() ? nullptr : patPtrs[i].data();
            cFilters[i].pattern_count = patPtrs[i].size();
        }
        ++embedderCallbackDepth_;
        callbacks_.on_file_save_req(embedderUser_, surfaceId, seq, title.c_str(), suggestedName.c_str(),
            cFilters.empty() ? nullptr : cFilters.data(), cFilters.size());
        --embedderCallbackDepth_;
        return true;
    };
    cbs.onSaveDone = [this, surfaceId](std::uint64_t seq, std::uint64_t saveId, std::uint64_t totalBytes) -> bool {
        if (!embedderActive_ || callbacks_.on_file_save_done == nullptr) return false;
        ++embedderCallbackDepth_;
        callbacks_.on_file_save_done(embedderUser_, surfaceId, seq, saveId, totalBytes);
        --embedderCallbackDepth_;
        return true;
    };
    cbs.onSaveFailed = [this, surfaceId](std::uint64_t saveId) {
        if (embedderActive_ && callbacks_.on_file_save_failed != nullptr) {
            ++embedderCallbackDepth_;
            callbacks_.on_file_save_failed(embedderUser_, surfaceId, saveId);
            --embedderCallbackDepth_;
        }
    };
    bridge->setCallbacks(std::move(cbs));
}

void FormBSurfaceRegistry::withdrawSurfaceRecord(std::uint64_t surfaceId)
{
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second) return;
    SurfaceRecord* rec = it->second.get();
    if (rec->withdrawing) return;
    rec->withdrawing = true;

    if (activeSurfaceId_ == surfaceId) {
        activeSurfaceId_ = 0;
    }

    // Revised G1109 Step 1: Cut view bridge & shutdown ViewContext FIRST.
    if (rec->viewBridge) {
        rec->viewBridge->cut();
    }
    if (rec->viewContext) {
        rec->viewContext->beginShutdown();
    }

    // Revised G1109 Step 2: Interrupt the QML engine BEFORE closing popups/withdraw so zero JS
    // runs in catch blocks, popup close handlers, or Component.onDestruction [NC-Q4-3].
    if (rec->engine) {
        rec->engine->setInterrupted(true);
    }

    // Revised G1109 Step 3: Close the view's own popups, dialogs, and drags.
    if (rec->widget) {
        closeWidgetMenusAndDialogs(rec->widget.data());
        closeOpenQuickPopups(rec->widget->rootObject());
        if (QQuickWindow* qw = rec->widget->quickWindow()) {
            closeOpenQuickPopups(qw->contentItem());
        }
    }
    if (!isSafeToDeleteNow(rec->engine.get())) {
        QDrag::cancel();
    }

    // Revised G1109 Step 4: Direct synchronous withdraw callback to embedder (NEVER queued!).
    if (embedderActive_ && callbacks_.on_surface_withdraw != nullptr) {
        const lcn_form_b_surface_info_t info = fillSurfaceInfo(*rec);
        ++embedderCallbackDepth_;
        callbacks_.on_surface_withdraw(embedderUser_, &info);
        --embedderCallbackDepth_;
    }

    // Take ownership out of active maps before tearing down.
    surfaceIdByKey_.erase(rec->key);
    std::unique_ptr<SurfaceRecord> owned = std::move(it->second);
    surfacesById_.erase(it);

    // Always hide & unparent the widget immediately.
    if (owned->widget) {
        owned->widget->hide();
        owned->widget->setParent(nullptr);
    }

    const bool safeNow = isSafeToDeleteNow(owned->engine.get());

    // Revised G1109 Step 5: Apply (holdCount == 0 vs > 0) x (isSafeToDeleteNow vs deferred).
    if (owned->holdCount <= 0) {
        if (safeNow) {
            // [Q4-C2] Clear scene via setSource(QUrl()) FIRST (destroys d->root + d->component),
            // delete widget BEFORE engine, then ViewContext, HostServices, bridge, engine.
            if (owned->widget) {
                owned->widget->setSource(QUrl());
                delete owned->widget.data();
            }
            owned->viewContext.reset();
            owned->hostServices.reset();
            owned->viewBridge.reset();
            owned->engine.reset();
        } else {
            DeferredDeletion dd;
            dd.quickWidget = owned->widget;
            dd.deleteQuickWidget = true;
            dd.viewContext = std::move(owned->viewContext);
            dd.hostServices = std::move(owned->hostServices);
            dd.viewBridge = std::move(owned->viewBridge);
            dd.engine = std::move(owned->engine);
            enqueueDeferred(std::move(dd));
        }
        return;
    }

    // Faulty embedder violation: holdCount > 0 after synchronous on_surface_withdraw! [G1109, NC-Q4-5]
    qCWarning(lcn::qt::sandbox::lcLcnSandbox).nospace()
        << "Form B withdraw violation: embedder retained " << owned->holdCount << " hold(s) on surface "
        << owned->surfaceId << " (" << QString::fromStdString(owned->key.moduleName) << "/"
        << QString::fromStdString(owned->key.instanceId) << "); keeping empty QQuickWidget until release";

    KeptEmptyWidget kept;
    kept.surfaceId = owned->surfaceId;
    kept.widget = owned->widget;
    kept.holdCount = owned->holdCount;
    keptEmptyWidgets_.emplace(owned->surfaceId, kept);

    if (safeNow) {
        // [Q4-C2] Destroy scene (root + component) and engine cleanly while keeping the empty
        // QQuickWidget alive so the faulty embedder suffers zero UAF!
        if (owned->widget) {
            owned->widget->setSource(QUrl());
        }
        owned->viewContext.reset();
        owned->hostServices.reset();
        owned->viewBridge.reset();
        owned->engine.reset();
    } else {
        DeferredDeletion dd;
        dd.keptSurfaceId = owned->surfaceId;
        dd.quickWidget = owned->widget;
        dd.deleteQuickWidget = false;  // Kept alive until releaseSurface or embedder end!
        dd.viewContext = std::move(owned->viewContext);
        dd.hostServices = std::move(owned->hostServices);
        dd.viewBridge = std::move(owned->viewBridge);
        dd.engine = std::move(owned->engine);
        enqueueDeferred(std::move(dd));
    }
}

bool FormBSurfaceRegistry::isOnGuiThread()
{
    const QCoreApplication* app = QCoreApplication::instance();
    return app != nullptr && QThread::currentThread() == app->thread();
}

bool FormBSurfaceRegistry::isAuthorizedEmbedderCall() const
{
    if (!isOnGuiThread() || !embedderActive_) return false;
    // When the registry itself is synchronously invoking an authenticated embedder callback
    // (e.g. `on_surface_registered` / `on_surface_withdraw` triggered from a view's `_MODULE_init`
    // or `_MODULE_destroy`), `lcn_current_member_host_data()` still reflects the triggering view,
    // so `embedderCallbackDepth_ > 0` authorizes the embedder's synchronous re-entrant call.
    if (embedderCallbackDepth_ > 0) return true;
    CurrentMemberInfo cur{};
    if (resolveCurrentMember(cur) && cur.opaqueSlot != embedderSlot_) {
        return false;
    }
    return true;
}

int FormBSurfaceRegistry::getCurrentMember(lcn_member_identity_t* out) const
{
    if (!isOnGuiThread()) return -1;
    if (out == nullptr || out->size < sizeof(lcn_member_identity_t)) return -1;
    // Thread-local storage keeps returned const char* pointers valid for the call duration.
    thread_local std::string tlModule;
    thread_local std::string tlInstance;

    CurrentMemberInfo cur{};
    if (!resolveCurrentMember(cur)) return -1;
    tlModule = cur.module;
    tlInstance = cur.instanceId;

    out->member_seq = cur.memberSeq;
    out->module_name = tlModule.c_str();
    out->instance_id = tlInstance.c_str();
    out->is_trusted_native = (cur.loadKind == static_cast<int>(LCN_SC_TRUSTED_NATIVE)) ? 1 : 0;
    return 0;
}

int FormBSurfaceRegistry::registerEmbedder(const lcn_form_b_embedder_callbacks_t* cbs, void* user)
{
    if (!isOnGuiThread()) return -1;
    if (cbs == nullptr) {
        // [Q4-C1, Q4-R1] Unregister: allow active embedder (`_MODULE_destroy`), host teardown
        // outside a member scope, or synchronous embedder callbacks, but refuse sibling members!
        CurrentMemberInfo cur{};
        if (embedderCallbackDepth_ == 0 && resolveCurrentMember(cur) && embedderActive_
            && cur.opaqueSlot != embedderSlot_) {
            return -1;
        }
        if (embedderActive_) {
            detachEmbedderState(nullptr, nullptr);
        }
        return 0;
    }

    if (cbs->size < sizeof(lcn_form_b_embedder_callbacks_t)) return -1;
    if (embedderActive_) return -1;

    // [Q4-C1, G1222] Non-NULL register_embedder MUST execute synchronously within an authorized
    // trusted-native member's `_MODULE_init` where `resolveCurrentMember()` identifies the caller!
    CurrentMemberInfo cur{};
    if (!resolveCurrentMember(cur) || cur.opaqueSlot == nullptr) return -1;
    if (!embedderPolicy_.isAuthorized(cur.module.c_str(), cur.loadKind, trustedList_)) {
        return -1;
    }

    embedderActive_ = true;
    embedderSlot_ = cur.opaqueSlot;
    embedderSeq_ = cur.memberSeq;
    callbacks_ = *cbs;
    embedderUser_ = user;
    ensureQuitFilterInstalled(callbacks_.on_quit_requested != nullptr);

    // Replay already-live headless views synchronously on the GUI thread [PRESENTATION-PROFILE.md §2.4].
    if (callbacks_.on_surface_registered != nullptr) {
        std::vector<std::uint64_t> liveIds;
        liveIds.reserve(surfacesById_.size());
        for (const auto& [sid, rec] : surfacesById_) {
            if (rec && !rec->withdrawing) liveIds.push_back(sid);
        }
        for (std::uint64_t sid : liveIds) {
            if (!embedderActive_ || callbacks_.on_surface_registered == nullptr) break;
            const auto it = surfacesById_.find(sid);
            if (it == surfacesById_.end() || !it->second || it->second->withdrawing) continue;
            const lcn_form_b_surface_info_t info = fillSurfaceInfo(*it->second);
            ++embedderCallbackDepth_;
            callbacks_.on_surface_registered(embedderUser_, &info);
            --embedderCallbackDepth_;
        }
    }
    return 0;
}

QWidget* FormBSurfaceRegistry::acquireSurface(std::uint64_t surfaceId)
{
    if (!isAuthorizedEmbedderCall()) return nullptr;
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second || it->second->withdrawing || !it->second->widget) {
        return nullptr;
    }
    it->second->holdCount += 1;
    if (it->second->viewBridge) {
        it->second->viewBridge->setSurfaceAttached(true);
    }
    return it->second->widget.data();
}

int FormBSurfaceRegistry::releaseSurface(std::uint64_t surfaceId)
{
    if (!isAuthorizedEmbedderCall()) return -1;
    if (const auto it = surfacesById_.find(surfaceId); it != surfacesById_.end() && it->second) {
        if (it->second->holdCount <= 0) return -1;
        it->second->holdCount -= 1;
        if (it->second->holdCount == 0 && it->second->viewBridge) {
            it->second->viewBridge->setSurfaceAttached(false);
        }
        return 0;
    }

    if (const auto kit = keptEmptyWidgets_.find(surfaceId); kit != keptEmptyWidgets_.end()) {
        if (kit->second.holdCount <= 0) return -1;
        kit->second.holdCount -= 1;
        if (kit->second.holdCount == 0) {
            QPointer<QQuickWidget> w = kit->second.widget;
            keptEmptyWidgets_.erase(kit);

            // If a DeferredDeletion is still waiting to clear this widget's scene, hand off
            // widget deletion to it so we never delete the widget before setSource(QUrl())!
            bool claimedByDeferred = false;
            for (auto& dd : deferredDeletions_) {
                if (dd.keptSurfaceId == surfaceId) {
                    dd.deleteQuickWidget = true;
                    dd.keptSurfaceId = 0;
                    claimedByDeferred = true;
                    break;
                }
            }
            if (!claimedByDeferred && w) {
                if (QThread::currentThread()->loopLevel() <= 1) {
                    w->hide();
                    w->setParent(nullptr);
                    delete w.data();
                } else {
                    DeferredDeletion dd;
                    dd.quickWidget = w;
                    dd.deleteQuickWidget = true;
                    enqueueDeferred(std::move(dd));
                }
            }
        }
        return 0;
    }
    return -1;
}

int FormBSurfaceRegistry::setSurfaceActive(std::uint64_t surfaceId, bool active)
{
    if (!isAuthorizedEmbedderCall()) return -1;
    if (active) {
        const auto it = surfacesById_.find(surfaceId);
        if (it == surfacesById_.end() || !it->second || it->second->withdrawing) return -1;
        if (activeSurfaceId_ != 0u && activeSurfaceId_ != surfaceId) {
            if (const auto prev = surfacesById_.find(activeSurfaceId_); prev != surfacesById_.end() && prev->second) {
                prev->second->active = false;
                if (prev->second->viewBridge) prev->second->viewBridge->setActive(false);
            }
        }
        activeSurfaceId_ = surfaceId;
        it->second->active = true;
        if (it->second->viewBridge) it->second->viewBridge->setActive(true);
        return 0;
    }

    if (surfaceId == 0u) {
        if (activeSurfaceId_ != 0u) {
            if (const auto prev = surfacesById_.find(activeSurfaceId_); prev != surfacesById_.end() && prev->second) {
                prev->second->active = false;
                if (prev->second->viewBridge) prev->second->viewBridge->setActive(false);
            }
            activeSurfaceId_ = 0;
        }
        return 0;
    }
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second) return -1;
    it->second->active = false;
    if (it->second->viewBridge) it->second->viewBridge->setActive(false);
    if (activeSurfaceId_ == surfaceId) activeSurfaceId_ = 0;
    return 0;
}

int FormBSurfaceRegistry::setDensity(const char* density)
{
    if (!isAuthorizedEmbedderCall()) return -1;
    if (density == nullptr) return -1;
    currentDensity_ = QString::fromUtf8(density);
    for (const auto& [_, rec] : surfacesById_) {
        if (rec && rec->viewBridge) {
            rec->viewBridge->setDensity(currentDensity_);
        }
    }
    for (const auto& [_, bridge] : pendingBridges_) {
        if (bridge) bridge->setDensity(currentDensity_);
    }
    return 0;
}

int FormBSurfaceRegistry::replyFilePick(std::uint64_t surfaceId, std::uint64_t reqSeq, bool ok, std::uint64_t pickId,
    const char* name, std::uint64_t fileSize, int fd, const char* errCode, const char* errMessage)
{
    // [Q4-C5, Q4-R1] Wrap fd IMMEDIATELY on entry so every return path (including off-GUI-thread
    // or unauthorized sibling-member refusal) guarantees closing it!
    ScopedFd ownedFd(fd);
    if (!isAuthorizedEmbedderCall()) return -1;
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second || it->second->withdrawing || !it->second->viewBridge) {
        return -1;
    }
    it->second->viewBridge->deliverPickReply(reqSeq, ok, pickId, name != nullptr ? std::string(name) : std::string(),
        fileSize, std::move(ownedFd), errCode != nullptr ? std::string(errCode) : std::string(),
        errMessage != nullptr ? std::string(errMessage) : std::string());
    return 0;
}

int FormBSurfaceRegistry::replyFileSaveStart(std::uint64_t surfaceId, std::uint64_t reqSeq, bool ok,
    std::uint64_t saveId, const char* name, std::uint64_t maxBytes, int pipeWrFd, const char* errCode,
    const char* errMessage)
{
    // [Q4-C5, Q4-R1] Wrap pipeWrFd IMMEDIATELY on entry so every return path (including off-GUI-thread
    // or unauthorized sibling-member refusal) guarantees closing it!
    ScopedFd ownedPipe(pipeWrFd);
    if (!isAuthorizedEmbedderCall()) return -1;
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second || it->second->withdrawing || !it->second->viewBridge) {
        return -1;
    }
    it->second->viewBridge->deliverSaveStartReply(reqSeq, ok, saveId,
        name != nullptr ? std::string(name) : std::string(), maxBytes, std::move(ownedPipe),
        errCode != nullptr ? std::string(errCode) : std::string(),
        errMessage != nullptr ? std::string(errMessage) : std::string());
    return 0;
}

int FormBSurfaceRegistry::replyFileSaveCommit(std::uint64_t surfaceId, std::uint64_t reqSeq, std::uint64_t saveId,
    bool ok, const char* errCode, const char* errMessage)
{
    if (!isAuthorizedEmbedderCall()) return -1;
    const auto it = surfacesById_.find(surfaceId);
    if (it == surfacesById_.end() || !it->second || it->second->withdrawing || !it->second->viewBridge) {
        return -1;
    }
    it->second->viewBridge->deliverSaveCommitReply(reqSeq, saveId, ok,
        errCode != nullptr ? std::string(errCode) : std::string(),
        errMessage != nullptr ? std::string(errMessage) : std::string());
    return 0;
}

void FormBSurfaceRegistry::teardownEmbedder(QWidget* embedderWindow, QQmlEngine* embedderQmlEngine)
{
    if (!isOnGuiThread()) return;
    // [Q4-C1, Q4-R1] Prevent another live member from tearing down the active embedder.
    CurrentMemberInfo cur{};
    if (embedderCallbackDepth_ == 0 && resolveCurrentMember(cur) && embedderActive_
        && cur.opaqueSlot != embedderSlot_) {
        return;
    }
    detachEmbedderState(embedderWindow, embedderQmlEngine);
}

void FormBSurfaceRegistry::onEmbedderEnded(void* memberSlot)
{
    if (!embedderActive_ || embedderSlot_ != memberSlot) return;
    detachEmbedderState(nullptr, nullptr);
}

void FormBSurfaceRegistry::withdrawViewsByMember(void* memberSlot)
{
    if (memberSlot == nullptr) return;
    std::vector<std::uint64_t> ids;
    for (const auto& [sid, rec] : surfacesById_) {
        if (rec && rec->ownerSlot == memberSlot) ids.push_back(sid);
    }
    for (std::uint64_t sid : ids) {
        withdrawSurfaceRecord(sid);
    }
}

void FormBSurfaceRegistry::detachEmbedderState(QWidget* embedderWindow, QQmlEngine* embedderQmlEngine)
{
    // Revised G1109 embedder teardown Step 1: Drop callbacks & mark inactive immediately.
    embedderActive_ = false;
    embedderSlot_ = nullptr;
    embedderSeq_ = 0;
    callbacks_ = {};
    embedderUser_ = nullptr;
    activeSurfaceId_ = 0;
    ensureQuitFilterInstalled(false);

    // Step 2: Close open QDialog / QMenu children of embedderWindow (including `exec()` prompts!),
    // and cancel any active drag if inside a nested loop.
    if (embedderWindow != nullptr) {
        closeWidgetMenusAndDialogs(embedderWindow);
    }
    if (QThread::currentThread()->loopLevel() > 1) {
        QDrag::cancel();
    }

    // Step 3: Detach & hide every active view's QQuickWidget and clear active/holds so views stay
    // initialized and headless when the embedder stops!
    for (const auto& [_, rec] : surfacesById_) {
        if (!rec) continue;
        rec->active = false;
        rec->holdCount = 0;
        if (rec->widget) {
            rec->widget->hide();
            rec->widget->setParent(nullptr);
        }
        if (rec->viewBridge) {
            rec->viewBridge->onEmbedderDetached();
        }
    }

    // Step 4: Release embedder holds on all keptEmptyWidgets and delete them (or defer if nested).
    auto kept = std::move(keptEmptyWidgets_);
    keptEmptyWidgets_.clear();
    for (auto& [sid, entry] : kept) {
        bool claimedByDeferred = false;
        for (auto& dd : deferredDeletions_) {
            if (dd.keptSurfaceId == sid) {
                dd.deleteQuickWidget = true;
                dd.keptSurfaceId = 0;
                claimedByDeferred = true;
                break;
            }
        }
        if (!claimedByDeferred && entry.widget) {
            entry.widget->hide();
            entry.widget->setParent(nullptr);
            if (QThread::currentThread()->loopLevel() <= 1) {
                delete entry.widget.data();
            } else {
                DeferredDeletion dd;
                dd.quickWidget = entry.widget;
                dd.deleteQuickWidget = true;
                enqueueDeferred(std::move(dd));
            }
        }
    }

    // Step 5: Interrupt embedder QML engine (if any).
    if (embedderQmlEngine != nullptr) {
        embedderQmlEngine->setInterrupted(true);
    }

    // Step 6: Delete or defer embedder window + QML engine per revised G1109.
    if (embedderWindow != nullptr || embedderQmlEngine != nullptr) {
        if (embedderWindow != nullptr) {
            embedderWindow->hide();
        }
        if (isSafeToDeleteNow(embedderQmlEngine)) {
            delete embedderWindow;
            delete embedderQmlEngine;
        } else {
            DeferredDeletion dd;
            dd.embedderWidget = embedderWindow;
            dd.embedderEngine = embedderQmlEngine;
            enqueueDeferred(std::move(dd));
        }
    }
}

void FormBSurfaceRegistry::enqueueDeferred(DeferredDeletion item)
{
    deferredDeletions_.push_back(std::move(item));
    if (!deferredTimer_.isActive()) {
        deferredTimer_.start();
    }
}

void FormBSurfaceRegistry::processDeferredDeletions()
{
    if (deferredDeletions_.empty()) {
        deferredTimer_.stop();
        return;
    }

    std::vector<DeferredDeletion> stillPending;
    stillPending.reserve(deferredDeletions_.size());

    auto batch = std::move(deferredDeletions_);
    deferredDeletions_.clear();

    for (auto& dd : batch) {
        const QQmlEngine* checkEngine = dd.engine ? dd.engine.get() : dd.embedderEngine.data();
        if (!isSafeToDeleteNow(checkEngine)) {
            stillPending.push_back(std::move(dd));
            continue;
        }

        // Safe to delete now! Follow strict [Q4-C2] order: setSource(QUrl()) -> delete widget ->
        // reset ViewContext/HostServices/bridge -> reset engine.
        if (dd.quickWidget) {
            dd.quickWidget->hide();
            dd.quickWidget->setParent(nullptr);
            dd.quickWidget->setSource(QUrl());
            if (dd.deleteQuickWidget) {
                delete dd.quickWidget.data();
            }
        }
        dd.viewContext.reset();
        dd.hostServices.reset();
        dd.viewBridge.reset();
        dd.engine.reset();

        if (dd.embedderWidget) {
            dd.embedderWidget->hide();
            delete dd.embedderWidget.data();
        }
        if (dd.embedderEngine) {
            delete dd.embedderEngine.data();
        }
    }

    for (auto& item : stillPending) {
        deferredDeletions_.push_back(std::move(item));
    }
    if (deferredDeletions_.empty()) {
        deferredTimer_.stop();
    } else if (!deferredTimer_.isActive()) {
        deferredTimer_.start();
    }
}

void FormBSurfaceRegistry::drainDeferredDeletions(int maxMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!deferredDeletions_.empty() && timer.elapsed() < maxMs) {
        processDeferredDeletions();
        if (deferredDeletions_.empty()) break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    processDeferredDeletions();
    deferredTimer_.stop();
}

void FormBSurfaceRegistry::ensureQuitFilterInstalled(bool want)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (app == nullptr) return;
    if (want && !quitFilterInstalled_) {
        app->installEventFilter(this);
        quitFilterInstalled_ = true;
    } else if (!want && quitFilterInstalled_) {
        app->removeEventFilter(this);
        quitFilterInstalled_ = false;
    }
}

bool FormBSurfaceRegistry::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == QCoreApplication::instance() && event != nullptr && event->type() == QEvent::Quit) {
        // [Q4-C3] Gate QEvent::Quit interception on `!workerDone` so process shutdown is never
        // blocked once `lcn_group_run` / `lcn_member_run` finishes!
        const bool done = (workerDone_ != nullptr && workerDone_->load(std::memory_order_acquire));
        if (!done && embedderActive_ && callbacks_.on_quit_requested != nullptr) {
            event->ignore();
            ++embedderCallbackDepth_;
            callbacks_.on_quit_requested(embedderUser_);
            --embedderCallbackDepth_;
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

std::uint64_t FormBSurfaceRegistry::surfaceIdForKey(const ViewInstanceKey& key) const
{
    const auto it = surfaceIdByKey_.find(key);
    return it != surfaceIdByKey_.end() ? it->second : 0u;
}

QQmlEngine* FormBSurfaceRegistry::surfaceEngineForTesting(std::uint64_t surfaceId) const
{
    const auto it = surfacesById_.find(surfaceId);
    return (it != surfacesById_.end() && it->second) ? it->second->engine.get() : nullptr;
}

FormBViewBridge* FormBSurfaceRegistry::surfaceBridgeForTesting(std::uint64_t surfaceId) const
{
    const auto it = surfacesById_.find(surfaceId);
    return (it != surfacesById_.end() && it->second) ? it->second->viewBridge.get() : nullptr;
}

QQuickWidget* FormBSurfaceRegistry::keptEmptyWidgetForTesting(std::uint64_t surfaceId) const
{
    const auto it = keptEmptyWidgets_.find(surfaceId);
    return it != keptEmptyWidgets_.end() ? it->second.widget.data() : nullptr;
}

}  // namespace lcn::qt_host

extern "C" __attribute__((visibility("default"))) const lcn_form_b_host_v1_t* lcn_form_b_host_v1(void)
{
    if (lcn::qt_host::g_activeFormBRegistry == nullptr) return nullptr;
    return lcn::qt_host::g_activeFormBRegistry->table();
}
