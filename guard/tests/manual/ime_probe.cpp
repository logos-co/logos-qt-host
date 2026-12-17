// The input-method hand check for the trusted-dialog helper [G1166; profile §7, "not yet checked by hand on
// real windows"]. Not a test: someone types into it on the platform's own windows, with an input method.
//
// A trusted dialog with three fields: `secret` (a password field), `shown` (a password field at the
// opening, switched to show its text, so the helper still counts it secret) and `plain` (an ordinary field).
// For each input-method event the probe prints the preedit and commit strings, the caret the helper answers
// (QInputMethod::cursorRectangle(), which macOS places the candidate window by, qnsview_complextext.mm), the
// field's own caret (QLineEdit::inputMethodQuery, past the helper) and whether the input method's signals are
// blocked; and each field's text as it changes. Type test text only: the probe prints it.
//
//   ime_probe [--focus secret|shown|plain] [--no-guard] [--quit-after S]
//             [--list-input-sources] [--select-input-source ID]
//
// --no-guard opens the same dialog without trustDialog(), the control. --select-input-source (macOS) selects
// that input source while the probe runs and the one before it again at the end.
#include <lcn/qt/TrustedDialog.h>

#include <QApplication>
#include <QCommandLineParser>
#include <QDialog>
#include <QFormLayout>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QLineEdit>
#include <QTimer>

#include <cstdio>
#include <cstdlib>

#ifdef Q_OS_MACOS
#include <Carbon/Carbon.h>
#endif

namespace {

void say(const QString& line)
{
    std::fprintf(stdout, "%s\n", qPrintable(line));
    std::fflush(stdout);
}

QString rect(const QRectF& r)
{
    return QStringLiteral("(%1,%2 %3x%4)").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

class Watch : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* obj, QEvent* e) override
    {
        if (e->type() != QEvent::InputMethod) return false;
        auto* field = static_cast<QLineEdit*>(obj);
        auto* ime = static_cast<QInputMethodEvent*>(e);
        // Read after the field has taken the event.
        const QString name = field->objectName();
        const QString preedit = ime->preeditString(), commit = ime->commitString();
        QTimer::singleShot(0, field, [field, name, preedit, commit] {
            const QRectF answered = QGuiApplication::inputMethod()->cursorRectangle();
            const QRectF own = field->inputMethodQuery(Qt::ImCursorRectangle).toRectF();
            say(QStringLiteral("IME %1 preedit=\"%2\" commit=\"%3\" answered=%4 own=%5 signalsBlocked=%6")
                    .arg(name, preedit, commit, rect(answered),
                        rect(QRectF(field->mapTo(field->window(), own.topLeft().toPoint()), own.size())))
                    .arg(QGuiApplication::inputMethod()->signalsBlocked()));
        });
        return false;
    }
};

#ifdef Q_OS_MACOS
TISInputSourceRef previousSource = nullptr;

QString sourceId(TISInputSourceRef s)
{
    auto id = static_cast<CFStringRef>(TISGetInputSourceProperty(s, kTISPropertyInputSourceID));
    return id ? QString::fromCFString(id) : QString();
}

void listSources()
{
    CFArrayRef list = TISCreateInputSourceList(nullptr, false);
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); ++i) {
        auto s = static_cast<TISInputSourceRef>(const_cast<void*>(CFArrayGetValueAtIndex(list, i)));
        auto selectable
            = static_cast<CFBooleanRef>(TISGetInputSourceProperty(s, kTISPropertyInputSourceIsSelectCapable));
        say(QStringLiteral("SOURCE %1%2").arg(sourceId(s), selectable == kCFBooleanTrue ? "" : " (not selectable)"));
    }
    if (list) CFRelease(list);
}

