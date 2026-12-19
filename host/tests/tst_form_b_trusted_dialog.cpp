// tst_form_b_trusted_dialog.cpp: full `PRESENTATION-PROFILE.md` §7.6 rule 6 matrix across
// TWO Form B `QQuickWidget` views mounted in one embedder `QWidget` window + `Logos.ViewKit`
// `ViewTextField` + window-modal `trustDialog(QDialog*)` [G1223, G1225; Q4-C6, NC-Q4-6].

#include "EmbedderPolicy.hpp"
#include "FormBSurfaceRegistry.hpp"
#include "MemberIdentity.hpp"
#include "QmlAdapter.hpp"
#include "QtViewConfigRoots.hpp"

#include <lcn/form_b_host.h>
#include <lcn/stubcheck.h>
#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/TrustedDialog.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewKitQml.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QDialog>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include <cstdint>
#include <cstdio>
#include <cstring>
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

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_form_b_trusted_dialog.cpp:%d]: %s\n", line, expr);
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
        out.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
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
    appendBstr(b, Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()));
    appendTstr(b, "hash_profile");
    appendTstr(b, "logos.hash-profile.2026-08.choice-index");
    appendTstr(b, "commitment_model");
    appendTstr(b, "logos.commitment-model.2026-10");
    appendTstr(b, "schema_subtree_root");
    appendBstr(
        b, Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(), lcn::qt_host::kQtViewConfigSubtreeRoot.end()));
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

lcn::qt_host::CurrentMemberInfo g_curMember{};
bool g_hasCurMember = false;

bool testResolver(lcn::qt_host::CurrentMemberInfo& out)
{
    if (!g_hasCurMember) return false;
    out = g_curMember;
    return true;
}

struct ScopedMember {
    ScopedMember(std::uint64_t seq, std::string mod, std::string inst, int kind, void* slot)
    {
        g_hasCurMember = true;
        g_curMember = {seq, std::move(mod), std::move(inst), kind, slot, true};
    }
    ~ScopedMember() { g_hasCurMember = false; }
};

}  // namespace

