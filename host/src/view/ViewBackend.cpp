#include "ViewBackend.hpp"

#include "ViewCall.hpp"
#include "ViewContext.hpp"
#include "ViewHost.hpp"
#include "ViewListModel.hpp"

#include <logos/sdk/schema.hpp>

#include <QDebug>
#include <QJSEngine>
#include <QMetaMethod>
#include <private/qmetaobjectbuilder_p.h>

#include <algorithm>
#include <cstring>
#include <span>

namespace lcn::qt_host::view {

namespace {

const FailureArm kNoFailure{};

QString runtimeKind() { return QString::fromLatin1(errors::kRuntime); }
QString schemaKind() { return QString::fromLatin1(errors::kSchema); }

std::function<void(const MarkedWipe&)>& markedWipeProbe()
{
    static std::function<void(const MarkedWipe&)> probe;
    return probe;
}

std::span<const std::uint8_t> memoryOf(const std::vector<std::uint8_t>& v) { return {v.data(), v.capacity()}; }

bool emptied(const cbor::Value& v) { return v.data().empty() && v.items().empty() && v.entries().empty(); }

}  // namespace

void setMarkedWipeProbe(std::function<void(const MarkedWipe&)> probe) { markedWipeProbe() = std::move(probe); }

struct ViewBackend::TransferRun {
    const TransferMember* t = nullptr;
    QPointer<ViewCall> call;
    QPointer<ViewFile> file;
    QPointer<ViewSaveTarget> target;
    std::uint64_t fileId = 0;
    cbor::Value initRequest;
    cbor::Value session;
    bool hasSession = false;
    std::uint64_t bytes = 0;
    bool hasTotal = false;
    std::uint64_t total = 0;
    std::uint64_t inflight = 0;
    bool finished = false;
    bool finalized = false;
    std::vector<std::uint8_t> buffer;
    std::size_t bufferAt = 0;