bool selectSource(const QString& id)
{
    previousSource = TISCopyCurrentKeyboardInputSource();
    const void* keys[] = {kTISPropertyInputSourceID};
    CFStringRef cfId = id.toCFString();
    const void* values[] = {cfId};
    CFDictionaryRef filter = CFDictionaryCreate(
        nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef list = TISCreateInputSourceList(filter, false);
    bool ok = false;
    if (list && CFArrayGetCount(list) > 0) {
        auto s = static_cast<TISInputSourceRef>(const_cast<void*>(CFArrayGetValueAtIndex(list, 0)));
        ok = TISSelectInputSource(s) == noErr;
    }
    if (list) CFRelease(list);
    CFRelease(filter);
    CFRelease(cfId);
    say(QStringLiteral("SELECTED %1 %2 (was %3)").arg(id, ok ? "ok" : "FAILED", sourceId(previousSource)));
    return ok;
}

void restoreSource()
{
    if (!previousSource) return;
    const OSStatus st = TISSelectInputSource(previousSource);
    say(QStringLiteral("RESTORED %1 %2").arg(sourceId(previousSource), st == noErr ? "ok" : "FAILED"));
    CFRelease(previousSource);
    previousSource = nullptr;
}
#endif

}  // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QCommandLineParser args;
    const QCommandLineOption focus("focus", "The field that takes the focus.", "field", "secret");
    const QCommandLineOption noGuard("no-guard", "The control: no trustDialog().");
    const QCommandLineOption quitAfter("quit-after", "Quit after this many seconds.", "seconds", "0");
    const QCommandLineOption list("list-input-sources", "macOS: list the input sources and quit.");
    const QCommandLineOption select("select-input-source", "macOS: the input source to type with.", "id");
    args.addOptions({focus, noGuard, quitAfter, list, select});
    args.addHelpOption();
    args.process(app);

#ifdef Q_OS_MACOS
    if (args.isSet(list)) {
        listSources();
        return 0;
    }
    if (args.isSet(select) && !selectSource(args.value(select))) return 2;
    // Also when the probe is quit from its menu or by an Apple event, which ends the process without
    // aboutToQuit.
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [] { restoreSource(); });
    std::atexit([] { restoreSource(); });
#else
    if (args.isSet(list) || args.isSet(select)) {
        say(QStringLiteral("input sources: macOS only; switch the input method by hand"));
        if (args.isSet(list)) return 0;
    }
#endif

    QDialog dialog;
    dialog.setWindowTitle(args.isSet(noGuard) ? QStringLiteral("ime probe (control)") : QStringLiteral("ime probe"));
    auto* form = new QFormLayout(&dialog);
    Watch watch;
    QLineEdit* fields[3];
    const char* names[3] = {"secret", "shown", "plain"};
    for (int i = 0; i < 3; ++i) {
        fields[i] = new QLineEdit(&dialog);
        fields[i]->setObjectName(QLatin1String(names[i]));
        fields[i]->setAccessibleName(QLatin1String(names[i]));
        fields[i]->setMinimumWidth(360);
        if (i < 2) fields[i]->setEchoMode(QLineEdit::Password);
        fields[i]->installEventFilter(&watch);
        QObject::connect(fields[i], &QLineEdit::textChanged,
            [i, &names](const QString& t) { say(QStringLiteral("TEXT %1 \"%2\"").arg(QLatin1String(names[i]), t)); });
        form->addRow(QLatin1String(names[i]), fields[i]);
    }
    if (!args.isSet(noGuard)) lcn::qt::trustDialog(&dialog);
    dialog.show();
    fields[1]->setEchoMode(QLineEdit::Normal);  // "show password", after the opening
    QLineEdit* first = fields[0];
    for (QLineEdit* f : fields)
        if (f->objectName() == args.value(focus)) first = f;
    dialog.activateWindow();
    first->setFocus();
    say(QStringLiteral("READY guard=%1 focus=%2 trustedDialogOpen=%3")
            .arg(args.isSet(noGuard) ? "off" : "on", first->objectName())
            .arg(lcn::qt::anyTrustedDialogOpen()));
    QObject::connect(qApp, &QGuiApplication::focusObjectChanged, [](QObject* o) {
        say(QStringLiteral("FOCUS %1 signalsBlocked=%2")
                .arg(o ? o->objectName() : QStringLiteral("none"))
                .arg(QGuiApplication::inputMethod()->signalsBlocked()));
    });
    if (const int s = args.value(quitAfter).toInt(); s > 0) QTimer::singleShot(s * 1000, &app, &QCoreApplication::quit);
    QObject::connect(&dialog, &QDialog::finished, &app, &QCoreApplication::quit);
    const int rc = app.exec();
    for (QLineEdit* f : fields) say(QStringLiteral("FINAL %1 \"%2\"").arg(f->objectName(), f->text()));
    return rc;
}
