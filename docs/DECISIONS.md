# Decisions

This repository's rows of the decisions ledger. Planning copies them into core's `docs/DECISIONS.md`, as for
every repository. Labels:
- `[SPEC X l.n]`: the spec mandates the choice (logos-lips `91b1e4cd`, originally cited by line at `6cac8335`);
- `[Gn]`: a recorded decision;
- `IMPL`: this repository's default.

The step is I219 (Q1, `qt-host-repo`); its rows are G1140-G1169 (G1168 and G1169 unused).

### G1140: The repository, local and cheap to rename
- **Kind:** IMPL · **Specs:** none.
- **Decision:**
  - A new repository for the Qt pieces between Logos Core and Basecamp, because core, the SDKs and logosd hold
    no Qt code (D32).
  - It is local only until the owner answers Q-D (its name and home). With Q-D's answer comes a Nix cache for
    its CI: on release-26.11 the two cross compilers were not on cache.nixos.org on 2026-12-16 (nixpkgs has Hydra
    jobs for both, so that may change), and building them takes longer than a 60-minute CI job (G1158).
  - The libraries and commands are named `lcn_*`, not after the repository. The repository's name appears only
    in `flake.nix`'s description, `README.md`, `RELEASING.md`, the CMake project name and the CI file.
    RELEASING.md lists those places, so a rename is one commit.
  - CMake, driven by Nix. The C libraries need nothing but a C11 compiler.
- **Status:** built.

### G1141: Releases name their core revision; released vectors only grow
- **Kind:** IMPL · **Specs:** none.
- **Decision:**
  - The first release is v0.1.0. Tags are `vX.Y.Z`, signed, and made only with the owner's yes.
  - Each release names the core revision it was built with. `tools/release-info` prints it from `flake.lock`
    (read from data, never typed), and RELEASING.md requires it in the tag message and the CHANGELOG entry.
  - At a release, `tools/regen-vectors --release` adds the vectors to `tests/vectors/released/format1.txt`, a
    file that is only ever added to. A check holds the emitter to every line in it, under the format the file's
    name gives (`format<N>.txt`).
  - **The released platforms are darwin-arm64, linux-x86_64 and linux-aarch64** (Fable). windows-x86_64 waits
    until Smart App Control has been tested (G1155): a signature would change a stub's bytes and the check would
    refuse it, and nothing loads a Windows stub before the kit is published there. Adding it later changes no
    other platform's bytes. Freezing it now would cost a format 2 for Windows if SAC forces a change.
  - The default package holds the libraries, the headers, the command and the licences (BLAKE3's included);
    the test programs, whose test adapter has the real adapter's name, are `lcn-qt-host-tests`.
- **Status:** built; no release yet.

### G1142: `hostPkgs`, one nixpkgs for the Qt host's process
- **Kind:** IMPL (plan §6) · **Specs:** none.
- **Decision:**
  - `nix/host-pkgs.nix` gives one nixpkgs per system, with its Windows cross set (`pkgsCross.mingw-ucrt-x86_64`,
    G1158).
  - Everything that goes into the Qt host's process takes its packages from there: the check library now; the
    adapter, the host program and the guard library later.
  - The flake exports it (`lib.hostPkgsFor`, `legacyPackages.<system>.hostPkgs`). Basecamp's shell library and
    the port take Qt only from there.
  - `nixpkgs` is this repository's own pin (G1158). Until then it followed logos-sdk-common's, with Qt 6.10.2.
- **Status:** built; Qt is not used yet.

### G1143: One emitter, in C, with a C interface
- **Kind:** IMPL (Fable agrees) · **Specs:** none.
- **Decision:**
  - `liblcn_viewstub` is the only stub emitter. The Qt host's before-load check, the view kit (through the
    `lcn-viewstub` command) and Basecamp's installer all use it.
  - It is C11 because every consumer is C or C++: no runtime, allocator or exception crosses the boundary, it
    builds with the host's own compiler, and the BLAKE3 the Loader uses is the same C code (logos-sdk-common's
    vendored copy, portable files only).
  - The cost is a second copy of the name rules (RUNTIME l.284-285, INTERFACE l.252) and of the module
    projection (INTERFACE l.666-670). An exhaustive test holds the copy to common's (G1157).
  - It moves here from the spike's Nim (`viewstub.nim` on core's `spike/qt-host-group`), not into core.
- **Status:** built.

### G1144: Format 1, common to every platform
- **Kind:** `[SPEC INTERFACE l.1516-1520, l.1614-1636]`, `[SPEC RUNTIME l.284-285]`, `[SPEC INTERFACE l.252]`,
  IMPL for the rest · **Specs:** INTERFACE §4.5, RUNTIME §1.3.
- **Decision:** `docs/STUB-FORMAT.md` §1:
  - The input is a valid runtime module name that is not `logos_…`.
  - The stub exports exactly the three identity and lifecycle symbols, and no `_MODULE_apply_configuration`.
  - `init` and `destroy` forward to the adapter, with the name in the next argument register.
  - The adapter is imported by name and bound eagerly.
  - The import slots are read-only after the load.
  - The bytes depend only on the name, the format and the platform.
  - The digest is BLAKE3-256 of the whole file.
- **Status:** built; checked on every platform (STUB-FORMAT.md §7).

