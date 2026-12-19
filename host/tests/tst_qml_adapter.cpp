// tst_qml_adapter.cpp: tests the pure-C forwarding `liblcn_qml_adapter.{so,dylib}` shim bound to
// the host executable's single-image C++ QML adapter [Q2-C1, Q2-C5, Q2-C6, NC3, NC4]:
//   - Unbound shim fails closed (`LOGOS_ERR_MODULE`, "host is not bound");
//   - Real emitted format-1 view stub loads via `dlopen` and forwards init/destroy through shim;
//   - `console.log` inside the mounted view is attributed by `ViewLog` to `"sample_view"` [Q2-C1/NC4];
//   - Duplicate active module init is refused;
//   - Disallowed QML imports (`Qt.labs.folderlistmodel`) & compiled QML (`.qmlc`) are refused [NC3];
//   - Invalid module names return static error; bounded TLS error map handles >70 distinct failures.

#include "CborMin.hpp"
#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"
#include "lcn/qml_adapter.h"
#include "lcn/viewstub.h"
#include "lcn_qml_adapter_host.h"

#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QGuiApplication>
#include <QObject>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char *expr, int line) {
  if (!cond) {
    ++g_failures;
    std::fprintf(stderr, "FAIL [tst_qml_adapter.cpp:%d]: %s\n", line, expr);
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
  } else {
    out.push_back(static_cast<std::uint8_t>(m | 25u));
    out.push_back(static_cast<std::uint8_t>(val >> 8));
    out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
  }
}

void appendTstr(Bytes &out, std::string_view s) {
  appendHead(out, 3u, s.size());
  out.insert(out.end(), s.begin(), s.end());
}

void appendUint(Bytes &out, std::uint64_t v) { appendHead(out, 0u, v); }

void appendBstr(Bytes &out, const Bytes &b) {
  appendHead(out, 2u, b.size());
  out.insert(out.end(), b.begin(), b.end());
}

Bytes encodeConfig(std::string_view folder,
                   Bytes schemaRoot = Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(),
                                            lcn::qt_host::kQtViewConfigSchemaRoot.end()),
                   Bytes subtreeRoot = Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(),
                                             lcn::qt_host::kQtViewConfigSubtreeRoot.end())) {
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
  appendBstr(b, schemaRoot);
  appendTstr(b, "hash_profile");
  appendTstr(b, "logos.hash-profile.2026-08.choice-index");
  appendTstr(b, "commitment_model");
  appendTstr(b, "logos.commitment-model.2026-10");
  appendTstr(b, "schema_subtree_root");
  appendBstr(b, subtreeRoot);
  return b;
}

