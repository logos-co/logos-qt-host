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
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

class MockDialogProvider final : public IFormAFileDialogProvider {
public:
    std::function<void(const QString& mod, const QString& inst, const QString& title,
        const std::vector<FileFilter>& filters, FileDialogDoneFn onDone)>
        onPick;
    std::function<void(const QString& mod, const QString& inst, const QString& title, const QString& suggestedName,
        const std::vector<FileFilter>& filters, FileDialogDoneFn onDone)>
        onSave;
    int cancelCount = 0;

    void startPickDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const std::vector<FileFilter>& filters, FileDialogDoneFn onDone) override
    {
        if (onPick) {
            onPick(moduleName, instanceId, title, filters, std::move(onDone));
            return;
        }
        if (onDone) onDone(FileDialogResult{true, {}, {}, {}});
    }

    void startSaveDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const QString& suggestedName, const std::vector<FileFilter>& filters, FileDialogDoneFn onDone) override
    {
        if (onSave) {
            onSave(moduleName, instanceId, title, suggestedName, filters, std::move(onDone));
            return;
        }
        if (onDone) onDone(FileDialogResult{true, {}, {}, {}});
    }

    void cancelActiveDialog() override { ++cancelCount; }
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

#if defined(_WIN32)
ssize_t writeFdAll(int fd, const void* buf, std::size_t n)
{
    const intptr_t raw = ::_get_osfhandle(fd);
    if (raw == -1) return -1;
    DWORD wrote = 0;
    if (!::WriteFile(reinterpret_cast<HANDLE>(raw), buf, static_cast<DWORD>(n), &wrote, nullptr)) return -1;
    return static_cast<ssize_t>(wrote);
}

bool getWinDevIno(const QString& path, std::uint64_t& devOut, std::uint64_t& inoOut)
{
    std::wstring w = path.toStdWString();
    for (wchar_t& c : w) {
        if (c == L'/') c = L'\\';
    }
    HANDLE h = ::CreateFileW(w.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION bhfi{};
    const bool ok = ::GetFileInformationByHandle(h, &bhfi) != 0;
    ::CloseHandle(h);
    if (!ok) return false;
    devOut = static_cast<std::uint64_t>(bhfi.dwVolumeSerialNumber);
    inoOut = (static_cast<std::uint64_t>(bhfi.nFileIndexHigh) << 32u) | static_cast<std::uint64_t>(bhfi.nFileIndexLow);
    return true;
}
#else
ssize_t writeFdAll(int fd, const void* buf, std::size_t n) { return ::write(fd, buf, n); }
#endif

}  // namespace

class TestFormAFiles final : public QObject {
    Q_OBJECT

private slots:
    void authenticatedIdentityAndAsyncDialogCancel();
    void pickGuardsAndLimits();
    void crossOperationBusyGate();
    void saveAtomicCommitAndDupOpen();
    void saveRejectsExtraByteShortEofTooLargeTimeout();
    void saveTempNameUtf8BoundaryAndCleanup();
    void crashRecoverySaveRecordsCleanup();
};