    ~TransferRun()
    {
        ::logos::sdk::wipe(buffer);
        initRequest.wipe_tree();
    }
    bool marked() const { return t->chunkMarked; }
    void wipeBuffer()
    {
        ::logos::sdk::wipe(buffer);
        buffer.clear();
        bufferAt = 0;
    }
};

ViewBackend::ViewBackend(
    ViewContext* context, std::shared_ptr<const Surface> surface, std::shared_ptr<IRouteSession> session)
    : QObject(context),
      context_(context),
      surface_(surface ? std::move(surface) : Surface::empty()),
      session_(std::move(session))
{
    qRegisterMetaType<QJSValue>();
    for (const auto& m : surface_->models) {
        auto* model = new ViewListModel(context_, m);
        model->setParent(this);
        QJSEngine::setObjectOwnership(model, QJSEngine::CppOwnership);
        models_.push_back(model);
    }
    if (context_ && context_->engine()) {
        QJSEngine& e = *context_->engine();
        const QJSValue freeze = e.globalObject().property(QStringLiteral("Object")).property(QStringLiteral("freeze"));
        for (const auto& en : surface_->enums) {
            QJSValue o = e.newObject();
            for (const auto& [member, wire] : en.members) {
                o.setProperty(QString::fromStdString(member), QString::fromStdString(wire));
            }
            enums_.push_back(freeze.call({o}));
        }
    }
    state_.resize(static_cast<qsizetype>(surface_->state.fields.size()));
    buildMetaObject();
}

ViewBackend::~ViewBackend() { shutdown(); }

// ── Meta-object ──────────────────────────────────────────────────────────────

void ViewBackend::buildMetaObject()
{
    QMetaObjectBuilder b;
    b.setClassName("LogosViewBackend");
    b.setSuperClass(&QObject::staticMetaObject);

    readySignal_ = b.addSignal("readyChanged()").index();
    {
        auto s = b.addSignal("stopped(QJSValue)");
        s.setParameterNames({"error"});
        stoppedSignal_ = s.index();
    }
    for (const auto& f : surface_->state.fields) {
        stateSignal_.push_back(b.addSignal(QByteArray::fromStdString(f.qml + "Changed()")).index());
    }
    for (std::size_t i = 0; i < surface_->signalMembers.size(); ++i) {
        auto s = b.addSignal(QByteArray::fromStdString(surface_->signalMembers[i].qml + "(QJSValue)"));
        s.setParameterNames({"event"});
        signalToMember_[s.index()] = i;
    }
    signalCount_ = b.methodCount();

    for (std::size_t i = 0; i < surface_->methods.size(); ++i) {
        const MethodMember& m = surface_->methods[i];
        const int args = m.takesParams ? 1 : 0;
        const QByteArray sig = QByteArray::fromStdString(m.qml) + (args == 1 ? "(QJSValue)" : "()");
        auto mb = b.addSlot(sig);
        mb.setReturnType("QObject*");
        if (args == 1) mb.setParameterNames({"params"});
        slots_.push_back({Slot::Method, i, args});
    }
    for (std::size_t i = 0; i < surface_->transfers.size(); ++i) {
        const TransferMember& t = surface_->transfers[i];
        const QByteArray first = t.direction == Direction::Upload ? "file" : "target";
        {
            auto mb = b.addSlot(QByteArray::fromStdString(t.qml) + "(QJSValue,QJSValue)");
            mb.setReturnType("QObject*");
            mb.setParameterNames({first, "params"});
            slots_.push_back({Slot::Transfer, i, 2});
        }
        if (!t.initTakesParams) {
            auto mb1 = b.addSlot(QByteArray::fromStdString(t.qml) + "(QJSValue)");
            mb1.setReturnType("QObject*");
            mb1.setParameterNames({first});
            slots_.push_back({Slot::Transfer, i, 1});
        }
    }

    {
        auto p = b.addProperty("ready", "bool", QMetaType::fromType<bool>(), readySignal_);
        p.setWritable(false);
        props_.push_back({Prop::Ready, 0u, readySignal_});
    }
    for (std::size_t i = 0; i < surface_->state.fields.size(); ++i) {
        auto p = b.addProperty(QByteArray::fromStdString(surface_->state.fields[i].qml), "QJSValue",
            QMetaType::fromType<QJSValue>(), stateSignal_[i]);
        p.setWritable(false);
        props_.push_back({Prop::State, i, stateSignal_[i]});
    }
    for (std::size_t i = 0; i < surface_->models.size(); ++i) {
        auto p = b.addProperty(
            QByteArray::fromStdString(surface_->models[i].qml), "QObject*", QMetaType::fromType<QObject*>());
        p.setWritable(false);
        p.setConstant(true);
        props_.push_back({Prop::Model, i, -1});
    }
    for (std::size_t i = 0; i < surface_->enums.size(); ++i) {
        auto p = b.addProperty(
            QByteArray::fromStdString(surface_->enums[i].qml), "QJSValue", QMetaType::fromType<QJSValue>());
        p.setWritable(false);
        p.setConstant(true);
        props_.push_back({Prop::Enum, i, -1});
    }
    meta_.reset(b.toMetaObject());
}

const QMetaObject* ViewBackend::metaObject() const { return meta_ ? meta_.get() : QObject::metaObject(); }

void* ViewBackend::qt_metacast(const char* clname)
{
    if (clname && std::strcmp(clname, "lcn::qt_host::view::ViewBackend") == 0) return static_cast<void*>(this);
    return QObject::qt_metacast(clname);
}

int ViewBackend::qt_metacall(QMetaObject::Call c, int id, void** a)
{
    id = QObject::qt_metacall(c, id, a);
    if (id < 0) return id;
    const int nprops = static_cast<int>(props_.size());
    switch (c) {
    case QMetaObject::ReadProperty: {
        if (id < nprops) {
            const PropEntry& p = props_[static_cast<std::size_t>(id)];
            switch (p.kind) {
            case Prop::Ready:
                *reinterpret_cast<bool*>(a[0]) = ready_;
                break;
            case Prop::State:
                *reinterpret_cast<QJSValue*>(a[0]) = state_.at(static_cast<qsizetype>(p.index));
                break;
            case Prop::Model: {
                ViewListModel* m = models_[p.index];
                m->requestStart();
                *reinterpret_cast<QObject**>(a[0]) = m;
                break;
            }
            case Prop::Enum:
                *reinterpret_cast<QJSValue*>(a[0]) = enums_[p.index];
                break;
            }
        }
        return id - nprops;
    }
    case QMetaObject::WriteProperty:
    case QMetaObject::ResetProperty:
    case QMetaObject::BindableProperty:
    case QMetaObject::RegisterPropertyMetaType:
        return id - nprops;
    case QMetaObject::InvokeMetaMethod: {
        const int nslots = static_cast<int>(slots_.size());
        if (id < signalCount_) {
            QMetaObject::activate(this, meta_.get(), id, a);
        } else if (id - signalCount_ < nslots) {
            const SlotEntry& s = slots_[static_cast<std::size_t>(id - signalCount_)];
            const QJSValue undef;
            const QJSValue& a1 = s.args >= 1 ? *reinterpret_cast<const QJSValue*>(a[1]) : undef;
            const QJSValue& a2 = s.args >= 2 ? *reinterpret_cast<const QJSValue*>(a[2]) : undef;
            ViewCall* call = s.kind == Slot::Method ? callMethod(surface_->methods[s.index], a1)
                                                    : callTransfer(surface_->transfers[s.index], a1, a2);
            if (a[0]) *reinterpret_cast<QObject**>(a[0]) = call;
        }
        return id - signalCount_ - nslots;
    }
    case QMetaObject::RegisterMethodArgumentMetaType:
        return id - signalCount_ - static_cast<int>(slots_.size());
    default:
        return id;
    }
}

void ViewBackend::activate(int localSignal, const QJSValue* arg)
{
    if (!meta_) return;
    void* argv[] = {nullptr, const_cast<QJSValue*>(arg)};
    QMetaObject::activate(this, meta_.get(), localSignal, argv);
}

void ViewBackend::connectNotify(const QMetaMethod& signal)
{
    if (!meta_) return;
    const int local = signal.methodIndex() - meta_->methodOffset();
    if (auto it = signalToMember_.find(local); it != signalToMember_.end()) {
        wantedSignals_.insert(it->second);
        subscribeSignal(it->second);
    }
}

// ── Lifecycle ────────────────────────────────────────────────────────────────

void ViewBackend::setReady(bool ready)
{
    if (ready_ == ready) return;
    ready_ = ready;
    activate(readySignal_, nullptr);
    for (ViewListModel* m : models_) {
        if (ready)
            m->backendReady();
        else
            m->stop();
    }
}

void ViewBackend::start(std::uint64_t opening)
{
    if (started_ || !session_ || !context_ || !session_->use(opening)) return;
    started_ = true;
    opening_ = opening;
    const std::uint64_t seq = ++startSeq_;
    std::string refusedAll;
    for (std::size_t idx : wantedSignals_) refusedAll = subscribeSignal(idx);
    if (!signalSubs_.empty()) refusedAll.clear();
    const ViewStateConvention& vs = surface_->state;
    if (!vs.present) {
        // No state whose changes would be refused as well: a view that hears nothing it asked for is not open.
        if (!refusedAll.empty()) {
            session_->failed(opening, refusedAll, "none of the backend's events can be heard");
            return;
        }
        started();
        return;
    }
    starting_ = true;
    QPointer<ViewBackend> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    if (vs.changed) {
        const schema::At payload = vs.changed->payloadSchema;
        std::string refused;
        stateSub_ = session_->subscribe(
            vs.changed->id,
            [self, exec, gen, at, seq, payload](std::span<const std::uint8_t> b) {
                std::vector<std::uint8_t> copy(b.begin(), b.end());
                exec->post(::logos::sdk::Closure([self, gen, at, seq, payload, data = std::move(copy)]() {
                    if (!self || gen->load(std::memory_order_acquire) != at || self->startSeq_ != seq) return;
                    auto v = cbor::decode(data);
                    std::vector<cbor::Value> path;
                    if (!v || !schema::validate(payload, *v, path, false)) {
                        qWarning() << "Logos.View: a view-state change does not match its contract";
                        return;
                    }
                    if (self->starting_)
                        self->earlyState_.push_back(std::move(*v));
                    else
                        self->applyState(*v);
                }));
            },
            &refused);
        if (stateSub_ == 0u) {  // a state that never changes is no state
            session_->failed(opening, refused, "the view state's changes cannot be heard");
            return;
        }
    }
    callRaw(*vs.getter, vs.getterFailure, cbor::Value::map({}),
        vs.getter->sensitiveRequest || vs.getter->sensitiveResponse, [self, seq](Outcome& o) {
            if (!self || self->startSeq_ != seq) return;
            if (!o.ok) {
                qWarning().noquote() << QStringLiteral("Logos.View: get_view_state failed with %1").arg(o.code);
                const QJSValue message = o.error.property(QStringLiteral("message"));
                self->session_->failed(self->opening_, o.code.toStdString(),
                    message.isString() ? message.toString().toStdString() : std::string());
                return;
            }
            self->starting_ = false;
            self->applyState(o.answer, /*whole=*/true);
            auto early = std::move(self->earlyState_);
            self->earlyState_.clear();
            for (const auto& v : early) self->applyState(v);
            self->started();
        });
}

void ViewBackend::started()
{
    session_->serves(opening_);
    setReady(true);
}

void ViewBackend::lost(const QString& code, const QString& message)
{
    setReady(false);
    // Before the session has a new opening: no chunk, and no `cancel`, may reach a backend that did not begin the
    // transfer. Between two of its calls nothing else would end it. One that is finalized needs the backend no more.
    auto runs = std::move(runs_);
    runs_.clear();
    if (context_ && context_->engine()) {
        for (const auto& weak : runs) {
            const auto run = weak.lock();
            if (!run || run->finished || run->finalized) continue;
            transferFail(run, errors::make(*context_->engine(), runtimeKind(), code, message), code);
        }
    }
    unsubscribeAll();
    ++startSeq_;
    started_ = false;
    starting_ = false;
}

void ViewBackend::stopped(const QString& code, const QString& message)
{
    if (!context_ || !context_->engine()) return;
    QJSValue error = errors::make(*context_->engine(), runtimeKind(), code, message);
    activate(stoppedSignal_, &error);
}

void ViewBackend::unsubscribeAll()
{
    if (session_) {
        if (stateSub_ != 0u) session_->unsubscribe(stateSub_);
        for (const auto& [_, sub] : signalSubs_) {
            if (sub != 0u) session_->unsubscribe(sub);
        }
    }
    stateSub_ = 0u;
    signalSubs_.clear();
    earlyState_.clear();
}

void ViewBackend::shutdown()
{
    unsubscribeAll();
    for (ViewListModel* m : models_) m->stop();
}

// `whole`: the state that a start reads, so a field that it does not have is gone.
void ViewBackend::applyState(const cbor::Value& map, bool whole)
{
    if (!context_ || !context_->engine() || !map.is(cbor::Kind::Map)) return;
    QJSEngine& e = *context_->engine();
    const auto& fields = surface_->state.fields;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const cbor::Value* v = map.find(fields[i].wire);
        if (!v && !whole) continue;
        QJSValue next = v ? Codec::decode(e, fields[i].type, *v) : QJSValue();
        QJSValue& cur = state_[static_cast<qsizetype>(i)];
        const bool scalar = !next.isObject() && !cur.isObject();
        if (scalar && cur.strictlyEquals(next)) continue;
        cur = next;
        activate(stateSignal_[i], nullptr);
    }
}

