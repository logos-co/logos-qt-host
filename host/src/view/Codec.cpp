#include "Codec.hpp"

#include <QJSValueIterator>

#include <charconv>
#include <cmath>
#include <limits>

namespace lcn::qt_host::view {

using ::logos::sdk::unexpected;
using Result = ::logos::sdk::Expected<cbor::Value, Refusal>;

namespace {

std::string joinPath(const std::string& where, const std::string& key)
{
    return where.empty() ? key : where + "." + key;
}

std::string indexPath(const std::string& where, std::size_t i) { return where + "[" + std::to_string(i) + "]"; }

Result refuse(const std::string& where, std::string why) { return unexpected(Refusal{where, std::move(why)}); }

const char* scalarName(schema::Scalar s)
{
    switch (s) {
    case schema::Scalar::Bool:
        return "bool";
    case schema::Scalar::Uint8:
        return "uint8";
    case schema::Scalar::Uint16:
        return "uint16";
    case schema::Scalar::Uint32:
        return "uint32";
    case schema::Scalar::Uint64:
        return "uint64";
    case schema::Scalar::Int8:
        return "int8";
    case schema::Scalar::Int16:
        return "int16";
    case schema::Scalar::Int32:
        return "int32";
    case schema::Scalar::Int64:
        return "int64";
    case schema::Scalar::Tstr:
        return "tstr";
    case schema::Scalar::Bstr:
        return "bstr";
    }
    return "?";
}

bool narrowRange(schema::Scalar s, double& lo, double& hi)
{
    switch (s) {
    case schema::Scalar::Uint8:
        lo = 0;
        hi = 255;
        return true;
    case schema::Scalar::Uint16:
        lo = 0;
        hi = 65535;
        return true;
    case schema::Scalar::Uint32:
        lo = 0;
        hi = 4294967295.0;
        return true;
    case schema::Scalar::Int8:
        lo = -128;
        hi = 127;
        return true;
    case schema::Scalar::Int16:
        lo = -32768;
        hi = 32767;
        return true;
    case schema::Scalar::Int32:
        lo = -2147483648.0;
        hi = 2147483647.0;
        return true;
    default:
        return false;
    }
}

cbor::Value makeInteger(std::int64_t v)
{
    if (v >= 0) return cbor::Value::uint(static_cast<std::uint64_t>(v));
    return cbor::Value::nint(static_cast<std::uint64_t>(-(v + 1)));
}

std::string sizeWhy(const schema::Node& n, std::size_t len, const char* unit)
{
    if (n.sized && len < n.min) return "is shorter than " + std::to_string(n.min) + " " + unit;
    if (n.sized && len > n.max) return "is longer than " + std::to_string(n.max) + " " + unit;
    return {};
}

Result encodeAt(schema::At at, const QJSValue& v, const std::string& where, const EncodeOptions* top);

Result encodePrimitive(const schema::Node& n, const QJSValue& v, const std::string& where)
{
    switch (n.scalar) {
    case schema::Scalar::Bool:
        if (!v.isBool()) return refuse(where, "is a bool");
        return cbor::Value::boolean(v.toBool());
    case schema::Scalar::Uint64:
    case schema::Scalar::Int64: {
        if (v.isNumber()) {
            return refuse(where, std::string("is a ") + scalarName(n.scalar) + ", given as decimal text, not a number");
        }
        if (!v.isString()) return refuse(where, std::string("is a ") + scalarName(n.scalar) + " as decimal text");
        const std::string t = v.toString().toStdString();
        if (n.scalar == schema::Scalar::Uint64) {
            std::uint64_t u = 0;
            if (!Codec::parseUint64(t, u)) return refuse(where, "is not canonical decimal text of a uint64");
            return cbor::Value::uint(u);
        }
        std::int64_t s = 0;
        if (!Codec::parseInt64(t, s)) return refuse(where, "is not canonical decimal text of an int64");
        return makeInteger(s);
    }
    case schema::Scalar::Tstr: {
        if (!v.isString()) return refuse(where, "is text");
        const QByteArray u = v.toString().toUtf8();
        if (auto why = sizeWhy(n, static_cast<std::size_t>(u.size()), "bytes"); !why.empty()) return refuse(where, why);
        return cbor::Value::text(std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
    }
    case schema::Scalar::Bstr: {
        if (!v.isString()) return refuse(where, "is bytes, as lowercase hex text");
        std::vector<std::uint8_t> bytes;
        if (!Codec::parseHex(v.toString().toStdString(), bytes)) {
            return refuse(where, "is not lowercase hex of even length");
        }
        if (auto why = sizeWhy(n, bytes.size(), "bytes"); !why.empty()) return refuse(where, why);
        return cbor::Value::bytes(std::move(bytes));
    }
    default: {
        double lo = 0;
        double hi = 0;
        narrowRange(n.scalar, lo, hi);
        if (!v.isNumber()) return refuse(where, std::string("is a number (") + scalarName(n.scalar) + ")");
        const double d = v.toNumber();
        if (!std::isfinite(d) || std::trunc(d) != d) return refuse(where, "is not an integer");
        if (d < lo || d > hi) return refuse(where, std::string("is out of range for ") + scalarName(n.scalar));
        return makeInteger(static_cast<std::int64_t>(d));
    }
    }
}

Result encodeLiteral(const schema::Node& n, const QJSValue& v, const std::string& where)
{
    const schema::Lit& l = n.literal;
    switch (l.kind) {
    case cbor::Kind::Text:
        if (v.isString() && v.toString().toStdString() == l.text) return cbor::Value::text(l.text);
        break;
    case cbor::Kind::Bool:
        if (v.isBool() && v.toBool() == (l.arg != 0u)) return cbor::Value::boolean(l.arg != 0u);
        break;
    case cbor::Kind::Uint:
        if (v.isNumber() && v.toNumber() == static_cast<double>(l.arg)) return cbor::Value::uint(l.arg);
        break;
    case cbor::Kind::Nint:
        if (v.isNumber() && v.toNumber() == -1.0 - static_cast<double>(l.arg)) return cbor::Value::nint(l.arg);
        break;
    default:
        break;
    }
    return refuse(where, "is not the declared value");
}

Result encodeMap(
    schema::At at, const schema::Node& n, const QJSValue& v, const std::string& where, const EncodeOptions* top)
{
    if (!v.isObject() || v.isArray() || v.isCallable() || v.isQObject()) return refuse(where, "is an object");
    std::vector<cbor::Entry> entries;
    std::vector<bool> present(n.count, false);
    QJSValueIterator it(v);
    while (it.hasNext()) {
        it.next();
        const std::string key = it.name().toStdString();
        const QJSValue item = it.value();
        std::uint32_t found = schema::kNone;
        for (std::uint32_t i = 0; i < n.count; ++i) {
            if (camelName(at.doc->fields[n.first + i].name) == key) {
                found = i;
                break;
            }
        }
        if (found == schema::kNone) return refuse(joinPath(where, key), "is not a key this map declares");
        const schema::Field& f = at.doc->fields[n.first + found];
        if (top && top->hostKeys.count(std::string(f.name)) != 0u)
            return refuse(joinPath(where, key), top->hostKeysWhy);
        if (item.isUndefined()) continue;
        if (item.isNull()) return refuse(joinPath(where, key), "is null; leave an optional field out");
        auto enc = encodeAt({at.doc, f.node}, item, joinPath(where, key), nullptr);
        if (!enc) return enc;
        present[found] = true;
        entries.push_back(cbor::Entry{cbor::Value::text(f.name), std::move(*enc)});
    }
    for (std::uint32_t i = 0; i < n.count; ++i) {
        const schema::Field& f = at.doc->fields[n.first + i];
        if (present[i] || f.optional) continue;
        if (top
            && (top->addedLater.count(std::string(f.name)) != 0u || top->hostKeys.count(std::string(f.name)) != 0u)) {
            continue;
        }
        return refuse(joinPath(where, camelName(f.name)), "is missing");
    }
    return cbor::Value::map(std::move(entries));
}

Result encodeAt(schema::At at, const QJSValue& v, const std::string& where, const EncodeOptions* top)
{
    at = deref(at);
    const schema::Node* n = nodeOf(at);
    if (!n) return refuse(where, "has no declared type");
    if (v.isNull()) return refuse(where, "is null");
    if (v.isUndefined()) return refuse(where, "is missing");
    switch (n->kind) {
    case schema::NodeKind::Primitive:
        return encodePrimitive(*n, v, where);
    case schema::NodeKind::Literal:
        return encodeLiteral(*n, v, where);
    case schema::NodeKind::Map:
        return encodeMap(at, *n, v, where, top);
    case schema::NodeKind::List: {
        if (!v.isArray()) return refuse(where, "is an array");
        const auto len = static_cast<std::size_t>(v.property(QStringLiteral("length")).toUInt());
        std::vector<cbor::Value> items;
        items.reserve(len);
        for (std::size_t i = 0; i < len; ++i) {
            auto e = encodeAt({at.doc, n->child}, v.property(static_cast<quint32>(i)), indexPath(where, i), nullptr);
            if (!e) return e;
            items.push_back(std::move(*e));
        }
        return cbor::Value::array(std::move(items));
    }
    case schema::NodeKind::Tuple: {
        if (!v.isArray()) return refuse(where, "is an array");
        const auto len = static_cast<std::size_t>(v.property(QStringLiteral("length")).toUInt());
        if (len != n->count) return refuse(where, "has " + std::to_string(n->count) + " items");
        std::vector<cbor::Value> items;
        for (std::size_t i = 0; i < len; ++i) {
            auto e = encodeAt({at.doc, at.doc->indices[n->first + i]}, v.property(static_cast<quint32>(i)),
                indexPath(where, i), nullptr);
            if (!e) return e;
            items.push_back(std::move(*e));
        }
        return cbor::Value::array(std::move(items));
    }
    case schema::NodeKind::Choice: {
        if (auto lits = textLiterals(at)) {
            if (v.isString()) {
                const std::string t = v.toString().toStdString();
                for (const auto& l : *lits) {
                    if (l == t) return cbor::Value::text(t);
                }
            }
            return refuse(where, "is not one of its declared values");
        }
        std::optional<Refusal> onlyMapRefusal;
        int maps = 0;
        for (std::uint32_t i = 0; i < n->count; ++i) {
            const schema::At arm{at.doc, at.doc->indices[n->first + i]};
            auto e = encodeAt(arm, v, where, top);
            if (e) {
                std::vector<cbor::Value> path;
                if (schema::validate(arm, *e, path)) return e;
                continue;
            }
            if (isKind(deref(arm), schema::NodeKind::Map)) {
                ++maps;
                onlyMapRefusal = e.error();
            }
        }
        if (maps == 1 && onlyMapRefusal.has_value()) return unexpected(*onlyMapRefusal);
        return refuse(where, "matches none of its declared forms");
    }
    default:
        return refuse(where, "has a type the surface cannot take");
    }
}

QJSValue decodeGeneric(QJSEngine& e, const cbor::Value& v)
{
    switch (v.kind()) {
    case cbor::Kind::Uint:
        if (v.arg() <= (std::uint64_t{1} << 53)) return QJSValue(static_cast<double>(v.arg()));
        return QJSValue(QString::number(v.arg()));
    case cbor::Kind::Nint:
        if (v.arg() < (std::uint64_t{1} << 53)) return QJSValue(-1.0 - static_cast<double>(v.arg()));
        return QJSValue(QString::fromStdString(std::to_string(-1 - static_cast<std::int64_t>(v.arg()))));
    case cbor::Kind::Bytes:
        return QJSValue(QString::fromStdString(Codec::toHex(v.data())));
    case cbor::Kind::Text:
        return QJSValue(QString::fromUtf8(v.text_view().data(), static_cast<qsizetype>(v.text_view().size())));
    case cbor::Kind::Bool:
        return QJSValue(v.as_bool());
    case cbor::Kind::Array: {
        QJSValue a = e.newArray(static_cast<uint>(v.items().size()));
        for (std::size_t i = 0; i < v.items().size(); ++i) {
            a.setProperty(static_cast<quint32>(i), decodeGeneric(e, v.items()[i]));
        }
        return a;
    }
    case cbor::Kind::Map: {
        QJSValue o = e.newObject();
        for (const auto& en : v.entries()) {
            if (en.key.is(cbor::Kind::Text)) {
                o.setProperty(QString::fromStdString(camelName(en.key.text_view())), decodeGeneric(e, en.value));
            }
        }
        return o;
    }
    }
    return QJSValue();
}

QJSValue decodeAt(QJSEngine& e, schema::At at, const cbor::Value& v)
{
    at = deref(at);
    const schema::Node* n = nodeOf(at);
    if (!n) return decodeGeneric(e, v);
    switch (n->kind) {
    case schema::NodeKind::Primitive:
        switch (n->scalar) {
        case schema::Scalar::Uint64:
            if (v.is(cbor::Kind::Uint)) return QJSValue(QString::number(v.arg()));
            break;
        case schema::Scalar::Int64:
            if (v.is(cbor::Kind::Uint)) return QJSValue(QString::number(v.arg()));
            if (v.is(cbor::Kind::Nint)) {
                return QJSValue(QString::fromStdString(std::to_string(-1 - static_cast<std::int64_t>(v.arg()))));
            }
            break;
        default:
            break;
        }
        return decodeGeneric(e, v);
    case schema::NodeKind::Literal:
        return decodeGeneric(e, v);
    case schema::NodeKind::Map: {
        QJSValue o = e.newObject();
        if (!v.is(cbor::Kind::Map)) return decodeGeneric(e, v);
        for (const auto& en : v.entries()) {
            if (!en.key.is(cbor::Kind::Text)) continue;
            const schema::Field* f = mapField(at, en.key.text_view());
            if (!f) continue;
            o.setProperty(QString::fromStdString(camelName(f->name)), decodeAt(e, {at.doc, f->node}, en.value));
        }
        return o;
    }
    case schema::NodeKind::List: {
        if (!v.is(cbor::Kind::Array)) return decodeGeneric(e, v);
        QJSValue a = e.newArray(static_cast<uint>(v.items().size()));
        for (std::size_t i = 0; i < v.items().size(); ++i) {
            a.setProperty(static_cast<quint32>(i), decodeAt(e, {at.doc, n->child}, v.items()[i]));
        }
        return a;
    }
    case schema::NodeKind::Tuple: {
        if (!v.is(cbor::Kind::Array)) return decodeGeneric(e, v);
        QJSValue a = e.newArray(static_cast<uint>(v.items().size()));
        for (std::size_t i = 0; i < v.items().size(); ++i) {
            const schema::At item = i < n->count ? schema::At{at.doc, at.doc->indices[n->first + i]} : schema::At{};
            a.setProperty(static_cast<quint32>(i), decodeAt(e, item, v.items()[i]));
        }
        return a;
    }
    case schema::NodeKind::Choice: {
        std::uint32_t arm = schema::kNone;
        if (n->child != schema::kNone) arm = schema::select(*at.doc, n->child, v);
        if (arm != schema::kNone && arm < n->count) return decodeAt(e, {at.doc, at.doc->indices[n->first + arm]}, v);
        for (std::uint32_t i = 0; i < n->count; ++i) {
            const schema::At a{at.doc, at.doc->indices[n->first + i]};
            std::vector<cbor::Value> path;
            if (schema::validate(a, v, path, true)) return decodeAt(e, a, v);
        }
        return decodeGeneric(e, v);
    }
    default:
        return decodeGeneric(e, v);
    }
}

}  // namespace

::logos::sdk::Expected<cbor::Value, Refusal> Codec::encode(
    schema::At at, const QJSValue& value, const EncodeOptions& options)
{
    auto r = encodeAt(at, value, std::string(), &options);
    if (!r) return r;
    if (options.addedLater.empty() && options.hostKeys.empty()) {
        std::vector<cbor::Value> path;
        if (!schema::validate(at, *r, path)) {
            std::string where;
            for (const auto& seg : path) {
                if (seg.is(cbor::Kind::Text))
                    where = joinPath(where, camelName(seg.text_view()));
                else
                    where = indexPath(where, static_cast<std::size_t>(seg.arg()));
            }
            r->wipe_tree();
            return unexpected(Refusal{where, "does not match its declared type"});
        }
    }
    return r;
}

QJSValue Codec::decode(QJSEngine& engine, schema::At at, const cbor::Value& value)
{
    return decodeAt(engine, at, value);
}

bool Codec::parseUint64(std::string_view t, std::uint64_t& out)
{
    if (t.empty() || t.size() > 20u) return false;
    if (t.size() > 1u && t[0] == '0') return false;
    for (char c : t) {
        if (c < '0' || c > '9') return false;
    }
    const auto r = std::from_chars(t.data(), t.data() + t.size(), out);
    return r.ec == std::errc() && r.ptr == t.data() + t.size();
}

bool Codec::parseInt64(std::string_view t, std::int64_t& out)
{
    if (t.empty()) return false;
    const bool neg = t[0] == '-';
    const std::string_view digits = neg ? t.substr(1u) : t;
    if (digits.empty() || digits.size() > 19u) return false;
    if (digits[0] == '0' && (digits.size() > 1u || neg)) return false;
    for (char c : digits) {
        if (c < '0' || c > '9') return false;
    }
    const auto r = std::from_chars(t.data(), t.data() + t.size(), out);
    return r.ec == std::errc() && r.ptr == t.data() + t.size();
}

bool Codec::parseHex(std::string_view t, std::vector<std::uint8_t>& out)
{
    if (t.size() % 2u != 0u) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    out.clear();
    out.reserve(t.size() / 2u);
    for (std::size_t i = 0; i < t.size(); i += 2u) {
        const int hi = nib(t[i]);
        const int lo = nib(t[i + 1u]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
    }
    return true;
}

std::string Codec::toHex(std::span<const std::uint8_t> bytes)
{
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (auto b : bytes) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 15u]);
    }
    return out;
}

