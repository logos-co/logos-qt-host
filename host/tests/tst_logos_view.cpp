// tst_logos_view.cpp: comprehensive unit + Form A E2E tests for `Logos.View 1.0` (`Backend` +
// `Host`) inside `QmlAdapter` [B2-C1, O4, G1035, G1109, CONSENT-PROMPT.md §2.2]:
//   1. `O4`: `Host.prompt` is absent (`undefined`) and `.lcnbd` methods with `sensitive_request`
//      without `_as_typed` are refused fail-closed;
//   2. Standalone view (no `backend.lcnbd`/`backend.schema.cbor`) loads with `Backend.ready=false`;
//      half-present pair and symlinked `backend.lcnbd` fail closed;
//   3. `ViewHost::checkTitle` & `checkFilters` reject C0, DEL, C1, U+2028/U+2029, and bidi controls
//      (`U+202E`, `U+2066`, `U+200E`, `U+061C`) before reaching `HostServices`;
//   4. Legacy `logos.*` imports remain refused by the sandbox (`NC-B2-2`);
//   5. Real `S1` `logos::sdk::RouteSet` (`RuntimeRouteSession`) via mock runtime control binding:
//      - Async `prepare_open_route` off GUI thread (init returns before route completes);
//      - `get_view_state` + `view_state_changed_event` reactive properties;
//      - Normal method + domain failure arm + broadcast signal;
//      - `ViewListModel` lazy snapshot + delta insert/update/remove;
//      - Sensitive request/response CBOR byte & tree wiping (`[G1035]`, `setMarkedWipeProbe`);
//      - `G1109` strict teardown ordering: pending call cancelled & route released BEFORE
//        `engine->setInterrupted(true)` and `onWithdraw`;
//   6. Linux Form A E2E (`FormAViewHost` + `createFormAHostServices` over `socketpair` +
//      `SCM_RIGHTS`): `active`/`density`, `Host.pickFile` + `Backend.upload`, 8-open-read-fd cap
//      (`TOO_MANY_FILES`), and `Host.saveFile` + `Backend.download` + `save_commit_ok`.

#include "CborMin.hpp"
#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"
#include "view/ContractDesc.hpp"
#include "view/ViewBackend.hpp"
#include "view/ViewContext.hpp"
#include "view/ViewHost.hpp"
#if defined(__linux__)
#include "ChannelWire.hpp"
#include "FormAViewHost.hpp"
#include "view/FormAHostServices.hpp"
#endif

#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>
#include <logos/sdk/cbor.hpp>

#include <QAbstractItemModel>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QTest>
#include <QVariant>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace cbor = logos::sdk::cbor;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_logos_view.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

void writeBytes(const fs::path& p, const Bytes& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void writeText(const fs::path& p, std::string_view text)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(text.data(), static_cast<std::streamsize>(text.size()));
}

cbor::Value cborMap(std::initializer_list<std::pair<std::string, cbor::Value>> entries)
{
    std::vector<cbor::Entry> m;
    m.reserve(entries.size());
    for (const auto& [k, v] : entries) {
        m.push_back(cbor::Entry{cbor::Value::text(k), v});
    }
    return cbor::Value::map(std::move(m));
}

cbor::Value cborArr(std::initializer_list<cbor::Value> items)
{
    std::vector<cbor::Value> a;
    a.reserve(items.size());
    for (const auto& it : items) a.push_back(it);
    return cbor::Value::array(std::move(a));
}

Bytes encodeConfig(std::string_view folder)
{
    const Bytes val = cbor::encode(cborMap({{"resource_folder", cbor::Value::text(std::string(folder))}}));
    const Bytes schemaRoot(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end());
    const Bytes subtreeRoot(
        lcn::qt_host::kQtViewConfigSubtreeRoot.begin(), lcn::qt_host::kQtViewConfigSubtreeRoot.end());

    return cbor::encode(cborMap({
        {"value", cbor::Value::bytes(val)},
        {"value_revision", cbor::Value::uint(1u)},
        {"schema_commitment",
            cborMap({
                {"hash_suite", cbor::Value::text("logos.hash-suite.blake3-256")},
                {"schema_root", cbor::Value::bytes(schemaRoot)},
                {"hash_profile", cbor::Value::text("logos.hash-profile.2026-08.choice-index")},
                {"commitment_model", cbor::Value::text("logos.commitment-model.2026-10")},
                {"schema_subtree_root", cbor::Value::bytes(subtreeRoot)},
            })},
    }));
}

Bytes encodeViewCbor(std::string_view entry, std::string_view title)
{
    return cbor::encode(cborMap({
        {"entry", cbor::Value::text(std::string(entry))},
        {"title", cbor::Value::text(std::string(title))},
        {"format", cbor::Value::uint(1u)},
        {"stub_format", cbor::Value::uint(1u)},
    }));
}

// Helpers to build valid `.lcnbd` schema AST nodes.
cbor::Value primNode(std::string scalar)
{
    return cborMap({{"node", cbor::Value::text("primitive")}, {"scalar", cbor::Value::text(std::move(scalar))}});
}

cbor::Value mapFieldNode(std::string name, bool optional, cbor::Value node)
{
    return cborMap({
        {"name", cbor::Value::text(std::move(name))},
        {"optional", cbor::Value::boolean(optional)},
        {"node", std::move(node)},
    });
}

cbor::Value mapNode(std::initializer_list<cbor::Value> fields)
{
    std::vector<cbor::Value> order;
    for (std::size_t i = 0; i < fields.size(); ++i) order.push_back(cbor::Value::uint(i));
    return cborMap({
        {"node", cbor::Value::text("map")},
        {"fields", cborArr(fields)},
        {"order", cbor::Value::array(std::move(order))},
    });
}

cbor::Value listNode(cbor::Value elem)
{
    return cborMap({{"node", cbor::Value::text("list")}, {"element", std::move(elem)}});
}

cbor::Value litTextNode(std::string s)
{
    return cborMap({
        {"node", cbor::Value::text("literal")},
        {"literal", cborMap({{"scalar", cbor::Value::text("tstr")}, {"value_text", cbor::Value::text(std::move(s))}})},
    });
}

cbor::Value declEntry(std::string name, cbor::Value body)
{
    return cborMap({
        {"kind", cbor::Value::text("type")},
        {"name", cbor::Value::text(std::move(name))},
        {"body", std::move(body)},
    });
}

cbor::Value methodEntry(std::string bare, std::string req, std::string resp, bool sensReq = false, bool sensResp = false)
{
    return cborMap({
        {"bare", cbor::Value::text(bare)},
        {"name", cbor::Value::text("demo.backend." + bare)},
        {"namespace", cbor::Value::text("demo.backend")},
        {"request", cbor::Value::text(std::move(req))},
        {"response", cbor::Value::text(std::move(resp))},
        {"doc", cbor::Value::uint(0u)},
        {"sensitive_request", cbor::Value::boolean(sensReq)},
        {"sensitive_response", cbor::Value::boolean(sensResp)},
    });
}

cbor::Value eventEntry(std::string id)
{
    return cborMap({
        {"id", cbor::Value::text(std::move(id))},
        {"namespace", cbor::Value::text("demo.backend")},
        {"doc", cbor::Value::uint(0u)},
    });
}

cbor::Value choicePlanLeaf(std::uint64_t arm)
{
    return cborMap({{"plan", cbor::Value::text("leaf")}, {"arm", cbor::Value::uint(arm)}});
}

// Choice between arm 0 (success map) and arm 1 (`{failure: {code, message}}`) decided by field "failure".
cbor::Value resultOrFailureChoice(cbor::Value okArm)
{
    cbor::Value failArm = mapNode({
        mapFieldNode("failure", false,
            mapNode({
                mapFieldNode("code", false, primNode("tstr")),
                mapFieldNode("message", false, primNode("tstr")),
            })),
    });
    cbor::Value plan = cborMap({
        {"plan", cbor::Value::text("test")},
        {"test", cbor::Value::text("map-field literal")},
        {"field", cbor::Value::text("failure")},
        {"branches",
            cborArr({
                cborMap({
                    {"outcome", cborMap({{"outcome", cbor::Value::text("absent")}})},
                    {"next", choicePlanLeaf(0u)},
                }),
                cborMap({
                    {"outcome", cborMap({{"outcome", cbor::Value::text("other")}})},
                    {"next", choicePlanLeaf(1u)},
                }),
            })},
    });
    return cborMap({
        {"node", cbor::Value::text("choice")},
        {"arms", cborArr({std::move(okArm), std::move(failArm)})},
        {"plan", std::move(plan)},
    });
}

// Choice for list delta ops discriminated by `op`: "insert" (0), "update" (1), "remove" (2).
cbor::Value deltaItemChoice(const cbor::Value& rowShape)
{
    cbor::Value ins = mapNode({
        mapFieldNode("op", false, litTextNode("insert")),
        mapFieldNode("index", false, primNode("uint32")),
        mapFieldNode("rows", false, listNode(rowShape)),
    });
    cbor::Value upd = mapNode({
        mapFieldNode("op", false, litTextNode("update")),
        mapFieldNode("index", false, primNode("uint32")),
        mapFieldNode("rows", false, listNode(rowShape)),
    });
    cbor::Value rem = mapNode({
        mapFieldNode("op", false, litTextNode("remove")),
        mapFieldNode("index", false, primNode("uint32")),
        mapFieldNode("count", false, primNode("uint32")),
    });
    auto litBranch = [](std::string val, std::uint64_t arm) {
        return cborMap({
            {"outcome",
                cborMap({
                    {"outcome", cbor::Value::text("literal")},
                    {"literal",
                        cborMap({
                            {"cbor", cbor::Value::text("tstr")},
                            {"value_text", cbor::Value::text(std::move(val))},
                        })},
                })},
            {"next", choicePlanLeaf(arm)},
        });
    };
    cbor::Value plan = cborMap({
        {"plan", cbor::Value::text("test")},
        {"test", cbor::Value::text("map-field literal")},
        {"field", cbor::Value::text("op")},
        {"branches", cborArr({litBranch("insert", 0u), litBranch("update", 1u), litBranch("remove", 2u)})},
    });
    return cborMap({
        {"node", cbor::Value::text("choice")},
        {"arms", cborArr({std::move(ins), std::move(upd), std::move(rem)})},
        {"plan", std::move(plan)},
    });
}

