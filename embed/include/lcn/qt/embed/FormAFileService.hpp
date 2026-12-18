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

namespace lcn::qt::embed {

struct FileDialogResult {
    bool cancelled = false;
    QString selectedPath;
    QString errorCode;    // Optional explicit protocol error code (e.g. "unavailable")
    QString errorMessage; // One-line human-readable error message
};

// Pluggable file dialog provider. Default implementation uses `QFileDialog` wrapped with
// `hostTable->trust_dialog` (when available). Tests inject deterministic non-blocking providers.
class IFormAFileDialogProvider {
public:
    virtual ~IFormAFileDialogProvider() = default;
    virtual FileDialogResult runPickDialog(const QString& title, const std::vector<lcn::qt_host::FileFilter>& filters)
        = 0;
    virtual FileDialogResult runSaveDialog(
        const QString& title, const QString& suggestedName, const std::vector<lcn::qt_host::FileFilter>& filters)
        = 0;
};

struct FormAFileServiceOptions {
    QString saveRecordsPath; // Path for atomic crash-recovery SaveRecords file (empty disables disk persistence)
    QString tempPrefix = QStringLiteral("lcn");
    QString deploymentToken = QStringLiteral("form-a");
    std::uint64_t maxSaveBytes = lcn::qt_host::kFormAMaxSaveBytes; // Default 64 GiB
    int saveIdleTimeoutMs = 30000;                                 // Default 30 s without pipe progress
    const lcn_trusted_qt_host_v1_t* hostTable = nullptr;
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
    void setActiveView(const QString& viewKey);
    QString activeView() const;

  // Protocol handlers (Qt GUI thread only).
    void handlePickReq(const QString& viewKey, const lcn::qt_host::ChannelMessage& req, FormAFileReplyFn replyFn);
    void handlePickClose(const QString& viewKey, std::uint64_t pickId);

    void handleSaveReq(
        const QString& viewKey, const lcn::qt_host::ChannelMessage& req, const FormAFileReplyFn& replyFn);
    void handleSaveDone(const QString& viewKey, const lcn::qt_host::ChannelMessage& req, FormAFileReplyFn replyFn);
    void handleSaveFailed(const QString& viewKey, std::uint64_t saveId);

  // Cancels all open picks and in-flight saves for a withdrawing/disconnected view.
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