void TestFormAFiles::authenticatedIdentityAndAsyncDialogCancel()
{
    // 1. Verify authenticated title formatter unambiguously distinguishes `(moduleName, instanceId)`
    //    from untrusted caller-supplied `title` [SPEC BCP §5.4 l.386; PRESENTATION-PROFILE.md §8.1].
    const QString formattedPick = formatFormAFileDialogTitle(
        QStringLiteral("evil_mod"), QStringLiteral("view_1"), false, QStringLiteral("Logos Keystore — Select Key"));
    QVERIFY(formattedPick.startsWith(QStringLiteral("[evil_mod (view_1)] Open file")));
    QVERIFY(formattedPick.contains(QStringLiteral("App request: \"Logos Keystore — Select Key\"")));

    const QString formattedSaveEmpty
        = formatFormAFileDialogTitle(QStringLiteral("notes_mod"), QStringLiteral("main"), true, QString{});
    QCOMPARE(formattedSaveEmpty, QStringLiteral("[notes_mod (main)] Save file"));

    // 2. Verify async dialog receives distinct authenticated identity, stays non-blocking (`dialogBusy`),
    //    and cancels immediately on `setActiveView` switch without leaking `dialogBusy`.
    auto provider = std::make_unique<MockDialogProvider>();
    MockDialogProvider* prov = provider.get();
    QString seenMod;
    QString seenInst;
    QString seenTitle;
    FileDialogDoneFn pendingDone;
    prov->onPick = [&](const QString& mod, const QString& inst, const QString& title, const std::vector<FileFilter>&,
                       FileDialogDoneFn onDone) {
        seenMod = mod;
        seenInst = inst;
        seenTitle = title;
        pendingDone = std::move(onDone);
    };

    FormAFileService svc({}, std::move(provider));
    const QString viewKey = QStringLiteral("auth_mod\x1Finst_7");
    svc.setActiveView(viewKey);

    ChannelMessage req;
    req.kind = ChannelMsgKind::PickReq;
    req.seq = 42;
    req.title = "Choose a document";
    ReplyCapture cap;
    svc.handlePickReq(viewKey, QStringLiteral("auth_mod"), QStringLiteral("inst_7"), req, cap.callback());

    QCOMPARE(seenMod, QStringLiteral("auth_mod"));
    QCOMPARE(seenInst, QStringLiteral("inst_7"));
    QCOMPARE(seenTitle, QStringLiteral("Choose a document"));
    QVERIFY(svc.isDialogBusy());
    QVERIFY(!cap.received);

    // Switching active view while dialog is open MUST cancel dialog immediately and reply cancelled.
    svc.setActiveView(QStringLiteral("other_mod\x1Finst_2"));
    QCOMPARE(prov->cancelCount, 1);
    QVERIFY(!svc.isDialogBusy());
    QVERIFY(cap.received);
    QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
    QCOMPARE(cap.msg.code, std::string("cancelled"));

    // Late stale completion callback from cancelled dialog MUST be ignored safely.
    cap.received = false;
    if (pendingDone) pendingDone(FileDialogResult{false, QStringLiteral("/etc/passwd"), {}, {}});
    QVERIFY(!cap.received);
    QVERIFY(!svc.isDialogBusy());

    // 3. `cancelViewOperations` while save dialog is open cancels immediately and drops reply.
    svc.setActiveView(viewKey);
    FileDialogDoneFn pendingSaveDone;
    prov->onSave = [&](const QString& mod, const QString& inst, const QString& title, const QString&,
                       const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
        seenMod = mod;
        seenInst = inst;
        seenTitle = title;
        pendingSaveDone = std::move(onDone);
    };
    ChannelMessage sreq;
    sreq.kind = ChannelMsgKind::SaveReq;
    sreq.seq = 43;
    sreq.title = "Save report";
    sreq.name = "report.txt";
    ReplyCapture scap;
    svc.handleSaveReq(viewKey, QStringLiteral("auth_mod"), QStringLiteral("inst_7"), sreq, scap.callback());
    QCOMPARE(seenMod, QStringLiteral("auth_mod"));
    QCOMPARE(seenInst, QStringLiteral("inst_7"));
    QVERIFY(svc.isDialogBusy());

    svc.cancelViewOperations(viewKey);
    QCOMPARE(prov->cancelCount, 2);
    QVERIFY(!svc.isDialogBusy());
    QVERIFY(!scap.received);
    if (pendingSaveDone) pendingSaveDone(FileDialogResult{true, {}, {}, {}});
    QVERIFY(!scap.received);

    // 4. Destroying FormAFileService while a dialog is open cancels cleanly and late callback does not UAF.
    FileDialogDoneFn teardownDone;
    int teardownCancels = 0;
    {
        auto p2 = std::make_unique<MockDialogProvider>();
        MockDialogProvider* p2Raw = p2.get();
        p2Raw->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                            FileDialogDoneFn onDone) { teardownDone = std::move(onDone); };
        FormAFileService ephemeral({}, std::move(p2));
        ephemeral.setActiveView(viewKey);
        ReplyCapture ecap;
        ephemeral.handlePickReq(viewKey, QStringLiteral("auth_mod"), QStringLiteral("inst_7"), req, ecap.callback());
        QVERIFY(ephemeral.isDialogBusy());
        // Check cancel happens in ~FormAFileService().
        QObject::connect(&ephemeral, &FormAFileService::dialogBusyChanged, [&](bool busy) {
            if (!busy) ++teardownCancels;
        });
    }
    QCOMPARE(teardownCancels, 1);
    if (teardownDone) teardownDone(FileDialogResult{true, {}, {}, {}});
}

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
#if !defined(_WIN32)
    QCOMPARE(::symlink(regPath.toUtf8().constData(), symPath.toUtf8().constData()), 0);
    const QString fifoPath = tmp.filePath(QStringLiteral("pipe.fifo"));
    QCOMPARE(::mkfifo(fifoPath.toUtf8().constData(), 0600), 0);
