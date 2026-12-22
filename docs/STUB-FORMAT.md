# View-stub format 1

A view has no native code of its own. Its native artifact is a **stub**: a small library generated from the
module name and nothing else. It exports the three identity and lifecycle symbols of INTERFACE §4.5 and
forwards `init` and `destroy` to the Qt host's QML adapter. The stub's bytes depend only on three things: the
module name, the format (1) and the platform. So the Qt host's before-load check, the view kit and Basecamp's
installer all compute the same digest (DECISIONS G1143, G1144).

The emitter is `liblcn_viewstub` (`stub/include/lcn/viewstub.h`) and its command is `lcn-viewstub`. It is the
only implementation of this document. Format 1 PE32+ DLL stubs (`windows-x86_64`) are verified both by the W1
loader suite (`run-w1.ps1`) and inside the Qt 6.12.1 UCRT Form B host (`lcn-qt-host.exe --group` +
`libexec/lcn-qt-host/lcn_qml_adapter.dll`, `G1315`–`G1317`). Where the two disagree, the vectors (§6) decide, and the
disagreement is a bug in this document.

Specs are cited at logos-lips `513c8faa` (originally `6cac8335`; format-1 stubs do not dereference Runtime Control or invocation structs and remain byte-identical under C ABI v7 / RC v5 / IC v2).

## 1. Common to every platform (G1144, G1146)

**Input.**
- The module name must be a runtime module name: `[a-z][a-z0-9_]*`, at most 64 bytes, and containing neither
  `_call_` nor `_publish_` (RUNTIME l.284-285).
- It must not begin with `logos_`, which is reserved for system modules (INTERFACE l.252); views are not
  system modules.
- Any other input is refused, and nothing is written.

**Exports.** Exactly three. `<C>` is the module projection of INTERFACE l.666-670: an underscore that is
followed by another underscore, or that ends the name, becomes `_U` (`a__b_` → `a_U_b_U`).

| Symbol | Does |
|---|---|
| `logos_<C>_MODULE_name` | returns the address of the module name, held NUL-terminated in the stub's read-only data |
| `logos_<C>_MODULE_init` | `init(input, out_context)` (INTERFACE l.1616-1634): loads the name's address into the next argument register and jumps to `lcn_qml_adapter_init` |
| `logos_<C>_MODULE_destroy` | `destroy(context)`: the same, to `lcn_qml_adapter_destroy` |

- There are no provider symbols.
- **There is no `_MODULE_apply_configuration`.** The hook is optional (INTERFACE l.1520), so a view of format 1
  never declares live reconfiguration. The view kit refuses a view that does.

**The forwarding.** `logos_result_t` is 32 bytes, so it comes back through memory. The name goes in the first
free argument register:

| ABI | result through | `init`: name in | `destroy`: name in |
|---|---|---|---|
| arm64 (Mach-O, ELF) | `x8` | `x2` | `x1` |
| x86-64 System V | hidden first argument, `rdi` | `rcx` | `rsi` |
| Windows x64 | hidden first argument, `rcx` | `r9` | `rdx` |

The jump is a tail jump through an import slot. The stub never touches the stack or the return address, so the
adapter returns straight to the stub's caller.

**The adapter's entry points are part of format 1.** They are declared in `include/lcn/qml_adapter.h` and stay,
with these exact signatures, for as long as any host accepts format 1:

```c
logos_result_t lcn_qml_adapter_init(const logos_module_init_input_t *input,
                                    logos_module_context_t **out_context, const char *module);
void lcn_qml_adapter_destroy(logos_module_context_t *context, const char *module);
```

**How the adapter is imported.**
- It is imported by library name, never by path: `@rpath/liblcn_qml_adapter.dylib`, `liblcn_qml_adapter.so`
  (`DT_NEEDED`), or `lcn_qml_adapter.dll`.
- Binding is eager everywhere. A process that has not loaded the adapter, and cannot find it, refuses the stub
  at load, before any of the stub's code could run.
- Only the Qt host may have the adapter where a stub can find it. It must not be on a library path or `PATH`,
  not beside a plain Module Host, and no other program may have an `LC_RPATH` to its folder. Nor may it be in
  `/usr/local/lib`: dyld looks there for an `@rpath` library when no `LC_RPATH` finds it (seen in the macOS
  run, with no `LC_RPATH` at all).