std::string ViewBackend::subscribeSignal(std::size_t index)
{
    if (!session_ || !session_->isOpen() || !context_ || signalSubs_.count(index) != 0u) return {};
    const SignalMember& s = surface_->signalMembers[index];
    int local = -1;
    for (const auto& [sig, member] : signalToMember_) {
        if (member == index) local = sig;
    }
    QPointer<ViewBackend> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    const std::uint64_t seq = startSeq_;
    const schema::At payload = s.desc->payloadSchema;
    const QString name = QString::fromStdString(s.qml);
    std::string refused;
    const std::uint64_t subId
        = session_->subscribe(
            s.desc->id,
            [self, exec, gen, at, seq, payload, local, name](std::span<const std::uint8_t> b) {
                std::vector<std::uint8_t> copy(b.begin(), b.end());
                exec->post(::logos::sdk::Closure([self, gen, at, seq, payload, local, name, data = std::move(copy)]() {
                    if (!self || gen->load(std::memory_order_acquire) != at || self->startSeq_ != seq || !self->context_
                        || !self->context_->engine()) {
                        return;
                    }
                    auto v = cbor::decode(data);
                    std::vector<cbor::Value> path;
                    if (!v || !schema::validate(payload, *v, path, false)) {
                        qWarning().noquote()
                            << QStringLiteral("Logos.View: an event for %1 does not match its contract").arg(name);
                        return;
                    }
                    QJSValue event = Codec::decode(*self->context_->engine(), payload, *v);
                    self->activate(local, &event);
                }));
            },
            &refused);
    if (subId != 0u) {
        signalSubs_[index] = subId;
        return {};
    }
    // Refused for good, the view goes on without this signal; else the session opens the route again.
    qWarning().noquote()
        << QStringLiteral("Logos.View: %1 cannot be heard, %2").arg(name, QString::fromStdString(refused));
    return refused;
}

