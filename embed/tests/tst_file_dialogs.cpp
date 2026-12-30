// tst_file_dialogs.cpp: the dialogs that the file service shows (§8), pressed as a person presses them: into the
// dialog's own window, where the platform's events go in [PRESENTATION-PROFILE.md §7.6, §8.1; G1166, G1188].

#include "lcn/qt/embed/FormAFileService.hpp"

#include <lcn/qt/TrustedDialog.h>

#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QShortcut>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QTreeView>
#include <QtTest/QtTest>
#include <private/qguiapplication_p.h>
#include <qpa/qplatformdialoghelper.h>
#include <qpa/qplatformtheme.h>
#include <qpa/qwindowsysteminterface.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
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

void click(QWidget* on, QPoint at, Qt::MouseButton button = Qt::LeftButton, bool twice = false)
{
    QWindow* window = on->window()->windowHandle();
    const QPoint where = on->mapTo(on->window(), at);
    QTest::mouseMove(window, where - QPoint(1, 1));
    QTest::mouseMove(window, where);
    QTest::mouseEvent(twice ? QTest::MouseDClick : QTest::MouseClick, window, button, Qt::NoModifier, where);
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

QListView* listOf(QFileDialog* dialog) { return dialog->findChild<QListView*>(QStringLiteral("listView")); }

// Where a file is in the dialog's list, once the list is read.
QRect placeOf(QFileDialog* dialog, const QString& name)
{
    QListView* list = listOf(dialog);
    const auto file = [&] {
        const QModelIndexList found = list->model()->match(
            list->model()->index(0, 0, list->rootIndex()), Qt::DisplayRole, name, 1, Qt::MatchExactly);
        return list->visualRect(found.value(0));
    };
    return QTest::qWaitFor([&] { return !file().isEmpty(); }) ? file() : QRect();
}

bool clickOnFile(QFileDialog* dialog, const QString& name, Qt::MouseButton button, bool twice = false)
{
    const QRect file = placeOf(dialog, name);
    if (file.isEmpty()) return false;
    click(listOf(dialog)->viewport(), file.center(), button, twice);
    return true;
}

QLineEdit* nameField(QFileDialog* dialog) { return dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit")); }

bool takesYes(const QDialog* dialog) { return dialog->property(kTakesYesProperty).toBool(); }
bool letTheMomentPass(const QDialog* dialog) { return QTest::qWaitFor([&] { return takesYes(dialog); }, 20'000); }

// A dialog's first moment is a minute long if it begins while this lives: no press is late, however slow the machine.
class LongMoment {
public:
    LongMoment() { QApplication::setDoubleClickInterval(60'000); }
    ~LongMoment() { QApplication::setDoubleClickInterval(before_); }
    LongMoment(const LongMoment&) = delete;
    LongMoment& operator=(const LongMoment&) = delete;

private:
    const int before_ = QApplication::doubleClickInterval();
};

// The program that embeds the views, with the host's real `trustDialog`, and one view that may ask.
struct Program {
    std::unique_ptr<QWidget> window = std::make_unique<QWidget>();
    lcn_trusted_qt_host_v1_t table{};
    std::unique_ptr<FormAFileService> files;
    QTemporaryDir folder;
    std::vector<ChannelMsgKind> answers;
    ScopedFd fd;

    // Without a word about `systemDialogs`, the library's own default decides who draws the dialogs.
    explicit Program(std::optional<bool> systemDialogs = false, bool visible = true)
    {
        window->resize(900, 700);
        window->setVisible(visible);
        table.size = sizeof(table);
        table.version = LCN_TRUSTED_QT_HOST_VERSION;
        table.trust_dialog
            = [](void*, void* dialog) -> void* { return trustDialog(static_cast<QDialog*>(dialog)); };
        FormAFileServiceOptions options;
        options.hostTable = &table;
        options.parentWindow = window.get();
        if (systemDialogs) options.systemDialogs = *systemDialogs;
        files = std::make_unique<FormAFileService>(options);
        files->setActiveView(kView);
        QFile old(folder.filePath(QStringLiteral("old.txt")));
        if (old.open(QIODevice::WriteOnly)) old.write("old");
    }

    void request(bool save, const std::string& suggested = "from-the-app.txt")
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
    }

    // The app asks. The dialog is there and in the folder of the test, and in its first moment.
    QFileDialog* askOnly(bool save, const std::string& suggested = "from-the-app.txt")
    {
        request(save, suggested);
        auto* dialog = shown<QFileDialog>();
        if (dialog != nullptr) {
            dialog->setDirectory(folder.path());
            dialog->setViewMode(QFileDialog::List);
            if (!QTest::qWaitForWindowExposed(dialog)) return nullptr;
        }
        return dialog;
    }

    // And the moment is over.
    QFileDialog* ask(bool save, const std::string& suggested = "from-the-app.txt")
    {
        QFileDialog* dialog = askOnly(save, suggested);
        return dialog && letTheMomentPass(dialog) ? dialog : nullptr;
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
// whether it came. Qt's boxes and some menus run an event loop of their own inside the press, so a timer looks for
// them.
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
        nameField(dialog)->setText(QStringLiteral("nowhere.txt"));
        nameField(dialog)->setFocus();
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
    void aNameFromTheAppIsNoYes();
    void typingOnAndReturnIsNoYes();
    void aRefusedClickLeavesTheName();
    void noMenuComesUnderARefusedClick();
    void aFolderOpensByADoubleClick();
    void aFileIsReplacedOnlyOnAYes();
    void theYesIsForTheFileThatWasAskedAbout();
    void toOpenAFileThePersonChoosesIt();
    void toOpenAFileChangesNone();
    void cancelCountsAtOnce();
    void theSystemsDialogWaitsForThePress_data();
    void theSystemsDialogWaitsForThePress();
    void theSystemsDialogWaitsForTheRelease();
    void theSystemsDialogWaitsForAHeldKey_data();
    void theSystemsDialogWaitsForAHeldKey();
    void theSystemsDialogMayBeCancelledWhileItWaits();
    void aDialogThatTheSystemDeclinesIsCancelled();
    void aViewMayEndWhileItsDialogIsOpen();
    void aViewMayEndWhileSomethingIsInFront_data();
    void aViewMayEndWhileSomethingIsInFront();
    void theWindowMayGoWhileSomethingIsInFront_data() { aViewMayEndWhileSomethingIsInFront_data(); }
    void theWindowMayGoWhileSomethingIsInFront();
    void theProgramGoesOnAfterAViewsEnd_data() { aViewMayEndWhileSomethingIsInFront_data(); }
    void theProgramGoesOnAfterAViewsEnd();
    void anEndedDialogTakesNoYes();
    void theProgramMayEndWhileSomethingIsInFront_data();
    void theProgramMayEndWhileSomethingIsInFront();
    void onLinuxNoDesktopDrawsTheDialog_data();
    void onLinuxNoDesktopDrawsTheDialog();
    void onMacTheButtonSaysForWhom();
};

// "Save" is the default button and the name is there, so the second click of a double click in the app, or a Return
// that was meant for it, would do.
void TestFileDialogs::aNameFromTheAppIsNoYes()
{
    Program program;
    QPointer<QFileDialog> dialog;
    QPushButton* save = nullptr;
    {
        const LongMoment longer;
        dialog = program.askOnly(true);
        QVERIFY(dialog);
        QCOMPARE(nameField(dialog)->text(), QStringLiteral("from-the-app.txt"));
        save = button(dialog, QDialogButtonBox::Save);
        QVERIFY(save->isEnabled() && save->isDefault());
        click(save);
        QVERIFY(dialog && dialog->isVisible());
        nameField(dialog)->setFocus();
        QTest::keyClick(dialog->windowHandle(), Qt::Key_Return);
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(program.answers.empty());
    }
    click(save);
    QVERIFY(letTheMomentPass(dialog));
    click(save);
    QTRY_VERIFY(program.answered(ChannelMsgKind::SaveOk));
}

// The person was typing in the app, and goes on in the field for the name, which offers the files that begin so.
void TestFileDialogs::typingOnAndReturnIsNoYes()
{
    const LongMoment longer;
    Program program;
    QPointer<QFileDialog> dialog = program.askOnly(true);
    QVERIFY(dialog);
    QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::LeftButton));  // the folder is read
    nameField(dialog)->setFocus();
    nameField(dialog)->selectAll();
    QTest::keyClick(dialog->windowHandle(), Qt::Key_O);
    QCOMPARE(nameField(dialog)->text(), QStringLiteral("o"));
    QTRY_VERIFY(nameField(dialog)->completer()->popup()->isVisible());
    QTest::keyClick(dialog->windowHandle(), Qt::Key_Return);
    QVERIFY(dialog && dialog->isVisible());
    QVERIFY(!boxInFrontOf(dialog));
    QVERIFY(program.answers.empty());
}

// Qt's list puts the file that is marked into the field for the name, also when the mouse only goes over it with the
// button down.
void TestFileDialogs::aRefusedClickLeavesTheName()
{
    const LongMoment longer;
    Program program;
    QFileDialog* dialog = program.askOnly(true);
    QVERIFY(dialog);
    const QRect place = placeOf(dialog, QStringLiteral("old.txt"));
    QVERIFY(!place.isEmpty());
    const QPoint file = listOf(dialog)->viewport()->mapTo(dialog, place.center());
    QTest::mousePress(dialog->windowHandle(), Qt::LeftButton, Qt::NoModifier, file);
    QTest::mouseMove(dialog->windowHandle(), file + QPoint(1, 0));
    QTest::mouseRelease(dialog->windowHandle(), Qt::LeftButton, Qt::NoModifier, file + QPoint(1, 0));
    QCOMPARE(nameField(dialog)->text(), QStringLiteral("from-the-app.txt"));
    QVERIFY(!listOf(dialog)->selectionModel()->hasSelection());
    QCOMPARE(dialog->focusWidget(), nameField(dialog));
}

void TestFileDialogs::noMenuComesUnderARefusedClick()
{
    const LongMoment longer;
    Program program;
    QFileDialog* dialog = program.askOnly(true, "old.txt");
    QVERIFY(dialog);
    bool came = false;
    QTimer look;  // the menu runs an event loop of its own
    connect(&look, &QTimer::timeout, [&] {
        if (menuInFront() == nullptr) return;
        came = true;
        menuInFront()->close();
    });
    look.start(10);
    QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::RightButton));
    QTest::qWait(100);
    QVERIFY(!came);
}

// The first click makes an "Open" out of "Save". Where that word is long, as in some languages, the buttons move, but
// the second click is still the person's.
void TestFileDialogs::aFolderOpensByADoubleClick()
{
    struct LongWord : QTranslator {
        bool isEmpty() const override { return false; }
        QString translate(const char*, const char* text, const char*, int) const override
        {
            return std::string_view(text) == "&Open" ? QStringLiteral("&Open what is chosen in the list") : QString();
        }
    } language;
    QVERIFY(QCoreApplication::installTranslator(&language));
    Program program;
    QVERIFY(QDir(program.folder.path()).mkdir(QStringLiteral("a folder")));
    QFileDialog* dialog = program.ask(true);
    QVERIFY(dialog);
    const LongMoment longer;
    QVERIFY(clickOnFile(dialog, QStringLiteral("a folder"), Qt::LeftButton));
    QTRY_VERIFY(!takesYes(dialog));
    QVERIFY(clickOnFile(dialog, QStringLiteral("a folder"), Qt::LeftButton, true));
    QTRY_COMPARE(dialog->directory().dirName(), QStringLiteral("a folder"));
    click(button(dialog, QDialogButtonBox::Save));
    QVERIFY(dialog->isVisible());
}

void TestFileDialogs::aFileIsReplacedOnlyOnAYes()
{
    Program program;
    QFileDialog* dialog = program.ask(true, "old.txt");
    QVERIFY(dialog);
    const auto asked = [&]() -> QMessageBox* {
        bool inALoopOfItsOwn = false;
        QTimer::singleShot(0, [&] {
            inALoopOfItsOwn = QThread::currentThread()->loopLevel() > 0;
            if (inALoopOfItsOwn) boxInFrontOf(dialog)->close();
        });
        click(button(dialog, QDialogButtonBox::Save));
        if (inALoopOfItsOwn) return nullptr;
        auto* question = qobject_cast<QMessageBox*>(boxInFrontOf(dialog));
        return question && QTest::qWaitForWindowExposed(question) ? question : nullptr;
    };
    {
        const LongMoment longer;
        QPointer<QMessageBox> question = asked();
        QVERIFY(question);
        QCOMPARE(question->text(), QStringLiteral("old.txt already exists.\nDo you want to replace it?"));
        QCOMPARE(question->textFormat(), Qt::PlainText);
        QCOMPARE(question->defaultButton(), question->button(QMessageBox::No));
        click(question->button(QMessageBox::Yes));
        QVERIFY(question && question->isVisible());
        QCOMPARE(question->focusWidget(), question->button(QMessageBox::No));
        click(question->button(QMessageBox::No));
        QTRY_VERIFY(!question);
        QVERIFY(dialog->isVisible());
        QTRY_VERIFY(!takesYes(dialog));  // the No may be the first click of two
    }
    click(button(dialog, QDialogButtonBox::Save));
    QVERIFY(!boxInFrontOf(dialog));
    QVERIFY(letTheMomentPass(dialog));
    QPointer<QMessageBox> question = asked();
    QVERIFY(question);
    QVERIFY(letTheMomentPass(question));
    click(question->button(QMessageBox::Yes));
    QTRY_VERIFY(program.answered(ChannelMsgKind::SaveOk));
    QTRY_VERIFY(!question);
}

// If the file goes away while the question is open, the list marks the next one, and the name follows.
void TestFileDialogs::theYesIsForTheFileThatWasAskedAbout()
{
    Program program;
    const QString old = program.folder.filePath(QStringLiteral("old.txt"));
    const QString other = program.folder.filePath(QStringLiteral("other.txt"));
    QVERIFY(QFile::copy(old, other));
    QFileDialog* dialog = program.ask(true);
    QVERIFY(dialog);
    QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::LeftButton));
    QTRY_COMPARE(nameField(dialog)->text(), QStringLiteral("old.txt"));
    QVERIFY(letTheMomentPass(dialog));
    const auto asksAbout = [&](const QString& name) {
        click(button(dialog, QDialogButtonBox::Save));
        auto* question = qobject_cast<QMessageBox*>(boxInFrontOf(dialog));
        return question && question->text().startsWith(name) && letTheMomentPass(question) ? question : nullptr;
    };
    QMessageBox* question = asksAbout(QStringLiteral("old.txt"));
    QVERIFY(question);
    QVERIFY(QFile::remove(old));
    QTRY_COMPARE_WITH_TIMEOUT(nameField(dialog)->text(), QStringLiteral("other.txt"), 20'000);
    click(question->button(QMessageBox::Yes));
    QVERIFY(program.answers.empty());
    QVERIFY(dialog->isVisible());

    QVERIFY(letTheMomentPass(dialog));
    question = asksAbout(QStringLiteral("other.txt"));
    QVERIFY(question);
    click(question->button(QMessageBox::Yes));
    QTRY_VERIFY(program.answered(ChannelMsgKind::SaveOk));
}

void TestFileDialogs::toOpenAFileThePersonChoosesIt()
{
    Program program;
    QPointer<QFileDialog> dialog;
    {
        const LongMoment longer;
        dialog = program.askOnly(false);
        QVERIFY(dialog);
        QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::LeftButton, true));
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(dialog->selectedFiles().value(0) != program.folder.filePath(QStringLiteral("old.txt")));
    }
    click(button(dialog, QDialogButtonBox::Open));
    QVERIFY(letTheMomentPass(dialog));
    // Nothing is chosen, so there is nothing to say yes to.
    QVERIFY(!button(dialog, QDialogButtonBox::Open)->isEnabled());
    nameField(dialog)->setFocus();
    QTest::keyClick(dialog->windowHandle(), Qt::Key_Return);
    QVERIFY(dialog->isVisible());
    QVERIFY(!boxInFrontOf(dialog));

    QVERIFY(clickOnFile(dialog, QStringLiteral("old.txt"), Qt::LeftButton, true));
    QTRY_VERIFY(program.answered(ChannelMsgKind::PickOk));
}