**The import slots are read-only after the load** on every platform:
- Mach-O: `__DATA_CONST` with `SG_READ_ONLY`.
- ELF: `PT_GNU_RELRO`.
- PE: the IAT lies in the read-only `.rdata`.

**Nothing depends on the time, the machine, the locale or the environment.** Every timestamp is zero or fixed.

**Digest.** BLAKE3-256 of the whole file: the Loader's artifact digest, under the suite
`logos.hash-suite.blake3-256`.

**Sizes.** A stub is at most 65,536 bytes (`LCN_VS_MAX_SIZE`).

## 2. darwin-arm64: Mach-O (G1145)

This is the qt-host spike's layout (G1108), byte for byte. The C port gives the spike's four recorded digests
for the names that are still valid: `spike_shell`, `spike_view`, `spike_block` and `a__b_`.

**Header.** An `MH_DYLIB` for `CPU_TYPE_ARM64` / `ALL`, with flags
`MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL | MH_NO_REEXPORTED_DYLIBS`, followed by 12 load commands in this order:

| Load command | Contents |
|---|---|
| `__TEXT` | vm and file `0..0x4000`, r-x; sections `__text` (40 bytes of code; align 2^2; `S_ATTR_PURE_INSTRUCTIONS \| S_ATTR_SOME_INSTRUCTIONS`) and `__cstring` (the name; align 2^0; `S_CSTRING_LITERALS`) |
| `__DATA_CONST` | `0x4000..0x8000`, rw-, `SG_READ_ONLY`; section `__got`, 16 bytes, align 2^3, `S_NON_LAZY_SYMBOL_POINTERS`, indirect symbols 3 and 4 (`reserved1` 0) |
| `__LINKEDIT` | from `0x8000`, r--; file size exact, vm size rounded up to `0x4000` |
| `LC_DYLD_INFO_ONLY` | bind opcodes and the export trie; no rebase, weak or lazy binds |
| `LC_ID_DYLIB` | `@rpath/lib<module>.view.dylib`, current and compatibility version 1.0.0 |
| `LC_LOAD_DYLIB` | `@rpath/liblcn_qml_adapter.dylib` (ordinal 1), current and compatibility version 0 |
| `LC_LOAD_DYLIB` | `/usr/lib/libSystem.B.dylib` (ordinal 2), current version 1345.0.0, compatibility version 1.0.0 |
| `LC_SYMTAB` | 5 symbols |
| `LC_DYSYMTAB` | 3 external defined symbols, 2 undefined ones, 2 indirect symbols |
| `LC_UUID` | the first 16 bytes of BLAKE3(`"logos.view-stub\0" module "\0" "1\0" "darwin-arm64"`), with RFC 9562 version 8 and variant bits |
| `LC_BUILD_VERSION` | macOS, minos and sdk 12.0, no tools |
| `LC_CODE_SIGNATURE` | covers the whole file before the signature |

Each segment's `maxprot` equals its `initprot`. Each of the three dylib commands has timestamp 2.
`LC_DYLD_INFO_ONLY` and `LC_SYMTAB` give the padded sizes of the parts they point to (below), and
`LC_CODE_SIGNATURE`'s size includes the signature's padding to 16 bytes.

**Code.** The code starts at the first 16-byte boundary after the load commands, with the name right after it:
- `name`: `adr x0, name; ret`
- `init`: `adr x2, name; adrp x16, got; ldr x16, [x16, #8]; br x16`
- `destroy`: `adr x1, name; adrp x16, got; ldr x16, [x16]; br x16`

**`__got`.** Slot 0 holds `_lcn_qml_adapter_destroy` and slot 1 `_lcn_qml_adapter_init`. dyld binds both at
load.

**`__LINKEDIT`**, in this order:
1. The bind opcodes, padded to 8: dylib ordinal 1, type pointer, segment 1 at offset 0; then for
   `_lcn_qml_adapter_destroy` and `_lcn_qml_adapter_init` in turn, the symbol (no flags) and a bind; then done.
