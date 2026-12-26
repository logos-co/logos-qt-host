#pragma once
// ViewBackend.hpp: `Logos.View 1.0` `Backend` dynamic QObject derived from `.lcnbd` `Surface`
// [B2-C1, G1035]. Zero `prompt` form (`O4`).

#include "Codec.hpp"
#include "RouteSession.hpp"
#include "Surface.hpp"

#include <QJSValue>
#include <QObject>
#include <QPointer>
#include <QVector>

#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string_view>
#include <vector>

namespace lcn::qt_host::view {

// Test seam verifying `.lcnbd` sensitive request/response CBOR byte and tree wiping [G1035].
struct MarkedWipe {
    std::string_view method;
    bool request = false;
    bool viewGone = false;
    std::span<const std::uint8_t> bytes;
    bool decoded = false;
    bool treeEmptied = false;
};
void setMarkedWipeProbe(std::function<void(const MarkedWipe&)> probe);

class ViewCall;
class ViewContext;
class ViewListModel;

class ViewBackend final : public QObject {
public:
    ViewBackend(ViewContext* context, std::shared_ptr<const Surface> surface, std::shared_ptr<IRouteSession> session);
    ~ViewBackend() override;

    const QMetaObject* metaObject() const override;
    void* qt_metacast(const char* clname) override;
    int qt_metacall(QMetaObject::Call c, int id, void** a) override;

    bool isReady() const { return ready_; }
    const std::shared_ptr<const Surface>& surface() const { return surface_; }
    const std::shared_ptr<IRouteSession>& session() const { return session_; }

    // The route is open: subscribes, reads the state and is ready then. Again each time it opens.
    void start(std::uint64_t opening);
    // It is gone: not ready, and nothing of the last start is left. Calls under way end by themselves, once.
    void lost(const QString& code, const QString& message);
    // It stays away: the view hears `stopped`.
    void stopped(const QString& code, const QString& message);
    void shutdown();

    ViewCall* callMethod(const MethodMember& m, const QJSValue& params);
    ViewCall* callTransfer(const TransferMember& t, const QJSValue& fileOrTarget, const QJSValue& params);

protected:
    void connectNotify(const QMetaMethod& signal) override;

private:
    enum class Slot { Method, Transfer };
    struct SlotEntry {
        Slot kind;
        std::size_t index;
        int args;
    };
    enum class Prop { Ready, State, Model, Enum };
    struct PropEntry {
        Prop kind;
        std::size_t index;
        int notify = -1;
    };

    struct Outcome {
        bool ok = false;
        QJSValue value;
        QJSValue error;
        QString code;
        ::logos::sdk::cbor::Value answer;
    };
    using OutcomeFn = std::function<void(Outcome&)>;
    struct TransferRun;
    using Run = std::shared_ptr<TransferRun>;

    void buildMetaObject();
    void activate(int localSignal, const QJSValue* arg);
    void setReady(bool ready);
    void applyState(const ::logos::sdk::cbor::Value& map, bool whole = false);
    std::string subscribeSignal(std::size_t index);  // the code of its refusal, or empty
    void unsubscribeAll();
    void started();
    std::uint64_t callRaw(const MethodDesc& d, const FailureArm& failure, ::logos::sdk::cbor::Value&& request,
        bool sensitive, OutcomeFn done, bool shown = false);
    ViewCall* rejected(
        const QString& member, bool sensitive, const QString& kind, const QString& code, const QString& message = {});

    void uploadRead(const Run& run);
    void uploadGot(const Run& run, std::vector<std::uint8_t>&& data);
    void uploadChunk(const Run& run);
    void downloadChunk(const Run& run);
    void downloadWrite(const Run& run, bool eof);
    void transferInit(const Run& run);
    void transferFinalize(const Run& run);
    void transferProgress(const Run& run);
    void transferFail(const Run& run, const QJSValue& error, const QString& code);
    void transferStop(const Run& run);

    QPointer<ViewContext> context_;
    std::shared_ptr<const Surface> surface_;
    std::shared_ptr<IRouteSession> session_;
    std::unique_ptr<QMetaObject, decltype(&std::free)> meta_{nullptr, &std::free};

    int signalCount_ = 0;
    int readySignal_ = -1;
    int stoppedSignal_ = -1;
    std::vector<int> stateSignal_;
    std::map<int, std::size_t> signalToMember_;
    std::vector<SlotEntry> slots_;
    std::vector<PropEntry> props_;

    bool ready_ = false;
    bool starting_ = false;
    QVector<QJSValue> state_;
    std::vector<ViewListModel*> models_;
    std::vector<QJSValue> enums_;
    std::map<std::size_t, std::uint64_t> signalSubs_;
    std::set<std::size_t> wantedSignals_;
    std::uint64_t stateSub_ = 0;
    std::vector<::logos::sdk::cbor::Value> earlyState_;
    bool started_ = false;
    std::uint64_t opening_ = 0;  // the session's, of this start
    // Counts the starts and their ends: what an older one still has queued for this thread changes nothing.
    std::uint64_t startSeq_ = 0;
    std::vector<std::weak_ptr<TransferRun>> runs_;
};

}  // namespace lcn::qt_host::view
