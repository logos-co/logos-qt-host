// tst_file_dialogs.cpp: the dialogs that the file service shows (§8), pressed as a person presses them: into the
// dialog's own window, where the platform's events go in [PRESENTATION-PROFILE.md §7.6, §8.1; G1188].

#include "lcn/qt/embed/FormAFileService.hpp"

#include <lcn/qt/TrustedDialog.h>

#include <QApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPushButton>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QtTest/QtTest>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

using namespace lcn::qt;
using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

const QString kView = QStringLiteral("notes_ui/view");

template <typename Dialog> Dialog* shown()
{
    const QWidgetList windows = QApplication::topLevelWidgets();
    for (QWidget* window : windows) {
        if (auto* dialog = qobject_cast<Dialog*>(window); dialog && dialog->isVisible()) return dialog;
    }
    return nullptr;
}

QPushButton* button(QDialog* dialog, QDialogButtonBox::StandardButton which)
{
    return dialog->findChild<QDialogButtonBox*>()->button(which);
}

void click(QWidget* on, QPoint at, Qt::MouseButton button = Qt::LeftButton)
{
    QWindow* window = on->window()->windowHandle();
    const QPoint where = on->mapTo(on->window(), at);
    QTest::mouseMove(window, where - QPoint(1, 1));
    QTest::mouseMove(window, where);
    QTest::mouseClick(window, button, Qt::NoModifier, where);
}

void click(QWidget* on) { click(on, on->rect().center()); }

void choose(QMenu* menu, const QString& entry)
{
    const QList<QAction*> actions = menu->actions();
    const auto chosen = std::find_if(actions.begin(), actions.end(),
        [&](const QAction* action) { return action->text().remove(QLatin1Char('&')) == entry; });
    QVERIFY(chosen != actions.end());
    click(menu, menu->actionGeometry(*chosen).center());
}

// Clicks on a file in the dialog's list, once the list is read.
bool clickOnFile(QFileDialog* dialog, const QString& name, Qt::MouseButton button)
{
    auto* list = dialog->findChild<QListView*>(QStringLiteral("listView"));
    const auto file = [&] {
        const QModelIndexList found = list->model()->match(
            list->model()->index(0, 0, list->rootIndex()), Qt::DisplayRole, name, 1, Qt::MatchExactly);
        return list->visualRect(found.value(0));
    };
    if (!QTest::qWaitFor([&] { return !file().isEmpty(); })) return false;
    click(list->viewport(), file().center(), button);
    return true;
}

// The program that embeds the views, with the host's real `trustDialog`, and one view that may ask.
struct Program {
    std::unique_ptr<QWidget> window = std::make_unique<QWidget>();
    lcn_trusted_qt_host_v1_t table{};
    std::unique_ptr<FormAFileService> files;
    QTemporaryDir folder;
    std::vector<ChannelMsgKind> answers;
    ScopedFd fd;

    Program()
    {
        window->resize(900, 700);
        window->show();
        table.size = sizeof(table);
        table.version = LCN_TRUSTED_QT_HOST_VERSION;
        table.trust_dialog
            = [](void*, void* dialog) -> void* { return trustDialog(static_cast<QDialog*>(dialog)); };
        FormAFileServiceOptions options;
        options.hostTable = &table;
        options.parentWindow = window.get();
        files = std::make_unique<FormAFileService>(options);
        files->setActiveView(kView);
        QFile old(folder.filePath(QStringLiteral("old.txt")));
        if (old.open(QIODevice::WriteOnly)) old.write("old");
    }

    // The app asks. The dialog is there and in the folder of the test.
    QFileDialog* ask(bool save, const std::string& suggested = "from-the-app.txt")
    {
        ChannelMessage request;
        request.kind = save ? ChannelMsgKind::SaveReq : ChannelMsgKind::PickReq;
        request.seq = 7;
        request.title = "Notes";
        if (save) request.name = suggested;
        const auto reply = [this](const ChannelMessage& message, ScopedFd received) {
            answers.push_back(message.kind);
            fd = std::move(received);
        };
        const QString module = QStringLiteral("notes_ui");
        const QString instance = QStringLiteral("view");
        if (save) {
            files->handleSaveReq(kView, module, instance, request, reply);
        } else {
            files->handlePickReq(kView, module, instance, request, reply);
        }
        auto* dialog = shown<QFileDialog>();
        if (dialog != nullptr) {
            dialog->setDirectory(folder.path());
            dialog->setViewMode(QFileDialog::List);
            if (!QTest::qWaitForWindowExposed(dialog)) return nullptr;
        }
        return dialog;
    }