void TestFileDialogs::toOpenAFileChangesNone()
{
    Program program;
    QFileDialog* dialog = program.ask(false);
    QVERIFY(dialog);
    QStringList mayChange;
    QVERIFY(whileInFront(dialog, QStringLiteral("menu of a file"), [&] {
        for (const QAction* action : menuInFront()->actions()) {
            if (action->isEnabled() && !action->isSeparator() && !action->isCheckable()) mayChange << action->text();
        }
        menuInFront()->close();
    }));
    QCOMPARE(mayChange, QStringList());
    QVERIFY(!dialog->findChild<QToolButton*>(QStringLiteral("newFolderButton"))->isEnabled());
}

void TestFileDialogs::cancelCountsAtOnce()
{
    const LongMoment longer;
    for (const bool save : {true, false}) {
        Program program;
        QFileDialog* dialog = program.askOnly(save);
        QVERIFY(dialog);
        click(button(dialog, QDialogButtonBox::Cancel));
        QTRY_VERIFY(program.answered(save ? ChannelMsgKind::SaveErr : ChannelMsgKind::PickErr));
    }
}

// The system's dialog cannot be pressed here, so in these rows Qt draws it. When it opens is the same.
void TestFileDialogs::theSystemsDialogWaitsForThePress_data()
{
    QTest::addColumn<int>("press");
    QTest::newRow("a click") << 0;
    QTest::newRow("a double click") << 1;
    QTest::newRow("a key") << 2;
    QTest::newRow("a click that waited while the program stood still") << 3;
    // Its Return belongs to the input method, and no window gets it.
    QTest::newRow("the end of an input method's word") << 4;
}

