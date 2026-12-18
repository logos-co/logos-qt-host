#pragma once
// Surface.hpp: derives `Logos.View 1.0`'s `Backend` surface from a parsed `.lcnbd`
// `ContractDescription` [B2-C1]. Zero Qt dependency.
//
// Under O4 (`B2-C1`), views NEVER initiate secret prompts on backend methods: `prompt_form` is
// completely absent, and any method declaring `sensitive_request` without `_as_typed` (or transfer
// init declaring `sensitive_request`) is refused fail-closed. In-app marked text (`_as_typed`,
// `_to_show`, `_as_typed_to_show`, `[G1035]`) and marked transfer chunks are preserved.

#include "ContractDesc.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lcn::qt_host::view {

namespace schema = ::logos::sdk::schema;

inline constexpr std::size_t kMaxChunkBytes = 1024u * 1024u;

inline std::string camelName(std::string_view snake)
{
    std::string out;
    out.reserve(snake.size());
    bool firstPart = true;
    bool start = true;
    for (char c : snake) {
        if (c == '_') {
            if (!out.empty()) firstPart = false;
            start = true;
            continue;
        }
        if (start && !firstPart && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.push_back(c);
        start = false;
    }
    return out;
}

inline std::string pascalName(std::string_view text, bool splitDash)
{
    std::string out;
    out.reserve(text.size());
    bool start = true;
    for (char c : text) {
        if (c == '_' || (splitDash && c == '-')) {
            start = true;
            continue;
        }
        if (start && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.push_back(c);
        start = false;
    }
    return out;
}

inline bool isPascalIdentifier(std::string_view s)
{
    if (s.empty() || !(s[0] >= 'A' && s[0] <= 'Z')) return false;
    return std::all_of(s.begin(), s.end(),
        [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

inline const std::set<std::string, std::less<>>& reservedMembers()
{
    static const std::set<std::string, std::less<>> names = {
        "ready",
        "readyChanged",
        "stopped",
        "objectName",
        "objectNameChanged",
        "destroyed",
        "deleteLater",
        "destroy",
        "toString",
        "constructor",
        "hasOwnProperty",
        "isPrototypeOf",
        "propertyIsEnumerable",
        "toLocaleString",
        "valueOf",
    };
    return names;
}

inline bool isReservedMember(std::string_view name)
{
    if (reservedMembers().count(name) != 0u) return true;
    return name.size() > 2u && name[0] == 'o' && name[1] == 'n' && name[2] >= 'A' && name[2] <= 'Z';
}

inline const std::set<std::string, std::less<>>& reservedRoles()
{
    static const std::set<std::string, std::less<>> names = {"index", "model", "modelData"};
    return names;
}

inline schema::At deref(schema::At at) { return ContractDescription::deref(at); }

inline const schema::Node* nodeOf(schema::At at)
{
    if (!at.doc || at.node == schema::kNone || at.node >= at.doc->nodes.size()) return nullptr;
    return &at.doc->nodes[at.node];
}

inline bool isKind(schema::At at, schema::NodeKind k)
{
    const auto* n = nodeOf(at);
    return n && n->kind == k;
}

inline const schema::Field* mapField(schema::At map, std::string_view name)
{
    const auto* n = nodeOf(map);
    if (!n || n->kind != schema::NodeKind::Map) return nullptr;
    for (std::uint32_t i = 0; i < n->count; ++i) {
        const auto& f = map.doc->fields[n->first + i];
        if (f.name == name) return &f;
    }
    return nullptr;
}

inline schema::At fieldType(schema::At map, const schema::Field& f) { return deref(schema::At{map.doc, f.node}); }

inline bool isScalar(schema::At at, schema::Scalar s)
{
    const auto* n = nodeOf(deref(at));
    return n && n->kind == schema::NodeKind::Primitive && n->scalar == s;
}

inline std::vector<schema::At> armsOf(schema::At response)
{
    std::vector<schema::At> out;
    const schema::At r = deref(response);
    const auto* n = nodeOf(r);
    if (!n) return out;
    if (n->kind == schema::NodeKind::Choice) {
        for (std::uint32_t i = 0; i < n->count; ++i) out.push_back(deref({r.doc, r.doc->indices[n->first + i]}));
    } else {
        out.push_back(r);
    }
    return out;
}

inline std::optional<std::vector<std::string>> textLiterals(schema::At at)
{
    const schema::At c = deref(at);
    const auto* n = nodeOf(c);
    if (!n || n->kind != schema::NodeKind::Choice || n->count == 0u) return std::nullopt;
    std::vector<std::string> out;
    for (std::uint32_t i = 0; i < n->count; ++i) {
        const auto* a = nodeOf(deref({c.doc, c.doc->indices[n->first + i]}));
        if (!a || a->kind != schema::NodeKind::Literal || a->literal.kind != ::logos::sdk::cbor::Kind::Text) {
            return std::nullopt;
        }
        out.emplace_back(a->literal.text);
    }
    return out;
}

inline std::string declNameOf(const schema::Document* doc, std::uint32_t body)
{
    if (!doc) return {};
    for (const auto& d : doc->decls) {
        if (d.body == body) return std::string(d.name);
    }
    return {};
}

struct FailureArm {
    bool present = false;
    std::uint32_t arm = 0;
    schema::At type{};
    bool hasMessage = false;
};

struct MethodMember {
    std::string qml;
    const MethodDesc* desc = nullptr;
    bool takesParams = false;
    bool typedRequest = false;  // `_as_typed`: marked request typed in-app [G1035]
    bool shownAnswer = false;   // `_to_show`: marked answer shown in-app [G1035]
    FailureArm failure;
};

enum class Direction { Upload, Download };

struct TransferMember {
    std::string qml;
    std::string stem;
    Direction direction = Direction::Upload;
    const MethodDesc* init = nullptr;
    const MethodDesc* chunk = nullptr;
    const MethodDesc* finalize = nullptr;
    const MethodDesc* cancel = nullptr;
    std::size_t chunkBytes = kMaxChunkBytes;
    bool initTakesFilename = false;
    bool initTakesChunkSize = false;
    bool chunkTakesMax = false;
    bool initAnswersSize = false;
    bool initTakesParams = false;
    FailureArm initFailure;
    FailureArm chunkFailure;
    FailureArm finalizeFailure;
    bool chunkMarked = false;
};

struct SignalMember {
    std::string qml;
    const EventDesc* desc = nullptr;
};

struct StateMember {
    std::string qml;
    std::string wire;
    schema::At type{};
};

struct ViewStateConvention {
    bool present = false;
    const MethodDesc* getter = nullptr;
    const EventDesc* changed = nullptr;
    schema::At map{};
    FailureArm getterFailure;
    std::vector<StateMember> fields;
};

struct Role {
    std::string qml;
    std::string wire;
};

struct ModelMember {
    std::string qml;
    std::string stem;
    const MethodDesc* snapshot = nullptr;
    const EventDesc* delta = nullptr;
    schema::At row{};
    std::vector<Role> roles;
    FailureArm snapshotFailure;
};

struct EnumType {
    std::string qml;
    std::string decl;
    std::vector<std::pair<std::string, std::string>> members;
};

class Surface {
public:
    std::shared_ptr<ContractDescription> desc;
    std::vector<MethodMember> methods;
    std::vector<TransferMember> transfers;
    std::vector<SignalMember> signalMembers;
    ViewStateConvention state;
    std::vector<ModelMember> models;
    std::vector<EnumType> enums;

    static std::shared_ptr<const Surface> empty()
    {
        auto s = std::make_shared<Surface>();
        s->desc = std::make_shared<ContractDescription>();
        return s;
    }

    static ::logos::sdk::Expected<std::shared_ptr<const Surface>, std::string> build(
        std::shared_ptr<ContractDescription> desc);
};

namespace detail {

using ::logos::sdk::unexpected;

inline std::string localOf(std::string_view qualified) { return std::string(stripNamespace(qualified)); }

struct ScreenSuffix {
    bool typed = false;
    bool shown = false;
    bool reversed = false;
};

inline bool endsWith(std::string_view s, std::string_view suffix)
{
    return s.size() > suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

inline ScreenSuffix screenSuffixOf(std::string_view local)
{
    ScreenSuffix x;
    if (endsWith(local, "_to_show_as_typed")) {
        x.reversed = true;
    } else if (endsWith(local, "_as_typed_to_show")) {
        x.typed = true;
        x.shown = true;
    } else if (endsWith(local, "_to_show")) {
        x.shown = true;
    } else if (endsWith(local, "_as_typed")) {
        x.typed = true;
    }
    return x;
}

inline ::logos::sdk::Expected<FailureArm, std::string> failureArmOf(const MethodDesc& m)
{
    FailureArm out;
    const auto arms = armsOf(m.responseSchema);
    for (std::uint32_t i = 0; i < arms.size(); ++i) {
        const auto* n = nodeOf(arms[i]);
        if (!n || n->kind != schema::NodeKind::Map) continue;
        const schema::Field* f = mapField(arms[i], "failure");
        if (!f) continue;
        if (n->count != 1u) {
            return unexpected("method " + m.localName
                + ": a response arm declares `failure` beside other members; the failure arm is a map with the one "
                  "member `failure`");
        }
        if (out.present) return unexpected("method " + m.localName + ": the response declares two failure arms");
        const schema::At type = fieldType(arms[i], *f);
        if (!isKind(type, schema::NodeKind::Map)) {
            return unexpected("method " + m.localName + ": its failure type is not a map with a text `code`");
        }
        const schema::Field* code = mapField(type, "code");
        if (!code) return unexpected("method " + m.localName + ": its failure type has no `code` field");
        const schema::At codeType = fieldType(type, *code);
        if (!isScalar(codeType, schema::Scalar::Tstr) && !textLiterals(codeType)) {
            return unexpected("method " + m.localName + ": its failure type's `code` is not text");
        }
        out.present = true;
        out.arm = i;
        out.type = type;
        out.hasMessage = mapField(type, "message") != nullptr;
    }
    return out;
}

inline std::vector<schema::At> successArms(const MethodDesc& m, const FailureArm& failure)
{
    std::vector<schema::At> out;
    const auto arms = armsOf(m.responseSchema);
    for (std::uint32_t i = 0; i < arms.size(); ++i) {
        if (!failure.present || i != failure.arm) out.push_back(arms[i]);
    }
    return out;
}

inline bool takesOnly(schema::At map, std::initializer_list<std::string_view> required)
{
    const auto* n = nodeOf(map);
    if (!n || n->kind != schema::NodeKind::Map) return false;
    for (auto r : required) {
        if (!mapField(map, r)) return false;
    }
    for (std::uint32_t i = 0; i < n->count; ++i) {
        const auto& f = map.doc->fields[n->first + i];
        const bool listed = std::find(required.begin(), required.end(), f.name) != required.end();
        if (!listed && !f.optional) return false;
    }
    return true;
}

inline std::size_t bstrMax(schema::At type)
{
    const auto* n = nodeOf(deref(type));
    if (!n || n->kind != schema::NodeKind::Primitive || n->scalar != schema::Scalar::Bstr || !n->sized) return 0u;
    return static_cast<std::size_t>(n->max);
}

class NameTable {
public:
    std::optional<std::string> take(const std::string& name, const std::string& item)
    {
        if (isReservedMember(name)) {
            return item + " gives `" + name + "`, a name reserved on Backend";
        }
        auto [it, fresh] = taken_.emplace(name, item);
        if (!fresh) return it->second + " and " + item + " give one name, `" + name + "`";
        return std::nullopt;
    }

private:
    std::map<std::string, std::string> taken_;
};

class MapWalk {
public:
    std::optional<std::string> walk(schema::At root, const std::string& context)
    {
        std::vector<std::pair<schema::At, std::string>> stack{{root, context}};
        while (!stack.empty()) {
            auto [at, where] = stack.back();
            stack.pop_back();
            const auto* n = nodeOf(at);
            if (!n) continue;
            if (!seen_.insert({at.doc, at.node}).second) continue;
            switch (n->kind) {
            case schema::NodeKind::LocalRef:
            case schema::NodeKind::ImportedRef: {
                const schema::At to = schema::resolve(*at.doc, *n);
                std::string name = declNameOf(to.doc, to.node);
                stack.push_back({to, name.empty() ? where : name});
                break;
            }
            case schema::NodeKind::Map: {
                std::map<std::string, std::string> keys;
                for (std::uint32_t i = 0; i < n->count; ++i) {
                    const auto& f = at.doc->fields[n->first + i];
                    const std::string c = camelName(f.name);
                    auto [it, fresh] = keys.emplace(c, std::string(f.name));
                    if (!fresh) {
                        return where + ": keys `" + it->second + "` and `" + std::string(f.name) + "` give one name, `"
                            + c + "`";
                    }
                    stack.push_back({{at.doc, f.node}, where});
                }
                break;
            }
            case schema::NodeKind::List:
                stack.push_back({{at.doc, n->child}, where});
                break;
            case schema::NodeKind::Tuple:
            case schema::NodeKind::Choice:
                for (std::uint32_t i = 0; i < n->count; ++i) {
                    stack.push_back({{at.doc, at.doc->indices[n->first + i]}, where});
                }
                break;
            default:
                break;
            }
        }
        return std::nullopt;
    }

private:
    std::set<std::pair<const schema::Document*, std::uint32_t>> seen_;
};

}  // namespace detail

inline ::logos::sdk::Expected<std::shared_ptr<const Surface>, std::string> Surface::build(
    std::shared_ptr<ContractDescription> desc)
{
    using detail::endsWith;
    using detail::localOf;
    using ::logos::sdk::unexpected;
    if (!desc) return unexpected(std::string("no description"));
    auto s = std::make_shared<Surface>();
    s->desc = desc;

    std::map<const MethodDesc*, detail::ScreenSuffix> screen;
    for (const auto& m : desc->methods) {
        const std::string sent = localOf(m.bare.empty() ? m.name : m.bare);
        if (!m.bare.empty() && !m.name.empty() && sent != localOf(m.name)) {
            return unexpected(
                "method " + m.localName + ": it is sent as `" + m.bare + "`, whose local name is `" + sent + "`");
        }
        const detail::ScreenSuffix x = detail::screenSuffixOf(sent);
        if (x.reversed) {
            return unexpected("method " + sent + ": `_to_show_as_typed` is refused; use `_as_typed_to_show`");
        }
        if (x.shown && !m.sensitiveResponse) {
            return unexpected("method " + sent + ": `_to_show` requires a sensitive response");
        }
        if (x.typed && !m.sensitiveRequest) {
            return unexpected("method " + sent + ": `_as_typed` requires a sensitive request");
        }
        screen[&m] = x;
    }

    auto findMethod = [&](std::string_view local) -> const MethodDesc* {
        for (const auto& m : desc->methods) {
            if (m.localName == local) return &m;
        }
        return nullptr;
    };
    auto findEvent = [&](std::string_view local) -> const EventDesc* {
        for (const auto& e : desc->events) {
            if (e.localName == local) return &e;
        }
        return nullptr;
    };
    std::set<const MethodDesc*> hiddenMethods;
    std::set<const EventDesc*> hiddenEvents;

    {
        detail::MapWalk walk;
        for (const auto& m : desc->methods) {
            if (auto e = walk.walk(m.requestSchema, m.requestDecl.empty() ? "method " + m.localName : m.requestDecl)) {
                return unexpected(*e);
            }
            if (auto e
                = walk.walk(m.responseSchema, m.responseDecl.empty() ? "method " + m.localName : m.responseDecl)) {
                return unexpected(*e);
            }
        }
        for (const auto& e : desc->events) {
            if (auto err = walk.walk(e.payloadSchema, e.id)) return unexpected(*err);
        }
    }

    std::map<const MethodDesc*, FailureArm> failures;
    for (const auto& m : desc->methods) {
        auto f = detail::failureArmOf(m);
        if (!f) return unexpected(f.error());
        failures[&m] = *f;
    }

    // View state: `get_view_state` + `view_state_changed_event`.
    if (const MethodDesc* getter = findMethod("get_view_state")) {
        if (const EventDesc* changed = findEvent("view_state_changed_event")) {
            ViewStateConvention& vs = s->state;
            vs.present = true;
            vs.getter = getter;
            vs.changed = changed;
            vs.getterFailure = failures[getter];
            if (getter->sensitiveResponse) {
                return unexpected(
                    std::string("view state: get_view_state's answer is marked sensitive, and its fields would be "
                                "ordinary QML values"));
            }
            const auto ok = detail::successArms(*getter, vs.getterFailure);
            if (ok.size() != 1u || !isKind(ok[0], schema::NodeKind::Map)) {
                return unexpected(std::string("view state: get_view_state's answer is not one map of fields"));
            }
            if (!detail::takesOnly(deref(getter->requestSchema), {})) {
                return unexpected(std::string("view state: get_view_state takes a field"));
            }
            vs.map = ok[0];
            const auto* n = nodeOf(vs.map);
            for (std::uint32_t i = 0; i < n->count; ++i) {
                const auto& f = vs.map.doc->fields[n->first + i];
                vs.fields.push_back(StateMember{camelName(f.name), std::string(f.name), deref({vs.map.doc, f.node})});
            }
            const schema::At ev = deref(changed->payloadSchema);
            const auto* en = nodeOf(ev);
            if (!en || en->kind != schema::NodeKind::Map) {
                return unexpected(std::string("view state: view_state_changed_event is not a map of fields"));
            }
            for (std::uint32_t i = 0; i < en->count; ++i) {
                const auto& f = ev.doc->fields[en->first + i];
                if (!mapField(vs.map, f.name)) {
                    return unexpected("view state: view_state_changed_event carries `" + std::string(f.name)
                        + "`, which get_view_state does not declare");
                }
            }
            hiddenMethods.insert(getter);
            hiddenEvents.insert(changed);
        }
    }

    // Models: `<m>_snapshot` + `<m>_delta_event`.
    for (const auto& m : desc->methods) {
        if (!endsWith(m.localName, "_snapshot")) continue;
        const std::string stem = m.localName.substr(0, m.localName.size() - std::string_view("_snapshot").size());
        const EventDesc* delta = findEvent(stem + "_delta_event");
        if (!delta) continue;
        ModelMember mm;
        mm.qml = camelName(stem);
        mm.stem = stem;
        mm.snapshot = &m;
        mm.delta = delta;
        mm.snapshotFailure = failures[&m];
        const auto ok = detail::successArms(m, mm.snapshotFailure);
        const std::string who = "model " + stem;
        if (m.sensitiveResponse) {
            return unexpected(who + ": " + m.localName + "'s answer is marked sensitive");
        }
        if (ok.size() != 1u || !isKind(ok[0], schema::NodeKind::Map)) {
            return unexpected(who + ": " + m.localName + "'s answer is not one map");
        }
        const schema::Field* rev = mapField(ok[0], "revision");
        const schema::Field* rows = mapField(ok[0], "rows");
        if (!rev || !isScalar({ok[0].doc, rev->node}, schema::Scalar::Uint64)) {
            return unexpected(who + ": " + m.localName + " declares no `revision: uint64`");
        }
        if (!rows || !isKind(fieldType(ok[0], *rows), schema::NodeKind::List)) {
            return unexpected(who + ": " + m.localName + " declares no `rows` list");
        }
        const schema::At list = fieldType(ok[0], *rows);
        mm.row = deref({list.doc, nodeOf(list)->child});
        if (!isKind(mm.row, schema::NodeKind::Map)) return unexpected(who + ": a row is not a map");
        const schema::At ev = deref(delta->payloadSchema);
        if (!mapField(ev, "prev_revision") || !mapField(ev, "new_revision") || !mapField(ev, "ops")) {
            return unexpected(who + ": " + delta->localName + " is not {prev_revision, new_revision, ops}");
        }
        const auto* rn = nodeOf(mm.row);
        for (std::uint32_t i = 0; i < rn->count; ++i) {
            const auto& f = mm.row.doc->fields[rn->first + i];
            const std::string c = camelName(f.name);
            if (reservedRoles().count(c) != 0u) {
                return unexpected(
                    who + ": the row field `" + std::string(f.name) + "` gives reserved role `" + c + "`");
            }
            mm.roles.push_back(Role{c, std::string(f.name)});
        }
        hiddenMethods.insert(&m);
        hiddenEvents.insert(delta);
        s->models.push_back(std::move(mm));
    }

    // Transfers: `<x>_init`, `<x>_chunk`, `<x>_finalize`, optional `<x>_cancel`.
    for (const auto& m : desc->methods) {
        if (!endsWith(m.localName, "_init")) continue;
        const std::string stem = m.localName.substr(0, m.localName.size() - std::string_view("_init").size());
        const MethodDesc* chunk = findMethod(stem + "_chunk");
        const MethodDesc* fin = findMethod(stem + "_finalize");
        if (!chunk || !fin) continue;
        const std::string who = "transfer " + stem;
        // [B2-C1 / O4] Views never initiate secret prompts for transfer init.
        if (m.sensitiveRequest) {
            return unexpected(
                who + ": sensitive init request is not callable from a view (use consent_prompt from the backend)");
        }
        TransferMember t;
        t.qml = camelName(stem);
        t.stem = stem;
        t.init = &m;
        t.chunk = chunk;
        t.finalize = fin;
        t.cancel = findMethod(stem + "_cancel");
        t.initFailure = failures[&m];
        t.chunkFailure = failures[chunk];
        t.finalizeFailure = failures[fin];

        const schema::At creq = deref(chunk->requestSchema);
        const auto chunkOk = detail::successArms(*chunk, t.chunkFailure);
        const schema::Field* upData = mapField(creq, "data");
        const bool upload = upData && isScalar({creq.doc, upData->node}, schema::Scalar::Bstr);
        bool download = false;
        std::size_t declared = 0;
        if (chunkOk.size() == 1u) {
            const schema::Field* d = mapField(chunkOk[0], "data");
            const schema::Field* eof = mapField(chunkOk[0], "eof");
            download = d && eof && isScalar({chunkOk[0].doc, d->node}, schema::Scalar::Bstr)
                && isScalar({chunkOk[0].doc, eof->node}, schema::Scalar::Bool);
            if (download) declared = detail::bstrMax({chunkOk[0].doc, d->node});
        }
        if (upload == download) {
            return unexpected(who + ": " + chunk->localName + " is neither an upload nor a download chunk");
        }
        if (upload) {
            t.direction = Direction::Upload;
            declared = detail::bstrMax({creq.doc, upData->node});
            if (!detail::takesOnly(creq, {"session", "data"})) {
                return unexpected(who + ": " + chunk->localName + " does not take {session, data}");
            }
            t.chunkMarked = chunk->sensitiveRequest;
            const schema::At ireq = deref(m.requestSchema);
            t.initTakesFilename = mapField(ireq, "filename") != nullptr;
            t.initTakesChunkSize = mapField(ireq, "chunk_size") != nullptr;
        } else {
            t.direction = Direction::Download;
            if (!detail::takesOnly(creq, {"session"})) {
                return unexpected(who + ": " + chunk->localName + " does not take {session, ? max}");
            }
            if (const schema::Field* mx = mapField(creq, "max"); mx && !mx->optional) {
                return unexpected(who + ": " + chunk->localName + "'s `max` is not optional");
            }
            t.chunkTakesMax = mapField(creq, "max") != nullptr;
            t.chunkMarked = chunk->sensitiveResponse;
        }
        t.chunkBytes = declared == 0u ? kMaxChunkBytes : std::min(kMaxChunkBytes, declared);
        {
            const schema::At ireq = deref(m.requestSchema);
            if (const auto* in = nodeOf(ireq); in && in->kind == schema::NodeKind::Map) {
                for (std::uint32_t i = 0; i < in->count; ++i) {
                    const schema::Field& f = ireq.doc->fields[in->first + i];
                    const bool hostFilled = t.direction == Direction::Upload
                        && ((f.name == "filename" && t.initTakesFilename)
                            || (f.name == "chunk_size" && t.initTakesChunkSize));
                    if (!hostFilled) t.initTakesParams = true;
                }
            }
        }
        const auto initOk = detail::successArms(m, t.initFailure);
        if (initOk.size() != 1u || !mapField(initOk[0], "session")) {
            return unexpected(who + ": " + m.localName + " does not answer {session, ...}");
        }
        if (t.direction == Direction::Download) {
            t.initAnswersSize = mapField(initOk[0], "size") != nullptr;
        }
        if (!detail::takesOnly(deref(fin->requestSchema), {"session"})) {
            return unexpected(who + ": " + fin->localName + " does not take {session}");
        }
        if (t.cancel && !detail::takesOnly(deref(t.cancel->requestSchema), {"session"})) {
            return unexpected(who + ": " + t.cancel->localName + " does not take {session}");
        }
        hiddenMethods.insert(&m);
        hiddenMethods.insert(chunk);
        hiddenMethods.insert(fin);
        if (t.cancel) hiddenMethods.insert(t.cancel);
        s->transfers.push_back(std::move(t));
    }

    // Plain methods.
    for (const auto& m : desc->methods) {
        if (hiddenMethods.count(&m) != 0u) continue;
        MethodMember mm;
        mm.qml = camelName(m.localName);
        mm.desc = &m;
        mm.failure = failures[&m];
        mm.typedRequest = screen[&m].typed;
        mm.shownAnswer = screen[&m].shown;
        // [B2-C1 / O4] Views never initiate secret prompts via Backend.<method>(params, prompt).
        if (m.sensitiveRequest && !mm.typedRequest) {
            return unexpected("method " + m.localName
                + ": sensitive request without _as_typed is not callable from a view (use consent_prompt from the "
                  "backend)");
        }
        const schema::At req = deref(m.requestSchema);
        const auto* rn = nodeOf(req);
        mm.takesParams = !(rn && rn->kind == schema::NodeKind::Map && rn->count == 0u);
        s->methods.push_back(std::move(mm));
    }

    // Signals.
    for (const auto& e : desc->events) {
        if (hiddenEvents.count(&e) != 0u) continue;
        std::string_view sig = e.localName;
        if (endsWith(sig, "_event")) sig = sig.substr(0, sig.size() - std::string_view("_event").size());
        s->signalMembers.push_back(SignalMember{camelName(sig), &e});
    }

    // Enums.
    {
        std::set<std::string> enumNames;
        for (const auto& rdoc : desc->docs) {
            for (const auto& d : rdoc->decls) {
                const auto lits = textLiterals({&rdoc->doc, d.body});
                if (!lits) continue;
                EnumType en;
                en.qml = pascalName(localOf(d.name), false);
                en.decl = std::string(d.name);
                bool ok = isPascalIdentifier(en.qml);
                std::set<std::string> memberNames;
                for (const auto& lit : *lits) {
                    const std::string p = pascalName(lit, true);
                    if (!isPascalIdentifier(p)) {
                        ok = false;
                        break;
                    }
                    if (!memberNames.insert(p).second) {
                        return unexpected("enum " + en.decl + ": two members give one name, `" + p + "`");
                    }
                    en.members.emplace_back(p, lit);
                }
                if (!ok) continue;
                if (!enumNames.insert(en.qml).second) {
                    return unexpected("enum " + en.decl + " collides with enum `" + en.qml + "`");
                }
                s->enums.push_back(std::move(en));
            }
        }
    }

    detail::NameTable names;
    for (const auto& m : s->methods) {
        if (auto e = names.take(m.qml, "method " + m.desc->localName)) return unexpected(*e);
    }
    for (const auto& t : s->transfers) {
        if (auto e = names.take(t.qml, "transfer " + t.stem)) return unexpected(*e);
    }
    for (const auto& sg : s->signalMembers) {
        if (auto e = names.take(sg.qml, "event " + sg.desc->localName)) return unexpected(*e);
    }
    for (const auto& f : s->state.fields) {
        if (auto e = names.take(f.qml, "view-state field " + f.wire)) return unexpected(*e);
        if (auto e = names.take(f.qml + "Changed", "view-state field " + f.wire + " (its notify)")) {
            return unexpected(*e);
        }
    }
    for (const auto& m : s->models) {
        if (auto e = names.take(m.qml, "model " + m.stem)) return unexpected(*e);
    }
    for (const auto& en : s->enums) {
        if (auto e = names.take(en.qml, "enum " + en.decl)) return unexpected(*e);
    }

    return std::shared_ptr<const Surface>(std::move(s));
}

}  // namespace lcn::qt_host::view
