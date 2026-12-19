#include "lcn/qt/embed/FormBEmbedder.hpp"

#include <QDialog>
#include <QWidget>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <utility>
#include <vector>

namespace lcn::qt::embed {
namespace {

const lcn_form_b_host_v1_t* resolveGlobalFormBHost()
{
    using Fn = const lcn_form_b_host_v1_t* (*)();
#if defined(_WIN32)
    HMODULE exe = ::GetModuleHandleW(nullptr);
    if (exe == nullptr) return nullptr;
    FARPROC sym = ::GetProcAddress(exe, "lcn_form_b_host_v1");
    if (sym == nullptr) return nullptr;
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(sym))();
#else
    void* sym = ::dlsym(RTLD_DEFAULT, "lcn_form_b_host_v1");
    if (sym == nullptr) return nullptr;
    return reinterpret_cast<Fn>(sym)();
#endif
}

const lcn_trusted_qt_host_v1_t* resolveGlobalTrustedHost()
{
    using Fn = const lcn_trusted_qt_host_v1_t* (*)();
#if defined(_WIN32)
    HMODULE exe = ::GetModuleHandleW(nullptr);
    if (exe == nullptr) return nullptr;
    FARPROC sym = ::GetProcAddress(exe, "lcn_trusted_qt_host_v1");
    if (sym == nullptr) return nullptr;
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(sym))();
#else
    void* sym = ::dlsym(RTLD_DEFAULT, "lcn_trusted_qt_host_v1");
    if (sym == nullptr) return nullptr;
    return reinterpret_cast<Fn>(sym)();
#endif
}

std::vector<lcn::qt_host::FileFilter> convertCFilters(const lcn_form_b_file_filter_t* filters, std::size_t count)
{
    std::vector<lcn::qt_host::FileFilter> out;
    if (filters == nullptr || count == 0u) return out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        lcn::qt_host::FileFilter ff;
        if (filters[i].name != nullptr) ff.name = filters[i].name;
        if (filters[i].patterns != nullptr) {
            for (std::size_t j = 0; j < filters[i].pattern_count; ++j) {
                if (filters[i].patterns[j] != nullptr) ff.patterns.emplace_back(filters[i].patterns[j]);
            }
        }
        out.push_back(std::move(ff));
    }
    return out;
}

}  // namespace

FormBSurfaceHandle::FormBSurfaceHandle(const lcn_form_b_host_v1_t* host, FormBSurfaceMetadata meta, QWidget* widget,
    std::shared_ptr<const bool> sessionAlive)
    : host_(host),
      meta_(std::move(meta)),
      widget_(widget),
      sessionAlive_(std::move(sessionAlive))
{
}

FormBSurfaceHandle::~FormBSurfaceHandle() { release(); }

FormBSurfaceHandle::FormBSurfaceHandle(FormBSurfaceHandle&& other) noexcept
    : host_(other.host_),
      meta_(std::move(other.meta_)),
      widget_(std::move(other.widget_)),
      sessionAlive_(std::move(other.sessionAlive_))
{
    other.host_ = nullptr;
    other.meta_ = {};
    other.widget_.clear();
    other.sessionAlive_.reset();
}

FormBSurfaceHandle& FormBSurfaceHandle::operator=(FormBSurfaceHandle&& other) noexcept
{
    if (this != &other) {
        release();
        host_ = other.host_;
        meta_ = std::move(other.meta_);
        widget_ = other.widget_;
        sessionAlive_ = std::move(other.sessionAlive_);
        other.host_ = nullptr;
        other.meta_ = {};
        other.widget_.clear();
        other.sessionAlive_.reset();
    }
    return *this;
}

