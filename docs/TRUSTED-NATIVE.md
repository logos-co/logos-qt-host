# The before-load check and the trusted-native list

`liblcn_stubcheck` (`check/include/lcn/stubcheck.h`) answers the Qt host's question before a member's
library is mapped: may this be loaded? [G1152]

**The Qt host's process loads only two kinds of native code:**
- **view stubs.** These are the bytes `liblcn_viewstub` writes for the module's name (docs/STUB-FORMAT.md).
  They hold no code of the view's: the view is QML, and the stub forwards to the host's own adapter.
- **the publisher's own native code**, named on the trusted-native list that ships with the host.

Anything else is refused before any of its code runs. A third party's native module runs in a plain
host program, never in the Qt host.

## 1. Where the list is [G1153]

The list is the file `trusted-native.list`. It is found from the host program's own location:

| Platform | The program's path | The list |
|---|---|---|
| macOS | `_NSGetExecutablePath`, then `realpath` | inside a bundle (`X.app/Contents/MacOS/<program>`): `X.app/Contents/Resources/trusted-native.list`. Otherwise beside the program. |
| Linux | `realpath("/proc/self/exe")` | beside the program |
| Windows | `GetModuleFileNameW(NULL)`, not resolved | beside the program as it was started |

**Never from anywhere else.**
- The list is never taken from `argv[0]`, arguments, the environment, the daemon's configuration or the
  package being loaded.
- The shipped library has no function that takes a path.
- The test build (`LCN_STUBCHECK_TESTING`, `liblcn_stubcheck_testing`) adds `lcn_tn_load_path` and
  `lcn_tn_parse`. A check holds the shipped library to having neither.

**Links.**
- On macOS and Linux, a link to the program is resolved first, so the program's real folder decides, not the
  link's. On Windows the path is the one the program was started by; a link to it is not resolved.
- On macOS and Linux, a link in the list's own place is followed: the program's folder is the publisher's install,
  as writable as the program itself. A link to nothing there is an error, not a missing list.
- On Windows (`P6-C2`, `G1317`), `trusted-native.list` and `embedder-module` are opened with
  `CreateFileW(..., FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS)` and inspected via
  `GetFileInformationByHandleEx(FileBasicInfo)`: any NTFS symlink or directory junction
  (`FILE_ATTRIBUTE_REPARSE_POINT`, including dangling links) and any directory (`FILE_ATTRIBUTE_DIRECTORY`) is
  refused fail-closed as `not a regular file`.

**When it is read, and failures.**
- `lcn_tn_load_beside_program` reads the list once, at the host's start. The loaded list never changes.
- **A missing file is an empty list:** only stubs load.
- **Any other failure stops the host:** an unreadable file, a link to nothing, a file that is not a regular
  file of at most 1 MiB (a folder or a FIFO in its place), or a malformed list. Loading stubs only, as if the list
  were empty, would hide a broken install.
- The file is opened without blocking (a FIFO cannot stall the start) and checked with `fstat` before
  it is read.

## 2. Its syntax [G1154]

The list is ASCII text, one entry per line, every line ended by LF:

```
# Comments start with # in the first column; empty lines are allowed.
wallet_native 3f1c...64 lowercase hex digits...9a
logos_core_ui 0b77...
```

**Entries.** An entry is `<module> SP <digest>`:
- `<module>` is a runtime module name (RUNTIME l.284-285). Names starting `logos_` are allowed: the list
  is the publisher's, and its system modules are among what it names (INTERFACE l.252).
- `<digest>` is the BLAKE3-256 of the library's whole file, as 64 lowercase hex digits. It is the
  digest the Loader checks (`logos.hash-suite.blake3-256`).
- A module may appear with several digests: one per version shipped or per platform.

**Refused, so the whole list fails, with the line number in the reason:**
- CR, a tab, or any other control byte;
- a byte above 0x7e;
- a NUL;
- leading, trailing or doubled spaces;
- upper-case hex, or any other digest length;
- a name that is not valid;
- a repeated entry;
- a last line with no LF;
- more than 4096 entries, or more than 1 MiB.

There is one spelling per entry, so two lists with the same entries compare equal line by line.

## 3. The check [G1152]

`lcn_sc_check(list, module, hash_suite, digest, digest_len, &kind, reason, reasonlen)` returns 0 (load it)
when either of these holds:
1. `module` is a valid non-system module name, and `digest` is the BLAKE3-256 of the stub the emitter
   writes for that name, in a stub format this build knows (format 1 today), for this platform.
   `kind` is `LCN_SC_STUB`.
2. `(module, digest)` is on the list. `kind` is `LCN_SC_TRUSTED_NATIVE`.

