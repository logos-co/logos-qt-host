// tst_form_a_files.cpp: unit tests for FormAFileService (§8 pick & dirFd-anchored atomic save,
// SaveRecords crash cleanup, exact byte count, trailing byte detection, O_NOFOLLOW)
// [PRESENTATION-PROFILE.md §8; G1188; Q3-C5; NC6].

#include "lcn/qt/embed/FormAFileService.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

class MockDialogProvider final : public IFormAFileDialogProvider {
public:
    std::function<FileDialogResult(const QString&, const std::vector<FileFilter>&)> onPick;
    std::function<FileDialogResult(const QString&, const QString&, const std::vector<FileFilter>&)> onSave;

    FileDialogResult runPickDialog(const QString& title, const std::vector<FileFilter>& filters) override
    {
        if (onPick) return onPick(title, filters);
        return FileDialogResult{true, {}, {}, {}};
    }

    FileDialogResult runSaveDialog(
        const QString& title, const QString& suggestedName, const std::vector<FileFilter>& filters) override
    {
        if (onSave) return onSave(title, suggestedName, filters);
        return FileDialogResult{true, {}, {}, {}};
    }
};

struct ReplyCapture {
    bool received = false;
    ChannelMessage msg;
    ScopedFd fd;

    FormAFileReplyFn callback()
    {
        return [this](const ChannelMessage& m, ScopedFd f) {
            received = true;
            msg.kind = m.kind;
            msg.seq = m.seq;
            msg.id = m.id;
            msg.name = m.name;
            msg.size = m.size;
            msg.maxBytes = m.maxBytes;
            msg.bytes = m.bytes;
            msg.code = m.code;
            msg.message = m.message;
            fd = std::move(f);
        };
    }
};

std::string hexStr(const std::string& s)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(kHex[(c >> 4) & 0xFu]);
        out.push_back(kHex[c & 0xFu]);
    }
    return out;
}

}  // namespace

class TestFormAFiles final : public QObject {
    Q_OBJECT

private slots:
    void pickGuardsAndLimits();
    void saveAtomicCommitAndDupOpen();
    void saveRejectsExtraByteShortEofTooLargeTimeout();
    void crashRecoverySaveRecordsCleanup();
};

void TestFormAFiles::pickGuardsAndLimits()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString regPath = tmp.filePath(QStringLiteral("sample.txt"));
    {
        QFile f(regPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hello world");
    }
    const QString symPath = tmp.filePath(QStringLiteral("link.txt"));
    QCOMPARE(::symlink(regPath.toUtf8().constData(), symPath.toUtf8().constData()), 0);
    const QString fifoPath = tmp.filePath(QStringLiteral("pipe.fifo"));
    QCOMPARE(::mkfifo(fifoPath.toUtf8().constData(), 0600), 0);

    auto provider = std::make_unique<MockDialogProvider>();
    MockDialogProvider* prov = provider.get();
    FormAFileServiceOptions opts;
    opts.saveRecordsPath = tmp.filePath(QStringLiteral("records.txt"));
    FormAFileService svc(opts, std::move(provider));

    const QString viewKey = QStringLiteral("mod\x1Finst1");

    // 1. Inactive view -> not-active.
    {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 1;
        req.title = "Pick";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QVERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("not-active"));
    }

    svc.setActiveView(viewKey);

    // 2. Symlink -> refused via O_NOFOLLOW (NC6).
    {
        prov->onPick = [&](const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, symPath, {}, {}};
        };
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 2;
        req.title = "Pick symlink";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("io-error"));
        QVERIFY(!cap.fd.valid());
    }

    // 3. Directory -> refused (!S_ISREG).
    {
        prov->onPick = [&](const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, tmp.path(), {}, {}};
        };
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 3;
        req.title = "Pick dir";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("io-error"));
    }

    // 4. Busy dialog rejects re-entrant pick.
    {
        ReplyCapture nestedCap;
        prov->onPick = [&](const QString&, const std::vector<FileFilter>&) {
            ChannelMessage req2;
            req2.kind = ChannelMsgKind::PickReq;
            req2.seq = 99;
            req2.title = "Nested";
            svc.handlePickReq(viewKey, req2, nestedCap.callback());
            return FileDialogResult{true, {}, {}, {}};
        };
        ChannelMessage req1;
        req1.kind = ChannelMsgKind::PickReq;
        req1.seq = 4;
        req1.title = "Outer";
        ReplyCapture cap1;
        svc.handlePickReq(viewKey, req1, cap1.callback());
        QVERIFY(nestedCap.received);
        QCOMPARE(nestedCap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(nestedCap.msg.code, std::string("busy"));
        QVERIFY(cap1.received);
        QCOMPARE(cap1.msg.code, std::string("cancelled"));
    }

    // 5. Open 8 valid picks, verify 9th hits limit-reached, verify forged pick_close does NOT
    //    underflow, then close 1 valid pick and verify 9th succeeds!
    prov->onPick = [&](const QString&, const std::vector<FileFilter>&) {
        return FileDialogResult{false, regPath, {}, {}};
    };
    std::vector<std::uint64_t> ids;
    for (std::uint64_t i = 0; i < kFormAMaxOpenPickFds; ++i) {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 10 + i;
        req.title = "Pick file";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickOk);
        QVERIFY(cap.fd.valid());
        QCOMPARE(cap.msg.name, std::string("sample.txt"));
        QCOMPARE(cap.msg.size, std::uint64_t(11));
        char buf[16] = {};
        QCOMPARE(::pread(cap.fd.get(), buf, 11, 0), ssize_t(11));
        QCOMPARE(std::string(buf, 11), std::string("hello world"));
        ids.push_back(cap.msg.id);
    }
    QCOMPARE(svc.openPickCount(viewKey), kFormAMaxOpenPickFds);

    // Forged pick_close with unknown ID must be ignored!
    svc.handlePickClose(viewKey, 999999);
    QCOMPARE(svc.openPickCount(viewKey), kFormAMaxOpenPickFds);

    // 9th pick -> limit-reached.
    {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 50;
        req.title = "Pick 9th";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QVERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("limit-reached"));
    }

    // Valid pick_close frees 1 slot.
    svc.handlePickClose(viewKey, ids.front());
    QCOMPARE(svc.openPickCount(viewKey), kFormAMaxOpenPickFds - 1);
    {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 51;
        req.title = "Pick replacement";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickOk);
    }
}

