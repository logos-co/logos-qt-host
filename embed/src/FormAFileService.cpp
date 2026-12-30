#include "lcn/qt/embed/FormAFileService.hpp"

#include "CborMin.hpp"

#include <lcn/qt/TrustedDialog.h>

#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QShortcutEvent>
#include <QThread>
#include <QTimer>
#include <QWidget>

#include <errno.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <poll.h>
#if !defined(__APPLE__)
#include <sys/eventfd.h>
#include <sys/random.h>
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace lcn::qt::embed {

namespace {

using lcn::qt_host::ChannelMessage;
using lcn::qt_host::ChannelMsgKind;
using lcn::qt_host::FileFilter;
using lcn::qt_host::ScopedFd;

Q_STATIC_LOGGING_CATEGORY(lcFiles, "lcn.qt.files")

constexpr std::size_t kMaxTotalConcurrentSaves = 8u;
constexpr std::size_t kPipeReadChunkBytes = 65536u;

#if defined(_WIN32)
std::optional<std::wstring> utf8ToWide(std::string_view s)
{
    if (s.empty()) return std::wstring();
    const int need
        = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return std::nullopt;
    std::wstring out(static_cast<std::size_t>(need), L'\0');
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), out.data(), need)
        <= 0) {
        return std::nullopt;
    }
    return out;
}

std::wstring toWinPathW(const std::string& utf8)
{
    auto w = utf8ToWide(utf8);
    if (!w.has_value()) return {};
    for (wchar_t& c : *w) {
        if (c == L'/') c = L'\\';
    }
    return *w;
}

bool winFileIdentity(HANDLE h, std::uint64_t& devOut, std::uint64_t& inoOut, std::uint64_t& sizeOut,
    std::uint32_t& nlinkOut, DWORD& attrsOut)
{
    BY_HANDLE_FILE_INFORMATION bhfi{};
    if (!::GetFileInformationByHandle(h, &bhfi)) return false;
    devOut = static_cast<std::uint64_t>(bhfi.dwVolumeSerialNumber);
    inoOut = (static_cast<std::uint64_t>(bhfi.nFileIndexHigh) << 32u) | static_cast<std::uint64_t>(bhfi.nFileIndexLow);
    sizeOut = (static_cast<std::uint64_t>(bhfi.nFileSizeHigh) << 32u) | static_cast<std::uint64_t>(bhfi.nFileSizeLow);
    nlinkOut = static_cast<std::uint32_t>(bhfi.nNumberOfLinks);
    attrsOut = bhfi.dwFileAttributes;
    return true;
}

class WinSelfOnlySecurity {
public:
    WinSelfOnlySecurity()
    {
        HANDLE tok = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok)) return;
        DWORD needed = 0;
        (void)::GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        if (needed == 0) {
            ::CloseHandle(tok);
            return;
        }
        userBuf_.resize(needed);
        if (!::GetTokenInformation(tok, TokenUser, userBuf_.data(), needed, &needed)) {
            ::CloseHandle(tok);
            return;
        }
        ::CloseHandle(tok);

        auto* tu = reinterpret_cast<TOKEN_USER*>(userBuf_.data());
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = GENERIC_ALL;
        ea.grfAccessMode = SET_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
        ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(tu->User.Sid);

        if (::SetEntriesInAclW(1, &ea, nullptr, &dacl_) != ERROR_SUCCESS || dacl_ == nullptr) {
            dacl_ = nullptr;
            return;
        }
        if (!::InitializeSecurityDescriptor(&sd_, SECURITY_DESCRIPTOR_REVISION)
            || !::SetSecurityDescriptorDacl(&sd_, TRUE, dacl_, FALSE)
            || !::SetSecurityDescriptorControl(&sd_, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
            ::LocalFree(dacl_);
            dacl_ = nullptr;
            return;
        }
        sa_.nLength = sizeof(sa_);
        sa_.lpSecurityDescriptor = &sd_;
        sa_.bInheritHandle = FALSE;
        valid_ = true;
    }

    ~WinSelfOnlySecurity()
    {
        if (dacl_ != nullptr) ::LocalFree(dacl_);
    }

    WinSelfOnlySecurity(const WinSelfOnlySecurity&) = delete;
    WinSelfOnlySecurity& operator=(const WinSelfOnlySecurity&) = delete;

    SECURITY_ATTRIBUTES* get() { return valid_ ? &sa_ : nullptr; }

private:
    std::vector<std::uint8_t> userBuf_;
    PACL dacl_ = nullptr;
    SECURITY_DESCRIPTOR sd_{};
    SECURITY_ATTRIBUTES sa_{};
    bool valid_ = false;
};

bool isAsciiAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
#endif

bool createPipeCloExec(int pfd[2])
{
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = FALSE;
    HANDLE hRd = INVALID_HANDLE_VALUE;
    HANDLE hWr = INVALID_HANDLE_VALUE;
    if (!::CreatePipe(&hRd, &hWr, &sa, static_cast<DWORD>(kPipeReadChunkBytes))) return false;
    const int rfd = ::_open_osfhandle(reinterpret_cast<intptr_t>(hRd), _O_RDONLY | _O_BINARY);
    if (rfd < 0) {
        ::CloseHandle(hRd);
        ::CloseHandle(hWr);
        return false;
    }
    const int wfd = ::_open_osfhandle(reinterpret_cast<intptr_t>(hWr), _O_WRONLY | _O_BINARY);
    if (wfd < 0) {
        ::_close(rfd);
        ::CloseHandle(hWr);
        return false;
    }
    pfd[0] = rfd;
    pfd[1] = wfd;
    return true;
#elif defined(__APPLE__)
    if (::pipe(pfd) != 0) return false;
    for (int i = 0; i < 2; ++i) {
        const int fl = ::fcntl(pfd[i], F_GETFD);
        if (fl < 0 || ::fcntl(pfd[i], F_SETFD, fl | FD_CLOEXEC) != 0) {
            ::close(pfd[0]);
            ::close(pfd[1]);
            pfd[0] = -1;
            pfd[1] = -1;
            return false;
        }
    }
    return true;
#else
    return ::pipe2(pfd, O_CLOEXEC) == 0;
#endif
}

// [PRESENTATION-PROFILE.md §8.3 l.456, Q4-C5] On macOS use `F_FULLFSYNC` with `fsync` fallback
// for filesystems where `F_FULLFSYNC` returns ENOTSUP / EINVAL.
int syncFileFd(int fd)
{
#if defined(_WIN32)
    const intptr_t raw = ::_get_osfhandle(fd);
    if (raw == -1) return -1;
    return ::FlushFileBuffers(reinterpret_cast<HANDLE>(raw)) ? 0 : -1;
#elif defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return 0;
    if (errno == ENOTSUP || errno == EINVAL) return ::fsync(fd);
    return -1;
#else
    return ::fsync(fd);
#endif
}

std::string randomHex(std::size_t numBytes)
{
    std::vector<std::uint8_t> buf(numBytes, 0);
#if defined(_WIN32)
    (void)::BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#elif defined(__APPLE__)
    ::arc4random_buf(buf.data(), numBytes);
#else
    std::size_t got = 0;
    while (got < numBytes) {
        const ssize_t n = ::getrandom(buf.data() + got, numBytes - got, 0);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (errno == EINTR) continue;
        // Fallback to /dev/urandom if getrandom fails.
        const int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (ufd >= 0) {
            while (got < numBytes) {
                const ssize_t r = ::read(ufd, buf.data() + got, numBytes - got);
                if (r <= 0) break;
                got += static_cast<std::size_t>(r);
            }
            ::close(ufd);
        }
        break;
    }
#endif
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(numBytes * 2);
    for (std::uint8_t b : buf) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string hexEncode(const std::string& raw)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kHex[(c >> 4) & 0x0Fu]);
        out.push_back(kHex[c & 0x0Fu]);
    }
    return out;
}