2. The export trie: a root with one edge, `_logos_<C>_MODULE_`, to a node with three edges, `destroy`, `init`
   and `name`. Offsets are ULEB128, laid out until they are stable. Padded to 8.
3. The symbol table: the three exports in the trie's order (`destroy`, `init`, `name`), each `N_SECT | N_EXT`
   in section 1 with `n_desc` 0; then the two imports, `destroy` then `init`, each `N_UNDF | N_EXT` with
   `n_desc` naming library ordinal 1.
4. The indirect symbol table, padded to 8.
5. The string table: `" \0"`, then the names in the symbol table's order. Padded to 8.
6. The signature, at the next 16-byte boundary.

**The signature** is ad hoc and written by the emitter, so no `codesign` runs at install or load:
- an embedded signature with two slots: a CodeDirectory, then an empty requirements blob;
- CodeDirectory version `0x20400`, flags `CS_ADHOC`;
- identifier `logos.view.<module>`;
- SHA-256 over 4 KiB pages, with two special slots (requirements, then an empty Info.plist slot);
- `execSegLimit` `0x4000`;
- no team identifier and no CMS blob;
- every CodeDirectory field not named here is 0.

The file is padded to a 16-byte boundary.

There is no marking for branch-target or pointer authentication, since arm64e is not used.

## 3. linux-x86_64 and linux-aarch64: ELF (G1147, G1148)

**Header.** An ELF64 little-endian `ET_DYN` with no entry point, for `EM_X86_64` or `EM_AARCH64`: OS/ABI 0 (System
V), ABI version 0, `e_flags` 0, `e_shstrndx` 10. The page `P` is 4 KiB on x86-64 and **64 KiB on aarch64**, so
code and data never share a page on 16 or 64 KiB kernels.

**File order:**
1. The ELF header.
2. Seven program headers.
3. `.note.gnu.property` (32 bytes): name size 4, descriptor size 16, `NT_GNU_PROPERTY_TYPE_0`, `"GNU\0"`, then
   one property (the mark of §5, 4 bytes of data) padded to 8.
4. `.hash` at the next 8-byte boundary.
5. `.dynsym` (6 symbols).
6. `.dynstr`: NUL, the stub's soname, `liblcn_qml_adapter.so`, the three exports (`destroy`, `init`, `name`),
   then the two imports (`destroy`, `init`), each NUL-terminated.
7. `.rela.dyn` at the next 8-byte boundary.
8. `.text` (68 bytes) at the next 16-byte boundary.
9. The name.
10. `.dynamic` (13 entries) at the next 8-byte boundary.
11. `.got` (16 bytes).
12. `.shstrtab`: NUL, then the section names in section order.
13. Eleven section headers at the next 8-byte boundary.

Up to and including the name, file offset equals address.

**Program headers:**

| Type | Covers | Flags | Align |
|---|---|---|---|
| `PT_LOAD` | offset and address 0, through the name | R X | `P` |
| `PT_LOAD` | `.dynamic` and `.got`, mapped at file offset + `P`; memory size runs to `2P` | R W | `P` |
| `PT_DYNAMIC` | `.dynamic` | R W | 8 |
| `PT_NOTE` | the property note | R | 8 |
| `PT_GNU_PROPERTY` | the property note | R | 8 |
| `PT_GNU_STACK` | (none) | R W, never X | 16 |
| `PT_GNU_RELRO` | the same range as the RW `PT_LOAD`, ending at `2P` | R | 1 |

Each `p_paddr` equals its `p_vaddr`. `PT_GNU_RELRO` ends on a page boundary inside the RW segment's memory. glibc rounds the end of RELRO down to a
page, so a shorter one would silently not protect the GOT.

**Dynamic section.**

| Entry | Value |
|---|---|
| `DT_NEEDED` | `liblcn_qml_adapter.so` |
| `DT_SONAME` | `lib<module>.view.so` |
| `DT_HASH` | the SysV `.hash`: one bucket, every symbol chained from the last down to the first |
| `DT_STRTAB`, `DT_SYMTAB`, `DT_STRSZ`, `DT_SYMENT` | the string and symbol tables |
| `DT_RELA`, `DT_RELASZ`, `DT_RELAENT` | two `R_X86_64_GLOB_DAT` or `R_AARCH64_GLOB_DAT` relocations: GOT slot 0 gets `lcn_qml_adapter_destroy`, slot 1 `lcn_qml_adapter_init` |
| `DT_FLAGS` | `DF_BIND_NOW` |
| `DT_FLAGS_1` | `DF_1_NOW` |