### G1145: Format 1, darwin-arm64
- **Kind:** IMPL ([G1108], the spike's layout) · **Specs:** none.
- **Decision:** the spike's Mach-O layout, byte for byte (STUB-FORMAT.md §2). The C port gives the spike's four
  recorded digests for the names still valid (`spike_shell`, `spike_view`, `spike_block`, `a__b_`). The fifth
  was for a 128-character name, which is now refused.
- **Status:** built; `codesign --verify --strict` holds; loaded by a host with no `LC_RPATH`, plain and hardened.

### G1146: The adapter's two entry points are part of format 1
- **Kind:** IMPL (Fable) · **Specs:** INTERFACE l.1616-1634.
- **Decision:**
  - The two entry points are `lcn_qml_adapter_init(input, out_context, module)` and
    `lcn_qml_adapter_destroy(context, module)`, declared in `include/lcn/qml_adapter.h`.
  - Their library names are `liblcn_qml_adapter.dylib` (`@rpath/`), `liblcn_qml_adapter.so` and
    `lcn_qml_adapter.dll`.
  - They are kept for as long as any host accepts format 1.
- **Status:** declared; the real adapter is Q2's.

### G1147: Format 1, linux-x86_64
- **Kind:** IMPL · **Specs:** none.
- **Decision:** an ELF64 `ET_DYN` with 4 KiB alignment (STUB-FORMAT.md §3):
  - Program headers: an RX and an RW `PT_LOAD`, `PT_DYNAMIC`, `PT_NOTE` with `PT_GNU_PROPERTY`, a non-executable
    `PT_GNU_STACK`, and a `PT_GNU_RELRO` that ends on a page boundary inside the RW segment's memory.
  - Dynamic entries: `DT_HASH`, two `GLOB_DAT` relocations, `BIND_NOW` and `NOW`, no run path.
  - Section headers are kept for the tools.
- **Status:** built; `eu-elflint --gnu-ld` clean; glibc's loader.

### G1148: Format 1, linux-aarch64
- **Kind:** IMPL (Fable: 64 KiB) · **Specs:** none.
- **Decision:** as G1147, with these differences:
  - **`p_align` 64 KiB**, and RELRO ending on a 64 KiB boundary, so code and data never share a page on 16 or
    64 KiB kernels.
  - `R_AARCH64_GLOB_DAT` relocations.
  - Entries start with `bti c`; the jumps go through `x16`.
- **Status:** built.
  - Tested under glibc's loader, in `qemu-aarch64 -cpu max` with BTI enforced. A native run is CI only
    (`ubuntu-24.04-arm`), once the repository is pushed.
  - **Kernels with 16 KiB pages (such as Asahi Linux's) and 64 KiB pages: not run, checked by structure only.**
    The `elf-structure` check holds `p_align` 0x10000 and RELRO ending on a 64 KiB boundary. qemu-user gives the
    guest the host's 4 KiB pages, and the CI runner has 4 KiB pages too.
  - A run on a real 16 or 64 KiB host would be an item of its own.

### G1149: Format 1, windows-x86_64
- **Kind:** IMPL (Fable: `RELOCS_STRIPPED` clear) · **Specs:** none.
- **Decision:** a PE32+ DLL (STUB-FORMAT.md §4):
  - No DOS program, no entry point, image base 0x180000000.
  - `EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL` with `RELOCS_STRIPPED` clear; `DYNAMIC_BASE`,
    `HIGH_ENTROPY_VA`, `NX_COMPAT`.
  - `.text` and a read-only `.rdata` holding the IAT, the imports, the sorted exports and a CETCOMPAT debug entry.
  - Zero timestamps and checksum.
  - No base relocations: no byte needs a fix-up.
- **Status:** built. W1: on Windows 11, 50 stubs sharing one preferred base loaded into one process at once, and
  the IAT is read-only after the load (G1155). `llvm-readobj` reads it.

### G1150: Marks: IBT/SHSTK, BTI/GCS, CETCOMPAT; no CFG
- **Kind:** IMPL (Fable: include them) · **Specs:** none.
- **Decision:** STUB-FORMAT.md §5. The marks are in format 1 because adding them later would make a new format.
  - Control Flow Guard is left out on purpose: it needs a load-configuration table, and only a host in CFG's
    strict mode would refuse a stub without one.
  - Mach-O carries no mark.
- **Status:** built.
  - BTI is enforced under `qemu-aarch64 -cpu max`: a call past `bti c` traps. The native aarch64 run does the
    same where the CPU has BTI.
  - x86-64 ran with a shadow stack on, under a host built with `-fcf-protection=full` and glibc's tunables.
  - IBT: by reading only. Linux does not enforce IBT for user programs, so no run has.
  - GCS: the mark is checked; no run had GCS on.
  - Windows: no run had CET on, strict or not (the test host is not marked CET-compatible). The stub never
    touches the return address.

### G1151: darwin-x86_64 is not in v0.1.0
- **Kind:** IMPL (Fable; the design session confirmed, 2026-12-16) · **Specs:** none.
- **Decision:** format 1 has no Mach-O x86-64 stub:
  - nixpkgs 26.11 (Qt 6.12) no longer supports Intel Macs, and no repository in the stack builds for them.
  - This Mac cannot run x86-64 code.
  - Adding the platform later (platform value 5) changes no other platform's bytes, so it would not be a new
    format.
- **Status:** decided: v0.1.0 has four platforms. No Rosetta 2 question arises.

### G1152: The before-load check: a computed stub digest, or the list
- **Kind:** IMPL (plan §4; Fable) · **Specs:** LOADER l.207-215, INTERFACE l.252.
- **Decision:** `lcn_sc_check` says yes when either holds (docs/TRUSTED-NATIVE.md §3):
  - the accepted digest is the BLAKE3-256 of the stub the emitter writes for the module's name, in a
    format this build knows, for its own platform;
  - the (name, digest) pair is on the trusted-native list.

  Everything else is refused, with a reason: "`<module>`: digest `<d>` is not on the trusted-native list
  (`<N>` entries) and is not a view stub (format 1 for `<platform>` is `<w>`)". The count tells a missing list
  from an old digest; the stub digests come last, where the Runtime's 512-byte clip would cut (Fable).
  - It compares digests and reads no file: the kit maps the bytes the Loader checked against the same
    digest (core's HOST-PROGRAM.md §6.1).
  - View digests are computed per load, never stored, so installing a view changes nothing in the host.
  - Only `logos.hash-suite.blake3-256` with 32 bytes is accepted.
  - It is thread-safe.
  - There is no function of the hook's shape: the kit has one `host_data` for every hook, and the Qt host's is
    its own. The host's wrapper calls `lcn_sc_check` and keeps a compile-time assignment to the kit's
    `lcn_member_before_load_fn` (Fable).
- **Status:** built as a library. The Qt host wires it in Q2, once C1's hook is merged.

### G1153: The list is found from the program's own location, only
- **Kind:** IMPL (plan §4; Fable) · **Specs:** none.
- **Decision:** the list is `trusted-native.list`. It is found as follows:
  - **On macOS**, the program's path comes from `_NSGetExecutablePath` and `realpath`. Inside an app
    bundle the list is `X.app/Contents/Resources/trusted-native.list`; outside one, it is beside the
    program.
  - **On Linux**, beside `realpath("/proc/self/exe")`.
  - **On Windows**, beside `GetModuleFileNameW(NULL)`, the path the program was started by (a link to it is not
    resolved).

  Never from arguments, the environment, the daemon's configuration or a package: the shipped library has
  no function that takes a path, and a check holds it to that. The list is read once, at the start.
  - A missing file is an empty list.
  - Anything else that fails stops the host (unreadable, a link to nothing, not a regular file of at most
    1 MiB, malformed), so a broken install is not hidden.
  - A link to the program resolves to its real folder. A link in the list's place is followed, because
    the program's folder is the publisher's.
- **Status:** built; checked on Linux, macOS (bundle and plain) and Windows.

### G1154: The list's syntax: one spelling per entry
- **Kind:** IMPL (plan §4) · **Specs:** RUNTIME l.284-285, INTERFACE l.252.
- **Decision:** ASCII lines ended by LF, each one of these:
  - empty;
  - a `#` comment;
  - `<module> SP <64 lowercase hex digits>`.

  The module may be a system name. A module may have several digests. Anything else fails the whole list,
  with the line number: CR, tabs, other control bytes, non-ASCII, extra spaces, upper-case hex, an invalid
  name, a repeated entry, a missing final LF, more than 4096 entries or 1 MiB. The names are held to
  common's `checkModuleName(system = true)` on the 5,510 candidates.
- **Status:** built; fuzzed (libFuzzer, ASan, UBSan).

### G1155: W1, what Windows 11 does with stubs
- **Kind:** evidence · **Specs:** none.
- **Decision:** the run on Windows 11 Education 26H2 (10.0.26300). Defender was at its defaults: real-time,
  behaviour and cloud protection on, automatic sample submission on. Smart App Control was off.
  - The stubs, written on Windows by `lcn-viewstub.exe`, load and run. No Defender detection, no Code Integrity
    event, and both on-demand scans are clean.
  - On the first run, Defender uploaded 21 of 50 copies that carried a Mark of the Web for analysis (event 2050,
    each naming its file and SHA-256), and blocked none. Copies without the mark were not uploaded. The uploads
    came one after another over 59 seconds, 1.5 to 5.8 seconds apart, as `stubhost` loaded the stubs in order:
    so a new stub with the mark probably waits about that long at its first load. That is far below the
    Runtime's startup deadline, and still a reason for the installer to write stubs without the mark.
  - Three later runs loaded the same 50 marked files. With the same definitions (1.467.28.0) the next two uploaded
    nothing (the script took 20 and 9 seconds, against 88 for the first run). After a definition update
    (1.467.32.0) the run after uploaded 14 others (82 seconds; the uploads 1.6 to 11.3 seconds apart). No file was
    uploaded twice, and no unmarked copy was uploaded in any run.
  - The likely reading (Fable), from one update only and so not proven: Defender keeps its answer until the next
    definition update, then checks the marked files it does not know again. So a marked stub may be slow at its
    first load, and again after a definition update. That makes it more important that the installer writes
    stubs without the mark.
  - **On release-26.11 (G1158), a run of its own.** The programs, the adapter and `plain.dll` were rebuilt with
    gcc 16.2.0 for the UCRT: new files to Defender. The stubs are the same bytes. With the same definitions
    (1.467.32.0) the full run took 15 seconds with no failure, and `-CiOnly` after it had none either. Defender
    uploaded one file, the marked copy of `plain.dll`, and no stub. Its count is not comparable with the four
    runs above, but it fits the reading: stubs it had seen under these definitions were not checked again.
  - Loading stubs leaves the process's and the window's AppUserModelID unset, before and after.
  - **Smart App Control: not testable on this machine.** With the owner's yes, SAC was switched on for this
    test only (`VerifiedAndReputablePolicyState` 1, then a restart). Windows put it back to off during the boot:
    this install's SAC evaluation had ended, and this Windows build does not turn SAC on again after that. So no
    case ran. Testing it needs a fresh Windows 11 install. The runner and the cases are
    kept with the W1 evidence for that day: the stubs (seen and never seen), `plain.dll` and the adapter, with and
    without the mark, loaded by our own programs and by signed hosts (`regsvr32`, PowerShell).
  - What SAC is expected to do: each app's stub is a new unsigned file, which SAC is expected to block where it
    is on. If it blocks a stub and an ordinary unsigned library alike, that is a limit of Basecamp on Windows
    in general, and format 1 does not change (Fable).
- **Status:** recorded. Smart App Control: not testable here; needs a fresh Windows 11 install.

### G1156: The loader tests
- **Kind:** IMPL · **Specs:** none.
- **Decision:**
  - A test adapter records what it receives. A test host (`tests/loader/stubhost.c`) loads it by full path, then
    50 and more stubs at once, on each platform's own loader. It checks the three exports under the projected
    name, the arguments and the 32-byte result passed through unchanged, and the import slots read-only after
    the load. It finds the slots by their bound values and asks the system for the page's protection.
  - A stub must be refused at load when no adapter is in the process.
  - The macOS test host refuses to run with an `LC_RPATH` (Fable: with one, dyld can load the adapter itself),
    and a hardened, ad-hoc-signed copy with `disable-library-validation` runs the same cases.
  - The same module is loaded from a second file at the same time (a view restarted while its old copy is still
    mapped): both copies must work, and the host says whether the loader made two images.
  - Format 1 is tested with glibc, dyld and Windows' loader, not musl.
- **Status:** built; green on macOS arm64, Linux x86-64, Linux aarch64 (under qemu; natively in CI only) and
  Windows 11.

### G1157: The name test is exhaustive and against common
- **Kind:** IMPL (Fable) · **Specs:** RUNTIME l.284-285, INTERFACE l.252, l.666-670.
- **Decision:**
  - The emitter's copy of the name rules and projection is compared with logos-sdk-common's `checkModuleName`
    and `projectModule`, compiled from the common input's own sources.
  - The candidates are every string of 1 to 6 characters over `a`, `0`, `_` and `A` (5,460), plus the edges:
    lengths 62 to 66, `_call_`, `_publish_`, `logos_`, and non-ASCII and control bytes. That is 5,510 in all.
  - Both answers are compared: plain, and as a system name.
- **Status:** built; all agree.

### G1158: `hostPkgs` on this repository's own nixpkgs, release-26.11, and a UCRT Windows set
- **Kind:** decision (the owner's Q-F answer, "Yes, move to 6.12"; plan §6 option (c), §11) · **Specs:** none.
- **Decision:**
  - `nixpkgs` is pinned by this repository: `github:NixOS/nixpkgs/release-26.11`, the stable branch with Qt 6.12.1
    (`nixos-unstable` has the same Qt but is not stable). `flake.lock` holds the revision; moving it is a
    reviewed change. Basecamp moves to 6.12 when the port switches to this repository's library, with no release
    on 6.10.2 before then.
  - `hostPkgs` asserts Qt 6.12.1 (Fable). A consumer never sets `follows` on this repository's `nixpkgs` (README):
    Basecamp's flake sets `follows` on most of its inputs, and here that would bring back 6.10.2 silently. The
    same assertion stops a lock update that moves Qt until the line moves with it. A move takes a revision the
    `nixos-26.11` channel has reached, so that Qt is likely in the cache.
  - logos-sdk-common keeps its own nixpkgs for what it builds (the name test's reference), so the lock has two.
  - The Windows set is `pkgsCross.mingw-ucrt-x86_64` (UCRT, as logos-nix's Windows Qt is: one C runtime per
    process). A stub imports nothing from the C runtime, only `lcn_qml_adapter.dll`, so no stub byte changed.
    The `w1-imports` check (x86-64 Linux, Fable) reads the imports of W1's ten programs and libraries: each is on
    the UCRT, none imports `msvcrt.dll`, and none imports a DLL that is neither Windows' own nor in the bundle.
    To show the check can fail, a view stub (nothing of the UCRT) and `stubwin.exe` with no library counted as
    Windows' own are refused.
  - **Windows Qt (phase 6):** nixpkgs' Qt does not evaluate for Windows by itself (`libglvnd`). logos-nix's
    `lib.overlays.windows` makes it build, and phase 6 applies it to this pin from a logos-nix input, never copied.
    Evaluated on release-26.11 at e4f0a1cd with logos-nix at 6e0f4a71 (2026-12-16): the overlay as it is fails at
    its own `glib` override. Two fixes make `qt6.qtbase` and `qt6.qtdeclarative` evaluate as 6.12.1, UCRT, with
    gcc 16.2.0:
    - glib's argument `python3Packages` is now `python3`: `python3 = final.buildPackages.python3`;
    - `graphite2 = prev.graphite2.override { python3 = final.buildPackages.python3; }`: its
      `python3.withPackages` pulls a Windows CPython, which nixpkgs refuses.

    Not built. They go upstream to logos-nix after phase 6's full build, in one text, with the owner's yes.
  - **Nim on this pin:** logos-sdk-common v0.1.12's Nim overlay needs `nim-2_2` and `nim-unwrapped-2_2`, which
    release-26.11 no longer has (its `nim` is 2.2.12; core requires 2.2.14). So `liblcn_member` cannot be built
    from `hostPkgs` until common's overlay supports these names (planned for common after v0.1.13). Of 26.11's Nim
    patches, all but `openssl.patch` (which common drops already) apply to 2.2.14.
- **Status:** the pin and the UCRT set: built. Windows Qt and Nim: phase 6 and common's next release.

### G1159: The guard library: the port's QML sandbox, window guard and prompt keys, here
- **Kind:** IMPL (planning's item 5 go, 2026-12-17; q1 item 5 plan §1; Fable's plan review) · **Specs:** none
  (the presentation profile, `docs/PRESENTATION-PROFILE.md` §7).
- **Decision:**
  - logos-basecamp's `app/restricted/` (27 files) and `app/views/PromptKeys.h`, at eb7995ea, are `guard/`: a CMake
    project of its own, the static library `LcnQt::guard` (C++17, `-Wall -Wextra -Werror`), exported as the CMake
    package `LcnQtGuard`. Copied byte for byte first, so every later change shows as a diff against the port.
  - Namespaces `lcn::qt` and `lcn::qt::sandbox`, includes `<lcn/qt/...>`; Basecamp-named identifiers renamed.
  - Built only with `hostPkgs`' Qt (G1158): the library uses Qt's private API (QmlPrivate, GuiPrivate, QuickPrivate,
    QuickTemplates2Private), and its CMake refuses any other version.
  - The trusted-dialog helper and its activation guard (G1166), the only Qt Widgets code, are a second static
    library, `LcnQt::guard_widgets` (it links `LcnQt::guard`, Widgets and QuickWidgets). A program that links only
    `LcnQt::guard`, as Basecamp's view host, loads no Qt Widgets: Qt registers a library's resources when it
    loads, and every `qrc:` address passes the URL interceptor, so a view could load Qt Widgets' style images
    there (Basecamp's `host_resources.txt` on Linux showed 248 of them while one target linked Widgets). The window
    guard reaches the activation guard through a function pointer the activation guard sets
    (`setViewWindowNamedHook`), not a call; it matters only for a window the host names once shown (a window
    named, then shown, gets the flag at its `Show`), which a row now holds (Fable's second code review, addendum
    (a): kept, with that row). `guard-consumer` checks a `LcnQt::guard`-only program's link line and symbols, and
    every object of `liblcn_qt_guard.a` (addendum (b)), each against the widgets library as its control.
  - The one C++20 construct (a template lambda in `AllowedQtModules.h`) is two function templates with the same
    result, so a C++17 module includes it (Fable §7). On Qt 6.12, `QV4::Scope::alloc` is private: the console
    frame's call slots come from `constructUndefined`.
  - **One image per process** (`Embedder.h`, `guard/README.md`): the window guard, the drop refuser, the matcher,
    the trusted-dialog guard, the image limits, the view log and the opener's provider are one per process.
  - Basecamp's switch to the library is a branch of the port (`q1/qt-guard-lib`), unmerged until the repository's
    name (Q-D) is settled (planning, P2).
- **Status:** built and tested on the Mac, offscreen and on cocoa; on Linux (x86-64) offscreen, with ASan and UBSan,
  clang-tidy and the format check (`nix flake check`'s guard checks).

### G1160: The list of QML modules comes from logos-view-module-runtime, a source-only input (temporary — superseded by G1210)
- **Kind:** IMPL, temporary (planning's P1 yes) · **Specs:** none.
- **Decision:** the flake takes logos-view-module-runtime as a source-only input (`flake = false`), for
  `qt-sdk/include/logos/qt/view/qml_imports.hpp`: the one list of QML modules a view may load, which
  logos-qml-check reads too. Nothing of the runtime is built or linked. When the view kit moves here (Q5),
  the list moves with it and the input goes.
- **Status:** superseded by `G1210` (Q5 `view-kit`); temporary `logos-view-module-runtime` flake input removed.

### G1161: The embedder names itself; the library names no program
- **Kind:** IMPL (q1 item 5 plan §9.10; Fable's plan review, the eleven strings) · **Specs:** none.
- **Decision:**
  - `lcn::qt::setEmbedderNames()` takes the display name and the two log categories (the sandbox's and a view's),
    once at start; they are frozen at the first read. Defaults: "this program", `lcn.qt.sandbox`, `lcn.qt.view`.
    The `qrc:` names and the console frame's name are `lcn`'s.
  - **The categories' bytes are kept in the library's own storage** (at most 127 bytes, no NUL; a longer one is
    refused). The view log tells the embedder's lines by the module that holds a line's category name, and a name
    on the heap is in no module: with Basecamp's names set, its own lines were read as a view's or as "other".
    Found when the port's view-log test ran with Basecamp's names (G1164).
  - **The refusal on an engine takes the name from its caller, with no default** (Q1's leftovers plan §3 and
    Fable's review of it): `refuseHandingModules()` and `RefusedModulesInterceptor` have no "this program", so
    a call that names no program does not compile. `installCombinedShortcutMatcher()` passes `embedderNames()`'s
    display name: it needs the library's code and freezes the names, so it comes after `setEmbedderNames()`. A
    module on `LcnQt::guard_headers` passes its own name, since `embedderNames()` is compiled code.
- **Status:** built; `tst_view_log` runs with Basecamp's names, so every line it expects is the port's.

### G1162: `LcnQt::guard_headers`, header-only
- **Kind:** IMPL (q1 item 5 plan §9.10) · **Specs:** none.
- **Decision:** a header-only target for a module that only refuses Qt's path-handing modules on engines of its own
  (`RefusedModulesInterceptor.h`; Basecamp's main_ui), with no code of the library's and no private Qt API. A test
  module links only it, with undefined symbols an error.
- **Status:** built.

### G1163: The QML resource checks, in C++, before a view's engine exists
- **Kind:** IMPL (refactor plan §1.3; q1 item 5 plan §2, §9.11; Fable §8) · **Specs:** none.
- **Decision:**
  - `ViewResources.h`: logosd's pure functions (`ui_views/uiresource.nim`) line by line, plus the 64-bit fat Mach-O
    magics, which logosd's list lacks (a logosd fix, reported to planning). A walk of a view's folder by descriptor
    follows no link.
  - `untrustedRoots()` is the one computation `configure()` and the folder check share; `refuseViewFolders()` runs
    the check before a view's engine exists. The app's declared backend is exempt as native code only. In a
    developer's QML source folder a link is skipped with one log line; in the install folder it refuses.
  - Known limits: the files can change between the check and the engine's reads. Until phase 6 deletes logosd's view
    code the checks exist twice; a fix to one is made in both.
- **Status:** built; logosd's rows ported with the same inputs, plus the folder cases.

### G1164: The port's tests, moved with the code
- **Kind:** IMPL (q1 item 5 plan §9.8) · **Specs:** none.
- **Decision:**
  - `tst_qml_sandbox` and its fixtures (evil_app, evil_plugin), and the rows of `view_windows_test`,
    `view_console_test` and `view_log_test` that read no source of the port's, run on the library. Each view is
    shown as Basecamp shows one: a `QQuickWidget` under `configure()` (`tests/ViewSurface.h`). The three view tests
    are made by scripts from the port's files, with the renames listed in them; the rows that read the port's
    sources stay in the port.
  - The view-log test found two bugs in the moved code: the categories on the heap (G1161), and a view's line
    counted one byte short against its 1 MiB, its line feed (the port counted it through `sizeof`).
  - The guard's rows (`tst_view_windows`, `tst_trusted_dialog`) are installed with the tests package, and run once
    more on the platform's own windows in a logged-in session.
- **Status:** on the Mac and on Linux, every test offscreen; the guard's rows also on cocoa.

### G1165: Qt 6.12.1: what changed for a view, and the rows that hold it
- **Kind:** evidence and IMPL (q1 item 5 plan §3; Fable's plan review F5) · **Specs:** none.
- **Decision:** what Qt 6.12.1 changes for a view was listed against 6.10.2, from Qt's own files and a probe run
  with each Qt's `qml` (evidence in planning's `tier5-plans/q1-evidence/item5/`):
  - **Modules new in 6.12.1** (`Qt.labs.StyleKit` and its `impl`, `QtQml.DesignSupport`, `QtQuick.Controls.Native`)
    are off the list: a row imports each, refused, before its control loads it unsandboxed. In this process a module
    the process has loaded is imported without its qmldir, the documented limit.
  - **Members that take a URL**, new in the allowed modules: only `TextSelection.linkTo(url)`, which puts a link in
    the text and loads nothing. Two older ones had no row and now do (Fable's addendum to the plan review, 1):
    `Component.setData(data, baseUrl)` compiles QML text as if it were a file there, and the interceptor refuses
    the type beside a base outside the view's folder; `Component.loadUrl` of a file outside is refused (each
    control makes the type). Sandboxed, each refusal must be the component's own error, and the same two calls
    inside the view's folder must make their type (Fable's review of Q1's leftovers plan, §2), so a refusal
    outside cannot be a probe that makes nothing. `TextSelection.document`, new, is the text's own `textDocument`, whose writes are
    the known limit: a row checks it is no other object.
  - **A limit those two refusals show** (Fable's code review of Q1's leftovers, point 4): for a type named in QML
    text, Qt looks for its file on disk first and asks the interceptor only if the file is there
    (`qqmlimport.cpp` l.676, then l.688). So a view that is sandboxed but not confined can tell, from the two
    errors ("… is not a type", or the interceptor's "Invalid null URL", `qqmltypeloader.cpp` l.299), whether a
    file named like a QML type exists in a folder it names; it learns nothing of the file. In a confined view
    host the folder cannot be read, and both cases give the first error (Basecamp's `wayland_isolation_test`
    D and E show the two). No code changes for it.
  - **JS globals and `Qt`:** only `Qt.escapeHtml` is new, and the `URL` and `URLSearchParams` prototypes now have
    members; nothing loads. Types written in QML and singletons: the text-editing menu and its actions (G1167),
    `DoubleSpinBox`, `QtQuick.Color` and `QML.Easing`.
  - **A worker's `Qt.include` of an address** no longer ends the process; it is refused (status 1 or 2).
  - **The console cases still end the process:** `console.count`, `assert`, `trace`, `profile` and `profileEnd`
    called by Qt itself (`Qt.callLater`, a signal connected straight to one, a promise's `then`) still read the
    missing frame, and so does a `Qt.binding()` a built-in assigns: each rerun with Qt's own `qml` at 6.12.1, exit
    139 (evidence `console-6.12.1.md`). The swap (`ViewConsoleFrames.h`) stays, with its two limits.
  - **A view can still end its process:** `Component.setData` or `loadUrl` on a declared `Component`, then
    `createObject`, uses an object index of the old document: it crashes, or makes the wrong object (Fable's code
    review §4: `clear()` keeps the component's `m_start`). The crash is pinned as an expected failure, both calls
    (`setData` 3 of 3, in Qt's own `qml` too, 6.10.2 as well).
  - **A file's name can end the process, new in 6.12.1** (Fable's second code review §1 and its addendum 2): Qt
    names two types after a document's file, a pointer and a list (`qqmlmetatype.cpp` l.163-164), registers each
    under the normalized form of its name and unregisters it by the name as made (`qmetatype.cpp` l.144, l.180),
    reading past a lookup's end when the two differ. It unregisters a URL's types when the URL gets new ones, so a
    view closed and opened again ends the process (a second engine opens the file); 6.10.2 searched by the type
    itself. The names: a `.qml`, `.js` or `.mjs` file that starts with a capital and has a space next to anything
    but an ASCII letter, digit or `_` (`Main - Copy.qml`, `Main (1).qml`), two spaces in a row or a line break,
    and for the list's name only, a comma before a C++ word (`Shapes,class-a.qml`). `refuseViewFolders()` refuses
    such a file with a line that names it, by Qt's own test (`QMetaObject::normalizedType`) on both names;
    `tst_view_resources` holds the names and controls, and
    `tst_qml_sandbox` pins the crash in a child that opens such a view twice, an expected failure on every platform;
    its XPASS says the refusal can go.
    A view can still do it on purpose (two `Qt.createQmlObject` calls on one URL, each with an inline component,
    or a URL whose name holds a line break, at the process's exit), a known limit like `setData`. The line-break
    row of `tst_view_windows` runs in a child of its own, which is checked for its rows only. A report to Qt waits
    for the owner's yes to its text.
  - **The enum calls** that corrupted memory at 6.10.2 pass, three rows in a child process.
  - **QML debugging stays off:** a process that links the library ignores `-qmljsdebugger=…,block` and says so; the
    embedder's programs must be checked the same way (`guard/README.md`).
- **Status:** built; the rows pass on the Mac and on Linux.

### G1166: The trusted-dialog helper, and no view takes a key or the focus while one is open
- **Kind:** IMPL (planning's item 5 go: the O15/Q2 rule; Fable's plan review §3.1, §3.2, mechanism (c); the design
  session: process-wide, the bounce accepted) · **Specs:** none.
- **Decision:** `TrustedDialog.h` replaces `PromptKeys.h`. `trustDialog()` gives a dialog profile §7.6 rules 2 and 3.
  While any trusted dialog is shown, in the whole process (rule 5):
  - key, input-method and shortcut events to a view's receiver are dropped, a `ShortcutOverride` claimed (but the
    macOS menu's question). A view's receiver: an object its engine made, an item in a window the host named, or
    an item Qt made in C++, which has no QML context (MenuBar's placeholder, given an `Action`): the view's of the
    `QQuickWidget` that shows its window, and with none, a view's (fail closed; Fable's code review §1);
  - view windows get `Qt::WindowDoesNotAcceptFocus` (restored only where it was set), and the focus a view's window
    takes goes back to the dialog, queued; after five times in one second its platform window is destroyed, its
    signals blocked so its own `onVisibleChanged` cannot show it again, and every later show refused until the
    last dialog closes, logged once (Fable's addendum on draft 2, §9.3; destroyed, not hidden, the addendum to the
    code review). A window deleted meanwhile is forgotten (code review §5); a host that ends such a view during the
    dialog deletes its window, or it is shown again;
  - while a secret field of a dialog has the focus, the input method's signals are blocked (only then: Windows'
    and IBus's input contexts place the candidate window by them, code review §2), and the field answers caret,
    anchor, position and text queries with fixed values; as the focus enters such a field, and as the field moves,
    the signal goes out once more, with the fixed answer, for IBus, which places the candidate window only by it
    and would keep the caret of the field the focus came from, or the field's old place (Fable's reviews of
    `ff6a4b0` and `44faf9e`); a field stays secret while its dialog is open once it
    was (code review §6), also when the dialog is minimised and restored (a spontaneous `Hide`; second code
    review §3). `Qt.inputMethod.queryFocusObject` is not callable from QML at 6.12.1.
  - The mnemonic of a dialog's own button (off macOS): Qt hands each press of a key two shortcuts share to the
    next of them in turn (`qshortcutmap.cpp`, `ambigCount`), so without rule 5 every other press runs the view's
    `Action` on the same key and the button only takes the focus; under rule 5 the view's turn is dropped
    (`aDialogsMnemonicRunsNoViewAction`, on Linux at 6.12.1).
  - A dialog that names its Cancel (`kCancelProperty`) has a first moment, the system's double-click time and at least
    half a second from its first picture on. In it the dialog takes no press of the mouse, no Return or Enter, and on a
    button no other key; Cancel, Esc, Tab and typing work, and Return in a secret field. It begins again with a press
    that came too early, when what was in front of the dialog has gone, and, for the buttons and Return only, when a
    button other than Cancel comes or moves (a click in a list can move them, and the next is the person's). With a
    press of the mouse its moves, its release and its menu are refused too, since a list and a menu's lines act on them,
    and the focus goes back to where it was, or to Cancel: Qt gives it to the pressed button first, and Space would be
    the yes later. The press is
    refused and no button is switched off, since that is the dialog's own rule. A press that names the button
    (`click()`, a screen reader's) counts at once. It is opt-in: a dialog that names no Cancel is as before.
  - Not covered: the mouse in a view; `Qt.inputMethod`'s `commit()`, `reset()`, `hide()` and `show()`, which act on the
    dialog's input method (a view learns nothing from them).
  - By hand on macOS (`ime_probe`, cocoa, Qt 6.12.1): dead keys compose in a secret field; Japanese composes and
    commits in a field switched to show its text, its candidate list at the field's left edge (the fixed caret)
    rather than at the caret; in an ordinary field, and in the shown field without the helper, the list follows
    the caret. Kept: the cost is where that list shows, for a shown password typed with an input method. In a
    password field macOS hands Japanese no input method: the keys' kana go in uncomposed. Not checked by hand:
    Windows (Qt places the window by the fixed answer as a composition starts) and IBus (told it as the focus
    enters the field), where the list is expected at the field's left edge too.
- **Status:** built; each mechanism with its control, offscreen (Mac and Linux) and on cocoa.

### G1167: Qt's own text-editing menu in a view
- **Kind:** IMPL (q1 item 5 plan §9.5; Fable §6 and its addendum, 3) · **Specs:** none.
- **Decision:** Qt 6.12.1's styles give `TextField` and `TextArea` a right-click menu that is a window of its own,
  so the window guard refuses it in a view, as any window; cut, copy and paste in a view are typed. A view can
  imitate that menu (a file named `TextEditingContextMenu.qml`, or Qt's URL given to `Qt.createQmlObject`), so
  nothing is told apart in order to keep quiet. Each view gets at most two warnings: one, worded neutrally, for a
  window whose type is named like that menu, and one for any other window. Neither uses up the other, so an
  innocent right click leaves the view's other line to a window it opens later. The design session's Q5 view-kit
  step gives kit text controls a menu that is no window (`Popup.Item`).
- **Status:** built; five rows (a right click in each field, three right clicks then a window, the menu the view
  opens itself, a look-alike at Qt's URL then a window).

### G1180: Single-image Qt host programs (`lcn-qt-view-host` and `lcn-qt-host`) and `lcn_trusted_qt_host_v1`
- **Kind:** IMPL (Q2 `qt-host-one`, plan review `Q2-C1`, `Q2-C7`) · **Specs:** RUNTIME §11, INTERFACE §1.5, §2.5, §2.9.
- **Decision:**
  - Two host binaries built from one shared host core (`host/src/QtHostApp.cpp`):
    - `bin/lcn-qt-view-host` (`LCN_QT_HOST_WITH_WIDGETS=0`): `QGuiApplication`, links `LcnQt::guard` ONLY (zero Qt Widgets library dependencies or symbols, verified by `qt-host-no-widgets` via `readelf`/`otool` and `nm -u` with `lcn-qt-host` as positive control).
    - `bin/lcn-qt-host` (`LCN_QT_HOST_WITH_WIDGETS=1`): `QApplication`, links `LcnQt::guard_widgets` (`trustDialog` enabled).
  - The host executable is the **one image per process** holding `LcnQt::guard` / `LcnQt::guard_widgets` static state (`guard/README.md`). It exports `lcn_trusted_qt_host_v1()` (`include/lcn/trusted_qt_host.h`, pure C with opaque pointers) exposing `run_on_main`, `register_engine_setup`, `register_view_surface_hooks`, `allow_view_window`, `refuse_view_drops`, and (in `lcn-qt-host`) `trust_dialog`, so `dlopen`'d trusted-native modules never link a second copy of `LcnQt::guard_widgets`.
  - Kept strictly separate from `packages.<sys>.default` (`lcn-qt-host` C11 libraries and `lcn-viewstub`) under `packages.<sys>.qt-host` / `qt-host-tests` so headless consumers (`logosd`) never pull Qt6.
- **Status:** built.

### G1181: Pure-C zero-Qt forwarding `liblcn_qml_adapter` shim bound at host startup
- **Kind:** IMPL (`Q2-C1`, `G1146`) · **Specs:** INTERFACE l.1616-1634, l.1786.
- **Decision:**
  - `libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}` (`host/adapter_shim/lcn_qml_adapter.c`) is pure C11 with zero Qt and zero `LcnQt::guard` dependencies (`qt-host-no-widgets` verifies zero Qt libraries linked).
  - The host executable `dlopen`s it by full path (`<exeDir>/../libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`, `RTLD_NOW | RTLD_LOCAL`, never on `LD_LIBRARY_PATH` or `LC_RPATH`) before `lcn_member_sandbox` and before any view stub loads, and binds its single-image C++ QML adapter via `lcn_qml_adapter_bind_host`. Calling `lcn_qml_adapter_init` while unbound fails closed (`LOGOS_ERR_MODULE`, `"lcn_qml_adapter: host is not bound"`).
  - View module names are validated via `lcn_vs_check_module_name(module, 0, ...)` before touching any map; `input->abi_version` and `struct_size` are checked for `LOGOS_ERR_VERSION_MISMATCH` (`SPEC INTERFACE l.2773-2776`, `Q2-R1`); diagnostic strings live in a bounded per-thread per-module store (at most 64 modules, FIFO eviction) clipped on UTF-8 codepoint boundaries (`SPEC INTERFACE §5.1`, `Q2-R3`); QML roots must be `QQuickItem` held by `QPointer<QObject>` (`Q2-R3`); duplicate active module init is refused (`Q2-C6`).
- **Status:** built; verified with real format-1 stubs and `ViewLog` `"view:<module>"` attribution (`NC4`).

### G1182: Strict RFC 8949 §4.2.1 deterministic CBOR decoder (`CborMin`) and one-line `title` rules
- **Kind:** IMPL (`G1175`, `Q2-C2`, `Q2-C6`, `Q2-R1`) · **Specs:** `spec-cbor-deterministic-encoding.md`, `spec-module-configuration.md` §6 l.203-206, l.227, `PRESENTATION-PROFILE.md` §2.2–§2.3, `CONSENT-PROMPT.md` §2.2.
- **Decision:**
  - `host/src/CborMin.cpp` (pure C++17, zero Qt) decodes `logos.module_configuration.configuration_input` (verifying `schema_commitment` model/profile/suite literals AND comparing the 32-byte `schema_root` and `schema_subtree_root` against `host/src/QtViewConfigRoots.hpp` recomputed from `schema/qt_view_config.cddl` by `logos-sdk-common` and verified by `qt-host-config-roots`, returning `LOGOS_ERR_VERSION_MISMATCH` on any mismatch before decoding `value`), `value_revision`, inner `qt_view.config` `value` bstr, and `qt_view.metadata` (`view.cbor`, max 4096 bytes), enforcing minimal integer/length encodings, no indefinite lengths, no trailing bytes, strict UTF-8, and strict RFC 8949 §4.2.1 **raw encoded CBOR key byte order** (`"icon"` < `"entry"` < `"title"` < `"format"` < `"stub_format"`), rejecting both out-of-order and duplicate keys.
  - `title` (`1..64` UTF-8 bytes) rejects all C0 controls (`U+0000..U+001F`, including `\n`, `\r`, `\t`), `U+007F`, all C1 controls (`U+0080..U+009F`), `U+2028..U+2029`, and bidirectional controls (`U+061C`, `U+200E..U+200F`, `U+202A..U+202E`, `U+2066..U+2069`).
- **Status:** built; verified by `tst_cbor_min`, `qt-host-config-roots`, and NC1.

### G1183: Symlink-refusing `openat(..., O_NOFOLLOW)` resource containment and PNG `IHDR` verification
- **Kind:** IMPL (`G1175`, `Q2-C2`) · **Specs:** `PRESENTATION-PROFILE.md` §2.2.
- **Decision:**
  - `host/src/ViewFiles.cpp` requires `resource_folder` to be canonical (`realpath` equals configured path) and opens it with `O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC`.
  - `view.cbor` (`1..4096` bytes), `entry` (`> 0` bytes), and optional `icon` (`1..262144` bytes) are opened component-by-component via `openat(..., O_NOFOLLOW | O_CLOEXEC)` and verified `S_ISREG`. Optional `icon` must start with the 8-byte PNG signature followed by a 13-byte `IHDR` chunk with big-endian `1 <= width <= 1024` and `1 <= height <= 1024`.
- **Status:** built; verified by `tst_view_files` and NC2.

### G1184: Host startup, CLI flag hygiene, event-loop handoff, and `--sandbox` `extra.read_only`
- **Kind:** IMPL (`Q2-C3`, `Q2-C4`, `Q2-C5`, `Q2-R2`) · **Specs:** `HOST-PROGRAM.md` §3, §6, §9; `PRESENTATION-PROFILE.md` §3, §6.
- **Decision:**
  - `runHostMain` parses host arguments strictly before Qt construction and forwards ONLY `argv[0]` plus any `-qmljsdebugger=...` to `QGuiApplication`/`QApplication` (keeping `qtArgc`/`qtArgv` alive in `runHostMain`'s frame); `-platformpluginpath`, `-plugin`, and unknown flags exit 2 before Qt initializes.
  - `lcn_tn_load_beside_program`, `liblcn_qml_adapter` `dlopen`/binding, and `lcn_member_sandbox` (when `--sandbox` is set) execute single-threaded before Qt construction. `extra.read_only` passes only canonicalized, existing, deduplicated leaf directories (`libexec/lcn-qt-host`, `LCN_QT_QML_DIR`, `LCN_QT_PLUGINS_DIR`, `QML*_IMPORT_PATH`, `QT_PLUGIN_PATH`, macOS `/Library/Fonts`), never `"/nix/store"` (avoiding C2's `resource_dir` overlap rejection).
  - The `lcn_member_run` worker thread starts from `QTimer::singleShot(0, &app, ...)` so immediate carrier close cannot race ahead of `app.exec()`. If `QCoreApplication::quit()` returns `app.exec()` early, `runHostMain` drains GUI events (`drainGuiEventsUntilDone`) until `memberDone` becomes true before clearing `appAlive` and joining `worker` (`Q2-R2`).
  - On `lcn_qml_adapter_destroy`, `engine->setInterrupted(true)` runs first on the GUI thread, followed by synchronous `on_withdraw`, then root `QObject` and `QQmlComponent` destruction before `QQmlEngine` destruction.
- **Status:** built; verified by `tst_qt_host_e2e`, `tst_qml_adapter`, `tst_qt_host_trusted_dialog`, and live `logos-core-nim` Runtime integration.

### G1185: Form A Linux view rendering via offscreen `QQuickRenderControl` + direct `libwayland-client` and socketless `FormACompositor`
- **Kind:** IMPL (Q3 `linux-view-host`, plan review `Q3-C1`, `Q3-C4`, `Q3-C6`, code review `Q3-R3`) · **Specs:** `PRESENTATION-PROFILE.md` §2.4, §4, §7.1, §7.6, §9; RUNTIME l.1052–1053.
- **Decision:**
  - On Linux, `bin/lcn-qt-view-host` strips ambient `DISPLAY`, `WAYLAND_DISPLAY`, and `WAYLAND_SOCKET`, forces `QT_QPA_PLATFORM=offscreen`, and mounts views via software `QQuickRenderControl` (`QQuickRenderTarget::fromPaintDevice`) + direct `libwayland-client` (`wl_display_connect_to_fd`) + `xdg-shell` + `lcn_view_keyboard_v1` (`G1484`) (`configure(0, 0)` fallback to implicit/default size, `<= 4096x4096` 2-slot `memfd_create(MFD_CLOEXEC | MFD_ALLOW_SEALING)` `wl_shm` buffers sealed with `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL`, and `QWindowSystemInterface::handleFocusWindowChanged` for offscreen `QKeyEvent` delivery). This avoids loading Qt's `libqwayland` QPA or `QtWaylandCompositor` inside the view host (verified by `qt-host-no-widgets`), starts cleanly before C2's post-`Ready` `on_channel("surface", ...)` arrives, and survives embedder disconnect/crash without exiting.
  - On the embedder side (`LcnQt::embed`, `FormACompositor`), `QWaylandCompositor` starts socketless by passing a short absolute path inside a private `0700` `mkdtemp` directory directly to `setSocketName(...)` (bypassing `getenv("XDG_RUNTIME_DIR")` without mutating process-global `environ` [`Q3-R3`]) and immediately unlinking the socket + `.lock` and removing the temp dir after `create()`, installs `wl_display_set_global_filter` exposing ONLY `wl_compositor`, `wl_subcompositor`, `wl_shm`, `wl_seat`, `wl_output`, `xdg_wm_base`, and `lcn_view_keyboard_v1` (blocking clipboard/DnD `wl_data_device_manager`, screencopy, dmabuf, and private Qt extensions), and enforces first-toplevel-only (`sendClose()` on any unknown client or second `xdg_toplevel`).
  - **Hostile `wl_shm` `ftruncate` `SIGBUS` defense (`Q3-C1`):** `FormACompositor`'s custom `QWaylandView` snapshots every committed `wl_shm` buffer into an embedder-owned heap `QImage` strictly inside `wl_shm_buffer_begin_access` / `wl_shm_buffer_end_access` and calls `discardCurrentBuffer()` immediately, so a hostile view truncating an unsealed `memfd` can never `SIGBUS`-kill the embedder.
  - **The window's size:** the view's `QQuickWindow` never gets a native window, so Qt sends it no resize event, and `setGeometry` alone leaves its content item 0x0, and with it the overlay that Qt Quick Controls places every popup in. `WaylandViewSurface` therefore sizes the content item itself, after the window, at the start and at each configure, as `QQuickWidget` does for its own window (`qquickwidget.cpp` l.1229-1230, Qt 6.12.1). So Form B is not affected.
  - **The mouse:** `WaylandViewSurface` hands Qt a pointer event through `QWindowSystemInterface::handleMouseEvent`, as a platform plugin does, with the compositor's time, and not with `sendEvent` to the window. Only there Qt notes where and when a press was (without it a `TapHandler` takes a click for a drag, so a right-click menu that opens by a tap stays shut) and makes double clicks. At each button event it also moves the platform's cursor to the pointer: `Menu.popup()` opens a menu there, and the offscreen platform's own cursor stays at 10,10. A process has one cursor, and one view: `FormAViewHost` has one root item, one channel and one surface. The measure is an ordinary window of Qt: `tst_form_a_e2e` does the same with the mouse there and in a view, and the page must say the same.
  - **Hover:** the embedder's widget gives the seat's pointer to its view as the pointer comes in, also when it does not move after that, and takes it back as it leaves. While a button is held it does so only at the release, so a drag goes on outside the view. A widget with a native window does not hear at the release that the pointer has left, so its view keeps the pointer; hover ends there all the same, for the last move of the drag was outside. `WaylandViewSurface` hands both to Qt through `handleEnterEvent` and `handleLeaveEvent`; without the second a tooltip stays open and a row stays lit. In form B `QQuickWidget` hands both on itself (`qquickwidget.cpp` l.1838 and l.1915, Qt 6.12.1).
  - **The wheel:** `WaylandViewSurface` reports it through `handleWheelEvent`, with a time later than that of the last pointer event: a `Flickable` compares the two and drops a turn that is no later. Wayland's wheel says no place, so the embedder's widget sends a move to the wheel's place before it, as before a button. The embedder's widget sends the turn to the view's `wl_pointer` itself, and with its fraction: `QWaylandPointer` cuts it to a whole number, and a `Flickable` begins its movement anew at each turn, so it goes further by fewer and larger ones (by 45 % at turns of 8). The unit stays Wayland's, 10 for a notch, and the view makes 120 of it: a view host of another version may be at the other end, if the embedder attaches to a Runtime that it did not start. In form B `QQuickWidget` hands the event on as it is (`qquickwidget.cpp` l.1748, Qt 6.12.1).
  - **A view that ends:** its widget, its `QWaylandView` and its client may each be in the middle of something then: the widget in an event, the view in a frame, the client in a request. An embedder ends a view from a slot of `viewSurfaceMounted`, which is sent in the middle of a request, as soon as a write to the view's channel fails there (Basecamp's `setActiveView`); and `wl_display_flush_clients` destroys a client that has gone, with all that is its own. Qt's `QWaylandOutput::sendFrameCallbacks` ends with it too. So the record goes at once, the objects go by `deleteLater`, and the frame callbacks and the flush wait for the event loop. If the view ends while `viewSurfaceMounted` is on its way, `viewSurfaceUnmounted` follows after all its slots.
- **Status:** built; verified by `tst_form_a_compositor`, `tst_form_a_e2e`, and live sandboxed `logos-core-nim` E2E.

### G1186: Form A control channel wire protocol (`qt-host.presentation.2`) and exact-slice `SCM_RIGHTS` framing
- **Kind:** IMPL (`docs/FORM-A-CHANNEL.md`, `Q3-C2`, `Q3-C3`, `Q3-C7`) · **Specs:** `PRESENTATION-PROFILE.md` §4, §6, §8; `spec-cbor-deterministic-encoding.md`; `CONSENT-PROMPT.md` §2.2.
- **Decision:**
  - `host/src/ChannelWire.{hpp,cpp}` (pure C++17, zero Qt) implements 4-byte big-endian length framing (`1 <= L <= 65536`), RFC 8949 §4.2.1 deterministic CBOR maps sorted by exact wire key order (`CborMin::wireKeyStrictlyLess`), two-step exact-slice `recvmsg(..., MSG_CMSG_CLOEXEC)` (`4 - hdrHave`, then `L - bodyHave`), and full multi-`cmsghdr` / multi-fd `SCM_RIGHTS` close-all (embedder permits 0 fds on every frame; view permits 1 fd strictly at byte 0 of `welcome`, `pick_ok`, `save_ok`).
  - `FormAViewHost` and `FormAChannelHost` accept C2 `on_channel` deliveries on `liblcn_member`'s `chanThread` by deep-copying borrowed strings, wrapping `fd` in `std::shared_ptr<ScopedFd>`, and posting via `Qt::QueuedConnection` (`Q3-C3`). `onWithdraw` destroys `QSocketNotifier`s and flushes `withdraw` / waits for `withdraw_ack` under a single 500 ms `CLOCK_MONOTONIC` deadline without pumping the Qt event loop, unparenting `rootItem` before destroying `QQuickWindow`.
  - Heartbeat keeps at most one `ping` (+ `xdg_wm_base.ping`) in flight per view with a 2 s deadline, emitting `viewUnresponsive` once per episode (and `viewResponsive` on recovery) without killing the view process.
- **Status:** built; verified by `tst_channel_wire` (including 3-fd `SCM_RIGHTS` DoS leak test) and `tst_form_a_e2e`.

### G1187: Single-image `LcnQt::embed` coupling via `lcn_trusted_qt_host_v1` (`register_channel_handler` & `register_trusted_dialog_observer`)
- **Kind:** IMPL (`Q3-C4`, `Q3-C7`) · **Specs:** `PRESENTATION-PROFILE.md` §7.1, §7.6; `guard/README.md`.
- **Decision:**
  - `LcnQt::embed` links ONLY header-only `LcnQt::guard_headers` (never static `LcnQt::guard` or `LcnQt::guard_widgets`, enforced by `checks.<sys>.qt-embed-single-image`), preserving the single-image invariant when `dlopen`'d trusted-native shell modules link `LcnQt::embed` inside `lcn-qt-host`.
  - Pre-release `lcn_trusted_qt_host_v1_t` adds `register_channel_handler` (for C2 `on_channel` delivery, with `QtHostApp` defaulting to `FormAViewHost` on Linux `lcn-qt-view-host` and closing delivered fds when unhandled) and `register_trusted_dialog_observer` (in `lcn-qt-host`, notifying `FormACompositor` on open/close transitions of `trust_dialog` dialogs so Wayland keyboard focus is revoked automatically).
- **Status:** built; verified by `qt-embed-single-image` and `tst_form_a_compositor`.

### G1188: Form A §8 embedder-mediated file pick and `dirFd`-anchored atomic pipe save (`FormAFileService`)
- **Kind:** IMPL (`Q3-C5`, `Q3-R1`, `Q3-R2`) · **Specs:** `PRESENTATION-PROFILE.md` §6, §7.6, §8; `SPEC BCP` §5.4 l.386; `CONSENT-PROMPT.md` §2.2.
- **Decision:**
  - Dialog provider (`Q3-R1`): `IFormAFileDialogProvider` is asynchronous (`startPickDialog` / `startSaveDialog` / `cancelActiveDialog`). `QtFormAFileDialogProvider` opens heap-allocated `QFileDialog` via `open()` (zero nested event loops, optional `parentWindow` with `Qt::WindowModal`), registers via `trust_dialog`, formats the title via `formatFormAFileDialogTitle(moduleName, instanceId, isSave, appTitle)` to separate authenticated identity from caller-supplied text, and cancels open dialogs immediately on `setActiveView` deactivation, `cancelViewOperations`, or `~FormAFileService()`.
  - A dialog ends in two steps: what Qt has in front of it ("Replace it?", "Delete it?", a menu) is closed, and it is deleted when no event loop runs but the program's own. Those boxes and menus run event loops of their own inside the dialog, and an app may end, or crash, meanwhile.
  - On Linux Qt always draws the dialogs (`systemDialogs` is off): a desktop's plugin would draw them once the environment names the desktop, out of reach of §7.6. On macOS and Windows the system draws them. Such a dialog cannot have a first moment, so the provider opens it only when no button and no key is down and the last press or release in the program was a first moment ago. A key that a shortcut takes counts too, and so does the end of an input method's word, though no window gets a press of either. A key whose release was not seen counts as down for two seconds after its last press: by then it repeats, or not at all. On macOS that dialog is a sheet and shows no title, so its button names the module ("Save for “notes_ui”", in quotation marks since a module may be called `later`); Qt hands on no other text that both of the system's dialogs show. If the system declines at the last moment, Qt draws a dialog of its own that names no Cancel, so that request ends as cancelled, with a line in the log (`lcn.qt.files`).
  - Where Qt draws a dialog, its Cancel is named, so it has a first moment (`G1166`): "Save" is the default button and the app suggested the name. "Replace it?" is the provider's own box in place of Qt's: a trusted dialog without an event loop of its own, the name as plain text, "No" the default and the named one. Its yes counts only while the file that was asked about is still the selected one: when a file goes away, Qt's list marks the next. The dialog to open a file is read-only: Qt's list has "Delete" and "New Folder" in its menu.
  - Cross-operation per-view busy gate (`Q3-R2`, §8.1 l.416): both `handlePickReq` and `handleSaveReq` refuse with `"busy"` whenever `dialogBusy`, an off-thread `PickWorker` (`inFlightPickOpens > 0`), or an active save (`!activeSaves.empty()`) is in progress for the view.
  - Pick (`§8.2`) gates on active view, per-view/dialog busy locks, and max 8 open pick fds per view (tracked by handle ID set so forged `pick_close` cannot underflow), and opens the chosen path off the GUI thread with `O_RDONLY | O_NOFOLLOW | O_CLOEXEC` + `fstat` `S_ISREG` check.
  - Save (`§8.3`) names temporary files `.<chosen_trunc>.<deploymentToken>-save-<12hex>` (`chosenBaseName` truncated to `<= 64` bytes on a UTF-8 codepoint boundary [`Q3-R2`]), anchors every step to parent `dirFd` (`open(O_RDONLY | O_DIRECTORY | O_CLOEXEC)`, `openat(O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)`, `fstat` + `fstatat(AT_SYMLINK_NOFOLLOW)` verifying `(dev, ino, S_ISREG, nlink == 1)`, `fsync(tempFd)` -> `close` -> `renameat` -> `fsync(dirFd)`), persists atomic `0600` `SaveRecords` pre-`openat` (`pending`) and post-`fstat` (`active` `(dev, ino)`) with matched-only `cleanupAtStart()`, drains the save pipe on a worker thread up to `maxBytes <= 64 GiB` with configurable idle timeout, checks for trailing extra bytes on `save_done` before closing `pipeRd` immediately, and guarantees matched `unlinkat` cleanup on every failure/abort/disconnect.
- **Status:** built; verified by `tst_form_a_files`, `tst_form_a_e2e`, and live sandboxed `logos-core-nim` E2E.

### G1189: Q3 live sandboxed `logos-core-nim` Runtime evidence (Form A Linux)
- **Kind:** evidence (`Q3`) · **Specs:** `PRESENTATION-PROFILE.md` §4, §8, §9; C2 `G1129–G1138`.
- **Decision:** Verified live on Linux (`x86_64`) pairing `logos-core-nim` Runtime (`c2/core-channels` `a4e431b3`, `permission-profile.v3`, `placement = "sandbox"`, `logos-core-nim.display`, `host_channels` `"surface"`, `setResourceFolder`), a real format-1 stub (`lcn-viewstub emit --format 1 --platform linux-x86_64 forma_view`) inside `bin/lcn-qt-view-host --sandbox` (confirmed live `Seccomp: 2` `SECCOMP_MODE_FILTER` in `/proc/<pid>/status`), and a `dlopen`'d trusted-native embedder module (`libformaembedder.so`) built against the installed `LcnQt::embed` CMake package (zero static `LcnQt::guard`/`guard_widgets` symbols) loaded into `bin/lcn-qt-host`:
  1. Sandboxed `lcn-qt-view-host --sandbox` rendered live `#2288ee` QML pixels over `wl_shm` into `FormACompositor` via C2's `"surface"` channel (`embedder_ready=1`, `connected=forma_view:view_1`, `frame_rgb=2288ee`).
  2. Sandboxed QML executed §8 file pick (`SCM_RIGHTS` read-only regular file fd) and §8 pipe save (`SCM_RIGHTS` pipe write fd -> `save_done`), committing `saved-out.txt` atomically with mode `0600` and exact payload `"sandbox-saved:sandbox-secret-99"`.
  3. Revoking `logos-core-nim.display` via `update_permission_settings` triggered `rvStopExecution` (`G1134`), stopping `view_1` cleanly with graceful `withdraw` -> `withdraw_ack` (`withdrawn=forma_view:view_1`).
- **Status:** verified (`x86_64-linux`).

### G1210: Canonical `qml_imports.hpp` owned by `logos-qt-host` (retires `G1160`)
- **Kind:** IMPL (Q5 `view-kit`, plan review `Q5-C5`) · **Specs:** `PRESENTATION-PROFILE.md` §3, §7.4.
- **Decision:**
  - `include/lcn/qt/qml_imports.hpp` (`namespace lcn::qt::qml_imports`, pure C++17, zero Qt) is the ONE canonical source of truth for allowed Qt QML modules, refused path-handing modules, shared `Logos.*` design-system modules, and reserved `Logos.*` host/runtime modules (`{"View", "ViewKit", "Testing"}`).
  - `include/logos/qt/view/qml_imports.hpp` is shipped as a thin namespace-alias compatibility header (`namespace logos::qt::view::qml_imports = ::lcn::qt::qml_imports;`), while `guard/include/lcn/qt/{AllowedQtModules,SharedLogosModules}.h` include `<lcn/qt/qml_imports.hpp>` directly.
  - The temporary `logos-view-module-runtime` flake input (`G1160`) is removed from `flake.nix` and `flake.lock`.
- **Status:** built.

### G1211: View module declaration, `lcn-view-kit` staging/packaging, and PM §4 / D1 integration
- **Kind:** IMPL (Q5 `view-kit`, plan review `Q5-C1`) · **Specs:** `PM` §4, §7.1, §8; `CONFIGURATION` §2, §6; `PRESENTATION-PROFILE.md` §2.1–§2.3; `STUB-FORMAT.md` §1, §6.1.
- **Decision:**
  - `lcn-view-kit` (`view-kit/src/CborWriter.cpp`, `ViewPackager.cpp`) validates consumer-only view declarations (no `primary_contract`, `implements`, or `extends`), emits deterministic format-1 stubs via `liblcn_viewstub` (`lib/lib<mod>.view.{so,dylib,dll}` with `G73` platform mapping including `darwin-arm64` -> `darwin-aarch64`), isolates all view resources including deterministic `view.cbor` under `<module>/`, forbids `default_artifact` and `live_reconfiguration` on `qt_view.config`, and defaults `requested_permissions` to `logos-core-nim.display` (`{}`) and `logos-core-nim.host-ambient` (`{}`).
  - Single-source-of-truth commitment identifiers (`"logos.commitment-model.2026-10"`, `"logos.hash-profile.2026-08.choice-index"`, `"logos.hash-suite.blake3-256"`) and roots live once in `host/src/QtViewConfigRoots.hpp` (verified against `logos-sdk-common` by `qt-host-config-roots`). `manifest.edn` emits 4-key `logos.schema_commitment` (no `schema_subtree_root`), while `config-decl` and `config-input` emit 5-key `logos.module_configuration.schema_commitment`.
- **Status:** built; verified across all 4 desktop platforms with real `lcn-pkg` (`view-kit-lcn-pkg-e2e`).

### G1212: Unified Qt-free build-time QML & resource checker (`logos-qml-check`)
- **Kind:** IMPL (Q5 `view-kit`, plan review `Q5-C2`, `Q5-C3`) · **Specs:** `PRESENTATION-PROFILE.md` §2.2, §3, §7.4–§7.5.
- **Decision:**
  - `bin/logos-qml-check` absorbs both `logos-view-module-runtime`'s T1 source scanner (updating `Host` members with `density`/`densityChanged`) and `logos-module-builder`'s resource checks on top of shared `lcn::qt::resources::checkFolder` (`guard/src/ViewResources.cpp`) and `lcn::qt_host::validateViewResourceFolder` (`host/src/ViewFiles.cpp`).
  - Hardens `[import-path]` and `[url]` against `qrc:`, leading `:/`, `\` anywhere, `..`, leading `/`, and external URL schemes; adds `[window]`, `[popup-type]`, `[net]`, `[open-url]`, `[dynamic-qml]` (including `.setData(` and `.loadUrl(`), `[filename]` (`isQt612UnregisterCrashName` with exact 3-char `.js` / 4-char `.qml`/`.mjs` suffix and Unicode uppercase parity, fixing `QmlSandbox.cpp`'s `chopped(4)` bug too), `[qmldir]` (matched via `isQmldir`, refusing reserved `QML`/`Qt*`/shared+reserved `Logos.<X>` declarations and symlinks even under `--no-resource-check`), and `[view-cbor]`.
- **Status:** built; verified by `tst_qml_checker` and `tst_view_resources` parity tests.

### G1213: Qt-free view-kit flake layering (`Q2-C7` preserved)
- **Kind:** IMPL (Q5 `view-kit`) · **Specs:** none (`basecamp-refactor-plan.md` §1).
- **Decision:**
  - `packages.<sys>.default` stays pure C11 (`liblcn_viewstub`, `liblcn_stubcheck`, `lcn-viewstub`).
  - `packages.<sys>.lcn-view-kit` (`bin/logos-qml-check`, `bin/lcn-view-kit`, `liblcn_view_kit_core.a`, `qt_view_config.cddl`, `qml_imports.hpp`) and flake `lib.{checkQmlDirFor,mkViewModuleFor,mkViewPackageFor}` are 100% Qt6-free (enforced by `checks.<sys>.view-kit-no-qt` over `exportReferencesGraph`).
  - `packages.<sys>.lcn-view-kit-qml` (`LcnQt::view_kit_qml`) links `Qt6::{Core,Qml,Quick,QuickControls2}` ONLY with zero Qt Widgets (enforced by `view-kit-qml-no-widgets` and `qt-host-no-widgets`).
- **Status:** built.

### G1214: In-view `Popup.Item` text-control context menu (`Logos.ViewKit`) across Form A and Form B
- **Kind:** IMPL (Q5 `view-kit`, `q1-item5-plan.md` §9.5, plan review `Q5-C4`, `Q5-C5`) · **Specs:** `PRESENTATION-PROFILE.md` §7.1–§7.3, §7.6.
- **Decision:**
  - `view-kit-qml/` embeds `qrc:/qt/qml/Logos/ViewKit/` via plain `.qrc` + `Q_INIT_RESOURCE(lcn_view_kit_qml)` (linked into both `lcn-qt-view-host` and `lcn-qt-host`, zero Qt Widgets), providing `ViewTextContextMenu` (`popupType: Popup.Item`, `property Item editor: null`, plain `MenuItem`s with zero `Action` shortcuts in `QShortcutMap`, password `echoMode` Cut/Copy disable, `readOnly` guards, and null-`editor` teardown safety) and drop-in controls `ViewTextField`, `ViewTextArea`, `ViewSpinBox`, `ViewDoubleSpinBox`, `ViewComboBox`, and `ViewSearchField`.
  - On Linux Form A, `WaylandViewSurface::handlePointerButton` forwards `wl_pointer` `BTN_RIGHT` as `QMouseEvent(Qt::RightButton)` into the offscreen `QQuickWindow`, where Qt 6.12.1's `QQuickWindowPrivate::maybeSynthesizeContextMenuEvent` opens `ViewTextContextMenu` inside the `wl_shm` surface while preserving `G1167` refusal for unadapted plain Qt controls.
- **Status:** built; verified in Form B (`tst_view_kit_qml`, editable & non-editable controls, offscreen + macOS Cocoa) and Linux Form A (`tst_form_a_e2e`).

### G1215: Multi-module `merge-manifest` for backend + view `.lgx` packages
- **Kind:** IMPL (Q5 `view-kit`, plan review `Q5-C5`, code review `Q5-R1`) · **Specs:** `PM` §4, l.1114.
- **Decision:** `lcn-view-kit merge-manifest` merges a backend `lcn-pkg pack --stage-only` stage (`manifest.cbor`) with a view `lcn-view-kit stage` (`view-stage.cbor`) into a combined `manifest.edn` + `variants/`, failing closed on mismatched `(variant id, platform)` sets, duplicate modules, duplicate artifact IDs/paths, unsafe/non-normalized paths, symlinks, **any** backend-stage artifact targeting `<view_module>` or `<view_module>/...` regardless of `kind` (`Q5-R1`), or any view-stage `module-binary` placed inside `<view_module>/`.
- **Status:** built; verified by `tst_view_packager`.

### G1216: Q5 verification & planted negative control evidence
- **Kind:** evidence (Q5 `view-kit`) · **Specs:** `GEMINI.md` Rule 5.
- **Decision:** Verified across Linux (`x86_64`) Nix flake checks (`view-kit`, `view-kit-no-qt`, `view-kit-asan`, `view-kit-tidy`, `view-kit-qml`, `view-kit-qml-no-widgets`, `view-kit-qml-asan`, `view-kit-lcn-pkg-e2e`, `qt-host`, `qt-host-no-widgets`, `qt-embed`, `guard-tests`, `qt-host-config-roots`, `format`), macOS (`aarch64-darwin`) offscreen + Cocoa runs, and all five planted negative controls (`NC-Q5-1`..`NC-Q5-5`).
- **Status:** verified.

### G1217: Custom `lcnSecretField` `QWidget` protection in `TrustedDialog` (`B1-C2`)
- **Kind:** IMPL (Phase 5 Wave 0a, `B1-C2`) · **Specs:** `CONSENT-PROMPT.md` §2.3, `G1166`.
- **Decision:**
  - Generalized `isSecretField` and `answerForSecretField` in `guard/src/TrustedDialog.cpp` from `QLineEdit*` to any `QWidget*` inside an open trusted `QDialog`, honoring `widget->property("lcnSecretField").toBool()` (exported as `lcn::qt::kSecretFieldProperty` in `guard/include/lcn/qt/TrustedDialog.h`) so custom undo-free secret inputs receive full `G1166` caret, focus, and `QInputMethodQueryEvent` protection.
  - Added internal `lcnSecretFieldAuto` tracking so `markSecretFields(dialog, false)` clears only auto-marked `QLineEdit`s on dialog close while preserving `lcnSecretField = true` set on custom `QWidget`s across dialog reopens.
- **Status:** built; verified by `tst_trusted_dialog::aViewSeesNoCaretOfACustomSecretWidget` + planted negative control `NC-B1-C2`.

### G1218: Pre-sandbox bundle-local Qt paths, ambient env exclusion, beside-program embedder name, and `lcn-qt-view-host` `trustedList = nullptr` (`B1-C4`, `B1 §0.3`)
- **Kind:** IMPL (Phase 5 Wave 0a, `B1-C4`, `B1 §0.3`) · **Specs:** `HOST-PROGRAM.md` §9, `G1153`, `Q2-C4`.
- **Decision:**
  - Extracted pure C++17 `host/src/HostPaths.{hpp,cpp}` to resolve `resolvedQmlDir` (`<prefix>/lib/qt-6/qml` or macOS `<Contents>/Resources/qt/qml`), `resolvedPluginsDir` (`<prefix>/lib/qt-6/plugins` or macOS `<Contents>/PlugIns`), and `appLibDir` (`<prefix>/lib` or macOS `<Contents>/Frameworks`) from the canonical executable path strictly **before** `lcn_member_sandbox`.
  - When bundle-local Qt directories exist, `buildSandboxExtraReadOnly` and `qputenv("QML2_IMPORT_PATH", ...)` / `qputenv("QT_PLUGIN_PATH", ...)` pass **only** those bundle-local directories (never `/nix/store` fallbacks); ambient `QML_IMPORT_PATH`, `QML2_IMPORT_PATH`, and `QT_PLUGIN_PATH` are never added to `extra.read_only`.
  - `resolveBesideEmbedderName` reads an optional one-line `embedder-name.txt` beside the executable (or macOS `<Contents>/Resources/embedder-name.txt`, falling back to `CFBundleDisplayName`/`CFBundleName` in `<Contents>/Info.plist`) under the `G1153` beside-program rule (never argv, env, or daemon configuration; `--embedder-name=` on `argv` is refused with exit `2` [`W0A-R2`]), validated with `validateOneLineText` (`CONSENT-PROMPT.md` §2.2).
  - `lcn-qt-view-host` (`!LCN_QT_HOST_WITH_WIDGETS`) sets `trustedList = nullptr` without loading any sibling `trusted-native.list`, as defense-in-depth when both hosts share `<prefix>/bin/`.
- **Status:** built; verified by `tst_host_paths`, `tst_qt_host_e2e`, and planted negative controls `NC-B1-C4-env` and `NC-B1-C4-trustlist`.

### G1219: `Logos.View 1.0` over `S1` `RouteSet` and static `Logos::DesignSystem` in single-image Qt hosts (`B2-C1`, `B2-C2`, `O4`)
- **Kind:** IMPL (Phase 5 Wave 0a, `B2-C1`, `B2-C2`) · **Specs:** `PRESENTATION-PROFILE.md` §6, §8.1, `CONSENT-PROMPT.md` §2.2, `G1035`, `G1109`.
- **Decision:**
  - Implemented `Logos.View 1.0` (`Backend` + `Host`, protected via `qmlProtectModule("Logos.View", 1)`) in `host/src/view/` (`lcn_logos_view`, zero `Qt6::Widgets`) and wired it into `QmlAdapter`:
    - Reads optional paired `<view_module>/backend.lcnbd` and `<view_module>/backend.schema.cbor` via `openat(..., O_NOFOLLOW | O_CLOEXEC)` (failing closed on half-present pairs, symlinks, or oversized files).
    - Backs `Backend` with `RuntimeRouteSession` over `S1` `logos-sdk-cpp` `logos::sdk::RouteSet::from_raw`, opening the route asynchronously off the GUI thread (`prepare_open_route`) and cutting `RouteSet` + cancelling in-flight calls/transfers strictly **before** `engine->setInterrupted(true)` and `onWithdraw` (`G1109`).
    - Completely omits `PromptField`, `PromptRequest`, and `HostServices::prompt` (`O4`); `Surface::build` refuses `.lcnbd` methods declaring `sensitive_request` without `_as_typed` (and transfer `init` with `sensitive_request`) fail-closed.
    - Preserves `.lcnbd` `_as_typed` / `_to_show` / `_as_typed_to_show` sensitive markings and `[G1035]` CBOR byte & tree wiping (`FileReadResult` and `CallResult` RAII wipe plus `setMarkedWipeProbe`).
    - Enforces `CONSENT-PROMPT.md` §2.2 one-line control/bidi checks in `ViewHost::checkTitle` and `ViewHost::checkFilters` (`PRESENTATION-PROFILE.md` §8.1) and caps open read files at 8 (`kMaxOpenReadFiles`).
    - Wires `Host` (`HostServices`) to Linux Form A `FormAViewHost` (`FormAHostServices`) and exposes `registerAdapterHostServicesFactory` for Q4's Form B registry.
  - Linked `Logos::DesignSystem` (`Logos.Theme`, `Logos.Icons`, `Logos.Controls`, `Logos.Layouts`; built against `hostPkgs` Qt 6.12.1 with static `/qt/qml` `RESOURCE_PREFIX` + `WHOLE_ARCHIVE`, zero `Qt6::Widgets`) into both `lcn-qt-view-host` and `lcn-qt-host` (`B2-C2`), keeping `qt-host-no-widgets` green while `LogosTextArea` right-click `LogosTextContextMenu` (`Popup.Item`) works inside sandboxed views.
- **Status:** built; verified by `tst_logos_view`, `qt-host-no-widgets`, `qt-host-asan`, `qt-host-tidy`, and planted negative controls `NC-B2-C1-G1109`, `NC-B2-C1-bidi`, and `NC-B2-C1-wipe`.

### G1220: `lcn-qt-host --group` multi-member shared host on `liblcn_member` v3 (`Q4`, `Q4-C1`, `Q4-C3`)
- **Kind:** `[AMEND HOST-GROUPS]` + IMPL (provisional under D32 until host-group amendment freezes) · **Specs:** `HOST-PROGRAM.md` §10, `PRESENTATION-PROFILE.md` §5–§6.
- **Decision:**
  - Upgraded `host/src/QtHostApp.cpp` to `liblcn_member` v3 (`LCN_MEMBER_API_VERSION >= 3`, `lcn_group_run`, `lcn_group_hooks_t` `on_member_add`/`on_member_remove`, `LCN_MEMBER_SHARED`, `lcn_current_member_host_data()`), tracking each live member in `std::shared_ptr<MemberSlot>` under a leaf `membersMu` mutex (never held across `QMetaObject::invokeMethod` or module callbacks).
  - Enforced `Q4-C1` hook separation: `memberBeforeLoadHook`, `memberRunOnMainHook`, and `memberOnChannelHook` take per-member `MemberSlot*`, while `g_trustedTable.run_on_main` uses distinct `tableRunOnMain(HostState*)` (never shared with `memberRunOnMainHook`). Non-NULL `register_embedder` must execute synchronously within an authorized trusted-native member's `_MODULE_init` where `resolveCurrentMember()` identifies the live `MemberSlot`.
  - Enforced `Q4-C3` shutdown & carrier-loss hygiene: `QEvent::Quit` interception in `FormBSurfaceRegistry` is gated on `!workerDone`; the worker sets `workerDone = true` before posting `app.exit(0)` (never `&QCoreApplication::quit`); after `worker.join()`, the main thread pumps `sendPostedEvents` + `processEvents` before `drainDeferredDeletions(250)`; `on_member_remove` invokes `qmlAdapterOnMemberRemoved(memberSeq)` to free abandoned `ViewContext*` on carrier loss.
  - Checked `installCombinedShortcutMatcher()` return value fail-closed (exit `70` on failure; `QmlAdapter` defaults `isQmlAdapterShortcutMatcherReady()` to `false` and refuses view init until set).
  - Preserved strict binary boundaries: `bin/lcn-qt-view-host` stays 100% Qt Widgets-free and Form-B-free (`qt-host-no-widgets` asserts absence of `QtWidgets`, `lcn_form_b_host_v1`, and `FormBSurfaceRegistry`) and refuses `--group` with exit `2`; `bin/lcn-qt-host` refuses `--group --sandbox` with exit `2`.
- **Status:** built; verified by `qt-host`, `qt-host-asan`, `qt-host-no-widgets`, `qt-host-shared-core-e2e`.

### G1221: `QmlAdapter` multi-member keying & `IFormBSurfaceSink` decoupling (`Q4`)
- **Kind:** IMPL · **Specs:** `PRESENTATION-PROFILE.md` §5, `G1181`.
- **Decision:**
  - Keyed `QmlAdapter` view instances by `ViewInstanceKey { memberSeq, moduleName, instanceId }` instead of a global single-instance slot, allowing arbitrary concurrent views (including multiple instances of the same view module) in one shared host process.
  - Verified in `--group` mode that `lcn_current_member_host_data()` resolves to a live `MemberSlot` whose `loadKind == LCN_SC_STUB` and whose authenticated `module` matches the stub's `module` argument before constructing any `QQmlEngine`.
  - Kept `QmlAdapter.cpp` 100% Qt Widgets-free via the pure-virtual `IFormBSurfaceSink` interface (`host/src/QmlAdapter.hpp`), implemented by `FormBSurfaceRegistry` only in `lcn-qt-host`, and wired `Logos.View 1.0` `HostServices` via `FormBHostServices` (`host/src/view/FormBHostServices.{hpp,cpp}`).
- **Status:** built; verified by `qt-host`, `qt-host-no-widgets`, `qt-host-asan`, `qt-host-shared-core-e2e`.

### G1222: Publisher-owned embedder-role selection (`embedder-module` & `lcn_tn_distinct_modules`) (`Q4-C4`)
- **Kind:** IMPL (provisional under D32) · **Specs:** `PRESENTATION-PROFILE.md` §5, `G1153`, `G1154`.
- **Decision:**
  - Added `lcn_tn_distinct_modules(const lcn_tn_list*, const char** sole_module_out)` and beside-program `lcn_em_load_beside_program(...)` (`embedder-module`, optional ASCII file with `#` comments/blank lines/no trailing spaces, `<= 256` B, sharing `beside.c`'s `G1153` bundle/exe resolution, `O_NONBLOCK`, `S_ISREG`, and dangling-symlink refusal) to `check/` (`liblcn_stubcheck.a`).
  - Test-only helpers `lcn_em_load_path` and `lcn_em_parse` are gated under `#ifdef LCN_STUBCHECK_TESTING` and enforced absent from shipped `liblcn_stubcheck.a` by `checks.stubcheck`.
  - `EmbedderPolicy` (`host/src/EmbedderPolicy.{hpp,cpp}`) authorizes a caller for the Form B embedder role iff `loadKind == LCN_SC_TRUSTED_NATIVE` and either (a) beside-program `embedder-module` explicitly names that module, or (b) `embedder-module` is absent and `lcn_tn_distinct_modules(trustedList)` equals `1` (supporting multi-digest single-module `trusted-native.list` files without `embedder-module`). Malformed `embedder-module` exits `70` fail-closed at startup; `argv`/env/daemon config are never consulted.
- **Status:** built; verified by `sc-units`, `stubcheck`, `tst_embedder_policy`, `tst_form_b_registry`.

### G1223: Pure-C `lcn_form_b_host_v1()` process-local registry ABI & `QQuickWidget` lifetime (`Q4-C2`, `Q4-C5`, `Q4-C6`)
- **Kind:** IMPL (provisional under D32) · **Specs:** `PRESENTATION-PROFILE.md` §5, §8, `G1102`, `G1180`.
- **Decision:**
  - Exported pure-C11 `include/lcn/form_b_host.h` (`LCN_FORM_B_HOST_VERSION` `1u`, `lcn_form_b_host_v1()`) from `bin/lcn-qt-host` (checked by `checks.format` [`Q4-C6`], absent from `bin/lcn-qt-view-host` [`qt-host-no-widgets`]), providing member identity query (`get_current_member`), embedder registration/unregistration (`register_embedder`), surface acquire/release with hold counting (`acquire_surface`, `release_surface`), `set_surface_active`, `set_density`, `teardown_embedder`, and §8 file pick/save replies (`reply_file_pick`, `reply_file_save_start`, `reply_file_save_commit`) with explicit `fd` ownership transfer (`Q4-C5`, wrapped immediately in `ScopedFd`, closed on every error/cut/refusal path) and GUI-thread + sibling-member caller isolation (`Q4-R1`).
  - Enforced `Q4-C2` `QQuickWidget` ownership order in `FormBSurfaceRegistry`: `widget->setContent(url, payload.component.release(), payload.root.data())` (avoiding `QQmlComponent` double-free); on teardown, `widget->setSource(QUrl())` BEFORE `delete widget` and `engine.reset()`; never call `widget->engine()` on kept empty widgets (which lazily allocates a new engine).
  - Exposed `_lcnViewHost` in both `FormAViewHost` and `FormBViewBridge` with `Qt::QueuedConnection` (`!isCut()`) signal delivery parity (`Q4-C5`).
- **Status:** built; verified by `tst_form_b_registry`, `tst_form_b_embedder`, `qt-host-asan`, `qt-embed-asan`, `qt-host-shared-core-e2e`.

### G1224: Revised `G1109` Form B withdraw, `hasActiveJsFrame`, and bounded shutdown drain (`Q4`)
- **Kind:** IMPL · **Specs:** `PRESENTATION-PROFILE.md` §6, `G1109`, `SPEC INTERFACE l.1956-1958`.
- **Decision:**
  - Added Widgets-free `bool lcn::qt::sandbox::hasActiveJsFrame(const QQmlEngine*)` (`v4->currentStackFrame != nullptr`) to `LcnQt::guard` (`guard/include/lcn/qt/ViewConsoleFrames.h`).
  - Implemented revised `G1109` withdraw in `FormBSurfaceRegistry::withdrawSurfaceRecord`: (1) cut `FormBViewBridge` + `ViewContext::beginShutdown()` (cutting `RouteSet`), (2) `engine->setInterrupted(true)` BEFORE closing popups/withdraw so zero JS runs in `catch` or `Component.onDestruction`, (3) close view `QMenu`/`QDialog`/`QQuickPopup` and `QDrag::cancel()`, (4) direct synchronous `on_surface_withdraw` (never queued), (5) if `holdCount == 0 && loopLevel() <= 1 && !hasActiveJsFrame(engine)`, destroy immediately; else defer via 25 ms timer until safe; if faulty embedder retains `holdCount > 0`, destroy scene + engine while keeping the empty `QQuickWidget` alive until release (zero UAF).
  - Bounded shutdown drain `drainDeferredDeletions(250)` avoids hanging past short stop deadlines without swallowing signals.
- **Status:** built; verified by `tst_view_console`, `tst_form_b_registry` (offscreen + ASan + real macOS Cocoa), and `NC-Q4-3`/`NC-Q4-4`/`NC-Q4-5`.

### G1225: Multi-view Form B trusted-dialog isolation (`PRESENTATION-PROFILE.md` §7.6 rule 6) (`Q4-C6`)
- **Kind:** IMPL · **Specs:** `PRESENTATION-PROFILE.md` §7.6, `G1166`, `G1214`.
- **Decision:**
  - Verified two concurrent `QQuickWidget` views (including `Logos.ViewKit` `ViewTextField` + `Shortcut`/`Action` key traps + `Qt.inputMethod` caret watcher) inside one embedder `QWidget` window under a window-modal `trustDialog(QDialog*)` password dialog: zero stolen keys, zero password caret IM leaks, and all typed password characters delivered to the dialog.
  - Verified fail-closed `isQmlAdapterShortcutMatcherReady()` refusal when `installCombinedShortcutMatcher()` has not been called (`Q4-C6`).
- **Status:** built; verified by `tst_form_b_trusted_dialog` (Linux offscreen + ASan + real macOS Cocoa) and `NC-Q4-6a`/`NC-Q4-6b`.

### G1226: Cross-platform `LcnQt::embed` (`FormBEmbedder` & POSIX-portable `FormAFileService`) (`Q4-C5`)
- **Kind:** IMPL · **Specs:** `PRESENTATION-PROFILE.md` §5, §8, `Q3-C4`.
- **Decision:**
  - Added `FormBSurfaceHandle` (session-epoch guarded and checking `release_surface(...) == 0` before detaching `widget_`, `Q4-R2`) and `FormBEmbedder` (`embed/include/lcn/qt/embed/FormBEmbedder.hpp`, `embed/src/FormBEmbedder.cpp`) linking `LcnQt::guard_headers` ONLY (verified by `qt-embed-single-image` on both Linux and macOS), with `wrapTrustedDialog(QDialog*)` forwarding to `lcn_trusted_qt_host_v1()->trust_dialog` and `attachedFd.release()` ownership transfer on file pick/save replies.
  - Ported `embed/src/FormAFileService.cpp` across Linux and macOS (`arc4random_buf`, `O_CLOEXEC` `pipe()` helper replacing `::pipe2`, wakeup pipe replacing `eventfd`, `F_FULLFSYNC` with `fsync` fallback on `__APPLE__`) and gated Wayland compositor sources/dependencies strictly under `if(UNIX AND NOT APPLE)` / `lib.optionals isLinux`.
- **Status:** built; verified by `qt-embed`, `qt-embed-asan`, `qt-embed-single-image`, `qt-embed-tidy` on Linux, plus AppleClang 21 + real macOS Cocoa `tst_form_b_embedder`, `tst_form_a_files`, and macOS `nm` single-image check.

### G1227: Q4 verification & planted negative control evidence (`NC-Q4-1`–`NC-Q4-7`)
- **Kind:** evidence (Q4 `qt-host-shared`) · **Specs:** `GEMINI.md` Rule 5.
- **Decision:**
  - Verified all 36 `x86_64-linux` Nix flake checks green against locked GitHub `logos-co/logos-core-nim` `b7779026c0afe83af7215b358c6dea6cd438ad16` (including `format` covering 136 files incl. `include/lcn/form_b_host.h`, `stubcheck`, `beside`, `sanitizers`, `tidy`, `guard-*`, `view-kit*`, `qt-host*`, `qt-embed*`, and live multi-member `qt-host-shared-core-e2e` exercising shared PID co-hosting, `evil_unlisted` `before_load` refusal, in-place view upgrade, independent release, and 2 s short stop deadline shared-fate recovery).
  - Verified macOS ARM64 (`Qt 6.12.1`, AppleClang 21, `QT_QPA_PLATFORM=cocoa`, built in external volume without modifying `/`) on `sc-units`, `tst_view_console`, `tst_trusted_dialog`, `tst_form_b_embedder`, `tst_form_a_files`, `tst_embedder_policy`, `tst_form_b_registry`, `tst_form_b_trusted_dialog`, and macOS `liblcn_qt_embed.a` `nm` single-image check. Untested gap recorded honestly: full local macOS `nix flake check` / macOS `liblcn_member` v3 live `lcn-qt-host --group` binary link was not run locally because `/` free space (18–19 GiB) is below the 27 GiB floor.
  - Verified all 7 planted negative controls (`NC-Q4-1`–`NC-Q4-7`, including `Q4-C6` `NC-Q4-6a` + `NC-Q4-6b`, `NC-Q4-7a` + `NC-Q4-7b`, plus `Q4-R1` GUI-thread & sibling-member refusal planted negative control), each compiling cleanly and failing for the exact expected security/isolation/lifetime signal before restoring green.
  - Rows `G1228`–`G1239` reserved.
- **Status:** verified.

### G1315: Windows UCRT Qt 6.12.1 cross-overlay via `logos-nix` `crossOverlays` (`WS6-3`)
- **Kind:** IMPL (`G1158`, `WS6-3`) · **Specs:** `HOST-PROGRAM.md` §8–§10, `PRESENTATION-PROFILE.md` §5.
- **Decision:**
  - Pinned `logos-nix` (`github:logos-co/logos-nix/6e0f4a7120fced10829b0b3a698ff619a11d4605`, `flake = false` — zero extra `nixpkgs` pins in `flake.lock`) and wired `hostPkgsWindowsFor` in `nix/host-pkgs.nix` using `import nixpkgs { localSystem = system; crossSystem = { config = "x86_64-w64-mingw32"; libc = "ucrt"; }; crossOverlays = [ compat2611Overlay ]; }` (never copying `cross-overlay.nix` verbatim and never calling `pkgsCross.mingw-ucrt-x86_64.extend`, which mutates `pkgsBuildBuild` hashes).
  - `nix/windows-cross-2611.nix` applies only the 3 surgical 1-field nixpkgs `release-26.11` compatibility overrides (`glib` build-platform `python3`, `graphite2` build-platform `python3`, `libwebp` `gifSupport = false`) on top of `${logos-nix}/nix/windows/cross-overlay.nix`, asserting `qt6.qtbase.version == "6.12.1"`.
  - GCC 16.2.0 MCF thread model on `release-26.11` links `libmcfgthread-2.dll` alongside `libstdc++-6.dll` and `libgcc_s_seh-1.dll`; all three are included in the closed-set transitive PE runtime collector and verified by `qt-host-windows-ucrt-gate`.
- **Status:** built & verified.

### G1316: Single-UCRT Windows Form B bundle, PE `.exe` export retention, and closed-set PE gates (`P6-C3`, `WS6-3`)
- **Kind:** IMPL (`P6-C3`, `NC-P6-2`) · **Specs:** `STUB-FORMAT.md` §1, §4; `PRESENTATION-PROFILE.md` §5.
- **Decision:**
  - Cross-built the complete Windows Form B stack against `hostPkgsWindowsFor` Qt 6.12.1 UCRT and `logos-core-nim` (`0ae48e689a0fee71c14bd62bf11352d15098bac5`, `mkLcnMember` / `mkLiblogosRuntime` / `mkLogosModuleHost` with `buildPkgs = hostPkgs`): `lcn-qt-host.exe` (`WIN32_EXECUTABLE` GUI subsystem `0x2`), `libexec/lcn-qt-host/lcn_qml_adapter.dll` (zero Qt, isolated outside `bin/`), `lcn_member.dll`, `LcnQt::guard*`, `Logos::DesignSystem`, `LcnQt::view_kit_qml`, `LcnQt::embed` (Form B only; `lcn-qt-view-host` and Linux Wayland Form A omitted on `WIN32`), and `tst_qt_host_shared_core_e2e.exe` + `libmock_embedder.dll` + `libevil_unlisted.dll`.
  - Exported `lcn_form_b_host_v1` (`include/lcn/form_b_host.h`) and `lcn_trusted_qt_host_v1` (`include/lcn/trusted_qt_host.h`) with `LCN_QT_HOST_API` (`__declspec(dllexport)` under `LCN_QT_HOST_EXPORTS=1`), compiled directly as executable sources with `ENABLE_EXPORTS ON` so MinGW retains both symbols in `lcn-qt-host.exe`'s PE Export Table (`P6-C3`).
  - Added build-time gates `checks.x86_64-linux.qt-host-windows-ucrt-gate` (verifying zero symlinks, zero `msvcrt.dll` across all 155 PE binaries, closed-set transitive PE imports against `bin/` + Windows OS DLLs, `lcn_qml_adapter.dll` isolation & zero Qt imports, `libmcfgthread-2.dll`/`libstdc++-6.dll`/`libgcc_s_seh-1.dll` presence, PE Export Table retention of `lcn_form_b_host_v1` + `lcn_trusted_qt_host_v1`, and `IMAGE_SUBSYSTEM_WINDOWS_GUI` `0x2` on `lcn-qt-host.exe`) and `checks.x86_64-linux.qt-host-windows-single-image` (verifying `liblcn_qt_embed.a` and `libmock_embedder.dll` link zero second copies of `LcnQt::guard*` or `Logos::DesignSystem`).
- **Status:** built & verified.

### G1317: `_WIN32` Form B host/embed/check hardening & verification evidence (`P6-C1`, `P6-C2`, `P6-C4`, `WS6-3`)
- **Kind:** IMPL + evidence (`P6-C1`, `P6-C2`, `P6-C4`, `GEMINI.md` Rule 5) · **Specs:** `PRESENTATION-PROFILE.md` §2.2, §5, §6, §7.6, §8; `TRUSTED-NATIVE.md` §1.
- **Decision:**
  - **`P6-C1` (`host/src/QtHostApp.cpp`):** Under `#if defined(_WIN32)` ONLY, allowlisted Windows `logos-core-nim` host-launcher flags (`--parent-handle=`, `--carrier=`, `--lock=`, `--listener=`, `--system=`) into `memberArgv` (never `qtArgv`); strictly rejected as unknown arguments on POSIX (verified by `tst_qt_host_e2e` and planted negative control `NC-P6-C1`).
  - **`P6-C2` (`check/src/beside.c`):** Hardened `_WIN32` `tn_open_max` (`trusted-native.list` and `embedder-module`) to open with `CreateFileW(..., FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS)` and reject `FILE_ATTRIBUTE_REPARSE_POINT` (NTFS symlinks, dangling symlinks, and directory junctions) and directories fail-closed as `TN_NOT_REGULAR` (verified by `run-w1.ps1`, `tst_embedder_policy.exe`, and planted negative control `NC-P6-C2`).
  - **`P6-C4` (`embed/src/FormAFileService.cpp`, `host/src/FormBViewBridge.cpp`):** Ported `splitParentAndBase` for Windows drive-letter and UNC paths (`/` and `\`), populated `SaveRecord.{dev,ino}` via `GetFileInformationByHandle` (`dwVolumeSerialNumber` + 64-bit `nFileIndexHigh`/`nFileIndexLow`, avoiding UCRT `_stat64.st_ino == 0`), implemented self-only DACL temp files + `CreatePipe` + `BCryptGenRandom` + `FlushFileBuffers` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`, and ported `FormBViewBridge::readPickedFile`/`readPickedFileExact` to GUI-thread-checked `ReadFile` `OVERLAPPED` positioned reads returning `{}` on `ERROR_HANDLE_EOF` (keeping `lcn_form_b_host_v1` ABI v1 unchanged via UCRT `_open_osfhandle`).
  - Ported `guard/src/ViewResources.cpp`, `host/src/ViewFiles.cpp` (component-by-component `FILE_FLAG_OPEN_REPARSE_POINT` walk + `GetFinalPathNameByHandleW` canonicalization + NTFS ADS `:` rejection), `host/src/CborMin.cpp` (Windows drive-letter non-root `resource_folder`), `host/src/HostPaths.cpp`, `host/src/ChannelWire.cpp`, and `embed/src/FormBEmbedder.cpp` (`GetProcAddress(GetModuleHandleW(nullptr), ...)`).
  - **Verification evidence:**
    - Full `x86_64-linux` `nix flake check` (38 checks including `format`, `tidy`, `guard-*`, `view-kit*`, `qt-host*`, `qt-embed*`, `qt-host-windows-ucrt-gate`, `qt-host-windows-single-image`, `w1-imports`) passed 100%.
    - Native Windows 11 x86_64 (`run-w1.ps1 -CiOnly` + `run-form-b-win.ps1`, scrubbed `PATH`) passed 100% (0 failures across all W1 checks + all 12 Form B suites including live `tst_qt_host_shared_core_e2e.exe` with real `logos_runtime.dll`, `lcn-qt-host.exe --group`, PE32+ format-1 stubs, `libevil_unlisted.dll` refusal, in-place upgrade, and 2 s Job Object short-stop-deadline kill + fresh PID recovery).
    - Planted negative controls verified failing for exact expected signals before restoring green: `NC-P6-C1`, `NC-P6-C2`, `NC-P6-C3`, `NC-P6-2a` (adapter in `bin/`), `NC-P6-2b` (`msvcrt.dll` injection), `NC-P6-7` (`ViewFiles.cpp` reparse point), `NC-P6-C4` (`FileIndex = 0`), `NC-P6-8` (`TrustedDialog` guard).
    - Untested gap recorded honestly: local macOS `nix flake check` was not run because local `/` free space (13 GiB) is below the 27 GiB floor; macOS CI covers `aarch64-darwin`.
- **Status:** verified.

### G1318: Spec upgrade `6cac8335` -> `513c8faa` (C ABI v7, RC v5 `schema_root`, IC v2, byte-identical format-1 stubs)
- **Kind:** SPEC + IMPL · **Specs:** `INTERFACE §2.6, §2.9.3, §5.1, §5.2` (`513c8faa`), `PM §4.3`, `STUB-FORMAT.md` §1, §6.
- **Decision:**
  - Upgraded `logos-qt-host` (`lcn-qt-host`, `lcn-qt-view-host`, `liblcn_qml_adapter`, `lcn-view-kit`, `lcn-qt-embed`, `lcn-qt-embed-form-b`, and all test harnesses) to C ABI v7 (`LOGOS_C_MAPPING_REVISION == 7u`), Runtime Control vtable v5 (`LOGOS_RUNTIME_CONTROL_VTABLE_ABI_VERSION == 5u`, 32-byte `schema_root`, 6-arg `connect_remote`), and Invocation Context v2 (`LOGOS_INVOCATION_CONTEXT_ABI_VERSION == 2u`, tagged union `logos_caller_view_t`, `LOGOS_CALLER_ADMISSION == 3u`), plus updated Common Schema (`1058e9bc...` with `logos.value_commitment`) and Package Manifest schema root (`ee02d7bf...` via `lcn-pkg`).
  - Added single-source-of-truth `kExpectedRuntimeControlSchemaRoot` (`7cef5097...`) to `host/src/QtViewConfigRoots.hpp`, recomputed directly from `logos_sdk_common/contracts/rc_types` (`rcSchema().root`) in `tests/names/config_roots_ref.nim` and verified byte-for-byte on every build by `checks.<sys>.qt-host-config-roots`.
  - Enforced `INTERFACE §5.2` / `IFC-0986` in `qmlAdapterInitImpl()` (`host/src/QmlAdapter.cpp`) via `::logos::sdk::abi_check::check_runtime_control(input->runtime_control, kExpectedRuntimeControlSchemaRoot)`: whenever a `runtime_control` binding is supplied, vtable ABI version (v5), `struct_size`, 32-byte `schema_root`, and required operations are validated before calling any operation through the binding (`LOGOS_ERR_VERSION_MISMATCH` + null context on version/size/`schema_root` mismatch; `LOGOS_ERR_MODULE` + null context on null vtable/state/op). Also enforced in live core E2E `ctrlModuleInit()`.
  - Confirmed `lcn-viewstub` format-1 stubs do not dereference Runtime Control or invocation structs and remain 100% byte-identical across all 4 platforms (`tests/vectors/format1.txt` untouched and green).
- **Status:** built & verified.

### G1496: Specs `513c8faa` -> `91b1e4cd` (C ABI v8, RC v6)
- **Kind:** SPEC · **Amends:** the numbers and the root in `G1318` · **Specs:** `INTERFACE` §2, §5.2 and `RUNTIME` §9.3.2 (`91b1e4cd`), `STUB-FORMAT.md` §1.
- **Decision:**
  - Built against C mapping revision 8 and Runtime Control vtable 6. One operation of the vtable is different: `connect_remote` does not give the admission's deadline any more. Nothing here calls it; only the two stand-ins for the Runtime in the tests have it.
  - The root of `logos.runtime_control` is `75f863b6...` (was `7cef5097...`). `tests/names/config_roots_ref.nim` computes it from the locked `logos-sdk-common`, and `checks.<sys>.qt-host-config-roots` compares it.
  - Native code checks the version and the root of the Runtime that it is given (`G1318`), so what was built before refuses a Runtime of `91b1e4cd`. Everything native has to be built again: the host with its adapter, an embedder, a native module, and so an app's backend. Sources stay as they are.
  - A view's package stays as it is. The host brings the adapter, and the package holds no root of Runtime Control. Format 1 stubs are the same bytes: `tests/vectors/format1.txt` is untouched.
- **Status:** built.

### G1484: Form A: the embedder works out each key, and a view gets it by an interface of ours that has events only
- **Kind:** IMPL · **Amends:** `G1068` (which interfaces the compositor offers) · **Specs:** `PRESENTATION-PROFILE.md` §4, §9, §10; `schema/lcn-view-keyboard-v1.xml`.
- **Why:** On Linux the shell and every app typed by the US layout, whatever keyboard the person has. Qt's compositor takes the key events of the whole program and works them out again by a layout of its own, which is `us` (`qwaylandcompositor.cpp` l.96-138, Qt 6.12.1); with no keyboard files where it runs it ends the program there. A view got the layout by `wl_keyboard` and worked out letters itself: no dead keys, no Compose key, a held key typed once, and the number pad, Page Up and Down and F1 to F12 were unknown keys.
- **Decision:**
  - **The embedder's own keys:** `FormACompositor` installs a plain `QWindowSystemEventHandler` before it makes the compositor. Qt takes the compositor's only when there is none yet (`qwindowsysteminterface.cpp` l.172). It is private to Qt: `theProgramsOwnKeysStayAsTyped` is red when an update of Qt changes it. When another handler was there first, `start` refuses and says why.
  - **A view's keys:** a seventh global, `lcn_view_keyboard_v1`. It says which key (Qt's own number), what is held, what it types, whether it went down, up or repeats, and when the view gets or loses the keyboard. `WaylandViewSurface` does not ask for `wl_keyboard` any more, and a host that does gets none: Qt's would answer with a layout. Qt's seat keeps its own: Qt's compositor uses it without a check when the program goes into the background (`qwaylandcompositor.cpp` l.1139-1147).
  - **Events only.** A view gets nothing that it could send to the embedder, so the interface adds nothing to attack. `socketlessAndGlobalFilter` is red when it gets a request. The ways that need no seventh global: a layout that the embedder makes up as the person types (the keyboard library stays in the confined host and reads new text all the time, and cannot tell a repeat), or the desktop's own layout handed on (dead keys would need their table and the person's language in the confined host).
  - **Only its own keys.** The view hears a release or a repeat only of a key that went down while it had the keyboard: the last letter of a password typed into the embedder may come up after the focus has moved. Its keys that are down are released before the keyboard leaves it.
  - **Dead keys and Compose** are done here, by libxkbcommon's table for the person's language (`LC_ALL`, `LC_CTYPE`, `LANG`; the US table when there is none for it), or the person's own (`XCOMPOSEFILE`, `~/.config/XCompose`, `~/.XCompose`), which the embedder reads and no view. Qt does them only in a field that takes input methods, and then a password typed into an app would pass through one. So a view takes no input method, as before (§9 of the profile).
  - **Tab stays in the view.** Qt moved the focus to the embedder's next field before the view heard of the key. A view cannot hand a key back, so the embedder has a key of its own that leaves it: F6 in Basecamp, which a view does not hear of (`docs/VIEW-KIT.md`). The embedder's own shortcuts come first (`formATheEmbeddersShortcutsComeFirst`), and unlike a field in a `QQuickWidget` a view's cannot claim one for itself: so the embedder takes none that typing needs.
  - **Not in it: the key's other readings.** Qt's plugins for X and Wayland offer them to an ordinary window, so that "Ctrl++" starts on a US keyboard too, where + needs Shift. In a view it does not (§9 of the profile). A new event can carry them, with the text of input methods.
  - **What is held at a click or a turn of the wheel** goes ahead of it in an event of its own: the key may have gone down before the view had the keyboard, or the view may not have it at all. A move of the pointer says it only to the view that has the keyboard: another one would learn when the person types a capital elsewhere.
  - **Profile 2,** since a host of profile 1 would wait for its keys at `wl_keyboard`: refused by version, with the reason.
  - **A contract's names in QML are made without the C library's letters.** The embedder's host has the person's `LC_CTYPE` now, and in Turkish, Azerbaijani, Crimean Tatar, Kurdish and Tatar glibc's `toupper` leaves `i` as it is: `list_installed` would be `listinstalled` for a page there. No other letter function that this repository uses differs in any UTF-8 language of glibc 2.44.
- **Status:** built; verified by `tst_form_a_compositor` and `tst_form_a_e2e`: keys do in a view what they do in an ordinary window of Qt. `tst_contract_names` makes the names in Turkish.

### G1487: On Linux every window of the Qt host is drawn by Qt Quick's software renderer
- **Kind:** IMPL · **Specs:** none. **Asked again** after the first Linux release.
- **Decision:** `QtHostApp` sets `QSGRendererInterface::Software` for both programs, so for the views and for the shell's own window. It was so from their first commit (`G1180`); this row gives the reasons.
- **Why:**
  - A confined view has no graphics device (`G1185`).
  - The shell's window could have one. But the driver is the system's, and a program that Nix built runs with its own C library. Where the two do not go together there is no window. That is the one fault here that no version of ours could cure, and it would hit the window that asks for a person's consent.
  - The shell and the views look the same, which is what the maker of a theme tries once.
- **What it costs:** the processor draws everything, and the renderer leaves out every effect without a word. The design system's icons, artwork and cards were drawn by effects and showed nothing until its `8ddc2ba4` (`G1485`), locked here. Icons are brighter on Linux than elsewhere, because the effect darkens the colour by the gray of the icon's file. `docs/VIEW-KIT.md` says to app makers what is left out.
- **Before a change:** a measured time for a full window at 4K with a pixel ratio of 2, by this renderer; a way back to it where no driver works; and how a view's picture, which the processor draws, gets into a window that a graphics card draws.
- **Status:** built; the design system runs all its tests a second time with this renderer.

---

| Row | Title | Kind | Section |
|---|---|---|---|
| G1140 | the repository, local and cheap to rename | IMPL | repo |
| G1141 | releases name their core revision; released vectors only grow | IMPL | repo |
| G1142 | `hostPkgs`, one nixpkgs for the Qt host's process | IMPL | repo |
| G1143 | one emitter, in C, with a C interface | IMPL | stub |
| G1144 | format 1, common to every platform | SPEC + IMPL | stub |
| G1145 | format 1, darwin-arm64 | IMPL | stub |
| G1146 | the adapter's two entry points are part of format 1 | IMPL | stub |
| G1147 | format 1, linux-x86_64 | IMPL | stub |
| G1148 | format 1, linux-aarch64 | IMPL | stub |
| G1149 | format 1, windows-x86_64 | IMPL | stub |
| G1150 | marks: IBT/SHSTK, BTI/GCS, CETCOMPAT; no CFG | IMPL | stub |
| G1151 | darwin-x86_64 is not in v0.1.0 | IMPL | stub |
| G1152 | the before-load check: a computed stub digest, or the list | IMPL | check |
| G1153 | the list is found from the program's own location, only | IMPL | check |
| G1154 | the list's syntax: one spelling per entry | IMPL | check |
| G1155 | W1, what Windows 11 does with stubs | evidence | stub |
| G1156 | the loader tests | IMPL | tests |
| G1157 | the name test is exhaustive and against common | IMPL | tests |
| G1158 | `hostPkgs` on its own nixpkgs, release-26.11; a UCRT Windows set | decision | repo |
| G1159 | the guard library: the port's sandbox, window guard and prompt keys | IMPL | guard |
| G1160 | the QML module list from logos-view-module-runtime, source only (temporary) | IMPL | guard |
| G1161 | the embedder names itself; the library names no program | IMPL | guard |
| G1162 | `LcnQt::guard_headers`, header-only | IMPL | guard |
| G1163 | the QML resource checks, in C++, before a view's engine exists | IMPL | guard |
| G1164 | the port's tests, moved with the code | IMPL | guard |
| G1165 | Qt 6.12.1: what changed for a view, and the rows that hold it | evidence + IMPL | guard |
| G1166 | the trusted-dialog helper; no view takes a key or the focus while one is open | IMPL | guard |
| G1167 | Qt's own text-editing menu in a view | IMPL | guard |
| G1180 | single-image Qt host programs (`lcn-qt-view-host`, `lcn-qt-host`) and `lcn_trusted_qt_host_v1` | IMPL | host |
| G1181 | pure-C zero-Qt forwarding `liblcn_qml_adapter` shim bound at host startup | IMPL | host |
| G1182 | strict RFC 8949 §4.2.1 deterministic CBOR decoder (`CborMin`) and one-line `title` rules | IMPL | host |
| G1183 | symlink-refusing `openat(..., O_NOFOLLOW)` resource containment and PNG `IHDR` verification | IMPL | host |
| G1184 | host startup, CLI flag hygiene, event-loop handoff, and `--sandbox` `extra.read_only` | IMPL | host |
| G1185 | Form A Linux view rendering (`QQuickRenderControl` + `libwayland-client`) & socketless `FormACompositor` (`wl_shm` `SIGBUS` guard) | IMPL | embed |
| G1186 | Form A control channel wire protocol (`qt-host.presentation.2`) and exact-slice `SCM_RIGHTS` framing | IMPL | host/embed |
| G1187 | single-image `LcnQt::embed` coupling via `lcn_trusted_qt_host_v1` (`register_channel_handler` & `register_trusted_dialog_observer`) | IMPL | host/embed |
| G1188 | Form A §8 embedder-mediated file pick and `dirFd`-anchored atomic pipe save (`FormAFileService`) | IMPL | embed |
| G1189 | Q3 live sandboxed `logos-core-nim` Runtime Form A integration evidence | evidence | embed |
| G1210 | canonical `qml_imports.hpp` owned by `logos-qt-host` (retires `G1160`) | IMPL | view-kit |
| G1211 | view module declaration, `lcn-view-kit` staging/packaging, and PM §4 / D1 integration | SPEC + IMPL | view-kit |
| G1212 | unified Qt-free build-time QML & resource checker (`logos-qml-check`) | IMPL | view-kit |
| G1213 | Qt-free view-kit flake layering (`Q2-C7` preserved) | IMPL | view-kit |
| G1214 | in-view `Popup.Item` text-control context menu (`Logos.ViewKit`) across Form A and Form B | IMPL | view-kit-qml |
| G1215 | multi-module `merge-manifest` for backend + view `.lgx` packages | IMPL | view-kit |
| G1216 | Q5 verification & planted negative control evidence (`NC-Q5-1`..`NC-Q5-5`) | evidence | view-kit |
| G1217 | custom `lcnSecretField` `QWidget` protection in `TrustedDialog` (`B1-C2`) | IMPL | guard |
| G1218 | pre-sandbox bundle-local Qt paths, ambient env exclusion, beside-program embedder name, and `lcn-qt-view-host` `trustedList = nullptr` (`B1-C4`, `B1 §0.3`) | IMPL | host |
| G1219 | `Logos.View 1.0` over `S1` `RouteSet` (zero `Host.prompt`, `O4`) and static `Logos::DesignSystem` in single-image Qt hosts (`B2-C1`, `B2-C2`) | IMPL | host |
| G1220 | `lcn-qt-host --group` multi-member shared host on `liblcn_member` v3 (`Q4-C1`, `Q4-C3`) | AMEND + IMPL | host |
| G1221 | `QmlAdapter` multi-member keying & `IFormBSurfaceSink` decoupling | IMPL | host |
| G1222 | publisher-owned embedder-role selection (`embedder-module` & `lcn_tn_distinct_modules`, `Q4-C4`) | IMPL | check/host |
| G1223 | pure-C `lcn_form_b_host_v1()` process-local registry ABI & `QQuickWidget` lifetime (`Q4-C2`, `Q4-C5`, `Q4-C6`) | IMPL | host |
| G1224 | revised `G1109` Form B withdraw, `hasActiveJsFrame`, and bounded shutdown drain | IMPL | guard/host |
| G1225 | multi-view Form B trusted-dialog isolation (`PRESENTATION-PROFILE.md` §7.6 rule 6, `Q4-C6`) | IMPL | host |
| G1226 | cross-platform `LcnQt::embed` (`FormBEmbedder` & POSIX-portable `FormAFileService`, `Q4-C5`) | IMPL | embed |
| G1227 | Q4 verification & planted negative control evidence (`NC-Q4-1`–`NC-Q4-7`) | evidence | host/embed |
| G1315 | Windows UCRT Qt 6.12.1 cross-overlay via `logos-nix` `crossOverlays` (`WS6-3`) | IMPL | repo/nix |
| G1316 | single-UCRT Windows Form B bundle, PE `.exe` export retention, and closed-set PE gates (`P6-C3`) | IMPL | host/nix |
| G1317 | `_WIN32` Form B host/embed/check hardening & verification evidence (`P6-C1`, `P6-C2`, `P6-C4`) | IMPL + evidence | check/guard/host/embed |
| G1318 | Spec upgrade `6cac8335` -> `513c8faa` (C ABI v7, RC v5 `schema_root`, IC v2, byte-identical format-1 stubs) | SPEC + IMPL | host/tests/abi |
| G1496 | Specs `513c8faa` -> `91b1e4cd` (C ABI v8, RC v6) | SPEC | host/tests |
| G1484 | Form A: the embedder works out each key, and a view gets it by `lcn_view_keyboard_v1`, which has events only (amends `G1068`) | IMPL | host/embed |
| G1487 | On Linux every window of the Qt host is drawn by Qt Quick's software renderer | IMPL | host |