bool hexDecode(const std::string& hex, std::string& out)
{
    if ((hex.size() % 2) != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

bool isSafeToken(const std::string& s)
{
    if (s.empty() || s.size() > 24) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

constexpr std::size_t kMaxSaveChosenPrefixBytes = 64u;

// Truncates a valid UTF-8 filename to at most `maxBytes` bytes on a UTF-8 codepoint boundary
// [PRESENTATION-PROFILE.md §8.3 l.446-448, Q3-R2].
std::string truncateUtf8Boundary(const std::string& utf8, std::size_t maxBytes)
{
    if (utf8.size() <= maxBytes) return utf8;
    std::size_t len = maxBytes;
    while (len > 0u && (static_cast<unsigned char>(utf8[len]) & 0xC0u) == 0x80u) {
        --len;
    }
    return utf8.substr(0, len);
}

// Validates `.<chosen_trunc>.<deployment>-save-<12hex>` where `<chosen_trunc>` is 1..64 valid
// filename bytes [PRESENTATION-PROFILE.md §8.3 l.446-448, Q3-R2].
bool isValidSaveTempBaseName(const std::string& base, const std::string& deployment)
{
    const std::string mid = "." + deployment + "-save-";
    const std::size_t tailLen = mid.size() + 12u;
    if (base.size() < 1u + 1u + tailLen) return false;
    if (base[0] != '.') return false;

    const std::size_t chosenLen = base.size() - 1u - tailLen;
    if (chosenLen == 0u || chosenLen > kMaxSaveChosenPrefixBytes) return false;

    const std::size_t midPos = 1u + chosenLen;
    if (base.compare(midPos, mid.size(), mid) != 0) return false;

    for (std::size_t i = midPos + mid.size(); i < base.size(); ++i) {
        const char c = base[i];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex) return false;
    }

    const std::string chosenTrunc = base.substr(1u, chosenLen);
    return lcn::qt_host::validateSuggestedFileName(chosenTrunc);
}

bool writeAllFd(int fd, const void* data, std::size_t len)
{
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::size_t written = 0;
    while (written < len) {
#if defined(_WIN32)
        const intptr_t raw = ::_get_osfhandle(fd);
        if (raw == -1) return false;
        DWORD wrote = 0;
        const DWORD chunk
            = static_cast<DWORD>(std::min<std::size_t>(len - written, static_cast<std::size_t>(1024u * 1024u)));
        if (!::WriteFile(reinterpret_cast<HANDLE>(raw), p + written, chunk, &wrote, nullptr) || wrote == 0) {
            return false;
        }
        written += static_cast<std::size_t>(wrote);
#else
        const ssize_t n = ::write(fd, p + written, len - written);
        if (n > 0) {
            written += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
#endif
    }
    return true;
}

bool splitParentAndBase(const std::string& absPath, std::string& parentDir, std::string& baseName)
{
    if (absPath.empty()) return false;
    if (absPath.find('\0') != std::string::npos) return false;
#if defined(_WIN32)
    // [P6-C4] Support Windows drive-letter (`C:/...`, `C:\...`) and UNC (`//srv/share/...`,
    // `\\srv\share\...`) absolute paths returned by QFileDialog.
    const bool isDrive = absPath.size() >= 4u && isAsciiAlpha(absPath[0]) && absPath[1] == ':'
        && (absPath[2] == '/' || absPath[2] == '\\');
    const bool isUnc = absPath.size() >= 5u
        && ((absPath[0] == '/' && absPath[1] == '/') || (absPath[0] == '\\' && absPath[1] == '\\'));
    if (!isDrive && !isUnc) return false;

    const std::size_t slash = absPath.find_last_of("/\\");
    if (slash == std::string::npos) return false;
    baseName = absPath.substr(slash + 1u);
    if (baseName.empty() || baseName == "." || baseName == "..") return false;
    if (baseName.find('/') != std::string::npos || baseName.find('\\') != std::string::npos
        || baseName.find(':') != std::string::npos) {
        return false;
    }

    if (isDrive) {
        if (slash < 2u) return false;
        parentDir = (slash == 2u) ? absPath.substr(0, 3u) : absPath.substr(0, slash);
        return true;
    }

    // UNC: require `\\server\share\...` so parentDir includes both server and share.
    const std::size_t srvEnd = absPath.find_first_of("/\\", 2u);
    if (srvEnd == std::string::npos || srvEnd == 2u) return false;
    const std::size_t shareEnd = absPath.find_first_of("/\\", srvEnd + 1u);
    if (shareEnd == std::string::npos || shareEnd == srvEnd + 1u) return false;
    if (slash < shareEnd) return false;
    parentDir = absPath.substr(0, slash);
    return true;
#else
    if (absPath[0] != '/') return false;
    const std::size_t slash = absPath.rfind('/');
    if (slash == std::string::npos) return false;
    baseName = absPath.substr(slash + 1);
    if (baseName.empty() || baseName == "." || baseName == "..") return false;
    if (baseName.find('/') != std::string::npos || baseName.find('\\') != std::string::npos) return false;
    parentDir = (slash == 0) ? "/" : absPath.substr(0, slash);
    return true;
#endif
}

QString sanitizeErrorText(const QString& raw, const QString& fallback)
{
    std::string utf8 = raw.toUtf8().toStdString();
    std::string cleaned;
    cleaned.reserve(std::min<std::size_t>(utf8.size(), lcn::qt_host::kFormAMaxMessageBytes));
    for (unsigned char c : utf8) {
        if (cleaned.size() >= lcn::qt_host::kFormAMaxMessageBytes) break;
        if (c < 0x20u || c == 0x7Fu) {
            cleaned.push_back(' ');
        } else {
            cleaned.push_back(static_cast<char>(c));
        }
    }
    if (!cleaned.empty() && lcn::qt_host::validateOneLineText(cleaned, lcn::qt_host::kFormAMaxMessageBytes)) {
        return QString::fromStdString(cleaned);
    }
    return fallback;
}

QString buildQtNameFilter(const std::vector<FileFilter>& filters)
{
    if (filters.empty()) return {};
    QStringList parts;
    for (const auto& f : filters) {
        QStringList pats;
        for (const auto& p : f.patterns) pats.push_back(QString::fromStdString(p));
        parts.push_back(QStringLiteral("%1 (%2)").arg(QString::fromStdString(f.name), pats.join(QLatin1Char(' '))));
    }
    return parts.join(QStringLiteral(";;"));
}

void trust(const lcn_trusted_qt_host_v1_t* hostTable, QDialog* dialog)
{
    if (hostTable && hostTable->trust_dialog) hostTable->trust_dialog(hostTable->host_ctx, dialog);
}

// Qt's file dialog, with an end that is safe while Qt is still inside it. "Replace it?", "Delete it?", "File not
// found" and some of its menus are on the stack, each in an event loop of its own that Qt runs from within the dialog.
// They are children of the dialog, and Qt goes on with the dialog when they are closed. An app chooses when it ends, so
// it may end just then.
class FileDialog final : public QFileDialog {
public:
    FileDialog(const lcn_trusted_qt_host_v1_t* hostTable, bool drawnByTheSystem, QWidget* window)
        : QFileDialog(window),
          hostTable_(hostTable)
    {
        if (!drawnByTheSystem) setOption(DontUseNativeDialog);
        setOption(DontConfirmOverwrite, buttons() != nullptr);  // then it is askWhetherToReplace() that asks
        connect(this, &QDialog::finished, this, &FileDialog::deleteWhenUnused, Qt::SingleShotConnection);
        if (window == nullptr) return;
        // The window would delete its children, and the dialog with them.
        connect(window, &QObject::destroyed, this, [this] {
            setParent(nullptr, windowFlags());
            end();
        });
    }

    // None where the system draws the dialog.
    QDialogButtonBox* buttons() const { return findChild<QDialogButtonBox*>(); }

    void accept() override
    {
        if (ended_) return;  // by a press that names a button, while the dialog waits to be deleted
        const QFileInfo file(selectedFiles().value(0));
        if (acceptMode() == AcceptSave && testOption(DontConfirmOverwrite) && file.exists() && !file.isDir()) {
            askWhetherToReplace(file);
        } else {
            QFileDialog::accept();
        }
    }

    // For the person all of it is gone at once. What Qt asked or warned about ends as if closed: with its "No" or "OK".
    void end()
    {
        if (std::exchange(ended_, true)) return;
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
            // The menu of the side bar has no parent, but its entries have.
            const QList<QAction*> entries = menu->actions();
            const QList<QAction*> own = findChildren<QAction*>();
            if (std::any_of(entries.begin(), entries.end(), [&](QAction* entry) { return own.contains(entry); })) {
                menu->close();
            }
        }
        const QWidgetList parts = findChildren<QWidget*>();
        for (QWidget* part : parts) {
            if (part->isWindow() && part->isVisible()) part->close();
        }
        reject();
        if (QThread::currentThread()->loopLevel() < outermost_) {
            delete this;  // the program's own loop is over, so there is no later
        }
    }

private:
    // Deletes the dialog once no event loop runs but the program's own.
    void deleteWhenUnused()
    {
        if (QThread::currentThread()->loopLevel() <= outermost_) {
            deleteLater();
        } else {
            connect(qApp, &QCoreApplication::aboutToQuit, this, &QObject::deleteLater, Qt::UniqueConnection);
            QTimer::singleShot(20, this, [this] { deleteWhenUnused(); });
        }
    }

    // As Qt asks it, but as a trusted dialog, so that a press that was meant for "Save" is no yes here either.
    void askWhetherToReplace(const QFileInfo& file)
    {
        const QString text = tr("%1 already exists.\nDo you want to replace it?").arg(file.fileName());
        auto* question
            = new QMessageBox(QMessageBox::Warning, windowTitle(), text, QMessageBox::Yes | QMessageBox::No, this);
        question->setOption(QMessageBox::Option::DontUseNativeDialog);
        question->setAttribute(Qt::WA_DeleteOnClose);
        question->setTextFormat(Qt::PlainText);  // the app may have chosen the name
        question->setDefaultButton(QMessageBox::No);
        question->setEscapeButton(QMessageBox::No);
        question->button(QMessageBox::No)->setProperty(kCancelProperty, true);
        trust(hostTable_, question);
        connect(question, &QDialog::finished, this, [this, asked = selectedFiles().value(0)](int answer) {
            // If that file went away meanwhile, the list has marked the next one, and nobody was asked about it.
            const bool isTheSame = selectedFiles().value(0) == asked;
            if (answer == QMessageBox::Yes && isTheSame && !ended_) QFileDialog::accept();
        });
        question->open();
    }

    const lcn_trusted_qt_host_v1_t* hostTable_;
    const int outermost_ = std::min(1, QThread::currentThread()->loopLevel());  // 0 in a program that runs none
    bool ended_ = false;
};

// The system's own dialog takes "Save" and Return as soon as it is there, and cannot be held to a first moment. So it
// is opened only when what the person pressed for the app is over: no button and no key is down, and the last press or
// release was as long ago as a first moment lasts. This follows them from the start, since the app asks after one.
class Presses final : public QObject {
public:
    Presses()
    {
        qApp->installEventFilter(this);
        look_.setSingleShot(true);
        connect(&look_, &QTimer::timeout, this, [this] {
            const bool wasOver = std::exchange(over_, areOver());
            if (wasOver && over_) {
                then_();
            } else {
                look_.start(kRoundMs);
            }
        });
    }

    void whenOver(std::function<void()> then)
    {
        then_ = std::move(then);
        over_ = false;
        look_.start(0);
    }

    bool eventFilter(QObject* receiver, QEvent* event) override
    {
        if (event->type() == QEvent::Shortcut) {
            // Of the later keys of a shortcut with several, nothing else is seen.
            const QKeySequence& keys = static_cast<QShortcutEvent*>(event)->key();
            if (!keys.isEmpty()) keyDown_ = keys[keys.count() - 1].key();
            last_.start();
        }
        // The Return that ends an input method's word reaches no window either. A key may still be down: a view can end
        // the word too.
        if (event->type() == QEvent::InputMethod) last_.start();
        if (!receiver->isWindowType()) return false;  // a window gets each press first, and once
        switch (event->type()) {
        case QEvent::ShortcutOverride:  // comes before the press, and alone if a shortcut takes the key
        case QEvent::KeyPress:
            if (isModifier(event)) break;
            keyDown_ = static_cast<QKeyEvent*>(event)->key();
            last_.start();
            break;
        case QEvent::KeyRelease:
            if (static_cast<QKeyEvent*>(event)->key() != keyDown_) break;
            keyDown_ = 0;
            last_.start();
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseButtonRelease:  // an app asks at this one, however long the button was down
        case QEvent::TouchBegin:
        case QEvent::TouchEnd:
        case QEvent::TabletPress:
        case QEvent::TabletRelease:
            last_.start();
            break;
        default:
            break;
        }
        return false;
    }

private:
    // Two rounds must find them over: a press that waited while the program stood still comes in between.
    static constexpr int kRoundMs = 50;
    // A key that is down repeats by then, or not at all. Its release may have gone to another program.
    static constexpr int kKeyRepeatsWithinMs = 2000;

    static bool isModifier(const QEvent* event)
    {
        const int key = static_cast<const QKeyEvent*>(event)->key();
        return key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Meta || key == Qt::Key_Alt;
    }

    bool areOver() const
    {
        if (QGuiApplication::mouseButtons() != Qt::NoButton) return false;
        if (!last_.isValid()) return true;
        return last_.elapsed() >= std::max(firstMomentMs(), keyDown_ != 0 ? kKeyRepeatsWithinMs : 0);
    }

    QTimer look_;
    QElapsedTimer last_;
    int keyDown_ = 0;
    bool over_ = false;
    std::function<void()> then_;
};

// Default production dialog provider using heap-allocated `QFileDialog::open()` (zero nested
// event loops) wrapped in `hostTable->trust_dialog` [PRESENTATION-PROFILE.md §6, §7.6, §8.1; Q3-R1].
class QtFormAFileDialogProvider final : public IFormAFileDialogProvider {
public:
    explicit QtFormAFileDialogProvider(const FormAFileServiceOptions& options)
        : hostTable_(options.hostTable),
          parentWindow_(options.parentWindow),
          presses_(options.systemDialogs ? std::make_unique<Presses>() : nullptr)
    {
    }

    ~QtFormAFileDialogProvider() override { cancelActiveDialog(); }

    void startPickDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const std::vector<FileFilter>& filters, FileDialogDoneFn onDone) override
    {
        openDialog(false, moduleName, instanceId, title, QString{}, filters, std::move(onDone));
    }

    void startSaveDialog(const QString& moduleName, const QString& instanceId, const QString& title,
        const QString& suggestedName, const std::vector<FileFilter>& filters, FileDialogDoneFn onDone) override
    {
        openDialog(true, moduleName, instanceId, title, suggestedName, filters, std::move(onDone));
    }

    void cancelActiveDialog() override
    {
        QObject::disconnect(activeFinished_);
        activeDone_ = nullptr;
        if (FileDialog* dialog = activeDialog_.data()) {
            activeDialog_.clear();
            dialog->end();
        }
    }

private:
    void openDialog(bool isSave, const QString& moduleName, const QString& instanceId, const QString& title,
        const QString& suggestedName, const std::vector<FileFilter>& filters, FileDialogDoneFn onDone)
    {
        cancelActiveDialog();

        auto* dialog = new FileDialog(hostTable_, presses_ != nullptr, parentWindow_.data());
        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
        if (parentWindow_ != nullptr) {
            dialog->setWindowModality(Qt::WindowModal);
        }
        dialog->setWindowTitle(formatFormAFileDialogTitle(moduleName, instanceId, isSave, title));
        if (isSave) {
            dialog->setFileMode(QFileDialog::AnyFile);
            dialog->setAcceptMode(QFileDialog::AcceptSave);
            dialog->selectFile(suggestedName);
        } else {
            dialog->setFileMode(QFileDialog::ExistingFile);
            dialog->setAcceptMode(QFileDialog::AcceptOpen);
            dialog->setOption(QFileDialog::ReadOnly);  // no "Delete", "Rename" and "New Folder"
        }
        const QString nameFilter = buildQtNameFilter(filters);
        if (!nameFilter.isEmpty()) dialog->setNameFilter(nameFilter);
        if (const auto* buttons = dialog->buttons()) {
            // "Save" is the default button, with a name that the app suggested: no press counts in the first moment.
            buttons->button(QDialogButtonBox::Cancel)->setProperty(kCancelProperty, true);
        }
#if defined(__APPLE__)
        if (dialog->buttons() == nullptr) {
            // The system's dialog is a sheet there, and a sheet shows no title: so its button says for whom it is.
            // In quotation marks, since a module may be called "later".
            const QString label = isSave ? QFileDialog::tr("Save for “%1”") : QFileDialog::tr("Open for “%1”");
            dialog->setLabelText(QFileDialog::Accept, label.arg(moduleName));
        }
#endif
        trust(hostTable_, dialog);

        activeDialog_ = dialog;
        activeDone_ = std::move(onDone);

        // `cancelActiveDialog()` disconnects it, and then ends the dialog itself.
        activeFinished_ = QObject::connect(dialog, &QFileDialog::finished, dialog, [this, dialog](int result) {
            QObject::disconnect(activeFinished_);  // Qt may still be inside the dialog, and finish it once more
            FileDialogDoneFn cb = std::move(activeDone_);
            activeDone_ = nullptr;
            activeDialog_.clear();

            FileDialogResult res;
            if (result != QDialog::Accepted || dialog->selectedFiles().isEmpty()) {
                res.cancelled = true;
            } else {
                res.selectedPath = dialog->selectedFiles().first();
            }
            if (cb) cb(res);
        });

        // [PRESENTATION-PROFILE.md §6 l.203-204] Never `exec()` — open without a nested event loop.
        if (presses_) {
            presses_->whenOver([this, moduleName] {
                if (!activeDialog_) return;
                const bool theSystems = activeDialog_->buttons() == nullptr;
                activeDialog_->open();
                // Where the system declines, Qt has drawn one now, without a first moment.
                if (theSystems && activeDialog_ && activeDialog_->buttons() != nullptr) {
                    qCWarning(lcFiles).noquote().nospace()
                        << "The system did not draw the file dialog that " << moduleName
                        << " asked for. The request ends as cancelled.";
                    activeDialog_->reject();
                }
            });
        } else {
            dialog->open();
        }
    }

    const lcn_trusted_qt_host_v1_t* hostTable_ = nullptr;
    QPointer<QWidget> parentWindow_;
    const std::unique_ptr<Presses> presses_;  // none where Qt draws the dialogs
    QPointer<FileDialog> activeDialog_;
    QMetaObject::Connection activeFinished_;
    FileDialogDoneFn activeDone_;
};

struct SaveRecord {
    bool pending = true;
    std::uint64_t dev = 0;
    std::uint64_t ino = 0;
    std::string tempAbsPath;
};

std::vector<SaveRecord> loadSaveRecordsFromDisk(const std::string& path)
{
    std::vector<SaveRecord> out;
    if (path.empty()) return out;
    std::string content;
#if defined(_WIN32)
    const std::wstring pathW = toWinPathW(path);
    if (pathW.empty()) return out;
    HANDLE h = ::CreateFileW(pathW.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    if (::GetFileType(h) != FILE_TYPE_DISK) {
        ::CloseHandle(h);
        return out;
    }
    FILE_BASIC_INFO binfo{};
    LARGE_INTEGER fsize{};
    if (!::GetFileInformationByHandleEx(h, FileBasicInfo, &binfo, sizeof(binfo))
        || (binfo.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))
            != 0
        || !::GetFileSizeEx(h, &fsize) || fsize.QuadPart < 0 || fsize.QuadPart > 1024LL * 1024LL) {
        ::CloseHandle(h);
        return out;
    }
    content.resize(static_cast<std::size_t>(fsize.QuadPart), '\0');
    std::size_t got = 0;
    while (got < content.size()) {
        DWORD n = 0;
        if (!::ReadFile(h, content.data() + got, static_cast<DWORD>(content.size() - got), &n, nullptr) || n == 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    ::CloseHandle(h);
    content.resize(got);
#else
    ScopedFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!fd.valid()) return out;
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > static_cast<off_t>(1024) * 1024) return out;

    content.resize(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t got = 0;
    while (got < content.size()) {
        const ssize_t n = ::read(fd.get(), content.data() + got, content.size() - got);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    content.resize(got);
#endif

    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        std::istringstream ls(line);
        std::string tag;
        if (!(ls >> tag)) continue;
        if (tag == "pending") {
            std::string hexPath;
            if (!(ls >> hexPath)) continue;
            SaveRecord r;
            r.pending = true;
            if (hexDecode(hexPath, r.tempAbsPath) && !r.tempAbsPath.empty()) out.push_back(std::move(r));
        } else if (tag == "active") {
            std::uint64_t dev = 0;
            std::uint64_t ino = 0;
            std::string hexPath;
            if (!(ls >> dev >> ino >> hexPath)) continue;
            SaveRecord r;
            r.pending = false;
            r.dev = dev;
            r.ino = ino;
            if (hexDecode(hexPath, r.tempAbsPath) && !r.tempAbsPath.empty()) out.push_back(std::move(r));
        }
    }
    return out;
}

bool persistSaveRecordsToDisk(const std::string& path, const std::vector<SaveRecord>& records)
{
    if (path.empty()) return true;
    std::string parentDir;
    std::string baseName;
    if (!splitParentAndBase(path, parentDir, baseName)) return false;

    std::string payload;
    for (const auto& r : records) {
        if (r.pending) {
            payload += "pending " + hexEncode(r.tempAbsPath) + "\n";
        } else {
            payload += "active " + std::to_string(r.dev) + " " + std::to_string(r.ino) + " " + hexEncode(r.tempAbsPath)
                + "\n";
        }
    }

    const std::string tmpBase = "." + baseName + ".tmp-" + randomHex(6);
#if defined(_WIN32)
    const std::string sep = (!parentDir.empty() && (parentDir.back() == '/' || parentDir.back() == '\\')) ? "" : "\\";
    const std::wstring tmpW = toWinPathW(parentDir + sep + tmpBase);
    const std::wstring dstW = toWinPathW(path);
    if (tmpW.empty() || dstW.empty()) return false;
    WinSelfOnlySecurity sec;
    HANDLE h = ::CreateFileW(tmpW.c_str(), GENERIC_WRITE, 0, sec.get(), CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::size_t written = 0;
    while (written < payload.size()) {
        DWORD n = 0;
        const DWORD chunk = static_cast<DWORD>(payload.size() - written);
        if (!::WriteFile(h, payload.data() + written, chunk, &n, nullptr) || n == 0) {
            ::CloseHandle(h);
            ::DeleteFileW(tmpW.c_str());
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    if (!::FlushFileBuffers(h)) {
        ::CloseHandle(h);
        ::DeleteFileW(tmpW.c_str());
        return false;
    }
    ::CloseHandle(h);
    if (!::MoveFileExW(tmpW.c_str(), dstW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(tmpW.c_str());
        return false;
    }
    return true;
#else
    ScopedFd dirFd(::open(parentDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dirFd.valid()) return false;

    ScopedFd tmpFd(::openat(dirFd.get(), tmpBase.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    if (!tmpFd.valid()) return false;
    if (!payload.empty() && !writeAllFd(tmpFd.get(), payload.data(), payload.size())) {
        tmpFd.reset();
        ::unlinkat(dirFd.get(), tmpBase.c_str(), 0);
        return false;
    }
    if (syncFileFd(tmpFd.get()) != 0) {
        tmpFd.reset();
        ::unlinkat(dirFd.get(), tmpBase.c_str(), 0);
        return false;
    }
    tmpFd.reset();
    if (::renameat(dirFd.get(), tmpBase.c_str(), dirFd.get(), baseName.c_str()) != 0) {
        ::unlinkat(dirFd.get(), tmpBase.c_str(), 0);
        return false;
    }
    (void)syncFileFd(dirFd.get());
    return true;
#endif
}

ChannelMessage makeErrorMsg(
    ChannelMsgKind kind, std::uint64_t seq, std::uint64_t id, const std::string& code, const std::string& message)
{
    ChannelMessage m;
    m.kind = kind;
    m.seq = seq;
    m.id = id;
    m.code = code;
    m.message = message;
    return m;
}

}  // namespace

struct FormAFileService::Impl {
    struct ActiveSave {
        QString viewKey;
        std::uint64_t viewGen = 0;
        std::uint64_t id = 0;
        std::string tempAbsPath;
        std::string tempBaseName;
        std::string chosenBaseName;
        std::string chosenAbsPath;
        std::uint64_t expectedDev = 0;
        std::uint64_t expectedIno = 0;
        std::uint64_t maxBytes = 0;
        int idleTimeoutMs = 30000;

        ScopedFd dirFd;
        ScopedFd tempFd;
        ScopedFd pipeRd;
#if defined(_WIN32)
        HANDLE wakeEv = nullptr;
        ~ActiveSave()
        {
            if (wakeEv != nullptr) ::CloseHandle(wakeEv);
        }
#else
        ScopedFd wakeRd;
#if defined(__APPLE__)
        ScopedFd wakeWr;
#endif
#endif

        std::mutex mu;
        bool aborted = false;
        bool doneReceived = false;
        std::uint64_t doneSeq = 0;
        std::uint64_t expectedBytes = 0;
        FormAFileReplyFn commitReplyFn;

        std::thread worker;

        void wake()
        {
#if defined(_WIN32)
            if (wakeEv != nullptr) (void)::SetEvent(wakeEv);
#elif defined(__APPLE__)
            if (wakeWr.valid()) {
                const std::uint8_t one = 1;
                const ssize_t ignored = ::write(wakeWr.get(), &one, sizeof(one));
                (void)ignored;
            }
#else
            if (wakeRd.valid()) {
                const std::uint64_t one = 1;
                const ssize_t ignored = ::write(wakeRd.get(), &one, sizeof(one));
                (void)ignored;
            }
#endif
        }
    };

    struct ViewState {
        std::uint64_t generation = 1;
        std::size_t inFlightPickOpens = 0;
        std::set<std::uint64_t> openPickIds;
        std::map<std::uint64_t, std::shared_ptr<ActiveSave>> activeSaves;
    };

    struct ActiveDialog {
        QString viewKey;
        std::uint64_t viewGen = 0;
        std::uint64_t dialogToken = 0;
        std::uint64_t reqSeq = 0;
        bool isSave = false;
        FormAFileReplyFn replyFn;
    };

    FormAFileService* owner = nullptr;
    FormAFileServiceOptions options;
    std::string deploymentToken;
    std::string recordsPathUtf8;
    std::unique_ptr<IFormAFileDialogProvider> dialogProvider;

    struct PickWorker {
        std::atomic<bool> done{false};
        std::thread thread;
    };

    QString activeViewKey;
    bool dialogBusy = false;
    std::optional<ActiveDialog> activeDialog;
    std::uint64_t nextDialogToken = 1;
    std::uint64_t nextHandleId = 1;
    std::map<QString, ViewState> views;
    std::vector<SaveRecord> liveRecords;
    std::vector<std::unique_ptr<PickWorker>> pickWorkers;

    void cancelActiveDialog(bool sendReply, const char* errCode, const char* errMsg)
    {
        if (!activeDialog.has_value()) return;
        ActiveDialog ad = std::move(*activeDialog);
        activeDialog.reset();
        setDialogBusy(false);
        if (dialogProvider) dialogProvider->cancelActiveDialog();
        if (sendReply && ad.replyFn) {
            const ChannelMsgKind kind = ad.isSave ? ChannelMsgKind::SaveErr : ChannelMsgKind::PickErr;
            ad.replyFn(makeErrorMsg(kind, ad.reqSeq, 0, errCode, errMsg), ScopedFd{});
        }
    }

    std::size_t totalActiveSaves() const
    {
        std::size_t total = 0;
        for (const auto& [_, vs] : views) total += vs.activeSaves.size();
        return total;
    }

    void addPendingRecord(const std::string& tempAbsPath)
    {
        SaveRecord rec;
        rec.pending = true;
        rec.tempAbsPath = tempAbsPath;
        liveRecords.push_back(std::move(rec));
        (void)persistSaveRecordsToDisk(recordsPathUtf8, liveRecords);
    }

    void promoteRecordToActive(const std::string& tempAbsPath, std::uint64_t dev, std::uint64_t ino)
    {
        for (auto& rec : liveRecords) {
            if (rec.tempAbsPath == tempAbsPath) {
                rec.pending = false;
                rec.dev = dev;
                rec.ino = ino;
                (void)persistSaveRecordsToDisk(recordsPathUtf8, liveRecords);
                return;
            }
        }
        SaveRecord rec;
        rec.pending = false;
        rec.dev = dev;
        rec.ino = ino;
        rec.tempAbsPath = tempAbsPath;
        liveRecords.push_back(std::move(rec));
        (void)persistSaveRecordsToDisk(recordsPathUtf8, liveRecords);
    }

    void removeRecord(const std::string& tempAbsPath)
    {
        liveRecords.erase(std::remove_if(liveRecords.begin(), liveRecords.end(),
                              [&](const SaveRecord& r) { return r.tempAbsPath == tempAbsPath; }),
            liveRecords.end());
        (void)persistSaveRecordsToDisk(recordsPathUtf8, liveRecords);
    }

    void setDialogBusy(bool busy)
    {
        if (dialogBusy == busy) return;
        dialogBusy = busy;
        emit owner->dialogBusyChanged(busy);
    }

    void reapFinishedPickWorkers()
    {
        for (auto it = pickWorkers.begin(); it != pickWorkers.end();) {
            if ((*it)->done.load(std::memory_order_acquire)) {
                if ((*it)->thread.joinable()) (*it)->thread.join();
                it = pickWorkers.erase(it);
            } else {
                ++it;
            }
        }
    }

    void runSaveWorker(const std::shared_ptr<ActiveSave>& save, QPointer<FormAFileService> weakOwner);
    void onSaveFinishedOnGui(const std::shared_ptr<ActiveSave>& save, bool committed, bool sendReply,
        std::uint64_t replySeq, const std::string& errCode, const std::string& errMsg);
};

void FormAFileService::Impl::runSaveWorker(
    const std::shared_ptr<ActiveSave>& save, QPointer<FormAFileService> weakOwner)
{
    auto unlinkMatchedTemp = [&]() {
        save->pipeRd.reset();
        save->tempFd.reset();
#if defined(_WIN32)
        const std::wstring tmpW = toWinPathW(save->tempAbsPath);
        if (!tmpW.empty()) {
            HANDLE h = ::CreateFileW(tmpW.c_str(), FILE_READ_ATTRIBUTES | DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                std::uint64_t dev = 0;
                std::uint64_t ino = 0;
                std::uint64_t sz = 0;
                std::uint32_t nlink = 0;
                DWORD attrs = 0;
                const bool ok = winFileIdentity(h, dev, ino, sz, nlink, attrs)
                    && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0
                    && nlink == 1u && dev == save->expectedDev && ino == save->expectedIno;
                ::CloseHandle(h);
                if (ok) (void)::DeleteFileW(tmpW.c_str());
            }
        }
#else
        if (!save->dirFd.valid()) return;
        struct stat lst{};
        if (::fstatat(save->dirFd.get(), save->tempBaseName.c_str(), &lst, AT_SYMLINK_NOFOLLOW) == 0
            && S_ISREG(lst.st_mode) && lst.st_nlink == 1 && static_cast<std::uint64_t>(lst.st_dev) == save->expectedDev
            && static_cast<std::uint64_t>(lst.st_ino) == save->expectedIno) {
            (void)::unlinkat(save->dirFd.get(), save->tempBaseName.c_str(), 0);
        }
        save->dirFd.reset();
#endif
    };

    auto finish = [&](bool committed, bool sendReply, std::uint64_t replySeq, const std::string& errCode,
                      const std::string& errMsg) {
        if (!committed) unlinkMatchedTemp();
        QMetaObject::invokeMethod(
            weakOwner.data(),
            [this, weakOwner, save, committed, sendReply, replySeq, errCode, errMsg]() {
                if (!weakOwner) return;
                onSaveFinishedOnGui(save, committed, sendReply, replySeq, errCode, errMsg);
            },
            Qt::QueuedConnection);
    };

    std::vector<std::uint8_t> buf(kPipeReadChunkBytes);
    std::uint64_t bytesRead = 0;
    bool pipeEof = false;
    auto lastProgress = std::chrono::steady_clock::now();

    for (;;) {
        bool aborted = false;
        bool doneReceived = false;
        std::uint64_t doneSeq = 0;
        std::uint64_t expectedBytes = 0;
        {
            std::lock_guard<std::mutex> lk(save->mu);
            aborted = save->aborted;
            doneReceived = save->doneReceived;
            doneSeq = save->doneSeq;
            expectedBytes = save->expectedBytes;
        }

        if (aborted) {
            finish(false, false, 0, "", "");
            return;
        }

        if (doneReceived) {
            if (expectedBytes > save->maxBytes) {
                finish(false, true, doneSeq, "too-large", "expected save size exceeds maximum limit");
                return;
            }
            if (bytesRead > expectedBytes) {
                finish(false, true, doneSeq, "size-mismatch", "received more bytes than declared in save_done");
                return;
            }
            if (bytesRead == expectedBytes) {
                // [Q3-C5, PRESENTATION-PROFILE.md §8.3 l.453-454] Perform ONE non-blocking check
                // for extra trailing bytes already queued in the pipe; if EOF or none queued,
                // close pipeRd immediately (even if view still holds a dup of pipeWr) and commit.
#if defined(_WIN32)
                if (!pipeEof && save->pipeRd.valid()) {
                    const intptr_t rawP = ::_get_osfhandle(save->pipeRd.get());
                    if (rawP != -1) {
                        DWORD avail = 0;
                        if (::PeekNamedPipe(reinterpret_cast<HANDLE>(rawP), nullptr, 0, nullptr, &avail, nullptr)) {
                            if (avail > 0) {
                                finish(false, true, doneSeq, "size-mismatch",
                                    "extra bytes present after declared save_done size");
                                return;
                            }
                        } else if (::GetLastError() != ERROR_BROKEN_PIPE) {
                            finish(false, true, doneSeq, "io-error", "pipe read error during save commit");
                            return;
                        }
                    }
                }
                save->pipeRd.reset();

                const std::wstring tmpW = toWinPathW(save->tempAbsPath);
                const std::wstring dstW = toWinPathW(save->chosenAbsPath);
                const intptr_t rawTmp = save->tempFd.valid() ? ::_get_osfhandle(save->tempFd.get()) : -1;
                if (rawTmp == -1 || tmpW.empty() || dstW.empty()) {
                    finish(false, true, doneSeq, "io-error", "save temporary file identity check failed");
                    return;
                }
                std::uint64_t fDev = 0;
                std::uint64_t fIno = 0;
                std::uint64_t fSz = 0;
                std::uint32_t fNlink = 0;
                DWORD fAttrs = 0;
                if (!winFileIdentity(reinterpret_cast<HANDLE>(rawTmp), fDev, fIno, fSz, fNlink, fAttrs)
                    || fDev != save->expectedDev || fIno != save->expectedIno || fNlink != 1u
                    || (fAttrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))
                        != 0) {
                    finish(false, true, doneSeq, "io-error", "save temporary file identity check failed");
                    return;
                }
                {
                    HANDLE probe = ::CreateFileW(tmpW.c_str(), FILE_READ_ATTRIBUTES,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                    if (probe == INVALID_HANDLE_VALUE) {
                        finish(false, true, doneSeq, "io-error", "save temporary file identity check failed");
                        return;
                    }
                    std::uint64_t pDev = 0;
                    std::uint64_t pIno = 0;
                    std::uint64_t pSz = 0;
                    std::uint32_t pNlink = 0;
                    DWORD pAttrs = 0;
                    const bool match = winFileIdentity(probe, pDev, pIno, pSz, pNlink, pAttrs) && pDev == fDev
                        && pIno == fIno && pNlink == 1u
                        && (pAttrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))
                            == 0;
                    ::CloseHandle(probe);
                    if (!match) {
                        finish(false, true, doneSeq, "io-error", "save temporary file identity check failed");
                        return;
                    }
                }
                if (syncFileFd(save->tempFd.get()) != 0) {
                    finish(false, true, doneSeq, "io-error", "fsync on temporary save file failed");
                    return;
                }
                // Windows requires closing the open handle before atomic MoveFileExW replace.
                save->tempFd.reset();
                if (!::MoveFileExW(tmpW.c_str(), dstW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    finish(false, true, doneSeq, "io-error", "atomic rename of saved file failed");
                    return;
                }
                finish(true, true, doneSeq, "", "");
                return;
#else
                if (!pipeEof && save->pipeRd.valid()) {
                    char extra = 0;
                    ssize_t r = -1;
                    do {
                        r = ::read(save->pipeRd.get(), &extra, 1);
                    } while (r < 0 && errno == EINTR);
                    if (r > 0) {
                        finish(
                            false, true, doneSeq, "size-mismatch", "extra bytes present after declared save_done size");
                        return;
                    }
                    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                        finish(false, true, doneSeq, "io-error", "pipe read error during save commit");
                        return;
                    }
                }
                // Close pipe read end immediately before commit.
                save->pipeRd.reset();

                // Verify temp file identity via fstat + fstatat(AT_SYMLINK_NOFOLLOW) [Q3-C5].
                struct stat fst{};
                struct stat lst{};
                if (!save->tempFd.valid() || !save->dirFd.valid() || ::fstat(save->tempFd.get(), &fst) != 0
                    || ::fstatat(save->dirFd.get(), save->tempBaseName.c_str(), &lst, AT_SYMLINK_NOFOLLOW) != 0
                    || static_cast<std::uint64_t>(fst.st_dev) != save->expectedDev
                    || static_cast<std::uint64_t>(fst.st_ino) != save->expectedIno || fst.st_dev != lst.st_dev
                    || fst.st_ino != lst.st_ino || !S_ISREG(lst.st_mode) || lst.st_nlink != 1) {
                    finish(false, true, doneSeq, "io-error", "save temporary file identity check failed");
                    return;
                }
                if (syncFileFd(save->tempFd.get()) != 0) {
                    finish(false, true, doneSeq, "io-error", "fsync on temporary save file failed");
                    return;
                }
                save->tempFd.reset();
                if (::renameat(
                        save->dirFd.get(), save->tempBaseName.c_str(), save->dirFd.get(), save->chosenBaseName.c_str())
                    != 0) {
                    finish(false, true, doneSeq, "io-error", "atomic rename of saved file failed");
                    return;
                }
                (void)syncFileFd(save->dirFd.get());
                save->dirFd.reset();
                finish(true, true, doneSeq, "", "");
                return;
#endif
            }
            // bytesRead < expectedBytes
            if (pipeEof) {
                finish(false, true, doneSeq, "size-mismatch", "pipe closed before declared save_done byte count");
                return;
            }
        }

        // Check idle timeout.
        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastProgress).count();
        if (elapsedMs >= save->idleTimeoutMs) {
            finish(false, doneReceived, doneSeq, "timeout", "save timed out waiting for data");
            return;
        }
        const int waitMs = static_cast<int>(std::max<std::int64_t>(1, save->idleTimeoutMs - elapsedMs));

#if defined(_WIN32)
        bool madeProgress = false;
        if (!pipeEof && save->pipeRd.valid()) {
            const intptr_t rawP = ::_get_osfhandle(save->pipeRd.get());
            if (rawP == -1) {
                finish(false, doneReceived, doneSeq, "io-error", "invalid pipe handle during save");
                return;
            }
            HANDLE hPipe = reinterpret_cast<HANDLE>(rawP);
            for (;;) {
                DWORD avail = 0;
                if (!::PeekNamedPipe(hPipe, nullptr, 0, nullptr, &avail, nullptr)) {
                    const DWORD pe = ::GetLastError();
                    if (pe == ERROR_BROKEN_PIPE) {
                        pipeEof = true;
                        madeProgress = true;
                        break;
                    }
                    finish(false, doneReceived, doneSeq, "io-error", "pipe peek error during save");
                    return;
                }
                if (avail == 0) break;
                std::size_t toRead = std::min<std::size_t>(buf.size(), static_cast<std::size_t>(avail));
                if (doneReceived && bytesRead < expectedBytes) {
                    const std::uint64_t rem = expectedBytes - bytesRead;
                    if (rem < static_cast<std::uint64_t>(toRead)) toRead = static_cast<std::size_t>(rem) + 1u;
                }
                DWORD got = 0;
                if (!::ReadFile(hPipe, buf.data(), static_cast<DWORD>(toRead), &got, nullptr)) {
                    const DWORD re = ::GetLastError();
                    if (re == ERROR_BROKEN_PIPE) {
                        pipeEof = true;
                        madeProgress = true;
                        break;
                    }
                    finish(false, doneReceived, doneSeq, "io-error", "pipe read error during save");
                    return;
                }
                if (got == 0) {
                    pipeEof = true;
                    madeProgress = true;
                    break;
                }
                const auto chunk = static_cast<std::uint64_t>(got);
                if (chunk > save->maxBytes - bytesRead) {
                    finish(false, doneReceived, doneSeq, "too-large", "save stream exceeded maximum size limit");
                    return;
                }
                if (!writeAllFd(save->tempFd.get(), buf.data(), static_cast<std::size_t>(got))) {
                    finish(false, doneReceived, doneSeq, "io-error", "write to temporary save file failed");
                    return;
                }
                bytesRead += chunk;
                lastProgress = std::chrono::steady_clock::now();
                madeProgress = true;
                if (doneReceived && bytesRead >= expectedBytes) break;
            }
        }
        if (!madeProgress) {
            const DWORD sliceMs = static_cast<DWORD>(std::min<int>(waitMs, 5));
            if (save->wakeEv != nullptr) {
                (void)::WaitForSingleObject(save->wakeEv, sliceMs);
            } else {
                ::Sleep(sliceMs);
            }
        }
#else
        struct pollfd pfds[2];
        pfds[0].fd = (!pipeEof && save->pipeRd.valid()) ? save->pipeRd.get() : -1;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = save->wakeRd.get();
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        const int rc = ::poll(pfds, 2, waitMs);
        if (rc < 0) {
            if (errno == EINTR) continue;
            finish(false, doneReceived, doneSeq, "io-error", "poll error during save");
            return;
        }

        if (pfds[1].revents & POLLIN) {
            std::uint64_t drain = 0;
            while (::read(save->wakeRd.get(), &drain, sizeof(drain)) > 0) {}
        }

        if (pfds[0].fd >= 0 && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                std::size_t toRead = buf.size();
                if (doneReceived && bytesRead < expectedBytes) {
                    const std::uint64_t rem = expectedBytes - bytesRead;
                    // Read at most rem + 1 bytes so we catch a 1-byte overshoot cleanly.
                    if (rem < static_cast<std::uint64_t>(toRead)) toRead = static_cast<std::size_t>(rem) + 1u;
                }
                const ssize_t n = ::read(save->pipeRd.get(), buf.data(), toRead);
                if (n > 0) {
                    const auto chunk = static_cast<std::uint64_t>(n);
                    if (chunk > save->maxBytes - bytesRead) {
                        finish(false, doneReceived, doneSeq, "too-large", "save stream exceeded maximum size limit");
                        return;
                    }
                    if (!writeAllFd(save->tempFd.get(), buf.data(), static_cast<std::size_t>(n))) {
                        finish(false, doneReceived, doneSeq, "io-error", "write to temporary save file failed");
                        return;
                    }
                    bytesRead += chunk;
                    lastProgress = std::chrono::steady_clock::now();
                    if (doneReceived && bytesRead >= expectedBytes) break;
                    continue;
                }
                if (n == 0) {
                    pipeEof = true;
                    break;
                }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                finish(false, doneReceived, doneSeq, "io-error", "pipe read error during save");
                return;
            }
        }
#endif
    }
}

void FormAFileService::Impl::onSaveFinishedOnGui(const std::shared_ptr<ActiveSave>& save, bool committed,
    bool sendReply, std::uint64_t replySeq, const std::string& errCode, const std::string& errMsg)
{
    if (!save) return;
    if (save->worker.joinable()) save->worker.join();
    removeRecord(save->tempAbsPath);

    FormAFileReplyFn replyFn;
    {
        std::lock_guard<std::mutex> lk(save->mu);
        replyFn = std::move(save->commitReplyFn);
    }

    auto vit = views.find(save->viewKey);
    const bool viewStillCurrent = (vit != views.end() && vit->second.generation == save->viewGen);
    if (vit != views.end()) {
        auto sit = vit->second.activeSaves.find(save->id);
        if (sit != vit->second.activeSaves.end() && sit->second == save) {
            vit->second.activeSaves.erase(sit);
        }
    }

    if (sendReply && viewStillCurrent && replyFn) {
        if (committed) {
            ChannelMessage ok;
            ok.kind = ChannelMsgKind::SaveCommitOk;
            ok.seq = replySeq;
            ok.id = save->id;
            replyFn(ok, ScopedFd{});
        } else {
            replyFn(makeErrorMsg(ChannelMsgKind::SaveCommitErr, replySeq, save->id,
                        errCode.empty() ? "io-error" : errCode, errMsg.empty() ? "save failed" : errMsg),
                ScopedFd{});
        }
    }
}

QString formatFormAFileDialogTitle(
    const QString& moduleName, const QString& instanceId, bool isSave, const QString& appTitle)
{
    const QString action = isSave ? QStringLiteral("Save file") : QStringLiteral("Open file");
    const QString authId = instanceId.isEmpty() ? moduleName : QStringLiteral("%1 (%2)").arg(moduleName, instanceId);
    const QString trimmed = appTitle.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("[%1] %2").arg(authId, action);
    }
    return QStringLiteral("[%1] %2 — App request: \"%3\"").arg(authId, action, trimmed);
}

FormAFileService::FormAFileService(
    FormAFileServiceOptions options, std::unique_ptr<IFormAFileDialogProvider> dialogProvider, QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>())
{
    d_->owner = this;
    d_->options = std::move(options);
    d_->deploymentToken = d_->options.deploymentToken.toUtf8().toStdString();
    if (!isSafeToken(d_->deploymentToken)) d_->deploymentToken = "form-a";
    d_->recordsPathUtf8 = d_->options.saveRecordsPath.toUtf8().toStdString();
    if (d_->options.maxSaveBytes == 0 || d_->options.maxSaveBytes > lcn::qt_host::kFormAMaxSaveBytes) {
        d_->options.maxSaveBytes = lcn::qt_host::kFormAMaxSaveBytes;
    }
    if (d_->options.saveIdleTimeoutMs <= 0) d_->options.saveIdleTimeoutMs = 30000;
    if (dialogProvider) {
        d_->dialogProvider = std::move(dialogProvider);
    } else {
        d_->dialogProvider = std::make_unique<QtFormAFileDialogProvider>(d_->options);
    }
}

FormAFileService::~FormAFileService()
{
    // Cancel any open async file dialog first so its QFileDialog cannot fire after teardown.
    d_->cancelActiveDialog(false, "", "");

    // Abort & join every active save worker cleanly.
    std::vector<std::shared_ptr<Impl::ActiveSave>> savesToJoin;
    for (auto& [viewKey, vs] : d_->views) {
        (void)viewKey;
        for (auto& [saveId, save] : vs.activeSaves) {
            (void)saveId;
            {
                std::lock_guard<std::mutex> lk(save->mu);
                save->aborted = true;
            }
            save->wake();
            savesToJoin.push_back(save);
        }
        vs.activeSaves.clear();
    }
    for (auto& save : savesToJoin) {
        if (save->worker.joinable()) save->worker.join();
        d_->removeRecord(save->tempAbsPath);
    }
    for (auto& pw : d_->pickWorkers) {
        if (pw && pw->thread.joinable()) pw->thread.join();
    }
    d_->pickWorkers.clear();
}

int FormAFileService::cleanupAtStart()
{
    if (d_->recordsPathUtf8.empty()) return 0;
    const std::vector<SaveRecord> diskRecords = loadSaveRecordsFromDisk(d_->recordsPathUtf8);
    int unlinked = 0;
#if !defined(_WIN32)
    const uid_t myUid = ::geteuid();
#endif

    for (const auto& rec : diskRecords) {
        std::string parentDir;
        std::string baseName;
        if (!splitParentAndBase(rec.tempAbsPath, parentDir, baseName)) continue;
        if (!isValidSaveTempBaseName(baseName, d_->deploymentToken)) continue;

#if defined(_WIN32)
        const std::wstring pathW = toWinPathW(rec.tempAbsPath);
        if (pathW.empty()) continue;
        HANDLE h = ::CreateFileW(pathW.c_str(), FILE_READ_ATTRIBUTES | DELETE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::uint64_t dev = 0;
        std::uint64_t ino = 0;
        std::uint64_t sz = 0;
        std::uint32_t nlink = 0;
        DWORD attrs = 0;
        bool matched = false;
        if (::GetFileType(h) == FILE_TYPE_DISK && winFileIdentity(h, dev, ino, sz, nlink, attrs)
            && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0
            && nlink == 1u) {
            if (rec.pending) {
                matched = (sz == 0u);
            } else {
                matched = (dev == rec.dev && ino == rec.ino);
            }
        }
        ::CloseHandle(h);
        if (matched && ::DeleteFileW(pathW.c_str())) {
            ++unlinked;
        }
#else
        struct stat st{};
        if (::lstat(rec.tempAbsPath.c_str(), &st) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        if (st.st_nlink != 1) continue;
        if (st.st_uid != myUid) continue;

        bool matched = false;
        if (rec.pending) {
            matched = (st.st_size == 0);
        } else {
            matched = (static_cast<std::uint64_t>(st.st_dev) == rec.dev
                && static_cast<std::uint64_t>(st.st_ino) == rec.ino);
        }
        if (matched && ::unlink(rec.tempAbsPath.c_str()) == 0) {
            ++unlinked;
        }
#endif
    }

    d_->liveRecords.clear();
    (void)persistSaveRecordsToDisk(d_->recordsPathUtf8, d_->liveRecords);
    return unlinked;
}

void FormAFileService::setActiveView(const QString& viewKey)
{
    d_->activeViewKey = viewKey;
    if (d_->activeDialog.has_value() && d_->activeDialog->viewKey != viewKey) {
        d_->cancelActiveDialog(true, "cancelled", "view deactivated while file dialog was open");
    }
}

QString FormAFileService::activeView() const { return d_->activeViewKey; }

void FormAFileService::handlePickReq(const QString& viewKey, const QString& moduleName, const QString& instanceId,
    const ChannelMessage& req, FormAFileReplyFn replyFn)
{
    if (!replyFn) return;
    if (viewKey != d_->activeViewKey) {
        replyFn(makeErrorMsg(ChannelMsgKind::PickErr, req.seq, 0, "not-active", "view is not active"), ScopedFd{});
        return;
    }
    if (d_->dialogBusy) {
        replyFn(makeErrorMsg(ChannelMsgKind::PickErr, req.seq, 0, "busy", "another file dialog is already open"),
            ScopedFd{});
        return;
    }
    auto& vs = d_->views[viewKey];
    // [PRESENTATION-PROFILE.md §8.1 l.416; Q3-R2] One pick or save at a time per view.
    if (vs.inFlightPickOpens > 0u || !vs.activeSaves.empty()) {
        replyFn(makeErrorMsg(
                    ChannelMsgKind::PickErr, req.seq, 0, "busy", "another file operation is in progress for this view"),
            ScopedFd{});
        return;
    }
    if (vs.openPickIds.size() >= lcn::qt_host::kFormAMaxOpenPickFds) {
        replyFn(makeErrorMsg(ChannelMsgKind::PickErr, req.seq, 0, "limit-reached", "maximum open picked files reached"),
            ScopedFd{});
        return;
    }
    if (!lcn::qt_host::validateOneLineText(req.title, lcn::qt_host::kFormAMaxTitleBytes)
        || !lcn::qt_host::validateFileFilters(req.filters)) {
        replyFn(
            makeErrorMsg(ChannelMsgKind::PickErr, req.seq, 0, "invalid-params", "invalid pick parameters"), ScopedFd{});
        return;
    }

    const std::uint64_t expectedGen = vs.generation;
    const std::uint64_t dialogTok = d_->nextDialogToken++;
    const std::uint64_t seq = req.seq;
    Impl::ActiveDialog ad;
    ad.viewKey = viewKey;
    ad.viewGen = expectedGen;
    ad.dialogToken = dialogTok;
    ad.reqSeq = seq;
    ad.isSave = false;
    ad.replyFn = std::move(replyFn);
    d_->activeDialog = std::move(ad);
    d_->setDialogBusy(true);

    QPointer<FormAFileService> weakOwner(this);
    d_->dialogProvider->startPickDialog(moduleName, instanceId, QString::fromStdString(req.title), req.filters,
        [this, weakOwner, dialogTok, viewKey, expectedGen, seq](const FileDialogResult& chosen) {
            if (!weakOwner) return;
            if (!d_->activeDialog.has_value() || d_->activeDialog->dialogToken != dialogTok) return;
            FormAFileReplyFn cb = std::move(d_->activeDialog->replyFn);
            d_->activeDialog.reset();
            d_->setDialogBusy(false);

            auto vit = d_->views.find(viewKey);
            if (vit == d_->views.end() || vit->second.generation != expectedGen) return;

            if (!chosen.errorCode.isEmpty()) {
                const std::string code = chosen.errorCode.toStdString();
                const std::string safeCode = lcn::qt_host::isValidErrorCode(code) ? code : "unavailable";
                const std::string msg
                    = sanitizeErrorText(chosen.errorMessage, QStringLiteral("file picker unavailable")).toStdString();
                cb(makeErrorMsg(ChannelMsgKind::PickErr, seq, 0, safeCode, msg), ScopedFd{});
                return;
            }
            if (chosen.cancelled || chosen.selectedPath.isEmpty()) {
                cb(makeErrorMsg(ChannelMsgKind::PickErr, seq, 0, "cancelled", "user cancelled file picker"),
                    ScopedFd{});
                return;
            }
            if (vit->second.inFlightPickOpens > 0u || !vit->second.activeSaves.empty()) {
                cb(makeErrorMsg(
                       ChannelMsgKind::PickErr, seq, 0, "busy", "another file operation is in progress for this view"),
                    ScopedFd{});
                return;
            }

            // [PRESENTATION-PROFILE.md §8.2] Open off the GUI thread with O_RDONLY | O_NOFOLLOW | O_CLOEXEC
            // and verify S_ISREG.
            const std::string pathUtf8 = chosen.selectedPath.toUtf8().toStdString();
            ++vit->second.inFlightPickOpens;
            d_->reapFinishedPickWorkers();
            auto pw = std::make_unique<Impl::PickWorker>();
            Impl::PickWorker* pwRaw = pw.get();
            pw->thread = std::thread([this, pwRaw, weakOwner, viewKey, expectedGen, seq, pathUtf8,
                                         cb = std::move(cb)]() mutable {
                ScopedFd fd;
                bool ok = false;
                std::uint64_t fileSize = 0u;
                std::string errMsg;
                std::string baseName;
#if defined(_WIN32)
                const std::wstring pathW = toWinPathW(pathUtf8);
                HANDLE h = pathW.empty()
                    ? INVALID_HANDLE_VALUE
                    : ::CreateFileW(pathW.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                if (h == INVALID_HANDLE_VALUE) {
                    errMsg = "failed to open selected file";
                } else {
                    FILE_BASIC_INFO binfo{};
                    LARGE_INTEGER fsize{};
                    if (!::GetFileInformationByHandleEx(h, FileBasicInfo, &binfo, sizeof(binfo))) {
                        ::CloseHandle(h);
                        errMsg = "failed to inspect selected file";
                    } else if ((binfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                        ::CloseHandle(h);
                        errMsg = "refused symbolic link";
                    } else if (::GetFileType(h) != FILE_TYPE_DISK
                        || (binfo.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0
                        || !::GetFileSizeEx(h, &fsize) || fsize.QuadPart < 0) {
                        ::CloseHandle(h);
                        errMsg = "selected path is not a regular file";
                    } else {
                        std::string parentDir;
                        if (!splitParentAndBase(pathUtf8, parentDir, baseName)
                            || !lcn::qt_host::validateSuggestedFileName(baseName)) {
                            ::CloseHandle(h);
                            errMsg = "selected filename is not valid";
                        } else {
                            const int crtFd = ::_open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
                            if (crtFd < 0) {
                                ::CloseHandle(h);
                                errMsg = "failed to wrap selected file handle";
                            } else {
                                fd.reset(crtFd);
                                fileSize = static_cast<std::uint64_t>(fsize.QuadPart);
                                ok = true;
                            }
                        }
                    }
                }
#else
                    fd.reset(::open(pathUtf8.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
                    const int openErrno = errno;
                    struct stat st{};
                    if (!fd.valid()) {
                        errMsg = (openErrno == ELOOP) ? "refused symbolic link" : "failed to open selected file";
                    } else if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
                        fd.reset();
                        errMsg = "selected path is not a regular file";
                    } else {
                        std::string parentDir;
                        if (!splitParentAndBase(pathUtf8, parentDir, baseName)
                            || !lcn::qt_host::validateSuggestedFileName(baseName)) {
                            fd.reset();
                            errMsg = "selected filename is not valid";
                        } else {
                            fileSize = static_cast<std::uint64_t>(st.st_size);
                            ok = true;
                        }
                    }
#endif

                auto sharedFd = std::make_shared<ScopedFd>(std::move(fd));
                QMetaObject::invokeMethod(
                    weakOwner.data(),
                    [this, weakOwner, viewKey, expectedGen, seq, ok, errMsg, baseName, fileSize, sharedFd,
                        cb = std::move(cb)]() mutable {
                        if (!weakOwner) return;
                        auto it = d_->views.find(viewKey);
                        if (it == d_->views.end() || it->second.generation != expectedGen) return;
                        if (it->second.inFlightPickOpens > 0u) --it->second.inFlightPickOpens;
                        if (!ok) {
                            cb(makeErrorMsg(ChannelMsgKind::PickErr, seq, 0, "io-error", errMsg), ScopedFd{});
                            return;
                        }
                        if (it->second.openPickIds.size() >= lcn::qt_host::kFormAMaxOpenPickFds) {
                            cb(makeErrorMsg(ChannelMsgKind::PickErr, seq, 0, "limit-reached",
                                   "maximum open picked files reached"),
                                ScopedFd{});
                            return;
                        }
                        const std::uint64_t id = d_->nextHandleId++;
                        it->second.openPickIds.insert(id);

                        ChannelMessage resp;
                        resp.kind = ChannelMsgKind::PickOk;
                        resp.seq = seq;
                        resp.id = id;
                        resp.name = baseName;
                        resp.size = fileSize;
                        cb(resp, std::move(*sharedFd));
                    },
                    Qt::QueuedConnection);
                pwRaw->done.store(true, std::memory_order_release);
            });
            d_->pickWorkers.push_back(std::move(pw));
        });
}

void FormAFileService::handlePickClose(const QString& viewKey, std::uint64_t pickId)
{
    auto it = d_->views.find(viewKey);
    if (it == d_->views.end()) return;
    // Only erases tracked IDs; forged or duplicate pick_close cannot underflow!
    it->second.openPickIds.erase(pickId);
}

void FormAFileService::handleSaveReq(const QString& viewKey, const QString& moduleName, const QString& instanceId,
    const ChannelMessage& req, FormAFileReplyFn replyFn)
{
    if (!replyFn) return;
    if (viewKey != d_->activeViewKey) {
        replyFn(makeErrorMsg(ChannelMsgKind::SaveErr, req.seq, 0, "not-active", "view is not active"), ScopedFd{});
        return;
    }
    if (d_->dialogBusy) {
        replyFn(makeErrorMsg(ChannelMsgKind::SaveErr, req.seq, 0, "busy", "another file dialog is already open"),
            ScopedFd{});
        return;
    }
    auto& vs = d_->views[viewKey];
    // [PRESENTATION-PROFILE.md §8.1 l.416; Q3-R2] One pick or save at a time per view.
    if (vs.inFlightPickOpens > 0u || !vs.activeSaves.empty()) {
        replyFn(makeErrorMsg(
                    ChannelMsgKind::SaveErr, req.seq, 0, "busy", "another file operation is in progress for this view"),
            ScopedFd{});
        return;
    }
    if (d_->totalActiveSaves() >= kMaxTotalConcurrentSaves) {
        replyFn(makeErrorMsg(ChannelMsgKind::SaveErr, req.seq, 0, "limit-reached", "maximum concurrent saves reached"),
            ScopedFd{});
        return;
    }
    if (!lcn::qt_host::validateOneLineText(req.title, lcn::qt_host::kFormAMaxTitleBytes)
        || !lcn::qt_host::validateSuggestedFileName(req.name) || !lcn::qt_host::validateFileFilters(req.filters)) {
        replyFn(
            makeErrorMsg(ChannelMsgKind::SaveErr, req.seq, 0, "invalid-params", "invalid save parameters"), ScopedFd{});
        return;
    }

    const std::uint64_t expectedGen = vs.generation;
    const std::uint64_t dialogTok = d_->nextDialogToken++;
    const std::uint64_t seq = req.seq;
    Impl::ActiveDialog ad;
    ad.viewKey = viewKey;
    ad.viewGen = expectedGen;
    ad.dialogToken = dialogTok;
    ad.reqSeq = seq;
    ad.isSave = true;
    ad.replyFn = std::move(replyFn);
    d_->activeDialog = std::move(ad);
    d_->setDialogBusy(true);

    QPointer<FormAFileService> weakOwner(this);
    d_->dialogProvider->startSaveDialog(moduleName, instanceId, QString::fromStdString(req.title),
        QString::fromStdString(req.name), req.filters,
        [this, weakOwner, dialogTok, viewKey, expectedGen, seq](const FileDialogResult& chosen) {
            if (!weakOwner) return;
            if (!d_->activeDialog.has_value() || d_->activeDialog->dialogToken != dialogTok) return;
            FormAFileReplyFn cb = std::move(d_->activeDialog->replyFn);
            d_->activeDialog.reset();
            d_->setDialogBusy(false);

            auto vit = d_->views.find(viewKey);
            if (vit == d_->views.end() || vit->second.generation != expectedGen) return;

            if (!chosen.errorCode.isEmpty()) {
                const std::string code = chosen.errorCode.toStdString();
                const std::string safeCode = lcn::qt_host::isValidErrorCode(code) ? code : "unavailable";
                const std::string msg
                    = sanitizeErrorText(chosen.errorMessage, QStringLiteral("save dialog unavailable")).toStdString();
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, safeCode, msg), ScopedFd{});
                return;
            }
            if (chosen.cancelled || chosen.selectedPath.isEmpty()) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "cancelled", "user cancelled save dialog"),
                    ScopedFd{});
                return;
            }
            if (vit->second.inFlightPickOpens > 0u || !vit->second.activeSaves.empty()) {
                cb(makeErrorMsg(
                       ChannelMsgKind::SaveErr, seq, 0, "busy", "another file operation is in progress for this view"),
                    ScopedFd{});
                return;
            }
            if (d_->totalActiveSaves() >= kMaxTotalConcurrentSaves) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "limit-reached", "maximum concurrent saves reached"),
                    ScopedFd{});
                return;
            }

            const std::string selectedUtf8 = chosen.selectedPath.toUtf8().toStdString();
            std::string parentDir;
            std::string chosenBaseName;
            if (!splitParentAndBase(selectedUtf8, parentDir, chosenBaseName)
                || !lcn::qt_host::validateSuggestedFileName(chosenBaseName)) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "invalid save destination path"),
                    ScopedFd{});
                return;
            }

            // [PRESENTATION-PROFILE.md §8.3 l.446-448; Q3-R2] `.<chosen_trunc>.<deployment>-save-<12hex>`.
            std::string chosenTrunc = truncateUtf8Boundary(chosenBaseName, kMaxSaveChosenPrefixBytes);
            if (chosenTrunc.empty() || !lcn::qt_host::validateSuggestedFileName(chosenTrunc)) {
                chosenTrunc = "file";
            }
            const std::string tempBaseName = "." + chosenTrunc + "." + d_->deploymentToken + "-save-" + randomHex(6);

#if defined(_WIN32)
            const std::wstring parentW = toWinPathW(parentDir);
            const DWORD parentAttrs = parentW.empty() ? INVALID_FILE_ATTRIBUTES : ::GetFileAttributesW(parentW.c_str());
            if (parentAttrs == INVALID_FILE_ATTRIBUTES || (parentAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "cannot open destination directory"),
                    ScopedFd{});
                return;
            }
            const std::string sep
                = (!parentDir.empty() && (parentDir.back() == '/' || parentDir.back() == '\\')) ? "" : "\\";
            const std::string tempAbsPath = parentDir + sep + tempBaseName;
            const std::string chosenAbsPath = parentDir + sep + chosenBaseName;
            const std::wstring dstW = toWinPathW(chosenAbsPath);
            const std::wstring tmpW = toWinPathW(tempAbsPath);
            if (!dstW.empty()) {
                const DWORD dstAttrs = ::GetFileAttributesW(dstW.c_str());
                if (dstAttrs != INVALID_FILE_ATTRIBUTES && (dstAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "save target is a directory"),
                        ScopedFd{});
                    return;
                }
            }

            d_->addPendingRecord(tempAbsPath);

            WinSelfOnlySecurity sec;
            HANDLE hTmp = tmpW.empty() ? INVALID_HANDLE_VALUE
                                       : ::CreateFileW(tmpW.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, sec.get(),
                                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (hTmp == INVALID_HANDLE_VALUE) {
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create temporary save file"),
                    ScopedFd{});
                return;
            }

            std::uint64_t tmpDev = 0;
            std::uint64_t tmpIno = 0;
            std::uint64_t tmpSz = 0;
            std::uint32_t tmpNlink = 0;
            DWORD tmpAttrs = 0;
            if (!winFileIdentity(hTmp, tmpDev, tmpIno, tmpSz, tmpNlink, tmpAttrs)
                || (tmpAttrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))
                    != 0) {
                ::CloseHandle(hTmp);
                ::DeleteFileW(tmpW.c_str());
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to stat temporary save file"),
                    ScopedFd{});
                return;
            }
            const int tmpCrtFd = ::_open_osfhandle(reinterpret_cast<intptr_t>(hTmp), _O_WRONLY | _O_BINARY);
            if (tmpCrtFd < 0) {
                ::CloseHandle(hTmp);
                ::DeleteFileW(tmpW.c_str());
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to wrap temporary save handle"),
                    ScopedFd{});
                return;
            }
            ScopedFd tempFd(tmpCrtFd);

            // [P6-C4] Record NTFS (dwVolumeSerialNumber, 64-bit FileIndex) BEFORE sending save_ok.
            d_->promoteRecordToActive(tempAbsPath, tmpDev, tmpIno);

            int pfd[2] = {-1, -1};
            if (!createPipeCloExec(pfd)) {
                tempFd.reset();
                ::DeleteFileW(tmpW.c_str());
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create save pipe"), ScopedFd{});
                return;
            }
            ScopedFd pipeRd(pfd[0]);
            ScopedFd pipeWr(pfd[1]);

            HANDLE wakeEv = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (wakeEv == nullptr) {
                pipeRd.reset();
                pipeWr.reset();
                tempFd.reset();
                ::DeleteFileW(tmpW.c_str());
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create worker wake event"),
                    ScopedFd{});
                return;
            }

            auto save = std::make_shared<Impl::ActiveSave>();
            save->viewKey = viewKey;
            save->viewGen = expectedGen;
            save->id = d_->nextHandleId++;
            save->tempAbsPath = tempAbsPath;
            save->tempBaseName = tempBaseName;
            save->chosenBaseName = chosenBaseName;
            save->chosenAbsPath = chosenAbsPath;
            save->expectedDev = tmpDev;
            save->expectedIno = tmpIno;
            save->maxBytes = d_->options.maxSaveBytes;
            save->idleTimeoutMs = d_->options.saveIdleTimeoutMs;
            save->tempFd = std::move(tempFd);
            save->pipeRd = std::move(pipeRd);
            save->wakeEv = wakeEv;