There is no `DT_RUNPATH` and no `DT_RPATH`.

**Symbols.** In order: the null symbol (all zero); `…_destroy`, `…_init` and `…_name`; then
`lcn_qml_adapter_destroy` and `lcn_qml_adapter_init`. All five are `STB_GLOBAL`, `STT_FUNC`, `STV_DEFAULT`.
- The exports are in `.text` (section 6), with the function's address and its size: `name` 12 bytes, `init` and
  `destroy` 17 bytes on x86-64 and 20 on aarch64.
- The imports are `SHN_UNDEF`, with value and size 0.

**Code.** Offsets within `.text`: `name` at 0, `init` at 16, `destroy` at 48. Padding is `int3` on x86-64 and
zero on aarch64.
- x86-64:
  - `name`: `endbr64; lea rax, [rip+name]; ret`
  - `init`: `endbr64; lea rcx, [rip+name]; jmp [rip+got1]`
  - `destroy`: `endbr64; lea rsi, [rip+name]; jmp [rip+got0]`
- aarch64:
  - `name`: `bti c; adr x0, name; ret`
  - `init`: `bti c; adr x2, name; adrp x16, got1; ldr x16, [x16, #lo12]; br x16`
  - `destroy`: the same with `x1` and `got0`

**Section headers** are kept so that `readelf`, `nm -D` and `objdump -T` work. Each has its section's address,
file offset and exact size; `.shstrtab`, which is not loaded, has address 0, and the null header is all zero:

| # | Name | Type | Flags | Link | Info | Align | Entry size |
|---|---|---|---|---|---|---|---|
| 0 | (null) | `SHT_NULL` | | 0 | 0 | 0 | 0 |
| 1 | `.note.gnu.property` | `SHT_NOTE` | A | 0 | 0 | 8 | 0 |
| 2 | `.hash` | `SHT_HASH` | A | 3 | 0 | 8 | 4 |
| 3 | `.dynsym` | `SHT_DYNSYM` | A | 4 | 1 | 8 | 24 |
| 4 | `.dynstr` | `SHT_STRTAB` | A | 0 | 0 | 1 | 0 |
| 5 | `.rela.dyn` | `SHT_RELA` | A | 3 | 0 | 8 | 24 |
| 6 | `.text` | `SHT_PROGBITS` | AX | 0 | 0 | 16 | 0 |
| 7 | `.rodata` (the name) | `SHT_PROGBITS` | AMS | 0 | 0 | 1 | 1 |
| 8 | `.dynamic` | `SHT_DYNAMIC` | WA | 4 | 0 | 8 | 16 |
| 9 | `.got` | `SHT_PROGBITS` | WA | 0 | 0 | 8 | 8 |
| 10 | `.shstrtab` | `SHT_STRTAB` | | 0 | 0 | 1 | 0 |

The `.rela.dyn` relocations have addend 0 and name symbols 4 and 5.

## 4. windows-x86_64: PE32+ DLL (G1149)

**Headers.** The first 0x200 bytes hold all of these:
- a DOS header with only `MZ` and `e_lfanew` = 0x40 (no DOS program);
- `PE\0\0`;
- the COFF header: AMD64, 2 sections, timestamp 0, characteristics `EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL`
  (`RELOCS_STRIPPED` clear);
- the PE32+ optional header:
  - linker version 0.0;
  - size of code 0x200, of initialized data the raw size of `.rdata`, of uninitialized data 0;
  - **no entry point** (no `DllMain`); base of code 0x1000;
  - image base 0x180000000;
  - section alignment 0x1000, file alignment 0x200;
  - OS and subsystem version 6.0, image version 0.0, `Win32VersionValue` 0, subsystem `WINDOWS_GUI`;
  - size of image 0x2000 plus `.rdata` rounded up to 0x1000; size of headers 0x200;
  - checksum 0;
  - DLL characteristics `HIGH_ENTROPY_VA | DYNAMIC_BASE | NX_COMPAT`;
  - stack reserve 0x100000 and commit 0x1000, heap reserve 0x100000 and commit 0x1000, loader flags 0;
  - 16 data directories, of which only these are used: export (its size runs from the directory to the end of
    the last export name), import (40 bytes: the descriptor and the null one), debug (28 bytes, one entry) and
    IAT (24 bytes);