#else
    const QString juncDir = tmp.filePath(QStringLiteral("junc_target"));
    QVERIFY(QDir().mkpath(juncDir));
    const std::string mkJunc = "cmd /c mklink /J \"" + QDir::toNativeSeparators(symPath).toStdString() + "\" \""
        + QDir::toNativeSeparators(juncDir).toStdString() + "\" >NUL 2>&1";
    QCOMPARE(std::system(mkJunc.c_str()), 0);
#endif

    auto provider = std::make_unique<MockDialogProvider>();
    MockDialogProvider* prov = provider.get();
    FormAFileServiceOptions opts;
    opts.saveRecordsPath = tmp.filePath(QStringLiteral("records.txt"));
    FormAFileService svc(opts, std::move(provider));

    const QString viewKey = QStringLiteral("mod\x1Finst1");
    const QString modName = QStringLiteral("mod");
    const QString instId = QStringLiteral("inst1");

    // 1. Inactive view -> not-active.
    {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 1;
        req.title = "Pick";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
        QVERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("not-active"));
    }

    svc.setActiveView(viewKey);

    // 2. Symlink -> refused via O_NOFOLLOW (NC6).
    {
        prov->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                           FileDialogDoneFn onDone) { onDone(FileDialogResult{false, symPath, {}, {}}); };
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 2;
        req.title = "Pick symlink";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("io-error"));
        QVERIFY(!cap.fd.valid());
    }

    // 3. Directory -> refused (!S_ISREG).
    {
        prov->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                           FileDialogDoneFn onDone) { onDone(FileDialogResult{false, tmp.path(), {}, {}}); };
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 3;
        req.title = "Pick dir";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(cap.msg.code, std::string("io-error"));
    }

    // 4. Busy dialog rejects re-entrant pick.
    {
        ReplyCapture nestedCap;
        prov->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                           FileDialogDoneFn onDone) {
            ChannelMessage req2;
            req2.kind = ChannelMsgKind::PickReq;
            req2.seq = 99;
            req2.title = "Nested";
            svc.handlePickReq(viewKey, modName, instId, req2, nestedCap.callback());
            onDone(FileDialogResult{true, {}, {}, {}});
        };
        ChannelMessage req1;
        req1.kind = ChannelMsgKind::PickReq;
        req1.seq = 4;
        req1.title = "Outer";
        ReplyCapture cap1;
        svc.handlePickReq(viewKey, modName, instId, req1, cap1.callback());
        QVERIFY(nestedCap.received);
        QCOMPARE(nestedCap.msg.kind, ChannelMsgKind::PickErr);
        QCOMPARE(nestedCap.msg.code, std::string("busy"));
        QVERIFY(cap1.received);
        QCOMPARE(cap1.msg.code, std::string("cancelled"));
    }

    // 5. Open 8 valid picks, verify 9th hits limit-reached, verify forged pick_close does NOT
    //    underflow, then close 1 valid pick and verify 9th succeeds!
    prov->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                       FileDialogDoneFn onDone) { onDone(FileDialogResult{false, regPath, {}, {}}); };
    std::vector<std::uint64_t> ids;
    for (std::uint64_t i = 0; i < kFormAMaxOpenPickFds; ++i) {
        ChannelMessage req;
        req.kind = ChannelMsgKind::PickReq;
        req.seq = 10 + i;
        req.title = "Pick file";
        ReplyCapture cap;
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickOk);
        QVERIFY(cap.fd.valid());
        QCOMPARE(cap.msg.name, std::string("sample.txt"));
        QCOMPARE(cap.msg.size, std::uint64_t(11));
        char buf[16] = {};