// ── Calls ────────────────────────────────────────────────────────────────────

std::uint64_t ViewBackend::callRaw(
    const MethodDesc& d, const FailureArm& failure, cbor::Value&& request, bool sensitive, OutcomeFn done, bool shown)
{
    std::vector<std::uint8_t> bytes = cbor::encode(request);
    if (sensitive) request.wipe_tree();
    if (!session_ || !context_) {
        ::logos::sdk::wipe(bytes);
        return 0u;
    }
    QPointer<ViewBackend> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    auto keep = surface_;
    const MethodDesc* dp = &d;
    const FailureArm* fp = &failure;
    auto onDone = [self, exec, gen, at, keep, dp, fp, shown, done = std::move(done)](CallResult res) mutable {
        auto resBox = std::make_shared<CallResult>(std::move(res));
        const bool posted = exec->post(
            ::logos::sdk::Closure([self, gen, at, keep, dp, fp, shown, done = std::move(done), resBox]() mutable {
                const bool marked = dp->sensitiveResponse;
                const bool live
                    = self && gen->load(std::memory_order_acquire) == at && self->context_ && self->context_->engine();
                bool decoded = false;
                bool treeEmptied = false;
                if (live) {
                    QJSEngine& e = *self->context_->engine();
                    Outcome o;
                    if (!resBox->ok()) {
                        o.code = QString::fromStdString(resBox->errorCode);
                        o.error = errors::make(e, runtimeKind(), o.code, QString::fromStdString(resBox->message));
                    } else if (auto v = cbor::decode(resBox->payloadCbor); !v) {
                        o.code = QStringLiteral("SCHEMA_MISMATCH");
                        o.error = errors::make(e, runtimeKind(), o.code, QStringLiteral("the answer is not CBOR"));
                    } else {
                        decoded = true;
                        Answer a = mapAnswer(e, *dp, *fp, *v, shown);
                        o.ok = a.ok;
                        if (a.ok) {
                            o.value = a.value;
                            o.answer = std::move(*v);
                        } else {
                            o.error = a.value;
                            o.code = a.code;
                            if (marked) {
                                v->wipe_tree();
                                treeEmptied = emptied(*v);
                            }
                        }
                    }
                    const bool answered = o.ok && decoded;
                    if (done) done(o);
                    if (marked) {
                        o.answer.wipe_tree();
                        if (answered) treeEmptied = emptied(o.answer);
                    }
                }
                if (marked) {
                    ::logos::sdk::wipe(resBox->payloadCbor);
                    if (const auto& probe = markedWipeProbe()) {
                        probe(MarkedWipe{dp->bare, false, !live, memoryOf(resBox->payloadCbor), decoded, treeEmptied});
                    }
                }
            }));
        if (!posted && dp->sensitiveResponse) {
            // Executor already closed (view gone): wipe bytes immediately without decoding!
            ::logos::sdk::wipe(resBox->payloadCbor);
            if (const auto& probe = markedWipeProbe()) {
                probe(MarkedWipe{dp->bare, false, true, memoryOf(resBox->payloadCbor), false, false});
            }
        }
    };

    const std::uint64_t id = session_->submitCall(d.bare, bytes, std::move(onDone), 0u, sensitive);
    if (sensitive) {
        ::logos::sdk::wipe(bytes);
        if (const auto& probe = markedWipeProbe()) {
            probe(MarkedWipe{d.bare, true, false, memoryOf(bytes), false, emptied(request)});
        }
    }
    return id;
}

