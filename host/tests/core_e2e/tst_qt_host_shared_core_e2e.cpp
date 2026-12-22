// tst_qt_host_shared_core_e2e.cpp: live end-to-end verification of `bin/lcn-qt-host --group`
// against real `logos-core-nim` C3 `liblogos_runtime` (`LCN_MEMBER_API_VERSION 3`), real format-1
// view stubs (`liblcn_viewstub`), and a real trusted-native Form B embedder module (`LcnQt::embed`)
// [G1220-G1227, Q4-C1..Q4-C5, NC-Q4-1].

#include "QtViewConfigRoots.hpp"

#include <blake3.h>
#include <lcn/viewstub.h>
#include <logos_runtime.h>
#include <logos_types.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void checkImpl(bool cond, const char* expr, int line)
{
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [tst_qt_host_shared_core_e2e.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

using Bytes = std::vector<std::uint8_t>;

// Minimal RFC 8949 §4.2.1 deterministic CBOR encoder (canonical key sorting).
void appendHead(Bytes& out, std::uint8_t major, std::uint64_t val)
{
    const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
    if (val < 24u) {
        out.push_back(static_cast<std::uint8_t>(m | val));
    } else if (val <= 0xFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 24u));
        out.push_back(static_cast<std::uint8_t>(val));
    } else if (val <= 0xFFFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 25u));
        out.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
    } else if (val <= 0xFFFFFFFFu) {
        out.push_back(static_cast<std::uint8_t>(m | 26u));
        out.push_back(static_cast<std::uint8_t>((val >> 24) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((val >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(val & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(m | 27u));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<std::uint8_t>((val >> shift) & 0xFFu));
        }
    }
}

Bytes cborUint(std::uint64_t v)
{
    Bytes b;
    appendHead(b, 0u, v);
    return b;
}

Bytes cborBool(bool v) { return {v ? std::uint8_t{0xF5u} : std::uint8_t{0xF4u}}; }

Bytes cborTstr(std::string_view s)
{
    Bytes b;
    appendHead(b, 3u, s.size());
    b.insert(b.end(), s.begin(), s.end());
    return b;
}

Bytes cborBstr(const Bytes& data)
{
    Bytes b;
    appendHead(b, 2u, data.size());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

Bytes cborArray(const std::vector<Bytes>& items)
{
    Bytes b;
    appendHead(b, 4u, items.size());
    for (const Bytes& item : items) b.insert(b.end(), item.begin(), item.end());
    return b;
}

Bytes cborMap(std::vector<std::pair<std::string, Bytes>> entries)
{
    std::vector<std::pair<Bytes, Bytes>> encoded;
    encoded.reserve(entries.size());
    for (auto& [k, v] : entries) encoded.emplace_back(cborTstr(k), std::move(v));
    std::sort(encoded.begin(), encoded.end(), [](const auto& a, const auto& b) {
        if (a.first.size() != b.first.size()) return a.first.size() < b.first.size();
        return a.first < b.first;
    });
    Bytes out;
    appendHead(out, 5u, encoded.size());
    for (const auto& [k, v] : encoded) {
        out.insert(out.end(), k.begin(), k.end());
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

Bytes blake3File(const fs::path& p)
{
    std::ifstream is(p, std::ios::binary);
    std::vector<char> data((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    blake3_hasher h;
    blake3_hasher_init(&h);
    if (!data.empty()) blake3_hasher_update(&h, data.data(), data.size());
    Bytes out(32u);
    blake3_hasher_finalize(&h, out.data(), out.size());
    return out;
}

std::string hexOf(const Bytes& b)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    s.reserve(b.size() * 2);
    for (std::uint8_t c : b) {
        s.push_back(kHex[(c >> 4) & 0x0Fu]);
        s.push_back(kHex[c & 0x0Fu]);
    }
    return s;
}

void writeBytes(const fs::path& p, const Bytes& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void writeText(const fs::path& p, std::string_view s)
{
    fs::create_directories(p.parent_path());
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(s.data(), static_cast<std::streamsize>(s.size()));
}

std::string readText(const fs::path& p)
{
    std::ifstream is(p);
    if (!is) return {};
    std::ostringstream ss;
    ss << is.rdbuf();
    return ss.str();
}

// Emits a real format-1 view stub for `moduleName` on the host platform and returns its BLAKE3-256.
Bytes emitRealViewStub(const std::string& moduleName, const fs::path& outPath)
{
    Bytes bytes(256u * 1024u, 0u);
    size_t len = 0;
    char err[256] = "";
    const int rc = lcn_vs_emit(
        moduleName.c_str(), LCN_VS_FORMAT_1, lcn_vs_host_platform(), bytes.data(), bytes.size(), &len, err, sizeof(err));
    CHECK(rc == 0);
    if (rc != 0 || len == 0u) {
        std::fprintf(stderr, "lcn_vs_emit(%s) failed: %s\n", moduleName.c_str(), err);
        return {};
    }
    bytes.resize(len);
    writeBytes(outPath, bytes);
#if !defined(_WIN32)
    ::chmod(outPath.c_str(), 0755);
#endif
    return blake3File(outPath);
}

// Encodes `view.cbor` for a view resource directory.
Bytes encodeViewCbor(std::string_view entry, std::string_view title)
{
    return cborMap({
        {"entry", cborTstr(entry)},
        {"format", cborUint(1)},
        {"stub_format", cborUint(1)},
        {"title", cborTstr(title)},
    });
}

// Encodes `logos.module_configuration.configuration_declaration` for `qt_view.config` with
// `default_value` pointing to `resourceFolder`.
Bytes encodeViewConfigDecl(const std::string& cddlDoc, const std::string& resourceFolder)
{
    const Bytes schemaCommitment = cborMap({
        {"commitment_model", cborTstr(lcn::qt_host::kQtViewConfigCommitmentModel)},
        {"hash_profile", cborTstr(lcn::qt_host::kQtViewConfigHashProfile)},
        {"hash_suite", cborTstr(lcn::qt_host::kQtViewConfigHashSuite)},
        {"schema_root", cborBstr(Bytes(lcn::qt_host::kQtViewConfigSchemaRoot.begin(), lcn::qt_host::kQtViewConfigSchemaRoot.end()))},
        {"schema_subtree_root",
            cborBstr(Bytes(lcn::qt_host::kQtViewConfigSubtreeRoot.begin(), lcn::qt_host::kQtViewConfigSubtreeRoot.end()))},
    });
    const Bytes schemaBinding = cborMap({
        {"document", cborTstr(cddlDoc)},
        {"root", cborTstr("qt_view.config")},
        {"schema_commitment", schemaCommitment},
    });
    const Bytes defaultVal = cborMap({
        {"resource_folder", cborTstr(resourceFolder)},
    });
    return cborMap({
        {"default_value", cborBstr(defaultVal)},
        {"schema", schemaBinding},
    });
}

Bytes encodeArtifact(const std::string& id, const fs::path& localPath, const Bytes& digest)
{
    return cborMap({
        {"hash", cborBstr(digest)},
        {"hash_suite", cborTstr("logos.hash-suite.blake3-256")},
        {"id", cborTstr(id)},
        {"local_path", cborTstr(localPath.string())},
    });
}

Bytes encodeHostedDecl(
    const std::string& mod, const std::string& id, const fs::path& localPath, const Bytes& digest,
    std::optional<Bytes> configDecl = std::nullopt)
{
    std::vector<std::pair<std::string, Bytes>> fields = {
        {"implementation",
            cborMap({
                {"artifact", encodeArtifact(id, localPath, digest)},
                {"placement", cborTstr("process")},
                {"strategy", cborTstr("hosted_dynamic")},
            })},
        {"module", cborTstr(mod)},
    };
    if (configDecl.has_value()) {
        fields.emplace_back("configuration", cborBstr(*configDecl));
    }
    return cborMap(std::move(fields));
}

// Native `ctrl` orchestration module capturing `logos_runtime_control_binding_t`.
struct CtrlState {
    std::mutex mu;
    const logos_runtime_control_binding_t* rc = nullptr;
    std::string runtimeId;
};

CtrlState g_ctrl;

extern "C" {

const char* ctrlModuleName() { return "ctrl"; }

logos_result_t ctrlModuleInit(const logos_module_init_input_t* input, logos_module_context_t** outCtx)
{
    if (outCtx != nullptr) *outCtx = nullptr;
    if (input == nullptr || outCtx == nullptr || input->runtime_control == nullptr
        || input->runtime_control->vtable == nullptr || input->runtime_control->state == nullptr) {
        logos_result_t err{};
        err.code = LOGOS_ERR_MODULE;
        err.message = "ctrl: missing init input or runtime_control binding";
        return err;
    }
    const logos_runtime_control_vtable_t* vt = input->runtime_control->vtable;
    constexpr std::size_t kRcExtent = offsetof(logos_runtime_control_vtable_t, observe_subscription_end)
        + sizeof(vt->observe_subscription_end);
    if (vt->abi_version != LOGOS_RUNTIME_CONTROL_VTABLE_ABI_VERSION || vt->struct_size < kRcExtent
        || std::memcmp(vt->schema_root, lcn::qt_host::kExpectedRuntimeControlSchemaRoot.data(), 32u) != 0) {
        logos_result_t err{};
        err.code = LOGOS_ERR_VERSION_MISMATCH;
        err.message = "ctrl: runtime_control vtable abi_version, struct_size, or schema_root mismatch";
        return err;
    }
    *outCtx = reinterpret_cast<logos_module_context_t*>(&g_ctrl);
    {
        std::lock_guard<std::mutex> lk(g_ctrl.mu);
        g_ctrl.rc = input->runtime_control;
        g_ctrl.runtimeId = "rt-q4-e2e";
    }
    logos_result_t ok{};
    ok.code = LOGOS_OK;
    return ok;
}

void ctrlModuleDestroy(logos_module_context_t*)
{
    std::lock_guard<std::mutex> lk(g_ctrl.mu);
    g_ctrl.rc = nullptr;
}

}  // extern "C"

struct RcReply {
    logos_error_code_t code = LOGOS_ERR_MODULE;
    std::string message;
    Bytes response;
};

RcReply rcCall(const char* method, const Bytes& reqBytes)
{
    RcReply out;
    const logos_runtime_control_binding_t* rc = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_ctrl.mu);
        rc = g_ctrl.rc;
    }
    if (rc == nullptr || rc->vtable == nullptr || rc->vtable->call == nullptr) {
        out.message = "no runtime_control binding";
        return out;
    }
    std::uint8_t* respBuf = nullptr;
    std::size_t respLen = 0;
    const logos_result_t r = rc->vtable->call(rc, method, reqBytes.data(), reqBytes.size(), &respBuf, &respLen);
    out.code = r.code;
    if (r.message != nullptr) out.message = r.message;
    if (respBuf != nullptr && respLen > 0u) {
        out.response.assign(respBuf, respBuf + respLen);
    }
    if (respBuf != nullptr && rc->vtable->release_response != nullptr) {
        rc->vtable->release_response(rc, respBuf, respLen);
    }
    return out;
}

struct MiniCbor {
    enum class Kind { Null, Bool, Uint, Neg, Bstr, Tstr, Array, Map };
    Kind kind = Kind::Null;
    bool boolVal = false;
    std::uint64_t uintVal = 0;
    std::string strVal;
    std::vector<MiniCbor> arrayVal;
    std::map<std::string, MiniCbor> mapVal;

    const MiniCbor* lookup(const std::string& k) const
    {
        if (kind != Kind::Map) return nullptr;
        const auto it = mapVal.find(k);
        return it != mapVal.end() ? &it->second : nullptr;
    }
};

bool readCborHead(const std::uint8_t* p, std::size_t n, std::size_t& pos, std::uint8_t& major, std::uint64_t& val)
{
    if (pos >= n) return false;
    const std::uint8_t b = p[pos++];
    major = static_cast<std::uint8_t>(b >> 5);
    const std::uint8_t ai = static_cast<std::uint8_t>(b & 0x1Fu);
    if (ai < 24u) {
        val = ai;
        return true;
    }
    std::size_t extra = 0;
    if (ai == 24u) extra = 1;
    else if (ai == 25u) extra = 2;
    else if (ai == 26u) extra = 4;
    else if (ai == 27u) extra = 8;
    else return false;
    if (pos + extra > n) return false;
    val = 0;
    for (std::size_t i = 0; i < extra; ++i) val = (val << 8) | p[pos++];
    return true;
}

bool decodeMiniCbor(const std::uint8_t* p, std::size_t n, std::size_t& pos, MiniCbor& out, int depth = 0)
{
    if (depth > 32) return false;
    std::uint8_t major = 0;
    std::uint64_t val = 0;
    if (!readCborHead(p, n, pos, major, val)) return false;
    switch (major) {
    case 0:
        out.kind = MiniCbor::Kind::Uint;
        out.uintVal = val;
        return true;
    case 1:
        out.kind = MiniCbor::Kind::Neg;
        out.uintVal = val;
        return true;
    case 2:
    case 3:
        if (val > n - pos) return false;
        out.kind = (major == 2) ? MiniCbor::Kind::Bstr : MiniCbor::Kind::Tstr;
        out.strVal.assign(reinterpret_cast<const char*>(p + pos), static_cast<std::size_t>(val));
        pos += static_cast<std::size_t>(val);
        return true;
    case 4:
        out.kind = MiniCbor::Kind::Array;
        for (std::uint64_t i = 0; i < val; ++i) {
            MiniCbor elem;
            if (!decodeMiniCbor(p, n, pos, elem, depth + 1)) return false;
            out.arrayVal.push_back(std::move(elem));
        }
        return true;
    case 5:
        out.kind = MiniCbor::Kind::Map;
        for (std::uint64_t i = 0; i < val; ++i) {
            MiniCbor k, v;
            if (!decodeMiniCbor(p, n, pos, k, depth + 1)) return false;
            if (!decodeMiniCbor(p, n, pos, v, depth + 1)) return false;
            if (k.kind == MiniCbor::Kind::Tstr) out.mapVal.emplace(std::move(k.strVal), std::move(v));
        }
        return true;
    case 6:
        return decodeMiniCbor(p, n, pos, out, depth + 1);
    case 7:
        if (val == 20u || val == 21u) {
            out.kind = MiniCbor::Kind::Bool;
            out.boolVal = (val == 21u);
            return true;
        }
        out.kind = MiniCbor::Kind::Null;
        return true;
    default:
        return false;
    }
}

std::string rcCreateModule(const std::string& mod, const std::string& reqKey)
{
    const Bytes req = cborMap({
        {"module", cborTstr(mod)},
        {"request_key", cborTstr(reqKey)},
    });
    const RcReply rep = rcCall("create_module", req);
    if (rep.code != LOGOS_OK) {
        std::fprintf(stderr, "create_module(%s) failed: code=%d msg=%s\n", mod.c_str(), int(rep.code), rep.message.c_str());
        return {};
    }
    MiniCbor parsed;
    std::size_t pos = 0;
    if (!decodeMiniCbor(rep.response.data(), rep.response.size(), pos, parsed)) return {};
    const auto* inst = parsed.lookup("instance");
    if (inst == nullptr || inst->kind != MiniCbor::Kind::Tstr) return {};
    return inst->strVal;
}

RcReply rcStartModule(const std::string& mod, const std::string& inst)
{
    const Bytes req = cborMap({
        {"instance", cborTstr(inst)},
        {"module", cborTstr(mod)},
    });
    return rcCall("start_module", req);
}

RcReply rcStopModule(const std::string& mod, const std::string& inst)
{
    const Bytes req = cborMap({
        {"instance", cborTstr(inst)},
        {"module", cborTstr(mod)},
    });
    return rcCall("stop_module", req);
}

struct ExecSummary {
    bool ok = false;
    std::string state;
    std::string failure;
    bool sharedHost = false;
};

ExecSummary rcGetSummary(const std::string& inst)
{
    ExecSummary s;
    std::string rtId;
    {
        std::lock_guard<std::mutex> lk(g_ctrl.mu);
        rtId = g_ctrl.runtimeId;
    }
    const Bytes req = cborMap({
        {"target",
            cborMap({
                {"module_instance_id", cborTstr(inst)},
                {"runtime_instance_id", cborTstr(rtId)},
            })},
    });
    const RcReply rep = rcCall("get_execution_summary", req);
    if (rep.code != LOGOS_OK) return s;
    MiniCbor parsed;
    std::size_t pos = 0;
    if (!decodeMiniCbor(rep.response.data(), rep.response.size(), pos, parsed)) return s;
    s.ok = true;
    if (const auto* st = parsed.lookup("state"); st != nullptr && st->kind == MiniCbor::Kind::Tstr) {
        s.state = st->strVal;
    }
    if (const auto* f = parsed.lookup("failure"); f != nullptr && f->kind == MiniCbor::Kind::Tstr) {
        s.failure = f->strVal;
    }
    if (const auto* sel = parsed.lookup("selection"); sel != nullptr && sel->kind == MiniCbor::Kind::Map) {
        if (const auto* impl = sel->lookup("implementation"); impl != nullptr && impl->kind == MiniCbor::Kind::Map) {
            if (const auto* sh = impl->lookup("shared_host"); sh != nullptr && sh->kind == MiniCbor::Kind::Bool) {
                s.sharedHost = sh->boolVal;
            }
        }
    }
    return s;
}

ExecSummary waitForSummaryState(const std::string& inst, const std::string& wantState, int timeoutMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    ExecSummary s;
    while (std::chrono::steady_clock::now() < deadline) {
        s = rcGetSummary(inst);
        if (s.ok && s.state == wantState) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return rcGetSummary(inst);
}

bool waitForLogContains(const fs::path& logFile, const std::string& needle, int timeoutMs = 10000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (readText(logFile).find(needle) != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return readText(logFile).find(needle) != std::string::npos;
}

std::vector<long> extractPidsForToken(const std::string& text, const std::string& token)
{
    std::vector<long> pids;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.find(token) == std::string::npos) continue;
        const auto pos = line.find("pid=");
        if (pos == std::string::npos) continue;
        const long pid = std::strtol(line.c_str() + pos + 4, nullptr, 10);
        if (pid > 0) pids.push_back(pid);
    }
    return pids;
}

bool isPidAlive(long pid)
{
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE h = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return false;
    const DWORD wr = ::WaitForSingleObject(h, 0);
    ::CloseHandle(h);
    return wr == WAIT_TIMEOUT;
#else
    return ::kill(static_cast<pid_t>(pid), 0) == 0;
#endif
}

bool waitPidDead(long pid, int timeoutMs = 8000)
{
    if (pid <= 0) return true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!isPidAlive(pid)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return !isPidAlive(pid);
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 7) {
        std::fprintf(stderr,
            "usage: %s <lcn-qt-host> <liblcn_qml_adapter> <logos-module-host> <libmock_embedder> <libevil_unlisted> <qt_view_config.cddl>\n",
            argv[0]);
        return 2;
    }

    const fs::path srcQtHost(argv[1]);
    const fs::path srcAdapter(argv[2]);
    const fs::path srcModuleHost(argv[3]);
    const fs::path mockEmbedderPath = fs::canonical(argv[4]);
    const fs::path evilUnlistedPath = fs::canonical(argv[5]);
    const std::string cddlDoc = readText(argv[6]);
    CHECK(!cddlDoc.empty());

#if defined(_WIN32)
    const fs::path tmpBase = fs::temp_directory_path() / ("lcn_core_e2e_" + std::to_string(::_getpid()));
    {
        std::error_code rmEc;
        fs::remove_all(tmpBase, rmEc);
        fs::create_directories(tmpBase);
    }
    const fs::path tmpRoot = fs::canonical(tmpBase);
#else
    char tmpl[] = "/tmp/lcn_core_e2e_XXXXXX";
    char* rawTmp = ::mkdtemp(tmpl);
    CHECK(rawTmp != nullptr);
    if (!rawTmp) return 1;
    const fs::path tmpRoot = fs::canonical(rawTmp);
#endif

    // Stage copied `lcn-qt-host` with its sibling `libexec/lcn-qt-host/liblcn_qml_adapter.*`,
    // publisher-owned `trusted-native.list` (ONLY `mock_embedder`!), and `embedder-module`.
    const fs::path hostBinDir = tmpRoot / "host/bin";
    const fs::path hostLibexecDir = tmpRoot / "host/libexec/lcn-qt-host";
    fs::create_directories(hostBinDir);
    fs::create_directories(hostLibexecDir);
    const fs::path qtHostExe = hostBinDir / srcQtHost.filename();
    fs::copy_file(srcQtHost, qtHostExe, fs::copy_options::overwrite_existing);
#if defined(_WIN32)
    // Copy sibling runtime/Qt DLLs beside `lcn-qt-host.exe` (never `lcn_qml_adapter.dll`!).
    for (const auto& ent : fs::directory_iterator(srcQtHost.parent_path())) {
        if (!ent.is_regular_file()) continue;
        const auto extLower = ent.path().extension().string();
        if ((extLower == ".dll" || extLower == ".DLL" || ent.path().filename() == "qt.conf")
            && ent.path().filename() != "lcn_qml_adapter.dll") {
            fs::copy_file(ent.path(), hostBinDir / ent.path().filename(), fs::copy_options::overwrite_existing);
        }
    }
    // Mirror bundle-local Qt plugins/qml if present beside `<srcPrefix>/lib/qt-6`.
    const fs::path srcPrefix = srcQtHost.parent_path().parent_path();
    if (fs::exists(srcPrefix / "lib/qt-6")) {
        fs::create_directories(tmpRoot / "host/lib");
        fs::copy(srcPrefix / "lib/qt-6", tmpRoot / "host/lib/qt-6",
            fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    }
#else
    ::chmod(qtHostExe.c_str(), 0755);
#endif
    const fs::path modHostExe = hostBinDir / srcModuleHost.filename();
    fs::copy_file(srcModuleHost, modHostExe, fs::copy_options::overwrite_existing);
#if !defined(_WIN32)
    ::chmod(modHostExe.c_str(), 0755);
#endif
    fs::copy_file(srcAdapter, hostLibexecDir / srcAdapter.filename(), fs::copy_options::overwrite_existing);

    const Bytes embedderDigest = blake3File(mockEmbedderPath);
    const Bytes evilDigest = blake3File(evilUnlistedPath);
    CHECK(embedderDigest.size() == 32u && evilDigest.size() == 32u);

    // ONLY `mock_embedder` is in `trusted-native.list`; `evil_unlisted` is deliberately omitted!
    writeText(hostBinDir / "trusted-native.list", "mock_embedder " + hexOf(embedderDigest) + "\n");
    writeText(hostBinDir / "embedder-module", "mock_embedder\n");

    // Emit real format-1 view stubs and stage immutable QML view resource directories.
    const fs::path stubsDir = tmpRoot / "stubs";
    const std::string ext = srcAdapter.extension().string();
    const fs::path stubViewA = stubsDir / ("libview_a.view" + ext);
    const fs::path stubViewAV2 = stubsDir / ("libview_a_v2.view" + ext);
    const fs::path stubViewB = stubsDir / ("libview_b.view" + ext);
    const fs::path stubViewC = stubsDir / ("libview_c.view" + ext);
    const fs::path stubViewHang = stubsDir / ("libview_hang.view" + ext);

    const Bytes digViewA = emitRealViewStub("view_a", stubViewA);
    const Bytes digViewAV2 = emitRealViewStub("view_a_v2", stubViewAV2);
    const Bytes digViewB = emitRealViewStub("view_b", stubViewB);
    const Bytes digViewC = emitRealViewStub("view_c", stubViewC);
    const Bytes digViewHang = emitRealViewStub("view_hang", stubViewHang);

    const fs::path resA1 = tmpRoot / "views/view_a_v1";
    const fs::path resA2 = tmpRoot / "views/view_a_v2";
    const fs::path resB = tmpRoot / "views/view_b";
    const fs::path resC = tmpRoot / "views/view_c";
    const fs::path resHang = tmpRoot / "views/view_hang";

    writeBytes(resA1 / "view.cbor", encodeViewCbor("Main.qml", "ViewA_v1"));
    writeText(resA1 / "Main.qml", "import QtQuick\nItem { width: 100; height: 100 }\n");
    writeBytes(resA2 / "view.cbor", encodeViewCbor("Main.qml", "ViewA_v2"));
    writeText(resA2 / "Main.qml", "import QtQuick\nItem { width: 120; height: 120 }\n");
    writeBytes(resB / "view.cbor", encodeViewCbor("Main.qml", "ViewB"));
    writeText(resB / "Main.qml", "import QtQuick\nItem { width: 100; height: 100 }\n");
    writeBytes(resC / "view.cbor", encodeViewCbor("Main.qml", "ViewC"));
    writeText(resC / "Main.qml", "import QtQuick\nItem { width: 100; height: 100 }\n");
    writeBytes(resHang / "view.cbor", encodeViewCbor("Main.qml", "ViewHang"));
    writeText(resHang / "Main.qml",
        "import QtQuick\n"
        "Item {\n"
        "  width: 64; height: 64\n"
        "  Timer {\n"
        "    interval: 150\n"
        "    running: true\n"
        "    repeat: false\n"
        "    onTriggered: {\n"
        "      while (true) {}\n"
        "    }\n"
        "  }\n"
        "}\n");

    const fs::path logFile = tmpRoot / "e2e_events.log";
    const fs::path evilMarker = tmpRoot / "evil_ctor.marker";
#if defined(_WIN32)
    ::_putenv_s("LCN_E2E_LOG", logFile.string().c_str());
    ::_putenv_s("LCN_E2E_EVIL_CTOR", evilMarker.string().c_str());
#else
    ::setenv("LCN_E2E_LOG", logFile.c_str(), 1);
    ::setenv("LCN_E2E_EVIL_CTOR", evilMarker.c_str(), 1);
#endif

    const fs::path workDir = tmpRoot / "work";
    const fs::path stateDir = tmpRoot / "state";
    const fs::path storeDir = tmpRoot / "store";
    const fs::path epDir = tmpRoot / "ep";
    fs::create_directories(workDir);
    fs::create_directories(stateDir);
    fs::create_directories(storeDir);
#if !defined(_WIN32)
    ::chmod(storeDir.c_str(), 0700);
#endif
    fs::create_directories(epDir);

    // Build deterministic CBOR `logos-core-nim.app-config.v1` with a single `host_groups` entry
    // `"ui"` using `qt-shared` (`lcn-qt-host`) and short `stop_deadline_ms = 2000`.
    auto memberEntry = [](const std::string& mod, const Bytes& dig) {
        return cborMap({
            {"bootstrap_digest", cborBstr(dig)},
            {"module", cborTstr(mod)},
        });
    };

    const Bytes appConfig = cborMap({
        {"declarations",
            cborArray({
                encodeHostedDecl("mock_embedder", "mock_embedder_art", mockEmbedderPath, embedderDigest),
                encodeHostedDecl("evil_unlisted", "evil_art", evilUnlistedPath, evilDigest),
                encodeHostedDecl("view_a", "view_a_art", stubViewA, digViewA, encodeViewConfigDecl(cddlDoc, resA1.string())),
                encodeHostedDecl(
                    "view_a_v2", "view_a_v2_art", stubViewAV2, digViewAV2, encodeViewConfigDecl(cddlDoc, resA2.string())),
                encodeHostedDecl("view_b", "view_b_art", stubViewB, digViewB, encodeViewConfigDecl(cddlDoc, resB.string())),
                encodeHostedDecl("view_c", "view_c_art", stubViewC, digViewC, encodeViewConfigDecl(cddlDoc, resC.string())),
                encodeHostedDecl(
                    "view_hang", "view_hang_art", stubViewHang, digViewHang, encodeViewConfigDecl(cddlDoc, resHang.string())),
            })},
        {"host_groups",
            cborArray({
                cborMap({
                    {"allow_solo_fallback", cborBool(false)},
                    {"members",
                        cborArray({
                            memberEntry("mock_embedder", embedderDigest),
                            memberEntry("evil_unlisted", evilDigest),
                            memberEntry("view_a", digViewA),
                            memberEntry("view_a_v2", digViewAV2),
                            memberEntry("view_b", digViewB),
                            memberEntry("view_c", digViewC),
                            memberEntry("view_hang", digViewHang),
                        })},
                    {"name", cborTstr("ui")},
                    {"placement", cborTstr("process")},
                    {"program", cborTstr("qt-shared")},
                }),
            })},
        {"modules",
            cborArray({
                cborMap({
                    {"implementation",
                        cborMap({
                            {"binding", cborTstr("ctrl")},
                            {"strategy", cborTstr("direct_static")},
                        })},
                    {"instance", cborTstr("ctrl")},
                    {"module", cborTstr("ctrl")},
                }),
            })},
        {"orchestration", cborTstr("ctrl")},
        {"policy", cborMap({{"kind", cborTstr("allow-all")}})},
        {"runtime",
            cborMap({
                {"endpoint_dir", cborTstr(epDir.string())},
                {"host_programs",
                    cborArray({
                        cborMap({
                            {"env",
                                cborArray({
#if defined(_WIN32)
                                    cborTstr("APPDATA"),
                                    cborTstr("HOME"),
                                    cborTstr("LCN_E2E_EVIL_CTOR"),
                                    cborTstr("LCN_E2E_LOG"),
                                    cborTstr("LOCALAPPDATA"),
                                    cborTstr("QML2_IMPORT_PATH"),
                                    cborTstr("QML_IMPORT_PATH"),
                                    cborTstr("QT_PLUGIN_PATH"),
                                    cborTstr("QT_QPA_PLATFORM"),
                                    cborTstr("SYSTEMROOT"),
                                    cborTstr("TEMP"),
                                    cborTstr("TMP"),
                                    cborTstr("USERPROFILE"),
                                    cborTstr("WINDIR"),
#else
                                    cborTstr("HOME"),
                                    cborTstr("LCN_E2E_EVIL_CTOR"),
                                    cborTstr("LCN_E2E_LOG"),
                                    cborTstr("QML2_IMPORT_PATH"),
                                    cborTstr("QML_IMPORT_PATH"),
                                    cborTstr("QT_PLUGIN_PATH"),
                                    cborTstr("QT_QPA_PLATFORM"),
#endif
                                })},
                            {"name", cborTstr("qt-shared")},
                            {"path", cborTstr(qtHostExe.string())},
                        }),
                    })},
                {"module_host", cborTstr(modHostExe.string())},
                {"runtime_instance_id", cborTstr("rt-q4-e2e")},
                {"shutdown_grace_ms", cborUint(4000)},
                {"startup_deadline_ms", cborUint(15000)},
                {"state_root", cborTstr(stateDir.string())},
                {"stop_deadline_ms", cborUint(2000)},
                {"store_dir", cborTstr(storeDir.string())},
                {"work_dir", cborTstr(workDir.string())},
            })},
    });

    logos_runtime_config_t rtCfg{};
    rtCfg.abi_version = LOGOS_RUNTIME_HOST_ABI_VERSION;
    rtCfg.struct_size = sizeof(rtCfg);
    rtCfg.configuration_format = LCN_RUNTIME_CONFIG_FORMAT_APP_V1;
    rtCfg.configuration = appConfig.data();
    rtCfg.configuration_len = appConfig.size();

    logos_runtime_t* rt = nullptr;
    logos_result_t r = logos_runtime_create(&rtCfg, &rt);
    if (r.code != LOGOS_OK) {
        std::fprintf(stderr, "logos_runtime_create failed: code=%d msg=%s\n", int(r.code), r.message ? r.message : "");
    }
    CHECK(r.code == LOGOS_OK && rt != nullptr);
    if (!rt) return 1;

    const logos_runtime_native_symbol_t ctrlSyms[] = {
        {"logos_ctrl_MODULE_name", reinterpret_cast<logos_runtime_symbol_address_t>(&ctrlModuleName)},
        {"logos_ctrl_MODULE_init", reinterpret_cast<logos_runtime_symbol_address_t>(&ctrlModuleInit)},
        {"logos_ctrl_MODULE_destroy", reinterpret_cast<logos_runtime_symbol_address_t>(&ctrlModuleDestroy)},
    };
    logos_runtime_native_binding_t binding{};
    binding.abi_version = LOGOS_RUNTIME_HOST_ABI_VERSION;
    binding.struct_size = sizeof(binding);
    binding.binding = "ctrl";
    binding.symbols = ctrlSyms;
    binding.symbol_count = 3;
    r = logos_runtime_register_binding(rt, &binding);
    CHECK(r.code == LOGOS_OK);

    r = logos_runtime_start(rt);
    if (r.code != LOGOS_OK) {
        std::fprintf(stderr, "logos_runtime_start failed: code=%d msg=%s\n", int(r.code), r.message ? r.message : "");
        (void)logos_runtime_request_shutdown(rt);
        (void)logos_runtime_wait_for_shutdown(rt);
        (void)logos_runtime_destroy(rt);
        return 1;
    }
    CHECK(r.code == LOGOS_OK);

    // =========================================================================
    // Scenario 1: Trusted-native embedder + format-1 stubs View A & View B join
    //             ONE `lcn-qt-host --group` PID (`shared_host: true`) + Q4-C1 check!
    // =========================================================================
    const std::string emb1 = rcCreateModule("mock_embedder", "emb_1");
    const std::string va1 = rcCreateModule("view_a", "va_1");
    const std::string vb1 = rcCreateModule("view_b", "vb_1");
    CHECK(!emb1.empty() && !va1.empty() && !vb1.empty());

    CHECK(rcStartModule("mock_embedder", emb1).code == LOGOS_OK);
    CHECK(rcStartModule("view_a", va1).code == LOGOS_OK);
    CHECK(rcStartModule("view_b", vb1).code == LOGOS_OK);

    CHECK(waitForLogContains(logFile, "embedder_init ok=1"));
    CHECK(waitForLogContains(logFile, "table_run_on_main ok=1"));  // [Q4-C1]
    CHECK(waitForLogContains(logFile, "mod=view_a inst=" + va1 + " title=ViewA_v1 acquired=1"));
    CHECK(waitForLogContains(logFile, "mod=view_b inst=" + vb1 + " title=ViewB acquired=1"));

    const ExecSummary sEmb1 = rcGetSummary(emb1);
    const ExecSummary sVa1 = rcGetSummary(va1);
    const ExecSummary sVb1 = rcGetSummary(vb1);
    CHECK(sEmb1.ok && sEmb1.state == "ready" && sEmb1.sharedHost);
    CHECK(sVa1.ok && sVa1.state == "ready" && sVa1.sharedHost);
    CHECK(sVb1.ok && sVb1.state == "ready" && sVb1.sharedHost);

    const std::string log1 = readText(logFile);
    const auto pidsEmb1 = extractPidsForToken(log1, "embedder_init ok=1");
    const auto pidsVa1 = extractPidsForToken(log1, "mod=view_a inst=" + va1);
    const auto pidsVb1 = extractPidsForToken(log1, "mod=view_b inst=" + vb1);
    CHECK(!pidsEmb1.empty() && !pidsVa1.empty() && !pidsVb1.empty());
    const long pidP1 = pidsEmb1.front();
    CHECK(pidsVa1.front() == pidP1 && pidsVb1.front() == pidP1);

    // =========================================================================
    // Scenario 2 [NC-Q4-1]: Unlisted native module attempts to join running group ->
    //            refused in `before_load` (`realization-failed`), constructor NEVER
    //            runs, and embedder + View A + View B keep running in SAME PID P1!
    // =========================================================================
    const std::string evil1 = rcCreateModule("evil_unlisted", "evil_1");
    CHECK(!evil1.empty());
    const RcReply evilStart = rcStartModule("evil_unlisted", evil1);
    const ExecSummary sEvil = waitForSummaryState(evil1, "error", 5000);
    if (sEvil.state != "error" || sEvil.failure != "loader-realization-failed") {
        std::fprintf(stderr, "evil1 summary: ok=%d state=%s failure=%s startCode=%d\n", int(sEvil.ok), sEvil.state.c_str(),
            sEvil.failure.c_str(), int(evilStart.code));
    }
    CHECK(evilStart.code != LOGOS_OK || sEvil.state == "error");
    CHECK(sEvil.failure == "loader-realization-failed");
    CHECK(!fs::exists(evilMarker));  // Constructor NEVER ran [NC-Q4-1]!

    // Existing members MUST still be `ready` in PID P1!
    CHECK(rcGetSummary(emb1).state == "ready");
    CHECK(rcGetSummary(va1).state == "ready");
    CHECK(rcGetSummary(vb1).state == "ready");
    CHECK(isPidAlive(pidP1));

    // =========================================================================
    // Scenario 3: View upgrade at new immutable resource path -> SAME PID P1!
    // =========================================================================
    CHECK(rcStopModule("view_a", va1).code == LOGOS_OK);
    CHECK(waitForLogContains(logFile, "withdrawn sid="));

    const std::string va2 = rcCreateModule("view_a_v2", "va_2");
    CHECK(!va2.empty());
    CHECK(rcStartModule("view_a_v2", va2).code == LOGOS_OK);
    CHECK(waitForLogContains(logFile, "mod=view_a_v2 inst=" + va2 + " title=ViewA_v2 acquired=1"));
    const auto pidsVa2 = extractPidsForToken(readText(logFile), "mod=view_a_v2 inst=" + va2);
    CHECK(!pidsVa2.empty() && pidsVa2.front() == pidP1);

    // =========================================================================
    // Scenario 4: Independent release of View B + orderly stop of all members ->
    //             PID P1 exits cleanly without hanging!
    // =========================================================================
    CHECK(rcStopModule("view_b", vb1).code == LOGOS_OK);
    CHECK(rcGetSummary(emb1).state == "ready");
    CHECK(rcGetSummary(va2).state == "ready");

    CHECK(rcStopModule("view_a_v2", va2).code == LOGOS_OK);
    CHECK(rcStopModule("mock_embedder", emb1).code == LOGOS_OK);
    CHECK(waitForLogContains(logFile, "embedder_destroy ok=1"));
    CHECK(waitPidDead(pidP1, 5000));

    // =========================================================================
    // Scenario 5: Short stop deadline (`2000 ms`) & shared fate -> rogue view
    //             blocks Qt main thread -> Runtime kills group PID P2, peers
    //             record `host-terminated`, and recovery spawns fresh PID P3!
    // =========================================================================
    const std::string emb2 = rcCreateModule("mock_embedder", "emb_2");
    const std::string vc2 = rcCreateModule("view_c", "vc_2");
    const std::string vhang = rcCreateModule("view_hang", "vh_1");
    CHECK(!emb2.empty() && !vc2.empty() && !vhang.empty());

    CHECK(rcStartModule("mock_embedder", emb2).code == LOGOS_OK);
    CHECK(rcStartModule("view_c", vc2).code == LOGOS_OK);
    CHECK(waitForLogContains(logFile, "mod=view_c inst=" + vc2 + " title=ViewC acquired=1"));
    const auto pidsVc2 = extractPidsForToken(readText(logFile), "mod=view_c inst=" + vc2);
    CHECK(!pidsVc2.empty());
    const long pidP2 = pidsVc2.back();
    CHECK(pidP2 != pidP1);

    CHECK(rcStartModule("view_hang", vhang).code == LOGOS_OK);
    // Wait for view_hang's 150 ms Timer to enter `while (true) {}` and freeze Qt's GUI thread.
    std::this_thread::sleep_for(std::chrono::milliseconds(350));

    const auto stopBegin = std::chrono::steady_clock::now();
    (void)rcStopModule("view_hang", vhang);
    CHECK(waitPidDead(pidP2, 6000));
    const auto stopMs
        = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopBegin).count();
    // Bounded by short stop deadline (2 s + small kill/reap overhead, well under 8 s).
    CHECK(stopMs >= 1500 && stopMs < 8000);

    // Shared fate: surviving peers in PID P2 MUST record `error` + `host-terminated`!
    const ExecSummary sEmb2After = waitForSummaryState(emb2, "error", 5000);
    const ExecSummary sVc2After = waitForSummaryState(vc2, "error", 5000);
    if (sEmb2After.state != "error" || sEmb2After.failure != "host-terminated") {
        std::fprintf(stderr, "emb2 summary after kill: ok=%d state=%s failure=%s\n", int(sEmb2After.ok),
            sEmb2After.state.c_str(), sEmb2After.failure.c_str());
    }
    if (sVc2After.state != "error" || sVc2After.failure != "host-terminated") {
        std::fprintf(stderr, "vc2 summary after kill: ok=%d state=%s failure=%s\n", int(sVc2After.ok),
            sVc2After.state.c_str(), sVc2After.failure.c_str());
    }
    CHECK(sEmb2After.state == "error" && sEmb2After.failure == "host-terminated");
    CHECK(sVc2After.state == "error" && sVc2After.failure == "host-terminated");

    // Recovery: starting fresh instances launches a new `lcn-qt-host --group` PID P3 != P2!
    const std::string emb3 = rcCreateModule("mock_embedder", "emb_3");
    const std::string vc3 = rcCreateModule("view_c", "vc_3");
    CHECK(rcStartModule("mock_embedder", emb3).code == LOGOS_OK);
    CHECK(rcStartModule("view_c", vc3).code == LOGOS_OK);
    CHECK(waitForLogContains(logFile, "mod=view_c inst=" + vc3 + " title=ViewC acquired=1"));
    const auto pidsVc3 = extractPidsForToken(readText(logFile), "mod=view_c inst=" + vc3);
    CHECK(!pidsVc3.empty());
    const long pidP3 = pidsVc3.back();
    CHECK(pidP3 != pidP2 && pidP3 != pidP1);

    // Orderly final stop & Runtime shutdown.
    CHECK(rcStopModule("view_c", vc3).code == LOGOS_OK);
    CHECK(rcStopModule("mock_embedder", emb3).code == LOGOS_OK);
    CHECK(waitPidDead(pidP3, 5000));

    CHECK(logos_runtime_request_shutdown(rt).code == LOGOS_OK);
    CHECK(logos_runtime_wait_for_shutdown(rt).code == LOGOS_OK);
    CHECK(logos_runtime_destroy(rt).code == LOGOS_OK);

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_qt_host_shared_core_e2e: %d failure(s)\nEvent log:\n%s\n", g_failures,
            readText(logFile).c_str());
        return 1;
    }

    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    std::printf(
        "tst_qt_host_shared_core_e2e: all checks passed (P1=%ld, P2=%ld [killed at %lldms short stop deadline], P3=%ld)\n",
        pidP1, pidP2, static_cast<long long>(stopMs), pidP3);
    return 0;
}