void FormBSurfaceHandle::release()
{
    // [Q4-R2] If this handle outlived the embedder registration session that acquired it, NEVER
    // call `release_surface` or hide/unparent `widget_` (a re-joined embedder may own it now!).
    if (sessionAlive_ && !(*sessionAlive_)) {
        widget_.clear();
        host_ = nullptr;
        meta_ = {};
        sessionAlive_.reset();
        return;
    }

    int rc = -1;
    if (host_ != nullptr && host_->release_surface != nullptr && meta_.surfaceId != 0u) {
        rc = host_->release_surface(host_->host_ctx, meta_.surfaceId);
    }
    if (rc == 0 && widget_) {
        widget_->hide();
        widget_->setParent(nullptr);
    }
    widget_.clear();
    host_ = nullptr;
    meta_ = {};
    sessionAlive_.reset();
}

FormBEmbedder::FormBEmbedder(
    FormBEmbedderOptions options, std::unique_ptr<IFormAFileDialogProvider> dialogProvider, QObject* parent)
    : QObject(parent),
      formBHost_(options.formBHost != nullptr ? options.formBHost : resolveGlobalFormBHost()),
      trustedHost_(options.trustedHost != nullptr ? options.trustedHost : resolveGlobalTrustedHost()),
      interceptQuit_(options.interceptQuit)
{
    if (options.fileServiceOptions.hostTable == nullptr) {
        options.fileServiceOptions.hostTable = trustedHost_;
    }
    if (options.fileServiceOptions.deploymentToken == QLatin1String("form-a")) {
        options.fileServiceOptions.deploymentToken = QStringLiteral("form-b");
    }
    fileService_
        = std::make_unique<FormAFileService>(std::move(options.fileServiceOptions), std::move(dialogProvider), this);
}

FormBEmbedder::~FormBEmbedder() { stop(); }

QString FormBEmbedder::viewKeyFor(std::uint64_t surfaceId)
{
    return QStringLiteral("surface:%1").arg(static_cast<qulonglong>(surfaceId));
}

bool FormBEmbedder::start()
{
    if (registered_) return true;
    if (formBHost_ == nullptr || formBHost_->register_embedder == nullptr) return false;

    lcn_form_b_embedder_callbacks_t cbs{};
    cbs.size = sizeof(cbs);
    cbs.on_surface_registered = [](void* u, const lcn_form_b_surface_info_t* info) {
        static_cast<FormBEmbedder*>(u)->handleSurfaceRegistered(info);
    };
    cbs.on_surface_withdraw = [](void* u, const lcn_form_b_surface_info_t* info) {
        static_cast<FormBEmbedder*>(u)->handleSurfaceWithdraw(info);
    };
    cbs.on_file_pick_req
        = [](void* u, uint64_t sid, uint64_t seq, const char* title, const lcn_form_b_file_filter_t* filters,
              size_t n) { static_cast<FormBEmbedder*>(u)->handleFilePickReq(sid, seq, title, filters, n); };
    cbs.on_file_pick_close = [](void* u, uint64_t sid, uint64_t pickId) {
        static_cast<FormBEmbedder*>(u)->handleFilePickClose(sid, pickId);
    };
    cbs.on_file_save_req = [](void* u, uint64_t sid, uint64_t seq, const char* title, const char* name,
                               const lcn_form_b_file_filter_t* filters, size_t n) {
        static_cast<FormBEmbedder*>(u)->handleFileSaveReq(sid, seq, title, name, filters, n);
    };
    cbs.on_file_save_done = [](void* u, uint64_t sid, uint64_t seq, uint64_t saveId, uint64_t totalBytes) {
        static_cast<FormBEmbedder*>(u)->handleFileSaveDone(sid, seq, saveId, totalBytes);
    };
    cbs.on_file_save_failed = [](void* u, uint64_t sid, uint64_t saveId) {
        static_cast<FormBEmbedder*>(u)->handleFileSaveFailed(sid, saveId);
    };
    cbs.on_quit_requested = interceptQuit_ ? [](void* u) { static_cast<FormBEmbedder*>(u)->handleQuitRequested(); }
                                           : static_cast<void (*)(void*)>(nullptr);

    if (formBHost_->register_embedder(formBHost_->host_ctx, &cbs, this) != 0) {
        return false;
    }
    registered_ = true;
    sessionAlive_ = std::make_shared<bool>(true);
    return true;
}

