#pragma once
// view_test_kit.hpp: a view folder with a whole demo contract, a module's configuration, and small CBOR helpers, for
// the tests that load a real view.

#include "QtViewConfigRoots.hpp"

#include <logos/sdk/cbor.hpp>
#include <logos_types.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace view_test {

namespace fs = std::filesystem;
namespace cbor = logos::sdk::cbor;

using Bytes = std::vector<std::uint8_t>;

inline void writeBytes(const fs::path& p, const Bytes& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

inline void writeText(const fs::path& p, std::string_view text)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(text.data(), static_cast<std::streamsize>(text.size()));
}

inline cbor::Value cborMap(std::initializer_list<std::pair<std::string, cbor::Value>> entries)
{
    std::vector<cbor::Entry> m;
    m.reserve(entries.size());
    for (const auto& [k, v] : entries) {
        m.push_back(cbor::Entry{cbor::Value::text(k), v});
    }
    return cbor::Value::map(std::move(m));
}

inline cbor::Value cborArr(std::initializer_list<cbor::Value> items)
{
    std::vector<cbor::Value> a;
    a.reserve(items.size());
    for (const auto& it : items) a.push_back(it);
    return cbor::Value::array(std::move(a));
}

inline Bytes encodeConfig(std::string_view folder)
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

inline Bytes encodeViewCbor(std::string_view entry, std::string_view title)
{
    return cbor::encode(cborMap({
        {"entry", cbor::Value::text(std::string(entry))},
        {"title", cbor::Value::text(std::string(title))},
        {"format", cbor::Value::uint(1u)},
        {"stub_format", cbor::Value::uint(1u)},
    }));
}

// Helpers to build valid `.lcnbd` schema AST nodes.
inline cbor::Value primNode(std::string scalar)
{
    return cborMap({{"node", cbor::Value::text("primitive")}, {"scalar", cbor::Value::text(std::move(scalar))}});
}

inline cbor::Value mapFieldNode(std::string name, bool optional, cbor::Value node)
{
    return cborMap({
        {"name", cbor::Value::text(std::move(name))},
        {"optional", cbor::Value::boolean(optional)},
        {"node", std::move(node)},
    });
}

inline cbor::Value mapNode(std::initializer_list<cbor::Value> fields)
{
    std::vector<cbor::Value> order;
    for (std::size_t i = 0; i < fields.size(); ++i) order.push_back(cbor::Value::uint(i));
    return cborMap({
        {"node", cbor::Value::text("map")},
        {"fields", cborArr(fields)},
        {"order", cbor::Value::array(std::move(order))},
    });
}

inline cbor::Value listNode(cbor::Value elem)
{
    return cborMap({{"node", cbor::Value::text("list")}, {"element", std::move(elem)}});
}

inline cbor::Value litTextNode(std::string s)
{
    return cborMap({
        {"node", cbor::Value::text("literal")},
        {"literal", cborMap({{"scalar", cbor::Value::text("tstr")}, {"value_text", cbor::Value::text(std::move(s))}})},
    });
}

inline cbor::Value declEntry(std::string name, cbor::Value body)
{
    return cborMap({
        {"kind", cbor::Value::text("type")},
        {"name", cbor::Value::text(std::move(name))},
        {"body", std::move(body)},
    });
}

inline cbor::Value methodEntry(std::string bare, std::string req, std::string resp, bool sensReq = false, bool sensResp = false)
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

inline cbor::Value eventEntry(std::string id)
{
    return cborMap({
        {"id", cbor::Value::text(std::move(id))},
        {"namespace", cbor::Value::text("demo.backend")},
        {"doc", cbor::Value::uint(0u)},
    });
}

inline cbor::Value choicePlanLeaf(std::uint64_t arm)
{
    return cborMap({{"plan", cbor::Value::text("leaf")}, {"arm", cbor::Value::uint(arm)}});
}

// Choice between arm 0 (success map) and arm 1 (`{failure: {code, message}}`) decided by field "failure".
inline cbor::Value resultOrFailureChoice(cbor::Value okArm)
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
inline cbor::Value deltaItemChoice(const cbor::Value& rowShape)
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

inline Bytes buildFullSampleLcnbd(
    const std::array<std::uint8_t, 32>& rootBytes, bool includeForbiddenPrompt = false, bool withState = true)
{
    const cbor::Value emptyMap = mapNode({});
    const cbor::Value viewState = mapNode({
        mapFieldNode("status", false, primNode("tstr")),
        mapFieldNode("count", false, primNode("uint32")),
        mapFieldNode("note", true, primNode("tstr")),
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
        eventEntry("ping_event"),
        eventEntry("items_delta_event"),
    };
    if (withState) events.insert(events.begin(), eventEntry("view_state_changed_event"));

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

inline bool waitUntil(const std::function<bool()>& pred, int timeoutMs = 4000)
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

inline logos_module_init_input_t makeInitInput(const Bytes& cfgBytes, const logos_runtime_control_binding_t* rc)
{
    logos_module_init_input_t in{};
    in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    in.struct_size = sizeof(in);
    in.configuration_cbor = cfgBytes.data();
    in.configuration_cbor_len = cfgBytes.size();
    in.runtime_control = rc;
    return in;
}

}  // namespace view_test
