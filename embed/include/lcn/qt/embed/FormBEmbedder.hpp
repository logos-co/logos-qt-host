#pragma once
// FormBEmbedder.hpp: cross-platform (Linux + macOS) Form B shared-host embedder API in
// `LcnQt::embed` [PRESENTATION-PROFILE.md §5-§8; G1223, G1226; Q4-C1, Q4-C5].
//
// CRITICAL SINGLE-IMAGE INVARIANT [Q3-C4]:
//   Uses ONLY `LcnQt::guard_headers`, `lcn_form_b_host_v1()`, and `lcn_trusted_qt_host_v1()` —
//   NEVER links static `LcnQt::guard` or `LcnQt::guard_widgets`!

#include "lcn/form_b_host.h"
#include "lcn/qt/embed/FormAFileService.hpp"
#include "lcn/trusted_qt_host.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

class QDialog;
class QQmlEngine;
class QWidget;

namespace lcn::qt::embed {

struct FormBSurfaceMetadata {
    std::uint64_t surfaceId = 0;
    std::uint64_t memberSeq = 0;
    QString moduleName;
    QString instanceId;
    QString resourceFolder;
    QString entryPath;
    QString title;
    QString iconPath;
};

// Move-only RAII hold over a mounted Form B view `QWidget*` (`QQuickWidget*`).
// Calling `release()` (or letting the handle destruct) detaches the widget from any parent layout
// and releases the hold via `lcn_form_b_host_v1_t::release_surface`.
class FormBSurfaceHandle final {
public:
    FormBSurfaceHandle() = default;
    FormBSurfaceHandle(const lcn_form_b_host_v1_t* host, FormBSurfaceMetadata meta, QWidget* widget,
        std::shared_ptr<const bool> sessionAlive = {});
    ~FormBSurfaceHandle();

    FormBSurfaceHandle(const FormBSurfaceHandle&) = delete;
    FormBSurfaceHandle& operator=(const FormBSurfaceHandle&) = delete;
    FormBSurfaceHandle(FormBSurfaceHandle&& other) noexcept;
    FormBSurfaceHandle& operator=(FormBSurfaceHandle&& other) noexcept;

    bool isValid() const noexcept
    {
        return host_ != nullptr && meta_.surfaceId != 0u && widget_ != nullptr && (!sessionAlive_ || *sessionAlive_);
    }
    std::uint64_t surfaceId() const noexcept { return meta_.surfaceId; }
    const FormBSurfaceMetadata& metadata() const noexcept { return meta_; }
    QString moduleName() const { return meta_.moduleName; }
    QString instanceId() const { return meta_.instanceId; }
    QString title() const { return meta_.title; }
    QString iconPath() const { return meta_.iconPath; }
    QWidget* widget() const noexcept { return widget_.data(); }

    void release();

private:
    const lcn_form_b_host_v1_t* host_ = nullptr;
    FormBSurfaceMetadata meta_;
    QPointer<QWidget> widget_;
    std::shared_ptr<const bool> sessionAlive_;
};

struct FormBEmbedderOptions {
    const lcn_form_b_host_v1_t* formBHost = nullptr;       // Optional override (default: `lcn_form_b_host_v1()`)
    const lcn_trusted_qt_host_v1_t* trustedHost = nullptr; // Optional override (default: `lcn_trusted_qt_host_v1()`)
    FormAFileServiceOptions fileServiceOptions;
    bool interceptQuit = false;  // If true, registers `on_quit_requested` -> `quitRequested`
};

class FormBEmbedder final : public QObject {
    Q_OBJECT

public:
    explicit FormBEmbedder(FormBEmbedderOptions options = {},
        std::unique_ptr<IFormAFileDialogProvider> dialogProvider = nullptr, QObject* parent = nullptr);
    ~FormBEmbedder() override;

    FormBEmbedder(const FormBEmbedder&) = delete;
    FormBEmbedder& operator=(const FormBEmbedder&) = delete;

    // Registers this embedder with `lcn_form_b_host_v1()` synchronously inside `_MODULE_init`
    // [G1222, Q4-C1]. Already-live views are replayed via `viewRegistered` before `start()` returns.
    bool start();

    // Unregisters this embedder without tearing down a specific main window.
    void stop();

    bool isRunning() const noexcept { return registered_; }

    // Acquires an RAII hold on `surfaceId`. Returns invalid handle if unknown or withdrawing.
    FormBSurfaceHandle acquireSurface(std::uint64_t surfaceId);

    // Sets the authoritative active Form B view (also updates `FormAFileService` active-view gate).
    bool setActiveView(std::uint64_t surfaceId);
    void clearActiveView();

    // Propagates density across all mounted Form B views.
    bool setDensity(const QString& density);

    // Forwards `trust_dialog` through `lcn_trusted_qt_host_v1()` (single-image `LcnQt::guard_widgets`).
    QObject* wrapTrustedDialog(QDialog* dialog) const;

    // Runs revised `G1109` embedder teardown during `_MODULE_destroy`.
    void teardownWindow(QWidget* mainWindow, QQmlEngine* embedderEngine = nullptr);

    FormAFileService* fileService() const noexcept { return fileService_.get(); }
    std::optional<FormBSurfaceMetadata> surfaceInfo(std::uint64_t surfaceId) const;

signals:
    void viewRegistered(const lcn::qt::embed::FormBSurfaceMetadata& info);
    // Emitted directly and synchronously on the Qt GUI thread during G1109 withdraw:
    // connected slots MUST release their `FormBSurfaceHandle` synchronously!
    void viewWithdrawing(quint64 surfaceId);
    void quitRequested();

private:
    static QString viewKeyFor(std::uint64_t surfaceId);
    void handleSurfaceRegistered(const lcn_form_b_surface_info_t* info);
    void handleSurfaceWithdraw(const lcn_form_b_surface_info_t* info);
    void handleFilePickReq(std::uint64_t surfaceId, std::uint64_t reqSeq, const char* title,
        const lcn_form_b_file_filter_t* filters, std::size_t filterCount);
    void handleFilePickClose(std::uint64_t surfaceId, std::uint64_t pickId);
    void handleFileSaveReq(std::uint64_t surfaceId, std::uint64_t reqSeq, const char* title, const char* suggestedName,
        const lcn_form_b_file_filter_t* filters, std::size_t filterCount);
    void handleFileSaveDone(
        std::uint64_t surfaceId, std::uint64_t reqSeq, std::uint64_t saveId, std::uint64_t totalBytes);
    void handleFileSaveFailed(std::uint64_t surfaceId, std::uint64_t saveId);
    void handleQuitRequested();

    void dispatchFileReply(
        std::uint64_t surfaceId, const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd);

    const lcn_form_b_host_v1_t* formBHost_ = nullptr;
    const lcn_trusted_qt_host_v1_t* trustedHost_ = nullptr;
    bool interceptQuit_ = false;
    bool registered_ = false;
    std::shared_ptr<bool> sessionAlive_;

    std::unique_ptr<FormAFileService> fileService_;
    std::map<std::uint64_t, FormBSurfaceMetadata> surfaces_;
};

}  // namespace lcn::qt::embed