Bytes encodeViewCbor(std::string_view entry, std::string_view title) {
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

void writeBytes(const fs::path &p, const Bytes &data) {
  fs::create_directories(p.parent_path());
  std::ofstream os(p, std::ios::binary | std::ios::trunc);
  os.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

void writeText(const fs::path &p, std::string_view s) {
  fs::create_directories(p.parent_path());
  std::ofstream os(p, std::ios::binary | std::ios::trunc);
  os.write(s.data(), static_cast<std::streamsize>(s.size()));
}

std::mutex g_logMu;
std::vector<std::string> g_capturedLogs;

void captureQtLog(QtMsgType /*type*/, const QMessageLogContext &ctx, const QString &msg) {
  std::lock_guard<std::mutex> lock(g_logMu);
  const char *cat = (ctx.category != nullptr) ? ctx.category : "default";
  g_capturedLogs.push_back(std::string(cat) + ": " + msg.toStdString());
}

struct MountRecord {
  int mountCount = 0;
  int withdrawCount = 0;
  std::string lastModule;
  std::string lastTitle;
  void *lastEngine = nullptr;
  void *lastRoot = nullptr;
};

void onMountHook(void *user, const lcn_view_surface_info_t *info) {
  auto *rec = static_cast<MountRecord *>(user);
  rec->mountCount++;
  rec->lastModule = info->module_name ? info->module_name : "";
  rec->lastTitle = info->title ? info->title : "";
  rec->lastEngine = info->qml_engine;
  rec->lastRoot = info->root_object;
}

void onWithdrawHook(void *user, const lcn_view_surface_info_t *info) {
  auto *rec = static_cast<MountRecord *>(user);
  rec->withdrawCount++;
  CHECK(info->module_name != nullptr && rec->lastModule == info->module_name);
}

} // namespace

int main(int argc, char **argv) {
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
  lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
  lcn::qt::sandbox::refuseViewWindows();

  // 1. Load pure-C forwarding `lcn_qml_adapter` shim and verify unbound fail-closed [Q2-C1].
  using BindFn = int (*)(const lcn_qml_adapter_host_vtable_t *);
  using UnbindFn = void (*)();
  lcn_qml_adapter_init_fn shimInit = nullptr;
  BindFn bindFn = nullptr;
  UnbindFn unbindFn = nullptr;
#if defined(_WIN32)
  std::string adapterPath;
  if (const char *envAdapter = std::getenv("LCN_TEST_ADAPTER_PATH"); envAdapter != nullptr && envAdapter[0] != '\0') {
    adapterPath = envAdapter;
  } else {
    std::wstring wexe(32768u, L'\0');
    const DWORD n = ::GetModuleFileNameW(nullptr, wexe.data(), static_cast<DWORD>(wexe.size()));
    if (n > 0 && n < wexe.size()) {
      wexe.resize(n);
      const fs::path exeDir = fs::path(wexe).parent_path();
      const fs::path rel = exeDir.parent_path() / "libexec" / "lcn-qt-host" / "lcn_qml_adapter.dll";
      if (fs::exists(rel)) adapterPath = rel.string();
    }
    if (adapterPath.empty()) adapterPath = LCN_TEST_ADAPTER_PATH;
  }
  HMODULE shim = ::LoadLibraryExA(adapterPath.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  CHECK(shim != nullptr);
  if (!shim) {
    std::fprintf(stderr, "LoadLibraryExA %s failed: %lu\n", adapterPath.c_str(),
                 static_cast<unsigned long>(::GetLastError()));
    return 1;
  }
  {
    void *s1 = reinterpret_cast<void *>(::GetProcAddress(shim, "lcn_qml_adapter_init"));
    void *s2 = reinterpret_cast<void *>(::GetProcAddress(shim, "lcn_qml_adapter_bind_host"));
    void *s3 = reinterpret_cast<void *>(::GetProcAddress(shim, "lcn_qml_adapter_unbind_host"));
    CHECK(s1 != nullptr && s2 != nullptr && s3 != nullptr);
    if (!s1 || !s2 || !s3) return 1;
    std::memcpy(&shimInit, &s1, sizeof(shimInit));
    std::memcpy(&bindFn, &s2, sizeof(bindFn));
    std::memcpy(&unbindFn, &s3, sizeof(unbindFn));
  }
#else
  void *shim = ::dlopen(LCN_TEST_ADAPTER_PATH, RTLD_NOW | RTLD_LOCAL);
  CHECK(shim != nullptr);
  if (!shim) {
    std::fprintf(stderr, "dlopen %s failed: %s\n", LCN_TEST_ADAPTER_PATH, ::dlerror());
    return 1;
  }
  {
    void *s1 = ::dlsym(shim, "lcn_qml_adapter_init");
    void *s2 = ::dlsym(shim, "lcn_qml_adapter_bind_host");
    void *s3 = ::dlsym(shim, "lcn_qml_adapter_unbind_host");
    CHECK(s1 != nullptr && s2 != nullptr && s3 != nullptr);
    if (!s1 || !s2 || !s3) return 1;
    std::memcpy(&shimInit, &s1, sizeof(shimInit));
    std::memcpy(&bindFn, &s2, sizeof(bindFn));
    std::memcpy(&unbindFn, &s3, sizeof(unbindFn));
  }
#endif

  {
    logos_module_context_t *ctx = nullptr;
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
  const auto *vt = lcn::qt_host::initQmlAdapterHost(cfg);
  CHECK(bindFn(vt) == 0);
  CHECK(bindFn(vt) == -1);

  MountRecord rec{};
  CHECK(lcn::qt_host::registerAdapterSurfaceHooks(&onMountHook, &onWithdrawHook, &rec) == 0);

  // Create temp dir for emitted view stub and view folders.
#if defined(_WIN32)
  const fs::path tmpBase = fs::temp_directory_path() / ("lcn_qml_adapter_test_" + std::to_string(::_getpid()));
  {
    std::error_code rmEc;
    fs::remove_all(tmpBase, rmEc);
    fs::create_directories(tmpBase);
  }
  const fs::path tmpRoot = fs::canonical(tmpBase);
#else
  char tmpl[] = "/tmp/lcn_qml_adapter_test_XXXXXX";
  char *rawTmp = ::mkdtemp(tmpl);
  CHECK(rawTmp != nullptr);
  if (!rawTmp) return 1;
  const fs::path tmpRoot = fs::canonical(rawTmp);
#endif

  // 2. Emit a REAL format-1 view stub for `sample_view` and load it!
  std::uint8_t stubBuf[LCN_VS_MAX_SIZE];
  std::size_t stubLen = 0;
  char stubErr[256] = "";
  const lcn_vs_platform plat = lcn_vs_host_platform();
  CHECK(plat != LCN_VS_NO_PLATFORM);
  CHECK(lcn_vs_emit("sample_view", LCN_VS_FORMAT_1, plat, stubBuf, sizeof(stubBuf), &stubLen, stubErr,
                    sizeof(stubErr)) == 0);
#if defined(_WIN32)
  const fs::path stubPath = tmpRoot / "libsample_view.view.dll";
#elif defined(__APPLE__)
  const fs::path stubPath = tmpRoot / "libsample_view.view.dylib";
#else
  const fs::path stubPath = tmpRoot / "libsample_view.view.so";
#endif
  writeBytes(stubPath, Bytes(stubBuf, stubBuf + stubLen));

  using StubInitFn = logos_result_t (*)(const logos_module_init_input_t *, logos_module_context_t **);
  using StubDestroyFn = void (*)(logos_module_context_t *);
  StubInitFn stubInit = nullptr;
  StubDestroyFn stubDestroy = nullptr;
#if defined(_WIN32)
  HMODULE stubHandle = ::LoadLibraryW(stubPath.c_str());
  CHECK(stubHandle != nullptr);
  if (!stubHandle) {
    std::fprintf(stderr, "LoadLibraryW stub %s failed: %lu\n", stubPath.string().c_str(),
                 static_cast<unsigned long>(::GetLastError()));
    return 1;
  }
  {
    void *p1 = reinterpret_cast<void *>(::GetProcAddress(stubHandle, "logos_sample_view_MODULE_init"));
    void *p2 = reinterpret_cast<void *>(::GetProcAddress(stubHandle, "logos_sample_view_MODULE_destroy"));
    CHECK(p1 != nullptr && p2 != nullptr);
    if (!p1 || !p2) return 1;
    std::memcpy(&stubInit, &p1, sizeof(stubInit));
    std::memcpy(&stubDestroy, &p2, sizeof(stubDestroy));
  }
#else
  void *stubHandle = ::dlopen(stubPath.c_str(), RTLD_NOW | RTLD_LOCAL);
  CHECK(stubHandle != nullptr);
  if (!stubHandle) {
    std::fprintf(stderr, "dlopen stub %s failed: %s\n", stubPath.c_str(), ::dlerror());
    return 1;
  }
  {
    void *p1 = ::dlsym(stubHandle, "logos_sample_view_MODULE_init");
    void *p2 = ::dlsym(stubHandle, "logos_sample_view_MODULE_destroy");
    CHECK(p1 != nullptr && p2 != nullptr);
    if (!p1 || !p2) return 1;
    std::memcpy(&stubInit, &p1, sizeof(stubInit));
    std::memcpy(&stubDestroy, &p2, sizeof(stubDestroy));
  }
#endif

  // 3. Valid view load through real stub -> shim -> single-image host adapter + ViewLog [Q2-C1/NC4].
  const fs::path goodDir = tmpRoot / "good_view";
  writeBytes(goodDir / "view.cbor", encodeViewCbor("Main.qml", "Sample View"));
  writeText(goodDir / "Main.qml", "import QtQuick\n"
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

  logos_module_context_t *viewCtx = nullptr;
  {
    const logos_result_t r = stubInit(&in, &viewCtx);
    CHECK(r.code == LOGOS_OK);
    CHECK(viewCtx != nullptr);
    CHECK(rec.mountCount == 1);
    CHECK(rec.lastModule == "sample_view");
    CHECK(rec.lastTitle == "Sample View");
    CHECK(rec.lastEngine != nullptr && rec.lastRoot != nullptr);
  }

  // Verify ViewLog attributed the view's console.log to `"sample_view"` under single-image LcnQt::guard
  // [Q2-C1/NC4]!
  {
    std::lock_guard<std::mutex> lock(g_logMu);
    bool foundAttributed = false;
    for (const std::string &line : g_capturedLogs) {
      if (line.find("\"sample_view\"") != std::string::npos &&
          line.find("hello-from-sample-view") != std::string::npos) {
        foundAttributed = true;
        break;
      }
    }
    CHECK(foundAttributed);
    if (!foundAttributed) {
      std::fprintf(stderr, "Captured logs (%zu):\n", g_capturedLogs.size());
      for (const std::string &line : g_capturedLogs) {
        std::fprintf(stderr, "  %s\n", line.c_str());
      }
    }
  }

  // Duplicate active module init MUST be refused [Q2-C6].
  {
    logos_module_context_t *dupCtx = nullptr;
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
    writeText(badImpDir / "Main.qml", "import QtQuick\n"
                                      "import Qt.labs.folderlistmodel\n"
                                      "Item { FolderListModel {} }\n");
    const Bytes badCfg = encodeConfig(badImpDir.string());
    logos_module_init_input_t badIn = in;
    badIn.configuration_cbor = badCfg.data();
    badIn.configuration_cbor_len = badCfg.size();
    logos_module_context_t *badCtx = nullptr;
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
    logos_module_context_t *badCtx = nullptr;
    const logos_result_t r = stubInit(&badIn, &badCtx);
    CHECK(r.code == LOGOS_ERR_MODULE);
    CHECK(badCtx == nullptr);
    CHECK(r.message != nullptr && std::strstr(r.message, "resource check refused") != nullptr);
  }

  // 6. Invalid module names + bounded TLS diagnostic map (>70 distinct failed module names) [Q2-C6].
  {
    logos_module_context_t *c = nullptr;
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

  // 7. [Q2-R1] ABI version / struct_size / null input / schema_commitment root mismatch -> VERSION_MISMATCH.
  {
    logos_module_context_t *c = reinterpret_cast<logos_module_context_t *>(0x1);
    CHECK(shimInit(nullptr, &c, "sample_view").code == LOGOS_ERR_MODULE);
    CHECK(c == nullptr);
    CHECK(shimInit(&in, nullptr, "sample_view").code == LOGOS_ERR_MODULE);

    logos_module_init_input_t badVer = in;
    badVer.abi_version = LOGOS_MODULE_INIT_ABI_VERSION + 1u;
    c = reinterpret_cast<logos_module_context_t *>(0x1);
    CHECK(shimInit(&badVer, &c, "sample_view").code == LOGOS_ERR_VERSION_MISMATCH);
    CHECK(c == nullptr);

    logos_module_init_input_t smallIn = in;
    smallIn.struct_size = sizeof(std::uint32_t);
    c = reinterpret_cast<logos_module_context_t *>(0x1);
    CHECK(shimInit(&smallIn, &c, "sample_view").code == LOGOS_ERR_VERSION_MISMATCH);
    CHECK(c == nullptr);

    const Bytes wrongSchemaCfg = encodeConfig(goodDir.string(), Bytes(32u, 0x11));
    logos_module_init_input_t mismatchIn = in;
    mismatchIn.configuration_cbor = wrongSchemaCfg.data();
    mismatchIn.configuration_cbor_len = wrongSchemaCfg.size();
    c = reinterpret_cast<logos_module_context_t *>(0x1);
    CHECK(stubInit(&mismatchIn, &c).code == LOGOS_ERR_VERSION_MISMATCH);
    CHECK(c == nullptr);

    const Bytes wrongSubCfg = encodeConfig(
        goodDir.string(),
        Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()),
        Bytes(32u, 0x22));
    mismatchIn.configuration_cbor = wrongSubCfg.data();
    mismatchIn.configuration_cbor_len = wrongSubCfg.size();
    c = reinterpret_cast<logos_module_context_t *>(0x1);
    CHECK(stubInit(&mismatchIn, &c).code == LOGOS_ERR_VERSION_MISMATCH);
    CHECK(c == nullptr);
  }

  // 8. [Q2-R3] UTF-8 codepoint-boundary truncation (2-, 3-, and 4-byte codepoints straddling byte 512).
  {
    // 511 ASCII 'a' + 2-byte 'é' (0xC3 0xA9) -> must cut to 511 bytes.
    const std::string s2 = std::string(511u, 'a') + "\xC3\xA9" + "tail";
    const std::string c2 = lcn::qt_host::clipUtf8ErrorForTesting(s2, LOGOS_ERROR_MESSAGE_MAX_LEN);
    CHECK(c2.size() == 511u && lcn::qt_host::isValidUtf8(c2));

    // 510 ASCII 'a' + 3-byte '€' (0xE2 0x82 0xAC) -> must cut to 510 bytes.
    const std::string s3 = std::string(510u, 'a') + "\xE2\x82\xAC" + "tail";
    const std::string c3 = lcn::qt_host::clipUtf8ErrorForTesting(s3, LOGOS_ERROR_MESSAGE_MAX_LEN);
    CHECK(c3.size() == 510u && lcn::qt_host::isValidUtf8(c3));

    // 509 ASCII 'a' + 4-byte '😀' (0xF0 0x9F 0x98 0x80) -> must cut to 509 bytes.
    const std::string s4 = std::string(509u, 'a') + "\xF0\x9F\x98\x80" + "tail";
    const std::string c4 = lcn::qt_host::clipUtf8ErrorForTesting(s4, LOGOS_ERROR_MESSAGE_MAX_LEN);
    CHECK(c4.size() == 509u && lcn::qt_host::isValidUtf8(c4));

    // Exact fit at 512 bytes (508 ASCII + 4-byte '😀') -> keeps all 512 bytes.
    const std::string sExact = std::string(508u, 'a') + "\xF0\x9F\x98\x80" + "tail";
    const std::string cExact = lcn::qt_host::clipUtf8ErrorForTesting(sExact, LOGOS_ERROR_MESSAGE_MAX_LEN);
    CHECK(cExact.size() == 512u && lcn::qt_host::isValidUtf8(cExact));
  }

  // 9. [Q2-R3] Non-QQuickItem root (`QtObject {}`) MUST be refused at `_MODULE_init`; early
  //    destruction of a reparented QQuickItem root by an embedder parent MUST NOT UAF/double-free!
  {
    const fs::path nonVisualDir = tmpRoot / "non_visual_view";
    writeBytes(nonVisualDir / "view.cbor", encodeViewCbor("Main.qml", "Non Visual"));
    writeText(nonVisualDir / "Main.qml", "import QtQuick\nQtObject {}\n");
    const Bytes nvCfg = encodeConfig(nonVisualDir.string());
    logos_module_init_input_t nvIn = in;
    nvIn.configuration_cbor = nvCfg.data();
    nvIn.configuration_cbor_len = nvCfg.size();
    logos_module_context_t *nvCtx = nullptr;
    const logos_result_t r = stubInit(&nvIn, &nvCtx);
    CHECK(r.code == LOGOS_ERR_MODULE);
    CHECK(nvCtx == nullptr);
    CHECK(r.message != nullptr && std::strstr(r.message, "QQuickItem") != nullptr);

    // Reparent root to an embedder-owned QObject, destroy parent early, then stubDestroy().
    logos_module_context_t *repCtx = nullptr;
    CHECK(stubInit(&in, &repCtx).code == LOGOS_OK && repCtx != nullptr);
    CHECK(rec.lastRoot != nullptr);
    {
      QObject embedderParent;
      static_cast<QObject *>(rec.lastRoot)->setParent(&embedderParent);
    } // `embedderParent` destroys `root` here; QPointer inside ViewContext must clear cleanly!
    stubDestroy(repCtx);
  }

  // 10. [Q2-R2] Early `QCoreApplication::quit()` before worker finishes MUST still service
  //     cross-thread GUI calls while draining, and `setQmlAdapterHostAlive(false)` fails closed
  //     off-thread without deadlocking!
  {
    std::atomic<bool> workerDone{false};
    std::atomic<bool> workerOk{false};
    std::thread worker([&]() {
      // Wait briefly so `app.exec()` has already returned due to early `QCoreApplication::quit()`.
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      logos_module_context_t *bgCtx = nullptr;
      const logos_result_t r = stubInit(&in, &bgCtx);
      if (r.code == LOGOS_OK && bgCtx != nullptr) {
        stubDestroy(bgCtx);
        workerOk.store(true, std::memory_order_release);
      }
      workerDone.store(true, std::memory_order_release);
    });
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    (void)app.exec();
    while (!workerDone.load(std::memory_order_acquire)) {
      QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
    }
    worker.join();
    CHECK(workerOk.load(std::memory_order_acquire));

    // After host marks appAlive=false, cross-thread init must fail closed immediately without blocking.
    lcn::qt_host::setQmlAdapterHostAlive(false);
    std::atomic<int> lateCode{0};
    std::thread lateWorker([&]() {
      logos_module_context_t *lateCtx = nullptr;
      const logos_result_t r = stubInit(&in, &lateCtx);
      lateCode.store(static_cast<int>(r.code), std::memory_order_release);
    });
    lateWorker.join();
    CHECK(lateCode.load(std::memory_order_acquire) == static_cast<int>(LOGOS_ERR_MODULE));
    lcn::qt_host::setQmlAdapterHostAlive(true);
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
