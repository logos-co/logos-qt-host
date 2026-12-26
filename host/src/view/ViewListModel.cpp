#include "ViewListModel.hpp"

#include "Codec.hpp"
#include "ViewBackend.hpp"
#include "ViewContext.hpp"

#include <logos/sdk/schema.hpp>

#include <QDebug>

#include <algorithm>
#include <utility>

namespace lcn::qt_host::view {

namespace {

constexpr int kBatchMs = 16;

std::uint64_t uintField(const cbor::Value& map, std::string_view key)
{
    const cbor::Value* v = map.find(key);
    return v && v->is(cbor::Kind::Uint) ? v->arg() : 0u;
}

bool isFailure(const cbor::Value& v)
{
    return v.is(cbor::Kind::Map) && v.find("failure") != nullptr && v.entries().size() == 1u;
}

}  // namespace

ViewListModel::ViewListModel(ViewContext* context, const ModelMember& member)
    : QAbstractListModel(nullptr),
      context_(context),
      member_(member)
{
    int role = Qt::UserRole + 1;
    for (const Role& r : member_.roles) {
        roleNames_.insert(role, QByteArray::fromStdString(r.qml));
        wireToRole_.insert(QString::fromStdString(r.wire), role);
        ++role;
    }
    batch_.setSingleShot(true);
    batch_.setInterval(kBatchMs);
    connect(&batch_, &QTimer::timeout, this, &ViewListModel::flush);
}

ViewListModel::~ViewListModel() { stop(); }

int ViewListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant ViewListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()) return {};
    auto it = roleNames_.constFind(role);
    if (it == roleNames_.cend()) return {};
    return rows_.at(index.row()).value(QString::fromLatin1(it.value()));
}

QHash<int, QByteArray> ViewListModel::roleNames() const { return roleNames_; }

QVariantMap ViewListModel::get(int row) const
{
    if (row < 0 || row >= rows_.size()) return {};
    return rows_.at(row);
}

void ViewListModel::requestStart()
{
    wantStart_ = true;
    if (context_ && context_->backend() && context_->backend()->isReady()) start();
}

void ViewListModel::backendReady()
{
    if (wantStart_) start();
}

void ViewListModel::start()
{
    if (started_ || !context_ || !context_->backend()) return;
    const auto& session = context_->backend()->session();
    if (!session || !session->isOpen()) return;
    started_ = true;
    const std::uint64_t start = ++startSeq_;
    QPointer<ViewListModel> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    if (member_.delta) {
        std::string refused;
        subId_ = session->subscribe(
            member_.delta->id,
            [self, exec, gen, at, start](std::span<const std::uint8_t> bytes) {
                std::vector<std::uint8_t> copy(bytes.begin(), bytes.end());
                exec->post(::logos::sdk::Closure([self, gen, at, start, data = std::move(copy)]() {
                    if (!self || gen->load(std::memory_order_acquire) != at || start != self->startSeq_) return;
                    auto v = cbor::decode(data);
                    if (!v) return;
                    self->onDelta(*v);
                }));
            },
            &refused);
        if (subId_ == 0u) {
            qWarning().noquote() << QStringLiteral("Logos.View: the changes of %1 cannot be heard, %2")
                                        .arg(QString::fromStdString(member_.qml), QString::fromStdString(refused));
        }
    }
    requestSnapshot();
}

void ViewListModel::stop()
{
    batch_.stop();
    queued_.clear();
    early_.clear();
    if (started_ && context_ && context_->backend() && context_->backend()->session() && subId_ != 0u) {
        context_->backend()->session()->unsubscribe(subId_);
    }
    subId_ = 0u;
    started_ = false;
    ++startSeq_;
    snapshotPending_ = false;
    ++snapshotSeq_;
    if (ready_) {
        ready_ = false;
        emit readyChanged();
    }
}