#else
            // [Q3-C5] Anchor save operation to parent `dirFd`.
            ScopedFd dirFd(::open(parentDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            if (!dirFd.valid()) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "cannot open destination directory"),
                    ScopedFd{});
                return;
            }

            struct stat existing{};
            if (::fstatat(dirFd.get(), chosenBaseName.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISDIR(existing.st_mode)) {
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "save target is a directory"), ScopedFd{});
                return;
            }

            const std::string tempAbsPath
                = (parentDir == "/") ? ("/" + tempBaseName) : (parentDir + "/" + tempBaseName);

            // [Q3-C5] Record pending temp file in SaveRecords BEFORE openat(O_CREAT | O_EXCL).
            d_->addPendingRecord(tempAbsPath);

            ScopedFd tempFd(::openat(dirFd.get(), tempBaseName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
            if (!tempFd.valid()) {
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create temporary save file"),
                    ScopedFd{});
                return;
            }

            struct stat fst{};
            if (::fstat(tempFd.get(), &fst) != 0 || !S_ISREG(fst.st_mode)) {
                tempFd.reset();
                ::unlinkat(dirFd.get(), tempBaseName.c_str(), 0);
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to stat temporary save file"),
                    ScopedFd{});
                return;
            }

            // [Q3-C5] Promote SaveRecords entry to active (dev, ino) BEFORE sending save_ok.
            d_->promoteRecordToActive(
                tempAbsPath, static_cast<std::uint64_t>(fst.st_dev), static_cast<std::uint64_t>(fst.st_ino));

            int pfd[2] = {-1, -1};
            if (!createPipeCloExec(pfd)) {
                tempFd.reset();
                ::unlinkat(dirFd.get(), tempBaseName.c_str(), 0);
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create save pipe"), ScopedFd{});
                return;
            }
            ScopedFd pipeRd(pfd[0]);
            ScopedFd pipeWr(pfd[1]);
            if (!lcn::qt_host::setNonBlockingCloExec(pipeRd.get())) {
                pipeRd.reset();
                pipeWr.reset();
                tempFd.reset();
                ::unlinkat(dirFd.get(), tempBaseName.c_str(), 0);
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to configure save pipe"),
                    ScopedFd{});
                return;
            }