Bytes buildFullSampleLcnbd(const std::array<std::uint8_t, 32>& rootBytes, bool includeForbiddenPrompt = false)
{
    const cbor::Value emptyMap = mapNode({});
    const cbor::Value viewState = mapNode({
        mapFieldNode("status", false, primNode("tstr")),
        mapFieldNode("count", false, primNode("uint32")),
    });
    const cbor::Value rowShape = mapNode({
        mapFieldNode("id", false, primNode("tstr")),
        mapFieldNode("label", false, primNode("tstr")),
    });

    std::vector<cbor::Value> decls = {
        declEntry("empty", emptyMap),
        declEntry("view_state", viewState),
        declEntry("view_state_changed_event", viewState),
        declEntry("echo_req", mapNode({mapFieldNode("text", false, primNode("tstr"))})),
        declEntry("echo_resp", resultOrFailureChoice(mapNode({mapFieldNode("reply", false, primNode("tstr"))}))),
        declEntry("secret_req", mapNode({mapFieldNode("secret", false, primNode("tstr"))})),
        declEntry("secret_resp", mapNode({mapFieldNode("token", false, primNode("tstr"))})),
        declEntry("slow_req", emptyMap),
        declEntry("slow_resp", mapNode({mapFieldNode("done", false, primNode("bool"))})),
        declEntry("ping_event", mapNode({mapFieldNode("msg", false, primNode("tstr"))})),
        declEntry("items_snap_resp",
            mapNode({
                mapFieldNode("revision", false, primNode("uint64")),
                mapFieldNode("rows", false, listNode(rowShape)),
            })),
        declEntry("items_delta_event",
            mapNode({
                mapFieldNode("prev_revision", false, primNode("uint64")),
                mapFieldNode("new_revision", false, primNode("uint64")),
                mapFieldNode("ops", false, listNode(deltaItemChoice(rowShape))),
            })),
        declEntry("upload_init_req",
            mapNode({
                mapFieldNode("filename", true, primNode("tstr")),
                mapFieldNode("chunk_size", true, primNode("uint32")),
            })),
        declEntry("upload_init_resp", mapNode({mapFieldNode("session", false, primNode("tstr"))})),
        declEntry("upload_chunk_req",
            mapNode({
                mapFieldNode("session", false, primNode("tstr")),
                mapFieldNode("data", false, primNode("bstr")),
            })),
        declEntry("upload_chunk_resp", emptyMap),
        declEntry("upload_fin_req", mapNode({mapFieldNode("session", false, primNode("tstr"))})),
        declEntry("upload_fin_resp", mapNode({mapFieldNode("received", false, primNode("uint64"))})),
        declEntry("upload_cancel_req", mapNode({mapFieldNode("session", false, primNode("tstr"))})),
        declEntry("download_init_req", emptyMap),
        declEntry("download_init_resp",
            mapNode({
                mapFieldNode("session", false, primNode("tstr")),
                mapFieldNode("size", false, primNode("uint64")),
            })),
        declEntry("download_chunk_req",
            mapNode({
                mapFieldNode("session", false, primNode("tstr")),
                mapFieldNode("max", true, primNode("uint32")),
            })),
        declEntry("download_chunk_resp",
            mapNode({
                mapFieldNode("data", false, primNode("bstr")),
                mapFieldNode("eof", false, primNode("bool")),
            })),
        declEntry("download_fin_req", mapNode({mapFieldNode("session", false, primNode("tstr"))})),
        declEntry("download_fin_resp", mapNode({mapFieldNode("sent", false, primNode("uint64"))})),
        declEntry("download_cancel_req", mapNode({mapFieldNode("session", false, primNode("tstr"))})),
    };

    std::vector<cbor::Value> methods = {
        methodEntry("get_view_state", "empty", "view_state"),
        methodEntry("echo", "echo_req", "echo_resp"),
        methodEntry("send_secret_as_typed_to_show", "secret_req", "secret_resp", true, true),
        methodEntry("slow_call", "slow_req", "slow_resp"),
        methodEntry("items_snapshot", "empty", "items_snap_resp"),
        methodEntry("upload_init", "upload_init_req", "upload_init_resp"),
        methodEntry("upload_chunk", "upload_chunk_req", "upload_chunk_resp"),
        methodEntry("upload_finalize", "upload_fin_req", "upload_fin_resp"),
        methodEntry("upload_cancel", "upload_cancel_req", "empty"),
        methodEntry("download_init", "download_init_req", "download_init_resp"),
        methodEntry("download_chunk", "download_chunk_req", "download_chunk_resp"),
        methodEntry("download_finalize", "download_fin_req", "download_fin_resp"),
        methodEntry("download_cancel", "download_cancel_req", "empty"),
    };
    if (includeForbiddenPrompt) {
        // Sensitive request WITHOUT `_as_typed`: MUST be refused fail-closed under O4!
        methods.push_back(methodEntry("unlock_vault", "secret_req", "empty", true, false));
    }

    std::vector<cbor::Value> events = {
        eventEntry("view_state_changed_event"),
        eventEntry("ping_event"),
        eventEntry("items_delta_event"),
    };

    Bytes rootVec(rootBytes.begin(), rootBytes.end());
    cbor::Value doc = cborMap({
        {"namespace", cbor::Value::text("demo.backend")},
        {"role", cbor::Value::text("contract")},
        {"place", cbor::Value::text("primary")},
        {"module_name", cbor::Value::text("demo_backend")},
        {"root", cbor::Value::bytes(rootVec)},
        {"declarations", cbor::Value::array(std::move(decls))},
    });

    return cbor::encode(cborMap({
        {"format", cbor::Value::text("logos-binding-description")},
        {"version", cbor::Value::uint(1u)},
        {"binding", cborMap({{"module", cbor::Value::text("demo_backend")}})},
        {"documents", cborArr({std::move(doc)})},
        {"surface", cborMap({{"methods", cbor::Value::array(std::move(methods))},
                        {"events", cbor::Value::array(std::move(events))}})},
    }));
}

bool waitUntil(const std::function<bool()>& pred, int timeoutMs = 4000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return pred();
}

// ============================================================================
// Mock `logos_runtime_control_binding_t` exercising the real `S1` `RouteSet`!
// ============================================================================

struct MockRuntimeControl {
    std::mutex mu;
    std::vector<std::string> timeline;
    bool delayOpenRoute = false;
    bool holdSlowCall = true;
    std::atomic<int> openRouteCalls{0};
    std::atomic<int> routeReleased{0};
    std::atomic<int> slowCallCancelled{0};
    std::atomic<int> anyOpCalled{0};

    // Pending async open_route / slow_call completions so the test can control exact timing.
    struct PendingAsync {
        logos_async_callbacks_t cb{};
        std::string method;
        Bytes params;
        std::atomic<bool> completed{false};
        std::atomic<bool> cancelled{false};
        MockRuntimeControl* owner = nullptr;
    };
    std::vector<std::shared_ptr<PendingAsync>> heldOpenCalls;
    std::vector<std::shared_ptr<PendingAsync>> heldSlowCalls;

    struct SubEntry {
        logos_subscription_id_t id = 0;
        std::string eventName;
        logos_event_handler_t handler = nullptr;
        void* userData = nullptr;
    };
    logos_subscription_id_t nextSubId = 1u;
    std::vector<SubEntry> subs;

    // Upload/download backend state for transfer tests.
    Bytes uploadedBytes;
    Bytes downloadPayload;
    std::size_t downloadCursor = 0;

    void record(std::string step)
    {
        std::lock_guard<std::mutex> lock(mu);
        timeline.push_back(std::move(step));
    }

    static void completeWithBytes(
        const logos_async_callbacks_t& cb, logos_error_code_t code, const char* msg, const Bytes& bytes)
    {
        if (!cb.complete) return;
        auto* heapBytes = new Bytes(bytes);
        logos_response_owner_t owner{};
        owner.state = heapBytes;
        owner.release = [](void* st) { delete static_cast<Bytes*>(st); };
        logos_result_t r{};
        r.code = code;
        r.message = msg;
        cb.complete(cb.user_data, r, heapBytes->empty() ? nullptr : heapBytes->data(), heapBytes->size(), owner);
    }

    void completeHeldOpenRoutes()
    {
        std::vector<std::shared_ptr<PendingAsync>> list;
        {
            std::lock_guard<std::mutex> lock(mu);
            list.swap(heldOpenCalls);
        }
        for (auto& call : list) {
            if (call->completed.exchange(true)) continue;
            const Bytes resp = cbor::encode(cborMap({
                {"partial", cbor::Value::boolean(false)},
                {"routes",
                    cborArr({
                        cborMap({
                            {"route", cbor::Value::text("route-demo-1")},
                            {"module", cbor::Value::text("demo_backend")},
                            {"state", cbor::Value::text("ready")},
                        }),
                    })},
                {"continuations", cborArr({})},
            }));
            // Complete from a background thread to mirror real Runtime off-GUI delivery.
            std::thread([cb = call->cb, resp]() { completeWithBytes(cb, LOGOS_OK, nullptr, resp); }).detach();
        }
    }

    void emitEvent(const std::string& eventName, const Bytes& payload)
    {
        std::vector<SubEntry> targets;
        {
            std::lock_guard<std::mutex> lock(mu);
            for (const auto& s : subs) {
                if (s.eventName == eventName) targets.push_back(s);
            }
        }
        for (const auto& s : targets) {
            if (s.handler) s.handler(s.eventName.c_str(), payload.data(), payload.size(), s.userData);
        }
    }