- the two section headers. `.text` has virtual size 65 and raw size 0x200; `.rdata` has its exact size as virtual
  size and that rounded up to 0x200 as raw size. Relocation and line-number fields are 0.

**`.text`**: RVA 0x1000, raw offset 0x200, 65 bytes, `CNT_CODE | MEM_EXECUTE | MEM_READ`.
- `name` (at 0): `endbr64; lea rax, [rip+name]; ret`
- `init` (at 16): `endbr64; lea r9, [rip+name]; jmp [rip+iat1]`
- `destroy` (at 48): `endbr64; lea rdx, [rip+name]; jmp [rip+iat0]`
- Padding is `int3`.

**`.rdata`**: RVA 0x2000, raw offset 0x400, `CNT_INITIALIZED_DATA | MEM_READ`. In order:
1. The IAT: 3 slots. Slot 0 is `lcn_qml_adapter_destroy`, slot 1 `lcn_qml_adapter_init`, slot 2 the terminator.
2. The import directory: one descriptor (lookup table, name and IAT; timestamp and forwarder chain 0), then the
   null one.
3. The lookup table, the same as the IAT before binding.
4. The two hint/name entries (hint 0, each at a 2-byte boundary).
5. `lcn_qml_adapter.dll`.
6. The module name.
7. At a 4-byte boundary, the export directory (characteristics, timestamp and version 0, base 1, 3 functions,
   3 names), its address, name pointer and ordinal tables (ordinals 0, 1, 2), the export DLL name `lib<module>.view.dll`, and the three export names, sorted:
   `destroy`, `init`, `name`.
8. At a 4-byte boundary, the debug directory, with one `IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS` (20) entry
   (characteristics, timestamp and version 0), and its 4 bytes of data: `CETCOMPAT`.

**No base relocations.** All code is RIP-relative and every table holds RVAs, so a stub needs no fix-up when it
moves. W1 loaded 50 stubs, which share one preferred base, into one process at once on Windows 11. With
`RELOCS_STRIPPED` clear and no `.reloc` directory, every one of them loaded and worked.

There are no resources, no unwind data (no function touches the stack), no load-configuration table and no
Authenticode signature.

## 5. Marks (G1150)

The stub's code is fit for shadow stacks and branch-target checks. Every entry point starts with `endbr64` or
`bti c`; the jumps to the adapter go through `x16` on arm64; nothing touches the return address. So format 1
marks:

| Platform | Mark |
|---|---|
| ELF x86-64 | `GNU_PROPERTY_X86_FEATURE_1_AND` = IBT \| SHSTK |
| ELF aarch64 | `GNU_PROPERTY_AARCH64_FEATURE_1_AND` = BTI \| GCS |
| PE | `CETCOMPAT`, through the debug entry |
| Mach-O | none |

**Control Flow Guard is left out on purpose.** It needs a load-configuration table, and only a host in CFG's
strict mode would refuse a stub without one.

A wrong mark would be worse than none, because the mark turns the checks on. The tests therefore run the stub
with the checks on where a platform turns them on:
- **BTI:** aarch64 under `qemu-aarch64 -cpu max`, where glibc maps the stub `PROT_BTI` and a call that skips
  `bti c` traps. The native aarch64 run (CI) does the same where the CPU has BTI.
- **Shadow stack:** x86-64 under a host built with `-fcf-protection=full`, with glibc asked to turn it on.
- **IBT: by reading only.** Linux does not enforce IBT for user programs, so no run has. The `endbr64` at each
  entry is checked in the bytes.
- **GCS:** the mark is checked by `readelf`; no run had GCS on.
- **Windows: no run had CET on,** strict or not: the test host is not marked CET-compatible. The stub never
  touches the return address, so none is expected to matter.

## 6. Vectors and compatibility

**The vectors.**
- `tests/vectors/format1.txt` records, for every name of `tests/vectors/names.txt` and every platform, the
  stub's size and BLAKE3-256.