void TestFileDialogs::theSystemsDialogWaitsForThePress()
{
    QFETCH(const int, press);
    Program program(true);
    QVERIFY(QTest::qWaitForWindowExposed(program.window.get()));
    QWindow* window = program.window->windowHandle();
    const QPoint at(20, 20);
    {
        const LongMoment longer;
        if (press == 0) QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at);
        if (press == 1) QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, at);
        if (press == 2) QTest::keyClick(window, Qt::Key_Return);
        if (press == 4) {
            QLineEdit field;
            QInputMethodEvent word;
            word.setCommitString(QStringLiteral("a word"));
            QCoreApplication::sendEvent(&field, &word);
            QCOMPARE(field.text(), QStringLiteral("a word"));
        }
        program.request(true);
        if (press == 3) {
            using System = QWindowSystemInterface;
            const QPoint global = program.window->mapToGlobal(at);
            System::handleMouseEvent<System::AsynchronousDelivery>(
                window, at, global, Qt::LeftButton, Qt::LeftButton, QEvent::MouseButtonPress);
            System::handleMouseEvent<System::AsynchronousDelivery>(
                window, at, global, Qt::NoButton, Qt::LeftButton, QEvent::MouseButtonRelease);
            QThread::msleep(200);
        }
        QTest::qWait(300);
        QVERIFY(!shown<QFileDialog>());
        QVERIFY(program.answers.empty());
    }
    QTRY_VERIFY(shown<QFileDialog>());
}