    Bytes handleRouteMethod(const std::string& method, const Bytes& params)
    {
        auto dec = cbor::decode(params);
        if (method == "get_view_state") {
            return cbor::encode(cborMap({{"status", cbor::Value::text("idle")}, {"count", cbor::Value::uint(7u)}}));
        }
        if (method == "echo") {
            std::string txt;
            if (dec && dec->is(cbor::Kind::Map)) {
                if (const auto* t = dec->find("text"); t && t->is(cbor::Kind::Text)) txt.assign(t->text_view());
            }
            if (txt == "FAIL") {
                return cbor::encode(cborMap({
                    {"failure",
                        cborMap({
                            {"code", cbor::Value::text("NOT_FOUND")},
                            {"message", cbor::Value::text("item missing")},
                        })},
                }));
            }
            return cbor::encode(cborMap({{"reply", cbor::Value::text("echo:" + txt)}}));
        }
        if (method == "send_secret_as_typed_to_show") {
            std::string sec;
            if (dec && dec->is(cbor::Kind::Map)) {
                if (const auto* s = dec->find("secret"); s && s->is(cbor::Kind::Text)) sec.assign(s->text_view());
            }
            return cbor::encode(cborMap({{"token", cbor::Value::text("tok:" + sec)}}));
        }
        if (method == "items_snapshot") {
            return cbor::encode(cborMap({
                {"revision", cbor::Value::uint(1u)},
                {"rows",
                    cborArr({
                        cborMap({{"id", cbor::Value::text("a")}, {"label", cbor::Value::text("Alpha")}}),
                        cborMap({{"id", cbor::Value::text("b")}, {"label", cbor::Value::text("Beta")}}),
                    })},
            }));
        }
        if (method == "upload_init") {
            std::lock_guard<std::mutex> lock(mu);
            uploadedBytes.clear();
            return cbor::encode(cborMap({{"session", cbor::Value::text("up-1")}}));
        }
        if (method == "upload_chunk") {
            if (dec && dec->is(cbor::Kind::Map)) {
                if (const auto* d = dec->find("data"); d && d->is(cbor::Kind::Bytes)) {
                    std::lock_guard<std::mutex> lock(mu);
                    uploadedBytes.insert(uploadedBytes.end(), d->data().begin(), d->data().end());
                }
            }
            return cbor::encode(cborMap({}));
        }
        if (method == "upload_finalize") {
            std::uint64_t sz = 0;
            {
                std::lock_guard<std::mutex> lock(mu);
                sz = uploadedBytes.size();
            }
            return cbor::encode(cborMap({{"received", cbor::Value::uint(sz)}}));
        }
        if (method == "upload_cancel") {
            return cbor::encode(cborMap({}));
        }
        if (method == "download_init") {
            std::uint64_t sz = 0;
            {
                std::lock_guard<std::mutex> lock(mu);
                downloadCursor = 0;
                sz = downloadPayload.size();
            }
            return cbor::encode(cborMap({
                {"session", cbor::Value::text("dn-1")},
                {"size", cbor::Value::uint(sz)},
            }));
        }
        if (method == "download_chunk") {
            std::uint64_t maxLen = 5u;
            if (dec && dec->is(cbor::Kind::Map)) {
                if (const auto* l = dec->find("max"); l && l->is(cbor::Kind::Uint) && l->arg() > 0u) {
                    maxLen = std::min<std::uint64_t>(5u, l->arg());
                }
            }
            Bytes slice;
            bool eof = true;
            {
                std::lock_guard<std::mutex> lock(mu);
                if (downloadCursor < downloadPayload.size()) {
                    const std::size_t n = static_cast<std::size_t>(
                        std::min<std::uint64_t>(maxLen, downloadPayload.size() - downloadCursor));
                    slice.assign(downloadPayload.begin() + static_cast<std::ptrdiff_t>(downloadCursor),
                        downloadPayload.begin() + static_cast<std::ptrdiff_t>(downloadCursor + n));
                    downloadCursor += n;
                    eof = (downloadCursor >= downloadPayload.size());
                }
            }
            return cbor::encode(cborMap({
                {"data", cbor::Value::bytes(slice)},
                {"eof", cbor::Value::boolean(eof)},
            }));
        }
        if (method == "download_finalize") {
            std::uint64_t sz = 0;
            {
                std::lock_guard<std::mutex> lock(mu);
                sz = downloadPayload.size();
            }
            return cbor::encode(cborMap({{"sent", cbor::Value::uint(sz)}}));
        }
        if (method == "download_cancel") {
            return cbor::encode(cborMap({}));
        }
        if (method == "get_commitment") {
            Bytes sr(32u, 0xCCu);
            return cbor::encode(cborMap({
                {"commitment",
                    cborMap({
                        {"commitment_model", cbor::Value::text("logos.commitment-model.2026-10")},
                        {"hash_profile", cbor::Value::text("logos.hash-profile.2026-08.choice-index")},
                        {"hash_suite", cbor::Value::text("logos.hash-suite.blake3-256")},
                        {"schema_root", cbor::Value::bytes(sr)},
                    })},
            }));
        }
        return cbor::encode(cborMap({}));
    }

    static const logos_async_call_vtable_t* asyncCallVtable()
    {
        static const logos_async_call_vtable_t vt{
            LOGOS_ASYNC_CALL_ABI_VERSION,
            sizeof(logos_async_call_vtable_t),
            // submit
            [](logos_async_call_t* call) {
                auto* holder = static_cast<std::shared_ptr<PendingAsync>*>(call->state);
                if (!holder || !*holder) return;
                auto p = *holder;
                MockRuntimeControl* self = p->owner;
                if (p->method == "establish_route") {
                    self->openRouteCalls.fetch_add(1);
                    if (self->delayOpenRoute) {
                        std::lock_guard<std::mutex> lock(self->mu);
                        self->heldOpenCalls.push_back(p);
                        return;
                    }
                    if (!p->completed.exchange(true)) {
                        const Bytes resp = cbor::encode(cborMap({
                            {"partial", cbor::Value::boolean(false)},
                            {"routes",
                                cborArr({
                                    cborMap({
                                        {"route", cbor::Value::text("route-demo-1")},
                                        {"module", cbor::Value::text("demo_backend")},
                                        {"state", cbor::Value::text("ready")},
                                    }),
                                })},
                            {"continuations", cborArr({})},
                        }));
                        std::thread([cb = p->cb, resp]() { completeWithBytes(cb, LOGOS_OK, nullptr, resp); }).detach();
                    }
                    return;
                }
                if (p->method == "slow_call" && self->holdSlowCall) {
                    std::lock_guard<std::mutex> lock(self->mu);
                    self->heldSlowCalls.push_back(p);
                    return;
                }
                if (!p->completed.exchange(true)) {
                    const Bytes resp = self->handleRouteMethod(p->method, p->params);
                    std::thread([cb = p->cb, resp]() { completeWithBytes(cb, LOGOS_OK, nullptr, resp); }).detach();
                }
            },
            // cancel
            [](logos_async_call_t* call) {
                auto* holder = static_cast<std::shared_ptr<PendingAsync>*>(call->state);
                if (!holder || !*holder) return;
                auto p = *holder;
                p->cancelled.store(true);
                if (p->method == "slow_call") {
                    p->owner->slowCallCancelled.fetch_add(1);
                    p->owner->record("route.call.cancel");
                }
                if (!p->completed.exchange(true)) {
                    completeWithBytes(p->cb, LOGOS_ERR_CANCELLED, "cancelled", {});
                }
            },
            // release
            [](logos_async_call_t* call) {
                auto* holder = static_cast<std::shared_ptr<PendingAsync>*>(call->state);
                delete holder;
                call->state = nullptr;
            },
        };
        return &vt;
    }

    static const logos_route_vtable_t* routeVtable()
    {
        static const logos_route_vtable_t vt{
            LOGOS_ROUTE_VTABLE_ABI_VERSION,
            sizeof(logos_route_vtable_t),
            // call
            [](logos_route_handle_t*, const char*, const uint8_t*, size_t, uint8_t**, size_t*) -> logos_result_t {
                return logos_result_t{LOGOS_ERR_MODULE, "sync call unused", nullptr, 0u};
            },
            // release_response
            [](logos_route_handle_t*, uint8_t*, size_t) {},
            // subscribe
            [](logos_route_handle_t* route, const char* eventName, logos_event_handler_t handler, void* userData,
                logos_subscription_id_t* outId) -> logos_result_t {
                auto* self = static_cast<MockRuntimeControl*>(route->state);
                std::lock_guard<std::mutex> lock(self->mu);
                const logos_subscription_id_t id = self->nextSubId++;
                self->subs.push_back(SubEntry{id, eventName ? std::string(eventName) : std::string(), handler, userData});
                if (outId) *outId = id;
                return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
            },
            // unsubscribe
            [](logos_route_handle_t* route, logos_subscription_id_t subId) -> logos_result_t {
                auto* self = static_cast<MockRuntimeControl*>(route->state);
                std::lock_guard<std::mutex> lock(self->mu);
                self->subs.erase(std::remove_if(self->subs.begin(), self->subs.end(),
                                     [subId](const SubEntry& s) { return s.id == subId; }),
                    self->subs.end());
                return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
            },
            // release
            [](logos_route_handle_t* route) {
                auto* self = static_cast<MockRuntimeControl*>(route->state);
                if (self) {
                    self->routeReleased.fetch_add(1);
                    self->record("route.release");
                }
                route->state = nullptr;
            },
            // prepare_call
            [](logos_route_handle_t* route, const char* method, const uint8_t* params, size_t paramsLen,
                const logos_async_options_t*, const logos_async_callbacks_t* callbacks,
                logos_async_call_t* outCall) -> logos_result_t {
                auto* self = static_cast<MockRuntimeControl*>(route->state);
                auto p = std::make_shared<PendingAsync>();
                p->owner = self;
                p->method = method ? std::string(method) : std::string();
                if (params && paramsLen > 0u) p->params.assign(params, params + paramsLen);
                if (callbacks) p->cb = *callbacks;
                outCall->vtable = asyncCallVtable();
                outCall->state = new std::shared_ptr<PendingAsync>(std::move(p));
                return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
            },
            // observe_end
            [](logos_route_handle_t*, logos_route_end_handler_t, void*) -> logos_result_t {
                return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
            },
            // observe_subscription_end
            [](logos_route_handle_t*, logos_subscription_end_handler_t, void*) -> logos_result_t {
                return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
            },
        };
        return &vt;
    }

    static logos_runtime_control_vtable_t makeRcVtable()
    {
        logos_runtime_control_vtable_t vt{};
        vt.abi_version = LOGOS_RUNTIME_CONTROL_VTABLE_ABI_VERSION;
        vt.struct_size = sizeof(logos_runtime_control_vtable_t);
        std::memcpy(vt.schema_root, lcn::qt_host::kExpectedRuntimeControlSchemaRoot.data(), 32u);
        // call (used by RouteSet::close_route if any)
        vt.call = [](const logos_runtime_control_binding_t* binding, const char*, const uint8_t*, size_t,
                      uint8_t** outBuf, size_t* outLen) -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            const Bytes empty = cbor::encode(cborMap({}));
            auto* buf = static_cast<uint8_t*>(std::malloc(empty.size()));
            std::memcpy(buf, empty.data(), empty.size());
            *outBuf = buf;
            *outLen = empty.size();
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        // release_response
        vt.release_response = [](const logos_runtime_control_binding_t* binding, uint8_t* buf, size_t) {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            std::free(buf);
        };
        // subscribe
        vt.subscribe = [](const logos_runtime_control_binding_t* binding, const char*, logos_event_handler_t, void*,
                           logos_subscription_id_t* outId) -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            if (outId) *outId = 1u;
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        // unsubscribe
        vt.unsubscribe
            = [](const logos_runtime_control_binding_t* binding, logos_subscription_id_t) -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        // materialize_route
        vt.materialize_route = [](const logos_runtime_control_binding_t* binding, const char*, const uint8_t[32],
                                   const uint8_t*, size_t, logos_route_handle_t* outRoute) -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            outRoute->vtable = routeVtable();
            outRoute->state = binding->state;
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        // connect_remote (6-arg C ABI v7 / RC v5)
        vt.connect_remote = [](const logos_runtime_control_binding_t* binding, const uint8_t*, size_t, const uint8_t[32],
                                logos_runtime_control_binding_t*, uint64_t*) -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            return logos_result_t{LOGOS_ERR_MODULE, "unused", nullptr, 0u};
        };
        // release
        vt.release = [](logos_runtime_control_binding_t* binding) {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
        };
        // prepare_call
        vt.prepare_call = [](const logos_runtime_control_binding_t* binding, const char* method, const uint8_t* params,
                              size_t paramsLen, const logos_async_options_t*, const logos_async_callbacks_t* callbacks,
                              logos_async_call_t* outCall) -> logos_result_t {
            auto* self = static_cast<MockRuntimeControl*>(binding->state);
            self->anyOpCalled.fetch_add(1);
            auto p = std::make_shared<PendingAsync>();
            p->owner = self;
            p->method = method ? std::string(method) : std::string();
            if (params && paramsLen > 0u) p->params.assign(params, params + paramsLen);
            if (callbacks) p->cb = *callbacks;
            outCall->vtable = asyncCallVtable();
            outCall->state = new std::shared_ptr<PendingAsync>(std::move(p));
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        // observe_subscription_end
        vt.observe_subscription_end
            = [](const logos_runtime_control_binding_t* binding, logos_subscription_end_handler_t, void*)
            -> logos_result_t {
            if (binding && binding->state) static_cast<MockRuntimeControl*>(binding->state)->anyOpCalled.fetch_add(1);
            return logos_result_t{LOGOS_OK, nullptr, nullptr, 0u};
        };
        return vt;
    }

