#include <lcn/view_kit/CborWriter.hpp>

#include "CborMin.hpp"
#include "QtViewConfigRoots.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void testViewMetadataRoundTrip()
{
    lcn::qt_host::ViewMetadata meta;
    meta.format = 1u;
    meta.entry = "Main.qml";
    meta.title = "Sample View";
    meta.icon = std::string("icons/app.png");
    meta.stubFormat = 1u;

    lcn::view_kit::Bytes bytes;
    std::string err;
    expect(lcn::view_kit::encodeViewMetadata(meta, bytes, err), "encodeViewMetadata with icon");
    expect(!bytes.empty() && bytes.size() <= lcn::qt_host::kMaxViewCborBytes, "view.cbor bounded");

    // Verify strict RFC 8949 §4.2.1 raw wire key order: "icon" < "entry" < "title" < "format" < "stub_format".
    lcn::view_kit::CborNode tree;
    expect(lcn::view_kit::decodeCborTree(bytes.data(), bytes.size(), tree, err), "decodeCborTree on view.cbor");
    expect(tree.kind == lcn::view_kit::CborNode::Kind::Map && tree.map.size() == 5u, "view.cbor has 5 keys");
    if (tree.map.size() == 5u) {
        expect(tree.map[0].first.text == "icon", "key[0] == icon");
        expect(tree.map[1].first.text == "entry", "key[1] == entry");
        expect(tree.map[2].first.text == "title", "key[2] == title");
        expect(tree.map[3].first.text == "format", "key[3] == format");
        expect(tree.map[4].first.text == "stub_format", "key[4] == stub_format");
    }

    const auto dec = lcn::qt_host::decodeViewMetadata(bytes.data(), bytes.size());
    expect(dec.ok(), "decodeViewMetadata ok");
    if (dec.ok()) {
        expect(dec.value->format == 1u, "format == 1");
        expect(dec.value->entry == "Main.qml", "entry == Main.qml");
        expect(dec.value->title == "Sample View", "title matches");
        expect(dec.value->icon.has_value() && *dec.value->icon == "icons/app.png", "icon matches");
        expect(dec.value->stubFormat == 1u, "stubFormat == 1");
    }

    // Without icon.
    meta.icon.reset();
    expect(lcn::view_kit::encodeViewMetadata(meta, bytes, err), "encodeViewMetadata without icon");
    const auto dec2 = lcn::qt_host::decodeViewMetadata(bytes.data(), bytes.size());
    expect(dec2.ok() && !dec2.value->icon.has_value(), "decode without icon ok");

    // Invalid entry / title / format rejected.
    meta.entry = "../escape.qml";
    expect(!lcn::view_kit::encodeViewMetadata(meta, bytes, err), "reject .. in entry");
    meta.entry = "Main.js";
    expect(!lcn::view_kit::encodeViewMetadata(meta, bytes, err), "reject non-.qml entry");
    meta.entry = "Main.qml";
    meta.title = "Line1\nLine2";
    expect(!lcn::view_kit::encodeViewMetadata(meta, bytes, err), "reject multiline title");
    meta.title = "Bidi\xE2\x80\xAEtitle";
    expect(!lcn::view_kit::encodeViewMetadata(meta, bytes, err), "reject bidi title");
}

void testConfigDeclAndInput()
{
    lcn::view_kit::Bytes declBytes;
    std::string err;
    const std::string doc = "qt_view.config = {\n  resource_folder: tstr .size (1..4096),\n}\n";
    expect(lcn::view_kit::encodeViewConfigDeclaration(doc, declBytes, err), "encodeViewConfigDeclaration ok");

    // Verify 5-key schema_commitment inside configuration_declaration [Q5-C1].
    lcn::view_kit::CborNode declTree;
    expect(lcn::view_kit::decodeCborTree(declBytes.data(), declBytes.size(), declTree, err), "decode declTree");
    const auto* schema = declTree.lookup("schema");
    expect(schema != nullptr && schema->kind == lcn::view_kit::CborNode::Kind::Map, "decl has schema map");
    expect(declTree.lookup("default_value") == nullptr, "decl has NO default_value");
    if (schema != nullptr) {
        expect(schema->lookup("live_reconfiguration") == nullptr, "decl has NO live_reconfiguration");
        const auto* cm = schema->lookup("schema_commitment");
        expect(cm != nullptr && cm->map.size() == 5u, "config-decl schema_commitment has 5 keys");
        if (cm != nullptr) {
            expect(cm->lookup("commitment_model")->text == lcn::qt_host::kQtViewConfigCommitmentModel,
                "commitment_model matches Q5-C1");
            expect(cm->lookup("hash_profile")->text == lcn::qt_host::kQtViewConfigHashProfile,
                "hash_profile matches Q5-C1");
            expect(cm->lookup("hash_suite")->text == lcn::qt_host::kQtViewConfigHashSuite, "hash_suite matches Q5-C1");
            expect(cm->lookup("schema_root")->bytes.size() == 32u, "schema_root 32 bytes");
            expect(cm->lookup("schema_subtree_root")->bytes.size() == 32u, "schema_subtree_root 32 bytes");
        }
    }

    // Verify configuration_input round-trips through host's CborMin::decodeViewConfigInput.
    lcn::view_kit::Bytes inputBytes;
    expect(
        lcn::view_kit::encodeViewConfigInput("/opt/views/demo_view", 7u, inputBytes, err), "encodeViewConfigInput ok");
    const auto decoded = lcn::qt_host::decodeViewConfigInput(inputBytes.data(), inputBytes.size());
    expect(decoded.ok() && decoded.value->resourceFolder == "/opt/views/demo_view", "decodeViewConfigInput round-trip");
}

}  // namespace

int main()
{
    testViewMetadataRoundTrip();
    testConfigDeclAndInput();
    if (g_failures > 0) {
        std::fprintf(stderr, "tst_cbor_writer: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_cbor_writer: PASS\n");
    return 0;
}
