// The QML resource checks [G1163]. The rows of the pure functions are logosd's
// (tests/test_ui_views.nim at 585c90f), with the same inputs; then the folder walk.
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/ViewResources.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <string>
#include <sys/stat.h>
#include <sys/types.h>

using namespace lcn::qt::resources;

namespace {

std::string bytes(std::initializer_list<unsigned char> b) { return std::string(b.begin(), b.end()); }

bool write(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

// A folder that passes: a view's QML, a pure qmldir, an image.
void plantPlainView(const QString& root)
{
    QVERIFY(write(root + "/qml/Main.qml", "import QtQuick\nItem {}\n"));
    QVERIFY(write(root + "/qml/qmldir", "module Foo\ntypeinfo foo.qmltypes\nMain 1.0 Main.qml\n"));
    QVERIFY(write(root + "/icons/a.png", QByteArray("\x89PNG\r\n\x1a\n", 8)));
}

std::string refusedOf(const QString& root, const FolderRules& rules = {})
{
    const FolderVerdict v = checkFolder(QFile::encodeName(root).toStdString(), rules);
    return v.refused() ? *v.refusedPath + ": " + v.reason : std::string();
}

}  // namespace

class TestViewResources : public QObject {
    Q_OBJECT
private slots:
    // [G977; plan §2.5] native code in a UI resource is refused
    void nativeCodeIsRefused()
    {
        QVERIFY(isNativeCode("qml/x.bin", bytes({0x7F, 0x45, 0x4C, 0x46})));  // ELF
        QVERIFY(isNativeCode("qml/x.bin", bytes({0xCF, 0xFA, 0xED, 0xFE})));  // Mach-O 64
        QVERIFY(isNativeCode("qml/x.bin", bytes({0xCA, 0xFE, 0xBA, 0xBE})));  // fat
        QVERIFY(isNativeCode("qml/x.bin", bytes({'M', 'Z', 0, 0})));         // PE
        QVERIFY(isNativeCode("qml/libfoo.so.1", "x"));
        QVERIFY(isNativeCode("qml/libfoo.so.1.2", "x"));
        QVERIFY(isNativeCode("qml/Foo.dylib", ""));
        QVERIFY(isNativeCode("qml/Foo.bundle", ""));
        // the long s, which macOS opens as `s`
        QVERIFY(isNativeCode("qml/libfoo.\xC5\xBFo", ""));
        // a name that holds `.bundle.` or `.so.` and is no library loads (the bytes still say so)
        QVERIFY(!isNativeCode("qml/app.bundle.js", bytes({'/', '/', 0, 0})));
        QVERIFY(!isNativeCode("qml/a.so.js", bytes({'/', '/', 0, 0})));
        QVERIFY(!isNativeCode("qml/libfoo.so.1.", "x"));
        QVERIFY(isNativeCode("qml/app.bundle.js", bytes({0x7F, 0x45, 0x4C, 0x46})));  // ELF
        QVERIFY(!isNativeCode("qml/Main.qml", "impo"));
        QVERIFY(!isNativeCode("icons/a.png", bytes({0x89, 'P', 'N', 'G'})));
        QVERIFY(hasPluginLine("module Foo\nplugin foo\n"));
        QVERIFY(hasPluginLine("module Foo\n  optional plugin foo\n"));
        QVERIFY(!hasPluginLine("module Foo\ntypeinfo foo.qmltypes\nMain 1.0 Main.qml\n"));
    }

    // Not in logosd's list [Fable's item 5 plan review §8]: 64-bit fat Mach-O, both byte orders, and the
    // other thin and swapped magics.
    void everyMachOMagicIsNativeCode()
    {
        QVERIFY(isNativeCode("x.bin", bytes({0xCA, 0xFE, 0xBA, 0xBF})));
        QVERIFY(isNativeCode("x.bin", bytes({0xBF, 0xBA, 0xFE, 0xCA})));
        QVERIFY(isNativeCode("x.bin", bytes({0xBE, 0xBA, 0xFE, 0xCA})));
        QVERIFY(isNativeCode("x.bin", bytes({0xFE, 0xED, 0xFA, 0xCE})));
        QVERIFY(isNativeCode("x.bin", bytes({0xFE, 0xED, 0xFA, 0xCF})));
        QVERIFY(isNativeCode("x.bin", bytes({0xCE, 0xFA, 0xED, 0xFE})));
        QVERIFY(!isNativeCode("x.bin", bytes({0xCA, 0xFE, 0xBA, 0xBD})));
        QVERIFY(!isNativeCode("x.bin", bytes({0xCF, 0xFA, 0xED})));  // three bytes: no magic
    }

