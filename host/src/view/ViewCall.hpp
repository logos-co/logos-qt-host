#pragma once
// ViewCall.hpp: `Logos.View 1.0` `Call` (`then`, `progress`, `cancel`) [B2-C1].

#include <QJSValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <functional>

namespace lcn::qt_host::view {

class ViewContext;

class ViewCall final : public QObject {
    Q_OBJECT

public:
    ViewCall(ViewContext* context, QString member, bool sensitive);
    ~ViewCall() override;

    Q_INVOKABLE QJSValue then(const QJSValue& onOk = QJSValue(), const QJSValue& onErr = QJSValue());
    Q_INVOKABLE QObject* progress(const QJSValue& callback);
    Q_INVOKABLE void cancel();

    void resolve(const QJSValue& value);
    void reject(const QJSValue& error, const QString& code);
    void rejectWith(const QString& kind, const QString& code, const QString& message = {});
    void deliverProgress(const QJSValue& payload);
    void setOnCancel(std::function<void()> fn) { onCancel_ = std::move(fn); }

    bool isSettled() const { return state_ != State::Pending; }
    bool isStale() const;
    const QString& member() const { return member_; }

private:
    enum class State { Pending, Resolved, Rejected };
    void settleLater();
    void deliver();
    bool ensurePromise();

    QPointer<ViewContext> context_;
    QString member_;
    bool sensitive_ = false;
    std::uint64_t generation_ = 0;
    State state_ = State::Pending;
    bool delivered_ = false;
    bool handled_ = false;
    QJSValue value_;
    QString code_;
    QJSValue promise_;
    QJSValue resolve_;
    QJSValue reject_;
    QList<QJSValue> progress_;
    std::function<void()> onCancel_;
};

}  // namespace lcn::qt_host::view
