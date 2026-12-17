#include <lcn/qt/Embedder.h>

#include <QMutex>
#include <QMutexLocker>

#include <atomic>
#include <cstring>

namespace lcn::qt {

namespace {
QMutex g_lock;
std::atomic<bool> g_frozen{false};

// The categories' bytes, in the library's own storage, never on the heap: the view log tells the
// embedder's lines by the module that holds a line's category name (ViewLog.cpp), and a heap address
// is in no module. QLoggingCategory keeps the pointer it is given.
char g_sandboxCategory[kMaxCategoryBytes + 1] = "lcn.qt.sandbox";
char g_viewCategory[kMaxCategoryBytes + 1] = "lcn.qt.view";

EmbedderNames& names()
{
    static EmbedderNames n = [] {
        EmbedderNames d;
        d.sandboxCategory = QByteArray::fromRawData(g_sandboxCategory, qsizetype(qstrlen(g_sandboxCategory)));
        d.viewCategory = QByteArray::fromRawData(g_viewCategory, qsizetype(qstrlen(g_viewCategory)));
        return d;
    }();
    return n;
}

bool fits(const QByteArray& category)
{
    return category.size() <= kMaxCategoryBytes && !category.contains('\0');
}

void keep(char* storage, const QByteArray& category, QByteArray& field)
{
    memcpy(storage, category.constData(), size_t(category.size()));
    storage[category.size()] = '\0';
    field = QByteArray::fromRawData(storage, category.size());
}
}  // namespace

bool setEmbedderNames(EmbedderNames given)
{
    QMutexLocker locked(&g_lock);
    if (g_frozen.load(std::memory_order_acquire)) return false;
    if (!fits(given.sandboxCategory) || !fits(given.viewCategory)) return false;
    EmbedderNames& n = names();
    if (!given.displayName.isEmpty()) n.displayName = std::move(given.displayName);
    if (!given.sandboxCategory.isEmpty()) keep(g_sandboxCategory, given.sandboxCategory, n.sandboxCategory);
    if (!given.viewCategory.isEmpty()) keep(g_viewCategory, given.viewCategory, n.viewCategory);
    return true;
}

const EmbedderNames& embedderNames()
{
    if (!g_frozen.load(std::memory_order_acquire)) {
        QMutexLocker locked(&g_lock);
        g_frozen.store(true, std::memory_order_release);
    }
    return names();
}

}  // namespace lcn::qt