void TestFormAFiles::saveAtomicCommitAndDupOpen()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString outPath = tmp.filePath(QStringLiteral("saved.dat"));
    const QString recPath = tmp.filePath(QStringLiteral("save-records.txt"));

    auto provider = std::make_unique<MockDialogProvider>();
    provider->onSave = [&](const QString&, const QString&, const std::vector<FileFilter>&) {
        return FileDialogResult{false, outPath, {}, {}};
    };
    FormAFileServiceOptions opts;
    opts.saveRecordsPath = recPath;
    FormAFileService svc(opts, std::move(provider));
    const QString viewKey = QStringLiteral("mod\x1Finst1");
    svc.setActiveView(viewKey);

    ChannelMessage req;
    req.kind = ChannelMsgKind::SaveReq;
    req.seq = 1;
    req.title = "Save output";
    req.name = "saved.dat";
    ReplyCapture startCap;
    svc.handleSaveReq(viewKey, req, startCap.callback());
    QVERIFY(startCap.received);
    QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);
    QVERIFY(startCap.fd.valid());
    QCOMPARE(startCap.msg.name, std::string("saved.dat"));

    // Verify SaveRecords contains the active record while save is in flight!
    {
        QFile rf(recPath);
        QVERIFY(rf.open(QIODevice::ReadOnly));
        const QByteArray recBytes = rf.readAll();
        QVERIFY(recBytes.startsWith("active "));
    }

    // Write payload and keep a dup of pipeWr OPEN while sending save_done (§8.3 l.453)!
    ScopedFd dupPipeWr(::dup(startCap.fd.get()));
    QVERIFY(dupPipeWr.valid());
    const std::string payload = "exact atomic payload 0123456789";
    QCOMPARE(::write(startCap.fd.get(), payload.data(), payload.size()), static_cast<ssize_t>(payload.size()));
    startCap.fd.reset();  // dupPipeWr is STILL open!

    ChannelMessage done;
    done.kind = ChannelMsgKind::SaveDone;
    done.seq = 2;
    done.id = startCap.msg.id;
    done.bytes = payload.size();
    ReplyCapture commitCap;
    svc.handleSaveDone(viewKey, done, commitCap.callback());
    QTRY_VERIFY(commitCap.received);
    QCOMPARE(commitCap.msg.kind, ChannelMsgKind::SaveCommitOk);
    QCOMPARE(commitCap.msg.id, startCap.msg.id);

    // Verify committed file exists, mode 0600, exact contents, and zero leftover temp files.
    struct stat st{};
    QCOMPARE(::lstat(outPath.toUtf8().constData(), &st), 0);
    QVERIFY(S_ISREG(st.st_mode));
    QCOMPARE(st.st_mode & 0777, mode_t(0600));
    QFile outF(outPath);
    QVERIFY(outF.open(QIODevice::ReadOnly));
    QCOMPARE(outF.readAll(), QByteArray::fromStdString(payload));

    const QStringList leftover = QDir(tmp.path()).entryList(QStringList{QStringLiteral(".lcn.*")}, QDir::Hidden | QDir::Files);
    QVERIFY(leftover.isEmpty());
}

