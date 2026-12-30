// The first moment of a trusted dialog that names its Cancel (TrustedDialog.h) [G1166]: an app chooses when a dialog
// comes up, so a press on its way to the app must not be the yes. Presses go into the dialog's own window, as a
// platform's do. Where a row needs a press that is too early, the moment is a minute long, so no slow machine can end
// it.
#include <lcn/qt/TrustedDialog.h>

#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTest>
#include <QThread>
#include <QVBoxLayout>
#include <qpa/qwindowsysteminterface.h>

#include <functional>
#include <memory>

using namespace lcn::qt;

namespace {

// The moments that begin while it lives are a minute long.
class LongMoment {
public:
    LongMoment() { QApplication::setDoubleClickInterval(60'000); }
    ~LongMoment() { QApplication::setDoubleClickInterval(m_before); }
    LongMoment(const LongMoment&) = delete;
    LongMoment& operator=(const LongMoment&) = delete;

private:
    const int m_before = QApplication::doubleClickInterval();
};

// Asks where to save, as Qt's file dialog does: "Save" is the default button, a double click in the list is a yes too,
// and the field for the name has the focus.
struct SaveDialog {
    QWidget main;
    QDialog dialog{&main};
    QLineEdit* name = new QLineEdit(QStringLiteral("from-the-app.txt"));
    QListWidget* list = new QListWidget;
    QPushButton* save = nullptr;
    QPushButton* cancel = nullptr;

    explicit SaveDialog(bool namesItsCancel = true)
    {
        list->addItem(QStringLiteral("a file"));
        auto* box = new QDialogButtonBox(QDialogButtonBox::Cancel);
        cancel = box->button(QDialogButtonBox::Cancel);
        cancel->setText(QStringLiteral("&Cancel"));
        cancel->setProperty(kCancelProperty, namesItsCancel);
        save = box->addButton(QStringLiteral("&Save"), QDialogButtonBox::AcceptRole);
        auto* layout = new QVBoxLayout(&dialog);
        layout->addWidget(name);
        layout->addWidget(list);
        layout->addWidget(box);
        save->setDefault(true);
        QObject::connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        QObject::connect(list, &QListWidget::itemActivated, &dialog, &QDialog::accept);
        dialog.setWindowModality(Qt::WindowModal);
        trustDialog(&dialog);
        main.show();
    }

    bool open()
    {
        dialog.open();
        dialog.activateWindow();
        if (!QTest::qWaitForWindowActive(&dialog)) return false;
        name->setFocus();
        return true;
    }

    bool takesYes() const { return dialog.property(kTakesYesProperty).toBool(); }
    bool openAndLetTheMomentPass() { return open() && QTest::qWaitFor([this] { return takesYes(); }, 20'000); }

    void click(QWidget* on, bool twice = false)
    {
        const QPoint at = on->mapTo(&dialog, on->rect().center());
        if (twice) {
            QTest::mouseDClick(dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, at);
        } else {
            QTest::mouseClick(dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, at);
        }
    }

    QPoint theFile() const
    {
        return list->viewport()->mapTo(&dialog, list->visualItemRect(list->item(0)).center());
    }
    void doubleClickTheFile()
    {
        QTest::mouseDClick(dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, theFile());
    }

    void key(QWidget* on, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        on->setFocus();
        QTest::keyClick(dialog.windowHandle(), key, modifiers);
    }
};

using Press = std::function<void(SaveDialog&)>;

}  // namespace

Q_DECLARE_METATYPE(Press)

class FirstMomentTest : public QObject {
    Q_OBJECT

private slots:
    void aPressThatComesTooEarlyIsNoYes_data()
    {
        QTest::addColumn<Press>("press");
        const auto row = [](const char* name, const Press& press) { QTest::newRow(name) << press; };
        row("a click", [](SaveDialog& d) { d.click(d.save); });
        row("a double click", [](SaveDialog& d) { d.click(d.save, true); });
        row("Space on the button", [](SaveDialog& d) { d.key(d.save, Qt::Key_Space); });
        row("Return on the button", [](SaveDialog& d) { d.key(d.save, Qt::Key_Return); });
        row("Return in the field", [](SaveDialog& d) { d.key(d.name, Qt::Key_Return); });
        row("Enter in the field", [](SaveDialog& d) { d.key(d.name, Qt::Key_Enter, Qt::KeypadModifier); });
        row("Return in the list", [](SaveDialog& d) {
            d.list->setCurrentRow(0);
            d.key(d.list, Qt::Key_Return);
        });
        row("a double click in the list", [](SaveDialog& d) { d.doubleClickTheFile(); });
#ifndef Q_OS_DARWIN  // there Qt reads no mnemonics
        row("Alt with the button's letter", [](SaveDialog& d) { d.key(d.name, Qt::Key_S, Qt::AltModifier); });
#endif
    }
    void aPressThatComesTooEarlyIsNoYes()
    {
        QFETCH(const Press, press);
        SaveDialog d;
        {
            const LongMoment longer;
            QVERIFY(d.open());
            press(d);
            QVERIFY(d.dialog.isVisible());
            QVERIFY(!d.takesYes());
            QVERIFY(d.save->isEnabled());
        }
        d.click(d.save);  // too early as well, and the moment that begins now has the usual length
        QVERIFY(d.dialog.isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
        press(d);
        QTRY_VERIFY(!d.dialog.isVisible());
        QCOMPARE(d.dialog.result(), int(QDialog::Accepted));
    }

    // A click on a file changes the name, and so what "Save" means later.
    void theListTakesNoClickEither()
    {
        SaveDialog d;
        {
            const LongMoment longer;
            QVERIFY(d.open());
            QTest::mouseClick(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile());
            QVERIFY(d.list->selectedItems().isEmpty());
        }
        QTest::mouseClick(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile());
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
        QTest::mouseClick(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile());
        QCOMPARE(d.list->selectedItems().size(), 1);
    }

    // Qt gives the focus with the press, before the button sees it. On "Save", Space would be the yes after the moment.
    void aRefusedClickMovesNoFocus()
    {
        const LongMoment longer;
        SaveDialog d;
        QVERIFY(d.open());
        d.click(d.save);
        QCOMPARE(d.dialog.focusWidget(), d.name);
        d.click(d.save, true);
        QCOMPARE(d.dialog.focusWidget(), d.name);
        d.doubleClickTheFile();
        QCOMPARE(d.dialog.focusWidget(), d.name);
        d.name->clearFocus();
        d.click(d.save);
        QCOMPARE(d.dialog.focusWidget(), d.cancel);
    }

    // A list goes by its last press, which may be older than the moment, and marks what the mouse is moved to. Where
    // the desktop opens files with one click, the release is the yes.
    void aRefusedPressTakesItsReleaseAlong()
    {
        SaveDialog d;
        d.list->setStyleSheet(QStringLiteral("activate-on-singleclick: 1"));
        const auto press = [&] {
            QTest::mousePress(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile());
            QTest::mouseMove(d.dialog.windowHandle(), d.theFile() + QPoint(1, 0));
        };
        const auto release = [&] {
            QTest::mouseRelease(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile() + QPoint(1, 0));
        };
        QVERIFY(d.openAndLetTheMomentPass());
        press();
        release();
        QVERIFY(!d.dialog.isVisible());
        d.list->clearSelection();
        {
            const LongMoment longer;
            QVERIFY(d.open());
            press();
            QVERIFY(d.list->selectedItems().isEmpty());
            release();
            QVERIFY(d.dialog.isVisible());
        }
        d.click(d.save);
        press();
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
        release();
        QVERIFY(d.dialog.isVisible());
        press();
        release();
        QVERIFY(!d.dialog.isVisible());
    }

    // Its lines would act at once. On Windows it comes with the release, which can be after the moment.
    void aRefusedPressBringsNoMenu_data()
    {
        QTest::addColumn<Qt::ContextMenuTrigger>("trigger");
        QTest::newRow("with the press") << Qt::ContextMenuTrigger::Press;
        QTest::newRow("with the release") << Qt::ContextMenuTrigger::Release;
    }
    void aRefusedPressBringsNoMenu()
    {
        QFETCH(const Qt::ContextMenuTrigger, trigger);
        QStyleHints* hints = QGuiApplication::styleHints();
        const auto restore
            = qScopeGuard([hints, before = hints->contextMenuTrigger()] { hints->setContextMenuTrigger(before); });
        hints->setContextMenuTrigger(trigger);
        SaveDialog d;
        d.list->setContextMenuPolicy(Qt::CustomContextMenu);
        const QSignalSpy menus(d.list, &QWidget::customContextMenuRequested);
        const auto press
            = [&] { QTest::mousePress(d.dialog.windowHandle(), Qt::RightButton, Qt::NoModifier, d.theFile()); };
        const auto release
            = [&] { QTest::mouseRelease(d.dialog.windowHandle(), Qt::RightButton, Qt::NoModifier, d.theFile()); };
        {
            const LongMoment longer;
            QVERIFY(d.open());
            press();
            release();
            QCOMPARE(menus.count(), 0);
        }
        press();
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
        release();
        QCOMPARE(menus.count(), 0);
        press();
        release();
        QCOMPARE(menus.count(), 1);
    }

    void itLastsAsLongAsADoubleClickMay()
    {
        const int before = QApplication::doubleClickInterval();
        const auto restore = qScopeGuard([before] { QApplication::setDoubleClickInterval(before); });
        QApplication::setDoubleClickInterval(2'000);
        QElapsedTimer sinceItOpened;
        sinceItOpened.start();
        SaveDialog d;
        QVERIFY(d.openAndLetTheMomentPass());
        QVERIFY2(sinceItOpened.elapsed() >= 2'000, qPrintable(QString::number(sinceItOpened.elapsed())));
    }

    // A completer's popup is a window of its own, and hands Return on to its field without an event filter seeing it.
    void aCompletersPopupIsAPartOfTheDialog()
    {
        const LongMoment longer;
        SaveDialog d;
        auto* completer = new QCompleter({QStringLiteral("old.txt"), QStringLiteral("other.txt")}, d.name);
        d.name->setCompleter(completer);
        connect(d.name, &QLineEdit::returnPressed, &d.dialog, &QDialog::accept);
        QVERIFY(d.open());
        d.name->selectAll();
        d.key(d.name, Qt::Key_O);
        QCOMPARE(d.name->text(), QStringLiteral("o"));
        QTRY_VERIFY(completer->popup()->isVisible());
        QTest::keyClick(d.dialog.windowHandle(), Qt::Key_Return);
        QVERIFY(d.dialog.isVisible());
        QTest::keyClick(d.dialog.windowHandle(), Qt::Key_Escape);
        QVERIFY(!completer->popup()->isVisible());
        QVERIFY(d.dialog.isVisible());
    }

    void aButtonThatIsMadeLaterIsHeldToo()
    {
        const LongMoment longer;
        SaveDialog d;
        QVERIFY(d.open());
        QPushButton late(QStringLiteral("Save anyway"), &d.dialog);
        late.setGeometry(0, 0, 80, 30);
        late.show();
        bool pressed = false;
        connect(&late, &QPushButton::clicked, [&pressed] { pressed = true; });
        d.click(&late);
        QVERIFY(!pressed);
    }

    // The program stood still, and the window system's press waited: it was made before the person could see the dialog.
    void aPressThatWaitedIsTooEarly()
    {
        SaveDialog d;
        QVERIFY(d.open());
        QTRY_VERIFY(!d.takesYes());
        const QPoint at = d.save->mapTo(&d.dialog, d.save->rect().center());
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::AsynchronousDelivery>(
                d.dialog.windowHandle(), at, d.dialog.mapToGlobal(at),
                type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::LeftButton, type);
        }
        QThread::msleep(static_cast<unsigned long>(2 * firstMomentMs()));
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
        QVERIFY(d.dialog.isVisible());
    }

    void cancelCountsAtOnce_data()
    {
        QTest::addColumn<Press>("press");
        const auto row = [](const char* name, const Press& press) { QTest::newRow(name) << press; };
        row("a click", [](SaveDialog& d) { d.click(d.cancel); });
        row("Space on the button", [](SaveDialog& d) { d.key(d.cancel, Qt::Key_Space); });
        row("Return on the button", [](SaveDialog& d) { d.key(d.cancel, Qt::Key_Return); });
        row("Esc in the field", [](SaveDialog& d) { d.key(d.name, Qt::Key_Escape); });
        row("Esc on the other button", [](SaveDialog& d) { d.key(d.save, Qt::Key_Escape); });
#ifndef Q_OS_DARWIN
        row("Alt with the button's letter", [](SaveDialog& d) { d.key(d.name, Qt::Key_C, Qt::AltModifier); });
#endif
    }
    void cancelCountsAtOnce()
    {
        QFETCH(const Press, press);
        const LongMoment longer;
        SaveDialog d;
        QVERIFY(d.open());
        press(d);
        QTRY_VERIFY(!d.dialog.isVisible());
        QCOMPARE(d.dialog.result(), int(QDialog::Rejected));
    }

    // A button that is no default one by the focus leaves Return to the dialog, which gives it to the default button.
    void returnOnSuchACancelIsNoYes()
    {
        const LongMoment longer;
        SaveDialog d;
        d.cancel->setAutoDefault(false);
        QVERIFY(d.open());
        d.key(d.cancel, Qt::Key_Return);
        QVERIFY(d.dialog.isVisible());
    }

    void typingAndTabWorkAtOnce()
    {
        const LongMoment longer;
        SaveDialog d;
        QVERIFY(d.open());
        d.name->clear();
        QTest::keyClicks(d.name, QStringLiteral("mine"));
        QCOMPARE(d.name->text(), QStringLiteral("mine"));
        d.key(d.save, Qt::Key_Tab);
        QVERIFY(!d.save->hasFocus());
        QVERIFY(!d.takesYes());
    }

    // Nobody types a password by mistake, and a prompt for one is answered with Return.
    void aSecretFieldTakesReturnAtOnce()
    {
        const LongMoment longer;
        SaveDialog d;
        d.name->setEchoMode(QLineEdit::Password);
        QVERIFY(d.open());
        d.key(d.name, Qt::Key_Return);
        QTRY_VERIFY(!d.dialog.isVisible());
        QCOMPARE(d.dialog.result(), int(QDialog::Accepted));
    }

    // A screen reader's press names the button, and does not come from where the mouse happens to be.
    void aPressThatNamesTheButtonCountsAtOnce()
    {
        const LongMoment longer;
        SaveDialog d;
        QVERIFY(d.open());
        d.save->click();
        QVERIFY(!d.dialog.isVisible());
    }

    // It can wait behind another dialog until it is on the screen.
    void itBeginsWithTheFirstPicture()
    {
        SaveDialog d;
        d.dialog.setUpdatesEnabled(false);
        QVERIFY(d.open());
        QTest::qWait(2 * firstMomentMs());
        QVERIFY(!d.takesYes());
        d.click(d.save);
        QVERIFY(d.dialog.isVisible());
        d.dialog.setUpdatesEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(d.takesYes(), 20'000);
    }

    void itBeginsAgain_data()
    {
        QTest::addColumn<Press>("what");
        const auto row = [](const char* name, const Press& what) { QTest::newRow(name) << what; };
        row("a button comes", [](SaveDialog& d) {
            auto* more = new QPushButton(QStringLiteral("More"), &d.dialog);
            more->show();
        });
        row("the button moves", [](SaveDialog& d) { d.save->move(d.save->pos() + QPoint(5, 0)); });
        row("another dialog was in front", [](SaveDialog& d) {
            QDialog front(&d.dialog);
            front.setWindowModality(Qt::WindowModal);
            front.open();
            QVERIFY(QTest::qWaitForWindowExposed(&front));
            front.reject();
        });
        row("another window was active", [](SaveDialog& d) {
            QWidget other;
            other.show();
            other.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&other));
            d.dialog.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&d.dialog));
        });
        row("it is opened again", [](SaveDialog& d) {
            d.dialog.reject();
            QVERIFY(d.open());
        });
    }
    void itBeginsAgain()
    {
        QFETCH(const Press, what);
        SaveDialog d;
        QVERIFY(d.openAndLetTheMomentPass());
        const LongMoment longer;
        what(d);
        QTRY_VERIFY(!d.takesYes());
        d.click(d.save);
        QVERIFY(d.dialog.isVisible());
    }

    // What the person does in a list can move the buttons. Then the next click in the list is still taken.
    void aButtonThatMovesHoldsTheButtonsOnly()
    {
        SaveDialog d;
        QVERIFY(d.openAndLetTheMomentPass());
        const LongMoment longer;
        d.save->move(d.save->pos() + QPoint(5, 0));
        QTRY_VERIFY(!d.takesYes());
        d.click(d.save);
        d.key(d.name, Qt::Key_Return);
        QVERIFY(d.dialog.isVisible());
        QTest::mouseClick(d.dialog.windowHandle(), Qt::LeftButton, Qt::NoModifier, d.theFile());
        QCOMPARE(d.list->selectedItems().size(), 1);
    }

    // An embedder that names no Cancel, for a dialog of its own that nobody else can bring about, is not asked to wait.
    void aDialogThatNamesNoCancelHasNoMoment()
    {
        const LongMoment longer;
        SaveDialog d(false);
        QVERIFY(d.open());
        QVERIFY(!d.dialog.property(kTakesYesProperty).isValid());
        d.click(d.save);
        QTRY_VERIFY(!d.dialog.isVisible());
    }
};

QTEST_MAIN(FirstMomentTest)
#include "tst_first_moment.moc"
