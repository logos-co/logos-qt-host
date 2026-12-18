/* lcn/stubcheck.h: the before-load check and the trusted-native list [G1152-G1154].
 *
 * Before a member's library is mapped, the Qt host asks: may this be loaded? Yes when the accepted
 * digest is the digest of the view stub that the emitter (lcn/viewstub.h) writes for the module's
 * name, in a stub format this build knows for its own platform; or when the (module, digest) pair is
 * on the trusted-native list. Anything else is refused, with a reason.
 *
 * The answer has the direction of the kit's before-load hook (core's docs/HOST-PROGRAM.md §6.1):
 * 0 means "load it". The host program calls lcn_sc_check from its own hook, whose host_data is its
 * own (the kit has one host_data for every hook). docs/TRUSTED-NATIVE.md describes the list. Every function
 * is safe to call from several threads at once; a loaded list never changes. */
#ifndef LCN_STUBCHECK_H
#define LCN_STUBCHECK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The only hash suite accepted: the Loader's artifact digest (the specs' name). */
#define LCN_SC_HASH_SUITE "logos.hash-suite.blake3-256"

/* The list's file name, and its limits. */
#define LCN_TN_FILE_NAME "trusted-native.list"
#define LCN_TN_MAX_BYTES (1024u * 1024u)
#define LCN_TN_MAX_ENTRIES 4096u

/* Optional protected Form B embedder-module file name and size limit [G1222]. */
#define LCN_EM_FILE_NAME "embedder-module"
#define LCN_EM_MAX_BYTES 256u

typedef struct lcn_tn_list lcn_tn_list;

typedef enum { LCN_SC_STUB = 1, LCN_SC_TRUSTED_NATIVE = 2 } lcn_sc_kind;

/* Finds the list from the program's own location and reads it once (docs/TRUSTED-NATIVE.md §1):
 * in a macOS bundle `X.app/Contents/Resources/trusted-native.list`, otherwise `trusted-native.list`
 * in the program's own folder. Never from arguments, the environment or any configuration.
 * 0 with `*out` set (a missing file is an empty list); -1 when the file cannot be read or is not a
 * valid list, with the reason in `err`. The host must not start then. */
int lcn_tn_load_beside_program(lcn_tn_list **out, char *err, size_t errlen);

void lcn_tn_free(lcn_tn_list *list);

/* The number of entries. */
size_t lcn_tn_count(const lcn_tn_list *list);

/* Returns the number of distinct module names in `list` [G1222]:
 * - 0 when `list` is NULL or empty (`*sole_module_out = NULL`),
 * - 1 when every entry in `list` names the same module (`*sole_module_out` receives a borrowed
 *   NUL-terminated string valid for the lifetime of `list`),
 * - >= 2 when two or more distinct module names appear (`*sole_module_out = NULL`).
 * `sole_module_out` may be NULL. */
size_t lcn_tn_distinct_modules(const lcn_tn_list *list, const char **sole_module_out);

/* Finds optional `embedder-module` beside the program under the exact `G1153` location & open rules
 * (`X.app/Contents/Resources/embedder-module` in a macOS bundle, beside the program elsewhere —
 * never from arguments, the environment, or configuration) [G1222].
 * Syntax (`G1154`-aligned): printable ASCII + LF, blank lines and `#` comment lines allowed,
 * requiring exactly one valid runtime module name (system names allowed) when present.
 * Returns:
 * - 1 when present and valid (`module_out` NUL-terminated; `module_cap >= 65`),
 * - 0 when absent (`module_out[0] = '\0'`),
 * - -1 when unreadable, dangling symlink, non-regular/oversized, or malformed (`err` set). */
int lcn_em_load_beside_program(char *module_out, size_t module_cap, char *err, size_t errlen);

/* 0: `module` may be loaded, and `*kind` (may be NULL) says why. Non-zero: refused, with the reason
 * in `reason` (NUL-terminated, at most `reasonlen` bytes; a long reason is cut). `list` may be NULL
 * (an empty list). Only LCN_SC_HASH_SUITE with 32 bytes is accepted. The library's path is not
 * read: the bytes the kit maps are the bytes the Loader checked against the same digest. */
int lcn_sc_check(const lcn_tn_list *list, const char *module, const char *hash_suite, const uint8_t *digest,
                 size_t digest_len, lcn_sc_kind *kind, char *reason, size_t reasonlen);

#ifdef LCN_STUBCHECK_TESTING
/* Only in the test build (liblcn_stubcheck_testing): a list or embedder-module from a path or bytes.
 * The shipped library has no way to take either file from anywhere but beside the program. */
int lcn_tn_load_path(const char *path, lcn_tn_list **out, char *err, size_t errlen);
int lcn_tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen);
int lcn_em_load_path(const char *path, char *module_out, size_t module_cap, char *err, size_t errlen);
int lcn_em_parse(const char *bytes, size_t len, char *module_out, size_t module_cap, char *err,
                 size_t errlen);
#endif

#ifdef __cplusplus
}
#endif

#endif
