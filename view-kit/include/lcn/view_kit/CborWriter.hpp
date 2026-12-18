#pragma once
// CborWriter.hpp: strict RFC 8949 §4.2.1 deterministic CBOR encoder for view metadata (`view.cbor`),
// `qt_view.config` declaration/input envelopes, and CBOR-to-EDN helpers for `lcn-pkg manifest build`
// [G1211, Q5-C1]. Pure C++17, zero Qt dependency.

#include "CborMin.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lcn::view_kit {

using Bytes = std::vector<std::uint8_t>;

// Encodes primitive deterministic CBOR items (preferred minimal widths, no indefinite lengths).
Bytes cborUint(std::uint64_t v);
Bytes cborBool(bool v);
Bytes cborBstr(const std::uint8_t* data, std::size_t len);
Bytes cborBstr(const Bytes& data);
Bytes cborTstr(std::string_view s);
Bytes cborArray(const std::vector<Bytes>& items);

// Encodes a deterministic CBOR map with raw-wire-key sorting (`wireKeyStrictlyLess`).
// Returns false on duplicate keys.
bool cborMap(std::vector<std::pair<Bytes, Bytes>> entries, Bytes& out, std::string& err);

// Encodes `qt_view.metadata` (`view.cbor`, format 1, max 4096 bytes) and round-trip verifies it
// through `lcn::qt_host::decodeViewMetadata`.
bool encodeViewMetadata(const lcn::qt_host::ViewMetadata& meta, Bytes& out, std::string& err);

// Encodes `logos.module_configuration.configuration_declaration` (SPEC CONFIG §2) for
// `qt_view.config` using the 5-key `logos.module_configuration.schema_commitment` from
// `QtViewConfigRoots.hpp` [Q5-C1], with NO default_value and NO live_reconfiguration.
bool encodeViewConfigDeclaration(std::string_view schemaDocument, Bytes& out, std::string& err);

// Encodes `logos.module_configuration.configuration_input` (SPEC CONFIG §6) wrapping
// `{ resource_folder: <abs-path> }` with the 5-key commitment from `QtViewConfigRoots.hpp` [Q5-C1],
// and round-trip verifies it through `lcn::qt_host::decodeViewConfigInput`.
bool encodeViewConfigInput(std::string_view resourceFolder, std::uint64_t revision, Bytes& out, std::string& err);

// Hex and RFC 8949 §8 EDN formatting helpers.
std::string hexEncode(const std::uint8_t* data, std::size_t len);
bool hexDecode(std::string_view hex, Bytes& out);
std::string ednQuoteString(std::string_view s);

// Minimal general CBOR value AST for decoding backend `manifest.cbor` in `merge-manifest` [Q5-C5].
struct CborNode {
    enum class Kind { Uint, Nint, Bstr, Tstr, Array, Map, Bool, Null };
    Kind kind = Kind::Null;
    std::uint64_t uval = 0;
    bool bval = false;
    Bytes bytes;
    std::string text;
    std::vector<CborNode> array;
    std::vector<std::pair<CborNode, CborNode>> map;

    const CborNode* lookup(std::string_view key) const;
};

bool decodeCborTree(const std::uint8_t* data, std::size_t len, CborNode& out, std::string& err);
std::string toEdn(const CborNode& node);

}  // namespace lcn::view_kit