    static const logos_runtime_control_vtable_t* rcVtable()
    {
        static const logos_runtime_control_vtable_t vt = makeRcVtable();
        return &vt;
    }

    logos_runtime_control_binding_t binding() { return logos_runtime_control_binding_t{rcVtable(), this}; }
};

struct MountState {
    QObject* rootItem = nullptr;
    QQmlEngine* engine = nullptr;
    MockRuntimeControl* mockRc = nullptr;
    int mountCount = 0;
    int withdrawCount = 0;
    bool engineInterruptedAtWithdraw = false;
    bool routeReleasedAtWithdraw = false;
};

void onTestMount(void* user, const lcn_view_surface_info_t* info)
{
    auto* st = static_cast<MountState*>(user);
    ++st->mountCount;
    st->rootItem = static_cast<QObject*>(info->root_object);
    st->engine = static_cast<QQmlEngine*>(info->qml_engine);
}

void onTestWithdraw(void* user, const lcn_view_surface_info_t* info)
{
    auto* st = static_cast<MountState*>(user);
    ++st->withdrawCount;
    if (st->mockRc) {
        st->mockRc->record("onWithdraw");
        st->routeReleasedAtWithdraw = (st->mockRc->routeReleased.load() > 0);
    }
    if (auto* eng = static_cast<QQmlEngine*>(info->qml_engine)) {
        st->engineInterruptedAtWithdraw = eng->isInterrupted();
    }
    st->rootItem = nullptr;
}