void FormBEmbedder::stop()
{
    if (!registered_) return;
    registered_ = false;
    if (sessionAlive_) {
        *sessionAlive_ = false;
        sessionAlive_.reset();
    }
    if (fileService_) {
        for (const auto& [sid, _] : surfaces_) {
            fileService_->cancelViewOperations(viewKeyFor(sid));
        }
    }
    if (formBHost_ != nullptr && formBHost_->register_embedder != nullptr) {
        (void)formBHost_->register_embedder(formBHost_->host_ctx, nullptr, nullptr);
    }
    surfaces_.clear();
}

FormBSurfaceHandle FormBEmbedder::acquireSurface(std::uint64_t surfaceId)
{
    if (!registered_ || formBHost_ == nullptr || formBHost_->acquire_surface == nullptr) return {};
    const auto it = surfaces_.find(surfaceId);
    if (it == surfaces_.end()) return {};
    auto* widget = static_cast<QWidget*>(formBHost_->acquire_surface(formBHost_->host_ctx, surfaceId));
    if (widget == nullptr) return {};
    return FormBSurfaceHandle(formBHost_, it->second, widget, sessionAlive_);
}

bool FormBEmbedder::setActiveView(std::uint64_t surfaceId)
{
    if (!registered_ || formBHost_ == nullptr || formBHost_->set_surface_active == nullptr) return false;
    if (formBHost_->set_surface_active(formBHost_->host_ctx, surfaceId, 1) != 0) return false;
    if (fileService_) {
        fileService_->setActiveView(viewKeyFor(surfaceId));
    }
    return true;
}

void FormBEmbedder::clearActiveView()
{
    if (fileService_) {
        fileService_->setActiveView(QString());
    }
    if (registered_ && formBHost_ != nullptr && formBHost_->set_surface_active != nullptr) {
        (void)formBHost_->set_surface_active(formBHost_->host_ctx, 0, 0);
    }
}

bool FormBEmbedder::setDensity(const QString& density)
{
    if (formBHost_ == nullptr || formBHost_->set_density == nullptr) return false;
    const QByteArray utf8 = density.toUtf8();
    return formBHost_->set_density(formBHost_->host_ctx, utf8.constData()) == 0;
}

QObject* FormBEmbedder::wrapTrustedDialog(QDialog* dialog) const
{
    if (trustedHost_ == nullptr || trustedHost_->trust_dialog == nullptr || dialog == nullptr) return nullptr;
    return static_cast<QObject*>(trustedHost_->trust_dialog(trustedHost_->host_ctx, static_cast<void*>(dialog)));
}

void FormBEmbedder::teardownWindow(QWidget* mainWindow, QQmlEngine* embedderEngine)
{
    registered_ = false;
    if (sessionAlive_) {
        *sessionAlive_ = false;
        sessionAlive_.reset();
    }
    if (fileService_) {
        for (const auto& [sid, _] : surfaces_) {
            fileService_->cancelViewOperations(viewKeyFor(sid));
        }
    }
    surfaces_.clear();
    if (formBHost_ != nullptr && formBHost_->teardown_embedder != nullptr) {
        formBHost_->teardown_embedder(
            formBHost_->host_ctx, static_cast<void*>(mainWindow), static_cast<void*>(embedderEngine));
    }
}

std::optional<FormBSurfaceMetadata> FormBEmbedder::surfaceInfo(std::uint64_t surfaceId) const
{
    const auto it = surfaces_.find(surfaceId);
    if (it == surfaces_.end()) return std::nullopt;
    return it->second;
}

