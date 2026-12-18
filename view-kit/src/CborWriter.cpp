#include <lcn/view_kit/CborWriter.hpp>

#include "QtViewConfigRoots.hpp"

#include <algorithm>
#include <cstdio>

namespace lcn::view_kit {
namespace {

void appendHead(Bytes& out, std::uint8_t major, std::uint64_t arg)
{
    const auto m = static_cast<std::uint8_t>(major << 5);
    if (arg < 24u) {
        out.push_back(static_cast<std::uint8_t>(m | arg));
    } else if (arg <= 0xFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 24u));
        out.push_back(static_cast<std::uint8_t>(arg));
    } else if (arg <= 0xFFFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 25u));
        out.push_back(static_cast<std::uint8_t>(arg >> 8));
        out.push_back(static_cast<std::uint8_t>(arg & 0xFFu));
    } else if (arg <= 0xFFFFFFFFull) {
        out.push_back(static_cast<std::uint8_t>(m | 26u));
        out.push_back(static_cast<std::uint8_t>((arg >> 24) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((arg >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((arg >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(arg & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(m | 27u));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<std::uint8_t>((arg >> shift) & 0xFFu));
        }
    }
}

bool encodeFiveKeyConfigCommitment(Bytes& out, std::string& err)
{
    std::vector<std::pair<Bytes, Bytes>> entries;
    entries.emplace_back(cborTstr("commitment_model"), cborTstr(lcn::qt_host::kQtViewConfigCommitmentModel));
    entries.emplace_back(cborTstr("hash_profile"), cborTstr(lcn::qt_host::kQtViewConfigHashProfile));
    entries.emplace_back(cborTstr("hash_suite"), cborTstr(lcn::qt_host::kQtViewConfigHashSuite));
    entries.emplace_back(cborTstr("schema_root"),
        cborBstr(lcn::qt_host::kQtViewConfigSchemaRoot.data(), lcn::qt_host::kQtViewConfigSchemaRoot.size()));
    entries.emplace_back(cborTstr("schema_subtree_root"),
        cborBstr(lcn::qt_host::kQtViewConfigSubtreeRoot.data(), lcn::qt_host::kQtViewConfigSubtreeRoot.size()));
    return cborMap(std::move(entries), out, err);
}

class TreeReader {
public:
    TreeReader(const std::uint8_t* data, std::size_t len) : data_(data), len_(len) {}

    bool eof() const { return pos_ == len_; }

    bool readNode(CborNode& out, int depth, std::string& err)
    {
        if (depth > 32) {
            err = "CBOR nesting depth limit exceeded";
            return false;
        }
        std::uint8_t major = 0;
        std::uint64_t arg = 0;
        if (!readHead(major, arg, err)) return false;

        switch (major) {
        case 0u:
            out.kind = CborNode::Kind::Uint;
            out.uval = arg;
            return true;
        case 1u:
            out.kind = CborNode::Kind::Nint;
            out.uval = arg;
            return true;
        case 2u:
            if (arg > len_ - pos_) {
                err = "truncated CBOR bstr";
                return false;
            }
            out.kind = CborNode::Kind::Bstr;
            out.bytes.assign(data_ + pos_, data_ + pos_ + static_cast<std::size_t>(arg));
            pos_ += static_cast<std::size_t>(arg);
            return true;
        case 3u:
            if (arg > len_ - pos_) {
                err = "truncated CBOR tstr";
                return false;
            }
            out.kind = CborNode::Kind::Tstr;
            out.text.assign(reinterpret_cast<const char*>(data_ + pos_), static_cast<std::size_t>(arg));
            pos_ += static_cast<std::size_t>(arg);
            if (!lcn::qt_host::isValidUtf8(out.text)) {
                err = "invalid UTF-8 in CBOR tstr";
                return false;
            }
            return true;
        case 4u:
            if (arg > 65536u) {
                err = "CBOR array too large";
                return false;
            }
            out.kind = CborNode::Kind::Array;
            out.array.clear();
            out.array.reserve(static_cast<std::size_t>(arg));
            for (std::uint64_t i = 0; i < arg; ++i) {
                CborNode item;
                if (!readNode(item, depth + 1, err)) return false;
                out.array.push_back(std::move(item));
            }
            return true;
        case 5u: {
            if (arg > 65536u) {
                err = "CBOR map too large";
                return false;
            }
            out.kind = CborNode::Kind::Map;
            out.map.clear();
            out.map.reserve(static_cast<std::size_t>(arg));
            bool hasPrev = false;
            std::size_t prevB = 0;
            std::size_t prevE = 0;
            for (std::uint64_t i = 0; i < arg; ++i) {
                const std::size_t kb = pos_;
                CborNode k;
                if (!readNode(k, depth + 1, err)) return false;
                const std::size_t ke = pos_;
                if (hasPrev && !lcn::qt_host::wireKeyStrictlyLess(data_ + prevB, prevE - prevB, data_ + kb, ke - kb)) {
                    err = "CBOR map keys out of deterministic order";
                    return false;
                }
                hasPrev = true;
                prevB = kb;
                prevE = ke;
                CborNode v;
                if (!readNode(v, depth + 1, err)) return false;
                out.map.emplace_back(std::move(k), std::move(v));
            }
            return true;
        }
        case 7u:
            if (arg == 20u || arg == 21u) {
                out.kind = CborNode::Kind::Bool;
                out.bval = (arg == 21u);
                return true;
            }
            if (arg == 22u) {
                out.kind = CborNode::Kind::Null;
                return true;
            }
            err = "unsupported CBOR simple/float value";
            return false;
        default:
            err = "unsupported CBOR major type";
            return false;
        }
    }

private:
    bool readHead(std::uint8_t& major, std::uint64_t& arg, std::string& err)
    {
        if (pos_ >= len_) {
            err = "unexpected end of CBOR";
            return false;
        }
        const std::uint8_t ib = data_[pos_++];
        major = static_cast<std::uint8_t>(ib >> 5);
        const std::uint8_t ai = static_cast<std::uint8_t>(ib & 0x1Fu);
        if (ai < 24u) {
            arg = ai;
            return true;
        }
        if (ai == 24u) {
            if (len_ - pos_ < 1u) {
                err = "truncated 1-byte CBOR arg";
                return false;
            }
            const std::uint64_t v = data_[pos_++];
            if (v < 24u) {
                err = "non-minimal 1-byte CBOR arg";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 25u) {
            if (len_ - pos_ < 2u) {
                err = "truncated 2-byte CBOR arg";
                return false;
            }
            const std::uint64_t v = (static_cast<std::uint64_t>(data_[pos_]) << 8) | data_[pos_ + 1u];
            pos_ += 2u;
            if (v <= 0xFFu) {
                err = "non-minimal 2-byte CBOR arg";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 26u) {
            if (len_ - pos_ < 4u) {
                err = "truncated 4-byte CBOR arg";
                return false;
            }
            const std::uint64_t v = (static_cast<std::uint64_t>(data_[pos_]) << 24)
                | (static_cast<std::uint64_t>(data_[pos_ + 1u]) << 16)
                | (static_cast<std::uint64_t>(data_[pos_ + 2u]) << 8) | data_[pos_ + 3u];
            pos_ += 4u;
            if (v <= 0xFFFFu) {
                err = "non-minimal 4-byte CBOR arg";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 27u) {
            if (len_ - pos_ < 8u) {
                err = "truncated 8-byte CBOR arg";
                return false;
            }
            std::uint64_t v = 0;
            for (int i = 0; i < 8; ++i) v = (v << 8) | data_[pos_ + static_cast<std::size_t>(i)];
            pos_ += 8u;
            if (v <= 0xFFFFFFFFull) {
                err = "non-minimal 8-byte CBOR arg";
                return false;
            }
            arg = v;
            return true;
        }
        err = "indefinite or reserved CBOR additional info";
        return false;
    }

    const std::uint8_t* data_;
    std::size_t len_;
    std::size_t pos_ = 0;
};

}  // namespace

Bytes cborUint(std::uint64_t v)
{
    Bytes out;
    appendHead(out, 0u, v);
    return out;
}

Bytes cborBool(bool v) { return Bytes{static_cast<std::uint8_t>(v ? 0xF5u : 0xF4u)}; }

Bytes cborBstr(const std::uint8_t* data, std::size_t len)
{
    Bytes out;
    out.reserve(9u + len);
    appendHead(out, 2u, len);
    if (len > 0u) out.insert(out.end(), data, data + len);
    return out;
}

Bytes cborBstr(const Bytes& data) { return cborBstr(data.data(), data.size()); }

Bytes cborTstr(std::string_view s)
{
    Bytes out;
    out.reserve(9u + s.size());
    appendHead(out, 3u, s.size());
    for (char c : s) out.push_back(static_cast<std::uint8_t>(c));
    return out;
}

Bytes cborArray(const std::vector<Bytes>& items)
{
    Bytes out;
    appendHead(out, 4u, items.size());
    for (const Bytes& item : items) out.insert(out.end(), item.begin(), item.end());
    return out;
}

bool cborMap(std::vector<std::pair<Bytes, Bytes>> entries, Bytes& out, std::string& err)
{
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return lcn::qt_host::wireKeyStrictlyLess(a.first.data(), a.first.size(), b.first.data(), b.first.size());
    });
    for (std::size_t i = 1u; i < entries.size(); ++i) {
        if (!lcn::qt_host::wireKeyStrictlyLess(entries[i - 1u].first.data(), entries[i - 1u].first.size(),
                entries[i].first.data(), entries[i].first.size())) {
            err = "duplicate CBOR map key";
            return false;
        }
    }
    out.clear();
    appendHead(out, 5u, entries.size());
    for (const auto& [k, v] : entries) {
        out.insert(out.end(), k.begin(), k.end());
        out.insert(out.end(), v.begin(), v.end());
    }
    return true;
}

bool encodeViewMetadata(const lcn::qt_host::ViewMetadata& meta, Bytes& out, std::string& err)
{
    if (meta.format != 1u) {
        err = "view.cbor format must be 1";
        return false;
    }
    std::string relErr;
    if (!lcn::qt_host::validateRelativePath(meta.entry, &relErr)) {
        err = "invalid entry path: " + relErr;
        return false;
    }
    if (meta.entry.size() < 5u || meta.entry.compare(meta.entry.size() - 4u, 4u, ".qml") != 0) {
        err = "entry must end with .qml";
        return false;
    }
    std::string titleErr;
    if (!lcn::qt_host::validateOneLineTitle(meta.title, &titleErr)) {
        err = "invalid title: " + titleErr;
        return false;
    }
    if (meta.icon.has_value()) {
        if (!lcn::qt_host::validateRelativePath(*meta.icon, &relErr)) {
            err = "invalid icon path: " + relErr;
            return false;
        }
    }
    if (meta.stubFormat == 0u) {
        err = "stub_format must be >= 1";
        return false;
    }

    std::vector<std::pair<Bytes, Bytes>> entries;
    entries.emplace_back(cborTstr("format"), cborUint(meta.format));
    entries.emplace_back(cborTstr("entry"), cborTstr(meta.entry));
    entries.emplace_back(cborTstr("title"), cborTstr(meta.title));
    if (meta.icon.has_value()) {
        entries.emplace_back(cborTstr("icon"), cborTstr(*meta.icon));
    }
    entries.emplace_back(cborTstr("stub_format"), cborUint(meta.stubFormat));

    if (!cborMap(std::move(entries), out, err)) return false;
    if (out.size() > lcn::qt_host::kMaxViewCborBytes) {
        err = "encoded view.cbor exceeds 4096 bytes";
        return false;
    }
    const auto check = lcn::qt_host::decodeViewMetadata(out.data(), out.size());
    if (!check.ok()) {
        err = "encoded view.cbor failed round-trip check: " + check.error;
        return false;
    }
    return true;
}

bool encodeViewConfigDeclaration(std::string_view schemaDocument, Bytes& out, std::string& err)
{
    if (schemaDocument.empty() || !lcn::qt_host::isValidUtf8(schemaDocument)) {
        err = "schema document must be non-empty valid UTF-8";
        return false;
    }
    Bytes commitment;
    if (!encodeFiveKeyConfigCommitment(commitment, err)) return false;

    std::vector<std::pair<Bytes, Bytes>> schemaEntries;
    schemaEntries.emplace_back(cborTstr("document"), cborTstr(schemaDocument));
    schemaEntries.emplace_back(cborTstr("root"), cborTstr(lcn::qt_host::kQtViewConfigRootRule));
    schemaEntries.emplace_back(cborTstr("schema_commitment"), std::move(commitment));
    Bytes schemaMap;
    if (!cborMap(std::move(schemaEntries), schemaMap, err)) return false;

    std::vector<std::pair<Bytes, Bytes>> declEntries;
    declEntries.emplace_back(cborTstr("schema"), std::move(schemaMap));
    return cborMap(std::move(declEntries), out, err);
}

bool encodeViewConfigInput(std::string_view resourceFolder, std::uint64_t revision, Bytes& out, std::string& err)
{
    if (resourceFolder.empty() || !lcn::qt_host::isValidUtf8(resourceFolder)) {
        err = "resource_folder must be non-empty valid UTF-8";
        return false;
    }
    std::vector<std::pair<Bytes, Bytes>> cfgEntries;
    cfgEntries.emplace_back(cborTstr("resource_folder"), cborTstr(resourceFolder));
    Bytes innerCfg;
    if (!cborMap(std::move(cfgEntries), innerCfg, err)) return false;

    Bytes commitment;
    if (!encodeFiveKeyConfigCommitment(commitment, err)) return false;

    std::vector<std::pair<Bytes, Bytes>> envEntries;
    envEntries.emplace_back(cborTstr("schema_commitment"), std::move(commitment));
    envEntries.emplace_back(cborTstr("value"), cborBstr(innerCfg));
    envEntries.emplace_back(cborTstr("value_revision"), cborUint(revision));
    if (!cborMap(std::move(envEntries), out, err)) return false;

    const auto check = lcn::qt_host::decodeViewConfigInput(out.data(), out.size());
    if (!check.ok()) {
        err = "encoded configuration_input failed round-trip check: " + check.error;
        return false;
    }
    return true;
}

std::string hexEncode(const std::uint8_t* data, std::size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2u);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

bool hexDecode(std::string_view hex, Bytes& out)
{
    if ((hex.size() & 1u) != 0u) return false;
    out.clear();
    out.reserve(hex.size() / 2u);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2u) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1u]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string ednQuoteString(std::string_view s)
{
    std::string out;
    out.reserve(s.size() + 2u);
    out.push_back('"');
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"') {
            out += "\\\"";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (u < 0x20u || u == 0x7Fu) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(u));
            out += buf;
        } else {
            out.push_back(c);
        }
    }
    out.push_back('"');
    return out;
}