#if defined(__APPLE__)
            int wpfd[2] = {-1, -1};
            if (!createPipeCloExec(wpfd) || !lcn::qt_host::setNonBlockingCloExec(wpfd[0])
                || !lcn::qt_host::setNonBlockingCloExec(wpfd[1])) {
                if (wpfd[0] >= 0) ::close(wpfd[0]);
                if (wpfd[1] >= 0) ::close(wpfd[1]);
                pipeRd.reset();
                pipeWr.reset();
                tempFd.reset();
                ::unlinkat(dirFd.get(), tempBaseName.c_str(), 0);
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create worker wake pipe"),
                    ScopedFd{});
                return;
            }
            ScopedFd wakeRd(wpfd[0]);
            ScopedFd wakeWr(wpfd[1]);
#else
            ScopedFd wakeRd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
            if (!wakeRd.valid()) {
                pipeRd.reset();
                pipeWr.reset();
                tempFd.reset();
                ::unlinkat(dirFd.get(), tempBaseName.c_str(), 0);
                d_->removeRecord(tempAbsPath);
                cb(makeErrorMsg(ChannelMsgKind::SaveErr, seq, 0, "io-error", "failed to create worker wake fd"),
                    ScopedFd{});
                return;
            }
#endif

            auto save = std::make_shared<Impl::ActiveSave>();
            save->viewKey = viewKey;
            save->viewGen = expectedGen;
            save->id = d_->nextHandleId++;
            save->tempAbsPath = tempAbsPath;
            save->tempBaseName = tempBaseName;
            save->chosenBaseName = chosenBaseName;
            save->expectedDev = static_cast<std::uint64_t>(fst.st_dev);
            save->expectedIno = static_cast<std::uint64_t>(fst.st_ino);
            save->maxBytes = d_->options.maxSaveBytes;
            save->idleTimeoutMs = d_->options.saveIdleTimeoutMs;
            save->dirFd = std::move(dirFd);
            save->tempFd = std::move(tempFd);
            save->pipeRd = std::move(pipeRd);
            save->wakeRd = std::move(wakeRd);