    // [G977; Fable's view-stub-rule review §1] a qmldir is read as Qt reads it: a byte outside ASCII
    // refuses it
    void aQmldirByteOutsideAsciiRefusesIt()
    {
        const std::string outside = "holds a byte outside ASCII, which Qt may read as a space";
        for (const char* line : {"plugin\xC2\xA0"
                                 "evil",
                 "plugin\xE2\x80\x83"
                 "evil",
                 "\xE3\x80\x80plugin evil", "optional\xE2\x80\x83plugin evil",
                 "plugin\xC2\x85"
                 "evil",
                 "plugin\xE1\x9A\x80"
                 "evil"}) {
            const std::string q = std::string("module Foo\n") + line + "\n";
            QVERIFY2(!hasPluginLine(q), line);
            QCOMPARE(qmldirProblem(q).value_or(""), outside);
        }
        QCOMPARE(qmldirProblem("# caf\xC3\xA9\nmodule Foo\n").value_or(""), outside);
        for (const char* line :
            {"plugin\tevil", "\vplugin evil", "plugin\fevil", "\rplugin evil", "optional\tplugin evil"})
            QCOMPARE(qmldirProblem(std::string("module Foo\n") + line + "\n").value_or(""),
                std::string("loads a native plugin"));
        QVERIFY(!qmldirProblem("module Foo\ntypeinfo foo.qmltypes\nMain 1.0 Main.qml\n"));
    }

    // [Fable's view-stub-rule review §3] compiled QML is found by name, without case
    void compiledQmlIsFoundByName()
    {
        for (const char* name : {"ui/qml/Main.qmlc", "ui/qml/Main.QMLC", "ui/qml/lib.jsc", "ui/qml/mod.mjsc",
                 "ui/qml/Mod.MJSC", "ui/qml/Main.qmlc.", "ui/qml/Main.qmlc ", "x.jsc",
                 "ui/qml/a.j\xC5\xBF"
                 "c",
                 "ui/qml/m.mj\xC5\xBF"
                 "c"})
            QVERIFY2(isCompiledQml(name), name);
        for (const char* name : {"ui/qml/Main.qml", "ui/qml/app.js", "ui/qml/mod.mjs", "ui/qml/Main.qmlcache",
                 "ui/qml/qmlc", "ui/qml/jsc", "ui/qmlc/Main.qml", ""})
            QVERIFY2(!isCompiledQml(name), name);
    }

    // [Fable's review of the view-windows branch §3] a character HFS+ ignores in a name is found
    void anHfsIgnoredCharacterIsFound()
    {
        const std::pair<const char*, const char*> found[] = {
            {"ui/qml/qml\xE2\x80\x8C"
             "dir",
                "U+200C"},
            {"ui/qml/a.js\xE2\x80\x8D"
             "c",
                "U+200D"},
            {"ui/qml/b.dy\xE2\x80\x8Flib", "U+200F"},
            {"\xE2\x80\xAAqmldir", "U+202A"},
            {"ui/\xE2\x80\xACqml/Main.qml", "U+202C"},
            {"ui/qml/x\xE2\x80\xAE", "U+202E"},
            {"ui/qml/\xE2\x81\xAA"
             "a.qml",
                "U+206A"},
            {"ui/qml/a\xE2\x81\xAD.qml", "U+206D"},
            {"ui/qml/a.qml\xE2\x81\xAF", "U+206F"},
            {"\xEF\xBB\xBFui/qml/qmldir", "U+FEFF"},
        };
        for (const auto& [name, cp] : found) QCOMPARE(hfsIgnoredChar(name).value_or(""), std::string(cp));
        for (const char* name : {"ui/qml/qmldir", "ui/qml/Main.qml", "", "ab",
                 "ui/qml/q\xE2\x80\x8B"
                 "dir",
                 "ui/qml/q\xE2\x80\x90"
                 "dir",
                 "ui/qml/q\xE2\x80\xA9"
                 "dir",
                 "ui/qml/q\xE2\x80\xAF"
                 "dir",
                 "ui/qml/q\xE2\x81\xA9"
                 "dir",
                 "ui/qml/q\xE2\x81\xB0"
                 "dir",
                 "ui/qml/q\xEF\xBB\xBE"
                 "dir",
                 "ui/qml/caf\xC3\xA9.qml",
                 "ui/qml/a.j\xC5\xBF"
                 "c"})
            QVERIFY2(!hfsIgnoredChar(name), name);
    }

