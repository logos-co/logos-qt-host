// tst_embedder_policy.cpp: unit tests for G1222 protected Form B embedder-role selection
// (`EmbedderPolicy`, `lcn_tn_distinct_modules`, `lcn_em_parse`, `lcn_em_load_path`)
// [G1222, Q4-C4, NC-Q4-2].

#include "EmbedderPolicy.hpp"

#include <lcn/stubcheck.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#if defined(_WIN32)
#include <process.h>
#else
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
        std::fprintf(stderr, "FAIL [tst_embedder_policy.cpp:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

constexpr char kHexA[] = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
constexpr char kHexB[] = "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100";

lcn_tn_list* parseList(const std::string& text)
{
    lcn_tn_list* list = nullptr;
    char err[256] = "";
    const int rc = lcn_tn_parse(text.data(), text.size(), &list, err, sizeof(err));
    CHECK(rc == 0);
    return list;
}

}  // namespace

int main()
{
    using lcn::qt_host::EmbedderPolicy;

    // 1. Missing `embedder-module` + empty/null `trusted-native.list` -> always refused.
    {
        EmbedderPolicy pol;
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, nullptr));
        lcn_tn_list* empty = parseList("");
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, empty));
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_STUB, empty));
        lcn_tn_free(empty);
    }

    // 2. Missing `embedder-module` + 1-module, 1-digest `trusted-native.list` -> sole module allowed,
    //    other module refused, `LCN_SC_STUB` ALWAYS refused [G1222, NC-Q4-2].
    {
        EmbedderPolicy pol;
        lcn_tn_list* one = parseList(std::string("shell_ui ") + kHexA + "\n");
        const char* sole = nullptr;
        CHECK(lcn_tn_distinct_modules(one, &sole) == 1u);
        CHECK(sole != nullptr && std::strcmp(sole, "shell_ui") == 0);
        CHECK(pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, one));
        CHECK(!pol.isAuthorized("other_native", LCN_SC_TRUSTED_NATIVE, one));
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_STUB, one));
        CHECK(!pol.isAuthorized("shell_ui", -1, one));
        lcn_tn_free(one);
    }

    // 3. [Q4-C4] Missing `embedder-module` + 1-module, 2-digest `trusted-native.list` (rolling
    //    versions for the same sole module) -> sole module MUST be authorized!
    {
        EmbedderPolicy pol;
        lcn_tn_list* twoDigests
            = parseList(std::string("shell_ui ") + kHexA + "\nshell_ui " + kHexB + "\n");
        CHECK(lcn_tn_count(twoDigests) == 2u);
        const char* sole = nullptr;
        CHECK(lcn_tn_distinct_modules(twoDigests, &sole) == 1u);
        CHECK(sole != nullptr && std::strcmp(sole, "shell_ui") == 0);
        CHECK(pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, twoDigests));
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_STUB, twoDigests));
        lcn_tn_free(twoDigests);
    }

    // 4. Missing `embedder-module` + 2 distinct modules in `trusted-native.list` -> BOTH refused
    //    (fail closed so sibling trusted-native modules cannot race to hijack embedder role!).
    {
        EmbedderPolicy pol;
        lcn_tn_list* twoMods
            = parseList(std::string("shell_ui ") + kHexA + "\nhelper_native " + kHexB + "\n");
        const char* sole = "sentinel";
        CHECK(lcn_tn_distinct_modules(twoMods, &sole) == 2u);
        CHECK(sole == nullptr);
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, twoMods));
        CHECK(!pol.isAuthorized("helper_native", LCN_SC_TRUSTED_NATIVE, twoMods));
        lcn_tn_free(twoMods);
    }

    // 5. Explicit `embedder-module` + 2 distinct modules -> ONLY named trusted-native module
    //    authorized; sibling trusted-native and `LCN_SC_STUB` refused.
    {
        EmbedderPolicy pol;
        pol.configuredModule = "shell_ui";
        lcn_tn_list* twoMods
            = parseList(std::string("shell_ui ") + kHexA + "\nhelper_native " + kHexB + "\n");
        CHECK(pol.isAuthorized("shell_ui", LCN_SC_TRUSTED_NATIVE, twoMods));
        CHECK(!pol.isAuthorized("helper_native", LCN_SC_TRUSTED_NATIVE, twoMods));
        CHECK(!pol.isAuthorized("shell_ui", LCN_SC_STUB, twoMods));
        lcn_tn_free(twoMods);
    }

    // 6. Filesystem tests via `lcn_em_load_path`: missing (0), valid with comments/blank lines (1),
    //    malformed (-1), FIFO (-1 non-blocking!), directory (-1), oversized >256B (-1), symlink/junction
    //    handling (POSIX G1153 vs Windows P6-C2 reparse-point refusal), decoy env var ignored.
    {
#if defined(_WIN32)
        const fs::path base = fs::temp_directory_path() / ("lcn_em_pol_" + std::to_string(::_getpid()));
        std::error_code rmEc;
        fs::remove_all(base, rmEc);
        fs::create_directories(base);
        const fs::path root = fs::canonical(base);
        ::_putenv_s("EMBEDDER_MODULE", "spoofed_env_mod");
#else
        char tmpl[] = "/tmp/lcn_em_pol_XXXXXX";
        char* rawTmp = ::mkdtemp(tmpl);
        CHECK(rawTmp != nullptr);
        if (rawTmp != nullptr) {
            const fs::path root = fs::canonical(rawTmp);
            ::setenv("EMBEDDER_MODULE", "spoofed_env_mod", 1);
#endif

            char mod[65] = "";
            char err[256] = "";
            // Missing -> 0
            CHECK(lcn_em_load_path((root / "missing").string().c_str(), mod, sizeof(mod), err, sizeof(err)) == 0);
            CHECK(mod[0] == '\0');

            // Valid with comments and blank lines -> 1
            const fs::path validPath = root / "valid";
            {
                std::ofstream os(validPath, std::ios::binary | std::ios::trunc);
                os << "# Publisher-owned embedder module\n\nlogos_shell_ui\n# end\n";
            }
            CHECK(lcn_em_load_path(validPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == 1);
            CHECK(std::strcmp(mod, "logos_shell_ui") == 0);

#if defined(_WIN32)
            // [P6-C2] Windows refuses NTFS junctions & symlinks (`FILE_ATTRIBUTE_REPARSE_POINT`).
            const fs::path juncTarget = root / "junc_target";
            fs::create_directories(juncTarget);
            const fs::path juncPath = root / "junc_em";
            const std::string mkJunc
                = "cmd /c mklink /J \"" + juncPath.string() + "\" \"" + juncTarget.string() + "\" >NUL 2>&1";
            CHECK(std::system(mkJunc.c_str()) == 0);
            err[0] = '\0';
            CHECK(lcn_em_load_path(juncPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
            CHECK(std::strstr(err, "not a regular file") != nullptr);

            const fs::path linkPath = root / "link_refused";
            std::error_code symEc;
            fs::create_symlink(validPath, linkPath, symEc);
            if (!symEc) {
                err[0] = '\0';
                CHECK(lcn_em_load_path(linkPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
                CHECK(std::strstr(err, "not a regular file") != nullptr);
            }
#else
            // Symlink to valid file -> followed (G1153)
            const fs::path linkPath = root / "link_ok";
            fs::create_symlink(validPath, linkPath);
            CHECK(lcn_em_load_path(linkPath.c_str(), mod, sizeof(mod), err, sizeof(err)) == 1);
            CHECK(std::strcmp(mod, "logos_shell_ui") == 0);

            // Dangling symlink -> error (-1, "a link to nothing")
            const fs::path danglingPath = root / "dangling";
            fs::create_symlink(root / "does_not_exist", danglingPath);
            err[0] = '\0';
            CHECK(lcn_em_load_path(danglingPath.c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
            CHECK(std::strstr(err, "link to nothing") != nullptr);
#endif

            // Directory -> error (-1)
            const fs::path dirPath = root / "subdir";
            fs::create_directories(dirPath);
            err[0] = '\0';
            CHECK(lcn_em_load_path(dirPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
            CHECK(std::strstr(err, "not a regular file") != nullptr);

#if !defined(_WIN32)
            // FIFO -> error (-1, MUST NOT block!)
            const fs::path fifoPath = root / "fifo_em";
            CHECK(::mkfifo(fifoPath.c_str(), 0600) == 0);
            err[0] = '\0';
            CHECK(lcn_em_load_path(fifoPath.c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
            CHECK(std::strstr(err, "not a regular file") != nullptr);
#endif

            // Oversized (> 256 bytes) -> error (-1)
            const fs::path bigPath = root / "oversized";
            {
                std::ofstream os(bigPath, std::ios::binary | std::ios::trunc);
                os << "# " << std::string(260, 'x') << "\nshell_ui\n";
            }
            err[0] = '\0';
            CHECK(lcn_em_load_path(bigPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);

            // Malformed (CRLF, missing LF, two modules, trailing space)
            for (const char* bad : {"shell_ui", "shell_ui\r\n", "shell_ui \n", "a\nb\n", "# only\n"}) {
                const fs::path badPath = root / "bad";
                {
                    std::ofstream os(badPath, std::ios::binary | std::ios::trunc);
                    os << bad;
                }
                err[0] = '\0';
                CHECK(lcn_em_load_path(badPath.string().c_str(), mod, sizeof(mod), err, sizeof(err)) == -1);
                CHECK(err[0] != '\0');
            }

            std::error_code ec;
            fs::remove_all(root, ec);
#if !defined(_WIN32)
        }
#endif
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "tst_embedder_policy: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("tst_embedder_policy: all checks passed\n");
    return 0;
}