void TestFileDialogs::theSystemsDialogWaitsForTheRelease()
{
    Program program(true);
    QVERIFY(QTest::qWaitForWindowExposed(program.window.get()));
    QWindow* window = program.window->windowHandle();
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, {20, 20});
    program.request(true);
    QTest::qWait(3 * firstMomentMs());
    QVERIFY(!shown<QFileDialog>());
    QElapsedTimer sinceTheRelease;
    sinceTheRelease.start();
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, {20, 20});
    QTRY_VERIFY(shown<QFileDialog>());
    QVERIFY2(sinceTheRelease.elapsed() >= firstMomentMs(), qPrintable(QString::number(sinceTheRelease.elapsed())));
}

// While the key repeats. One that does not repeat brings no more presses, and its release may never come.
void TestFileDialogs::theSystemsDialogWaitsForAHeldKey_data()
{
    QTest::addColumn<QString>("shortcut");
    QTest::addColumn<int>("called");
    QTest::addColumn<bool>("rolled");
    QTest::newRow("a key") << QString() << 0 << false;
    // No window gets the press of such a key.
    QTest::newRow("a key that a shortcut takes") << "Return" << 1 << false;
    QTest::newRow("the first key of a shortcut") << "Return, A" << 0 << false;
    QTest::newRow("the second key of a shortcut") << "A, Return" << 1 << false;
    QTest::newRow("the second key, pressed while the first is down") << "A, Return" << 1 << true;
}

