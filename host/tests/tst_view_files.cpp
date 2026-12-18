// tst_view_files.cpp: tests for safe `openat(..., O_NOFOLLOW)` resource_folder containment,
// `view.cbor` loading, `entry` verification, and PNG `icon` signature + IHDR bounds [Q2-C2, NC2].

#include "ViewFiles.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_view_files.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

void appendHead(Bytes& out, std::uint8_t major, std::uint64_t val)
{
    const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
    if (val < 24u) {
        out.push_back(static_cast<std::uint8_t>(m | val));
    } else if (val <= 0xFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 24u));
        out.push_back(static_cast<std::uint8_t>(val));
    } else {
        out.push_back(static_cast<std::uint8_t>(m | 25u));
        out.push_back(static_cast<std::uint8_t>(val >> 8));
        out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
    }
}

void appendTstr(Bytes& out, std::string_view s)
{
    appendHead(out, 3u, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void appendUint(Bytes& out, std::uint64_t v) { appendHead(out, 0u, v); }

Bytes makeViewCbor(std::string_view entry, std::string_view title, std::optional<std::string_view> icon)
{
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
    appendUint(b, 1u);
    appendTstr(b, "stub_format");
    appendUint(b, 1u);
    return b;
}

Bytes makePngHeader(std::uint32_t w, std::uint32_t h)
{
    Bytes b = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R'};
    auto pushBe32 = [&](std::uint32_t v) {
        b.push_back(static_cast<std::uint8_t>(v >> 24));
        b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        b.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    };
    pushBe32(w);
    pushBe32(h);
  // Rest of 13-byte IHDR (bit depth, color type, comp, filter, interlace) + dummy CRC.
    for (int i = 0; i < 9; ++i) b.push_back(0);
    return b;
}

void writeFile(const fs::path& p, const Bytes& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void writeText(const fs::path& p, std::string_view s)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(s.data(), static_cast<std::streamsize>(s.size()));
}

}  // namespace

int main()
{
    char tmpl[] = "/tmp/lcn_view_files_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path root = fs::canonical(rawTmp);

  // Outside secret file that symlinks try to escape to.
    const fs::path outside = root / "outside";
    fs::create_directories(outside);
    writeText(outside / "secret.qml", "import QtQuick\nItem {}\n");
    writeFile(outside / "secret.png", makePngHeader(32, 32));

  // 1. Valid view folder with nested entry + valid PNG icon.
    {
        const fs::path v = root / "valid";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("ui/Main.qml", "Valid View", "assets/icon.png"));
        writeText(v / "ui/Main.qml", "import QtQuick\nItem {}\n");
        writeFile(v / "assets/icon.png", makePngHeader(64, 64));

        auto r = lcn::qt_host::validateViewResourceFolder(v.string());
        CHECK(r.ok());
        if (r.ok()) {
            CHECK(r.value->canonicalResourceFolder == v.string());
            CHECK(r.value->entryAbsPath == (v / "ui/Main.qml").string());
            CHECK(r.value->iconAbsPath.has_value() && *r.value->iconAbsPath == (v / "assets/icon.png").string());
            CHECK(r.value->iconWidth == 64u && r.value->iconHeight == 64u);
            CHECK(r.value->metadata.title == "Valid View");
        }

    // Non-canonical symlink to valid dir MUST be rejected.
        const fs::path symDir = root / "valid_link";
        fs::create_directory_symlink(v, symDir);
        CHECK(!lcn::qt_host::validateViewResourceFolder(symDir.string()).ok());
    }

  // 2. Symlink entry (leaf) MUST be rejected [Q2-C2, NC2].
    {
        const fs::path v = root / "sym_entry_leaf";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Sym Entry", std::nullopt));
        fs::create_symlink(outside / "secret.qml", v / "Main.qml");
        auto r = lcn::qt_host::validateViewResourceFolder(v.string());
        CHECK(!r.ok());
    }

  // 3. Symlink entry (intermediate directory) MUST be rejected [Q2-C2, NC2].
    {
        const fs::path v = root / "sym_entry_dir";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("sub/secret.qml", "Sym Dir", std::nullopt));
        fs::create_directory_symlink(outside, v / "sub");
        auto r = lcn::qt_host::validateViewResourceFolder(v.string());
        CHECK(!r.ok());
    }

  // 4. Symlink view.cbor MUST be rejected.
    {
        const fs::path v = root / "sym_cbor";
        fs::create_directories(v);
        writeFile(outside / "view.cbor", makeViewCbor("Main.qml", "Sym Cbor", std::nullopt));
        fs::create_symlink(outside / "view.cbor", v / "view.cbor");
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }

  // 5. Symlink icon (leaf and intermediate dir) MUST be rejected [Q2-C2].
    {
        const fs::path v = root / "sym_icon";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Sym Icon", "icon.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        fs::create_symlink(outside / "secret.png", v / "icon.png");
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }
    {
        const fs::path v = root / "sym_icon_dir";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Sym Icon Dir", "assets/secret.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        fs::create_directory_symlink(outside, v / "assets");
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }

  // 6. Bad PNG icons: wrong signature, 0 width, 1025 height, > 256 KiB.
    {
        const fs::path v = root / "bad_png_sig";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Bad Sig", "icon.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        writeText(v / "icon.png", "GIF89a........................");
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }
    {
        const fs::path v = root / "bad_png_zero";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Zero Dim", "icon.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        writeFile(v / "icon.png", makePngHeader(0, 32));
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }
    {
        const fs::path v = root / "bad_png_huge";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Huge Dim", "icon.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        writeFile(v / "icon.png", makePngHeader(32, 1025));
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }
    {
        const fs::path v = root / "bad_png_size";
        fs::create_directories(v);
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Huge File", "icon.png"));
        writeText(v / "Main.qml", "import QtQuick\nItem {}\n");
        Bytes huge = makePngHeader(32, 32);
        huge.resize(lcn::qt_host::kMaxViewIconBytes + 1u, 0);
        writeFile(v / "icon.png", huge);
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }

  // 7. Directory at entry path MUST be rejected (S_ISREG required).
    {
        const fs::path v = root / "dir_entry";
        fs::create_directories(v / "Main.qml");
        writeFile(v / "view.cbor", makeViewCbor("Main.qml", "Dir Entry", std::nullopt));
        CHECK(!lcn::qt_host::validateViewResourceFolder(v.string()).ok());
    }

    std::error_code ec;
    fs::remove_all(root, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_view_files: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_view_files: all checks passed\n");
    return 0;
}
