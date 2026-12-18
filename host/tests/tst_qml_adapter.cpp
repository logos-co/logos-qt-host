// tst_qml_adapter.cpp: tests the pure-C forwarding `liblcn_qml_adapter.{so,dylib}` shim bound to
// the host executable's single-image C++ QML adapter [Q2-C1, Q2-C5, Q2-C6, NC3, NC4]:
//   - Unbound shim fails closed (`LOGOS_ERR_MODULE`, "host is not bound");
//   - Real emitted format-1 view stub loads via `dlopen` and forwards init/destroy through shim;
//   - `console.log` inside the mounted view is attributed by `ViewLog` to `"sample_view"` [Q2-C1/NC4];
//   - Duplicate active module init is refused;
//   - Disallowed QML imports (`Qt.labs.folderlistmodel`) & compiled QML (`.qmlc`) are refused [NC3];
//   - Invalid module names return static error; bounded TLS error map handles >70 distinct failures.

#include "QmlAdapter.hpp"
#include "lcn/qml_adapter.h"
#include "lcn/viewstub.h"
#include "lcn_qml_adapter_host.h"

#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <mutex>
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
        std::fprintf(stderr, "FAIL [tst_qml_adapter.cpp:%d]: %s\n", line, expr);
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

void appendBstr(Bytes& out, const Bytes& b)
{
    appendHead(out, 2u, b.size());
    out.insert(out.end(), b.begin(), b.end());
}

Bytes encodeConfig(std::string_view folder)
{
    Bytes val;
    appendHead(val, 5u, 1u);
    appendTstr(val, "resource_folder");
    appendTstr(val, folder);

    Bytes b;
    appendHead(b, 5u, 3u);
    appendTstr(b, "value");
    appendBstr(b, val);
    appendTstr(b, "value_revision");
    appendUint(b, 1u);
    appendTstr(b, "schema_commitment");
    appendHead(b, 5u, 5u);
    appendTstr(b, "hash_suite");
    appendTstr(b, "logos.hash-suite.blake3-256");
    appendTstr(b, "schema_root");
    appendBstr(b, Bytes(32u, 0x11));
    appendTstr(b, "hash_profile");
    appendTstr(b, "logos.hash-profile.2026-08.choice-index");
    appendTstr(b, "commitment_model");
    appendTstr(b, "logos.commitment-model.2026-10");
    appendTstr(b, "schema_subtree_root");
    appendBstr(b, Bytes(32u, 0x22));
    return b;
}

Bytes encodeViewCbor(std::string_view entry, std::string_view title)
{
    Bytes b;
    appendHead(b, 5u, 4u);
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

void writeBytes(const fs::path& p, const Bytes& data)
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

std::mutex g_logMu;
std::vector<std::string> g_capturedLogs;

void captureQtLog(QtMsgType /*type*/, const QMessageLogContext& ctx, const QString& msg)
{
    std::lock_guard<std::mutex> lock(g_logMu);
    const char* cat = (ctx.category != nullptr) ? ctx.category : "default";
    g_capturedLogs.push_back(std::string(cat) + ": " + msg.toStdString());
}

struct MountRecord {
    int mountCount = 0;
    int withdrawCount = 0;
    std::string lastModule;
    std::string lastTitle;
    void* lastEngine = nullptr;
    void* lastRoot = nullptr;
};

void onMountHook(void* user, const lcn_view_surface_info_t* info)
{
    auto* rec = static_cast<MountRecord*>(user);
    rec->mountCount++;
    rec->lastModule = info->module_name ? info->module_name : "";
    rec->lastTitle = info->title ? info->title : "";
    rec->lastEngine = info->qml_engine;
    rec->lastRoot = info->root_object;
}

void onWithdrawHook(void* user, const lcn_view_surface_info_t* info)
{
    auto* rec = static_cast<MountRecord*>(user);
    rec->withdrawCount++;
    CHECK(info->module_name != nullptr && rec->lastModule == info->module_name);
}

}  // namespace