void TestFileDialogs::theSystemsDialogWaitsForAHeldKey()
{
    QFETCH(const QString, shortcut);
    QFETCH(const int, called);
    QFETCH(const bool, rolled);
    Program program(true);
    QVERIFY(QTest::qWaitForWindowExposed(program.window.get()));
    QWindow* window = program.window->windowHandle();
    int taken = 0;
    const QShortcut theApps(
        QKeySequence(shortcut), program.window.get(), [&] { ++taken; }, Qt::ApplicationShortcut);
    if (shortcut.startsWith(QLatin1Char('A'))) {
        QTest::keyPress(window, Qt::Key_A);
        if (!rolled) QTest::keyRelease(window, Qt::Key_A);
        QTest::qWait(2 * firstMomentMs());
    }
    QElapsedTimer sinceThePress;
    sinceThePress.start();
    QTest::keyPress(window, Qt::Key_Return);
    QCOMPARE(taken, called);
    if (rolled) QTest::keyRelease(window, Qt::Key_A);
    program.request(true);
    QTRY_VERIFY(shown<QFileDialog>());
    QVERIFY2(sinceThePress.elapsed() >= 2000, qPrintable(QString::number(sinceThePress.elapsed())));
    QTest::keyRelease(window, Qt::Key_Return);
}

