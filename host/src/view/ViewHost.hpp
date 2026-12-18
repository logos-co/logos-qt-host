#pragma once
// ViewHost.hpp: `Logos.View 1.0` `Host` (`active`, `density`, `pickFile`, `saveFile`,
// `imageSource`, `releaseImage`), `ViewFile`, `ViewSaveTarget`, and the virtual `HostServices`
// interface wired to Form A (`FormAViewHost`) and Q4's Form B registry [B2-C1, O4].
//
// NOTE: `PromptField` / `PromptRequest` / `HostServices::prompt` are intentionally absent (`O4`):
// views NEVER initiate secret prompts; backends call `consent_prompt` over a local Runtime route.

#include "RouteSession.hpp"

#include <QJSValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>

class QQmlEngine;

namespace lcn::qt_host::view {

class ViewContext;

inline constexpr std::size_t kMaxOpenReadFiles = 8u;

struct HostFileFilter {
    QString name;          // one-line plain text (CONSENT-PROMPT.md §2.2), 1..64 bytes
    QStringList patterns;  // 1..8 of `*.` + 1..16 [A-Za-z0-9]
};

struct PickRequest {
    QString title;  // optional; when present, one-line plain text, 1..128 bytes
    QList<HostFileFilter> filters;
};

struct SaveRequest {
    QString title;  // optional; when present, one-line plain text, 1..128 bytes
    QString name;   // optional; when present, single path element, one-line plain text, 1..255 bytes
    QList<HostFileFilter> filters;
};

struct HostError {
    QString code;
    QString message;
    bool isError() const { return !code.isEmpty(); }
};

struct PickedFile {
    std::uint64_t id = 0;
    QString name;
    std::uint64_t size = 0;
};

struct SaveTargetInfo {
    std::uint64_t id = 0;
    QString name;
    std::uint64_t maxBytes = 0;
};

// Virtual host services interface implemented by Linux Form A (`FormAHostServices`) and Q4's Form B
// surface registry [B2-C1].
class HostServices {
public:
    using PickDone = std::function<void(std::optional<PickedFile>, const HostError&)>;
    using SaveDone = std::function<void(std::optional<SaveTargetInfo>, const HostError&)>;
    using CommitDone = std::function<void(const HostError&)>;
    using FileReadDone = std::function<void(FileReadResult)>;
    using FileWriteDone = std::function<void(FileWriteResult)>;

    virtual ~HostServices() = default;

    // Called by `ViewContext` once constructed so the host services can push `active` / `density`
    // updates to `ViewHost` (used by Form A `FormAViewHost` and Q4's Form B registry).
    virtual void attachViewContext(ViewContext* /*viewCtx*/) {}

    virtual bool initialActive() const { return false; }
    virtual QString initialDensity() const { return {}; }

    virtual void pickFile(const PickRequest& request, PickDone done) = 0;
    virtual void saveFile(const SaveRequest& request, SaveDone done) = 0;
    virtual void commitSave(std::uint64_t id, std::uint64_t totalBytes, CommitDone done) = 0;
    virtual void abortSave(std::uint64_t id) = 0;
    virtual void closeFile(std::uint64_t id) = 0;
    virtual void readFile(std::uint64_t id, std::uint64_t offset, std::uint32_t length, FileReadDone done) = 0;
    virtual void writeFile(std::uint64_t id, std::span<const std::uint8_t> data, bool sensitive, FileWriteDone done)
        = 0;
    virtual QString imageSource(const QString& dataUrl) = 0;
    virtual void releaseImage(const QString& source) = 0;
};

// Default HostServices when no Form A / Form B file provider is attached: delegates `imageSource` /
// `releaseImage` to the engine's `SandboxImages` and answers `UNAVAILABLE` for file operations.
class DefaultHostServices : public HostServices {
public:
    explicit DefaultHostServices(QQmlEngine* engine);
    ~DefaultHostServices() override = default;

    void pickFile(const PickRequest& request, PickDone done) override;
    void saveFile(const SaveRequest& request, SaveDone done) override;
    void commitSave(std::uint64_t id, std::uint64_t totalBytes, CommitDone done) override;
    void abortSave(std::uint64_t id) override;
    void closeFile(std::uint64_t id) override;
    void readFile(std::uint64_t id, std::uint64_t offset, std::uint32_t length, FileReadDone done) override;
    void writeFile(std::uint64_t id, std::span<const std::uint8_t> data, bool sensitive, FileWriteDone done) override;
    QString imageSource(const QString& dataUrl) override;
    void releaseImage(const QString& source) override;

protected:
    QPointer<QQmlEngine> engine_;
};

class ViewFile final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)
    Q_PROPERTY(QString name READ name CONSTANT)
    Q_PROPERTY(double size READ size CONSTANT)

public:
    ViewFile(ViewContext* context, const PickedFile& file);
    QString id() const { return QString::number(file_.id); }
    QString name() const { return file_.name; }
    double size() const { return static_cast<double>(file_.size); }
    Q_INVOKABLE void close();

    std::uint64_t fileId() const { return file_.id; }
    std::uint64_t bytes() const { return file_.size; }
    bool isClosed() const { return closed_; }
    ViewContext* context() const;
    void release();

private:
    QPointer<ViewContext> context_;
    PickedFile file_;
    bool closed_ = false;
};

class ViewSaveTarget final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)
    Q_PROPERTY(QString name READ name CONSTANT)

public:
    ViewSaveTarget(ViewContext* context, const SaveTargetInfo& target);
    QString id() const { return QString::number(target_.id); }
    QString name() const { return target_.name; }
    Q_INVOKABLE void close();

    std::uint64_t fileId() const { return target_.id; }
    bool isUsed() const { return used_; }
    bool isClosed() const { return closed_; }
    bool isCommitted() const { return committed_; }
    void markUsed() { used_ = true; }
    void markCommitted() { committed_ = true; }
    ViewContext* context() const;
    void release();

private:
    QPointer<ViewContext> context_;
    SaveTargetInfo target_;
    bool used_ = false;
    bool closed_ = false;
    bool committed_ = false;
};

// `Logos.View 1.0` `Host` singleton (one per view engine).
class ViewHost final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(QString density READ density NOTIFY densityChanged)

public:
    explicit ViewHost(ViewContext* context);

    bool active() const { return active_; }
    void setActive(bool active);

    QString density() const { return density_; }
    void setDensity(const QString& density);

    Q_INVOKABLE QObject* pickFile(const QJSValue& options = QJSValue());
    Q_INVOKABLE QObject* saveFile(const QJSValue& options = QJSValue());
    Q_INVOKABLE QString imageSource(const QString& dataUrl);
    Q_INVOKABLE void releaseImage(const QString& source);

    // Enforces `PRESENTATION-PROFILE.md` §8.1 + `CONSENT-PROMPT.md` §2.2 one-line text, control,
    // and bidi-character rules before any dialog or channel message is sent [B2-C1].
    static QString checkTitle(const QJSValue& v, int maxBytes, QString& out, const char* key);
    static QString checkFilters(const QJSValue& v, QList<HostFileFilter>& out);

signals:
    void activeChanged();
    void densityChanged();

private:
    QPointer<ViewContext> context_;
    bool active_ = false;
    QString density_;
};

}  // namespace lcn::qt_host::view