logos_module_init_input_t makeInitInput(const Bytes& cfgBytes, const logos_runtime_control_binding_t* rc)
{
    logos_module_init_input_t in{};
    in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    in.struct_size = sizeof(in);
    in.configuration_cbor = cfgBytes.data();
    in.configuration_cbor_len = cfgBytes.size();
    in.runtime_control = rc;
    return in;
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst_logos_view");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);

    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    lcn::qt::sandbox::installCombinedShortcutMatcher();
    lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
    lcn::qt::sandbox::refuseViewWindows();

#if defined(_WIN32)
    const fs::path tmpBase = fs::temp_directory_path() / ("lcn_logos_view_" + std::to_string(::_getpid()));
    {
        std::error_code rmEc;
        fs::remove_all(tmpBase, rmEc);
        fs::create_directories(tmpBase);
    }
    const fs::path root = fs::canonical(tmpBase);
#else
    char tmpl[] = "/tmp/lcn_logos_view_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path root = fs::canonical(rawTmp);
#endif

    lcn::qt_host::AdapterHostConfig hostCfg;
    hostCfg.appLibDir = (root / "empty_lib").string();
    fs::create_directories(hostCfg.appLibDir);
    (void)lcn::qt_host::initQmlAdapterHost(hostCfg);
    lcn::qt_host::setQmlAdapterHostAlive(true);

    // ========================================================================
    // Test 1: `ViewHost::checkTitle` & `checkFilters` control/bidi enforcement
    //         (`CONSENT-PROMPT.md §2.2`, `PRESENTATION-PROFILE.md §8.1`).
    // ========================================================================
    {
        QQmlEngine eng;
        QString out;
        // Valid plain text.
        CHECK(lcn::qt_host::view::ViewHost::checkTitle(QJSValue(QStringLiteral("Export Backup")), 128, out, "title")
                  .isEmpty());
        CHECK(out == QStringLiteral("Export Backup"));

        // C0 controls (\n, \r, \t, NUL), DEL (0x7F), C1 (U+0085), U+2028, U+2029, bidi controls.
        const QList<QString> forbiddenTitles = {
            QStringLiteral("Line1\nLine2"),
            QStringLiteral("Line1\rLine2"),
            QStringLiteral("Tab\tHere"),
            QString::fromUtf8("Nul\0Byte", 8),
            QStringLiteral("Del\x7F" "Char"),
            QStringLiteral("NextLine") + QChar(0x0085),
            QStringLiteral("LineSep") + QChar(0x2028),
            QStringLiteral("ParaSep") + QChar(0x2029),
            QStringLiteral("BidiRLO") + QChar(0x202E),
            QStringLiteral("BidiLRI") + QChar(0x2066),
            QStringLiteral("BidiLRM") + QChar(0x200E),
            QStringLiteral("BidiALM") + QChar(0x061C),
        };
        for (const QString& bad : forbiddenTitles) {
            out.clear();
            const QString err = lcn::qt_host::view::ViewHost::checkTitle(QJSValue(bad), 128, out, "title");
            CHECK(!err.isEmpty());
        }

        // `checkFilters` rejects bidi/control in filter name and malformed glob patterns.
        {
            QJSValue goodFilters = eng.evaluate(QStringLiteral("[{ name: 'Images', patterns: ['*.png', '*.jpg'] }]"));
            QList<lcn::qt_host::view::HostFileFilter> parsed;
            CHECK(lcn::qt_host::view::ViewHost::checkFilters(goodFilters, parsed).isEmpty());
            CHECK(parsed.size() == 1 && parsed[0].name == QStringLiteral("Images") && parsed[0].patterns.size() == 2);

            QJSValue bidiFilter = eng.evaluate(QStringLiteral("[{ name: 'Img\\u202Etxt', patterns: ['*.png'] }]"));
            parsed.clear();
            CHECK(!lcn::qt_host::view::ViewHost::checkFilters(bidiFilter, parsed).isEmpty());

            QJSValue ctrlFilter = eng.evaluate(QStringLiteral("[{ name: 'Img\\nFake', patterns: ['*.png'] }]"));
            parsed.clear();
            CHECK(!lcn::qt_host::view::ViewHost::checkFilters(ctrlFilter, parsed).isEmpty());

            QJSValue badPat = eng.evaluate(QStringLiteral("[{ name: 'All', patterns: ['*.*'] }]"));
            parsed.clear();
            CHECK(!lcn::qt_host::view::ViewHost::checkFilters(badPat, parsed).isEmpty());
        }
    }

    // ========================================================================
    // Test 2: Standalone view (no backend files) + `O4` (`Host.prompt` absent)
    //         + half-present pair / symlink fail-closed + `NC-B2-2` (`logos.*` refused).
    // ========================================================================
    {
        const fs::path viewDir = root / "standalone_view";
        writeBytes(viewDir / "view.cbor", encodeViewCbor("Main.qml", "Standalone"));
        writeText(viewDir / "Main.qml",
            "import QtQuick 2.15\n"
            "import Logos.View 1.0\n"
            "Item {\n"
            "    property bool backendReady: Backend.ready\n"
            "    property bool promptAbsent: (typeof Host.prompt === 'undefined')\n"
            "    property string pickRejectCode: ''\n"
            "    property string saveBadNameCode: ''\n"
            "    function testBidiReject() {\n"
            "        Host.pickFile({ title: 'Bad\\u202Etitle' }).then(function() {}, function(e) {\n"
            "            pickRejectCode = e.code;\n"
            "        });\n"
            "        Host.saveFile({ name: '../escape.txt' }).then(function() {}, function(e) {\n"
            "            saveBadNameCode = e.code;\n"
            "        });\n"
            "    }\n"
            "}\n");

        MountState ms;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);

        const Bytes cfg = encodeConfig(viewDir.string());
        const logos_module_init_input_t in = makeInitInput(cfg, nullptr);
        logos_module_context_t* ctx = nullptr;
        const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "standalone_view");
        CHECK(initRes.code == LOGOS_OK);
        CHECK(ctx != nullptr);
        CHECK(ms.rootItem != nullptr);
        if (ms.rootItem) {
            CHECK(ms.rootItem->property("backendReady").toBool() == false);
            CHECK(ms.rootItem->property("promptAbsent").toBool() == true);
            QMetaObject::invokeMethod(ms.rootItem, "testBidiReject");
            CHECK(waitUntil([&]() {
                return !ms.rootItem->property("pickRejectCode").toString().isEmpty()
                    && !ms.rootItem->property("saveBadNameCode").toString().isEmpty();
            }));
            CHECK(ms.rootItem->property("pickRejectCode").toString() == QStringLiteral("INVALID_PARAMS"));
            CHECK(ms.rootItem->property("saveBadNameCode").toString() == QStringLiteral("INVALID_PARAMS"));
        }
        if (ctx) lcn::qt_host::qmlAdapterDestroyImpl(ctx, "standalone_view");
        CHECK(ms.withdrawCount == 1);

        // Half-present backend pair (`backend.lcnbd` without `backend.schema.cbor`) MUST fail closed.
        const fs::path halfDir = root / "half_view";
        writeBytes(halfDir / "view.cbor", encodeViewCbor("Main.qml", "Half"));
        writeText(halfDir / "Main.qml", "import QtQuick 2.15\nItem {}\n");
        writeBytes(halfDir / "backend.lcnbd", Bytes{0xA0});
        {
            const Bytes halfCfg = encodeConfig(halfDir.string());
            const logos_module_init_input_t halfIn = makeInitInput(halfCfg, nullptr);
            logos_module_context_t* halfCtx = nullptr;
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&halfIn, &halfCtx, "half_view");
            CHECK(r.code != LOGOS_OK);
            CHECK(halfCtx == nullptr);
        }

        // Symlinked `backend.lcnbd` MUST fail closed (`O_NOFOLLOW` / `FILE_FLAG_OPEN_REPARSE_POINT`).
        const fs::path symDir = root / "sym_view";
        writeBytes(symDir / "view.cbor", encodeViewCbor("Main.qml", "Sym"));
        writeText(symDir / "Main.qml", "import QtQuick 2.15\nItem {}\n");
        writeBytes(root / "outside.lcnbd", Bytes{0xA0});
        writeBytes(symDir / "backend.schema.cbor", Bytes{0xA0});
        std::error_code symEc;
        fs::create_symlink(root / "outside.lcnbd", symDir / "backend.lcnbd", symEc);
        if (!symEc) {
            const Bytes symCfg = encodeConfig(symDir.string());
            const logos_module_init_input_t symIn = makeInitInput(symCfg, nullptr);
            logos_module_context_t* symCtx = nullptr;
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&symIn, &symCtx, "sym_view");
            CHECK(r.code != LOGOS_OK);
            CHECK(symCtx == nullptr);
        }

        // Legacy `logos.*` import MUST remain refused (`NC-B2-2`).
        const fs::path legacyDir = root / "legacy_import_view";
        writeBytes(legacyDir / "view.cbor", encodeViewCbor("Main.qml", "Legacy"));
        writeText(legacyDir / "Main.qml", "import QtQuick 2.15\nimport logos.wallet 1.0\nItem {}\n");
        {
            const Bytes legCfg = encodeConfig(legacyDir.string());
            const logos_module_init_input_t legIn = makeInitInput(legCfg, nullptr);
            logos_module_context_t* legCtx = nullptr;
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&legIn, &legCtx, "legacy_import_view");
            CHECK(r.code != LOGOS_OK);
            CHECK(legCtx == nullptr);
        }

        // Forbidden `.lcnbd` with `sensitive_request` without `_as_typed` MUST fail closed (`O4`).
        const fs::path promptDir = root / "forbidden_prompt_view";
        std::array<std::uint8_t, 32> dummyRoot{};
        dummyRoot.fill(0x22);
        writeBytes(promptDir / "view.cbor", encodeViewCbor("Main.qml", "ForbiddenPrompt"));
        writeText(promptDir / "Main.qml", "import QtQuick 2.15\nimport Logos.View 1.0\nItem {}\n");
        writeBytes(promptDir / "backend.lcnbd", buildFullSampleLcnbd(dummyRoot, /*includeForbiddenPrompt=*/true));
        writeBytes(promptDir / "backend.schema.cbor", Bytes{0xA0});
        {
            MockRuntimeControl mockRc;
            auto rcBind = mockRc.binding();
            const Bytes pCfg = encodeConfig(promptDir.string());
            const logos_module_init_input_t pIn = makeInitInput(pCfg, &rcBind);
            logos_module_context_t* pCtx = nullptr;
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&pIn, &pCtx, "forbidden_prompt_view");
            CHECK(r.code != LOGOS_OK);
            CHECK(pCtx == nullptr);
        }
    }

    // ========================================================================
    // Test 3: Live `S1` `logos::sdk::RouteSet` (`RuntimeRouteSession`) E2E:
    //   - Async route open off GUI thread;
    //   - Reactive state + method + failure arm + broadcast signal + `ViewListModel`;
    //   - Sensitive CBOR byte & tree wiping (`[G1035]`, `setMarkedWipeProbe`);
    //   - `G1109` strict teardown ordering (call cancel + route release BEFORE `onWithdraw`).
    // ========================================================================
    {
        const fs::path viewDir = root / "full_view";
        std::array<std::uint8_t, 32> contractRoot{};
        contractRoot.fill(0x5A);
        writeBytes(viewDir / "view.cbor", encodeViewCbor("Main.qml", "FullView"));
        writeBytes(viewDir / "backend.lcnbd", buildFullSampleLcnbd(contractRoot, false));
        writeBytes(viewDir / "backend.schema.cbor", cbor::encode(cborMap({{"schema", cbor::Value::uint(1u)}})));
        writeText(viewDir / "Main.qml",
            "import QtQuick 2.15\n"
            "import Logos.View 1.0\n"
            "Item {\n"
            "    property bool ready: Backend.ready\n"
            "    property string status: Backend.status || ''\n"
            "    property int count: Backend.count || 0\n"
            "    property string echoReply: ''\n"
            "    property string failCode: ''\n"
            "    property string secretToken: ''\n"
            "    property string pingMsg: ''\n"
            "    property var itemsModel: Backend.items\n"
            "    property bool slowStarted: false\n"
            "    property string slowCancelCode: ''\n"
            "    Connections {\n"
            "        target: Backend\n"
            "        function onPing(ev) { pingMsg = ev.msg; }\n"
            "    }\n"
            "    function runCalls() {\n"
            "        Backend.echo({ text: 'hello' }).then(function(r) { echoReply = r.reply; });\n"
            "        Backend.echo({ text: 'FAIL' }).then(function() {}, function(e) { failCode = e.code; });\n"
            "        Backend.sendSecretAsTypedToShow({ secret: 'top-secret-42' }).then(function(r) { secretToken = r.token; });\n"
            "    }\n"
            "    function startSlow() {\n"
            "        slowStarted = true;\n"
            "        Backend.slowCall().then(function() {}, function(e) { slowCancelCode = e.code; });\n"
            "    }\n"
            "}\n");

        MockRuntimeControl mockRc;
        mockRc.delayOpenRoute = true;
        auto rcBind = mockRc.binding();

        MountState ms;
        ms.mockRc = &mockRc;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);

        struct WipeRecord {
            bool request = false;
            bool allZero = false;
            bool treeEmptied = false;
            bool decoded = false;
            std::size_t len = 0;
        };
        std::mutex wipeMu;
        std::vector<WipeRecord> wipes;
        lcn::qt_host::view::setMarkedWipeProbe([&](const lcn::qt_host::view::MarkedWipe& w) {
            bool zeros = true;
            for (std::uint8_t b : w.bytes) {
                if (b != 0u) {
                    zeros = false;
                    break;
                }
            }
            std::lock_guard<std::mutex> lock(wipeMu);
            wipes.push_back(WipeRecord{w.request, zeros, w.treeEmptied, w.decoded, w.bytes.size()});
        });

        const Bytes cfg = encodeConfig(viewDir.string());
        const logos_module_init_input_t in = makeInitInput(cfg, &rcBind);
        logos_module_context_t* ctx = nullptr;
        const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "full_view");
        if (initRes.code != LOGOS_OK) {
            std::fprintf(stderr, "Test 3 initRes failed: %s\n", initRes.message ? initRes.message : "(null)");
        }
        CHECK(initRes.code == LOGOS_OK);
        CHECK(ctx != nullptr);
        CHECK(ms.rootItem != nullptr);
        if (ctx && ms.rootItem) {

        // Async route open check: init returned while `Backend.ready` is STILL false!
        CHECK(mockRc.openRouteCalls.load() == 1);
        CHECK(ms.rootItem->property("ready").toBool() == false);

        // Now complete `establish_route` off the GUI thread and wait for `Backend.ready === true`.
        mockRc.completeHeldOpenRoutes();
        CHECK(waitUntil([&]() { return ms.rootItem->property("ready").toBool(); }));
        CHECK(ms.rootItem->property("status").toString() == QStringLiteral("idle"));
        CHECK(ms.rootItem->property("count").toInt() == 7);

        // Reactive `view_state_changed_event`.
        mockRc.emitEvent("view_state_changed_event",
            cbor::encode(cborMap({{"status", cbor::Value::text("synced")}, {"count", cbor::Value::uint(42u)}})));
        CHECK(waitUntil([&]() {
            return ms.rootItem->property("status").toString() == QStringLiteral("synced")
                && ms.rootItem->property("count").toInt() == 42;
        }));

        // Normal method + failure arm + sensitive `_as_typed_to_show` call.
        QMetaObject::invokeMethod(ms.rootItem, "runCalls");
        CHECK(waitUntil([&]() {
            return !ms.rootItem->property("echoReply").toString().isEmpty()
                && !ms.rootItem->property("failCode").toString().isEmpty()
                && !ms.rootItem->property("secretToken").toString().isEmpty();
        }));
        CHECK(ms.rootItem->property("echoReply").toString() == QStringLiteral("echo:hello"));
        CHECK(ms.rootItem->property("failCode").toString() == QStringLiteral("NOT_FOUND"));
        CHECK(ms.rootItem->property("secretToken").toString() == QStringLiteral("tok:top-secret-42"));

        // Verify `[G1035]` sensitive CBOR byte & tree wiping probe fired for BOTH request & response!
        {
            std::lock_guard<std::mutex> lock(wipeMu);
            bool sawReq = false;
            bool sawResp = false;
            for (const auto& w : wipes) {
                if (w.request) {
                    sawReq = true;
                    CHECK(w.len > 0u);
                    CHECK(w.allZero);
                    CHECK(w.treeEmptied);
                } else {
                    sawResp = true;
                    CHECK(w.len > 0u);
                    CHECK(w.allZero);
                    CHECK(w.treeEmptied);
                    CHECK(w.decoded);
                }
            }
            CHECK(sawReq);
            CHECK(sawResp);
        }
        lcn::qt_host::view::setMarkedWipeProbe({});

        // Broadcast signal (`ping_event` -> `onPing`).
        mockRc.emitEvent("ping_event", cbor::encode(cborMap({{"msg", cbor::Value::text("pong-99")}})));
        CHECK(waitUntil([&]() { return ms.rootItem->property("pingMsg").toString() == QStringLiteral("pong-99"); }));

        // `ViewListModel` lazy snapshot + delta insert/update/remove.
        auto* model = qobject_cast<QAbstractItemModel*>(ms.rootItem->property("itemsModel").value<QObject*>());
        CHECK(model != nullptr);
        if (model) {
            // Calling `rowCount()` triggers lazy snapshot.
            (void)model->rowCount();
            CHECK(waitUntil([&]() { return model->rowCount() == 2; }));
            const auto roles = model->roleNames();
            int labelRole = -1;
            for (auto it = roles.begin(); it != roles.end(); ++it) {
                if (it.value() == "label") labelRole = it.key();
            }
            CHECK(labelRole >= 0);
            CHECK(model->data(model->index(0, 0), labelRole).toString() == QStringLiteral("Alpha"));
            CHECK(model->data(model->index(1, 0), labelRole).toString() == QStringLiteral("Beta"));

            // Apply delta revision 1->2: insert Gamma at 2, update index 0 (Alpha -> Alpha2), remove index 1 (Beta).
            mockRc.emitEvent("items_delta_event",
                cbor::encode(cborMap({
                    {"prev_revision", cbor::Value::uint(1u)},
                    {"new_revision", cbor::Value::uint(2u)},
                    {"ops",
                        cborArr({
                            cborMap({
                                {"op", cbor::Value::text("insert")},
                                {"index", cbor::Value::uint(2u)},
                                {"rows",
                                    cborArr({cborMap(
                                        {{"id", cbor::Value::text("c")}, {"label", cbor::Value::text("Gamma")}})})},
                            }),
                            cborMap({
                                {"op", cbor::Value::text("update")},
                                {"index", cbor::Value::uint(0u)},
                                {"rows",
                                    cborArr({cborMap(
                                        {{"id", cbor::Value::text("a")}, {"label", cbor::Value::text("Alpha2")}})})},
                            }),
                            cborMap({
                                {"op", cbor::Value::text("remove")},
                                {"index", cbor::Value::uint(1u)},
                                {"count", cbor::Value::uint(1u)},
                            }),
                        })},
                })));
            CHECK(waitUntil([&]() {
                return model->rowCount() == 2
                    && model->data(model->index(0, 0), labelRole).toString() == QStringLiteral("Alpha2")
                    && model->data(model->index(1, 0), labelRole).toString() == QStringLiteral("Gamma");
            }));
        }

        // `G1109` strict teardown ordering: launch a held `slowCall`, then destroy the view.
        QMetaObject::invokeMethod(ms.rootItem, "startSlow");
        CHECK(waitUntil([&]() {
            std::lock_guard<std::mutex> lock(mockRc.mu);
            return !mockRc.heldSlowCalls.empty();
        }));
        lcn::qt_host::qmlAdapterDestroyImpl(ctx, "full_view");
        CHECK(ms.withdrawCount == 1);
        CHECK(mockRc.slowCallCancelled.load() >= 1);
        CHECK(mockRc.routeReleased.load() >= 1);
        CHECK(ms.routeReleasedAtWithdraw);
        CHECK(ms.engineInterruptedAtWithdraw);
        {
            std::lock_guard<std::mutex> lock(mockRc.mu);
            auto posCancel = std::find(mockRc.timeline.begin(), mockRc.timeline.end(), "route.call.cancel");
            auto posRelease = std::find(mockRc.timeline.begin(), mockRc.timeline.end(), "route.release");
            auto posWithdraw = std::find(mockRc.timeline.begin(), mockRc.timeline.end(), "onWithdraw");
            CHECK(posCancel != mockRc.timeline.end());
            CHECK(posRelease != mockRc.timeline.end());
            CHECK(posWithdraw != mockRc.timeline.end());
            if (posCancel != mockRc.timeline.end() && posRelease != mockRc.timeline.end()
                && posWithdraw != mockRc.timeline.end()) {
                CHECK(posCancel < posRelease);
                CHECK(posRelease < posWithdraw);
            }
        }
        }
    }

    // ========================================================================
    // Test 4: `HostServices` + `Host` (`active`/`density`, `pickFile` +
    //         `Backend.upload`, 8-open-read-fd cap `TOO_MANY_FILES`, `saveFile`
    //         + `Backend.download` + `commitSave`, and Linux `FormAHostServices`
    //         wiring to `FormAViewHost`).
    // ========================================================================
    {
        const fs::path viewDir = root / "host_services_view";
        std::array<std::uint8_t, 32> contractRoot{};
        contractRoot.fill(0x7B);
        writeBytes(viewDir / "view.cbor", encodeViewCbor("Main.qml", "HostServicesView"));
        writeBytes(viewDir / "backend.lcnbd", buildFullSampleLcnbd(contractRoot, false));
        writeBytes(viewDir / "backend.schema.cbor", cbor::encode(cborMap({{"schema", cbor::Value::uint(1u)}})));
        writeText(viewDir / "Main.qml",
            "import QtQuick 2.15\n"
            "import Logos.View 1.0\n"
            "Item {\n"
            "    property bool ready: Backend.ready\n"
            "    property bool active: Host.active\n"
            "    property string density: Host.density\n"
            "    property int uploadedBytes: -1\n"
            "    property int downloadedBytes: -1\n"
            "    property var heldFiles: []\n"
            "    property string ninthCode: ''\n"
            "    property bool tenthOk: false\n"
            "    function doUpload() {\n"
            "        Host.pickFile({ title: 'Pick Upload', filters: [{ name: 'Bin', patterns: ['*.bin'] }] }).then(function(f) {\n"
            "            Backend.upload(f).then(function(r) {\n"
            "                uploadedBytes = r.received;\n"
            "                f.close();\n"
            "            });\n"
            "        });\n"
            "    }\n"
            "    function pickAndKeep() {\n"
            "        Host.pickFile({ title: 'Keep' }).then(function(f) {\n"
            "            var arr = heldFiles;\n"
            "            arr.push(f);\n"
            "            heldFiles = arr;\n"
            "        }, function(e) {\n"
            "            ninthCode = e.code;\n"
            "        });\n"
            "    }\n"
            "    function closeFirstAndPick() {\n"
            "        heldFiles[0].close();\n"
            "        Host.pickFile({ title: 'AfterClose' }).then(function(f) {\n"
            "            tenthOk = true;\n"
            "            f.close();\n"
            "        });\n"
            "    }\n"
            "    function doDownload() {\n"
            "        Host.saveFile({ title: 'Save Out', name: 'out.bin' }).then(function(t) {\n"
            "            Backend.download(t).then(function(r) {\n"
            "                downloadedBytes = r.sent;\n"
            "            });\n"
            "        });\n"
            "    }\n"
            "}\n");

        const std::string uploadText = "UPLOAD-SECRET-BYTES-12345";
        const std::string dlText = "DOWNLOAD-PAYLOAD-0123456789";

        struct FakeHostState {
            lcn::qt_host::view::ViewContext* viewCtx = nullptr;
            std::uint64_t nextId = 100u;
            int pickCalls = 0;
            std::map<std::uint64_t, std::string> openReads;
            std::map<std::uint64_t, std::string> openSaves;
            std::string committedSaveData;
            std::uint64_t committedTotalBytes = 0;
        } fakeState;

        class FakeHostServices final : public lcn::qt_host::view::DefaultHostServices {
        public:
            FakeHostServices(FakeHostState* st, std::string uploadPayload, QQmlEngine* eng)
                : DefaultHostServices(eng)
                , st_(st)
                , uploadPayload_(std::move(uploadPayload))
            {
            }
            void attachViewContext(lcn::qt_host::view::ViewContext* vc) override { st_->viewCtx = vc; }
            void pickFile(const lcn::qt_host::view::PickRequest&, PickDone done) override
            {
                ++st_->pickCalls;
                const std::uint64_t id = st_->nextId++;
                st_->openReads[id] = uploadPayload_;
                if (done) {
                    done(lcn::qt_host::view::PickedFile{id, QStringLiteral("upload_src.bin"), uploadPayload_.size()},
                        {});
                }
            }
            void saveFile(const lcn::qt_host::view::SaveRequest& req, SaveDone done) override
            {
                const std::uint64_t id = st_->nextId++;
                st_->openSaves[id].clear();
                if (done) done(lcn::qt_host::view::SaveTargetInfo{id, req.name, 4096u}, {});
            }
            void commitSave(std::uint64_t id, std::uint64_t totalBytes, CommitDone done) override
            {
                st_->committedSaveData = st_->openSaves[id];
                st_->committedTotalBytes = totalBytes;
                st_->openSaves.erase(id);
                if (done) done({});
            }
            void abortSave(std::uint64_t id) override { st_->openSaves.erase(id); }
            void closeFile(std::uint64_t id) override { st_->openReads.erase(id); }
            void readFile(
                std::uint64_t id, std::uint64_t offset, std::uint32_t length, FileReadDone done) override
            {
                lcn::qt_host::view::FileReadResult r;
                auto it = st_->openReads.find(id);
                if (it == st_->openReads.end()) {
                    r.errorCode = "BAD_FILE";
                    r.message = "closed";
                } else if (offset < it->second.size()) {
                    const std::size_t n = static_cast<std::size_t>(
                        std::min<std::uint64_t>(length, it->second.size() - offset));
                    r.data.assign(reinterpret_cast<const std::uint8_t*>(it->second.data() + offset),
                        reinterpret_cast<const std::uint8_t*>(it->second.data() + offset + n));
                }
                if (done) done(std::move(r));
            }
            void writeFile(
                std::uint64_t id, std::span<const std::uint8_t> data, bool, FileWriteDone done) override
            {
                lcn::qt_host::view::FileWriteResult r;
                auto it = st_->openSaves.find(id);
                if (it == st_->openSaves.end()) {
                    r.errorCode = "MODULE_ERROR";
                    r.message = "missing save";
                } else {
                    it->second.append(reinterpret_cast<const char*>(data.data()), data.size());
                    r.hasWritten = true;
                    r.written = it->second.size();
                }
                if (done) done(std::move(r));
            }

        private:
            FakeHostState* st_;
            std::string uploadPayload_;
        };

        MockRuntimeControl mockRc;
        mockRc.delayOpenRoute = false;
        mockRc.downloadPayload.assign(dlText.begin(), dlText.end());
        auto rcBind = mockRc.binding();

        MountState ms;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);
        CHECK(lcn::qt_host::registerAdapterHostServicesFactory(
                  [&](const std::string&, QQmlEngine* engine) {
                      return std::make_unique<FakeHostServices>(&fakeState, uploadText, engine);
                  })
            == 0);

        const Bytes cfg = encodeConfig(viewDir.string());
        const logos_module_init_input_t in = makeInitInput(cfg, &rcBind);
        logos_module_context_t* ctx = nullptr;
        const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "host_services_view");
        CHECK(initRes.code == LOGOS_OK);
        CHECK(ctx != nullptr);
        CHECK(ms.rootItem != nullptr);
        CHECK(fakeState.viewCtx != nullptr);
        CHECK(waitUntil([&]() { return ms.rootItem->property("ready").toBool(); }));

        // Propagate `active` and `density` to `Host`.
        fakeState.viewCtx->setActive(true);
        fakeState.viewCtx->setDensity(QStringLiteral("compact"));
        CHECK(ms.rootItem->property("active").toBool() == true);
        CHECK(ms.rootItem->property("density").toString() == QStringLiteral("compact"));

        // (a) `Host.pickFile` + `Backend.upload` transfer.
        QMetaObject::invokeMethod(ms.rootItem, "doUpload");
        CHECK(waitUntil([&]() {
            return ms.rootItem->property("uploadedBytes").toInt() == static_cast<int>(uploadText.size());
        }));
        {
            std::lock_guard<std::mutex> lock(mockRc.mu);
            const std::string got(mockRc.uploadedBytes.begin(), mockRc.uploadedBytes.end());
            CHECK(got == uploadText);
        }

        // (b) Max 8 open read fds cap (`kMaxOpenReadFiles = 8`): open 8, 9th fails `TOO_MANY_FILES`
        //     without invoking `HostServices::pickFile`.
        for (int i = 0; i < 8; ++i) {
            QMetaObject::invokeMethod(ms.rootItem, "pickAndKeep");
            CHECK(waitUntil([&]() { return ms.rootItem->property("heldFiles").toList().size() == i + 1; }));
        }
        const int picksAtEight = fakeState.pickCalls;
        QMetaObject::invokeMethod(ms.rootItem, "pickAndKeep");
        CHECK(waitUntil([&]() { return !ms.rootItem->property("ninthCode").toString().isEmpty(); }));
        CHECK(ms.rootItem->property("ninthCode").toString() == QStringLiteral("TOO_MANY_FILES"));
        CHECK(fakeState.pickCalls == picksAtEight);

        // Close 1 file -> next pick succeeds!
        QMetaObject::invokeMethod(ms.rootItem, "closeFirstAndPick");
        CHECK(waitUntil([&]() { return ms.rootItem->property("tenthOk").toBool(); }));
        CHECK(fakeState.pickCalls == picksAtEight + 1);

        // (c) `Host.saveFile` + `Backend.download` + `commitSave` verifying exact payload bytes!
        QMetaObject::invokeMethod(ms.rootItem, "doDownload");
        CHECK(waitUntil([&]() {
            return ms.rootItem->property("downloadedBytes").toInt() == static_cast<int>(dlText.size());
        }));
        CHECK(fakeState.committedSaveData == dlText);
        CHECK(fakeState.committedTotalBytes == dlText.size());

        lcn::qt_host::qmlAdapterDestroyImpl(ctx, "host_services_view");
        lcn::qt_host::resetQmlAdapterHostForTesting();

