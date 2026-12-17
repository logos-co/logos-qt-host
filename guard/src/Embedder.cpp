#include <lcn/qt/Embedder.h>

#include <QMutex>
#include <QMutexLocker>

#include <atomic>

namespace lcn::qt {

namespace {
QMutex g_lock;
std::atomic<bool> g_frozen{false};

EmbedderNames& names()
{
    static EmbedderNames n;
    return n;
}
}  // namespace

bool setEmbedderNames(EmbedderNames given)
{
    QMutexLocker locked(&g_lock);
    if (g_frozen.load(std::memory_order_acquire)) return false;
    EmbedderNames& n = names();
    if (!given.displayName.isEmpty()) n.displayName = std::move(given.displayName);
    if (!given.sandboxCategory.isEmpty()) n.sandboxCategory = std::move(given.sandboxCategory);
    if (!given.viewCategory.isEmpty()) n.viewCategory = std::move(given.viewCategory);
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