void FormBEmbedder::handleSurfaceRegistered(const lcn_form_b_surface_info_t* info)
{
    if (info == nullptr || info->surface_id == 0u) return;
    FormBSurfaceMetadata meta;
    meta.surfaceId = info->surface_id;
    meta.memberSeq = info->member_seq;
    meta.moduleName = info->module_name != nullptr ? QString::fromUtf8(info->module_name) : QString();
    meta.instanceId = info->instance_id != nullptr ? QString::fromUtf8(info->instance_id) : QString();
    meta.resourceFolder = info->resource_folder != nullptr ? QString::fromUtf8(info->resource_folder) : QString();
    meta.entryPath = info->entry_path != nullptr ? QString::fromUtf8(info->entry_path) : QString();
    meta.title = info->title != nullptr ? QString::fromUtf8(info->title) : QString();
    meta.iconPath = info->icon_path != nullptr ? QString::fromUtf8(info->icon_path) : QString();
    surfaces_[meta.surfaceId] = meta;
    emit viewRegistered(meta);
}

void FormBEmbedder::handleSurfaceWithdraw(const lcn_form_b_surface_info_t* info)
{
    if (info == nullptr || info->surface_id == 0u) return;
    const std::uint64_t sid = info->surface_id;
    if (fileService_) {
        fileService_->cancelViewOperations(viewKeyFor(sid));
    }
    emit viewWithdrawing(sid);
    surfaces_.erase(sid);
}

void FormBEmbedder::handleFilePickReq(std::uint64_t surfaceId, std::uint64_t reqSeq, const char* title,
    const lcn_form_b_file_filter_t* filters, std::size_t filterCount)
{
    const auto it = surfaces_.find(surfaceId);
    if (it == surfaces_.end() || !fileService_) {
        if (formBHost_ != nullptr && formBHost_->reply_file_pick != nullptr) {
            (void)formBHost_->reply_file_pick(
                formBHost_->host_ctx, surfaceId, reqSeq, 0, 0, nullptr, 0, -1, "unavailable", "unknown surface");
        }
        return;
    }
    lcn::qt_host::ChannelMessage req;
    req.kind = lcn::qt_host::ChannelMsgKind::PickReq;
    req.seq = reqSeq;
    req.title = title != nullptr ? std::string(title) : std::string();
    req.filters = convertCFilters(filters, filterCount);

    QPointer<FormBEmbedder> self(this);
    fileService_->handlePickReq(viewKeyFor(surfaceId), it->second.moduleName, it->second.instanceId, req,
        [self, surfaceId](const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd) {
            if (!self) return;
            self->dispatchFileReply(surfaceId, msg, std::move(attachedFd));
        });
}

void FormBEmbedder::handleFilePickClose(std::uint64_t surfaceId, std::uint64_t pickId)
{
    if (fileService_) {
        fileService_->handlePickClose(viewKeyFor(surfaceId), pickId);
    }
}

void FormBEmbedder::handleFileSaveReq(std::uint64_t surfaceId, std::uint64_t reqSeq, const char* title,
    const char* suggestedName, const lcn_form_b_file_filter_t* filters, std::size_t filterCount)
{
    const auto it = surfaces_.find(surfaceId);
    if (it == surfaces_.end() || !fileService_) {
        if (formBHost_ != nullptr && formBHost_->reply_file_save_start != nullptr) {
            (void)formBHost_->reply_file_save_start(
                formBHost_->host_ctx, surfaceId, reqSeq, 0, 0, nullptr, 0, -1, "unavailable", "unknown surface");
        }
        return;
    }
    lcn::qt_host::ChannelMessage req;
    req.kind = lcn::qt_host::ChannelMsgKind::SaveReq;
    req.seq = reqSeq;
    req.title = title != nullptr ? std::string(title) : std::string();
    req.name = suggestedName != nullptr ? std::string(suggestedName) : std::string();
    req.filters = convertCFilters(filters, filterCount);

    QPointer<FormBEmbedder> self(this);
    fileService_->handleSaveReq(viewKeyFor(surfaceId), it->second.moduleName, it->second.instanceId, req,
        [self, surfaceId](const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd) {
            if (!self) return;
            self->dispatchFileReply(surfaceId, msg, std::move(attachedFd));
        });
}