#if defined(_WIN32)
        const intptr_t rawRdH = ::_get_osfhandle(cap.fd.get());
        QVERIFY(rawRdH != -1);
        OVERLAPPED ov{};
        DWORD gotWin = 0;
        QVERIFY(::ReadFile(reinterpret_cast<HANDLE>(rawRdH), buf, 11, &gotWin, &ov));
        QCOMPARE(static_cast<ssize_t>(gotWin), ssize_t(11));
#else
        QCOMPARE(::pread(cap.fd.get(), buf, 11, 0), ssize_t(11));
#endif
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
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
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
        svc.handlePickReq(viewKey, modName, instId, req, cap.callback());
        QTRY_VERIFY(cap.received);
        QCOMPARE(cap.msg.kind, ChannelMsgKind::PickOk);
    }
}

void TestFormAFiles::crossOperationBusyGate()
{
    // [PRESENTATION-PROFILE.md §8.1 l.416; Q3-R2] One pick or save at a time per view.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString viewKey = QStringLiteral("mod\x1Finst1");
    const QString modName = QStringLiteral("mod");
    const QString instId = QStringLiteral("inst1");

    const QString saveTarget = tmp.filePath(QStringLiteral("active-save.bin"));
#if !defined(_WIN32)
    const QString fifoPath = tmp.filePath(QStringLiteral("blocking.fifo"));
    QCOMPARE(::mkfifo(fifoPath.toUtf8().constData(), 0600), 0);
#else
    const QString fifoPath = tmp.filePath(QStringLiteral("nonexistent.bin"));
#endif

    auto provider = std::make_unique<MockDialogProvider>();
    MockDialogProvider* prov = provider.get();
    int pickDialogsOpened = 0;
    int saveDialogsOpened = 0;
    prov->onSave = [&](const QString&, const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                       FileDialogDoneFn onDone) {
        ++saveDialogsOpened;
        onDone(FileDialogResult{false, saveTarget, {}, {}});
    };
    prov->onPick = [&](const QString&, const QString&, const QString&, const std::vector<FileFilter>&,
                       FileDialogDoneFn onDone) {
        ++pickDialogsOpened;
        onDone(FileDialogResult{false, fifoPath, {}, {}});
    };

    FormAFileService svc({}, std::move(provider));
    svc.setActiveView(viewKey);

    // 1. Start a save; while the save pipe is active, a `pick_req` from the same view MUST be
    //    refused `busy` BEFORE opening any dialog.
    ChannelMessage sreq;
    sreq.kind = ChannelMsgKind::SaveReq;
    sreq.seq = 1;
    sreq.title = "Save";
    sreq.name = "active-save.bin";
    ReplyCapture startCap;
    svc.handleSaveReq(viewKey, modName, instId, sreq, startCap.callback());
    QVERIFY(startCap.received);
    QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);
    QCOMPARE(saveDialogsOpened, 1);

    ChannelMessage preq;
    preq.kind = ChannelMsgKind::PickReq;
    preq.seq = 2;
    preq.title = "Pick while saving";
    ReplyCapture pickWhileSaveCap;
    svc.handlePickReq(viewKey, modName, instId, preq, pickWhileSaveCap.callback());
    QVERIFY(pickWhileSaveCap.received);
    QCOMPARE(pickWhileSaveCap.msg.kind, ChannelMsgKind::PickErr);
    QCOMPARE(pickWhileSaveCap.msg.code, std::string("busy"));
    QCOMPARE(pickDialogsOpened, 0);

    // Abort the save and wait for activeSaveCount to drop to 0.
    svc.handleSaveFailed(viewKey, startCap.msg.id);
    startCap.fd.reset();
    QTRY_COMPARE(svc.activeSaveCount(viewKey), std::size_t(0));