    bool answered(ChannelMsgKind kind) const { return answers == std::vector<ChannelMsgKind>{kind}; }
};

// What the dialog has put in front of itself: a menu or a box.
QWidget* menuInFront() { return QApplication::activePopupWidget(); }
QWidget* boxInFrontOf(const QFileDialog* dialog)
{
    QWidget* box = QApplication::activeModalWidget();
    return box != dialog ? box : nullptr;
}

// Which of them there are, and whether in the dialog to save or to open.
constexpr std::pair<bool, const char*> kInFront[] = {
    {true, "replace"},
    {true, "delete"},
    {false, "not found"},
    {true, "menu of a file"},
    {true, "menu of the columns"},
    {true, "menu of the side bar"},
};

// Brings up what `what` names in the dialog, as a person does it, and does `then` as soon as it is there. Returns
// whether it came. Qt's boxes and some menus run an event loop of their own inside the press, so a timer looks for them.
void bringUp(QFileDialog* dialog, const QString& what);
bool whileInFront(QFileDialog* dialog, const QString& what, const std::function<void()>& then)
{
    bool came = false;
    QTimer look;
    QObject::connect(&look, &QTimer::timeout, [&] {
        if (!(what.startsWith(QLatin1String("menu")) ? menuInFront() : boxInFrontOf(dialog))) return;
        look.stop();
        came = true;
        then();
    });
    look.start(10);
    bringUp(dialog, what);
    return QTest::qWaitFor([&] { return came; }, 10'000);
}

void bringUp(QFileDialog* dialog, const QString& what)
{
    if (what == QLatin1String("replace")) {
        click(button(dialog, QDialogButtonBox::Save));
    } else if (what == QLatin1String("not found")) {
        auto* name = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
        name->setText(QStringLiteral("nowhere.txt"));
        name->setFocus();
        QTest::keyClick(dialog->windowHandle(), Qt::Key_Return);
    } else if (what == QLatin1String("menu of a file")) {
        QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::RightButton));
    } else if (what == QLatin1String("menu of the columns")) {
        dialog->setViewMode(QFileDialog::Detail);
        auto* list = dialog->findChild<QTreeView*>(QStringLiteral("treeView"));
        click(list->header()->viewport(), {20, 5}, Qt::RightButton);
    } else if (what == QLatin1String("menu of the side bar")) {
        click(dialog->findChild<QListView*>(QStringLiteral("sidebar"))->viewport(), {20, 5}, Qt::RightButton);
    } else if (what == QLatin1String("delete")) {
        QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::RightButton));
        choose(qobject_cast<QMenu*>(QApplication::activePopupWidget()), QStringLiteral("Delete"));
    }
}

}  // namespace

class TestFileDialogs final : public QObject {
    Q_OBJECT

private slots:
    // Qt's own dialogs also where a real platform runs the tests: the system's cannot be pressed.
    void initTestCase() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs); }
    void aViewMayEndWhileItsDialogIsOpen();
    void aViewMayEndWhileSomethingIsInFront_data();
    void aViewMayEndWhileSomethingIsInFront();
    void theWindowMayGoWhileSomethingIsInFront_data() { aViewMayEndWhileSomethingIsInFront_data(); }
    void theWindowMayGoWhileSomethingIsInFront();
    void theProgramMayEndWhileSomethingIsInFront_data();
    void theProgramMayEndWhileSomethingIsInFront();
    void onLinuxNoDesktopDrawsTheDialog_data();
    void onLinuxNoDesktopDrawsTheDialog();
};

void TestFileDialogs::aViewMayEndWhileItsDialogIsOpen()
{
    Program program;
    const QPointer<QFileDialog> dialog = program.ask(true);
    QVERIFY(dialog);
    program.files->cancelViewOperations(kView);
    QVERIFY(!dialog || !dialog->isVisible());
    QTRY_VERIFY(!dialog);
    QVERIFY(program.answers.empty());
}

void TestFileDialogs::aViewMayEndWhileSomethingIsInFront_data()
{
    QTest::addColumn<bool>("save");
    QTest::addColumn<QString>("what");
    for (const auto& [save, what] : kInFront) QTest::newRow(what) << save << QString::fromLatin1(what);
}