ViewCall* ViewBackend::rejected(
    const QString& member, bool sensitive, const QString& kind, const QString& code, const QString& message)
{
    ViewCall* call = context_->newCall(member, sensitive);
    call->rejectWith(kind, code, message);
    return call;
}

ViewCall* ViewBackend::callMethod(const MethodMember& m, const QJSValue& params)
{
    if (!context_) return nullptr;
    const QString member = QString::fromStdString(m.qml);
    const MethodDesc& d = *m.desc;
    const bool sensitive = d.sensitiveRequest || d.sensitiveResponse;
    if (!ready_) return rejected(member, sensitive, runtimeKind(), QStringLiteral("NOT_READY"));

    cbor::Value request = cbor::Value::map({});
    if (m.takesParams) {
        auto enc = Codec::encode(d.requestSchema, params);
        if (!enc)
            return rejected(member, sensitive, schemaKind(), QStringLiteral("INVALID_PARAMS"), enc.error().message());
        request = std::move(*enc);
    }
    ViewCall* call = context_->newCall(member, sensitive);
    QPointer<ViewCall> guard(call);
    const std::uint64_t id = callRaw(
        d, m.failure, std::move(request), sensitive,
        [guard](Outcome& o) {
            if (!guard) return;
            if (o.ok)
                guard->resolve(o.value);
            else
                guard->reject(o.error, o.code);
        },
        m.shownAnswer);
    std::weak_ptr<IRouteSession> weak = session_;
    call->setOnCancel([weak, id] {
        if (auto s = weak.lock(); s && id != 0u) s->cancelCall(id);
    });
    return call;
}