    // [Fable's basecamp-apps recheck] a qmldir is found without case
    void aQmldirIsFoundWithoutCase()
    {
        for (const char* name : {"ui/qml/qmldir", "ui/qml/QMLDIR", "ui/qml/Qmldir", "ui/qml/QmlDir", "qmldir",
                 "ui/qml/qmldir.", "ui/qml/qmldir ", "ui/qml/QMLDIR. "})
            QVERIFY2(isQmldir(name), name);
        for (const char* name :
            {"ui/qml/qmldir.txt", "ui/qml/myqmldir", "ui/qml/qmldir2", "ui/qml/qml_dir", "ui/qmldir/Main.qml", ""})
            QVERIFY2(!isQmldir(name), name);
    }

    // The folder walk: a plain view's folder passes; each planted file refuses it.
    void aPlainViewFolderPasses()
    {
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QCOMPARE(refusedOf(dir.path()), std::string());
    }

    void eachPlantedFileRefusesTheFolder_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("refused");
        QTest::newRow("ELF named x.png") << "icons/x.png"
                                         << QByteArray("\x7F"
                                                       "ELF\x02\x01",
                                                6)
                                         << "icons/x.png: is native code";
        QTest::newRow("fat 64") << "qml/data.bin" << QByteArray("\xCA\xFE\xBA\xBF", 4)
                                << "qml/data.bin: is native code";
        QTest::newRow("a .so by name") << "qml/libx.so" << QByteArray("x") << "qml/libx.so: is native code";
        QTest::newRow("QMLDIR loads a plugin") << "qml/sub/QMLDIR" << QByteArray("module Sub\nplugin evil\n")
                                               << "qml/sub/QMLDIR: is a qmldir that loads a native plugin";
        QTest::newRow("U+00A0 before plugin")
            << "qml/sub/qmldir"
            << QByteArray("module Sub\nplugin\xC2\xA0"
                          "evil\n")
            << "qml/sub/qmldir: is a qmldir that holds a byte outside ASCII, which Qt may read as a space";
        QTest::newRow("a.j<U+017F>c") << QString::fromUtf8("qml/a.j\xC5\xBF"
                                                           "c")
                                      << QByteArray("x")
                                      << QString::fromUtf8("qml/a.j\xC5\xBF"
                                                           "c: is compiled QML, which Qt's disk cache "
                                                           "could load in place of its source");
        QTest::newRow("qml<U+200C>dir") << QString::fromUtf8("qml/qml\xE2\x80\x8C"
                                                             "dir")
                                        << QByteArray("module X\n")
                                        << QString::fromUtf8("qml/qml\xE2\x80\x8C"
                                                             "dir: has U+200C in its name, "
                                                             "which HFS+ ignores");
        QTest::newRow("an ELF qmldir") << "qml/x/qmldir"
                                       << QByteArray("\x7F"
                                                     "ELF",
                                              4)
                                       << "qml/x/qmldir: is native code";
    }
    void eachPlantedFileRefusesTheFolder()
    {
        QFETCH(QString, name);
        QFETCH(QByteArray, content);
        QFETCH(QString, refused);
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QVERIFY(write(dir.path() + "/" + name, content));
        QCOMPARE(QString::fromStdString(refusedOf(dir.path())), refused);
    }

    void aLinkRefusesAnInstallFolderAndIsSkippedInADevelopersOne()
    {
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QVERIFY(QFile::link(dir.path() + "/qml/Main.qml", dir.path() + "/qml/.#Main.qml"));
        QCOMPARE(refusedOf(dir.path()), std::string("qml/.#Main.qml: is a link"));
        FolderRules developer;
        developer.developerFolder = true;
        const FolderVerdict v = checkFolder(QFile::encodeName(dir.path()).toStdString(), developer);
        QVERIFY(!v.refused());
        QCOMPARE(v.skippedLinks, std::vector<std::string>{"qml/.#Main.qml"});
    }