void ViewListModel::requestSnapshot()
{
    if (!context_ || !context_->backend() || !member_.snapshot) return;
    const auto& session = context_->backend()->session();
    if (!session || !session->isOpen()) return;
    snapshotPending_ = true;
    const std::uint64_t seq = ++snapshotSeq_;
    const auto req = cbor::encode(cbor::Value::map({}));
    QPointer<ViewListModel> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    session->submitCall(member_.snapshot->bare, req, [self, exec, gen, at, seq](CallResult res) {
        exec->post(::logos::sdk::Closure([self, gen, at, seq, res = std::move(res)]() {
            if (!self || gen->load(std::memory_order_acquire) != at || seq != self->snapshotSeq_) return;
            self->snapshotPending_ = false;
            if (!res.ok()) {
                qWarning().noquote() << QStringLiteral("Logos.View: %1 snapshot failed with %2")
                                            .arg(QString::fromStdString(self->member_.qml),
                                                QString::fromStdString(res.errorCode));
                return;
            }
            auto v = cbor::decode(res.payloadCbor);
            if (!v) return;
            self->onSnapshot(*v);
        }));
    });
}

QVector<QVariantMap> ViewListModel::rowsOf(const cbor::Value* list) const
{
    QVector<QVariantMap> out;
    if (!list || !list->is(cbor::Kind::Array) || !context_ || !context_->engine()) return out;
    QJSEngine& engine = *context_->engine();
    out.reserve(static_cast<qsizetype>(list->items().size()));
    for (const cbor::Value& item : list->items()) {
        const QJSValue row = Codec::decode(engine, member_.row, item);
        QVariantMap m;
        for (const Role& r : member_.roles) {
            const QJSValue v = row.property(QString::fromStdString(r.qml));
            if (!v.isUndefined()) m.insert(QString::fromStdString(r.qml), v.toVariant());
        }
        out.append(std::move(m));
    }
    return out;
}

void ViewListModel::onSnapshot(const cbor::Value& answer)
{
    std::vector<cbor::Value> path;
    if (!schema::validate(member_.snapshot->responseSchema, answer, path, false)) {
        qWarning().noquote() << QStringLiteral("Logos.View: %1 snapshot does not match its contract")
                                    .arg(QString::fromStdString(member_.qml));
        return;
    }
    if (member_.snapshotFailure.present && isFailure(answer)) {
        qWarning().noquote()
            << QStringLiteral("Logos.View: %1 snapshot answered a failure").arg(QString::fromStdString(member_.qml));
        return;
    }
    const int oldCount = count();
    const std::uint64_t oldRev = revision_;
    const int oldTotal = total_;
    beginResetModel();
    rows_ = rowsOf(answer.find("rows"));
    revision_ = uintField(answer, "revision");
    total_ = answer.find("total") ? static_cast<int>(uintField(answer, "total")) : static_cast<int>(rows_.size());
    endResetModel();
    if (count() != oldCount) emit countChanged();
    if (revision_ != oldRev) emit revisionChanged();
    if (total_ != oldTotal) emit totalCountChanged();

    const bool first = !std::exchange(ready_, true);
    auto early = std::move(early_);
    early_.clear();
    for (auto& d : early) {
        if (d.next > revision_) enqueue(std::move(d));
    }
    if (first) emit readyChanged();
}

bool ViewListModel::decodeDelta(const cbor::Value& event, Delta& out) const
{
    std::vector<cbor::Value> path;
    if (!member_.delta || !schema::validate(member_.delta->payloadSchema, event, path, false)) return false;
    out.prev = uintField(event, "prev_revision");
    out.next = uintField(event, "new_revision");
    const cbor::Value* ops = event.find("ops");
    if (!ops || !ops->is(cbor::Kind::Array)) return false;
    for (const cbor::Value& o : ops->items()) {
        const cbor::Value* kind = o.find("op");
        if (!kind || !kind->is(cbor::Kind::Text)) continue;
        const std::string k(kind->text_view());
        Op op;
        op.index = static_cast<int>(uintField(o, "index"));
        if (k == "reset") {
            op.kind = Op::Kind::Reset;
            op.rows = rowsOf(o.find("rows"));
            op.count = o.find("total") ? static_cast<int>(uintField(o, "total")) : static_cast<int>(op.rows.size());
        } else if (k == "insert") {
            op.kind = Op::Kind::Insert;
            op.rows = rowsOf(o.find("rows"));
        } else if (k == "update") {
            op.kind = Op::Kind::Update;
            op.rows = rowsOf(o.find("rows"));
            if (const cbor::Value* cf = o.find("changed_fields"); cf && cf->is(cbor::Kind::Array)) {
                for (const cbor::Value& f : cf->items()) {
                    if (f.is(cbor::Kind::Text)) {
                        if (auto r = wireToRole_.constFind(QString::fromStdString(std::string(f.text_view())));
                            r != wireToRole_.cend()) {
                            op.roles.append(r.value());
                        }
                    }
                }
            }
        } else if (k == "remove") {
            op.kind = Op::Kind::Remove;
            op.count = static_cast<int>(uintField(o, "count"));
        } else {
            continue;
        }
        out.ops.push_back(std::move(op));
    }
    return true;
}