#if defined(__APPLE__)
            save->wakeWr = std::move(wakeWr);
#endif
#endif

            vit->second.activeSaves.emplace(save->id, save);
            save->worker = std::thread([this, save, weakOwner]() { d_->runSaveWorker(save, weakOwner); });

            ChannelMessage ok;
            ok.kind = ChannelMsgKind::SaveOk;
            ok.seq = seq;
            ok.id = save->id;
            ok.name = chosenBaseName;
            ok.maxBytes = save->maxBytes;
            cb(ok, std::move(pipeWr));
        });
}

void FormAFileService::handleSaveDone(const QString& viewKey, const ChannelMessage& req, FormAFileReplyFn replyFn)
{
    if (!replyFn) return;
    auto vit = d_->views.find(viewKey);
    if (vit == d_->views.end()) {
        replyFn(makeErrorMsg(ChannelMsgKind::SaveCommitErr, req.seq, req.id, "invalid-params", "unknown save id"),
            ScopedFd{});
        return;
    }
    auto sit = vit->second.activeSaves.find(req.id);
    if (sit == vit->second.activeSaves.end() || !sit->second) {
        replyFn(makeErrorMsg(ChannelMsgKind::SaveCommitErr, req.seq, req.id, "invalid-params", "unknown save id"),
            ScopedFd{});
        return;
    }

    auto save = sit->second;
    {
        std::lock_guard<std::mutex> lk(save->mu);
        if (save->doneReceived) {
            replyFn(makeErrorMsg(ChannelMsgKind::SaveCommitErr, req.seq, req.id, "busy", "save_done already received"),
                ScopedFd{});
            return;
        }
        save->doneReceived = true;
        save->doneSeq = req.seq;
        save->expectedBytes = req.bytes;
        save->commitReplyFn = std::move(replyFn);
    }
    save->wake();
}