#if defined(__linux__)
        // (d) Linux `FormAHostServices` wiring to `FormAViewHost` signals & fail-closed offline errors.
        {
            lcn::qt_host::FormAViewHost formA;
            QQmlEngine eng;
            auto svc = lcn::qt_host::view::createFormAHostServices(&formA, &eng);
            CHECK(svc != nullptr);
            auto vc = std::make_unique<lcn::qt_host::view::ViewContext>(
                &eng, lcn::qt_host::view::Surface::empty(), nullptr, svc.get());
            svc->attachViewContext(vc.get());

            emit formA.activeChanged(true);
            emit formA.densityChanged(QStringLiteral("comfortable"));
            CHECK(vc->host()->active() == true);
            CHECK(vc->host()->density() == QStringLiteral("comfortable"));

            QString pickErr;
            svc->pickFile(lcn::qt_host::view::PickRequest{QStringLiteral("Pick"), {}},
                [&](std::optional<lcn::qt_host::view::PickedFile>, lcn::qt_host::view::HostError err) {
                    pickErr = err.code;
                });
            CHECK(pickErr == QStringLiteral("UNAVAILABLE"));

            QString saveErr;
            svc->saveFile(lcn::qt_host::view::SaveRequest{QStringLiteral("Save"), QStringLiteral("a.txt"), {}},
                [&](std::optional<lcn::qt_host::view::SaveTargetInfo>, lcn::qt_host::view::HostError err) {
                    saveErr = err.code;
                });
            CHECK(saveErr == QStringLiteral("UNAVAILABLE"));

            std::string readErr;
            svc->readFile(999u, 0u, 16u, [&](lcn::qt_host::view::FileReadResult r) { readErr = r.errorCode; });
            CHECK(readErr == "BAD_FILE");

            // [W0A-R3] `off_t` overflow / out-of-range read offset fails closed before `::pread`.
            {
                std::vector<std::uint8_t> buf;
                std::string offErr;
                CHECK(!formA.readPickedFileExact(1u, std::numeric_limits<quint64>::max(), 16u, buf, offErr));
                CHECK(offErr == "read offset out of range");

                offErr.clear();
                const auto nearMax = static_cast<quint64>(std::numeric_limits<off_t>::max()) - 4u;
                CHECK(!formA.readPickedFileExact(1u, nearMax, 16u, buf, offErr));
                CHECK(offErr == "read offset out of range");
            }

            std::string writeErr;
            const std::array<std::uint8_t, 4> bytes = {1, 2, 3, 4};
            svc->writeFile(
                999u, bytes, false, [&](lcn::qt_host::view::FileWriteResult r) { writeErr = r.errorCode; });
            CHECK(writeErr == "MODULE_ERROR");

            vc->beginShutdown();
            vc.reset();
            svc.reset();
        }
