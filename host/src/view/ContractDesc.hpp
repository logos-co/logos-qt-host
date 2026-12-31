#pragma once
// ContractDesc.hpp: pure C++20 `.lcnbd` (logos-binding-description v1) reader and live
// `logos::sdk::schema::Document` builder [B2-C1]. Zero Qt dependency.

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/expected.hpp>
#include <logos/sdk/gen/logos_common.hpp>
#include <logos/sdk/schema.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lcn::qt_host::view {

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif

// A contract's names are ASCII. Never the C library's `toupper`: it goes by the person's language, and in Turkish it
// leaves `i` as it is, so that `list_installed` would be `listinstalled` in QML.
constexpr char asciiUpper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
static_assert(asciiUpper('i') == 'I' && asciiUpper('z') == 'Z' && asciiUpper('I') == 'I' && asciiUpper('_') == '_'
    && asciiUpper('7') == '7');

inline std::string toCamelCase(std::string_view snake)
{
    std::string out;
    out.reserve(snake.size());
    bool upperNext = false;
    for (char c : snake) {
        if (c == '_') {
            upperNext = !out.empty();
        } else if (upperNext) {
            out.push_back(asciiUpper(c));
            upperNext = false;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline std::string toPascalCase(std::string_view snake)
{
    std::string camel = toCamelCase(snake);
    if (!camel.empty()) {
        camel[0] = asciiUpper(camel[0]);
    }
    return camel;
}

struct MethodDesc {
    std::string bare;
    std::string name;
    std::string localName;
    std::string camelName;
    std::string nameSpace;
    std::string requestDecl;
    std::string responseDecl;
    std::uint32_t docIndex = 0;
    bool sensitiveRequest = false;
    bool sensitiveResponse = false;
    ::logos::sdk::schema::At requestSchema{};
    ::logos::sdk::schema::At responseSchema{};
};

struct EventDesc {
    std::string id;
    std::string nameSpace;
    std::string localName;
    std::string signalSnake;
    std::string signalCamel;
    std::uint32_t docIndex = 0;
    ::logos::sdk::schema::At payloadSchema{};
};

// Owned storage for one `logos::sdk::schema::Document` plus its live span view.
struct RuntimeSchemaDoc {
    std::string nameSpace;
    std::string role;
    std::string place;
    std::optional<std::string> moduleName;
    std::array<std::uint8_t, 32> root{};

    std::deque<std::string> strings;
    std::vector<::logos::sdk::schema::Node> nodes;
    std::vector<::logos::sdk::schema::Field> fields;
    std::vector<std::uint32_t> indices;
    std::vector<::logos::sdk::schema::Plan> plans;
    std::vector<::logos::sdk::schema::Branch> branches;
    std::vector<::logos::sdk::schema::Decl> decls;
    std::vector<const ::logos::sdk::schema::Document*> imports;
    ::logos::sdk::schema::Document doc{};

    std::string_view intern(std::string_view sv)
    {
        strings.emplace_back(sv);
        return strings.back();
    }

    void bindSpans() noexcept
    {
        doc.name_space = nameSpace;
        doc.root = root;
        doc.nodes = nodes;
        doc.fields = fields;
        doc.indices = indices;
        doc.plans = plans;
        doc.branches = branches;
        doc.decls = decls;
        doc.imports = imports;
    }
};

namespace detail {

inline std::string_view stripNamespace(std::string_view qualified) noexcept
{
    const auto dot = qualified.rfind('.');
    if (dot == std::string_view::npos) return qualified;
    return qualified.substr(dot + 1u);
}

inline ::logos::sdk::Expected<::logos::sdk::schema::Scalar, std::string> parseScalar(std::string_view s)
{
    using S = ::logos::sdk::schema::Scalar;
    if (s == "bool") return S::Bool;
    if (s == "uint8") return S::Uint8;
    if (s == "uint16") return S::Uint16;
    if (s == "uint32") return S::Uint32;
    if (s == "uint64") return S::Uint64;
    if (s == "int8") return S::Int8;
    if (s == "int16") return S::Int16;
    if (s == "int32") return S::Int32;
    if (s == "int64") return S::Int64;
    if (s == "tstr") return S::Tstr;
    if (s == "bstr") return S::Bstr;
    return ::logos::sdk::unexpected(std::string("unknown scalar: ") + std::string(s));
}

struct PendingRef {
    std::uint32_t nodeIdx = 0;
    bool imported = false;
    bool common = false;
    std::uint32_t docIdx = 0;
    std::string target;
};

inline ::logos::sdk::Expected<::logos::sdk::schema::Lit, std::string> parseNodeLiteral(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc)
{
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("literal: not a map"));
    const auto* sc = v.find("scalar");
    if (!sc || !sc->is(cbor::Kind::Text)) return unexpected(std::string("literal: missing scalar"));
    schema::Lit lit{};
    const auto s = sc->text_view();
    if (s == "bool") {
        const auto* b = v.find("value_bool");
        if (!b || !b->is(cbor::Kind::Bool)) return unexpected(std::string("literal: missing value_bool"));
        lit.kind = cbor::Kind::Bool;
        lit.arg = b->as_bool() ? 1u : 0u;
    } else if (s == "uint64") {
        const auto* u = v.find("value_unsigned");
        if (!u || !u->is(cbor::Kind::Uint)) return unexpected(std::string("literal: missing value_unsigned"));
        lit.kind = cbor::Kind::Uint;
        lit.arg = u->arg();
    } else if (s == "int64") {
        const auto* i = v.find("value_signed");
        if (!i || (!i->is(cbor::Kind::Uint) && !i->is(cbor::Kind::Nint))) {
            return unexpected(std::string("literal: missing value_signed"));
        }
        lit.kind = i->kind();
        lit.arg = i->arg();
    } else if (s == "tstr") {
        const auto* t = v.find("value_text");
        if (!t || !t->is(cbor::Kind::Text)) return unexpected(std::string("literal: missing value_text"));
        lit.kind = cbor::Kind::Text;
        lit.text = doc.intern(t->text_view());
    } else {
        return unexpected(std::string("literal: unknown scalar ") + std::string(s));
    }
    return lit;
}

inline ::logos::sdk::Expected<::logos::sdk::schema::Lit, std::string> parsePlanLiteral(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc)
{
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("plan_literal: not a map"));
    const auto* kind = v.find("cbor");
    if (!kind || !kind->is(cbor::Kind::Text)) return unexpected(std::string("plan_literal: missing cbor"));
    schema::Lit lit{};
    const auto k = kind->text_view();
    if (k == "bool") {
        const auto* b = v.find("value_bool");
        if (!b || !b->is(cbor::Kind::Bool)) return unexpected(std::string("plan_literal: missing value_bool"));
        lit.kind = cbor::Kind::Bool;
        lit.arg = b->as_bool() ? 1u : 0u;
    } else if (k == "uint") {
        const auto* u = v.find("value_unsigned");
        if (!u || !u->is(cbor::Kind::Uint)) return unexpected(std::string("plan_literal: missing value_unsigned"));
        lit.kind = cbor::Kind::Uint;
        lit.arg = u->arg();
    } else if (k == "nint") {
        const auto* n = v.find("value_negative");
        if (!n || !n->is(cbor::Kind::Uint)) return unexpected(std::string("plan_literal: missing value_negative"));
        lit.kind = cbor::Kind::Nint;
        lit.arg = n->arg();
    } else if (k == "tstr") {
        const auto* t = v.find("value_text");
        if (!t || !t->is(cbor::Kind::Text)) return unexpected(std::string("plan_literal: missing value_text"));
        lit.kind = cbor::Kind::Text;
        lit.text = doc.intern(t->text_view());
    } else {
        return unexpected(std::string("plan_literal: unknown cbor kind ") + std::string(k));
    }
    return lit;
}

inline ::logos::sdk::Expected<std::uint32_t, std::string> parsePlan(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc)
{
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("plan: not a map"));
    const auto* kind = v.find("plan");
    if (!kind || !kind->is(cbor::Kind::Text)) return unexpected(std::string("plan: missing plan kind"));

    const auto at = static_cast<std::uint32_t>(doc.plans.size());
    doc.plans.emplace_back();

    if (kind->text_view() == "leaf") {
        const auto* arm = v.find("arm");
        if (!arm || !arm->is(cbor::Kind::Uint)) return unexpected(std::string("plan leaf: missing arm"));
        doc.plans[at].leaf = true;
        doc.plans[at].arm = static_cast<std::uint32_t>(arm->arg());
        return at;
    }

    if (kind->text_view() != "test") {
        return unexpected(std::string("plan: unknown kind ") + std::string(kind->text_view()));
    }

    const auto* test = v.find("test");
    const auto* branchesV = v.find("branches");
    if (!test || !test->is(cbor::Kind::Text) || !branchesV || !branchesV->is(cbor::Kind::Array)) {
        return unexpected(std::string("plan test: missing test or branches"));
    }

    schema::Plan p{};
    p.leaf = false;
    const auto t = test->text_view();
    if (t == "major type")
        p.test = schema::Test::MajorType;
    else if (t == "scalar literal")
        p.test = schema::Test::ScalarLiteral;
    else if (t == "tuple length")
        p.test = schema::Test::TupleLength;
    else if (t == "map-field literal")
        p.test = schema::Test::FieldLiteral;
    else
        return unexpected(std::string("plan test: unknown test ") + std::string(t));

    if (const auto* f = v.find("field"); f && f->is(cbor::Kind::Text)) {
        p.field = doc.intern(f->text_view());
    }

    std::vector<schema::Branch> localBranches;
    localBranches.reserve(branchesV->items().size());
    for (const auto& bv : branchesV->items()) {
        if (!bv.is(cbor::Kind::Map)) return unexpected(std::string("branch: not a map"));
        const auto* ov = bv.find("outcome");
        if (!ov || !ov->is(cbor::Kind::Map)) return unexpected(std::string("branch: missing outcome"));
        const auto* okind = ov->find("outcome");
        if (!okind || !okind->is(cbor::Kind::Text)) return unexpected(std::string("outcome: missing kind"));

        schema::Branch br{};
        const auto ok = okind->text_view();
        if (ok == "major") {
            const auto* m = ov->find("major");
            if (!m || !m->is(cbor::Kind::Uint)) return unexpected(std::string("outcome major: missing major"));
            br.outcome = schema::Outcome::Major;
            br.major = static_cast<std::uint8_t>(m->arg());
        } else if (ok == "literal") {
            const auto* lv = ov->find("literal");
            if (!lv) return unexpected(std::string("outcome literal: missing literal"));
            auto lit = parsePlanLiteral(*lv, doc);
            if (!lit) return unexpected(lit.error());
            br.outcome = schema::Outcome::Literal;
            br.literal = *lit;
        } else if (ok == "length") {
            const auto* lv = ov->find("length");
            if (!lv || !lv->is(cbor::Kind::Uint)) return unexpected(std::string("outcome length: missing length"));
            br.outcome = schema::Outcome::Length;
            br.length = lv->arg();
        } else if (ok == "absent") {
            br.outcome = schema::Outcome::Absent;
        } else if (ok == "other") {
            br.outcome = schema::Outcome::Other;
        } else if (ok == "not-applicable") {
            br.outcome = schema::Outcome::NotApplicable;
        } else {
            return unexpected(std::string("outcome: unknown kind ") + std::string(ok));
        }

        if (const auto* nv = bv.find("next"); nv != nullptr) {
            auto nextIdx = parsePlan(*nv, doc);
            if (!nextIdx) return unexpected(nextIdx.error());
            br.next = *nextIdx;
        } else {
            br.next = schema::kNone;
        }
        localBranches.push_back(br);
    }

    p.first = static_cast<std::uint32_t>(doc.branches.size());
    p.count = static_cast<std::uint32_t>(localBranches.size());
    for (const auto& br : localBranches) doc.branches.push_back(br);
    doc.plans[at] = p;
    return at;
}

inline ::logos::sdk::Expected<std::uint32_t, std::string> parseNode(
    const ::logos::sdk::cbor::Value& v, RuntimeSchemaDoc& doc, std::vector<PendingRef>& refs)
{
    using namespace ::logos::sdk;
    if (!v.is(cbor::Kind::Map)) return unexpected(std::string("node: not a map"));
    const auto* kindV = v.find("node");
    if (!kindV || !kindV->is(cbor::Kind::Text)) return unexpected(std::string("node: missing kind"));

    const auto at = static_cast<std::uint32_t>(doc.nodes.size());
    doc.nodes.emplace_back();
    schema::Node out{};
    const auto k = kindV->text_view();

    if (k == "primitive") {
        out.kind = schema::NodeKind::Primitive;
        const auto* sc = v.find("scalar");
        if (!sc || !sc->is(cbor::Kind::Text)) return unexpected(std::string("primitive: missing scalar"));
        auto s = parseScalar(sc->text_view());
        if (!s) return unexpected(s.error());
        out.scalar = *s;
        if (const auto* sz = v.find("size"); sz && sz->is(cbor::Kind::Map)) {
            const auto* mn = sz->find("min");
            const auto* mx = sz->find("max");
            if (mn && mn->is(cbor::Kind::Uint) && mx && mx->is(cbor::Kind::Uint)) {
                out.sized = true;
                out.min = mn->arg();
                out.max = mx->arg();
            }
        }
    } else if (k == "literal") {
        out.kind = schema::NodeKind::Literal;
        const auto* lv = v.find("literal");
        if (!lv) return unexpected(std::string("literal node: missing literal"));
        auto lit = parseNodeLiteral(*lv, doc);
        if (!lit) return unexpected(lit.error());
        out.literal = *lit;
    } else if (k == "map") {
        out.kind = schema::NodeKind::Map;
        const auto* fv = v.find("fields");
        const auto* ov = v.find("order");
        if (!fv || !fv->is(cbor::Kind::Array)) return unexpected(std::string("map node: missing fields"));
        std::vector<schema::Field> localFields;
        localFields.reserve(fv->items().size());
        for (const auto& f : fv->items()) {
            if (!f.is(cbor::Kind::Map)) return unexpected(std::string("map field: not a map"));
            const auto* fn = f.find("name");
            const auto* fo = f.find("optional");
            const auto* fnode = f.find("node");
            if (!fn || !fn->is(cbor::Kind::Text) || !fo || !fo->is(cbor::Kind::Bool) || !fnode) {
                return unexpected(std::string("map field: invalid shape"));
            }
            auto childIdx = parseNode(*fnode, doc, refs);
            if (!childIdx) return unexpected(childIdx.error());
            localFields.push_back(schema::Field{doc.intern(fn->text_view()), fo->as_bool(), *childIdx});
        }
        out.first = static_cast<std::uint32_t>(doc.fields.size());
        out.count = static_cast<std::uint32_t>(localFields.size());
        for (const auto& f : localFields) doc.fields.push_back(f);

        out.order = static_cast<std::uint32_t>(doc.indices.size());
        if (ov && ov->is(cbor::Kind::Array) && ov->items().size() == localFields.size()) {
            for (const auto& idx : ov->items()) {
                if (!idx.is(cbor::Kind::Uint)) return unexpected(std::string("map order: not uint"));
                doc.indices.push_back(static_cast<std::uint32_t>(idx.arg()));
            }
        } else {
            for (std::uint32_t i = 0; i < out.count; ++i) doc.indices.push_back(i);
        }
    } else if (k == "list") {
        out.kind = schema::NodeKind::List;
        const auto* ev = v.find("element");
        if (!ev) return unexpected(std::string("list node: missing element"));
        auto elem = parseNode(*ev, doc, refs);
        if (!elem) return unexpected(elem.error());
        out.child = *elem;
    } else if (k == "tuple") {
        out.kind = schema::NodeKind::Tuple;
        const auto* iv = v.find("items");
        if (!iv || !iv->is(cbor::Kind::Array)) return unexpected(std::string("tuple node: missing items"));
        std::vector<std::uint32_t> localItems;
        localItems.reserve(iv->items().size());
        for (const auto& item : iv->items()) {
            auto idx = parseNode(item, doc, refs);
            if (!idx) return unexpected(idx.error());
            localItems.push_back(*idx);
        }
        out.first = static_cast<std::uint32_t>(doc.indices.size());
        out.count = static_cast<std::uint32_t>(localItems.size());
        for (std::uint32_t idx : localItems) doc.indices.push_back(idx);
    } else if (k == "choice") {
        out.kind = schema::NodeKind::Choice;
        const auto* av = v.find("arms");
        const auto* pv = v.find("plan");
        if (!av || !av->is(cbor::Kind::Array) || !pv) return unexpected(std::string("choice node: missing arms/plan"));
        std::vector<std::uint32_t> localArms;
        localArms.reserve(av->items().size());
        for (const auto& arm : av->items()) {
            auto idx = parseNode(arm, doc, refs);
            if (!idx) return unexpected(idx.error());
            localArms.push_back(*idx);
        }
        auto planIdx = parsePlan(*pv, doc);
        if (!planIdx) return unexpected(planIdx.error());
        out.first = static_cast<std::uint32_t>(doc.indices.size());
        out.count = static_cast<std::uint32_t>(localArms.size());
        for (std::uint32_t idx : localArms) doc.indices.push_back(idx);
        out.child = *planIdx;
    } else if (k == "local-reference") {
        out.kind = schema::NodeKind::LocalRef;
        const auto* tv = v.find("target");
        if (!tv || !tv->is(cbor::Kind::Text)) return unexpected(std::string("local-reference: missing target"));
        refs.push_back(PendingRef{at, false, false, 0, std::string(tv->text_view())});
    } else if (k == "imported-reference") {
        out.kind = schema::NodeKind::ImportedRef;
        const auto* dv = v.find("document");
        const auto* tv = v.find("target");
        if (!dv || !tv || !tv->is(cbor::Kind::Text)) {
            return unexpected(std::string("imported-reference: missing document/target"));
        }
        PendingRef r{at, true, false, 0, std::string(tv->text_view())};
        if (dv->is(cbor::Kind::Uint)) {
            r.docIdx = static_cast<std::uint32_t>(dv->arg());
        } else if (dv->is(cbor::Kind::Text) && dv->text_view() == "common") {
            r.common = true;
        } else {
            return unexpected(std::string("imported-reference: invalid document field"));
        }
        refs.push_back(std::move(r));
    } else {
        return unexpected(std::string("node: unknown kind ") + std::string(k));
    }

    doc.nodes[at] = out;
    return at;
}

}  // namespace detail

