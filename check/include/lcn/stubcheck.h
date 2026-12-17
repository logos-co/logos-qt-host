/* lcn/stubcheck.h: the before-load check and the trusted-native list [G1152-G1154].
 *
 * Before a member's library is mapped, the Qt host asks: may this be loaded? Yes when the accepted
 * digest is the digest of the view stub that the emitter (lcn/viewstub.h) writes for the module's
 * name, in a stub format this build knows for its own platform; or when the (module, digest) pair is
 * on the trusted-native list. Anything else is refused, with a reason.
 *
 * The answer has the direction of the kit's before-load hook (core's docs/HOST-PROGRAM.md §6.1):
 * 0 means "load it". docs/TRUSTED-NATIVE.md describes the list. Every function is safe to call from
 * several threads at once; a loaded list never changes. */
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

/* 0: `module` may be loaded, and `*kind` (may be NULL) says why. Non-zero: refused, with the reason
 * in `reason` (NUL-terminated, at most `reasonlen` bytes; a long reason is cut). `list` may be NULL
 * (an empty list). Only LCN_SC_HASH_SUITE with 32 bytes is accepted. The library's path is not
 * read: the bytes the kit maps are the bytes the Loader checked against the same digest. */
int lcn_sc_check(const lcn_tn_list *list, const char *module, const char *hash_suite, const uint8_t *digest,
                 size_t digest_len, lcn_sc_kind *kind, char *reason, size_t reasonlen);

/* The kit's before-load hook, for a host program whose hooks' `host_data` is the list itself
 * (core's docs/HOST-PROGRAM.md §6.1, `lcn_member_before_load_fn`). A host program with its own
 * host_data calls lcn_sc_check from its own hook instead. */
int lcn_sc_before_load(void *host_data, const char *module, const char *hash_suite, const uint8_t *digest,
                       size_t digest_len, const char *path, char *reason, size_t reason_cap);

#ifdef LCN_STUBCHECK_TESTING
/* Only in the test build (liblcn_stubcheck_testing): a list from a path, or from bytes. The shipped
 * library has no way to take the list from anywhere but beside the program. */
int lcn_tn_load_path(const char *path, lcn_tn_list **out, char *err, size_t errlen);
int lcn_tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen);
#endif

#ifdef __cplusplus
}
#endif

#endif