void ViewListModel::onDelta(const cbor::Value& event)
{
    Delta d;
    if (!decodeDelta(event, d)) {
        qWarning().noquote() << QStringLiteral("Logos.View: %1 delta does not match its contract")
                                    .arg(QString::fromStdString(member_.qml));
        return;
    }
    if (snapshotPending_) {
        early_.push_back(std::move(d));
        return;
    }
    enqueue(std::move(d));
}

void ViewListModel::enqueue(Delta d)
{
    // The rows and the revision are those of the start before, or none: no change of this one fits them. The snapshot
    // did not come, so it is asked for again.
    if (!ready_) {
        requestSnapshot();
        return;
    }
    const std::uint64_t expected = queued_.empty() ? revision_ : queued_.back().next;
    if (d.next <= expected) return;
    if (d.prev != expected) {
        queued_.clear();
        batch_.stop();
        requestSnapshot();
        return;
    }
    queued_.push_back(std::move(d));
    if (!batch_.isActive()) batch_.start();
}

void ViewListModel::flushPending()
{
    batch_.stop();
    flush();
}

void ViewListModel::flush()
{
    if (queued_.empty() || snapshotPending_) return;
    auto batch = std::move(queued_);
    queued_.clear();
    const int oldCount = count();
    const std::uint64_t oldRev = revision_;
    const int oldTotal = total_;
    for (auto& d : batch) {
        for (const Op& op : d.ops) apply(op);
        revision_ = d.next;
    }
    total_ = std::max(total_, count());
    if (count() != oldCount) emit countChanged();
    if (revision_ != oldRev) emit revisionChanged();
    if (total_ != oldTotal) emit totalCountChanged();
}

void ViewListModel::apply(const Op& op)
{
    switch (op.kind) {
    case Op::Kind::Reset:
        beginResetModel();
        rows_ = op.rows;
        total_ = op.count;
        endResetModel();
        break;
    case Op::Kind::Insert: {
        if (op.rows.isEmpty()) return;
        const int at = std::clamp(op.index, 0, count());
        beginInsertRows(QModelIndex(), at, at + static_cast<int>(op.rows.size()) - 1);
        for (int i = 0; i < op.rows.size(); ++i) rows_.insert(at + i, op.rows.at(i));
        endInsertRows();
        total_ += static_cast<int>(op.rows.size());
        break;
    }
    case Op::Kind::Update: {
        if (op.rows.isEmpty() || op.index < 0 || op.index >= count()) return;
        const int n = std::min(static_cast<int>(op.rows.size()), count() - op.index);
        for (int i = 0; i < n; ++i) rows_[op.index + i] = op.rows.at(i);
        emit dataChanged(index(op.index, 0), index(op.index + n - 1, 0), op.roles);
        break;
    }
    case Op::Kind::Remove: {
        if (op.count <= 0 || op.index < 0 || op.index >= count()) return;
        const int n = std::min(op.count, count() - op.index);
        beginRemoveRows(QModelIndex(), op.index, op.index + n - 1);
        rows_.remove(op.index, n);
        endRemoveRows();
        total_ = std::max(0, total_ - n);
        break;
    }
    }
}

}  // namespace lcn::qt_host::view