// ── Transfers ────────────────────────────────────────────────────────────────

ViewCall* ViewBackend::callTransfer(const TransferMember& t, const QJSValue& fileOrTarget, const QJSValue& params)
{
    if (!context_) return nullptr;
    const QString member = QString::fromStdString(t.qml);
    const bool sensitive = t.chunkMarked || t.init->sensitiveRequest || t.init->sensitiveResponse
        || t.finalize->sensitiveRequest || t.finalize->sensitiveResponse;
    if (!ready_) return rejected(member, sensitive, runtimeKind(), QStringLiteral("NOT_READY"));
    if (!context_->services()) {
        return rejected(
            member, sensitive, runtimeKind(), QStringLiteral("UNAVAILABLE"), QStringLiteral("no host services"));
    }

    auto run = std::make_shared<TransferRun>();
    run->t = &t;
    QObject* obj = fileOrTarget.isQObject() ? fileOrTarget.toQObject() : nullptr;
    if (t.direction == Direction::Upload) {
        auto* f = qobject_cast<ViewFile*>(obj);
        if (!f || f->context() != context_ || f->isClosed()) {
            return rejected(member, sensitive, runtimeKind(), QStringLiteral("BAD_FILE"),
                QStringLiteral("not a File this view picked"));
        }
        run->file = f;
        run->fileId = f->fileId();
        run->hasTotal = true;
        run->total = f->bytes();
    } else {
        auto* s = qobject_cast<ViewSaveTarget*>(obj);
        if (!s || s->context() != context_ || s->isClosed() || s->isUsed()) {
            return rejected(member, sensitive, runtimeKind(), QStringLiteral("BAD_FILE"),
                QStringLiteral("not an unused SaveTarget this view made"));
        }
        run->target = s;
        run->fileId = s->fileId();
    }

    EncodeOptions opts;
    if (t.initTakesFilename) opts.hostKeys.insert("filename");
    if (t.initTakesChunkSize) opts.hostKeys.insert("chunk_size");
    QJSValue p = params.isUndefined() && context_->engine() ? context_->engine()->newObject() : params;
    auto enc = Codec::encode(t.init->requestSchema, p, opts);
    if (!enc) return rejected(member, sensitive, schemaKind(), QStringLiteral("INVALID_PARAMS"), enc.error().message());
    cbor::Value init = std::move(*enc);
    if (t.initTakesFilename) {
        init.entries().push_back(
            cbor::Entry{cbor::Value::text("filename"), cbor::Value::text(run->file->name().toStdString())});
    }
    if (t.initTakesChunkSize) {
        init.entries().push_back(cbor::Entry{cbor::Value::text("chunk_size"), cbor::Value::uint(t.chunkBytes)});
    }
    if (!opts.hostKeys.empty()) {
        std::vector<cbor::Value> path;
        if (!schema::validate(t.init->requestSchema, init, path, t.init->sensitiveRequest)) {
            return rejected(member, sensitive, schemaKind(), QStringLiteral("INVALID_PARAMS"),
                QStringLiteral("the init request does not match its contract"));
        }
    }
    run->initRequest = std::move(init);
    if (run->target) run->target->markUsed();

    ViewCall* call = context_->newCall(member, sensitive);
    run->call = call;
    QPointer<ViewBackend> self(this);
    std::weak_ptr<TransferRun> weak = run;
    std::erase_if(runs_, [](const std::weak_ptr<TransferRun>& r) { return r.expired(); });
    runs_.push_back(run);
    call->setOnCancel([self, weak] {
        auto r = weak.lock();
        if (!self || !r || r->finished) return;
        self->transferStop(r);
    });
    if (t.direction == Direction::Upload)
        uploadRead(run);
    else
        transferInit(run);
    return call;
}