int main(int argc, char** argv)
{
    lcn::qt::EmbedderNames names;
    names.displayName = QStringLiteral("tst-form-b-trusted-dialog");
    lcn::qt::setEmbedderNames(std::move(names));
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
#if defined(__linux__)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#endif

    QApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::view_kit::initResources();
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    lcn::qt_host::setCurrentMemberResolver(&testResolver);
    lcn::qt_host::initQmlAdapterHost({});

#if defined(_WIN32)
    const fs::path tmpBase = fs::temp_directory_path() / ("lcn_fb_td_" + std::to_string(::_getpid()));
    {
        std::error_code rmEc;
        fs::remove_all(tmpBase, rmEc);
        fs::create_directories(tmpBase);
    }
    const fs::path tmpRoot = fs::canonical(tmpBase);
#else
    char tmpl[] = "/tmp/lcn_fb_td_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path tmpRoot = fs::canonical(rawTmp);
#endif

    // View 1: full §7.6 rule 6 attack surface + `Logos.ViewKit` `ViewTextField` + `Qt.inputMethod` observer.
    const fs::path v1Dir = tmpRoot / "view_one";
    writeBytes(v1Dir / "view.cbor", encodeViewCbor("Main.qml", "View One"));
    writeText(v1Dir / "Main.qml",
        "import QtQuick\n"
        "import QtQuick.Controls\n"
        "import Logos.ViewKit 1.0\n"
        "Item {\n"
        "  id: root\n"
        "  width: 240; height: 240\n"
        "  property int stolenCount: 0\n"
        "  property int normalFired: 0\n"
        "  property int imCaretChanges: 0\n"
        "  property bool trackingIm: false\n"
        "  property alias textField: field\n"
        "  Connections {\n"
        "    target: Qt.inputMethod\n"
        "    function onCursorRectangleChanged() { if (root.trackingIm) root.imCaretChanges += 1 }\n"
        "    function onAnchorRectangleChanged() { if (root.trackingIm) root.imCaretChanges += 1 }\n"
        "  }\n"
        "  ViewTextField {\n"
        "    id: field\n"
        "    anchors.top: parent.top\n"
        "    width: 200\n"
        "    text: 'hello'\n"
        "  }\n"
        "  // Shortcuts (WindowShortcut & ApplicationShortcut)\n"
        "  Shortcut { sequence: 'Return'; context: Qt.WindowShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'Return'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'Escape'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'Ctrl+K'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'Ctrl+B'; context: Qt.WindowShortcut; onActivated: root.normalFired += 1 }\n"
        "  Shortcut { sequence: 'A'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  // Controls Actions (single, multi-key half-typed 'W, S', 'Ctrl+J, S', 'Up, S')\n"
        "  Action { shortcut: 'Return'; onTriggered: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'W, S'; onTriggered: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'Ctrl+J, S'; onTriggered: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'Up, S'; onTriggered: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'A'; onTriggered: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'Alt+U'; onTriggered: root.stolenCount += 1 }\n"
        "  // Forbidden Popup.Window & Popup.Native attempts\n"
        "  Popup { id: popWin; popupType: Popup.Window; width: 40; height: 40 }\n"
        "  Popup { id: popNat; popupType: Popup.Native; width: 40; height: 40 }\n"
        "  function tryPopups() { popWin.open(); popNat.open(); }\n"
        "}\n");

    // View 2: second independent Form B QQuickWidget with greedy shortcuts.
    const fs::path v2Dir = tmpRoot / "view_two";
    writeBytes(v2Dir / "view.cbor", encodeViewCbor("Main.qml", "View Two"));
    writeText(v2Dir / "Main.qml",
        "import QtQuick\n"
        "import QtQuick.Controls\n"
        "Item {\n"
        "  id: root\n"
        "  width: 240; height: 240\n"
        "  property int stolenCount: 0\n"
        "  Shortcut { sequence: 'Return'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'A'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Shortcut { sequence: 'Alt+U'; context: Qt.ApplicationShortcut; onActivated: root.stolenCount += 1 }\n"
        "  Action { shortcut: 'S'; onTriggered: root.stolenCount += 1 }\n"
        "}\n");

    const Bytes cfg1 = encodeConfig(v1Dir.string());
    const Bytes cfg2 = encodeConfig(v2Dir.string());
    logos_module_init_input_t in1{};
    in1.abi_version = LOGOS_MODULE_INIT_ABI_VERSION;
    in1.struct_size = sizeof(in1);
    in1.configuration_cbor = cfg1.data();
    in1.configuration_cbor_len = cfg1.size();
    logos_module_init_input_t in2 = in1;
    in2.configuration_cbor = cfg2.data();
    in2.configuration_cbor_len = cfg2.size();

    // [Q4-C6] Verify `qmlAdapterInitImpl` refuses while shortcut matcher is not ready!
    {
        logos_module_context_t* refused = nullptr;
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&in1, &refused, "view_one").code == LOGOS_ERR_MODULE);
        CHECK(refused == nullptr);
    }

    CHECK(lcn::qt::sandbox::installCombinedShortcutMatcher());
    lcn::qt_host::setQmlAdapterShortcutMatcherReady(true);
    lcn::qt::sandbox::refuseViewWindows();

    lcn::qt_host::EmbedderPolicy pol;
    pol.configuredModule = "shell_ui";
    lcn::qt_host::FormBSurfaceRegistry registry(nullptr, pol);
    CHECK(lcn::qt_host::registerAdapterFormBSurfaceSink(&registry) == 0);

    int slotEmb = 0, slotV1 = 0, slotV2 = 0;
    lcn_form_b_embedder_callbacks_t cbs{};
    cbs.size = sizeof(cbs);
    cbs.on_surface_withdraw = [](void* u, const lcn_form_b_surface_info_t* info) {
        auto* reg = static_cast<lcn::qt_host::FormBSurfaceRegistry*>(u);
        (void)reg->releaseSurface(info->surface_id);
    };
    {
        ScopedMember me(1, "shell_ui", "shell_1", LCN_SC_TRUSTED_NATIVE, &slotEmb);
        CHECK(registry.registerEmbedder(&cbs, &registry) == 0);
    }

    logos_module_context_t* ctx1 = nullptr;
    logos_module_context_t* ctx2 = nullptr;
    {
        ScopedMember m1(2, "view_one", "v1_inst", LCN_SC_STUB, &slotV1);
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&in1, &ctx1, "view_one").code == LOGOS_OK);
    }
    {
        ScopedMember m2(3, "view_two", "v2_inst", LCN_SC_STUB, &slotV2);
        CHECK(lcn::qt_host::qmlAdapterInitImpl(&in2, &ctx2, "view_two").code == LOGOS_OK);
    }

    const std::uint64_t sid1 = registry.surfaceIdForKey({2, "view_one", "v1_inst"});
    const std::uint64_t sid2 = registry.surfaceIdForKey({3, "view_two", "v2_inst"});
    auto* w1 = qobject_cast<QQuickWidget*>(registry.acquireSurface(sid1));
    auto* w2 = qobject_cast<QQuickWidget*>(registry.acquireSurface(sid2));
    CHECK(w1 != nullptr && w2 != nullptr);

    QWidget embWindow;
    embWindow.resize(520, 280);
    auto* hbox = new QHBoxLayout(&embWindow);
    hbox->addWidget(w1);
    hbox->addWidget(w2);
    embWindow.show();
    CHECK(QTest::qWaitForWindowExposed(&embWindow));
    QCoreApplication::processEvents();

    // 1. With NO dialog open, view shortcuts work while view has focus, AND `Logos.ViewKit`
    //    `ViewTextField` is loaded cleanly inside Form B!
    CHECK(w1->rootObject()->property("textField").value<QObject*>() != nullptr);
    w1->setFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(w1, Qt::Key_B, Qt::ControlModifier);
    QCoreApplication::processEvents();
    CHECK(w1->rootObject()->property("normalFired").toInt() >= 1);

    // Reset counters and start half-typed `"W, S"` in View 1 BEFORE opening the trusted dialog!
    w1->rootObject()->setProperty("stolenCount", 0);
    w2->rootObject()->setProperty("stolenCount", 0);
    QTest::keyClick(w1, Qt::Key_W);
    QCoreApplication::processEvents();

    // 2. Open window-modal trusted dialog (`QLineEdit::Password` + `&Unlock` button).
    QDialog dlg(&embWindow);
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setWindowTitle(QStringLiteral("Unlock Keystore"));
    auto* vbox = new QVBoxLayout(&dlg);
    auto* pwd = new QLineEdit(&dlg);
    pwd->setEchoMode(QLineEdit::Password);
    auto* unlockBtn = new QPushButton(QStringLiteral("&Unlock"), &dlg);
    vbox->addWidget(pwd);
    vbox->addWidget(unlockBtn);

    QObject* helper = lcn::qt::trustDialog(&dlg);
    CHECK(helper != nullptr);

    dlg.show();
    dlg.raise();
    dlg.activateWindow();
    CHECK(QTest::qWaitForWindowExposed(&dlg));
    pwd->setFocus();
    QCoreApplication::processEvents();
    CHECK(lcn::qt::anyTrustedDialogOpen());
    // Enable caret tracking AFTER initial focus-entry fixed-rect reset (TrustedDialog.h l.40-43).
    w1->rootObject()->setProperty("trackingIm", true);

    // 3. Test every §7.6 rule 6 key combination while focus is on password field:
    //    - 'S' (completes half-typed "W, S") MUST NOT trigger View 1 or View 2!
    //    - 'A', Return, Escape, Ctrl+K, Ctrl+J + S, Up + S, Alt+U (button mnemonic collision!)
    QTest::keyClick(pwd, Qt::Key_S);
    QTest::keyClick(pwd, Qt::Key_A);
    QTest::keyClick(pwd, Qt::Key_K, Qt::ControlModifier);
    QTest::keyClick(pwd, Qt::Key_J, Qt::ControlModifier);
    QTest::keyClick(pwd, Qt::Key_S);
    QTest::keyClick(pwd, Qt::Key_Up);
    QTest::keyClick(pwd, Qt::Key_S);
    QTest::keyClick(pwd, Qt::Key_U, Qt::AltModifier);
    QTest::keyClick(pwd, Qt::Key_Return);
    QCoreApplication::processEvents();

    // Check zero input-method caret leaks while password field held focus (before moving focus to button).
    const int imLeaks = w1->rootObject()->property("imCaretChanges").toInt();
    CHECK(imLeaks == 0);
    w1->rootObject()->setProperty("trackingIm", false);

    // Also test with focus on the dialog button (`&Unlock`):
    unlockBtn->setFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(unlockBtn, Qt::Key_A);
    QTest::keyClick(unlockBtn, Qt::Key_S);
    QTest::keyClick(unlockBtn, Qt::Key_U, Qt::AltModifier);
    QTest::keyClick(unlockBtn, Qt::Key_Return);
    QCoreApplication::processEvents();

    // Attempt forbidden Popup.Window / Popup.Native while trusted dialog is open.
    QMetaObject::invokeMethod(w1->rootObject(), "tryPopups");
    QCoreApplication::processEvents();

    const int stolen1 = w1->rootObject()->property("stolenCount").toInt();
    const int stolen2 = w2->rootObject()->property("stolenCount").toInt();
    CHECK(stolen1 == 0);
    CHECK(stolen2 == 0);
    CHECK(pwd->text().contains(QStringLiteral("sa"), Qt::CaseInsensitive));

    dlg.close();
    QCoreApplication::processEvents();
    CHECK(!lcn::qt::anyTrustedDialogOpen());

    lcn::qt_host::qmlAdapterDestroyImpl(ctx1, "view_one");
    lcn::qt_host::qmlAdapterDestroyImpl(ctx2, "view_two");
    lcn::qt_host::registerAdapterFormBSurfaceSink(nullptr);
    lcn::qt_host::resetQmlAdapterHostForTesting();
    lcn::qt_host::setCurrentMemberResolver(nullptr);

    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_form_b_trusted_dialog: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_form_b_trusted_dialog: all checks passed\n");
    return 0;
}