#endif  // defined(__linux__)
    }

    // ========================================================================
    // Test 5 (`B2-C2`): `Logos::DesignSystem` (`Logos.Theme` + `Logos.Controls`
    //         + `LogosTextArea` right-click `LogosTextContextMenu` `Popup.Item`)
    //         loads, renders, and opens its in-view context menu cleanly inside
    //         sandboxed `QmlAdapter` + `LcnQt::guard` (zero `Qt6::Widgets`)!
    // ========================================================================
    {
        const fs::path dsDir = root / "design_system_view";
        writeBytes(dsDir / "view.cbor", encodeViewCbor("Main.qml", "DesignSystemView"));
        writeText(dsDir / "Main.qml",
            "import QtQuick\n"
            "import QtQuick.Controls\n"
            "import Logos.Theme\n"
            "import Logos.Controls\n"
            "import Logos.View 1.0\n"
            "Item {\n"
            "    width: 400\n"
            "    height: 240\n"
            "    readonly property int mediumSpacing: Theme.spacing.medium\n"
            "    readonly property string selected: area.selectedText\n"
            "    LogosTextArea {\n"
            "        id: area\n"
            "        objectName: 'dsTextArea'\n"
            "        anchors.fill: parent\n"
            "        text: 'Hello Logos Design System'\n"
            "    }\n"
            "    function menuObj() { return area.ContextMenu.menu; }\n"
            "    function triggerSelectAll() {\n"
            "        var m = area.ContextMenu.menu;\n"
            "        for (var i = 0; i < m.count; ++i) {\n"
            "            var it = m.itemAt(i);\n"
            "            if (it && it.objectName === 'logosTextMenuSelectAll') {\n"
            "                it.triggered();\n"
            "                return true;\n"
            "            }\n"
            "        }\n"
            "        return false;\n"
            "    }\n"
            "}\n");

        MountState ms;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);

        const Bytes cfg = encodeConfig(dsDir.string());
        const logos_module_init_input_t in = makeInitInput(cfg, nullptr);
        logos_module_context_t* ctx = nullptr;
        const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "design_system_view");
        CHECK(initRes.code == LOGOS_OK);
        CHECK(ctx != nullptr);
        CHECK(ms.rootItem != nullptr);

        if (auto* rootQuick = qobject_cast<QQuickItem*>(ms.rootItem)) {
            QQuickWindow win;
            lcn::qt::sandbox::allowWindow(&win);
            win.resize(400, 240);
            rootQuick->setParentItem(win.contentItem());
            win.show();
            win.requestActivate();
            CHECK(QTest::qWaitForWindowExposed(&win, 2000));

            CHECK(rootQuick->property("mediumSpacing").toInt() > 0);

            // Right-click inside `LogosTextArea` to open `LogosTextContextMenu` (`Popup.Item`).
            const int beforeWindows = QGuiApplication::allWindows().size();
            auto* areaObj = rootQuick->findChild<QQuickItem*>(QStringLiteral("dsTextArea"));
            CHECK(areaObj != nullptr);
            QTest::mouseClick(&win, Qt::RightButton, Qt::NoModifier, QPoint(40, 40));
            QVariant menuVar;
            CHECK(QMetaObject::invokeMethod(rootQuick, "menuObj", Q_RETURN_ARG(QVariant, menuVar)));
            QObject* menuObj = menuVar.value<QObject*>();
            CHECK(menuObj != nullptr);
            if (menuObj) {
                CHECK(menuObj->property("popupType").toInt() == 0);  // Popup.Item == 0
            }
            const bool opened = waitUntil([&]() {
                return menuObj && (menuObj->property("opened").toBool() || menuObj->property("visible").toBool());
            }, 1000);
            CHECK(opened);
            // Zero top-level popup window spawned (strictly `Popup.Item` inside the view)!
            CHECK(QGuiApplication::allWindows().size() == beforeWindows);

            QVariant ret;
            CHECK(QMetaObject::invokeMethod(rootQuick, "triggerSelectAll", Q_RETURN_ARG(QVariant, ret)));
            CHECK(ret.toBool());
            CHECK(rootQuick->property("selected").toString() == QStringLiteral("Hello Logos Design System"));

            rootQuick->setParentItem(nullptr);
            win.close();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }

        if (ctx) lcn::qt_host::qmlAdapterDestroyImpl(ctx, "design_system_view");
        lcn::qt_host::resetQmlAdapterHostForTesting();
    }

    // ========================================================================
    // Test 6 (`W0A-R1`): `"common"` imported schema references resolve against
    //         `logos::sdk::gen::doc_logos::document` (real Map/Choice/Bstr, NOT
    //         `Scalar::Tstr`), validate `context.common_root` fail-closed, and
    //         reject unknown or method-only (`logos.schema`) common targets.
    // ========================================================================
    {
        auto buildCommonRefLcnbd = [&](const Bytes& commonRootBytes, const std::string& targetName) -> Bytes {
            std::array<std::uint8_t, 32> primaryRoot{};
            primaryRoot.fill(0x33);
            Bytes rootVec(primaryRoot.begin(), primaryRoot.end());
            cbor::Value commonRef = cborMap({
                {"node", cbor::Value::text("imported-reference")},
                {"document", cbor::Value::text("common")},
                {"target", cbor::Value::text(targetName)},
            });
            std::vector<cbor::Value> decls = {
                declEntry("empty", mapNode({})),
                declEntry("commit_resp", mapNode({mapFieldNode("commitment", false, std::move(commonRef))})),
            };
            std::vector<cbor::Value> methods = {
                methodEntry("get_commitment", "empty", "commit_resp"),
            };
            cbor::Value doc = cborMap({
                {"namespace", cbor::Value::text("demo.backend")},
                {"role", cbor::Value::text("contract")},
                {"place", cbor::Value::text("primary")},
                {"module_name", cbor::Value::text("demo_backend")},
                {"root", cbor::Value::bytes(rootVec)},
                {"declarations", cbor::Value::array(std::move(decls))},
            });
            return cbor::encode(cborMap({
                {"format", cbor::Value::text("logos-binding-description")},
                {"version", cbor::Value::uint(1u)},
                {"context", cborMap({{"common_root", cbor::Value::bytes(commonRootBytes)}})},
                {"binding", cborMap({{"module", cbor::Value::text("demo_backend")}})},
                {"documents", cborArr({std::move(doc)})},
                {"surface", cborMap({{"methods", cbor::Value::array(std::move(methods))}, {"events", cborArr({})}})},
            }));
        };

        const auto& pinnedRoot = ::logos::sdk::gen::doc_logos::document.root;
        const Bytes goodCommonRoot(pinnedRoot.begin(), pinnedRoot.end());

        // (a) Mismatched `context.common_root` fails closed.
        {
            Bytes badRoot = goodCommonRoot;
            badRoot[0] ^= 0xFFu;
            const Bytes badLcnbd = buildCommonRefLcnbd(badRoot, "logos.schema_commitment");
            const auto parsed = lcn::qt_host::view::ContractDescription::parseLcnbd(badLcnbd);
            CHECK(!parsed.has_value());
        }

        // (b) Unknown common target fails closed.
        {
            const Bytes badLcnbd = buildCommonRefLcnbd(goodCommonRoot, "logos.no_such_type");
            const auto parsed = lcn::qt_host::view::ContractDescription::parseLcnbd(badLcnbd);
            CHECK(!parsed.has_value());
        }

        // (c) Method-only common target (`logos.schema`, `body == kNone`) fails closed.
        {
            const Bytes badLcnbd = buildCommonRefLcnbd(goodCommonRoot, "logos.schema");
            const auto parsed = lcn::qt_host::view::ContractDescription::parseLcnbd(badLcnbd);
            CHECK(!parsed.has_value());
        }

        // (d) Valid `"common"` reference (`logos.schema_commitment`) resolves to real `Map` in
        //     `doc_logos::document` and round-trips through `ViewBackend` + `Codec` into QML!
        const Bytes validLcnbd = buildCommonRefLcnbd(goodCommonRoot, "logos.schema_commitment");
        {
            const auto parsed = lcn::qt_host::view::ContractDescription::parseLcnbd(validLcnbd);
            CHECK(parsed.has_value());
            if (parsed.has_value()) {
                CHECK((*parsed)->methods.size() == 1u);
                const auto respAt = lcn::qt_host::view::ContractDescription::deref((*parsed)->methods[0].responseSchema);
                CHECK(respAt.doc != nullptr);
                const auto* field = lcn::qt_host::view::mapField(respAt, "commitment");
                CHECK(field != nullptr);
                if (field) {
                    const auto resolved = lcn::qt_host::view::ContractDescription::deref({respAt.doc, field->node});
                    CHECK(resolved.doc == &::logos::sdk::gen::doc_logos::document);
                    CHECK(lcn::qt_host::view::isKind(resolved, ::logos::sdk::schema::NodeKind::Map));
                }
            }
        }

        const fs::path commonDir = root / "common_ref_view";
        writeBytes(commonDir / "view.cbor", encodeViewCbor("Main.qml", "CommonRefView"));
        writeBytes(commonDir / "backend.lcnbd", validLcnbd);
        writeBytes(commonDir / "backend.schema.cbor", cbor::encode(cborMap({{"schema", cbor::Value::uint(1u)}})));
        writeText(commonDir / "Main.qml",
            "import QtQuick\n"
            "import Logos.View 1.0\n"
            "Item {\n"
            "    property bool ready: Backend.ready\n"
            "    property string model: ''\n"
            "    property string suite: ''\n"
            "    property string rootHex: ''\n"
            "    property string errCode: ''\n"
            "    function fetch() {\n"
            "        Backend.getCommitment().then(function(r) {\n"
            "            model = r.commitment.commitmentModel;\n"
            "            suite = r.commitment.hashSuite;\n"
            "            rootHex = r.commitment.schemaRoot;\n"
            "        }, function(e) {\n"
            "            errCode = e.code;\n"
            "        });\n"
            "    }\n"
            "}\n");

        MockRuntimeControl mockRc;
        mockRc.delayOpenRoute = false;
        auto rcBind = mockRc.binding();

        MountState ms;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);

        const Bytes cfg = encodeConfig(commonDir.string());
        const logos_module_init_input_t in = makeInitInput(cfg, &rcBind);
        logos_module_context_t* ctx = nullptr;
        const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "common_ref_view");
        CHECK(initRes.code == LOGOS_OK);
        CHECK(ctx != nullptr && ms.rootItem != nullptr);
        if (ctx && ms.rootItem) {
            CHECK(waitUntil([&]() { return ms.rootItem->property("ready").toBool(); }));
            QMetaObject::invokeMethod(ms.rootItem, "fetch");
            CHECK(waitUntil([&]() {
                return !ms.rootItem->property("model").toString().isEmpty()
                    || !ms.rootItem->property("errCode").toString().isEmpty();
            }));
            CHECK(ms.rootItem->property("errCode").toString().isEmpty());
            CHECK(ms.rootItem->property("model").toString() == QStringLiteral("logos.commitment-model.2026-10"));
            CHECK(ms.rootItem->property("suite").toString() == QStringLiteral("logos.hash-suite.blake3-256"));
            CHECK(ms.rootItem->property("rootHex").toString() == QString(64, QLatin1Char('c')));
            lcn::qt_host::qmlAdapterDestroyImpl(ctx, "common_ref_view");
        }
        lcn::qt_host::resetQmlAdapterHostForTesting();

        // (e) [SPEC 513c8faa] New Common Schema `logos.value_commitment` resolves via `"common"`.
        {
            const Bytes vcLcnbd = buildCommonRefLcnbd(goodCommonRoot, "logos.value_commitment");
            const auto parsed = lcn::qt_host::view::ContractDescription::parseLcnbd(vcLcnbd);
            CHECK(parsed.has_value());
            if (parsed.has_value()) {
                const auto respAt = lcn::qt_host::view::ContractDescription::deref((*parsed)->methods[0].responseSchema);
                const auto* field = lcn::qt_host::view::mapField(respAt, "commitment");
                CHECK(field != nullptr);
                if (field) {
                    const auto resolved = lcn::qt_host::view::ContractDescription::deref({respAt.doc, field->node});
                    CHECK(resolved.doc == &::logos::sdk::gen::doc_logos::document);
                    CHECK(lcn::qt_host::view::isKind(resolved, ::logos::sdk::schema::NodeKind::Map));
                    CHECK(lcn::qt_host::view::mapField(resolved, "schema_subtree_root") != nullptr);
                    CHECK(lcn::qt_host::view::mapField(resolved, "value_root") != nullptr);
                }
            }
        }
    }

    // ========================================================================
    // Test 7 (Phase 5 / Spec `513c8faa`): C ABI v7, RC vtable v5 `schema_root`
    //         verification in `_MODULE_init()`, and IC v2 union `logos_caller_view_t`.
    // ========================================================================
    {
        static_assert(LOGOS_C_MAPPING_REVISION == 7u, "expected C ABI v7");
        static_assert(LOGOS_RUNTIME_CONTROL_VTABLE_ABI_VERSION == 5u, "expected RC vtable v5");
        static_assert(LOGOS_INVOCATION_CONTEXT_ABI_VERSION == 2u, "expected IC v2");
        static_assert(LOGOS_CALLER_ADMISSION == 3u, "expected LOGOS_CALLER_ADMISSION == 3u");

        const fs::path abiDir = root / "abi_v7_view";
        writeBytes(abiDir / "view.cbor", encodeViewCbor("Main.qml", "AbiV7View"));
        writeText(abiDir / "Main.qml", "import QtQuick\nItem { width: 10; height: 10 }\n");
        const Bytes cfg = encodeConfig(abiDir.string());

        MountState ms;
        lcn::qt_host::resetQmlAdapterHostForTesting();
        lcn::qt_host::setQmlAdapterHostAlive(true);
        CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onTestMount, onTestWithdraw, &ms) == 0);

        // (a) Flipped byte in RC v5 `schema_root` MUST return LOGOS_ERR_VERSION_MISMATCH, null
        //     context, and call ZERO operations on the rejected binding [SPEC INTERFACE §5.2].
        {
            MockRuntimeControl mockRc;
            logos_runtime_control_vtable_t badVt = MockRuntimeControl::makeRcVtable();
            badVt.schema_root[31] ^= 0x01u;
            logos_runtime_control_binding_t badBind{&badVt, &mockRc};
            const logos_module_init_input_t in = makeInitInput(cfg, &badBind);
            logos_module_context_t* ctx = reinterpret_cast<logos_module_context_t*>(0x1);
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "abi_v7_view");
            CHECK(r.code == LOGOS_ERR_VERSION_MISMATCH);
            CHECK(ctx == nullptr);
            CHECK(mockRc.anyOpCalled.load() == 0);
        }

        // (b) Legacy RC v3 `abi_version` MUST return LOGOS_ERR_VERSION_MISMATCH + null context.
        {
            MockRuntimeControl mockRc;
            logos_runtime_control_vtable_t oldVt = MockRuntimeControl::makeRcVtable();
            oldVt.abi_version = 3u;
            logos_runtime_control_binding_t oldBind{&oldVt, &mockRc};
            const logos_module_init_input_t in = makeInitInput(cfg, &oldBind);
            logos_module_context_t* ctx = reinterpret_cast<logos_module_context_t*>(0x1);
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "abi_v7_view");
            CHECK(r.code == LOGOS_ERR_VERSION_MISMATCH);
            CHECK(ctx == nullptr);
            CHECK(mockRc.anyOpCalled.load() == 0);
        }

        // (c) Undersized RC `struct_size` MUST return LOGOS_ERR_VERSION_MISMATCH + null context.
        {
            MockRuntimeControl mockRc;
            logos_runtime_control_vtable_t smallVt = MockRuntimeControl::makeRcVtable();
            smallVt.struct_size = offsetof(logos_runtime_control_vtable_t, schema_root);
            logos_runtime_control_binding_t smallBind{&smallVt, &mockRc};
            const logos_module_init_input_t in = makeInitInput(cfg, &smallBind);
            logos_module_context_t* ctx = reinterpret_cast<logos_module_context_t*>(0x1);
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "abi_v7_view");
            CHECK(r.code == LOGOS_ERR_VERSION_MISMATCH);
            CHECK(ctx == nullptr);
            CHECK(mockRc.anyOpCalled.load() == 0);
        }

        // (d) Null required RC operation MUST return LOGOS_ERR_MODULE + null context.
        {
            MockRuntimeControl mockRc;
            logos_runtime_control_vtable_t nullOpVt = MockRuntimeControl::makeRcVtable();
            nullOpVt.prepare_call = nullptr;
            logos_runtime_control_binding_t nullOpBind{&nullOpVt, &mockRc};
            const logos_module_init_input_t in = makeInitInput(cfg, &nullOpBind);
            logos_module_context_t* ctx = reinterpret_cast<logos_module_context_t*>(0x1);
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "abi_v7_view");
            CHECK(r.code == LOGOS_ERR_MODULE);
            CHECK(ctx == nullptr);
            CHECK(mockRc.anyOpCalled.load() == 0);
        }

        // (e) Valid RC v5 binding succeeds cleanly!
        {
            MockRuntimeControl mockRc;
            auto goodBind = mockRc.binding();
            const logos_module_init_input_t in = makeInitInput(cfg, &goodBind);
            logos_module_context_t* ctx = nullptr;
            const logos_result_t r = lcn::qt_host::qmlAdapterInitImpl(&in, &ctx, "abi_v7_view");
            CHECK(r.code == LOGOS_OK);
            CHECK(ctx != nullptr);
            if (ctx) lcn::qt_host::qmlAdapterDestroyImpl(ctx, "abi_v7_view");
        }

        // (f) IC v2 tagged union `logos_caller_view_t` validation (`LOGOS_CALLER_ADMISSION`,
        //     `allow_admission = true` vs `false`, malformed UTF-8, unknown kind).
        {
            const char* rtId = "rt-remote-open";
            const char* modId = "consumer_1";

            logos_caller_view_t modCaller{};
            modCaller.kind = LOGOS_CALLER_MODULE;
            modCaller.value.module.runtime_instance_id = {reinterpret_cast<const uint8_t*>(rtId), std::strlen(rtId)};
            modCaller.value.module.module_instance_id = {reinterpret_cast<const uint8_t*>(modId), std::strlen(modId)};
            CHECK(::logos::sdk::abi_check::check_caller_view(modCaller, false).has_value());

            logos_caller_view_t sysCaller{};
            sysCaller.kind = LOGOS_CALLER_SYSTEM_SERVICE;
            sysCaller.value.system_service = {reinterpret_cast<const uint8_t*>(rtId), std::strlen(rtId)};
            CHECK(::logos::sdk::abi_check::check_caller_view(sysCaller, false).has_value());

            logos_caller_view_t admCaller{};
            admCaller.kind = LOGOS_CALLER_ADMISSION;
            admCaller.value.admission.target_runtime = {reinterpret_cast<const uint8_t*>(rtId), std::strlen(rtId)};
            std::memset(admCaller.value.admission.admission_id, 0xA5, 32u);
            CHECK(::logos::sdk::abi_check::check_caller_view(admCaller, true).has_value());
            auto deniedAdm = ::logos::sdk::abi_check::check_caller_view(admCaller, false);
            CHECK(!deniedAdm.has_value() && deniedAdm.error().code == ::logos::sdk::ErrorCode::Module);

            // Invalid UTF-8 target_runtime on admission caller must fail even when allow_admission=true.
            const uint8_t badUtf8[2] = {0xFFu, 0xFEu};
            admCaller.value.admission.target_runtime = {badUtf8, sizeof(badUtf8)};
            CHECK(!::logos::sdk::abi_check::check_caller_view(admCaller, true).has_value());

            logos_caller_view_t unkCaller{};
            unkCaller.kind = 99u;
            CHECK(!::logos::sdk::abi_check::check_caller_view(unkCaller, true).has_value());
        }

        lcn::qt_host::resetQmlAdapterHostForTesting();
    }

    std::error_code ec;
    fs::remove_all(root, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_logos_view: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_logos_view: all checks passed\n");
    return 0;
}