    // In a developer's folder a link is still judged by its own name: Qt reads it as the file it names
    // (Fable's item 5 plan review, addendum to §9.11).
    void aLinkNamedAsQtReadsItIsRefusedInADevelopersFolderToo_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("refused");
        QTest::newRow("qmldir") << QStringLiteral("extra/qmldir")
                                << QStringLiteral("extra/qmldir: is a link named qmldir");
        QTest::newRow("QMLDIR") << QStringLiteral("extra/QMLDIR")
                                << QStringLiteral("extra/QMLDIR: is a link named qmldir");
        QTest::newRow("compiled QML") << QStringLiteral("extra/Main.qmlc")
                                      << QStringLiteral("extra/Main.qmlc: is a link named as compiled QML");
        QTest::newRow("a library") << QStringLiteral("extra/libx.so")
                                   << QStringLiteral("extra/libx.so: is a link named as native code");
        QTest::newRow("a versioned library")
            << QStringLiteral("extra/libx.so.1") << QStringLiteral("extra/libx.so.1: is a link named as native code");
        QTest::newRow("a DLL") << QStringLiteral("extra/x.DLL")
                               << QStringLiteral("extra/x.DLL: is a link named as native code");
    }
    void aLinkNamedAsQtReadsItIsRefusedInADevelopersFolderToo()
    {
        QFETCH(QString, name);
        QFETCH(QString, refused);
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QVERIFY(write(dir.path() + "/notes.txt", "module evil\nplugin evil\n"));
        QVERIFY(QDir().mkpath(dir.path() + "/extra"));
        QVERIFY(QFile::link(dir.path() + "/notes.txt", dir.path() + "/" + name));
        FolderRules developer;
        developer.developerFolder = true;
        QCOMPARE(QString::fromStdString(refusedOf(dir.path(), developer)), refused);
    }

    void aFolderThatIsALinkIsRefused()
    {
        QTemporaryDir dir;
        plantPlainView(dir.path() + "/real");
        QVERIFY(QFile::link(dir.path() + "/real", dir.path() + "/linked"));
        FolderRules developer;
        developer.developerFolder = true;
        QCOMPARE(refusedOf(dir.path() + "/linked", developer), std::string(": is a link"));
        QCOMPARE(refusedOf(dir.path() + "/real/qml/Main.qml"), std::string(": is not a folder"));
    }

    void aFifoIsRefused()
    {
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QCOMPARE(::mkfifo(QFile::encodeName(dir.path() + "/qml/pipe").constData(), 0600), 0);
        QCOMPARE(refusedOf(dir.path()), std::string("qml/pipe: is neither a file nor a folder"));
    }

    void theDeclaredBackendIsExemptAndNothingElse()
    {
        QTemporaryDir dir;
        plantPlainView(dir.path());
        QVERIFY(write(dir.path() + "/lib/libbackend.so",
            QByteArray("\x7F"
                       "ELF",
                4)));
        FolderRules rules;
        rules.exemptBackend = "lib/libbackend.so";
        QCOMPARE(refusedOf(dir.path(), rules), std::string());
        QVERIFY(write(dir.path() + "/lib/libother.so",
            QByteArray("\x7F"
                       "ELF",
                4)));
        QCOMPARE(refusedOf(dir.path(), rules), std::string("lib/libother.so: is native code"));
        // Exempt as native code only: under a compiled-QML name it is still refused.
        QTemporaryDir other;
        plantPlainView(other.path());
        QVERIFY(write(other.path() + "/qml/x.qmlc",
            QByteArray("\x7F"
                       "ELF",
                4)));
        FolderRules qmlc;
        qmlc.exemptBackend = "qml/x.qmlc";
        QCOMPARE(refusedOf(other.path(), qmlc),
            std::string("qml/x.qmlc: is compiled QML, which Qt's disk cache could load in place of its source"));
    }

    void theWalkIsBounded()
    {
        QTemporaryDir dir;
        QString deep = dir.path();
        for (int i = 0; i <= kMaxDepth; ++i) deep += "/d";
        QVERIFY(QDir().mkpath(deep));
        const std::string refused = refusedOf(dir.path());
        QVERIFY2(refused.find(": is more than 64 folders deep") != std::string::npos, refused.c_str());
        QTemporaryDir big;
        QVERIFY(write(big.path() + "/qmldir", QByteArray(int(kMaxQmldirBytes) + 1, '#')));
        QCOMPARE(refusedOf(big.path()), std::string("qmldir: is a qmldir larger than 1 MiB"));
    }

    // [Fable's second code review §1] A file whose type Qt 6.12.1 cannot unregister ends the process
    // when the view is opened again: refused, with a line that names it. Fable's names and controls.
    void aNameQtCannotUnregisterATypeByIsRefused_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("refused");
        QTest::newRow("Main - Copy.qml") << "qml/Main - Copy.qml" << true;
        QTest::newRow("Main (1).qml") << "qml/Main (1).qml" << true;
        QTest::newRow("Café Menu.qml") << QString::fromUtf8("qml/Caf\xc3\xa9 Menu.qml") << true;
        QTest::newRow("two spaces") << "qml/Two  Spaces.qml" << true;
        QTest::newRow("a line break") << "qml/Own\nline.qml" << true;
        // Only the list type's name changes (QQmlListProperty<…>): Fable's addendum 2.
        QTest::newRow("a comma before a C++ word, Shapes,class-a.qml") << "qml/Shapes,class-a.qml" << true;
        QTest::newRow("a script, Lib - Copy one.js") << "qml/Lib - Copy one.js" << true;
        QTest::newRow("a module, Mod (2).mjs") << "qml/Mod (2).mjs" << true;
        QTest::newRow("in a folder of its own") << "qml/pages/Page (2).qml" << true;
        QTest::newRow("in a hidden folder") << "qml/.pages/Page (2).qml" << true;
        QTest::newRow("control: My View.qml") << "qml/My View.qml" << false;
        QTest::newRow("control: Main-old.qml") << "qml/Main-old.qml" << false;
        QTest::newRow("control: a small letter first") << "qml/main - copy.qml" << false;
        QTest::newRow("control: not a document") << "qml/Main - Copy.txt" << false;
        QTest::newRow("control: a comma before a word, Shapes,round.qml") << "qml/Shapes,round.qml" << false;
        // [Q5-C3] Exact 3-char .js suffix, C++ keywords, punctuation, and Unicode uppercase lead.
        QTest::newRow("js single trailing space, A .js") << "qml/A .js" << false;
        QTest::newRow("js double trailing space, A  .js") << "qml/A  .js" << true;
        QTest::newRow("Foo,const-a.qml") << "qml/Foo,const-a.qml" << true;
        QTest::newRow("Foo,const.qml (merges with _QMLTYPE_0)") << "qml/Foo,const.qml" << false;
        QTest::newRow("Bar,unsigned-a.qml") << "qml/Bar,unsigned-a.qml" << true;
        QTest::newRow("Bar,unsigned.qml (merges with _QMLTYPE_0)") << "qml/Bar,unsigned.qml" << false;
        QTest::newRow("Foo,struct-a.qml") << "qml/Foo,struct-a.qml" << true;
        QTest::newRow("Foo,enum-a.qml") << "qml/Foo,enum-a.qml" << true;
        QTest::newRow("Foo,signed-a.qml") << "qml/Foo,signed-a.qml" << true;
        QTest::newRow("Foo<1>.qml") << "qml/Foo<1>.qml" << false;
        QTest::newRow("Foo*Bar.qml") << "qml/Foo*Bar.qml" << false;
        QTest::newRow("Foo &Bar.qml") << "qml/Foo &Bar.qml" << true;
        QTest::newRow("Unicode upper Écran - Copy.qml") << QString::fromUtf8("qml/\xc3\x89"
                                                                             "cran - Copy.qml")
                                                        << true;
        QTest::newRow("Unicode upper Écran.qml") << QString::fromUtf8("qml/\xc3\x89"
                                                                      "cran.qml")
                                                 << false;
        QTest::newRow("Unicode lower écran - Copy.qml") << QString::fromUtf8("qml/\xc3\xa9"
                                                                             "cran - Copy.qml")
                                                        << false;
        // [Q5-R3] '$' not ident char, post-type unsigned/signed, Greek U+0370, Long-S .jſ/.mjſ.
        QTest::newRow("Foo $Bar.qml") << "qml/Foo $Bar.qml" << true;
        QTest::newRow("Foo$ Bar.qml") << "qml/Foo$ Bar.qml" << true;
        QTest::newRow("Foo$const-a.qml") << "qml/Foo$const-a.qml" << true;
        QTest::newRow("Foo,int unsigned-a.qml") << "qml/Foo,int unsigned-a.qml" << true;
        QTest::newRow("Foo<char unsigned-a.qml") << "qml/Foo<char unsigned-a.qml" << true;
        QTest::newRow("Foo,char signed-a.qml") << "qml/Foo,char signed-a.qml" << true;
        QTest::newRow("Foo,short unsigned-a.qml") << "qml/Foo,short unsigned-a.qml" << true;
        QTest::newRow("Foo,long signed-a.qml") << "qml/Foo,long signed-a.qml" << true;
        QTest::newRow("Foo,int unsigned.qml (merges with _QMLTYPE_0)") << "qml/Foo,int unsigned.qml" << false;
        QTest::newRow("Greek U+0370 - Copy.qml") << QString::fromUtf8("qml/\xcd\xb0 - Copy.qml") << true;
        QTest::newRow("Long-S Main - Copy.j\xc5\xbf") << QString::fromUtf8("qml/Main - Copy.j\xc5\xbf") << true;
        QTest::newRow("Long-S Mod (2).mj\xc5\xbf") << QString::fromUtf8("qml/Mod (2).mj\xc5\xbf") << true;
    }
    void aNameQtCannotUnregisterATypeByIsRefused()
    {
        QFETCH(QString, file);
        QFETCH(bool, refused);
        // [Q5-C3] Qt-free ViewResources::isQt612UnregisterCrashName must match Qt's QMetaObject::normalizedType.
        QCOMPARE(isQt612UnregisterCrashName(file.toUtf8().toStdString()), refused);
        QTemporaryDir install;
        plantPlainView(install.path());
        QVERIFY(write(install.path() + "/" + file, "import QtQuick\nItem {}\n"));
        const QString entry = install.path() + "/qml/Main.qml";
        if (refused)
            QTest::ignoreMessage(QtWarningMsg,
                QRegularExpression("^Refused the view of \"x\": .* has a name Qt 6\\.12\\.1 cannot "
                                   "unregister a type by .*so the view is not loaded$"));
        const QString line = lcn::qt::sandbox::refuseViewFolders(install.path(), entry, QString(), false, "x");
        QCOMPARE(!line.isEmpty(), refused);
        // The same in a developer's source folder.
        if (refused) QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^Refused the view of \"x\": "));
        QCOMPARE(!lcn::qt::sandbox::refuseViewFolders(install.path(), entry, QString(), true, "x").isEmpty(), refused);
    }

    // The Qt host's entry: exactly configure()'s untrusted roots, the developer rule on the QML
    // source's folder only, and the refusal logged with the view's label.
    void theHostChecksExactlyTheSandboxsRoots()
    {
        QTemporaryDir install;
        QTemporaryDir source;
        plantPlainView(install.path());
        plantPlainView(source.path());
        const QString entry = source.path() + "/qml/Main.qml";
        QCOMPARE(lcn::qt::sandbox::untrustedRoots(install.path(), entry),
            QStringList({install.path(), source.path() + "/qml"}));
        QCOMPARE(lcn::qt::sandbox::untrustedRoots(install.path(), install.path() + "/Main.qml"),
            QStringList({install.path()}));
        QCOMPARE(lcn::qt::sandbox::refuseViewFolders(install.path(), entry), QString());

        // A link in the source folder: refused unless it is a developer's; in the install folder always.
        QVERIFY(QFile::link(entry, source.path() + "/qml/.#Main.qml"));
        QTest::ignoreMessage(
            QtWarningMsg, QRegularExpression("^Refused the view of \"x\": .*is a link, so the view is not loaded$"));
        QVERIFY(!lcn::qt::sandbox::refuseViewFolders(install.path(), entry, QString(), false, "x").isEmpty());
        QTest::ignoreMessage(QtInfoMsg,
            QRegularExpression("^Skipped the link \".*/qml/\\.#Main\\.qml\" in the QML source folder of \"x\""));
        QCOMPARE(lcn::qt::sandbox::refuseViewFolders(install.path(), entry, QString(), true, "x"), QString());
        QVERIFY(QFile::link(install.path() + "/qml/Main.qml", install.path() + "/qml/.#Main.qml"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^Refused the view of \"x\": .*is a link"));
        QVERIFY(!lcn::qt::sandbox::refuseViewFolders(install.path(), entry, QString(), true, "x").isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestViewResources)
#include "tst_view_resources.moc"