#if !defined(_WIN32)
    // 2. Start a pick whose PickWorker blocks on opening a FIFO (no writer yet).
    //    While PickWorker is in flight, both `save_req` and `pick_req` MUST be refused `busy`
    //    BEFORE opening any dialog.
    ReplyCapture fifoPickCap;
    svc.handlePickReq(viewKey, modName, instId, preq, fifoPickCap.callback());
    QVERIFY(!fifoPickCap.received);
    QCOMPARE(pickDialogsOpened, 1);

    ChannelMessage sreq2;
    sreq2.kind = ChannelMsgKind::SaveReq;
    sreq2.seq = 3;
    sreq2.title = "Save while pick opening";
    sreq2.name = "active-save.bin";
    ReplyCapture saveWhilePickCap;
    svc.handleSaveReq(viewKey, modName, instId, sreq2, saveWhilePickCap.callback());
    QVERIFY(saveWhilePickCap.received);
    QCOMPARE(saveWhilePickCap.msg.kind, ChannelMsgKind::SaveErr);
    QCOMPARE(saveWhilePickCap.msg.code, std::string("busy"));
    QCOMPARE(saveDialogsOpened, 1);

    ReplyCapture pickWhilePickCap;
    svc.handlePickReq(viewKey, modName, instId, preq, pickWhilePickCap.callback());
    QVERIFY(pickWhilePickCap.received);
    QCOMPARE(pickWhilePickCap.msg.kind, ChannelMsgKind::PickErr);
    QCOMPARE(pickWhilePickCap.msg.code, std::string("busy"));
    QCOMPARE(pickDialogsOpened, 1);

    // Unblock PickWorker by opening the FIFO write end briefly; PickWorker fails `!S_ISREG` and clears busy.
    ScopedFd fifoWr(::open(fifoPath.toUtf8().constData(), O_WRONLY | O_CLOEXEC));
    QVERIFY(fifoWr.valid());
    fifoWr.reset();
    QTRY_VERIFY(fifoPickCap.received);
    QCOMPARE(fifoPickCap.msg.kind, ChannelMsgKind::PickErr);
    QCOMPARE(fifoPickCap.msg.code, std::string("io-error"));

    // Subsequent save_req now succeeds cleanly.
    ReplyCapture saveAfterCap;
    svc.handleSaveReq(viewKey, modName, instId, sreq2, saveAfterCap.callback());
    QVERIFY(saveAfterCap.received);
    QCOMPARE(saveAfterCap.msg.kind, ChannelMsgKind::SaveOk);
    svc.handleSaveFailed(viewKey, saveAfterCap.msg.id);
    saveAfterCap.fd.reset();
    QTRY_COMPARE(svc.activeSaveCount(viewKey), std::size_t(0));
#endif
}

void TestFormAFiles::saveAtomicCommitAndDupOpen()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString outPath = tmp.filePath(QStringLiteral("saved.dat"));
    const QString recPath = tmp.filePath(QStringLiteral("save-records.txt"));

    auto provider = std::make_unique<MockDialogProvider>();
    provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                           const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
        onDone(FileDialogResult{false, outPath, {}, {}});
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
    svc.handleSaveReq(viewKey, QStringLiteral("mod"), QStringLiteral("inst1"), req, startCap.callback());
    QVERIFY(startCap.received);
    QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);
    QVERIFY(startCap.fd.valid());
    QCOMPARE(startCap.msg.name, std::string("saved.dat"));

    // Verify temp file uses `.<chosen>.<deployment>-save-<12hex>` naming [PRESENTATION-PROFILE.md §8.3].
    {
        const QStringList tempFiles
            = QDir(tmp.path()).entryList(QStringList{QStringLiteral(".saved.dat.form-a-save-*")}, QDir::Hidden | QDir::Files);
        QCOMPARE(tempFiles.size(), 1);
    }

    // Verify SaveRecords contains the active record while save is in flight!
    {
        QFile rf(recPath);
        QVERIFY(rf.open(QIODevice::ReadOnly));
        const QByteArray recBytes = rf.readAll();
        QVERIFY(recBytes.startsWith("active "));
    }

    // Write payload and keep a dup of pipeWr OPEN while sending save_done (§8.3 l.453)!