void TestFormAFiles::saveRejectsExtraByteShortEofTooLargeTimeout()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString viewKey = QStringLiteral("mod\x1Finst1");

    // 1. Extra trailing byte in pipe after declared save_done count -> size-mismatch + unlinked! (NC6)
    {
        const QString target = tmp.filePath(QStringLiteral("extra.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, target, {}, {}};
        };
        FormAFileServiceOptions opts;
        opts.maxSaveBytes = 1024;
        opts.saveIdleTimeoutMs = 2000;
        FormAFileService svc(opts, std::move(provider));
        svc.setActiveView(viewKey);

        ChannelMessage req;
        req.kind = ChannelMsgKind::SaveReq;
        req.seq = 1;
        req.title = "Save";
        req.name = "extra.bin";
        ReplyCapture startCap;
        svc.handleSaveReq(viewKey, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        // Write 6 bytes, declare 5!
        QCOMPARE(::write(startCap.fd.get(), "123456", 6), ssize_t(6));
        ChannelMessage done;
        done.kind = ChannelMsgKind::SaveDone;
        done.seq = 2;
        done.id = startCap.msg.id;
        done.bytes = 5;
        ReplyCapture commitCap;
        svc.handleSaveDone(viewKey, done, commitCap.callback());
        QTRY_VERIFY(commitCap.received);
        QCOMPARE(commitCap.msg.kind, ChannelMsgKind::SaveCommitErr);
        QCOMPARE(commitCap.msg.code, std::string("size-mismatch"));
        QVERIFY(!QFile::exists(target));
        QVERIFY(QDir(tmp.path()).entryList(QStringList{QStringLiteral(".lcn.*")}, QDir::Hidden | QDir::Files).isEmpty());
    }

    // 2. Short pipe EOF (wrote 3 bytes, declared 10) -> size-mismatch + unlinked!
    {
        const QString target = tmp.filePath(QStringLiteral("short.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, target, {}, {}};
        };
        FormAFileServiceOptions opts;
        opts.maxSaveBytes = 1024;
        FormAFileService svc(opts, std::move(provider));
        svc.setActiveView(viewKey);

        ChannelMessage req;
        req.kind = ChannelMsgKind::SaveReq;
        req.seq = 1;
        req.title = "Save";
        req.name = "short.bin";
        ReplyCapture startCap;
        svc.handleSaveReq(viewKey, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        QCOMPARE(::write(startCap.fd.get(), "abc", 3), ssize_t(3));
        startCap.fd.reset();  // EOF
        ChannelMessage done;
        done.kind = ChannelMsgKind::SaveDone;
        done.seq = 2;
        done.id = startCap.msg.id;
        done.bytes = 10;
        ReplyCapture commitCap;
        svc.handleSaveDone(viewKey, done, commitCap.callback());
        QTRY_VERIFY(commitCap.received);
        QCOMPARE(commitCap.msg.kind, ChannelMsgKind::SaveCommitErr);
        QCOMPARE(commitCap.msg.code, std::string("size-mismatch"));
        QVERIFY(!QFile::exists(target));
    }

    // 3. expectedBytes > maxSaveBytes -> too-large + unlinked!
    {
        const QString target = tmp.filePath(QStringLiteral("big.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, target, {}, {}};
        };
        FormAFileServiceOptions opts;
        opts.maxSaveBytes = 16;
        FormAFileService svc(opts, std::move(provider));
        svc.setActiveView(viewKey);

        ChannelMessage req;
        req.kind = ChannelMsgKind::SaveReq;
        req.seq = 1;
        req.title = "Save";
        req.name = "big.bin";
        ReplyCapture startCap;
        svc.handleSaveReq(viewKey, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        ChannelMessage done;
        done.kind = ChannelMsgKind::SaveDone;
        done.seq = 2;
        done.id = startCap.msg.id;
        done.bytes = 32;
        ReplyCapture commitCap;
        svc.handleSaveDone(viewKey, done, commitCap.callback());
        QTRY_VERIFY(commitCap.received);
        QCOMPARE(commitCap.msg.kind, ChannelMsgKind::SaveCommitErr);
        QCOMPARE(commitCap.msg.code, std::string("too-large"));
        QVERIFY(!QFile::exists(target));
    }

    // 4. Idle timeout -> timeout + unlinked!
    {
        const QString target = tmp.filePath(QStringLiteral("slow.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const std::vector<FileFilter>&) {
            return FileDialogResult{false, target, {}, {}};
        };
        FormAFileServiceOptions opts;
        opts.saveIdleTimeoutMs = 100;
        FormAFileService svc(opts, std::move(provider));
        svc.setActiveView(viewKey);

        ChannelMessage req;
        req.kind = ChannelMsgKind::SaveReq;
        req.seq = 1;
        req.title = "Save";
        req.name = "slow.bin";
        ReplyCapture startCap;
        svc.handleSaveReq(viewKey, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        ChannelMessage done;
        done.kind = ChannelMsgKind::SaveDone;
        done.seq = 2;
        done.id = startCap.msg.id;
        done.bytes = 100;
        ReplyCapture commitCap;
        svc.handleSaveDone(viewKey, done, commitCap.callback());
        QTRY_VERIFY_WITH_TIMEOUT(commitCap.received, 2000);
        QCOMPARE(commitCap.msg.kind, ChannelMsgKind::SaveCommitErr);
        QCOMPARE(commitCap.msg.code, std::string("timeout"));
        QVERIFY(!QFile::exists(target));
        QVERIFY(QDir(tmp.path()).entryList(QStringList{QStringLiteral(".lcn.*")}, QDir::Hidden | QDir::Files).isEmpty());
    }
}

void TestFormAFiles::crashRecoverySaveRecordsCleanup()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString recPath = tmp.filePath(QStringLiteral("records.txt"));

    // 1. Matched active temp file (exact dev + ino) -> MUST BE UNLINKED.
    const QString matchedActive = tmp.filePath(QStringLiteral(".lcn.form-a-save-0123456789ab"));
    {
        QFile f(matchedActive);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("partial data");
    }
    struct stat stMatched{};
    QCOMPARE(::lstat(matchedActive.toUtf8().constData(), &stMatched), 0);

    // 2. Matched pending 0-byte temp file -> MUST BE UNLINKED.
    const QString matchedPending = tmp.filePath(QStringLiteral(".lcn.form-a-save-abcdef012345"));
    {
        QFile f(matchedPending);
        QVERIFY(f.open(QIODevice::WriteOnly));
    }

    // 3. Mismatched active (wrong inode) -> MUST BE PRESERVED!
    const QString wrongIno = tmp.filePath(QStringLiteral(".lcn.form-a-save-111111111111"));
    {
        QFile f(wrongIno);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("precious");
    }

    // 4. Non-empty pending -> MUST BE PRESERVED!
    const QString nonEmptyPending = tmp.filePath(QStringLiteral(".lcn.form-a-save-222222222222"));
    {
        QFile f(nonEmptyPending);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("non-empty");
    }

    // 5. Symlink with matching basename -> MUST BE PRESERVED!
    const QString victim = tmp.filePath(QStringLiteral("victim.txt"));
    {
        QFile f(victim);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("do not touch");
    }
    const QString symTemp = tmp.filePath(QStringLiteral(".lcn.form-a-save-333333333333"));
    QCOMPARE(::symlink(victim.toUtf8().constData(), symTemp.toUtf8().constData()), 0);

    // 6. Non-matching basename -> MUST BE PRESERVED!
    const QString otherFile = tmp.filePath(QStringLiteral("keepme.txt"));
    {
        QFile f(otherFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("keep");
    }
    struct stat stOther{};
    QCOMPARE(::lstat(otherFile.toUtf8().constData(), &stOther), 0);

    // Write simulated crash SaveRecords.
    {
        QFile rf(recPath);
        QVERIFY(rf.open(QIODevice::WriteOnly));
        QTextStream ts(&rf);
        ts << "active " << static_cast<qulonglong>(stMatched.st_dev) << " "
           << static_cast<qulonglong>(stMatched.st_ino) << " "
           << QString::fromStdString(hexStr(matchedActive.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(matchedPending.toUtf8().toStdString())) << "\n";
        ts << "active " << static_cast<qulonglong>(stMatched.st_dev) << " "
           << static_cast<qulonglong>(stMatched.st_ino + 999999) << " "
           << QString::fromStdString(hexStr(wrongIno.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(nonEmptyPending.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(symTemp.toUtf8().toStdString())) << "\n";
        ts << "active " << static_cast<qulonglong>(stOther.st_dev) << " "
           << static_cast<qulonglong>(stOther.st_ino) << " "
           << QString::fromStdString(hexStr(otherFile.toUtf8().toStdString())) << "\n";
    }

    FormAFileServiceOptions opts;
    opts.saveRecordsPath = recPath;
    FormAFileService svc(opts);
    const int removed = svc.cleanupAtStart();
    QCOMPARE(removed, 2);

    QVERIFY(!QFile::exists(matchedActive));
    QVERIFY(!QFile::exists(matchedPending));
    QVERIFY(QFile::exists(wrongIno));
    QVERIFY(QFile::exists(nonEmptyPending));
    struct stat stSym{};
    QCOMPARE(::lstat(symTemp.toUtf8().constData(), &stSym), 0);
    QVERIFY(S_ISLNK(stSym.st_mode));
    QVERIFY(QFile::exists(victim));
    QVERIFY(QFile::exists(otherFile));
}

QTEST_MAIN(TestFormAFiles)
#include "tst_form_a_files.moc"