// An app chooses when it ends, and what the person does in its dialog takes a while.
void TestFileDialogs::aViewMayEndWhileSomethingIsInFront()
{
    QFETCH(const bool, save);
    QFETCH(const QString, what);
    Program program;
    const QPointer<QFileDialog> dialog = program.ask(save, "old.txt");
    QVERIFY(dialog);
    QVERIFY(whileInFront(dialog, what, [&] {
        program.files->cancelViewOperations(kView);
        QVERIFY(!dialog || !dialog->isVisible());
        QVERIFY(!menuInFront());
        QVERIFY(!boxInFrontOf(dialog));
    }));
    QTRY_VERIFY(!dialog);
    QVERIFY(program.answers.empty());
    QVERIFY(QFile::exists(program.folder.filePath(QStringLiteral("old.txt"))));

    // And the next one may ask.
    QVERIFY(program.ask(true));
}

void TestFileDialogs::theWindowMayGoWhileSomethingIsInFront()
{
    QFETCH(const bool, save);
    QFETCH(const QString, what);
    Program program;
    const QPointer<QFileDialog> dialog = program.ask(save, "old.txt");
    QVERIFY(dialog);
    QVERIFY(whileInFront(dialog, what, [&] {
        program.window.reset();
        QVERIFY(!dialog || !dialog->isVisible());
        QVERIFY(!menuInFront());
        QVERIFY(!boxInFrontOf(dialog));
    }));
    QTRY_VERIFY(!dialog);
    QVERIFY(program.answered(save ? ChannelMsgKind::SaveErr : ChannelMsgKind::PickErr));
}

void TestFileDialogs::theProgramMayEndWhileSomethingIsInFront_data()
{
    QTest::addColumn<bool>("afterTheView");
    QTest::addColumn<bool>("save");
    QTest::addColumn<QString>("what");
    for (const auto& [save, what] : kInFront) {
        QTest::newRow(what) << false << save << QString::fromLatin1(what);
        QTest::addRow("%s, and the view before it", what) << true << save << QString::fromLatin1(what);
    }
}

// By itself, or just after the view: then the dialog has ended, and waits to be deleted.
void TestFileDialogs::theProgramMayEndWhileSomethingIsInFront()
{
    QFETCH(const bool, afterTheView);
    QFETCH(const bool, save);
    QFETCH(const QString, what);
    QPointer<QFileDialog> dialog;
    {
        Program program;
        QTimer::singleShot(0, [&] {
            dialog = program.ask(save, "old.txt");
            if (!dialog) return QCoreApplication::exit(1);
            const bool came = whileInFront(dialog, what, [&] {
                if (afterTheView) program.files->cancelViewOperations(kView);
                QCoreApplication::exit(0);
            });
            if (!came) QCoreApplication::exit(2);
        });
        QCOMPARE(QCoreApplication::exec(), 0);
    }
    QVERIFY(!dialog);
}

constexpr char kWhoDraws[] = "--who-draws";

const char* whoDraws(const QFileDialog* dialog)
{
    return dialog->findChild<QDialogButtonBox*>() != nullptr ? "Qt" : "the desktop";
}

void TestFileDialogs::onLinuxNoDesktopDrawsTheDialog_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("value");
    QTest::addColumn<QByteArray>("anyOther");
    QTest::newRow("GTK") << "XDG_CURRENT_DESKTOP" << "GNOME" << QByteArray("the desktop");
    // Without the portal's service, as here, Qt draws them all.
    QTest::newRow("the portal") << "QT_QPA_PLATFORMTHEME" << "xdgdesktopportal" << QByteArray("Qt");
    QTest::newRow("no name") << "XDG_CURRENT_DESKTOP" << "" << QByteArray("Qt");
}

// In a process of its own, since Qt reads the desktop's name once. It says who draws any other file dialog, and who the
// service's.
void TestFileDialogs::onLinuxNoDesktopDrawsTheDialog()
{
#if !defined(__linux__)
    QSKIP("the system draws the dialog here");
#else
    QFETCH(const QString, name);
    QFETCH(const QString, value);
    QFETCH(const QByteArray, anyOther);
    QVERIFY2(qEnvironmentVariableIsSet("DISPLAY"), "a desktop's plugins need a display: run this under Xvfb");
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("xcb"));
    environment.insert(name, value);
    QProcess process;
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(kWhoDraws)});
    QVERIFY(process.waitForFinished(60'000));
    const QByteArray errors = process.readAllStandardError();
    QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, errors.constData());
    QCOMPARE(process.readAllStandardOutput(), anyOther + ", Qt");
#endif
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if (argc == 2 && std::string_view(argv[1]) == kWhoDraws) {
        const QFileDialog anyOther;
        Program program;
        const auto* dialog = program.ask(true);
        if (dialog == nullptr) return 1;
        std::printf("%s, %s", whoDraws(&anyOther), whoDraws(dialog));
        return 0;
    }
    TestFileDialogs tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "tst_file_dialogs.moc"