void ViewBackend::transferInit(const Run& run)
{
    const TransferMember& t = *run->t;
    QPointer<ViewBackend> self(this);
    const bool flag = t.init->sensitiveRequest || t.init->sensitiveResponse;
    run->inflight = callRaw(*t.init, t.initFailure, std::move(run->initRequest), flag, [self, run](Outcome& o) {
        if (!self || run->finished) return;
        run->inflight = 0u;
        if (!o.ok) return self->transferFail(run, o.error, o.code);
        const cbor::Value* s = o.answer.find("session");
        if (!s) {
            QJSValue err = errors::make(*self->context_->engine(), runtimeKind(), QStringLiteral("SCHEMA_MISMATCH"),
                QStringLiteral("init answered no session"));
            return self->transferFail(run, err, QStringLiteral("SCHEMA_MISMATCH"));
        }
        run->session = *s;
        run->hasSession = true;
        if (run->t->direction == Direction::Download) {
            if (const cbor::Value* size = run->t->init->sensitiveResponse ? nullptr : o.answer.find("size");
                size && size->is(cbor::Kind::Uint)) {
                run->hasTotal = true;
                run->total = size->arg();
            }
            self->downloadChunk(run);
        } else if (run->buffer.empty()) {
            self->transferFinalize(run);
        } else {
            self->uploadChunk(run);
        }
    });
}

void ViewBackend::uploadRead(const Run& run)
{
    if (!context_ || !context_->services()) return;
    QPointer<ViewBackend> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    context_->services()->readFile(run->fileId, run->bytes, static_cast<std::uint32_t>(run->t->chunkBytes),
        [self, exec, gen, at, run](FileReadResult r) {
            (void)exec->post(::logos::sdk::Closure([self, gen, at, run, r = std::move(r)]() mutable {
                if (!self || gen->load(std::memory_order_acquire) != at || run->finished) {
                    ::logos::sdk::wipe(r.data);
                    return;
                }
                if (!r.ok()) {
                    const QString code = QString::fromStdString(r.errorCode);
                    QJSValue err = errors::make(
                        *self->context_->engine(), runtimeKind(), code, QString::fromStdString(r.message));
                    return self->transferFail(run, err, code);
                }
                self->uploadGot(run, std::move(r.data));
            }));
        });
}

void ViewBackend::uploadGot(const Run& run, std::vector<std::uint8_t>&& data)
{
    run->wipeBuffer();
    run->buffer = std::move(data);
    if (!run->hasSession) return transferInit(run);
    if (run->buffer.empty()) return transferFinalize(run);
    uploadChunk(run);
}

void ViewBackend::uploadChunk(const Run& run)
{
    const TransferMember& t = *run->t;
    const std::size_t n = run->buffer.size();
    cbor::Value req = cbor::Value::map({cbor::Entry{cbor::Value::text("session"), run->session},
        cbor::Entry{cbor::Value::text("data"), cbor::Value::bytes(run->buffer)}});
    run->wipeBuffer();
    QPointer<ViewBackend> self(this);
    run->inflight = callRaw(*t.chunk, t.chunkFailure, std::move(req), t.chunkMarked || t.chunk->sensitiveResponse,
        [self, run, n](Outcome& o) {
            if (!self || run->finished) return;
            run->inflight = 0u;
            if (!o.ok) return self->transferFail(run, o.error, o.code);
            run->bytes += n;
            self->transferProgress(run);
            if (n < run->t->chunkBytes) return self->transferFinalize(run);
            self->uploadRead(run);
        });
}

void ViewBackend::downloadChunk(const Run& run)
{
    const TransferMember& t = *run->t;
    std::vector<cbor::Entry> e{cbor::Entry{cbor::Value::text("session"), run->session}};
    if (t.chunkTakesMax) e.push_back(cbor::Entry{cbor::Value::text("max"), cbor::Value::uint(t.chunkBytes)});
    QPointer<ViewBackend> self(this);
    run->inflight = callRaw(*t.chunk, t.chunkFailure, cbor::Value::map(std::move(e)),
        t.chunkMarked || t.chunk->sensitiveRequest, [self, run](Outcome& o) {
            if (!self || run->finished) return;
            run->inflight = 0u;
            if (!o.ok) return self->transferFail(run, o.error, o.code);
            const cbor::Value* data = o.answer.find("data");
            const cbor::Value* eof = o.answer.find("eof");
            const bool end = eof && eof->as_bool();
            run->wipeBuffer();
            if (data && data->is(cbor::Kind::Bytes)) {
                run->buffer.assign(data->data().begin(), data->data().end());
            }
            if (!run->buffer.empty()) return self->downloadWrite(run, end);
            if (end) return self->transferFinalize(run);
            self->downloadChunk(run);
        });
}

