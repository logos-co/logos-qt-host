// mock_embedder.cpp: real trusted-native Form B embedder module linking installed `LcnQt::embed`
// (`LcnQt::guard_headers` ONLY — zero static guard!) loaded inside `bin/lcn-qt-host --group`
// during live `logos-core-nim` C3 multi-member E2E tests [G1220-G1227, Q4-C1].

#include <lcn/form_b_host.h>
#include <lcn/qt/embed/FormBEmbedder.hpp>
#include <lcn/trusted_qt_host.h>
#include <logos_types.h>

#include <QCoreApplication>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define LCN_E2E_EXPORT __declspec(dllexport)
#else
#include <dlfcn.h>
#include <unistd.h>
#define LCN_E2E_EXPORT __attribute__((visibility("default")))
#endif

namespace {

std::mutex g_logMu;

void appendEvent(const std::string& line)
{
    const char* logPath = std::getenv("LCN_E2E_LOG");
    if (logPath == nullptr || logPath[0] == '\0') return;
    std::lock_guard<std::mutex> lk(g_logMu);
    std::ofstream os(logPath, std::ios::app);
#if defined(_WIN32)
    os << "pid=" << static_cast<long>(::GetCurrentProcessId()) << " " << line << "\n";
#else
    os << "pid=" << static_cast<long>(::getpid()) << " " << line << "\n";
#endif
    os.flush();
}

struct EmbedderContext {
    QWidget* mainWindow = nullptr;
    QVBoxLayout* layout = nullptr;
    std::unique_ptr<lcn::qt::embed::FormBEmbedder> embedder;
    std::map<std::uint64_t, lcn::qt::embed::FormBSurfaceHandle> handles;
    std::thread bgCheckThread;
};

}  // namespace

extern "C" {

LCN_E2E_EXPORT const char* logos_mock_embedder_MODULE_name(void) { return "mock_embedder"; }

LCN_E2E_EXPORT logos_result_t logos_mock_embedder_MODULE_init(
    const logos_module_init_input_t* /*input*/, logos_module_context_t** out_context)
{
    logos_result_t res{};
    if (out_context == nullptr) {
        res.code = LOGOS_ERR_INVALID_PARAMS;
        res.message = "null out_context";
        return res;
    }
    *out_context = nullptr;

    auto ctx = std::make_unique<EmbedderContext>();
    ctx->mainWindow = new QWidget();
    ctx->mainWindow->resize(360, 240);
    ctx->layout = new QVBoxLayout(ctx->mainWindow);

    lcn::qt::embed::FormBEmbedderOptions opts;
    opts.interceptQuit = false;
    ctx->embedder = std::make_unique<lcn::qt::embed::FormBEmbedder>(opts);

    EmbedderContext* raw = ctx.get();
    QObject::connect(ctx->embedder.get(), &lcn::qt::embed::FormBEmbedder::viewRegistered, ctx->embedder.get(),
        [raw](const lcn::qt::embed::FormBSurfaceMetadata& meta) {
            auto h = raw->embedder->acquireSurface(meta.surfaceId);
            const bool acquired = h.isValid();
            if (acquired && raw->layout != nullptr) {
                raw->layout->addWidget(h.widget());
                raw->handles.emplace(meta.surfaceId, std::move(h));
                raw->embedder->setActiveView(meta.surfaceId);
                raw->embedder->setDensity(QStringLiteral("comfortable"));
            }
            appendEvent("registered sid=" + std::to_string(meta.surfaceId) + " mod=" + meta.moduleName.toStdString()
                + " inst=" + meta.instanceId.toStdString() + " title=" + meta.title.toStdString()
                + " acquired=" + (acquired ? "1" : "0"));
        });

    QObject::connect(ctx->embedder.get(), &lcn::qt::embed::FormBEmbedder::viewWithdrawing, ctx->embedder.get(),
        [raw](quint64 sid) {
            raw->handles.erase(sid);
            appendEvent("withdrawn sid=" + std::to_string(sid));
        });

    if (!ctx->embedder->start()) {
        delete ctx->mainWindow;
        res.code = LOGOS_ERR_MODULE;
        res.message = "FormBEmbedder::start() refused";
        return res;
    }
    ctx->mainWindow->show();

    // [Q4-C1] Live verification of `lcn_trusted_qt_host_v1()->run_on_main(t->host_ctx, ...)` from
    // a background thread (proves `g_trustedTable.run_on_main` uses `HostState*`, never casting it
    // to `MemberSlot*`!).
    using TrustedFn = const lcn_trusted_qt_host_v1_t* (*)();
#if defined(_WIN32)
    FARPROC rawSym = ::GetProcAddress(::GetModuleHandleW(nullptr), "lcn_trusted_qt_host_v1");
    void* sym = reinterpret_cast<void*>(rawSym);
#else
    void* sym = ::dlsym(RTLD_DEFAULT, "lcn_trusted_qt_host_v1");
#endif
    if (sym != nullptr) {
        const lcn_trusted_qt_host_v1_t* tbl = reinterpret_cast<TrustedFn>(sym)();
        if (tbl != nullptr && tbl->run_on_main != nullptr) {
            ctx->bgCheckThread = std::thread([tbl]() {
                struct Arg {
                    std::atomic<bool> onGui{false};
                } arg;
                tbl->run_on_main(
                    tbl->host_ctx,
                    [](void* p) {
                        auto* a = static_cast<Arg*>(p);
                        QCoreApplication* app = QCoreApplication::instance();
                        a->onGui.store(app != nullptr && QThread::currentThread() == app->thread(),
                            std::memory_order_release);
                    },
                    &arg);
                appendEvent(std::string("table_run_on_main ok=") + (arg.onGui.load() ? "1" : "0"));
            });
        }
    }

    appendEvent("embedder_init ok=1");
    *out_context = reinterpret_cast<logos_module_context_t*>(ctx.release());
    res.code = LOGOS_OK;
    return res;
}

LCN_E2E_EXPORT void logos_mock_embedder_MODULE_destroy(logos_module_context_t* context)
{
    if (context == nullptr) return;
    std::unique_ptr<EmbedderContext> ctx(reinterpret_cast<EmbedderContext*>(context));
    if (ctx->bgCheckThread.joinable()) {
        ctx->bgCheckThread.join();
    }
    ctx->handles.clear();
    if (ctx->embedder) {
        ctx->embedder->teardownWindow(ctx->mainWindow, nullptr);
        ctx->mainWindow = nullptr;
    } else {
        delete ctx->mainWindow;
        ctx->mainWindow = nullptr;
    }
    appendEvent("embedder_destroy ok=1");
}

}  // extern "C"