int main(int argc, char** argv)
{
    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst-qml-adapter");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
#if defined(__linux__)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#endif

    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));

  // Install our log sink BEFORE installViewLog() so ViewLog forwards formatted view lines to it.
    qInstallMessageHandler(&captureQtLog);
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    lcn::qt::sandbox::installCombinedShortcutMatcher();
    lcn::qt::sandbox::refuseViewWindows();

  // 1. Load pure-C forwarding `liblcn_qml_adapter` shim and verify unbound fail-closed [Q2-C1].
    void* shim = ::dlopen(LCN_TEST_ADAPTER_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(shim != nullptr);
    if (!shim) {
        std::fprintf(stderr, "dlopen %s failed: %s\n", LCN_TEST_ADAPTER_PATH, ::dlerror());
        return 1;
    }

    using BindFn = int (*)(const lcn_qml_adapter_host_vtable_t*);
    using UnbindFn = void (*)();
    lcn_qml_adapter_init_fn shimInit = nullptr;
    BindFn bindFn = nullptr;
    UnbindFn unbindFn = nullptr;
    {
        void* s1 = ::dlsym(shim, "lcn_qml_adapter_init");
        void* s2 = ::dlsym(shim, "lcn_qml_adapter_bind_host");
        void* s3 = ::dlsym(shim, "lcn_qml_adapter_unbind_host");
        CHECK(s1 != nullptr && s2 != nullptr && s3 != nullptr);
        if (!s1 || !s2 || !s3) return 1;
        std::memcpy(&shimInit, &s1, sizeof(shimInit));
        std::memcpy(&bindFn, &s2, sizeof(bindFn));
        std::memcpy(&unbindFn, &s3, sizeof(unbindFn));
    }

    {
        logos_module_context_t* ctx = nullptr;
        logos_module_init_input_t in{};
        in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
        in.struct_size = sizeof(in);
        const logos_result_t r = shimInit(&in, &ctx, "sample_view");
        CHECK(r.code == LOGOS_ERR_MODULE);
        CHECK(r.message != nullptr && std::strstr(r.message, "host is not bound") != nullptr);
        CHECK(ctx == nullptr);
    }

  // Bind single-image host implementation into shim; second bind must be refused.
    lcn::qt_host::AdapterHostConfig cfg{};
    const auto* vt = lcn::qt_host::initQmlAdapterHost(cfg);
    CHECK(bindFn(vt) == 0);
    CHECK(bindFn(vt) == -1);

    MountRecord rec{};
    CHECK(lcn::qt_host::registerAdapterSurfaceHooks(&onMountHook, &onWithdrawHook, &rec) == 0);

  // Create temp dir for emitted view stub and view folders.
    char tmpl[] = "/tmp/lcn_qml_adapter_test_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path tmpRoot = fs::canonical(rawTmp);

  // 2. Emit a REAL format-1 view stub for `sample_view` and dlopen it!
    std::uint8_t stubBuf[LCN_VS_MAX_SIZE];
    std::size_t stubLen = 0;
    char stubErr[256] = "";
    const lcn_vs_platform plat = lcn_vs_host_platform();
    CHECK(plat != LCN_VS_NO_PLATFORM);
    CHECK(
        lcn_vs_emit("sample_view", LCN_VS_FORMAT_1, plat, stubBuf, sizeof(stubBuf), &stubLen, stubErr, sizeof(stubErr))
        == 0);
#if defined(__APPLE__)
    const fs::path stubPath = tmpRoot / "libsample_view.view.dylib";
#else
    const fs::path stubPath = tmpRoot / "libsample_view.view.so";
#endif
    writeBytes(stubPath, Bytes(stubBuf, stubBuf + stubLen));

    void* stubHandle = ::dlopen(stubPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    CHECK(stubHandle != nullptr);
    if (!stubHandle) {
        std::fprintf(stderr, "dlopen stub %s failed: %s\n", stubPath.c_str(), ::dlerror());
        return 1;
    }

    using StubInitFn = logos_result_t (*)(const logos_module_init_input_t*, logos_module_context_t**);
    using StubDestroyFn = void (*)(logos_module_context_t*);
    StubInitFn stubInit = nullptr;
    StubDestroyFn stubDestroy = nullptr;
    {
        void* p1 = ::dlsym(stubHandle, "logos_sample_view_MODULE_init");
        void* p2 = ::dlsym(stubHandle, "logos_sample_view_MODULE_destroy");
        CHECK(p1 != nullptr && p2 != nullptr);
        if (!p1 || !p2) return 1;
        std::memcpy(&stubInit, &p1, sizeof(stubInit));
        std::memcpy(&stubDestroy, &p2, sizeof(stubDestroy));
    }

  // 3. Valid view load through real stub -> shim -> single-image host adapter + ViewLog [Q2-C1/NC4].
    const fs::path goodDir = tmpRoot / "good_view";
    writeBytes(goodDir / "view.cbor", encodeViewCbor("Main.qml", "Sample View"));
    writeText(goodDir / "Main.qml",
        "import QtQuick\n"
        "Item {\n"
        "  width: 100; height: 100\n"
        "  Component.onCompleted: console.log(\"hello-from-sample-view\")\n"
        "}\n");

    const Bytes goodCfg = encodeConfig(goodDir.string());
    logos_module_init_input_t in{};
    in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    in.struct_size = sizeof(in);
    in.configuration_cbor = goodCfg.data();
    in.configuration_cbor_len = goodCfg.size();

    logos_module_context_t* viewCtx = nullptr;
    {
        const logos_result_t r = stubInit(&in, &viewCtx);
        CHECK(r.code == LOGOS_OK);
        CHECK(viewCtx != nullptr);
        CHECK(rec.mountCount == 1);
        CHECK(rec.lastModule == "sample_view");
        CHECK(rec.lastTitle == "Sample View");
        CHECK(rec.lastEngine != nullptr && rec.lastRoot != nullptr);
    }

    // Verify ViewLog attributed the view's console.log to `"sample_view"` under single-image LcnQt::guard [Q2-C1/NC4]!
    {
        std::lock_guard<std::mutex> lock(g_logMu);
        bool foundAttributed = false;
        for (const std::string& line : g_capturedLogs) {
            if (line.find("\"sample_view\"") != std::string::npos
                && line.find("hello-from-sample-view") != std::string::npos) {
                foundAttributed = true;
                break;
            }
        }
        CHECK(foundAttributed);
        if (!foundAttributed) {
            std::fprintf(stderr, "Captured logs (%zu):\n", g_capturedLogs.size());
            for (const std::string& line : g_capturedLogs) {
                std::fprintf(stderr, "  %s\n", line.c_str());
            }
        }
    }

    // Duplicate active module init MUST be refused [Q2-C6].
    {
        logos_module_context_t* dupCtx = nullptr;
        const logos_result_t r = stubInit(&in, &dupCtx);
        CHECK(r.code == LOGOS_ERR_MODULE);
        CHECK(dupCtx == nullptr);
    }

    // Destroy cleanly and verify synchronous onWithdraw.
    stubDestroy(viewCtx);
    viewCtx = nullptr;
    CHECK(rec.withdrawCount == 1);

    // Re-init after destroy succeeds!
    {
        const logos_result_t r = stubInit(&in, &viewCtx);
        CHECK(r.code == LOGOS_OK && viewCtx != nullptr);
        stubDestroy(viewCtx);
        viewCtx = nullptr;
        CHECK(rec.mountCount == 2 && rec.withdrawCount == 2);
    }

    // 4. Disallowed QML import (`Qt.labs.folderlistmodel`) MUST be refused [NC3].
    {
        const fs::path badImpDir = tmpRoot / "bad_import_view";
        writeBytes(badImpDir / "view.cbor", encodeViewCbor("Main.qml", "Bad Import"));
        writeText(badImpDir / "Main.qml",
            "import QtQuick\n"
            "import Qt.labs.folderlistmodel\n"
            "Item { FolderListModel {} }\n");
        const Bytes badCfg = encodeConfig(badImpDir.string());
        logos_module_init_input_t badIn = in;
        badIn.configuration_cbor = badCfg.data();
        badIn.configuration_cbor_len = badCfg.size();
        logos_module_context_t* badCtx = nullptr;
        const logos_result_t r = stubInit(&badIn, &badCtx);
        CHECK(r.code != LOGOS_OK);
        CHECK(badCtx == nullptr);
    }

    // 5. Compiled QML (`.qmlc`) in resource_folder MUST be refused before engine creation [NC3].
    {
        const fs::path qmlcDir = tmpRoot / "bad_qmlc_view";
        writeBytes(qmlcDir / "view.cbor", encodeViewCbor("Main.qml", "Bad QMLC"));
        writeText(qmlcDir / "Main.qml", "import QtQuick\nItem {}\n");
        writeText(qmlcDir / "Main.qmlc", "fake compiled qml");
        const Bytes badCfg = encodeConfig(qmlcDir.string());
        logos_module_init_input_t badIn = in;
        badIn.configuration_cbor = badCfg.data();
        badIn.configuration_cbor_len = badCfg.size();
        logos_module_context_t* badCtx = nullptr;
        const logos_result_t r = stubInit(&badIn, &badCtx);
        CHECK(r.code == LOGOS_ERR_MODULE);
        CHECK(badCtx == nullptr);
        CHECK(r.message != nullptr && std::strstr(r.message, "resource check refused") != nullptr);
    }

    // 6. Invalid module names + bounded TLS diagnostic map (>70 distinct failed module names) [Q2-C6].
    {
        logos_module_context_t* c = nullptr;
        CHECK(shimInit(&in, &c, nullptr).code == LOGOS_ERR_INVALID_PARAMS);
        CHECK(shimInit(&in, &c, "logos_system").code == LOGOS_ERR_INVALID_PARAMS);
        CHECK(shimInit(&in, &c, "BadUpper").code == LOGOS_ERR_INVALID_PARAMS);
        CHECK(shimInit(&in, &c, "a_call_b").code == LOGOS_ERR_INVALID_PARAMS);

        logos_module_init_input_t emptyIn{};
        emptyIn.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
        emptyIn.struct_size = sizeof(emptyIn);
        for (int i = 0; i < 80; ++i) {
            const std::string m = "mod_" + std::to_string(i);
            const logos_result_t r = shimInit(&emptyIn, &c, m.c_str());
            CHECK(r.code == LOGOS_ERR_INVALID_PARAMS);
            CHECK(r.message != nullptr && std::strlen(r.message) > 0u);
        }
    }

    unbindFn();
    lcn::qt_host::resetQmlAdapterHostForTesting();

    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_qml_adapter: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_qml_adapter: all checks passed\n");
    return 0;
}
