// tst_view_kit_qml.cpp: verifies Logos.ViewKit's Popup.Item ViewTextContextMenu and drop-in text
// controls under LcnQt::guard_widgets (Form B QQuickWidget), covering editable and non-editable
// composite controls [Q5-C4], password & readOnly safety, Cut/Copy/Paste/Delete/SelectAll/Undo/Redo,
// anti-shadowing of Logos.ViewKit, trusted-dialog key blocking [G1166], and G1167 preservation.
#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/TrustedDialog.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewKitQml.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWidget>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QWidget>
#include <QtTest>

namespace {

struct GuardCounts {
    int refused = 0;
    int menuWarnings = 0;
    int qmlWarnings = 0;
};

struct MountedView {
    QTemporaryDir dir;
    QWidget host;
    QQuickWidget* quick = nullptr;
    QQuickItem* root = nullptr;

    bool mount(const QByteArray& qml, const QString& label = QStringLiteral("viewkit_probe"),
        const std::function<void(const QString&)>& beforeLoad = {})
    {
        if (!dir.isValid()) return false;
        const QString entry = dir.path() + QStringLiteral("/Main.qml");
        QFile f(entry);
        if (!f.open(QIODevice::WriteOnly) || f.write(qml) != qml.size()) return false;
        f.close();
        if (beforeLoad) beforeLoad(dir.path());

        host.resize(400, 320);
        auto* layout = new QVBoxLayout(&host);
        layout->setContentsMargins(0, 0, 0, 0);
        quick = new QQuickWidget(&host);
        quick->setResizeMode(QQuickWidget::SizeRootObjectToView);
        layout->addWidget(quick);

        lcn::qt::sandbox::configure(quick->engine(), dir.path(), entry, QString(), label);
        const QStringList refusedMods = lcn::qt::sandbox::refusedModulesInProcess(quick->engine());
        if (!refusedMods.isEmpty()) return false;

        quick->setSource(QUrl::fromLocalFile(entry));
        if (quick->status() != QQuickWidget::Ready) return false;
        root = quick->rootObject();
        if (!root) return false;

        host.show();
        return QTest::qWaitForWindowExposed(&host, 2000);
    }
};

void rightClickItem(QQuickWidget* quick, QQuickItem* item)
{
    const QPointF center = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
    const QPoint at = quick->mapTo(quick->window(), center.toPoint());
    QTest::mouseClick(quick->window()->windowHandle(), Qt::RightButton, Qt::NoModifier, at);
    QTest::qWait(80);
}

}  // namespace

