#pragma once
// FormAFileService.hpp: Linux Form A embedder-side §8 file pick & atomic pipe-backed save service
// [PRESENTATION-PROFILE.md §8; G1188; Q3-C5].
//
// Security invariants:
//   - Pick (§8.2): active-view gated, busy gated, max 8 open pick fds per view (tracked by ID set
//     so forged `pick_close` cannot underflow), off-GUI-thread `open(O_RDONLY | O_NOFOLLOW |
//     O_CLOEXEC)` + `fstat` `S_ISREG` verification.
//   - Save (§8.3, Q3-C5): `dirFd`-anchored (`open(O_RDONLY | O_DIRECTORY | O_CLOEXEC)`,
//     `openat(O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)`, `fstat` + `fstatat(AT_SYMLINK_NOFOLLOW)`
//     `(dev, ino, S_ISREG, nlink == 1)` check, `fsync(tempFd)` -> `close` -> `renameat` ->
//     `fsync(dirFd)`), atomic `SaveRecords` persisted pre-`openat` (`pending`) and post-`fstat`
//     (`(dev, ino)`) with matched-only `cleanupAtStart()`, bounded worker pipe drain with exact
//     byte count & trailing-byte `size-mismatch` check, and guaranteed matched `unlinkat` cleanup.

#include "ChannelWire.hpp"
#include "lcn/trusted_qt_host.h"

#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class QWidget;

namespace lcn::qt::embed {

struct FileDialogResult {
    bool cancelled = false;
    QString selectedPath;
    QString errorCode;    // Optional explicit protocol error code (e.g. "unavailable")
    QString errorMessage; // One-line human-readable error message
};

using FileDialogDoneFn = std::function<void(const FileDialogResult& result)>;

// Formats a §8 file dialog window title that unambiguously separates the authenticated caller
// identity `(moduleName, instanceId)` from the untrusted view-supplied `appTitle`
// [SPEC BCP §5.4 l.386; PRESENTATION-PROFILE.md §8.1 l.414-415].
QString formatFormAFileDialogTitle(
    const QString& moduleName, const QString& instanceId, bool isSave, const QString& appTitle);

// Asynchronous, non-blocking pluggable file dialog provider [PRESENTATION-PROFILE.md §6 l.203-204].
// Default implementation uses heap-allocated `QFileDialog::open()` (never `exec()`) wrapped with
// `hostTable->trust_dialog` (when available), on Linux always Qt's own dialog. Tests inject deterministic non-blocking
// providers.
class IFormAFileDialogProvider {
public:
    virtual ~IFormAFileDialogProvider() = default;
    virtual void startPickDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const std::vector<lcn::qt_host::FileFilter>& filters, FileDialogDoneFn onDone)
        = 0;
    virtual void startSaveDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const QString& suggestedName, const std::vector<lcn::qt_host::FileFilter>& filters, FileDialogDoneFn onDone)
        = 0;
    virtual void cancelActiveDialog() = 0;
};

// Whether the system draws the file dialogs where it can, or always Qt. Not on Linux: which desktop's dialog came up
// there would hang on names in the environment, and none of them can be held to §7.6.
#if defined(__linux__)
inline constexpr bool kSystemDialogs = false;
#else
inline constexpr bool kSystemDialogs = true;
#endif

struct FormAFileServiceOptions {
    QString saveRecordsPath; // Path for atomic crash-recovery SaveRecords file (empty disables disk persistence)
    QString deploymentToken = QStringLiteral("form-a");
    std::uint64_t maxSaveBytes = lcn::qt_host::kFormAMaxSaveBytes; // Default 64 GiB
    int saveIdleTimeoutMs = 30000;                                 // Default 30 s without pipe progress
    const lcn_trusted_qt_host_v1_t* hostTable = nullptr;
    QWidget* parentWindow = nullptr; // Optional embedder window for Qt::WindowModal file dialogs [§7.6]
    bool systemDialogs = kSystemDialogs;
};

// Callback invoked on the Qt GUI thread to send a Form A protocol reply (with optional fd) back
// to the requesting view.
using FormAFileReplyFn
    = std::function<void(const lcn::qt_host::ChannelMessage& msg, lcn::qt_host::ScopedFd attachedFd)>;

class FormAFileService final : public QObject {
    Q_OBJECT

public:
    explicit FormAFileService(FormAFileServiceOptions options = {},
        std::unique_ptr<IFormAFileDialogProvider> dialogProvider = nullptr, QObject* parent = nullptr);
    ~FormAFileService() override;

    FormAFileService(const FormAFileService&) = delete;
    FormAFileService& operator=(const FormAFileService&) = delete;

  // Sweeps stale temp files recorded in `saveRecordsPath` from a prior crash, unlinking ONLY
  // files that match every safety check (`S_ISREG`, `nlink == 1`, `uid == geteuid()`, basename
  // pattern, and either matching `(dev, ino)` or `pending && st_size == 0`) [Q3-C5].
  // Returns the number of stale temp files unlinked.
    int cleanupAtStart();

  // Sets which view is currently active (eligible to open pick/save dialogs).
  // If another view currently owns an open async file dialog, that dialog is cancelled immediately.
    void setActiveView(const QString& viewKey);
    QString activeView() const;

  // Protocol handlers (Qt GUI thread only). `moduleName` and `instanceId` MUST be the view's
  // authenticated identity from C2's `on_channel` callback [PRESENTATION-PROFILE.md §8.1].
    void handlePickReq(const QString& viewKey, const QString& moduleName, const QString& instanceId,
        const lcn::qt_host::ChannelMessage& req, FormAFileReplyFn replyFn);
    void handlePickClose(const QString& viewKey, std::uint64_t pickId);

    void handleSaveReq(const QString& viewKey, const QString& moduleName, const QString& instanceId,
        const lcn::qt_host::ChannelMessage& req, FormAFileReplyFn replyFn);
    void handleSaveDone(const QString& viewKey, const lcn::qt_host::ChannelMessage& req, FormAFileReplyFn replyFn);
    void handleSaveFailed(const QString& viewKey, std::uint64_t saveId);

  // Cancels all open dialogs, picks, and in-flight saves for a withdrawing/disconnected view.
    void cancelViewOperations(const QString& viewKey);

  // Inspection helpers for tests.
    std::size_t openPickCount(const QString& viewKey) const;
    std::size_t activeSaveCount(const QString& viewKey) const;
    bool isDialogBusy() const noexcept;

signals:
    void dialogBusyChanged(bool busy);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace lcn::qt::embed