class ContractDescription {
public:
    ContractDescription() = default;
    ContractDescription(const ContractDescription&) = delete;
    ContractDescription& operator=(const ContractDescription&) = delete;

    std::string moduleName;
    std::string primaryNamespace;
    std::array<std::uint8_t, 32> primaryRoot{};
    std::vector<std::unique_ptr<RuntimeSchemaDoc>> docs;
    std::vector<MethodDesc> methods;
    std::vector<EventDesc> events;

    static ::logos::sdk::schema::At deref(::logos::sdk::schema::At at) noexcept
    {
        if (!at.doc || at.node == ::logos::sdk::schema::kNone) return {};
        for (int hops = 0; hops < 64; ++hops) {
            if (at.node >= at.doc->nodes.size()) return {};
            const auto& n = at.doc->nodes[at.node];
            if (n.kind == ::logos::sdk::schema::NodeKind::LocalRef
                || n.kind == ::logos::sdk::schema::NodeKind::ImportedRef) {
                at = ::logos::sdk::schema::resolve(*at.doc, n);
                if (!at.doc || at.node == ::logos::sdk::schema::kNone) return {};
            } else {
                return at;
            }
        }
        return {};
    }

    static ::logos::sdk::Expected<std::shared_ptr<ContractDescription>, std::string> parseLcnbd(
        std::span<const std::uint8_t> bytes)
    {
        using namespace ::logos::sdk;
        auto rootRes = cbor::decode(bytes);
        if (!rootRes) {
            return unexpected(std::string("lcnbd decode failed: ") + rootRes.error().what);
        }
        const cbor::Value& root = *rootRes;
        if (!root.is(cbor::Kind::Map)) {
            return unexpected(std::string("lcnbd: root is not a CBOR map"));
        }
        const auto* fmt = root.find("format");
        if (!fmt || !fmt->is(cbor::Kind::Text) || fmt->text_view() != "logos-binding-description") {
            return unexpected(std::string("lcnbd: format is not \"logos-binding-description\""));
        }
        const auto* ver = root.find("version");
        if (!ver || !ver->is(cbor::Kind::Uint) || ver->arg() != 1u) {
            return unexpected(std::string("lcnbd: unsupported format version (expected 1)"));
        }

        // [W0A-R1] When `context.common_root` is present, verify it matches the pinned common
        // schema document (`logos::sdk::gen::doc_logos::document.root`) fail-closed.
        if (const auto* ctxV = root.find("context"); ctxV != nullptr) {
            if (!ctxV->is(cbor::Kind::Map)) {
                return unexpected(std::string("lcnbd: context is not a CBOR map"));
            }
            if (const auto* cr = ctxV->find("common_root"); cr != nullptr) {
                const auto& expectedRoot = ::logos::sdk::gen::doc_logos::document.root;
                if (!cr->is(cbor::Kind::Bytes) || cr->data().size() != expectedRoot.size()
                    || !std::equal(cr->data().begin(), cr->data().end(), expectedRoot.begin())) {
                    return unexpected(std::string("lcnbd: context.common_root does not match pinned common schema"));
                }
            }
        }

        auto desc = std::make_shared<ContractDescription>();
        if (const auto* binding = root.find("binding"); binding && binding->is(cbor::Kind::Map)) {
            if (const auto* mod = binding->find("module"); mod && mod->is(cbor::Kind::Text)) {
                desc->moduleName.assign(mod->text_view());
            }
        }

        const auto* docsV = root.find("documents");
        if (!docsV || !docsV->is(cbor::Kind::Array)) {
            return unexpected(std::string("lcnbd: missing documents array"));
        }

        std::vector<std::vector<detail::PendingRef>> allRefs;
        allRefs.reserve(docsV->items().size());

        for (const auto& dv : docsV->items()) {
            if (!dv.is(cbor::Kind::Map)) return unexpected(std::string("lcnbd: document is not a map"));
            auto rdoc = std::make_unique<RuntimeSchemaDoc>();
            std::vector<detail::PendingRef> refs;

            if (const auto* ns = dv.find("namespace"); ns && ns->is(cbor::Kind::Text)) {
                rdoc->nameSpace.assign(ns->text_view());
            }
            if (const auto* role = dv.find("role"); role && role->is(cbor::Kind::Text)) {
                rdoc->role.assign(role->text_view());
            }
            if (const auto* place = dv.find("place"); place && place->is(cbor::Kind::Text)) {
                rdoc->place.assign(place->text_view());
            }
            if (const auto* mod = dv.find("module_name"); mod && mod->is(cbor::Kind::Text)) {
                rdoc->moduleName = std::string(mod->text_view());
            }
            if (const auto* rt = dv.find("root"); rt && rt->is(cbor::Kind::Bytes) && rt->data().size() == 32u) {
                std::copy(rt->data().begin(), rt->data().end(), rdoc->root.begin());
            }

            if (const auto* declsV = dv.find("declarations"); declsV && declsV->is(cbor::Kind::Array)) {
                for (const auto& declV : declsV->items()) {
                    if (!declV.is(cbor::Kind::Map)) continue;
                    const auto* kindV = declV.find("kind");
                    const auto* nameV = declV.find("name");
                    if (!kindV || !kindV->is(cbor::Kind::Text) || !nameV || !nameV->is(cbor::Kind::Text)) continue;
                    if (kindV->text_view() == "method") continue;
                    const auto* bodyV = declV.find("body");
                    if (!bodyV) return unexpected(std::string("lcnbd: body declaration missing body"));
                    auto bodyIdx = detail::parseNode(*bodyV, *rdoc, refs);
                    if (!bodyIdx) return unexpected(bodyIdx.error());
                    rdoc->decls.push_back(schema::Decl{rdoc->intern(nameV->text_view()), *bodyIdx});
                }
            }

            if (desc->primaryNamespace.empty() && rdoc->place == "primary") {
                desc->primaryNamespace = rdoc->nameSpace;
                desc->primaryRoot = rdoc->root;
                if (desc->moduleName.empty() && rdoc->moduleName.has_value()) {
                    desc->moduleName = *rdoc->moduleName;
                }
            }

            desc->docs.push_back(std::move(rdoc));
            allRefs.push_back(std::move(refs));
        }

        for (auto& d : desc->docs) d->bindSpans();

        for (std::size_t di = 0; di < desc->docs.size(); ++di) {
            auto& rdoc = *desc->docs[di];
            for (const auto& ref : allRefs[di]) {
                if (!ref.imported) {
                    const std::uint32_t targetIdx = schema::find_decl(rdoc.doc, ref.target);
                    if (targetIdx == schema::kNone || rdoc.doc.decls[targetIdx].body == schema::kNone) {
                        return unexpected("lcnbd: unresolved local-reference " + ref.target);
                    }
                    rdoc.nodes[ref.nodeIdx].child = targetIdx;
                } else {
                    const schema::Document* targetDoc = nullptr;
                    if (!ref.common) {
                        if (ref.docIdx >= desc->docs.size()) {
                            return unexpected(std::string("lcnbd: imported-reference document index out of range"));
                        }
                        targetDoc = &desc->docs[ref.docIdx]->doc;
                    } else {
                        // [W0A-R1] Resolve `"common"` imported references against the pinned
                        // `logos` common schema document (`logos::sdk::gen::doc_logos::document`).
                        targetDoc = &::logos::sdk::gen::doc_logos::document;
                    }
                    const std::uint32_t targetIdx = schema::find_decl(*targetDoc, ref.target);
                    if (targetIdx == schema::kNone || targetDoc->decls[targetIdx].body == schema::kNone) {
                        return unexpected(std::string(ref.common ? "lcnbd: unresolved common imported-reference "
                                                                 : "lcnbd: unresolved imported-reference ")
                            + ref.target);
                    }
                    std::uint32_t slot = schema::kNone;
                    for (std::uint32_t s = 0; s < rdoc.imports.size(); ++s) {
                        if (rdoc.imports[s] == targetDoc) {
                            slot = s;
                            break;
                        }
                    }
                    if (slot == schema::kNone) {
                        slot = static_cast<std::uint32_t>(rdoc.imports.size());
                        rdoc.imports.push_back(targetDoc);
                    }
                    rdoc.nodes[ref.nodeIdx].child = slot;
                    rdoc.nodes[ref.nodeIdx].target = targetIdx;
                }
            }
            rdoc.bindSpans();
        }

        if (const auto* surf = root.find("surface"); surf && surf->is(cbor::Kind::Map)) {
            if (const auto* ms = surf->find("methods"); ms && ms->is(cbor::Kind::Array)) {
                for (const auto& mv : ms->items()) {
                    if (!mv.is(cbor::Kind::Map)) continue;
                    MethodDesc m;
                    if (const auto* x = mv.find("bare"); x && x->is(cbor::Kind::Text)) m.bare.assign(x->text_view());
                    if (const auto* x = mv.find("name"); x && x->is(cbor::Kind::Text)) m.name.assign(x->text_view());
                    if (const auto* x = mv.find("namespace"); x && x->is(cbor::Kind::Text)) {
                        m.nameSpace.assign(x->text_view());
                    }
                    if (const auto* x = mv.find("request"); x && x->is(cbor::Kind::Text)) {
                        m.requestDecl.assign(x->text_view());
                    }
                    if (const auto* x = mv.find("response"); x && x->is(cbor::Kind::Text)) {
                        m.responseDecl.assign(x->text_view());
                    }
                    if (const auto* x = mv.find("doc"); x && x->is(cbor::Kind::Uint)) {
                        m.docIndex = static_cast<std::uint32_t>(x->arg());
                    }
                    if (const auto* x = mv.find("sensitive_request"); x && x->is(cbor::Kind::Bool)) {
                        m.sensitiveRequest = x->as_bool();
                    }
                    if (const auto* x = mv.find("sensitive_response"); x && x->is(cbor::Kind::Bool)) {
                        m.sensitiveResponse = x->as_bool();
                    }
                    m.localName = std::string(detail::stripNamespace(m.name.empty() ? m.bare : m.name));
                    m.camelName = toCamelCase(m.localName);
                    if (m.docIndex < desc->docs.size()) {
                        const auto& d = desc->docs[m.docIndex]->doc;
                        m.requestSchema = schema::declaration(d, m.requestDecl);
                        m.responseSchema = schema::declaration(d, m.responseDecl);
                    }
                    desc->methods.push_back(std::move(m));
                }
            }
            if (const auto* es = surf->find("events"); es && es->is(cbor::Kind::Array)) {
                for (const auto& ev : es->items()) {
                    if (!ev.is(cbor::Kind::Map)) continue;
                    EventDesc e;
                    if (const auto* x = ev.find("id"); x && x->is(cbor::Kind::Text)) e.id.assign(x->text_view());
                    if (const auto* x = ev.find("namespace"); x && x->is(cbor::Kind::Text)) {
                        e.nameSpace.assign(x->text_view());
                    }
                    if (const auto* x = ev.find("doc"); x && x->is(cbor::Kind::Uint)) {
                        e.docIndex = static_cast<std::uint32_t>(x->arg());
                    }
                    e.localName = std::string(detail::stripNamespace(e.id));
                    std::string_view sig = e.localName;
                    constexpr std::string_view kSuffix = "_event";
                    if (sig.size() > kSuffix.size() && sig.substr(sig.size() - kSuffix.size()) == kSuffix) {
                        sig = sig.substr(0, sig.size() - kSuffix.size());
                    }
                    e.signalSnake = std::string(sig);
                    e.signalCamel = toCamelCase(sig);
                    if (e.docIndex < desc->docs.size()) {
                        e.payloadSchema = schema::declaration(desc->docs[e.docIndex]->doc, e.id);
                    }
                    desc->events.push_back(std::move(e));
                }
            }
        }

        return desc;
    }
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

}  // namespace lcn::qt_host::view