void FormBEmbedder::handleFileSaveDone(
    std::uint64_t surfaceId, std::uint64_t reqSeq, std::uint64_t saveId, std::uint64_t totalBytes)
{
    if (!fileService_) return;
    lcn::qt_host::ChannelMessage req;
    req.kind = lcn::qt_host::ChannelMsgKind::SaveDone;
    req.seq = reqSeq;
    req.id = saveId;
    req.bytes = totalBytes;

    QPointer<FormBEmbedder> self(this);
    fileService_->handleSaveDone(viewKeyFor(surfaceId), req,
        [self, surfaceId](const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd) {
            if (!self) return;
            self->dispatchFileReply(surfaceId, msg, std::move(attachedFd));
        });
}

void FormBEmbedder::handleFileSaveFailed(std::uint64_t surfaceId, std::uint64_t saveId)
{
    if (fileService_) {
        fileService_->handleSaveFailed(viewKeyFor(surfaceId), saveId);
    }
}

void FormBEmbedder::handleQuitRequested() { emit quitRequested(); }

void FormBEmbedder::dispatchFileReply(
    std::uint64_t surfaceId, const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd)
{
    if (formBHost_ == nullptr) return;
    switch (msg.kind) {
    case lcn::qt_host::ChannelMsgKind::PickOk:
        if (formBHost_->reply_file_pick != nullptr) {
            // [Q4-C5] Transfer fd ownership cleanly via `attachedFd.release()`!
            (void)formBHost_->reply_file_pick(formBHost_->host_ctx, surfaceId, msg.seq, 1, msg.id, msg.name.c_str(),
                msg.size, attachedFd.release(), nullptr, nullptr);
        }
        break;
    case lcn::qt_host::ChannelMsgKind::PickErr:
        if (formBHost_->reply_file_pick != nullptr) {
            (void)formBHost_->reply_file_pick(
                formBHost_->host_ctx, surfaceId, msg.seq, 0, 0, nullptr, 0, -1, msg.code.c_str(), msg.message.c_str());
        }
        break;
    case lcn::qt_host::ChannelMsgKind::SaveOk:
        if (formBHost_->reply_file_save_start != nullptr) {
            // [Q4-C5] Transfer pipe write-end fd ownership cleanly via `attachedFd.release()`!
            (void)formBHost_->reply_file_save_start(formBHost_->host_ctx, surfaceId, msg.seq, 1, msg.id,
                msg.name.c_str(), msg.maxBytes, attachedFd.release(), nullptr, nullptr);
        }
        break;
    case lcn::qt_host::ChannelMsgKind::SaveErr:
        if (formBHost_->reply_file_save_start != nullptr) {
            (void)formBHost_->reply_file_save_start(
                formBHost_->host_ctx, surfaceId, msg.seq, 0, 0, nullptr, 0, -1, msg.code.c_str(), msg.message.c_str());
        }
        break;
    case lcn::qt_host::ChannelMsgKind::SaveCommitOk:
        if (formBHost_->reply_file_save_commit != nullptr) {
            (void)formBHost_->reply_file_save_commit(
                formBHost_->host_ctx, surfaceId, msg.seq, msg.id, 1, nullptr, nullptr);
        }
        break;
    case lcn::qt_host::ChannelMsgKind::SaveCommitErr:
        if (formBHost_->reply_file_save_commit != nullptr) {
            (void)formBHost_->reply_file_save_commit(
                formBHost_->host_ctx, surfaceId, msg.seq, msg.id, 0, msg.code.c_str(), msg.message.c_str());
        }
        break;
    default:
        break;
    }
}

}  // namespace lcn::qt::embed
