#include "ViewHost.hpp"

#include "../CborMin.hpp"
#include "../ChannelWire.hpp"
#include "Codec.hpp"
#include "ViewCall.hpp"
#include "ViewContext.hpp"

#include <lcn/qt/SandboxImages.h>

#include <QJSEngine>
#include <QJSValueIterator>
#include <QQmlEngine>

namespace lcn::qt_host::view {

namespace {

constexpr int kTitleBytes = 128;
constexpr int kFilterNameBytes = 64;
constexpr int kMaxFilters = 8;
constexpr int kMaxPatterns = 8;
constexpr int kSaveNameBytes = 255;

bool hasUnpairedSurrogate(const QString& s)
{
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c.isHighSurrogate()) {
            if (i + 1 >= s.size() || !s.at(i + 1).isLowSurrogate()) return true;
            ++i;
        } else if (c.isLowSurrogate()) {
            return true;
        }
    }
    return false;
}

QString checkKeys(const QJSValue& options, std::initializer_list<const char*> keys)
{
    QJSValueIterator it(options);
    while (it.hasNext()) {
        it.next();
        bool known = false;
        for (const char* k : keys) {
            if (it.name() == QLatin1String(k)) known = true;
        }
        if (!known) return QStringLiteral("options.%1: is not an option").arg(it.name());
    }
    return {};
}

lcn::qt::sandbox::SandboxImages* findSandboxImages(QQmlEngine* engine)
{
    return engine ? engine->findChild<lcn::qt::sandbox::SandboxImages*>() : nullptr;
}

}  // namespace

// ── DefaultHostServices ──────────────────────────────────────────────────────

DefaultHostServices::DefaultHostServices(QQmlEngine* engine) : engine_(engine) {}