void FormAFileService::handleSaveFailed(const QString& viewKey, std::uint64_t saveId)
{
    auto vit = d_->views.find(viewKey);
    if (vit == d_->views.end()) return;
    auto sit = vit->second.activeSaves.find(saveId);
    if (sit == vit->second.activeSaves.end() || !sit->second) return;

    auto save = sit->second;
    {
        std::lock_guard<std::mutex> lk(save->mu);
        save->aborted = true;
    }
    save->wake();
}

void FormAFileService::cancelViewOperations(const QString& viewKey)
{
    if (d_->activeDialog.has_value() && d_->activeDialog->viewKey == viewKey) {
        d_->cancelActiveDialog(false, "", "");
    }
    auto vit = d_->views.find(viewKey);
    if (vit == d_->views.end()) return;
    ++vit->second.generation;
    vit->second.inFlightPickOpens = 0u;
    vit->second.openPickIds.clear();
    for (auto& [_, save] : vit->second.activeSaves) {
        if (!save) continue;
        {
            std::lock_guard<std::mutex> lk(save->mu);
            save->aborted = true;
            save->commitReplyFn = nullptr;
        }
        save->wake();
    }
}

std::size_t FormAFileService::openPickCount(const QString& viewKey) const
{
    auto it = d_->views.find(viewKey);
    return (it == d_->views.end()) ? 0u : it->second.openPickIds.size();
}

std::size_t FormAFileService::activeSaveCount(const QString& viewKey) const
{
    auto it = d_->views.find(viewKey);
    return (it == d_->views.end()) ? 0u : it->second.activeSaves.size();
}

bool FormAFileService::isDialogBusy() const noexcept { return d_->dialogBusy; }

}  // namespace lcn::qt::embed
