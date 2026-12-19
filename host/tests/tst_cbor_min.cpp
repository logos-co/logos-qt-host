// tst_cbor_min.cpp: exhaustive unit tests for deterministic CBOR decoding of `qt_view.config` and
// `qt_view.metadata` (`view.cbor`), RFC 8949 §4.2.1 raw wire-byte key ordering [Q2-C2],
// relative-path validation, and one-line title validation [Q2-C6].

#include "CborMin.hpp"
#include "QtViewConfigRoots.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char *expr, int line) {
  if (!cond) {
    ++g_failures;
    std::fprintf(stderr, "FAIL [tst_cbor_min.cpp:%d]: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

void appendHead(Bytes &out, std::uint8_t major, std::uint64_t val) {
  const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
  if (val < 24u) {
    out.push_back(static_cast<std::uint8_t>(m | val));
  } else if (val <= 0xFFu) {
    out.push_back(static_cast<std::uint8_t>(m | 24u));
    out.push_back(static_cast<std::uint8_t>(val));
  } else if (val <= 0xFFFFu) {
    out.push_back(static_cast<std::uint8_t>(m | 25u));
    out.push_back(static_cast<std::uint8_t>(val >> 8));
    out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
  } else {
    out.push_back(static_cast<std::uint8_t>(m | 26u));
    out.push_back(static_cast<std::uint8_t>(val >> 24));
    out.push_back(static_cast<std::uint8_t>((val >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
  }
}

void appendTstr(Bytes &out, std::string_view s) {
  appendHead(out, 3u, s.size());
  out.insert(out.end(), s.begin(), s.end());
}

void appendBstr(Bytes &out, const Bytes &b) {
  appendHead(out, 2u, b.size());
  out.insert(out.end(), b.begin(), b.end());
}

void appendUint(Bytes &out, std::uint64_t v) { appendHead(out, 0u, v); }

// Deterministic RFC 8949 §4.2.1 encoding of qt_view.config.
Bytes encodeConfig(std::string_view folder) {
  Bytes b;
  appendHead(b, 5u, 1u);
  appendTstr(b, "resource_folder");
  appendTstr(b, folder);
  return b;
}

// Deterministic RFC 8949 §4.2.1 encoding of logos.module_configuration.configuration_input [SPEC CONFIG §6].
Bytes encodeConfigInput(const Bytes &valueBytes, std::string_view model = "logos.commitment-model.2026-10",
                        std::string_view profile = "logos.hash-profile.2026-08.choice-index",
                        std::string_view suite = "logos.hash-suite.blake3-256",
                        Bytes schemaRoot = Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(),
                                                 lcn::qt_host::kQtViewConfigSchemaRoot.end()),
                        Bytes subtreeRoot = Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(),
                                                  lcn::qt_host::kQtViewConfigSubtreeRoot.end())) {
  Bytes b;
  appendHead(b, 5u, 3u);
  appendTstr(b, "value");
  appendBstr(b, valueBytes);
  appendTstr(b, "value_revision");
  appendUint(b, 1u);
  appendTstr(b, "schema_commitment");
  appendHead(b, 5u, 5u);
  appendTstr(b, "hash_suite");
  appendTstr(b, suite);
  appendTstr(b, "schema_root");
  appendBstr(b, schemaRoot);
  appendTstr(b, "hash_profile");
  appendTstr(b, profile);
  appendTstr(b, "commitment_model");
  appendTstr(b, model);
  appendTstr(b, "schema_subtree_root");
  appendBstr(b, subtreeRoot);
  return b;
}

// Deterministic RFC 8949 §4.2.1 encoding of qt_view.metadata:
// Key wire order (shorter tstr first, then bytewise):
//   "icon" (0x64) < "entry" (0x65 65..) < "title" (0x65 74..) < "format" (0x66) < "stub_format" (0x6b)
Bytes encodeMetadataDet(std::string_view entry, std::string_view title, std::optional<std::string_view> icon,
                        std::uint64_t format = 1u, std::uint64_t stubFormat = 1u) {
  Bytes b;
  appendHead(b, 5u, icon.has_value() ? 5u : 4u);
  if (icon.has_value()) {
    appendTstr(b, "icon");
    appendTstr(b, *icon);
  }
  appendTstr(b, "entry");
  appendTstr(b, entry);
  appendTstr(b, "title");
  appendTstr(b, title);
  appendTstr(b, "format");
  appendUint(b, format);
  appendTstr(b, "stub_format");
  appendUint(b, stubFormat);
  return b;
}

void testGoldenVectors() {
  // Exact golden bytes matching logos-sdk-common deterministic CBOR for 4-key view.cbor:
  // { "entry": "Main.qml", "title": "Wallet", "format": 1, "stub_format": 1 }
  const Bytes golden4 = {
      0xA4, // map(4)
      0x65, 'e',  'n', 't', 'r',
      'y', // "entry"
      0x68, 'M',  'a', 'i', 'n', '.', 'q', 'm',  'l', 0x65, 't', 'i', 't', 'l',
      'e', // "title"
      0x66, 'W',  'a', 'l', 'l', 'e', 't', 0x66, 'f', 'o',  'r', 'm', 'a',
      't', // "format"
      0x01, 0x6B, 's', 't', 'u', 'b', '_', 'f',  'o', 'r',  'm', 'a',
      't', // "stub_format"
      0x01,
  };
  auto r4 = lcn::qt_host::decodeViewMetadata(golden4.data(), golden4.size());
  CHECK(r4.ok());
  if (r4.ok()) {
    CHECK(r4.value->format == 1u);
    CHECK(r4.value->entry == "Main.qml");
    CHECK(r4.value->title == "Wallet");
    CHECK(!r4.value->icon.has_value());
    CHECK(r4.value->stubFormat == 1u);
  }

  // Exact golden bytes for 5-key view.cbor (with "icon" FIRST because 0x64 < 0x65!):
  const Bytes golden5 = {
      0xA5, // map(5)
      0x64, 'i',  'c', 'o',
      'n', // "icon" (len 4 -> 0x64, FIRST!)
      0x6C, 'i',  'm', 'g', '/', 'i',  'c', 'o', 'n', '.', 'p', 'n', 'g',  0x65, 'e', 'n', 't', 'r',
      'y', // "entry" (len 5 -> 0x65 0x65)
      0x6B, 'u',  'i', '/', 'M', 'a',  'i', 'n', '.', 'q', 'm', 'l', 0x65, 't',  'i', 't', 'l',
      'e', // "title" (len 5 -> 0x65 0x74)
      0x64, 'C',  'h', 'a', 't', 0x66, 'f', 'o', 'r', 'm', 'a',
      't', // "format" (len 6 -> 0x66)
      0x01, 0x6B, 's', 't', 'u', 'b',  '_', 'f', 'o', 'r', 'm', 'a',
      't', // "stub_format" (len 11 -> 0x6B)
      0x01,
  };
  auto r5 = lcn::qt_host::decodeViewMetadata(golden5.data(), golden5.size());
  CHECK(r5.ok());
  if (r5.ok()) {
    CHECK(r5.value->format == 1u);
    CHECK(r5.value->entry == "ui/Main.qml");
    CHECK(r5.value->title == "Chat");
    CHECK(r5.value->icon.has_value() && *r5.value->icon == "img/icon.png");
    CHECK(r5.value->stubFormat == 1u);
  }
}

void testKeyOrderAndDeterminismRejections() {
  // Alphabetical-but-WRONG-length order ("entry" before "format" before "icon" before "stub_format"
  // before "title"): MUST be rejected under RFC 8949 §4.2.1! [Q2-C2, NC1]
  {
    Bytes alpha;
    appendHead(alpha, 5u, 5u);
    appendTstr(alpha, "entry");
    appendTstr(alpha, "Main.qml");
    appendTstr(alpha, "format");
    appendUint(alpha, 1u);
    appendTstr(alpha, "icon");
    appendTstr(alpha, "icon.png");
    appendTstr(alpha, "stub_format");
    appendUint(alpha, 1u);
    appendTstr(alpha, "title");
    appendTstr(alpha, "Wallet");
    auto r = lcn::qt_host::decodeViewMetadata(alpha.data(), alpha.size());
    CHECK(!r.ok());
  }

  // Swapped equal-length keys ("title" before "entry") -> MUST be rejected!
  {
    Bytes swapped;
    appendHead(swapped, 5u, 4u);
    appendTstr(swapped, "title");
    appendTstr(swapped, "Wallet");
    appendTstr(swapped, "entry");
    appendTstr(swapped, "Main.qml");
    appendTstr(swapped, "format");
    appendUint(swapped, 1u);
    appendTstr(swapped, "stub_format");
    appendUint(swapped, 1u);
    CHECK(!lcn::qt_host::decodeViewMetadata(swapped.data(), swapped.size()).ok());
  }

  // Non-minimal integer encoding: 0x18 0x01 for format=1 -> MUST be rejected!
  {
    Bytes b = {
        0xA4, 0x65, 'e', 'n', 't',  'r', 'y', 0x68, 'M', 'a',  'i', 'n', '.',  'q', 'm', 'l', 0x65, 't',
        'i',  't',  'l', 'e', 0x64, 'T', 'e', 's',  't', 0x66, 'f', 'o', 'r',  'm', 'a', 't', 0x18,
        0x01, // non-minimal!
        0x6B, 's',  't', 'u', 'b',  '_', 'f', 'o',  'r', 'm',  'a', 't', 0x01,
    };
    CHECK(!lcn::qt_host::decodeViewMetadata(b.data(), b.size()).ok());
  }

  // Non-minimal tstr length (0x78 0x05 instead of 0x65) -> MUST be rejected!
  {
    Bytes b = {
        0xA4, 0x78, 0x05, 'e', 'n', 't', 'r',  'y', 0x68, 'M', 'a', 'i',  'n', '.', 'q',  'm', 'l',
        0x65, 't',  'i',  't', 'l', 'e', 0x64, 'T', 'e',  's', 't', 0x66, 'f', 'o', 'r',  'm', 'a',
        't',  0x01, 0x6B, 's', 't', 'u', 'b',  '_', 'f',  'o', 'r', 'm',  'a', 't', 0x01,
    };
    CHECK(!lcn::qt_host::decodeViewMetadata(b.data(), b.size()).ok());
  }

  // Duplicate key -> MUST be rejected!
  {
    Bytes dup;
    appendHead(dup, 5u, 4u);
    appendTstr(dup, "entry");
    appendTstr(dup, "Main.qml");
    appendTstr(dup, "entry");
    appendTstr(dup, "Other.qml");
    appendTstr(dup, "format");
    appendUint(dup, 1u);
    appendTstr(dup, "stub_format");
    appendUint(dup, 1u);
    CHECK(!lcn::qt_host::decodeViewMetadata(dup.data(), dup.size()).ok());
  }

  // Indefinite-length map (0xBF ... 0xFF) -> MUST be rejected!
  {
    Bytes indef = {
        0xBF, 0x65, 'e', 'n', 't', 'r',  'y', 0x68, 'M', 'a', 'i',  'n', '.', 'q',  'm',  'l', 0x65,
        't',  'i',  't', 'l', 'e', 0x64, 'T', 'e',  's', 't', 0x66, 'f', 'o', 'r',  'm',  'a', 't',
        0x01, 0x6B, 's', 't', 'u', 'b',  '_', 'f',  'o', 'r', 'm',  'a', 't', 0x01, 0xFF,
    };
    CHECK(!lcn::qt_host::decodeViewMetadata(indef.data(), indef.size()).ok());
  }

  // Trailing byte -> MUST be rejected!
  {
    Bytes b = encodeMetadataDet("Main.qml", "Test", std::nullopt);
    b.push_back(0x00);
    CHECK(!lcn::qt_host::decodeViewMetadata(b.data(), b.size()).ok());
  }

  // Wrong format version (2) and stub_format > 255 -> MUST be rejected!
  {
    Bytes b1 = encodeMetadataDet("Main.qml", "Test", std::nullopt, 2u, 1u);
    CHECK(!lcn::qt_host::decodeViewMetadata(b1.data(), b1.size()).ok());
    Bytes b2 = encodeMetadataDet("Main.qml", "Test", std::nullopt, 1u, 256u);
    CHECK(!lcn::qt_host::decodeViewMetadata(b2.data(), b2.size()).ok());
  }

  // Exceeds 4096 bytes -> MUST be rejected!
  {
    Bytes big(4097, 0);
    CHECK(!lcn::qt_host::decodeViewMetadata(big.data(), big.size()).ok());
  }
}

void testTitleValidation() {
  // Valid ASCII and multi-byte UTF-8 titles.
  CHECK(lcn::qt_host::validateOneLineTitle("Logos Storage"));
  CHECK(lcn::qt_host::validateOneLineTitle("App \xC3\xA9 \xE2\x9C\x93")); // é ✓
  CHECK(lcn::qt_host::validateOneLineTitle(std::string(64, 'a')));

  // Empty and 65 bytes.
  CHECK(!lcn::qt_host::validateOneLineTitle(""));
  CHECK(!lcn::qt_host::validateOneLineTitle(std::string(65, 'a')));

  // C0 controls including \n, \r, \t, NUL, and DEL (0x7F).
  CHECK(!lcn::qt_host::validateOneLineTitle("Line1\nLine2"));
  CHECK(!lcn::qt_host::validateOneLineTitle("Line1\rLine2"));
  CHECK(!lcn::qt_host::validateOneLineTitle("Col1\tCol2"));
  CHECK(!lcn::qt_host::validateOneLineTitle(std::string_view("a\0b", 3)));
  CHECK(!lcn::qt_host::validateOneLineTitle("a\x1F"
                                            "b"));
  CHECK(!lcn::qt_host::validateOneLineTitle("a\x7F"
                                            "b"));

  // C1 controls (U+0080..U+009F, including NEL U+0085).
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xC2\x80"
                                            "b"));
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xC2\x85"
                                            "b"));
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xC2\x9F"
                                            "b"));

  // Unicode line/paragraph separators U+2028 and U+2029.
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\xA8"
                                            "b"));
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\xA9"
                                            "b"));

  // Bidirectional controls: U+061C, U+200E..U+200F, U+202A..U+202E (RLO), U+2066..U+2069 (LRI).
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xD8\x9C"
                                            "b")); // U+061C
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\x8E"
                                            "b")); // U+200E
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\x8F"
                                            "b")); // U+200F
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\xAA"
                                            "b")); // U+202A
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x80\xAE"
                                            "b")); // U+202E RLO
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x81\xA6"
                                            "b")); // U+2066 LRI
  CHECK(!lcn::qt_host::validateOneLineTitle("a\xE2\x81\xA9"
                                            "b")); // U+2069 PDI

  // Invalid UTF-8: overlong, surrogate U+D800, > U+10FFFF.
  CHECK(!lcn::qt_host::validateOneLineTitle("\xC0\xAF"));
  CHECK(!lcn::qt_host::validateOneLineTitle("\xED\xA0\x80"));
  CHECK(!lcn::qt_host::validateOneLineTitle("\xF4\x90\x80\x80"));
  CHECK(!lcn::qt_host::validateOneLineTitle("\xFF"));

  // Title rules also enforced through decodeViewMetadata.
  Bytes badTitle = encodeMetadataDet("Main.qml", "Bad\xE2\x80\xAEtitle", std::nullopt);
  CHECK(!lcn::qt_host::decodeViewMetadata(badTitle.data(), badTitle.size()).ok());
}