void DefaultHostServices::pickFile(const PickRequest& /*request*/, PickDone done)
{
    if (done) done(std::nullopt, HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no file host attached")});
}

void DefaultHostServices::saveFile(const SaveRequest& /*request*/, SaveDone done)
{
    if (done) done(std::nullopt, HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no file host attached")});
}

void DefaultHostServices::commitSave(std::uint64_t /*id*/, std::uint64_t /*totalBytes*/, CommitDone done)
{
    if (done) done(HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no file host attached")});
}

void DefaultHostServices::abortSave(std::uint64_t /*id*/) {}

void DefaultHostServices::closeFile(std::uint64_t /*id*/) {}

void DefaultHostServices::readFile(
    std::uint64_t /*id*/, std::uint64_t /*offset*/, std::uint32_t /*length*/, FileReadDone done)
{
    if (done) {
        FileReadResult r;
        r.errorCode = "UNAVAILABLE";
        r.message = "no file host attached";
        done(std::move(r));
    }
}

void DefaultHostServices::writeFile(
    std::uint64_t /*id*/, std::span<const std::uint8_t> /*data*/, bool /*sensitive*/, FileWriteDone done)
{
    if (done) {
        FileWriteResult r;
        r.errorCode = "UNAVAILABLE";
        r.message = "no file host attached";
        done(std::move(r));
    }
}

QString DefaultHostServices::imageSource(const QString& dataUrl)
{
    if (auto* imgs = findSandboxImages(engine_.data())) {
        return imgs->sourceFor(dataUrl);
    }
    return {};
}

void DefaultHostServices::releaseImage(const QString& source)
{
    if (auto* imgs = findSandboxImages(engine_.data())) {
        imgs->release(source);
    }
}

// ── Validation (`PRESENTATION-PROFILE.md` §8.1 + `CONSENT-PROMPT.md` §2.2) ──

QString ViewHost::checkTitle(const QJSValue& v, int maxBytes, QString& out, const char* key)
{
    if (v.isUndefined()) return {};
    if (!v.isString()) return QStringLiteral("options.%1: is not text").arg(QLatin1String(key));
    const QString candidate = v.toString();
    if (hasUnpairedSurrogate(candidate)) {
        return QStringLiteral("options.%1: contains invalid UTF-16 surrogate").arg(QLatin1String(key));
    }
    const QByteArray utf8 = candidate.toUtf8();
    std::string err;
    if (!validateOneLineText(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
            static_cast<std::size_t>(maxBytes), &err)) {
        return QStringLiteral("options.%1: %2").arg(QLatin1String(key), QString::fromStdString(err));
    }
    out = candidate;
    return {};
}

QString ViewHost::checkFilters(const QJSValue& v, QList<HostFileFilter>& out)
{
    if (v.isUndefined()) return {};
    if (!v.isArray()) return QStringLiteral("options.filters: is not a list");
    const int n = v.property(QStringLiteral("length")).toInt();
    if (n < 0 || n > kMaxFilters) {
        return QStringLiteral("options.filters: has more than %1 entries").arg(kMaxFilters);
    }
    for (int i = 0; i < n; ++i) {
        const QJSValue f = v.property(static_cast<quint32>(i));
        const QString where = QStringLiteral("options.filters[%1]").arg(i);
        if (!f.isObject() || f.isArray() || f.isCallable() || f.isQObject()) {
            return where + QStringLiteral(": is not an object");
        }
        if (const QString e = checkKeys(f, {"name", "patterns"}); !e.isEmpty()) {
            return where + QStringLiteral(".") + e.mid(QStringLiteral("options.").size());
        }
        HostFileFilter filter;
        const QJSValue name = f.property(QStringLiteral("name"));
        if (!name.isString()) return where + QStringLiteral(".name: is not text");
        const QString nameStr = name.toString();
        if (hasUnpairedSurrogate(nameStr)) {
            return where + QStringLiteral(".name: contains invalid UTF-16 surrogate");
        }
        const QByteArray nameUtf8 = nameStr.toUtf8();
        std::string nameErr;
        if (!validateOneLineText(std::string_view(nameUtf8.constData(), static_cast<std::size_t>(nameUtf8.size())),
                static_cast<std::size_t>(kFilterNameBytes), &nameErr)) {
            return where + QStringLiteral(".name: ") + QString::fromStdString(nameErr);
        }
        filter.name = nameStr;

        const QJSValue pats = f.property(QStringLiteral("patterns"));
        if (!pats.isArray()) return where + QStringLiteral(".patterns: is not a list");
        const int m = pats.property(QStringLiteral("length")).toInt();
        if (m < 1 || m > kMaxPatterns) {
            return where + QStringLiteral(".patterns: has not 1 to %1 entries").arg(kMaxPatterns);
        }
        for (int j = 0; j < m; ++j) {
            const QJSValue p = pats.property(static_cast<quint32>(j));
            if (!p.isString()) {
                return where + QStringLiteral(".patterns[%1]: is not `*.` and 1 to 16 letters or digits").arg(j);
            }
            const QByteArray patUtf8 = p.toString().toUtf8();
            if (!validateFileFilterPattern(
                    std::string_view(patUtf8.constData(), static_cast<std::size_t>(patUtf8.size())))) {
                return where + QStringLiteral(".patterns[%1]: is not `*.` and 1 to 16 letters or digits").arg(j);
            }
            filter.patterns.append(p.toString());
        }
        out.append(filter);
    }
    return {};
}

// ── ViewFile ─────────────────────────────────────────────────────────────────

ViewFile::ViewFile(ViewContext* context, const PickedFile& file) : context_(context), file_(file) {}

ViewContext* ViewFile::context() const { return context_; }

void ViewFile::close()
{
    if (closed_) return;
    closed_ = true;
    if (context_) {
        context_->fileClosed(this);
        if (context_->services()) context_->services()->closeFile(file_.id);
    }
}

void ViewFile::release() { close(); }

// ── ViewSaveTarget ───────────────────────────────────────────────────────────

ViewSaveTarget::ViewSaveTarget(ViewContext* context, const SaveTargetInfo& target) : context_(context), target_(target)
{
}

ViewContext* ViewSaveTarget::context() const { return context_; }

void ViewSaveTarget::close()
{
    if (closed_) return;
    closed_ = true;
    if (!committed_ && context_ && context_->services()) context_->services()->abortSave(target_.id);
}

void ViewSaveTarget::release() { close(); }

// ── ViewHost ─────────────────────────────────────────────────────────────────

ViewHost::ViewHost(ViewContext* context) : QObject(nullptr), context_(context) {}

void ViewHost::setActive(bool active)
{
    if (active_ == active) return;
    active_ = active;
    emit activeChanged();
}

void ViewHost::setDensity(const QString& density)
{
    if (density_ == density) return;
    density_ = density;
    emit densityChanged();
}

QObject* ViewHost::pickFile(const QJSValue& options)
{
    if (!context_) return nullptr;
    ViewCall* call = context_->newCall(QStringLiteral("Host.pickFile"), false);
    PickRequest req;
    QString err;
    if (!options.isUndefined()
        && (!options.isObject() || options.isArray() || options.isCallable() || options.isQObject())) {
        err = QStringLiteral("options: is not an object");
    }
    if (err.isEmpty() && !options.isUndefined()) err = checkKeys(options, {"title", "filters"});
    if (err.isEmpty() && !options.isUndefined()) {
        err = checkTitle(options.property(QStringLiteral("title")), kTitleBytes, req.title, "title");
    }
    if (err.isEmpty() && !options.isUndefined()) {
        err = checkFilters(options.property(QStringLiteral("filters")), req.filters);
    }
    if (!err.isEmpty() || !context_->services()) {
        call->rejectWith(QString::fromLatin1(errors::kRuntime),
            err.isEmpty() ? QStringLiteral("UNAVAILABLE") : QStringLiteral("INVALID_PARAMS"), err);
        return call;
    }
    if (context_->openReadFileCount() >= kMaxOpenReadFiles) {
        call->rejectWith(QString::fromLatin1(errors::kRuntime), QStringLiteral("TOO_MANY_FILES"),
            QStringLiteral("at most 8 open read files are permitted per view"));
        return call;
    }
    QPointer<ViewCall> guard(call);
    QPointer<ViewContext> ctx(context_);
    const std::uint64_t gen = context_->generation();
    context_->services()->pickFile(req, [guard, ctx, gen](std::optional<PickedFile> picked, const HostError& e) {
        const bool live = ctx && ctx->generation() == gen;
        if (picked && (!live || !guard || guard->isSettled() || ctx->openReadFileCount() >= kMaxOpenReadFiles)) {
            if (ctx && ctx->services()) ctx->services()->closeFile(picked->id);
            if (live && guard && !guard->isSettled()) {
                guard->rejectWith(QString::fromLatin1(errors::kRuntime), QStringLiteral("TOO_MANY_FILES"),
                    QStringLiteral("at most 8 open read files are permitted per view"));
            }
            return;
        }
        if (!guard || !live) return;
        if (e.isError() || !picked) {
            guard->rejectWith(
                QString::fromLatin1(errors::kRuntime), e.isError() ? e.code : QStringLiteral("CANCELLED"), e.message);
            return;
        }
        auto* f = new ViewFile(ctx, *picked);
        ctx->adoptFile(f);
        guard->resolve(ctx->engine()->newQObject(f));
    });
    return call;
}

QObject* ViewHost::saveFile(const QJSValue& options)
{
    if (!context_) return nullptr;
    ViewCall* call = context_->newCall(QStringLiteral("Host.saveFile"), false);
    SaveRequest req;
    QString err;
    if (!options.isUndefined()
        && (!options.isObject() || options.isArray() || options.isCallable() || options.isQObject())) {
        err = QStringLiteral("options: is not an object");
    }
    if (err.isEmpty() && !options.isUndefined()) err = checkKeys(options, {"title", "name", "filters"});
    if (err.isEmpty() && !options.isUndefined()) {
        err = checkTitle(options.property(QStringLiteral("title")), kTitleBytes, req.title, "title");
    }
    if (err.isEmpty() && !options.isUndefined()) {
        err = checkTitle(options.property(QStringLiteral("name")), kSaveNameBytes, req.name, "name");
    }
    if (err.isEmpty() && !req.name.isEmpty()) {
        const QByteArray nameUtf8 = req.name.toUtf8();
        std::string nameErr;
        if (!validateSuggestedFileName(
                std::string_view(nameUtf8.constData(), static_cast<std::size_t>(nameUtf8.size())), &nameErr)) {
            err = QStringLiteral("options.name: ") + QString::fromStdString(nameErr);
        }
    }
    if (err.isEmpty() && !options.isUndefined()) {
        err = checkFilters(options.property(QStringLiteral("filters")), req.filters);
    }
    if (!err.isEmpty() || !context_->services()) {
        call->rejectWith(QString::fromLatin1(errors::kRuntime),
            err.isEmpty() ? QStringLiteral("UNAVAILABLE") : QStringLiteral("INVALID_PARAMS"), err);
        return call;
    }
    QPointer<ViewCall> guard(call);
    QPointer<ViewContext> ctx(context_);
    const std::uint64_t gen = context_->generation();
    context_->services()->saveFile(req, [guard, ctx, gen](std::optional<SaveTargetInfo> target, const HostError& e) {
        const bool live = ctx && ctx->generation() == gen;
        if (target && (!live || !guard || guard->isSettled())) {
            if (ctx && ctx->services()) ctx->services()->abortSave(target->id);
            return;
        }
        if (!guard || !live) return;
        if (e.isError() || !target) {
            guard->rejectWith(
                QString::fromLatin1(errors::kRuntime), e.isError() ? e.code : QStringLiteral("CANCELLED"), e.message);
            return;
        }
        auto* t = new ViewSaveTarget(ctx, *target);
        ctx->adoptTarget(t);
        guard->resolve(ctx->engine()->newQObject(t));
    });
    return call;
}

QString ViewHost::imageSource(const QString& dataUrl)
{
    if (!context_ || !context_->services()) return {};
    return context_->services()->imageSource(dataUrl);
}

void ViewHost::releaseImage(const QString& source)
{
    if (context_ && context_->services()) context_->services()->releaseImage(source);
}

}  // namespace lcn::qt_host::view
