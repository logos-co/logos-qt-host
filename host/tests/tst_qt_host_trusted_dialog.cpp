// tst_qt_host_trusted_dialog.cpp: Form B regression row verifying that a real QML view mounted via
// QmlAdapter into a QQuickWindow guarded by `allowWindow` + `refuseDrops` cannot steal Return/keys
// via QML `Shortcut` and cannot steal focus via `requestActivate()` while a `trustDialog(QDialog*)`
// is open [Q2-C5, NC5].

#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"

#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/TrustedDialog.h>
#include <lcn/qt/ViewDrops.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QPushButton>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTest>
#include <QVBoxLayout>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char *expr, int line) {
  if (!cond) {
    ++g_failures;
    std::fprintf(stderr, "FAIL [tst_qt_host_trusted_dialog.cpp:%d]: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

void appendHead(Bytes &out, std::uint8_t major, std::uint64_t val) {
  const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
  if (val < 24u) {
    out.push_back(static_cast<std::uint8_t>(m | val));
  } else {
    out.push_back(static_cast<std::uint8_t>(m | 24u));
    out.push_back(static_cast<std::uint8_t>(val));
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

Bytes encodeConfig(std::string_view folder) {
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
  appendBstr(
      b, Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()));
  appendTstr(b, "hash_profile");
  appendTstr(b, "logos.hash-profile.2026-08.choice-index");
  appendTstr(b, "commitment_model");
  appendTstr(b, "logos.commitment-model.2026-10");
  appendTstr(b, "schema_subtree_root");
  appendBstr(
      b, Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(), lcn::qt_host::kQtViewConfigSubtreeRoot.end()));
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

} // namespace

int main(int argc, char **argv) {
  lcn::qt::EmbedderNames names;
  names.displayName = QStringLiteral("tst-trusted-dialog");
  lcn::qt::setEmbedderNames(std::move(names));
  lcn::qt::clearViewWideningVariables();
  lcn::qt::sandbox::refuseNativeMenus();
  qputenv("QML_DISABLE_DISK_CACHE", "1");
#if defined(__linux__)
  QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#endif

  QApplication app(argc, argv);
  QQuickStyle::setStyle(QStringLiteral("Basic"));
  lcn::qt::sandbox::installViewLog();
  lcn::qt::installQmlOpenUrlRefusal();
  CHECK(lcn::qt::sandbox::installCombinedShortcutMatcher());
  lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
  lcn::qt::sandbox::refuseViewWindows();

  lcn::qt_host::AdapterHostConfig cfg{};
  lcn::qt_host::initQmlAdapterHost(cfg);

  QQuickWindow viewWindow;
  viewWindow.resize(320, 240);
  // Step 4 surface guards BEFORE show() [Q2-C5]:
  lcn::qt::sandbox::allowWindow(&viewWindow);
  lcn::qt::sandbox::refuseDrops(&viewWindow);

  QQuickItem *mountedRoot = nullptr;
  auto onMount = [](void *user, const lcn_view_surface_info_t *info) {
    auto *pair = static_cast<std::pair<QQuickWindow *, QQuickItem **> *>(user);
    auto *item = qobject_cast<QQuickItem *>(static_cast<QObject *>(info->root_object));
    CHECK(item != nullptr);
    if (item != nullptr) {
      item->setParentItem(pair->first->contentItem());
      *pair->second = item;
    }
  };
  auto onWithdraw = [](void *user, const lcn_view_surface_info_t * /*info*/) {
    auto *pair = static_cast<std::pair<QQuickWindow *, QQuickItem **> *>(user);
    if (*pair->second != nullptr) {
      (*pair->second)->setParentItem(nullptr);
      *pair->second = nullptr;
    }
  };
  std::pair<QQuickWindow *, QQuickItem **> mountPair{&viewWindow, &mountedRoot};
  CHECK(lcn::qt_host::registerAdapterSurfaceHooks(onMount, onWithdraw, &mountPair) == 0);

#if defined(_WIN32)
  const fs::path tmpBase = fs::temp_directory_path() / ("lcn_td_test_" + std::to_string(::_getpid()));
  {
    std::error_code rmEc;
    fs::remove_all(tmpBase, rmEc);
    fs::create_directories(tmpBase);
  }
  const fs::path tmpRoot = fs::canonical(tmpBase);
#else
  char tmpl[] = "/tmp/lcn_td_test_XXXXXX";
  char *rawTmp = ::mkdtemp(tmpl);
  CHECK(rawTmp != nullptr);
  if (!rawTmp) return 1;
  const fs::path tmpRoot = fs::canonical(rawTmp);
#endif

  const fs::path viewDir = tmpRoot / "greedy_view";
  writeBytes(viewDir / "view.cbor", encodeViewCbor("Main.qml", "Greedy View"));
  writeText(viewDir / "Main.qml", "import QtQuick\n"
                                  "Item {\n"
                                  "  width: 320; height: 240\n"
                                  "  property int stolenCount: 0\n"
                                  "  Shortcut {\n"
                                  "    sequence: \"Return\"\n"
                                  "    context: Qt.ApplicationShortcut\n"
                                  "    onActivated: parent.stolenCount += 1\n"
                                  "  }\n"
                                  "  Shortcut {\n"
                                  "    sequence: \"A\"\n"
                                  "    context: Qt.ApplicationShortcut\n"
                                  "    onActivated: parent.stolenCount += 1\n"
                                  "  }\n"
                                  "}\n");

  const Bytes cfgBytes = encodeConfig(viewDir.string());
  logos_module_init_input_t in{};
  in.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
  in.struct_size = sizeof(in);
  in.configuration_cbor = cfgBytes.data();
  in.configuration_cbor_len = cfgBytes.size();

  logos_module_context_t *viewCtx = nullptr;
  const logos_result_t initRes = lcn::qt_host::qmlAdapterInitImpl(&in, &viewCtx, "greedy_view");
  CHECK(initRes.code == LOGOS_OK && viewCtx != nullptr && mountedRoot != nullptr);

  viewWindow.show();
  QCoreApplication::processEvents();

  // Open a trusted QDialog (password prompt) and verify view cannot steal Return/keys or focus!
  QDialog dlg;
  dlg.setWindowTitle(QStringLiteral("Unlock Keystore"));
  auto *layout = new QVBoxLayout(&dlg);
  auto *edit = new QLineEdit(&dlg);
  edit->setEchoMode(QLineEdit::Password);
  auto *okBtn = new QPushButton(QStringLiteral("Unlock"), &dlg);
  layout->addWidget(edit);
  layout->addWidget(okBtn);
  QObject::connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

  QObject *helper = lcn::qt::trustDialog(&dlg);
  CHECK(helper != nullptr);
  dlg.show();
  dlg.raise();
  dlg.activateWindow();
  edit->setFocus();
  QCoreApplication::processEvents();

  CHECK(lcn::qt::anyTrustedDialogOpen());
  // View window must be marked DoesNotAcceptFocus while a trusted dialog is open [Q2-C5, NC5].
  CHECK((viewWindow.flags() & Qt::WindowDoesNotAcceptFocus) != 0);

  // Attempt to steal activation from the view window while trusted dialog is open.
  viewWindow.requestActivate();
  QCoreApplication::processEvents();

  // Type 'a' and Return into the trusted dialog's password field: view's ApplicationShortcuts must
  // NOT fire!
  QTest::keyClick(edit, Qt::Key_A);
  QTest::keyClick(edit, Qt::Key_Return);
  QCoreApplication::processEvents();

  const int stolen = mountedRoot ? mountedRoot->property("stolenCount").toInt() : -1;
  CHECK(stolen == 0);
  CHECK(edit->text().toLower() == QStringLiteral("a"));

  dlg.close();
  QCoreApplication::processEvents();
  CHECK(!lcn::qt::anyTrustedDialogOpen());

  lcn::qt_host::qmlAdapterDestroyImpl(viewCtx, "greedy_view");
  CHECK(mountedRoot == nullptr);
  lcn::qt_host::resetQmlAdapterHostForTesting();

  std::error_code ec;
  fs::remove_all(tmpRoot, ec);

  if (g_failures != 0) {
    std::fprintf(stderr, "tst_qt_host_trusted_dialog: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("tst_qt_host_trusted_dialog: all checks passed\n");
  return 0;
}