const CborNode* CborNode::lookup(std::string_view key) const
{
    if (kind != Kind::Map) return nullptr;
    for (const auto& [k, v] : map) {
        if (k.kind == Kind::Tstr && k.text == key) return &v;
    }
    return nullptr;
}

bool decodeCborTree(const std::uint8_t* data, std::size_t len, CborNode& out, std::string& err)
{
    if (data == nullptr || len == 0u) {
        err = "empty CBOR input";
        return false;
    }
    TreeReader r(data, len);
    if (!r.readNode(out, 0, err)) return false;
    if (!r.eof()) {
        err = "trailing bytes after CBOR item";
        return false;
    }
    return true;
}

std::string toEdn(const CborNode& node)
{
    switch (node.kind) {
    case CborNode::Kind::Uint:
        return std::to_string(node.uval);
    case CborNode::Kind::Nint:
        return "-" + std::to_string(node.uval + 1u);
    case CborNode::Kind::Bool:
        return node.bval ? "true" : "false";
    case CborNode::Kind::Null:
        return "null";
    case CborNode::Kind::Bstr:
        return "h'" + hexEncode(node.bytes.data(), node.bytes.size()) + "'";
    case CborNode::Kind::Tstr:
        return ednQuoteString(node.text);
    case CborNode::Kind::Array: {
        std::string out = "[";
        for (std::size_t i = 0; i < node.array.size(); ++i) {
            if (i > 0u) out += ", ";
            out += toEdn(node.array[i]);
        }
        out += "]";
        return out;
    }
    case CborNode::Kind::Map: {
        std::string out = "{";
        for (std::size_t i = 0; i < node.map.size(); ++i) {
            if (i > 0u) out += ", ";
            out += toEdn(node.map[i].first) + ": " + toEdn(node.map[i].second);
        }
        out += "}";
        return out;
    }
    }
    return "null";
}

}  // namespace lcn::view_kit
