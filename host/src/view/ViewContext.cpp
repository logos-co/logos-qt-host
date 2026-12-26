#include "ViewContext.hpp"

#include "ViewBackend.hpp"
#include "ViewCall.hpp"

#include <QQmlEngine>
#include <QtQml/qqml.h>

#include <map>
#include <mutex>

namespace lcn::qt_host::view {

namespace {

std::map<QJSEngine*, QPointer<ViewContext>>& contexts()
{
    static std::map<QJSEngine*, QPointer<ViewContext>> m;
    return m;
}

}  // namespace

void registerLogosView()
{
    static std::once_flag once;
    std::call_once(once, [] {
        qmlRegisterSingletonType<QObject>(kViewModuleUri, 1, 0, "Backend", [](QQmlEngine* e, QJSEngine*) -> QObject* {
            ViewContext* c = ViewContext::forEngine(e);
            if (!c) return nullptr;
            QObject* b = c->backend();
            QJSEngine::setObjectOwnership(b, QJSEngine::CppOwnership);
            return b;
        });
        qmlRegisterSingletonType<ViewHost>(kViewModuleUri, 1, 0, "Host", [](QQmlEngine* e, QJSEngine*) -> ViewHost* {
            ViewContext* c = ViewContext::forEngine(e);
            if (!c) return nullptr;
            QJSEngine::setObjectOwnership(c->host(), QJSEngine::CppOwnership);
            return c->host();
        });
        qmlProtectModule(kViewModuleUri, 1);
    });
}

ViewContext::ViewContext(QJSEngine* engine, std::shared_ptr<const Surface> surface,
    std::shared_ptr<IRouteSession> session, HostServices* host, QObject* parent)
    : QObject(parent),
      engine_(engine),
      surface_(surface ? std::move(surface) : Surface::empty()),
      session_(std::move(session)),
      services_(host),
      executor_(std::make_unique<QtMainExecutor>(this)),
      generation_(std::make_shared<std::atomic<std::uint64_t>>(1u))
{
    if (engine_) {
        promiseKit_ = engine_->evaluate(QStringLiteral(
            "(function () { var r, j; var p = new Promise(function (a, b) { r = a; j = b; }); return [p, r, j]; })"));
        contexts()[engine_] = this;
    }
    host_ = new ViewHost(this);
    host_->setParent(this);
    if (services_) {
        setActive(services_->initialActive());
        host_->setDensity(services_->initialDensity());
        services_->attachViewContext(this);
    }
    backend_ = new ViewBackend(this, surface_, session_);
    QJSEngine::setObjectOwnership(host_, QJSEngine::CppOwnership);
    QJSEngine::setObjectOwnership(backend_, QJSEngine::CppOwnership);
}

ViewContext::~ViewContext()
{
    beginShutdown();
    for (auto it = contexts().begin(); it != contexts().end();) {
        if (it->second.isNull() || it->second == this)
            it = contexts().erase(it);
        else
            ++it;
    }
}

ViewContext* ViewContext::forEngine(QJSEngine* engine)
{
    auto it = contexts().find(engine);
    return it == contexts().end() ? nullptr : it->second.data();
}

void ViewContext::setActive(bool active)
{
    if (host_) host_->setActive(active);
    if (session_) session_->setInFront(active);
}

void ViewContext::setDensity(const QString& density)
{
    if (host_) host_->setDensity(density);
}

void ViewContext::backendOpened(std::uint64_t opening)
{
    if (backend_) backend_->start(opening);
}

void ViewContext::backendLost(const QString& code, const QString& message)
{
    if (backend_) backend_->lost(code, message);
}

void ViewContext::backendStopped(const QString& code, const QString& message)
{
    if (backend_) backend_->stopped(code, message);
}

void ViewContext::beginShutdown()
{
    if (shutdownStarted_) return;
    shutdownStarted_ = true;
    generation_->fetch_add(1u, std::memory_order_acq_rel);
    releaseAll();
    if (backend_) backend_->shutdown();
    if (executor_) executor_->close();
    services_ = nullptr;
}

void ViewContext::releaseAll()
{
    const auto calls = calls_;
    calls_.clear();
    for (ViewCall* c : calls) {
        if (!c) continue;
        c->cancel();
        c->deleteLater();
    }
    const auto files = files_;
    files_.clear();
    for (const auto& f : files) {
        if (f) {
            f->release();
            f->deleteLater();
        }
    }
    const auto targets = targets_;
    targets_.clear();
    for (const auto& t : targets) {
        if (t) {
            t->release();
            t->deleteLater();
        }
    }
}

bool ViewContext::makePromise(QJSValue& promise, QJSValue& resolve, QJSValue& reject)
{
    if (!engine_ || !promiseKit_.isCallable()) return false;
    const QJSValue kit = promiseKit_.call();
    if (kit.isError() || !kit.isArray()) return false;
    promise = kit.property(0);
    resolve = kit.property(1);
    reject = kit.property(2);
    return true;
}

ViewCall* ViewContext::newCall(const QString& member, bool sensitive)
{
    auto* c = new ViewCall(this, member, sensitive);
    c->setParent(this);
    QJSEngine::setObjectOwnership(c, QJSEngine::CppOwnership);
    calls_.insert(c);
    return c;
}

void ViewContext::callSettled(ViewCall* call)
{
    if (!calls_.remove(call)) return;
    call->setParent(nullptr);
    QJSEngine::setObjectOwnership(call, QJSEngine::JavaScriptOwnership);
}

void ViewContext::adoptFile(ViewFile* file)
{
    file->setParent(this);
    QJSEngine::setObjectOwnership(file, QJSEngine::CppOwnership);
    files_.append(file);
}

void ViewContext::fileClosed(ViewFile* file) { files_.removeAll(file); }

std::size_t ViewContext::openReadFileCount() const
{
    std::size_t count = 0;
    for (const auto& f : files_) {
        if (f && !f->isClosed()) ++count;
    }
    return count;
}

void ViewContext::adoptTarget(ViewSaveTarget* target)
{
    target->setParent(this);
    QJSEngine::setObjectOwnership(target, QJSEngine::CppOwnership);
    targets_.append(target);
}

}  // namespace lcn::qt_host::view