void TestFileDialogs::theSystemsDialogMayBeCancelledWhileItWaits()
{
    Program program(true);
    QVERIFY(QTest::qWaitForWindowExposed(program.window.get()));
    QTest::mouseClick(program.window->windowHandle(), Qt::LeftButton, Qt::NoModifier, {20, 20});
    program.request(true);
    program.files->cancelViewOperations(kView);
    QTest::qWait(3 * firstMomentMs());
    QVERIFY(!shown<QFileDialog>());

    QTest::mouseClick(program.window->windowHandle(), Qt::LeftButton, Qt::NoModifier, {20, 20});
    program.answers.clear();
    program.request(true);
    program.window.reset();
    QTRY_VERIFY(program.answered(ChannelMsgKind::SaveErr));
    QTest::qWait(3 * firstMomentMs());
    QVERIFY(!shown<QFileDialog>());
}

// Then Qt would draw one at the last moment, that names no Cancel and has Qt's own "Replace it?".
void TestFileDialogs::aDialogThatTheSystemDeclinesIsCancelled()
{
    struct Declines final : QPlatformFileDialogHelper {
        bool defaultNameFilterDisables() const override { return false; }
        void setDirectory(const QUrl&) override {}
        QUrl directory() const override { return {}; }
        void selectFile(const QUrl&) override {}
        QList<QUrl> selectedFiles() const override { return {}; }
        void setFilter() override {}
        void selectNameFilter(const QString&) override {}
        QString selectedNameFilter() const override { return {}; }
        void exec() override {}
        bool show(Qt::WindowFlags, Qt::WindowModality, QWindow*) override { return false; }
        void hide() override {}
    };
    struct Theme final : QPlatformTheme {
        bool usePlatformNativeDialog(DialogType type) const override { return type == FileDialog; }
        QPlatformDialogHelper* createPlatformDialogHelper(DialogType) const override { return new Declines; }
    } theme;
    const auto restore = qScopeGuard([before = std::exchange(QGuiApplicationPrivate::platform_theme, &theme)] {
        QGuiApplicationPrivate::platform_theme = before;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    });
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, false);
    QTest::ignoreMessage(QtWarningMsg,
        "The system did not draw the file dialog that notes_ui asked for. The request ends as cancelled.");
    Program program(true);
    program.request(true);
    const auto* dialog = program.window->findChild<QFileDialog*>();
    QVERIFY(dialog && dialog->findChild<QDialogButtonBox*>() == nullptr);
    QTRY_VERIFY(program.answered(ChannelMsgKind::SaveErr));
    QVERIFY(!shown<QFileDialog>());
}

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

