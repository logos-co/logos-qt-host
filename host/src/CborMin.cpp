#include "CborMin.hpp"
#include "QtViewConfigRoots.hpp"

#include <algorithm>
#include <cstring>

namespace lcn::qt_host {
namespace {

// Decodes one UTF-8 scalar value at `pos`, advancing `pos`. Returns false on any ill-formed
// sequence (overlong, truncated, surrogate U+D800..U+DFFF, > U+10FFFF).
bool nextUtf8Codepoint(std::string_view s, std::size_t& pos, std::uint32_t& cp)
{
    if (pos >= s.size()) return false;
    const auto b0 = static_cast<std::uint8_t>(s[pos]);
    if (b0 < 0x80u) {
        cp = b0;
        pos += 1;
        return true;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (pos + 2 > s.size()) return false;
        const auto b1 = static_cast<std::uint8_t>(s[pos + 1]);
        if ((b1 & 0xC0u) != 0x80u) return false;
        cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6) | static_cast<std::uint32_t>(b1 & 0x3Fu);
        pos += 2;
        return true;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        if (pos + 3 > s.size()) return false;
        const auto b1 = static_cast<std::uint8_t>(s[pos + 1]);
        const auto b2 = static_cast<std::uint8_t>(s[pos + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
        if (b0 == 0xE0u && b1 < 0xA0u) return false;  // overlong
        if (b0 == 0xEDu && b1 >= 0xA0u) return false;  // UTF-16 surrogates U+D800..U+DFFF
        cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) | ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6)
            | static_cast<std::uint32_t>(b2 & 0x3Fu);
        pos += 3;
        return true;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (pos + 4 > s.size()) return false;
        const auto b1 = static_cast<std::uint8_t>(s[pos + 1]);
        const auto b2 = static_cast<std::uint8_t>(s[pos + 2]);
        const auto b3 = static_cast<std::uint8_t>(s[pos + 3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
        if (b0 == 0xF0u && b1 < 0x90u) return false;  // overlong
        if (b0 == 0xF4u && b1 > 0x8Fu) return false;  // > U+10FFFF
        cp = ((static_cast<std::uint32_t>(b0 & 0x07u)) << 18) | ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 12)
            | ((static_cast<std::uint32_t>(b2 & 0x3Fu)) << 6) | static_cast<std::uint32_t>(b3 & 0x3Fu);
        pos += 4;
        return true;
    }
    return false;
}

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t len) : data_(data), len_(len) {}

    bool eof() const { return pos_ == len_; }
    std::size_t pos() const { return pos_; }
    const std::uint8_t* ptrAt(std::size_t offset) const { return data_ + offset; }