namespace errors {

QJSValue make(
    QJSEngine& engine, const QString& kind, const QString& code, const QString& message, const QJSValue& detail)
{
    QJSValue o = engine.newObject();
    o.setProperty(QStringLiteral("kind"), kind);
    o.setProperty(QStringLiteral("code"), code);
    if (!message.isEmpty()) o.setProperty(QStringLiteral("message"), message);
    if (!detail.isUndefined()) o.setProperty(QStringLiteral("detail"), detail);
    return o;
}

}  // namespace errors

Answer mapAnswer(
    QJSEngine& engine, const MethodDesc& method, const FailureArm& failure, const cbor::Value& answer, bool shown)
{
    const bool marked = method.sensitiveResponse;
    if (method.responseSchema.doc) {
        std::vector<cbor::Value> path;
        if (!schema::validate(method.responseSchema, answer, path, marked)) {
            const QString code = QStringLiteral("SCHEMA_MISMATCH");
            return {false,
                errors::make(engine, QString::fromLatin1(errors::kRuntime), code,
                    marked ? QString()
                           : QStringLiteral("the answer does not match %1")
                                 .arg(QString::fromStdString(method.responseDecl))),
                code};
        }
    }
    bool isFailure = false;
    if (failure.present) {
        const schema::At r = deref(method.responseSchema);
        const schema::Node* n = nodeOf(r);
        if (n && n->kind == schema::NodeKind::Choice) {
            std::uint32_t arm = schema::kNone;
            if (n->child != schema::kNone) arm = schema::select(*r.doc, n->child, answer);
            if (arm == schema::kNone) {
                for (std::uint32_t i = 0; i < n->count; ++i) {
                    std::vector<cbor::Value> path;
                    if (schema::validate({r.doc, r.doc->indices[n->first + i]}, answer, path, marked)) {
                        arm = i;
                        break;
                    }
                }
            }
            isFailure = (arm == failure.arm);
        } else {
            isFailure = true;
        }
    }
    if (isFailure) {
        const QString sensitive = QStringLiteral("SENSITIVE_FAILURE");
        if (marked) return {false, errors::make(engine, QString::fromLatin1(errors::kDomain), sensitive), sensitive};
        const cbor::Value* f = answer.find("failure");
        QString code;
        QString message;
        if (f) {
            if (const cbor::Value* c = f->find("code"); c && c->is(cbor::Kind::Text)) {
                code = QString::fromUtf8(c->text_view().data(), static_cast<qsizetype>(c->text_view().size()));
            }
            if (failure.hasMessage) {
                if (const cbor::Value* m = f->find("message"); m && m->is(cbor::Kind::Text)) {
                    message = QString::fromUtf8(m->text_view().data(), static_cast<qsizetype>(m->text_view().size()));
                }
            }
        }
        const QJSValue detail = f ? Codec::decode(engine, failure.type, *f) : QJSValue();
        return {false, errors::make(engine, QString::fromLatin1(errors::kDomain), code, message, detail), code};
    }
    if (marked && !shown) return {true, QJSValue(QJSValue::UndefinedValue), {}};
    return {true, Codec::decode(engine, method.responseSchema, answer), {}};
}

}  // namespace lcn::qt_host::view