void testRelativePathAndConfig() {
  CHECK(lcn::qt_host::validateRelativePath("Main.qml"));
  CHECK(lcn::qt_host::validateRelativePath("ui/pages/Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath(""));
  CHECK(!lcn::qt_host::validateRelativePath("/Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath("ui/"));
  CHECK(!lcn::qt_host::validateRelativePath("ui//Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath("."));
  CHECK(!lcn::qt_host::validateRelativePath(".."));
  CHECK(!lcn::qt_host::validateRelativePath("ui/../Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath("ui/./Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath("ui\\Main.qml"));
  CHECK(!lcn::qt_host::validateRelativePath(std::string(256, 'a')));

  // qt_view.config valid & invalid.
#if defined(_WIN32)
  const std::string validFolder = "C:/opt/views/sample_view/v1";
  Bytes okCfg = encodeConfig(validFolder);
  auto cr = lcn::qt_host::decodeViewConfig(okCfg.data(), okCfg.size());
  CHECK(cr.ok() && cr.value->resourceFolder == validFolder);

  Bytes okBackslash = encodeConfig("C:\\opt\\views\\sample_view\\v1");
  auto crBs = lcn::qt_host::decodeViewConfig(okBackslash.data(), okBackslash.size());
  CHECK(crBs.ok() && crBs.value->resourceFolder == "C:\\opt\\views\\sample_view\\v1");

  Bytes winRootFwd = encodeConfig("C:/");
  CHECK(!lcn::qt_host::decodeViewConfig(winRootFwd.data(), winRootFwd.size()).ok());
  Bytes winRootBack = encodeConfig("C:\\");
  CHECK(!lcn::qt_host::decodeViewConfig(winRootBack.data(), winRootBack.size()).ok());
  Bytes driveRel = encodeConfig("/opt/views/sample_view/v1");
  CHECK(!lcn::qt_host::decodeViewConfig(driveRel.data(), driveRel.size()).ok());
  Bytes relCfg = encodeConfig("relative/dir");
  CHECK(!lcn::qt_host::decodeViewConfig(relCfg.data(), relCfg.size()).ok());
  Bytes dotdotCfg = encodeConfig("C:/opt/views/../etc");
  CHECK(!lcn::qt_host::decodeViewConfig(dotdotCfg.data(), dotdotCfg.size()).ok());
  Bytes trailSlash = encodeConfig("C:/opt/views/sample/");
  CHECK(!lcn::qt_host::decodeViewConfig(trailSlash.data(), trailSlash.size()).ok());
  Bytes adsPath = encodeConfig("C:/opt/views/sample:stream");
  CHECK(!lcn::qt_host::decodeViewConfig(adsPath.data(), adsPath.size()).ok());
  Bytes trailing = encodeConfig("C:/opt/views/sample");
  trailing.push_back(0x01);
  CHECK(!lcn::qt_host::decodeViewConfig(trailing.data(), trailing.size()).ok());
#else
  const std::string validFolder = "/opt/views/sample_view/v1";
  Bytes okCfg = encodeConfig(validFolder);
  auto cr = lcn::qt_host::decodeViewConfig(okCfg.data(), okCfg.size());
  CHECK(cr.ok() && cr.value->resourceFolder == validFolder);

  Bytes rootCfg = encodeConfig("/");
  CHECK(!lcn::qt_host::decodeViewConfig(rootCfg.data(), rootCfg.size()).ok());
  Bytes relCfg = encodeConfig("relative/dir");
  CHECK(!lcn::qt_host::decodeViewConfig(relCfg.data(), relCfg.size()).ok());
  Bytes dotdotCfg = encodeConfig("/opt/views/../etc");
  CHECK(!lcn::qt_host::decodeViewConfig(dotdotCfg.data(), dotdotCfg.size()).ok());
  Bytes trailSlash = encodeConfig("/opt/views/sample/");
  CHECK(!lcn::qt_host::decodeViewConfig(trailSlash.data(), trailSlash.size()).ok());
  Bytes trailing = encodeConfig("/opt/views/sample");
  trailing.push_back(0x01);
  CHECK(!lcn::qt_host::decodeViewConfig(trailing.data(), trailing.size()).ok());
#endif

  // logos.module_configuration.configuration_input envelope valid & invalid [SPEC CONFIG §6].
  Bytes okEnv = encodeConfigInput(okCfg);
  auto er = lcn::qt_host::decodeViewConfigInput(okEnv.data(), okEnv.size());
  CHECK(er.ok() && er.value->resourceFolder == validFolder);
  // Raw qt_view.config without configuration_input envelope MUST be rejected!
  CHECK(!lcn::qt_host::decodeViewConfigInput(okCfg.data(), okCfg.size()).ok());
  // Wrong commitment_model / hash_profile / hash_suite / schema_root / schema_subtree_root -> versionMismatch
  // [Q2-R1]!
  Bytes badModel = encodeConfigInput(okCfg, "wrong.model");
  auto rModel = lcn::qt_host::decodeViewConfigInput(badModel.data(), badModel.size());
  CHECK(!rModel.ok() && rModel.versionMismatch);

  Bytes badProf = encodeConfigInput(okCfg, "logos.commitment-model.2026-10", "wrong.profile");
  auto rProf = lcn::qt_host::decodeViewConfigInput(badProf.data(), badProf.size());
  CHECK(!rProf.ok() && rProf.versionMismatch);

  Bytes badSuite = encodeConfigInput(okCfg, "logos.commitment-model.2026-10",
                                     "logos.hash-profile.2026-08.choice-index", "wrong.suite");
  auto rSuite = lcn::qt_host::decodeViewConfigInput(badSuite.data(), badSuite.size());
  CHECK(!rSuite.ok() && rSuite.versionMismatch);

  // Mismatched 32-byte schema_root or schema_subtree_root MUST return versionMismatch BEFORE decoding value!
  Bytes wrongSchemaRoot(32u, 0x11);
  Bytes wrongSubtreeRoot(32u, 0x22);
  Bytes bogusValue = {0xFF};
  Bytes badSRoot = encodeConfigInput(bogusValue, "logos.commitment-model.2026-10",
                                     "logos.hash-profile.2026-08.choice-index", "logos.hash-suite.blake3-256",
                                     wrongSchemaRoot);
  auto rSRoot = lcn::qt_host::decodeViewConfigInput(badSRoot.data(), badSRoot.size());
  CHECK(!rSRoot.ok() && rSRoot.versionMismatch);

  Bytes badSubRoot = encodeConfigInput(
      bogusValue, "logos.commitment-model.2026-10", "logos.hash-profile.2026-08.choice-index",
      "logos.hash-suite.blake3-256",
      Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()),
      wrongSubtreeRoot);
  auto rSubRoot = lcn::qt_host::decodeViewConfigInput(badSubRoot.data(), badSubRoot.size());
  CHECK(!rSubRoot.ok() && rSubRoot.versionMismatch);

  // Wrong root length (structural CBOR error, not versionMismatch).
  Bytes shortRoot =
      encodeConfigInput(okCfg, "logos.commitment-model.2026-10", "logos.hash-profile.2026-08.choice-index",
                        "logos.hash-suite.blake3-256", Bytes(31u, 0x11));
  auto rShort = lcn::qt_host::decodeViewConfigInput(shortRoot.data(), shortRoot.size());
  CHECK(!rShort.ok() && !rShort.versionMismatch);
}

} // namespace

int main() {
  testGoldenVectors();
  testKeyOrderAndDeterminismRejections();
  testTitleValidation();
  testRelativePathAndConfig();
  if (g_failures != 0) {
    std::fprintf(stderr, "tst_cbor_min: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("tst_cbor_min: all checks passed\n");
  return 0;
}