- It is generated by `tools/regen-vectors` from the emitter and never typed by hand.
- Every platform's test run compares all four platforms' stubs with it. So a Windows-built or Linux-built
  emitter must give the Mac's bytes, and the other way round.

**At a release**, `tools/regen-vectors --release` adds the vectors to `tests/vectors/released/format1.txt`.
- That file is only ever added to.
- A check holds the emitter to every line in it.

**Another layout is another format.** A changed byte in a released vector is never a fix to format 1; it is
format 2. A host keeps checking format 1 for as long as an installed view uses it.

Adding a platform, such as darwin-x86_64 (platform value 5 is kept for it), changes no other platform's bytes,
so it is not a new format. **windows-x86_64 is not released yet** (`tools/regen-vectors`'s released platforms):
nothing loads a Windows stub before the kit is published there, and Smart App Control has not been tested
(G1155).

**Tested loaders.** Format 1 is tested with glibc (Linux), dyld (macOS) and Windows' loader. musl is not
tested. It is expected, not checked, not to match an adapter loaded by full path to the stub's `DT_NEEDED`
name.

## 6.1 Rules for whoever builds with stubs

Each of these, broken, shows up as a wrong digest or a missing library:
- **A stub's bytes are final.** Nothing may touch a stub after the emitter writes it: no `strip`, `patchelf`,
  `install_name_tool` or `codesign`. Nix's fixup phase runs some of these by itself, so a package that carries
  stubs turns them off (`dontStrip`, `dontPatchELF`, `dontFixup`). On macOS a stub is ad-hoc signed by the
  emitter, as part of its bytes.
- **The trusted-native list is written last.** It holds whole-file digests, so each listed library is stripped
  and signed first, then the list is written, then the macOS bundle is signed (the list is in its
  `Resources`). docs/TRUSTED-NATIVE.md §2.
- **The adapter's own name matches exactly.** Its ELF `SONAME` is `liblcn_qml_adapter.so`, with no version
  suffix. Its macOS install name stays `@rpath/liblcn_qml_adapter.dylib`, which Nix's fixup would otherwise
  rewrite (`dontFixDarwinDylibNames`). On Windows the file is `lcn_qml_adapter.dll`. The test adapter's build
  does all three.

## 7. How format 1 is checked

| What | Where |
|---|---|
| the emitter's name rules and projection against logos-sdk-common's, on every string of 1 to 6 characters over `a`, `0`, `_`, `A` and the edges (5,510 candidates) | `checks.<system>.names` |
| SHA-256 and BLAKE3 against `sha256sum` and `b3sum` | `checks.<system>.hashes` |
| the vectors, and the released ones | `checks.<system>.vectors`; Windows: `tests/windows/run-w1.ps1` |
| ELF structure: `eu-elflint --gnu-ld`, `readelf`, `nm -D` | `checks.x86_64-linux.elf-structure` |
| PE structure: `llvm-readobj` | `checks.x86_64-linux.pe-structure` |
| Mach-O structure: `codesign --verify --strict`, `codesign -dvvv`, `otool -l`, `nm -m`, `dyld_info` | `nix run .#apple-checks` (Apple's tools, outside Nix's builds) |
| each platform's own loader, 50 stubs and more at once: the three exports, what the adapter receives, the 32-byte result, the import slots read-only, refusal with no adapter | `checks.<system>.loader`; aarch64 under qemu; Windows: `run-w1.ps1` |
| a hardened, ad-hoc-signed macOS host with `disable-library-validation` | `nix run .#apple-checks` |
| the same module loaded from two files at once (a restarted view whose old copy is still mapped) | `checks.<system>.loader`; Windows: `run-w1.ps1` |
| RELRO ending on a page boundary (4 KiB x86-64, 64 KiB aarch64); BTI and GCS marks | `checks.x86_64-linux.elf-structure` |
| BTI enforced (aarch64) | `checks.x86_64-linux.loader-aarch64-qemu`; natively, `checks.aarch64-linux.loader` where the CPU has BTI |
| shadow stack on (x86-64) | `checks.x86_64-linux.loader-shstk` (recorded as not run where the CPU or kernel has none) |