  // Reads a deterministic CBOR head (major type 0..7 + minimal argument).
  // Rejects indefinite lengths (ai == 31), reserved ai (28..30), and non-minimal encodings.
    bool readHead(std::uint8_t& major, std::uint64_t& arg, std::string& err)
    {
        if (pos_ >= len_) {
            err = "unexpected end of CBOR input";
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
                err = "truncated 1-byte CBOR argument";
                return false;
            }
            const std::uint64_t v = data_[pos_++];
            if (v < 24u) {
                err = "non-minimal 1-byte CBOR integer encoding";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 25u) {
            if (len_ - pos_ < 2u) {
                err = "truncated 2-byte CBOR argument";
                return false;
            }
            const std::uint64_t v = (static_cast<std::uint64_t>(data_[pos_]) << 8) | data_[pos_ + 1];
            pos_ += 2u;
            if (v <= 0xFFu) {
                err = "non-minimal 2-byte CBOR integer encoding";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 26u) {
            if (len_ - pos_ < 4u) {
                err = "truncated 4-byte CBOR argument";
                return false;
            }
            const std::uint64_t v = (static_cast<std::uint64_t>(data_[pos_]) << 24)
                | (static_cast<std::uint64_t>(data_[pos_ + 1]) << 16)
                | (static_cast<std::uint64_t>(data_[pos_ + 2]) << 8) | static_cast<std::uint64_t>(data_[pos_ + 3]);
            pos_ += 4u;
            if (v <= 0xFFFFu) {
                err = "non-minimal 4-byte CBOR integer encoding";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 27u) {
            if (len_ - pos_ < 8u) {
                err = "truncated 8-byte CBOR argument";
                return false;
            }
            std::uint64_t v = 0;
            for (int i = 0; i < 8; ++i) {
                v = (v << 8) | data_[pos_ + static_cast<std::size_t>(i)];
            }
            pos_ += 8u;
            if (v <= 0xFFFFFFFFull) {
                err = "non-minimal 8-byte CBOR integer encoding";
                return false;
            }
            arg = v;
            return true;
        }
        if (ai == 31u) {
            err = "indefinite-length CBOR item is forbidden in deterministic CBOR";
            return false;
        }
        err = "reserved CBOR additional info";
        return false;
    }

    bool readTstr(std::string_view& out, std::size_t& wireBegin, std::size_t& wireEnd, std::string& err)
    {
        wireBegin = pos_;
        std::uint8_t major = 0;
        std::uint64_t arg = 0;
        if (!readHead(major, arg, err)) return false;
        if (major != 3u) {
            err = "expected CBOR text string";
            return false;
        }
        if (arg > len_ - pos_) {
            err = "truncated CBOR text string";
            return false;
        }
        const auto slen = static_cast<std::size_t>(arg);
        const std::string_view sv(reinterpret_cast<const char*>(data_ + pos_), slen);
        pos_ += slen;
        wireEnd = pos_;
        if (!isValidUtf8(sv)) {
            err = "invalid UTF-8 in CBOR text string";
            return false;
        }
        out = sv;
        return true;
    }

    bool readBstr(const std::uint8_t*& outPtr, std::size_t& outLen, std::string& err)
    {
        std::uint8_t major = 0;
        std::uint64_t arg = 0;
        if (!readHead(major, arg, err)) return false;
        if (major != 2u) {
            err = "expected CBOR byte string";
            return false;
        }
        if (arg > len_ - pos_) {
            err = "truncated CBOR byte string";
            return false;
        }
        outPtr = data_ + pos_;
        outLen = static_cast<std::size_t>(arg);
        pos_ += outLen;
        return true;
    }

    bool readUint(std::uint64_t& out, std::string& err)
    {
        std::uint8_t major = 0;
        std::uint64_t arg = 0;
        if (!readHead(major, arg, err)) return false;
        if (major != 0u) {
            err = "expected CBOR unsigned integer";
            return false;
        }
        out = arg;
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t len_;
    std::size_t pos_ = 0;
};

bool isNormalizedAbsolutePath(std::string_view p)
{
    if (p.empty() || p.size() > kMaxResourceFolderBytes) return false;
    if (!isValidUtf8(p)) return false;
    for (char ch : p) {
        const auto u = static_cast<unsigned char>(ch);
        if (u < 0x20u || u == 0x7Fu) return false;
    }
#if defined(_WIN32)
    // Normalized Windows drive-letter non-root path (`X:/...` or `X:\...`).
    const bool driveAlpha = (p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z');
    if (p.size() < 4u || !driveAlpha || p[1] != ':' || (p[2] != '/' && p[2] != '\\')) return false;
    if (p.back() == '/' || p.back() == '\\') return false;
    std::size_t i = 3u;
    while (i < p.size()) {
        const std::size_t sep = p.find_first_of("/\\", i);
        const std::string_view seg = sep == std::string_view::npos ? p.substr(i) : p.substr(i, sep - i);
        if (seg.empty() || seg == "." || seg == ".." || seg.find(':') != std::string_view::npos) return false;
        if (sep == std::string_view::npos) break;
        i = sep + 1u;
    }
    return true;
#else
    if (p[0] != '/') return false;
    if (p.size() == 1u) return false;  // "/" is never a valid resource_folder
    if (p.back() == '/') return false;
    std::size_t i = 1u;
    while (i < p.size()) {
        const std::size_t slash = p.find('/', i);
        const std::string_view seg = slash == std::string_view::npos ? p.substr(i) : p.substr(i, slash - i);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (slash == std::string_view::npos) break;
        i = slash + 1u;
    }
    return true;
#endif
}

}  // namespace

// RFC 8949 §4.2.1 bytewise lexicographic comparison of raw encoded CBOR key bytes.
// Returns true iff `prev` < `curr` strictly (rejecting both out-of-order and duplicate keys).
bool wireKeyStrictlyLess(
    const std::uint8_t* prevPtr, std::size_t prevLen, const std::uint8_t* currPtr, std::size_t currLen)
{
    const std::size_t common = std::min(prevLen, currLen);
    const int cmp = common > 0 ? std::memcmp(prevPtr, currPtr, common) : 0;
    if (cmp != 0) return cmp < 0;
    return prevLen < currLen;
}

bool isValidUtf8(std::string_view s)
{
    std::size_t pos = 0;
    std::uint32_t cp = 0;
    while (pos < s.size()) {
        if (!nextUtf8Codepoint(s, pos, cp)) return false;
    }
    return true;
}

bool validateRelativePath(std::string_view s, std::string* errOut)
{
    auto fail = [&](const char* msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (s.empty() || s.size() > kMaxRelativePathBytes) {
        return fail("relative path length must be 1..255 bytes");
    }
    if (!isValidUtf8(s)) {
        return fail("relative path is not valid UTF-8");
    }
    if (s.front() == '/' || s.back() == '/') {
        return fail("relative path must not start or end with '/'");
    }
    for (char ch : s) {
        const auto u = static_cast<unsigned char>(ch);
        if (u < 0x20u || u == 0x7Fu || ch == '\\') {
            return fail("relative path contains control character or backslash");
        }
    }
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t slash = s.find('/', i);
        const std::string_view seg = slash == std::string_view::npos ? s.substr(i) : s.substr(i, slash - i);
        if (seg.empty() || seg == "." || seg == "..") {
            return fail("relative path contains empty, '.' or '..' segment");
        }
        if (slash == std::string_view::npos) break;
        i = slash + 1u;
    }
    return true;
}

bool validateOneLineText(std::string_view s, std::size_t maxBytes, std::string* errOut)
{
    auto fail = [&](const char* msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (s.empty() || s.size() > maxBytes) {
        return fail("text length out of range");
    }
    std::size_t pos = 0;
    std::uint32_t cp = 0;
    while (pos < s.size()) {
        if (!nextUtf8Codepoint(s, pos, cp)) {
            return fail("text is not valid UTF-8");
        }
        // Reject all C0 controls (including \n, \r, \t), DEL, and all C1 controls (including U+0085).
        if (cp <= 0x001Fu || cp == 0x007Fu || (cp >= 0x0080u && cp <= 0x009Fu)) {
            return fail("text contains forbidden control character");
        }
        // Reject Unicode line and paragraph separators.
        if (cp == 0x2028u || cp == 0x2029u) {
            return fail("text contains forbidden line or paragraph separator");
        }
        // Reject bidirectional controls and direction marks (CONSENT-PROMPT.md §2.2).
        if (cp == 0x061Cu || (cp >= 0x200Eu && cp <= 0x200Fu) || (cp >= 0x202Au && cp <= 0x202Eu)
            || (cp >= 0x2066u && cp <= 0x2069u)) {
            return fail("text contains forbidden bidirectional control character");
        }
    }
    return true;
}

bool validateOneLineTitle(std::string_view s, std::string* errOut)
{
    return validateOneLineText(s, kMaxViewTitleBytes, errOut);
}

ParseResult<ViewConfig> decodeViewConfig(const std::uint8_t* data, std::size_t len)
{
    ParseResult<ViewConfig> res;
    if (data == nullptr || len == 0u) {
        res.error = "qt_view.config is empty";
        return res;
    }
    if (len > kMaxResourceFolderBytes + 64u) {
        res.error = "qt_view.config exceeds maximum size";
        return res;
    }
    Reader r(data, len);
    std::uint8_t major = 0;
    std::uint64_t mapLen = 0;
    if (!r.readHead(major, mapLen, res.error)) return res;
    if (major != 5u) {
        res.error = "qt_view.config must be a CBOR map";
        return res;
    }
    if (mapLen != 1u) {
        res.error = "qt_view.config must contain exactly one key (resource_folder)";
        return res;
    }
    std::string_view key;
    std::size_t kb = 0;
    std::size_t ke = 0;
    if (!r.readTstr(key, kb, ke, res.error)) return res;
    if (key != "resource_folder") {
        res.error = "qt_view.config unexpected key (expected resource_folder)";
        return res;
    }
    std::string_view folder;
    std::size_t vb = 0;
    std::size_t ve = 0;
    if (!r.readTstr(folder, vb, ve, res.error)) return res;
    if (!r.eof()) {
        res.error = "trailing bytes after qt_view.config map";
        return res;
    }
    if (!isNormalizedAbsolutePath(folder)) {
        res.error = "qt_view.config resource_folder must be a normalized absolute non-root path";
        return res;
    }
    res.value = ViewConfig{std::string(folder)};
    return res;
}

ParseResult<ViewConfig> decodeViewConfigInput(const std::uint8_t* data, std::size_t len)
{
    ParseResult<ViewConfig> res;
    if (data == nullptr || len == 0u) {
        res.error = "configuration_input is empty";
        return res;
    }
    if (len > kMaxResourceFolderBytes + 512u) {
        res.error = "configuration_input exceeds maximum size";
        return res;
    }

    Reader r(data, len);
    std::uint8_t major = 0;
    std::uint64_t mapLen = 0;
    if (!r.readHead(major, mapLen, res.error)) return res;
    if (major != 5u || mapLen != 3u) {
        res.error = "configuration_input must be a 3-entry CBOR map";
        return res;
    }

    const std::uint8_t* valPtr = nullptr;
    std::size_t valLen = 0;
    bool seenValue = false;
    bool seenRevision = false;
    bool seenCommitment = false;

    bool hasPrev = false;
    std::size_t prevKb = 0;
    std::size_t prevKe = 0;

    for (std::uint64_t i = 0; i < 3u; ++i) {
        std::string_view key;
        std::size_t kb = 0;
        std::size_t ke = 0;
        if (!r.readTstr(key, kb, ke, res.error)) return res;
        if (hasPrev && !wireKeyStrictlyLess(r.ptrAt(prevKb), prevKe - prevKb, r.ptrAt(kb), ke - kb)) {
            res.error = "configuration_input map keys out of deterministic CBOR order";
            return res;
        }
        hasPrev = true;
        prevKb = kb;
        prevKe = ke;

        if (key == "value") {
            if (!r.readBstr(valPtr, valLen, res.error)) return res;
            if (valLen == 0u) {
                res.error = "configuration_input.value must be non-empty";
                return res;
            }
            seenValue = true;
        } else if (key == "value_revision") {
            std::uint64_t rev = 0;
            if (!r.readUint(rev, res.error)) return res;
            seenRevision = true;
        } else if (key == "schema_commitment") {
            std::uint8_t cmMajor = 0;
            std::uint64_t cmLen = 0;
            if (!r.readHead(cmMajor, cmLen, res.error)) return res;
            if (cmMajor != 5u || cmLen != 5u) {
                res.error = "schema_commitment must be a 5-entry CBOR map";
                return res;
            }
            bool cmHasPrev = false;
            std::size_t cmPrevKb = 0;
            std::size_t cmPrevKe = 0;
            bool seenModel = false;
            bool seenProfile = false;
            bool seenSuite = false;
            bool seenSchemaRoot = false;
            bool seenSubtreeRoot = false;

            for (std::uint64_t j = 0; j < 5u; ++j) {
                std::string_view ck;
                std::size_t ckb = 0;
                std::size_t cke = 0;
                if (!r.readTstr(ck, ckb, cke, res.error)) return res;
                if (cmHasPrev
                    && !wireKeyStrictlyLess(r.ptrAt(cmPrevKb), cmPrevKe - cmPrevKb, r.ptrAt(ckb), cke - ckb)) {
                    res.error = "schema_commitment map keys out of deterministic CBOR order";
                    return res;
                }
                cmHasPrev = true;
                cmPrevKb = ckb;
                cmPrevKe = cke;

                if (ck == "hash_suite") {
                    std::string_view sv;
                    std::size_t vb = 0;
                    std::size_t ve = 0;
                    if (!r.readTstr(sv, vb, ve, res.error)) return res;
                    if (sv != kQtViewConfigHashSuite) {
                        res.versionMismatch = true;
                        res.error = "schema_commitment.hash_suite mismatch for qt_view.config";
                        return res;
                    }
                    seenSuite = true;
                } else if (ck == "schema_root") {
                    const std::uint8_t* bp = nullptr;
                    std::size_t bl = 0;
                    if (!r.readBstr(bp, bl, res.error)) return res;
                    if (bl != 32u) {
                        res.error = "schema_commitment.schema_root must be 32 bytes";
                        return res;
                    }
                    if (std::memcmp(bp, kQtViewConfigSchemaRoot.data(), 32u) != 0) {
                        res.versionMismatch = true;
                        res.error = "schema_commitment.schema_root mismatch for qt_view.config";
                        return res;
                    }
                    seenSchemaRoot = true;
                } else if (ck == "hash_profile") {
                    std::string_view sv;
                    std::size_t vb = 0;
                    std::size_t ve = 0;
                    if (!r.readTstr(sv, vb, ve, res.error)) return res;
                    if (sv != kQtViewConfigHashProfile) {
                        res.versionMismatch = true;
                        res.error = "schema_commitment.hash_profile mismatch for qt_view.config";
                        return res;
                    }
                    seenProfile = true;
                } else if (ck == "commitment_model") {
                    std::string_view sv;
                    std::size_t vb = 0;
                    std::size_t ve = 0;
                    if (!r.readTstr(sv, vb, ve, res.error)) return res;
                    if (sv != kQtViewConfigCommitmentModel) {
                        res.versionMismatch = true;
                        res.error = "schema_commitment.commitment_model mismatch for qt_view.config";
                        return res;
                    }
                    seenModel = true;
                } else if (ck == "schema_subtree_root") {
                    const std::uint8_t* bp = nullptr;
                    std::size_t bl = 0;
                    if (!r.readBstr(bp, bl, res.error)) return res;
                    if (bl != 32u) {
                        res.error = "schema_commitment.schema_subtree_root must be 32 bytes";
                        return res;
                    }
                    if (std::memcmp(bp, kQtViewConfigSubtreeRoot.data(), 32u) != 0) {
                        res.versionMismatch = true;
                        res.error = "schema_commitment.schema_subtree_root mismatch for qt_view.config";
                        return res;
                    }
                    seenSubtreeRoot = true;
                } else {
                    res.error = "schema_commitment contains unknown key";
                    return res;
                }
            }
            if (!seenModel || !seenProfile || !seenSuite || !seenSchemaRoot || !seenSubtreeRoot) {
                res.error = "schema_commitment missing required field";
                return res;
            }
            seenCommitment = true;
        } else {
            res.error = "configuration_input contains unknown key";
            return res;
        }
    }

    if (!r.eof()) {
        res.error = "trailing bytes after configuration_input map";
        return res;
    }
    if (!seenValue || !seenRevision || !seenCommitment) {
        res.error = "configuration_input missing required field";
        return res;
    }
    return decodeViewConfig(valPtr, valLen);
}

ParseResult<ViewMetadata> decodeViewMetadata(const std::uint8_t* data, std::size_t len)
{
    ParseResult<ViewMetadata> res;
    if (data == nullptr || len == 0u) {
        res.error = "view.cbor is empty";
        return res;
    }
    if (len > kMaxViewCborBytes) {
        res.error = "view.cbor exceeds 4096-byte limit";
        return res;
    }
    Reader r(data, len);
    std::uint8_t major = 0;
    std::uint64_t mapLen = 0;
    if (!r.readHead(major, mapLen, res.error)) return res;
    if (major != 5u) {
        res.error = "view.cbor root must be a CBOR map";
        return res;
    }
    if (mapLen != 4u && mapLen != 5u) {
        res.error = "view.cbor map must have 4 or 5 keys";
        return res;
    }

    ViewMetadata md;
    bool seenFormat = false;
    bool seenEntry = false;
    bool seenTitle = false;
    bool seenIcon = false;
    bool seenStubFormat = false;

    bool hasPrevKey = false;
    std::size_t prevKb = 0;
    std::size_t prevKe = 0;

    for (std::uint64_t i = 0; i < mapLen; ++i) {
        std::string_view key;
        std::size_t kb = 0;
        std::size_t ke = 0;
        if (!r.readTstr(key, kb, ke, res.error)) return res;
        if (hasPrevKey) {
            if (!wireKeyStrictlyLess(r.ptrAt(prevKb), prevKe - prevKb, r.ptrAt(kb), ke - kb)) {
                res.error = "view.cbor map keys are out of deterministic CBOR order or duplicated";
                return res;
            }
        }
        hasPrevKey = true;
        prevKb = kb;
        prevKe = ke;

        if (key == "format") {
            std::uint64_t v = 0;
            if (!r.readUint(v, res.error)) return res;
            if (v != 1u) {
                res.error = "view.cbor format must be 1";
                return res;
            }
            md.format = 1u;
            seenFormat = true;
        } else if (key == "entry") {
            std::string_view sv;
            std::size_t vb = 0;
            std::size_t ve = 0;
            if (!r.readTstr(sv, vb, ve, res.error)) return res;
            if (!validateRelativePath(sv, &res.error)) return res;
            md.entry = std::string(sv);
            seenEntry = true;
        } else if (key == "title") {
            std::string_view sv;
            std::size_t vb = 0;
            std::size_t ve = 0;
            if (!r.readTstr(sv, vb, ve, res.error)) return res;
            if (!validateOneLineTitle(sv, &res.error)) return res;
            md.title = std::string(sv);
            seenTitle = true;
        } else if (key == "icon") {
            std::string_view sv;
            std::size_t vb = 0;
            std::size_t ve = 0;
            if (!r.readTstr(sv, vb, ve, res.error)) return res;
            if (!validateRelativePath(sv, &res.error)) return res;
            md.icon = std::string(sv);
            seenIcon = true;
        } else if (key == "stub_format") {
            std::uint64_t v = 0;
            if (!r.readUint(v, res.error)) return res;
            if (v > 255u) {
                res.error = "view.cbor stub_format must fit in uint8";
                return res;
            }
            md.stubFormat = static_cast<std::uint8_t>(v);
            seenStubFormat = true;
        } else {
            res.error = "view.cbor contains unknown key";
            return res;
        }
    }

    if (!r.eof()) {
        res.error = "trailing bytes after view.cbor map";
        return res;
    }
    if (!seenFormat || !seenEntry || !seenTitle || !seenStubFormat) {
        res.error = "view.cbor missing required key";
        return res;
    }
    if (mapLen == 5u && !seenIcon) {
        res.error = "view.cbor expected icon key";
        return res;
    }
    res.value = std::move(md);
    return res;
}

}  // namespace lcn::qt_host