**Refusals.** Anything else is refused (non-zero) with a reason. Only `logos.hash-suite.blake3-256` with
32 bytes is accepted. The reason reads:

```
<module>: digest <d> is not on the trusted-native list (<N> entries) and is not a view stub (format 1 for <platform> is <w>)
```

- **The entry count** tells a missing list (0 entries) from an old digest.
- **The stub digests that would have passed come last.** They show at once whether a stub was stripped, signed
  or made for another version. They grow with each format a build knows, and the Runtime clips the whole
  message to 512 bytes, so the end is the part to lose.
- **If the emitter fails** (out of memory), its reason takes the stub digest's place, and the answer is still a
  refusal.

**What it compares.**
- **It compares digests, not files.** The bytes the kit maps are the bytes the Loader checked against
  the same digest (core's docs/HOST-PROGRAM.md §6.1; LOADER l.212-215), so the check reads no file and
  ignores the hook's `path`.
- **A stub's digest is computed, not stored.** There is no list of view digests to keep current:
  installing a view adds nothing to the host. Emitting a stub takes microseconds, once per load.
- **Another platform's stub is refused,** and so is another name's stub.

**The kit's hook.**
- The host program calls `lcn_sc_check` from its own `before_load` hook. The library has no function of the
  hook's shape: the kit has one `host_data` for every hook, and the Qt host's is its own structure (it also
  has `run_on_main`), so a `void *` hook taking the list would invite a wrong cast.
- The host's wrapper keeps a compile-time assignment to the kit's `lcn_member_before_load_fn`, so a change to
  the hook breaks its build.
- The host program must have this hook: its library path reaches the adapter that stubs forward to
  (HOST-PROGRAM.md §6.1).

**Threads.** Every function may be called from several threads at once. The emitter keeps no state,
and a loaded list is never written.

## 3.1 Distinct modules and beside-program `embedder-module` [G1222]

In Form B (`lcn-qt-host --group`), the host selects at most one trusted-native module for the embedder role:
- `lcn_tn_distinct_modules(list, &sole_module)` counts the distinct module names on `trusted-native.list` (a single module listed with multiple version/platform digests counts as `1`).
- `lcn_em_load_beside_program(out_module, cap, reason, reasonlen)` reads an optional `embedder-module` file from the same beside-program location as `trusted-native.list` (§1, `G1153`), using the same `O_NONBLOCK` + `fstat` regular-file + dangling-symlink-refusal discipline (`<= 256` bytes, ASCII, LF-terminated, `#` comments and blank lines allowed, no trailing spaces, single valid module name).
- A missing `embedder-module` returns `0` (not present): the host falls back to the sole distinct module on `trusted-native.list` if `lcn_tn_distinct_modules(list) == 1`. A malformed, unreadable, oversized, or dangling-symlink `embedder-module` returns `-1` and stops the host fail-closed (exit `70`).
- Test-only helpers `lcn_em_load_path` and `lcn_em_parse` exist only under `#ifdef LCN_STUBCHECK_TESTING` and are verified absent from shipped `liblcn_stubcheck.a`.

## 4. How it is checked

| Check | What |
|---|---|
| `sc-units` | The syntax, accepted and refused, case by case. The limits. The answers, and the reason's words and order, with a short buffer too. 8 threads at once. |
| `stubcheck` | The list's names against logos-sdk-common's `checkModuleName(name, system = true)`, through the same 5,510 candidates as the emitter's name test. The check on emitted stubs and a real library, listed and unlisted, each refusal an exit of 1 with an answer. Other platforms' stubs. The shipped library's symbols. |
| `beside` | The shipped library from a copied program: a missing list, a valid one, a link to the program from elsewhere, a malformed list, a folder, a FIFO, a file over 1 MiB, a link in the list's place, a link to nothing, and a file the program cannot read. Each case runs with arguments and an environment that name a decoy list. On macOS the bundle rule too. |
| `sanitizers` | The units, the name tests, the check, malformed lists through the file loader (each must answer, with no sanitizer report) and the loader under ASan and UBSan (Linux x86-64). |
| `fuzz` | libFuzzer on the parser and the check for 60 seconds (Linux x86-64). |
| `tidy` | clang-tidy on the library code, as errors (Linux). |
| W1 bundle | `sc-units`, the check on Windows stubs and `plain.dll`, and the `beside` cases on Windows 11 (`run-w1.ps1`): a missing list, a valid one, CRLF, a folder, a file over 1 MiB, an NTFS directory junction (unprivileged), and symlink / dangling-symlink refusal (`P6-C2`, all rejected fail-closed as `not a regular file`). |