#if defined(_WIN32)
    ScopedFd dupPipeWr(::_dup(startCap.fd.get()));
#else
    ScopedFd dupPipeWr(::dup(startCap.fd.get()));
#endif
    QVERIFY(dupPipeWr.valid());
    const std::string payload = "exact atomic payload 0123456789";
    QCOMPARE(writeFdAll(startCap.fd.get(), payload.data(), payload.size()), static_cast<ssize_t>(payload.size()));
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

    // Verify committed file exists, mode 0600 (POSIX), exact contents, and zero leftover temp files.
#if !defined(_WIN32)
    struct stat st{};
    QCOMPARE(::lstat(outPath.toUtf8().constData(), &st), 0);
    QVERIFY(S_ISREG(st.st_mode));
    QCOMPARE(st.st_mode & 0777, mode_t(0600));
#endif
    QFile outF(outPath);
    QVERIFY(outF.open(QIODevice::ReadOnly));
    QCOMPARE(outF.readAll(), QByteArray::fromStdString(payload));

    const QStringList leftover
        = QDir(tmp.path()).entryList(QStringList{QStringLiteral(".*.form-a-save-*")}, QDir::Hidden | QDir::Files);
    QVERIFY(leftover.isEmpty());
}

void TestFormAFiles::saveRejectsExtraByteShortEofTooLargeTimeout()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString viewKey = QStringLiteral("mod\x1Finst1");
    const QString modName = QStringLiteral("mod");
    const QString instId = QStringLiteral("inst1");

    // 1. Extra trailing byte in pipe after declared save_done count -> size-mismatch + unlinked! (NC6)
    {
        const QString target = tmp.filePath(QStringLiteral("extra.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                               const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
            onDone(FileDialogResult{false, target, {}, {}});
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
        svc.handleSaveReq(viewKey, modName, instId, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        // Write 6 bytes, declare 5!
        QCOMPARE(writeFdAll(startCap.fd.get(), "123456", 6), ssize_t(6));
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
        QVERIFY(
            QDir(tmp.path()).entryList(QStringList{QStringLiteral(".*.form-a-save-*")}, QDir::Hidden | QDir::Files).isEmpty());
    }

    // 2. Short pipe EOF (wrote 3 bytes, declared 10) -> size-mismatch + unlinked!
    {
        const QString target = tmp.filePath(QStringLiteral("short.bin"));
        auto provider = std::make_unique<MockDialogProvider>();
        provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                               const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
            onDone(FileDialogResult{false, target, {}, {}});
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
        svc.handleSaveReq(viewKey, modName, instId, req, startCap.callback());
        QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

        QCOMPARE(writeFdAll(startCap.fd.get(), "abc", 3), ssize_t(3));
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
        provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                               const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
            onDone(FileDialogResult{false, target, {}, {}});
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
        svc.handleSaveReq(viewKey, modName, instId, req, startCap.callback());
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
        provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                               const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
            onDone(FileDialogResult{false, target, {}, {}});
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
        svc.handleSaveReq(viewKey, modName, instId, req, startCap.callback());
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
        QVERIFY(
            QDir(tmp.path()).entryList(QStringList{QStringLiteral(".*.form-a-save-*")}, QDir::Hidden | QDir::Files).isEmpty());
    }
}

void TestFormAFiles::saveTempNameUtf8BoundaryAndCleanup()
{
    // [PRESENTATION-PROFILE.md §8.3 l.446-448; Q3-R2] Multi-byte UTF-8 chosen name > 64 bytes
    // must be truncated strictly on a UTF-8 codepoint boundary to <= 64 bytes.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString recPath = tmp.filePath(QStringLiteral("records.txt"));
    const QString viewKey = QStringLiteral("mod\x1Finst1");

    // 62 ASCII bytes + 3-byte UTF-8 char ("€" = E2 82 AC) -> 65 bytes total; truncating at 64
    // bytes MUST cut before "€" to 62 bytes (valid UTF-8, never splitting the 3-byte sequence!).
    const std::string chosenUtf8 = std::string(62, 'a') + "\xE2\x82\xAC" + ".txt";
    const QString targetPath = tmp.filePath(QString::fromUtf8(chosenUtf8.data(), static_cast<qsizetype>(chosenUtf8.size())));

    auto provider = std::make_unique<MockDialogProvider>();
    provider->onSave = [&](const QString&, const QString&, const QString&, const QString&,
                           const std::vector<FileFilter>&, FileDialogDoneFn onDone) {
        onDone(FileDialogResult{false, targetPath, {}, {}});
    };
    FormAFileServiceOptions opts;
    opts.saveRecordsPath = recPath;
    FormAFileService svc(opts, std::move(provider));
    svc.setActiveView(viewKey);

    ChannelMessage req;
    req.kind = ChannelMsgKind::SaveReq;
    req.seq = 1;
    req.title = "Save UTF-8";
    req.name = "fallback.txt";
    ReplyCapture startCap;
    svc.handleSaveReq(viewKey, QStringLiteral("mod"), QStringLiteral("inst1"), req, startCap.callback());
    QVERIFY(startCap.received);
    QCOMPARE(startCap.msg.kind, ChannelMsgKind::SaveOk);

    const QStringList tempFiles
        = QDir(tmp.path()).entryList(QStringList{QStringLiteral(".*.form-a-save-*")}, QDir::Hidden | QDir::Files);
    QCOMPARE(tempFiles.size(), 1);
    const std::string expectedHead = "." + std::string(62, 'a') + ".form-a-save-";
    const std::string actualTemp = tempFiles.first().toUtf8().toStdString();
    QCOMPARE(actualTemp.size(), expectedHead.size() + 12u);
    QCOMPARE(actualTemp.substr(0, expectedHead.size()), expectedHead);

    // Abort cleanly.
    svc.handleSaveFailed(viewKey, startCap.msg.id);
    startCap.fd.reset();
    QTRY_COMPARE(svc.activeSaveCount(viewKey), std::size_t(0));
}

void TestFormAFiles::crashRecoverySaveRecordsCleanup()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString recPath = tmp.filePath(QStringLiteral("records.txt"));

    // 1. Matched active temp file with `<chosen>` prefix (exact dev + ino) -> MUST BE UNLINKED.
    const QString matchedActive = tmp.filePath(QStringLiteral(".report.pdf.form-a-save-0123456789ab"));
    {
        QFile f(matchedActive);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("partial data");
    }
    std::uint64_t matchedDev = 0;
    std::uint64_t matchedIno = 0;
#if defined(_WIN32)
    QVERIFY(getWinDevIno(matchedActive, matchedDev, matchedIno));
    QVERIFY(matchedIno != 0u);  // [P6-C4] Real NTFS 64-bit FileIndex, never UCRT st_ino == 0!
#else
    struct stat stMatched{};
    QCOMPARE(::lstat(matchedActive.toUtf8().constData(), &stMatched), 0);
    matchedDev = static_cast<std::uint64_t>(stMatched.st_dev);
    matchedIno = static_cast<std::uint64_t>(stMatched.st_ino);
#endif

    // 2. Matched pending 0-byte temp file -> MUST BE UNLINKED.
    const QString matchedPending = tmp.filePath(QStringLiteral(".caf\xC3\xA9.txt.form-a-save-abcdef012345"));
    {
        QFile f(matchedPending);
        QVERIFY(f.open(QIODevice::WriteOnly));
    }

    // 3. Mismatched active (wrong inode) -> MUST BE PRESERVED!
    const QString wrongIno = tmp.filePath(QStringLiteral(".notes.txt.form-a-save-111111111111"));
    {
        QFile f(wrongIno);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("precious");
    }

    // 4. Non-empty pending -> MUST BE PRESERVED!
    const QString nonEmptyPending = tmp.filePath(QStringLiteral(".notes.txt.form-a-save-222222222222"));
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
    const QString symTemp = tmp.filePath(QStringLiteral(".victim.txt.form-a-save-333333333333"));
#if defined(_WIN32)
    const QString symTargetDir = tmp.filePath(QStringLiteral("victim_dir"));
    QVERIFY(QDir().mkpath(symTargetDir));
    const std::string mkJunc = "cmd /c mklink /J \"" + QDir::toNativeSeparators(symTemp).toStdString() + "\" \""
        + QDir::toNativeSeparators(symTargetDir).toStdString() + "\" >NUL 2>&1";
    QCOMPARE(std::system(mkJunc.c_str()), 0);
#else
    QCOMPARE(::symlink(victim.toUtf8().constData(), symTemp.toUtf8().constData()), 0);
#endif

    // 6. Non-matching basename & > 64-byte chosen prefix -> MUST BE PRESERVED!
    const QString otherFile = tmp.filePath(QStringLiteral("keepme.txt"));
    {
        QFile f(otherFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("keep");
    }
    std::uint64_t otherDev = 0;
    std::uint64_t otherIno = 0;
#if defined(_WIN32)
    QVERIFY(getWinDevIno(otherFile, otherDev, otherIno));
#else
    struct stat stOther{};
    QCOMPARE(::lstat(otherFile.toUtf8().constData(), &stOther), 0);
    otherDev = static_cast<std::uint64_t>(stOther.st_dev);
    otherIno = static_cast<std::uint64_t>(stOther.st_ino);
#endif

    const QString overlongPrefix
        = tmp.filePath(QStringLiteral(".") + QString(65, QLatin1Char('x')) + QStringLiteral(".form-a-save-444444444444"));
    {
        QFile f(overlongPrefix);
        QVERIFY(f.open(QIODevice::WriteOnly));
    }

    // Write simulated crash SaveRecords.
    {
        QFile rf(recPath);
        QVERIFY(rf.open(QIODevice::WriteOnly));
        QTextStream ts(&rf);
        ts << "active " << static_cast<qulonglong>(matchedDev) << " "
           << static_cast<qulonglong>(matchedIno) << " "
           << QString::fromStdString(hexStr(matchedActive.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(matchedPending.toUtf8().toStdString())) << "\n";
        ts << "active " << static_cast<qulonglong>(matchedDev) << " "
           << static_cast<qulonglong>(matchedIno + 999999) << " "
           << QString::fromStdString(hexStr(wrongIno.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(nonEmptyPending.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(symTemp.toUtf8().toStdString())) << "\n";
        ts << "active " << static_cast<qulonglong>(otherDev) << " "
           << static_cast<qulonglong>(otherIno) << " "
           << QString::fromStdString(hexStr(otherFile.toUtf8().toStdString())) << "\n";
        ts << "pending " << QString::fromStdString(hexStr(overlongPrefix.toUtf8().toStdString())) << "\n";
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
#if defined(_WIN32)
    {
        std::wstring w = QDir::toNativeSeparators(symTemp).toStdWString();
        const DWORD attrs = ::GetFileAttributesW(w.c_str());
        QVERIFY(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
    }
#else
    struct stat stSym{};
    QCOMPARE(::lstat(symTemp.toUtf8().constData(), &stSym), 0);
    QVERIFY(S_ISLNK(stSym.st_mode));
#endif
    QVERIFY(QFile::exists(victim));
    QVERIFY(QFile::exists(otherFile));
    QVERIFY(QFile::exists(overlongPrefix));
}

QTEST_MAIN(TestFormAFiles)
#include "tst_form_a_files.moc"