// As in a real program: its own loop is the first, and what is in front of the dialog runs the second.
void TestFileDialogs::theProgramGoesOnAfterAViewsEnd()
{
    QFETCH(const bool, save);
    QFETCH(const QString, what);
    Program program;
    QPointer<QFileDialog> dialog;
    bool ended = false;
    QTimer::singleShot(0, [&] {
        dialog = program.ask(save, "old.txt");
        if (!dialog) return QCoreApplication::exit(1);
        const bool came = whileInFront(dialog, what, [&] {
            program.files->cancelViewOperations(kView);
            ended = (!dialog || !dialog->isVisible()) && !menuInFront() && !boxInFrontOf(dialog);
        });
        if (!came) QCoreApplication::exit(2);
    });
    QTimer look;
    connect(&look, &QTimer::timeout, [&] {
        if (ended && !dialog) QCoreApplication::exit(0);
    });
    look.start(10);
    QTimer::singleShot(60'000, &look, [] { QCoreApplication::exit(3); });
    QCOMPARE(QCoreApplication::exec(), 0);
    QVERIFY(program.answers.empty());
    QVERIFY(QFile::exists(program.folder.filePath(QStringLiteral("old.txt"))));
}

// It waits, hidden, until it can be deleted. A press that names a button, as a screen reader's does, still reaches it.
void TestFileDialogs::anEndedDialogTakesNoYes()
{
    Program program;
    QFileDialog* dialog = program.ask(true, "old.txt");
    QVERIFY(dialog);
    const QSignalSpy finished(dialog, &QDialog::finished);
    const QSignalSpy chosen(dialog, &QFileDialog::fileSelected);
    click(button(dialog, QDialogButtonBox::Save));
    auto* question = qobject_cast<QMessageBox*>(boxInFrontOf(dialog));
    QVERIFY(question);
    program.files->cancelViewOperations(kView);
    question->button(QMessageBox::Yes)->click();
    button(dialog, QDialogButtonBox::Save)->click();
    QCOMPARE(finished.count(), 1);
    QCOMPARE(chosen.count(), 0);
    QVERIFY(program.answers.empty());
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

constexpr char kForWhom[] = "--for-whom";

// The system's dialog is a sheet there, and shows no title. In a process of its own, on the Mac's real windows; it ends
// before the dialog opens, so nothing comes on the screen.
void TestFileDialogs::onMacTheButtonSaysForWhom()
{
#if !defined(__APPLE__)
    QSKIP("the dialog's title says it here");
#else
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("cocoa"));
    environment.insert(QStringLiteral("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM"), QStringLiteral("1"));
    QProcess process;
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(kForWhom)});
    QVERIFY(process.waitForFinished(60'000));
    const QByteArray errors = process.readAllStandardError();
    QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, errors.constData());
    QCOMPARE(process.readAllStandardOutput(), "the desktop: Save for “notes_ui”, the desktop: Open for “notes_ui”, ");
#endif
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if (argc == 2 && std::string_view(argv[1]) == kForWhom) {
        for (const bool save : {true, false}) {
            Program program(std::nullopt, false);
            program.request(save);
            const auto* dialog = program.window->findChild<QFileDialog*>();
            if (dialog == nullptr) return 1;
            std::printf("%s: %s, ", whoDraws(dialog), qPrintable(dialog->labelText(QFileDialog::Accept)));
        }
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == kWhoDraws) {
        const QFileDialog anyOther;
        Program program(std::nullopt);
        program.request(true);
        const auto* dialog = program.window->findChild<QFileDialog*>();  // the system's would open later
        if (dialog == nullptr) return 1;
        std::printf("%s, %s", whoDraws(&anyOther), whoDraws(dialog));
        return 0;
    }
    TestFileDialogs tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "tst_file_dialogs.moc"
