#pragma once
// ViewListModel.hpp: `Logos.View 1.0` `Backend.<model>` list model (`<m>_snapshot` +
// `<m>_delta_event`, camelCase roles, lazy start on first read) [B2-C1].

#include "Surface.hpp"

#include <QAbstractListModel>
#include <QHash>
#include <QPointer>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include <cstdint>
#include <vector>

namespace lcn::qt_host::view {

class ViewContext;

class ViewListModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY totalCountChanged)
    Q_PROPERTY(bool ready READ isReady NOTIFY readyChanged)
    Q_PROPERTY(QString revision READ revision NOTIFY revisionChanged)

public:
    ViewListModel(ViewContext* context, const ModelMember& member);
    ~ViewListModel() override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return static_cast<int>(rows_.size()); }
    int totalCount() const { return total_; }
    bool isReady() const { return ready_; }
    QString revision() const { return QString::number(revision_); }
    Q_INVOKABLE QVariantMap get(int row) const;

    void requestStart();
    void backendReady();
    void stop();
    void flushPending();

signals:
    void countChanged();
    void totalCountChanged();
    void readyChanged();
    void revisionChanged();

private:
    struct Op {
        enum class Kind { Reset, Insert, Update, Remove } kind = Kind::Reset;
        int index = 0;
        int count = 0;
        QVector<QVariantMap> rows;
        QList<int> roles;
    };
    struct Delta {
        std::uint64_t prev = 0;
        std::uint64_t next = 0;
        std::vector<Op> ops;
    };

    void start();
    void requestSnapshot();
    void onSnapshot(const ::logos::sdk::cbor::Value& answer);
    void onDelta(const ::logos::sdk::cbor::Value& event);
    bool decodeDelta(const ::logos::sdk::cbor::Value& event, Delta& out) const;
    QVector<QVariantMap> rowsOf(const ::logos::sdk::cbor::Value* list) const;
    void enqueue(Delta d);
    void flush();
    void apply(const Op& op);

    QPointer<ViewContext> context_;
    const ModelMember& member_;
    QHash<int, QByteArray> roleNames_;
    QHash<QString, int> wireToRole_;
    QVector<QVariantMap> rows_;
    std::uint64_t revision_ = 0;
    int total_ = 0;
    bool ready_ = false;
    bool wantStart_ = false;
    bool started_ = false;
    bool snapshotPending_ = false;
    std::uint64_t snapshotSeq_ = 0;
    std::uint64_t subId_ = 0;
    // Counts the starts and stops: a change that an older start still has queued for this thread is not one of this
    // one.
    std::uint64_t startSeq_ = 0;
    std::vector<Delta> early_;
    std::vector<Delta> queued_;
    QTimer batch_;
};

}  // namespace lcn::qt_host::view