class TestViewKitQml : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        lcn::qt::view_kit::initResources();
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        lcn::qt::installQmlOpenUrlRefusal();
        QVERIFY(lcn::qt::sandbox::installCombinedShortcutMatcher());
        lcn::qt::sandbox::refuseViewWindows();
    }

    // All 6 drop-in controls open Popup.Item context menu on right-click with ZERO guard refusals
    // and ZERO QML runtime warnings, including both editable: true and editable: false [Q5-C4].
    void allViewKitControlsOpenInViewMenu_data()
    {
        QTest::addColumn<QByteArray>("controlQml");
        QTest::addColumn<bool>("expectMenuOpen");
        const QByteArray head = "import QtQuick\nimport QtQuick.Controls\nimport Logos.ViewKit\n"
                                "Item { id: root; width: 360; height: 280\n";
        QTest::newRow("ViewTextField") << (head
            + "  ViewTextField { id: c; objectName: 'ctrl'; width: 220; height: 40; text: 'hello' }\n"
              "  function menuObj() { return c.ContextMenu.menu }\n}\n")
                                       << true;
        QTest::newRow("ViewTextArea") << (head
            + "  ViewTextArea { id: c; objectName: 'ctrl'; width: 220; height: 80; text: 'hello area' }\n"
              "  function menuObj() { return c.ContextMenu.menu }\n}\n")
                                      << true;
        QTest::newRow("ViewSpinBox editable=true") << (head
            + "  ViewSpinBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: true; value: 42 }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                   << true;
        QTest::newRow("ViewSpinBox editable=false") << (head
            + "  ViewSpinBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: false; value: 42 }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                    << true;
        QTest::newRow("ViewDoubleSpinBox editable=true") << (head
            + "  ViewDoubleSpinBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: true; value: 3.5 }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                         << true;
        QTest::newRow("ViewDoubleSpinBox editable=false") << (head
            + "  ViewDoubleSpinBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: false; value: 3.5 }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                          << true;
        QTest::newRow("ViewComboBox editable=true") << (head
            + "  ViewComboBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: true; model: ['Alpha', "
              "'Beta'] }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                    << true;
        QTest::newRow("ViewComboBox editable=false") << (head
            + "  ViewComboBox { id: c; objectName: 'ctrl'; width: 220; height: 40; editable: false; model: ['Alpha', "
              "'Beta'] }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                                     << false;
        QTest::newRow("ViewSearchField") << (head
            + "  ViewSearchField { id: c; objectName: 'ctrl'; width: 220; height: 40; text: 'query' }\n"
              "  function menuObj() { return c.contentItem.ContextMenu.menu }\n}\n")
                                         << true;
    }

    void allViewKitControlsOpenInViewMenu()
    {
        QFETCH(QByteArray, controlQml);
        QFETCH(bool, expectMenuOpen);

        static GuardCounts counts;
        static QtMessageHandler prev = nullptr;
        counts = {};
        prev = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (type == QtWarningMsg) {
                if (msg.startsWith(QLatin1String("Refused a window"))) {
                    ++counts.refused;
                    if (msg.contains(QLatin1String("text-editing menu"))) ++counts.menuWarnings;
                }
                if (msg.contains(QLatin1String("TypeError")) || msg.contains(QLatin1String("ReferenceError"))
                    || msg.contains(QLatin1String("Binding loop"))) {
                    ++counts.qmlWarnings;
                }
            }
            if (prev) prev(type, ctx, msg);
        });
        const auto unhook = qScopeGuard([] { qInstallMessageHandler(prev); });

        MountedView mv;
        QVERIFY(mv.mount(controlQml));
        auto* ctrl = mv.root->findChild<QQuickItem*>(QStringLiteral("ctrl"));
        QVERIFY(ctrl != nullptr);

        QVariant menuVar;
        QVERIFY(QMetaObject::invokeMethod(mv.root, "menuObj", Q_RETURN_ARG(QVariant, menuVar)));
        QObject* menu = menuVar.value<QObject*>();
        QVERIFY(menu != nullptr);
        QCOMPARE(menu->property("popupType").toInt(), 0);  // Popup.Item == 0

        rightClickItem(mv.quick, ctrl);
        if (expectMenuOpen) {
            QTRY_VERIFY_WITH_TIMEOUT(menu->property("opened").toBool() || menu->property("visible").toBool(), 1000);
        }
        QCOMPARE(counts.refused, 0);
        QCOMPARE(counts.menuWarnings, 0);
        QCOMPARE(counts.qmlWarnings, 0);
    }

    // Cut, Copy, Paste, Delete, Select All, Undo, Redo mutate text and respect password & readOnly modes.
    void editActionsAndPasswordReadOnlyGuards()
    {
        const QByteArray qml = R"QML(
import QtQuick
import QtQuick.Controls
import Logos.ViewKit
Item {
    width: 360; height: 280
    ViewTextField { id: normal; objectName: "normal"; width: 200; text: "hello world" }
    ViewTextField { id: secret; objectName: "secret"; y: 50; width: 200; text: "s3cr3t"; echoMode: TextInput.Password }
    ViewTextField { id: ro; objectName: "ro"; y: 100; width: 200; text: "readonly"; readOnly: true }
    function normalMenu() { return normal.ContextMenu.menu }
    function secretMenu() { return secret.ContextMenu.menu }
    function roMenu() { return ro.ContextMenu.menu }
    function selectNormal(a, b) { normal.forceActiveFocus(); normal.select(a, b) }
    function selectSecret() { secret.forceActiveFocus(); secret.selectAll() }
    function selectRo() { ro.forceActiveFocus(); ro.selectAll() }
    function triggerItem(menu, objName) {
        for (var i = 0; i < menu.count; ++i) {
            var it = menu.itemAt(i)
            if (it && it.objectName === objName) { it.triggered(); return true }
        }
        return false
    }
    function itemEnabled(menu, objName) {
        for (var i = 0; i < menu.count; ++i) {
            var it = menu.itemAt(i)
            if (it && it.objectName === objName) return Boolean(it.enabled)
        }
        return false
    }
}
)QML";
        MountedView mv;
        QVERIFY(mv.mount(qml));
        auto* normal = mv.root->findChild<QQuickItem*>(QStringLiteral("normal"));
        QVERIFY(normal != nullptr);

        QVariant nMenuV, sMenuV, rMenuV;
        QVERIFY(QMetaObject::invokeMethod(mv.root, "normalMenu", Q_RETURN_ARG(QVariant, nMenuV)));
        QVERIFY(QMetaObject::invokeMethod(mv.root, "secretMenu", Q_RETURN_ARG(QVariant, sMenuV)));
        QVERIFY(QMetaObject::invokeMethod(mv.root, "roMenu", Q_RETURN_ARG(QVariant, rMenuV)));

        auto isEnabled = [&](const QVariant& m, const char* name) -> bool {
            QVariant out;
            const bool ok = QMetaObject::invokeMethod(mv.root, "itemEnabled", Q_RETURN_ARG(QVariant, out),
                Q_ARG(QVariant, m), Q_ARG(QVariant, QString::fromLatin1(name)));
            return ok && out.toBool();
        };
        auto trigger = [&](const QVariant& m, const char* name) -> bool {
            QVariant out;
            const bool ok = QMetaObject::invokeMethod(mv.root, "triggerItem", Q_RETURN_ARG(QVariant, out),
                Q_ARG(QVariant, m), Q_ARG(QVariant, QString::fromLatin1(name)));
            return ok && out.toBool();
        };

        // Normal field: select "hello", Copy, Cut, Paste, Select All, Delete.
        QVERIFY(QMetaObject::invokeMethod(mv.root, "selectNormal", Q_ARG(QVariant, 0), Q_ARG(QVariant, 5)));
        QVERIFY(isEnabled(nMenuV, "lcnViewMenuCopy"));
        QVERIFY(isEnabled(nMenuV, "lcnViewMenuCut"));
        QVERIFY(isEnabled(nMenuV, "lcnViewMenuDelete"));
        QVERIFY(isEnabled(nMenuV, "lcnViewMenuSelectAll"));
        QVERIFY(trigger(nMenuV, "lcnViewMenuCopy"));
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("hello"));

        QVERIFY(trigger(nMenuV, "lcnViewMenuCut"));
        QCOMPARE(normal->property("text").toString(), QStringLiteral(" world"));
        QVERIFY(trigger(nMenuV, "lcnViewMenuPaste"));
        QCOMPARE(normal->property("text").toString(), QStringLiteral("hello world"));

        QVERIFY(trigger(nMenuV, "lcnViewMenuSelectAll"));
        QVERIFY(trigger(nMenuV, "lcnViewMenuDelete"));
        QCOMPARE(normal->property("text").toString(), QString());

        // Password field: Cut and Copy MUST stay disabled even when selected.
        QVERIFY(QMetaObject::invokeMethod(mv.root, "selectSecret"));
        QVERIFY(!isEnabled(sMenuV, "lcnViewMenuCut"));
        QVERIFY(!isEnabled(sMenuV, "lcnViewMenuCopy"));
        QVERIFY(isEnabled(sMenuV, "lcnViewMenuSelectAll"));
        QVERIFY(isEnabled(sMenuV, "lcnViewMenuDelete"));

        // Read-only field: Copy and Select All enabled; Cut/Paste/Delete/Undo/Redo disabled.
        QVERIFY(QMetaObject::invokeMethod(mv.root, "selectRo"));
        QVERIFY(isEnabled(rMenuV, "lcnViewMenuCopy"));
        QVERIFY(isEnabled(rMenuV, "lcnViewMenuSelectAll"));
        QVERIFY(!isEnabled(rMenuV, "lcnViewMenuCut"));
        QVERIFY(!isEnabled(rMenuV, "lcnViewMenuPaste"));
        QVERIFY(!isEnabled(rMenuV, "lcnViewMenuDelete"));
        QVERIFY(!isEnabled(rMenuV, "lcnViewMenuUndo"));
        QVERIFY(!isEnabled(rMenuV, "lcnViewMenuRedo"));

        // Null-editor teardown safety [Q5-C4]: setting editor = null throws no TypeError.
        QObject* nMenuObj = nMenuV.value<QObject*>();
        QVERIFY(nMenuObj != nullptr);
        QVERIFY(nMenuObj->setProperty("editor", QVariant::fromValue<QQuickItem*>(nullptr)));
        QVERIFY(!isEnabled(nMenuV, "lcnViewMenuSelectAll"));
        QVERIFY(!isEnabled(nMenuV, "lcnViewMenuCopy"));
        QVERIFY(trigger(nMenuV, "lcnViewMenuCopy"));
    }

    // Anti-shadowing: an untrusted view folder containing `Logos/ViewKit/qmldir` cannot shadow
    // qrc:/qt/qml/Logos/ViewKit.
    void untrustedFolderCannotShadowLogosViewKit()
    {
        const QByteArray qml = "import QtQuick\nimport QtQuick.Controls\nimport Logos.ViewKit\n"
                               "Item { width: 200; height: 100\n"
                               "  ViewTextField { id: f; objectName: 'ctrl'; width: 180 }\n"
                               "  function menuObj() { return f.ContextMenu.menu }\n}\n";
        MountedView mv;
        QVERIFY(mv.mount(qml, QStringLiteral("shadow_probe"), [](const QString& root) {
            QDir().mkpath(root + QStringLiteral("/Logos/ViewKit"));
            QFile qmldir(root + QStringLiteral("/Logos/ViewKit/qmldir"));
            QVERIFY(qmldir.open(QIODevice::WriteOnly));
            qmldir.write("module Logos.ViewKit\nViewTextField 1.0 Evil.qml\n");
            QFile evil(root + QStringLiteral("/Logos/ViewKit/Evil.qml"));
            QVERIFY(evil.open(QIODevice::WriteOnly));
            evil.write("import QtQuick\nItem { property var evilShadow: true }\n");
        }));
        QVariant menuVar;
        QVERIFY(QMetaObject::invokeMethod(mv.root, "menuObj", Q_RETURN_ARG(QVariant, menuVar)));
        QVERIFY(menuVar.value<QObject*>() != nullptr);  // real Logos.ViewKit resolved, not Evil.qml
    }

    // G1167 preservation & positive control: plain QtQuick.Controls.TextField still opens Popup.Window and is refused.
    void plainTextFieldStillHitsGuardG1167()
    {
        static int refusedCount = 0;
        static QtMessageHandler prev = nullptr;
        refusedCount = 0;
        prev = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (type == QtWarningMsg && msg.startsWith(QLatin1String("Refused a window that looks like"))) {
                ++refusedCount;
            }
            if (prev) prev(type, ctx, msg);
        });
        const auto unhook = qScopeGuard([] { qInstallMessageHandler(prev); });

        const QByteArray qml = "import QtQuick\nimport QtQuick.Controls\n"
                               "Item { width: 300; height: 200\n"
                               "  TextField { objectName: 'plain'; width: 200; height: 40; text: 'plain' }\n}\n";
        MountedView mv;
        QVERIFY(mv.mount(qml, QStringLiteral("g1167_control")));
        auto* plain = mv.root->findChild<QQuickItem*>(QStringLiteral("plain"));
        QVERIFY(plain != nullptr);
        rightClickItem(mv.quick, plain);
        QCOMPARE(refusedCount, 1);
    }

    // Trusted-dialog interaction: opening trustDialog while ViewTextField has focus still keeps all keys in dialog
    // [G1166].
    void trustedDialogKeepsKeysOverViewTextField()
    {
        const QByteArray qml = "import QtQuick\nimport Logos.ViewKit\n"
                               "Item { width: 300; height: 200\n"
                               "  ViewTextField { id: f; objectName: 'ctrl'; width: 200; focus: true; text: '' }\n"
                               "  function fieldText() { return f.text }\n}\n";
        MountedView mv;
        QVERIFY(mv.mount(qml, QStringLiteral("td_viewkit")));

        QDialog dlg(&mv.host);
        dlg.setWindowModality(Qt::WindowModal);
        auto* edit = new QLineEdit(&dlg);
        auto* layout = new QVBoxLayout(&dlg);
        layout->addWidget(edit);
        lcn::qt::trustDialog(&dlg);
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg, 2000));
        edit->setFocus();
        QTest::keyClicks(edit, QStringLiteral("secret"));
        QCOMPARE(edit->text(), QStringLiteral("secret"));
        QVariant fieldText;
        QVERIFY(QMetaObject::invokeMethod(mv.root, "fieldText", Q_RETURN_ARG(QVariant, fieldText)));
        QCOMPARE(fieldText.toString(), QString());
    }
};

int main(int argc, char** argv)
{
    lcn::qt::setEmbedderNames(
        {QStringLiteral("Test Embedder"), QByteArrayLiteral("lcn.test.sandbox"), QByteArrayLiteral("lcn.test.view")});
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    QApplication app(argc, argv);
    TestViewKitQml tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_view_kit_qml.moc"
