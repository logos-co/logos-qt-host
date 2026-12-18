#pragma once
// CborMin.hpp: strict RFC 8949 §4.2.1 deterministic CBOR decoder for `qt_view.config` and
// `qt_view.metadata` (`view.cbor`), plus relative-path and one-line title validation [G1175, G1182].
//
// Map keys are strictly ordered by bytewise lexicographic comparison of their RAW deterministic
// CBOR-encoded key bytes (shorter keys sort before longer keys for major-type-3 tstr), NOT
// decoded alphabetical order [Q2-C2]. Pure C++17, zero Qt dependency.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lcn::qt_host {

inline constexpr std::size_t kMaxViewCborBytes = 4096;
inline constexpr std::size_t kMaxResourceFolderBytes = 4096;
inline constexpr std::size_t kMaxRelativePathBytes = 255;
inline constexpr std::size_t kMaxViewTitleBytes = 64;

struct ViewConfig {
    std::string resourceFolder;
};

struct ViewMetadata {
    std::uint8_t format = 0;
    std::string entry;
    std::string title;
    std::optional<std::string> icon;
    std::uint8_t stubFormat = 0;
};

template <typename T> struct ParseResult {
    std::optional<T> value;
    std::string error;
    bool versionMismatch = false;
    bool ok() const { return value.has_value(); }
};

// Strict UTF-8 validation (rejects overlongs, surrogates U+D800..U+DFFF, > U+10FFFF).
bool isValidUtf8(std::string_view s);

// RFC 8949 §4.2.1 raw wire key bytewise comparison (`prev` < `curr` strictly).
bool wireKeyStrictlyLess(
    const std::uint8_t* prevPtr, std::size_t prevLen, const std::uint8_t* currPtr, std::size_t currLen);

// `qt_view.relative_path` (PRESENTATION-PROFILE.md §2.2): 1..255 bytes, valid UTF-8, uses `/`,
// no leading/trailing `/`, no empty/`./..` component, no `\`, no control bytes.
bool validateRelativePath(std::string_view s, std::string* errOut = nullptr);

// General one-line text validator (`CONSENT-PROMPT.md §2.2`, `PRESENTATION-PROFILE.md §2.2, §8.1`):
// valid UTF-8 `1..maxBytes` bytes, single line: rejects all C0 (U+0000..U+001F), DEL (U+007F),
// all C1 (U+0080..U+009F), U+2028..U+2029, U+061C, U+200E..U+200F, U+202A..U+202E, U+2066..U+2069.
bool validateOneLineText(std::string_view s, std::size_t maxBytes, std::string* errOut = nullptr);

// `qt_view.metadata.title` (1..64 bytes, delegates to `validateOneLineText`).
bool validateOneLineTitle(std::string_view s, std::string* errOut = nullptr);

// Decodes `qt_view.config = { resource_folder: tstr .size (1..4096) }`.
ParseResult<ViewConfig> decodeViewConfig(const std::uint8_t* data, std::size_t len);

// Decodes `logos.module_configuration.configuration_input` [SPEC CONFIG §6 l.227] delivered in
// `logos_module_init_input_t.configuration_cbor`, validating `schema_commitment`, `value_revision`,
// and strict RFC 8949 §4.2.1 key order, then decodes the inner `value` bstr as `qt_view.config`.
ParseResult<ViewConfig> decodeViewConfigInput(const std::uint8_t* data, std::size_t len);

// Decodes `qt_view.metadata` (`view.cbor`, max 4096 bytes).
ParseResult<ViewMetadata> decodeViewMetadata(const std::uint8_t* data, std::size_t len);

}  // namespace lcn::qt_host