void ViewBackend::downloadWrite(const Run& run, bool eof)
{
    if (!context_ || !context_->services()) return;
    QPointer<ViewBackend> self(this);
    QtMainExecutor* exec = context_->executor();
    auto gen = context_->generationToken();
    const std::uint64_t at = gen->load(std::memory_order_acquire);
    const std::size_t from = run->bufferAt;
    const std::uint64_t n = std::min<std::size_t>(run->buffer.size() - from, IRouteSession::kMaxFileChunkBytes);
    context_->services()->writeFile(run->fileId, std::span<const std::uint8_t>(run->buffer).subspan(from, n),
        run->marked(), [self, exec, gen, at, run, n, eof](FileWriteResult r) {
            exec->post(::logos::sdk::Closure([self, gen, at, run, n, eof, r = std::move(r)]() {
                if (!self || gen->load(std::memory_order_acquire) != at || run->finished) return run->wipeBuffer();
                QJSEngine& e = *self->context_->engine();
                if (!r.ok()) {
                    run->wipeBuffer();
                    const QString code = QString::fromStdString(r.errorCode);
                    QJSValue err = errors::make(e, runtimeKind(), code, QString::fromStdString(r.message));
                    return self->transferFail(run, err, code);
                }
                if (!r.hasWritten || r.written != run->bytes + n) {
                    run->wipeBuffer();
                    const QString code = QStringLiteral("MODULE_ERROR");
                    QJSValue err = errors::make(
                        e, runtimeKind(), code, QStringLiteral("the saved file's length is not the length written"));
                    return self->transferFail(run, err, code);
                }
                run->bytes += n;
                run->bufferAt += n;
                self->transferProgress(run);
                if (run->bufferAt < run->buffer.size()) return self->downloadWrite(run, eof);
                run->wipeBuffer();
                if (eof) return self->transferFinalize(run);
                self->downloadChunk(run);
            }));
        });
}

void ViewBackend::transferFinalize(const Run& run)
{
    const TransferMember& t = *run->t;
    cbor::Value req = cbor::Value::map({cbor::Entry{cbor::Value::text("session"), run->session}});
    QPointer<ViewBackend> self(this);
    run->inflight = callRaw(*t.finalize, t.finalizeFailure, std::move(req),
        t.finalize->sensitiveRequest || t.finalize->sensitiveResponse, [self, run](Outcome& o) {
            if (!self || run->finished) return;
            run->inflight = 0u;
            if (!o.ok) return self->transferFail(run, o.error, o.code);
            run->finalized = true;
            if (!run->target) {
                run->finished = true;
                if (run->call) run->call->resolve(o.value);
                return;
            }
            ViewContext* ctx = self->context_;
            if (!ctx || !ctx->services()) {
                QJSValue err = errors::make(*self->context_->engine(), runtimeKind(), QStringLiteral("UNAVAILABLE"));
                return self->transferFail(run, err, QStringLiteral("UNAVAILABLE"));
            }
            QJSValue value = o.value;
            ctx->services()->commitSave(run->fileId, run->bytes, [self, run, value](const HostError& e) {
                if (!self || run->finished) return;
                if (e.isError()) {
                    QJSValue err = errors::make(*self->context_->engine(), runtimeKind(), e.code, e.message);
                    return self->transferFail(run, err, e.code);
                }
                run->finished = true;
                if (run->target) {
                    run->target->markCommitted();
                    run->target->close();
                }
                if (run->call) run->call->resolve(value);
            });
        });
}

void ViewBackend::transferProgress(const Run& run)
{
    if (!run->call || !context_ || !context_->engine()) return;
    QJSValue p = context_->engine()->newObject();
    p.setProperty(QStringLiteral("bytes"), static_cast<double>(run->bytes));
    if (run->hasTotal) p.setProperty(QStringLiteral("total"), static_cast<double>(run->total));
    run->call->deliverProgress(p);
}

void ViewBackend::transferStop(const Run& run)
{
    if (run->finished) return;
    run->finished = true;
    run->wipeBuffer();
    run->initRequest.wipe_tree();
    if (run->inflight != 0u && session_) session_->cancelCall(run->inflight);
    run->inflight = 0u;
    const TransferMember& t = *run->t;
    if (t.cancel && run->hasSession && !run->finalized) {
        callRaw(*t.cancel, kNoFailure, cbor::Value::map({cbor::Entry{cbor::Value::text("session"), run->session}}),
            t.cancel->sensitiveRequest || t.cancel->sensitiveResponse, {});
    }
    if (run->target) run->target->close();
}

void ViewBackend::transferFail(const Run& run, const QJSValue& error, const QString& code)
{
    if (run->finished) return;
    transferStop(run);
    if (run->call) run->call->reject(error, code);
}

}  // namespace lcn::qt_host::view
