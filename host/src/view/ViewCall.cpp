#include "ViewCall.hpp"

#include "Codec.hpp"
#include "ViewContext.hpp"

#include <QDebug>

namespace lcn::qt_host::view {

ViewCall::ViewCall(ViewContext* context, QString member, bool sensitive)
    : context_(context),
      member_(std::move(member)),
      sensitive_(sensitive),
      generation_(context ? context->generation() : 0u)
{
}

ViewCall::~ViewCall() = default;

bool ViewCall::isStale() const { return context_.isNull() || context_->generation() != generation_; }

bool ViewCall::ensurePromise()
{
    if (!promise_.isUndefined()) return true;
    if (!context_ || !context_->makePromise(promise_, resolve_, reject_)) return false;
    if (delivered_) {
        if (state_ == State::Resolved)
            resolve_.call({value_});
        else if (state_ == State::Rejected)
            reject_.call({value_});
    }
    return true;
}

QJSValue ViewCall::then(const QJSValue& onOk, const QJSValue& onErr)
{
    if (onErr.isCallable()) handled_ = true;
    if (!ensurePromise()) return QJSValue();
    QJSValue thenFn = promise_.property(QStringLiteral("then"));
    return thenFn.callWithInstance(promise_, {onOk, onErr});
}

QObject* ViewCall::progress(const QJSValue& callback)
{
    if (callback.isCallable() && state_ == State::Pending) progress_.append(callback);
    return this;
}

void ViewCall::cancel()
{
    if (state_ != State::Pending) return;
    auto fn = std::move(onCancel_);
    onCancel_ = nullptr;
    if (fn) fn();
    rejectWith(QString::fromLatin1(errors::kRuntime), QStringLiteral("CANCELLED"));
}

void ViewCall::resolve(const QJSValue& value)
{
    if (state_ != State::Pending) return;
    state_ = State::Resolved;
    value_ = value;
    progress_.clear();
    settleLater();
}

void ViewCall::reject(const QJSValue& error, const QString& code)
{
    if (state_ != State::Pending) return;
    state_ = State::Rejected;
    value_ = error;
    code_ = code;
    progress_.clear();
    settleLater();
}

void ViewCall::rejectWith(const QString& kind, const QString& code, const QString& message)
{
    if (state_ != State::Pending) return;
    QJSEngine* e = context_ ? context_->engine() : nullptr;
    reject(e ? errors::make(*e, kind, code, message) : QJSValue(code), code);
}

void ViewCall::deliverProgress(const QJSValue& payload)
{
    if (state_ != State::Pending || isStale()) return;
    const auto callbacks = progress_;
    for (const QJSValue& cb : callbacks) QJSValue(cb).call({payload});
}

void ViewCall::settleLater()
{
    onCancel_ = nullptr;
    QMetaObject::invokeMethod(this, [this] { deliver(); }, Qt::QueuedConnection);
}

void ViewCall::deliver()
{
    if (delivered_) return;
    delivered_ = true;
    if (isStale()) return;
    if (!promise_.isUndefined()) {
        if (state_ == State::Resolved)
            resolve_.call({value_});
        else
            reject_.call({value_});
    }
    if (state_ == State::Rejected && !handled_ && code_ != QLatin1String("CANCELLED")) {
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (!handled_) {
                    qWarning().noquote() << QStringLiteral(
                        "Logos.View: %1 failed with %2, and no rejection handler was attached")
                                                .arg(member_, code_);
                }
                if (context_) context_->callSettled(this);
            },
            Qt::QueuedConnection);
        return;
    }
    if (context_) context_->callSettled(this);
}

}  // namespace lcn::qt_host::view
