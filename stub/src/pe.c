/* Format 1, windows-x86_64 [G1149]: a PE32+ DLL.
 *
 * Layout (docs/STUB-FORMAT.md §4): a DOS header with no DOS program (e_lfanew 0x40), the PE
 * signature, the COFF header, the optional header and two section headers in the first 0x200
 * bytes; .text at RVA 0x1000 (the three functions); .rdata at RVA 0x2000 (the IAT, the import
 * directory, its lookup table and hint/name entries, the adapter's DLL name, the module name, the
 * export directory with its tables and names, and the debug directory with its one entry). No entry
 * point, no base relocations (all code is RIP-relative), no resources, no unwind data (no function
 * touches the stack), and every timestamp and the checksum are zero.
 *
 * Code: each entry starts with `endbr64`; `name` returns the name's address; `init` and `destroy`
 * load it into r9 or rdx (the hidden result pointer takes rcx in `init`) and jump through the IAT. */
#include <stdio.h>
#include <string.h>

#include "emit.h"

#define FILE_ALIGN 0x200u
#define SECT_ALIGN 0x1000u
#define TEXT_RVA 0x1000u
#define RDATA_RVA 0x2000u
#define TEXT_RAW 0x200u
#define RDATA_RAW 0x400u
#define IMAGE_BASE 0x180000000ull

/* Function offsets within .text: name at 0, init at 16, destroy at 48. */
#define F_NAME 0u
#define F_INIT 16u
#define F_DESTROY 48u
#define TEXT_SIZE 65u

static void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

static uint32_t rel32(uint32_t target, uint32_t next) { return (uint32_t)((int64_t)target - (int64_t)next); }

static void section_header(vs_buf *b, const char *name, uint32_t vsize, uint32_t rva, uint32_t rawsize,
                           uint32_t rawptr, uint32_t flags) {
  char n[8] = {0};
  /* A section name fills 8 bytes and has no NUL when it is 8 long. */
  memcpy(n, name, strlen(name) < 8 ? strlen(name) : 8); // NOLINT(bugprone-not-null-terminated-result)
  vb_bytes(b, n, 8);
  vb_u32(b, vsize);
  vb_u32(b, rva);
  vb_u32(b, rawsize);
  vb_u32(b, rawptr);
  vb_u32(b, 0); /* PointerToRelocations */
  vb_u32(b, 0); /* PointerToLinenumbers */
  vb_u16(b, 0);
  vb_u16(b, 0);
  vb_u32(b, flags);
}

void vs_emit_pe_x64(vs_buf *b, const char *module, const char *cname) {
  /* .rdata, built first: offsets are relative to its start (RVA 0x2000). */
  vs_buf r;
  vb_init(&r);
  const char *const import_names[2] = {VS_ADAPTER_DESTROY, VS_ADAPTER_INIT}; /* IAT order */
  /* IAT, filled with the hint/name RVAs below. */
  size_t iat = r.len;
  vb_pad_to(&r, iat + 24);
  /* The import directory: one descriptor and the null one. */
  size_t idt = r.len;
  vb_pad_to(&r, idt + 40);
  /* The lookup table, the same as the IAT before binding. */
  size_t ilt = r.len;
  vb_pad_to(&r, ilt + 24);
  size_t hint[2];
  for (int i = 0; i < 2; i++) {
    vb_align(&r, 2);
    hint[i] = r.len;
    vb_u16(&r, 0); /* hint */
    vb_strz(&r, import_names[i]);
  }
  size_t dll_name = r.len;
  vb_strz(&r, "lcn_qml_adapter.dll");
  size_t module_name = r.len;
  vb_strz(&r, module);
  /* The export directory, its three tables and its names (names sorted: destroy, init, name). */
  vb_align(&r, 4);
  size_t edt = r.len;
  vb_pad_to(&r, edt + 40);
  size_t eat = r.len;
  vb_pad_to(&r, eat + 12);
  size_t enpt = r.len;
  vb_pad_to(&r, enpt + 12);
  size_t eot = r.len;
  vb_u16(&r, 0);
  vb_u16(&r, 1);
  vb_u16(&r, 2);
  size_t export_dll_name = r.len;
  char buf[192];
  snprintf(buf, sizeof buf, "lib%s.view.dll", module);
  vb_strz(&r, buf);
  const char *const suffix[3] = {VS_SUFFIX_DESTROY, VS_SUFFIX_INIT, VS_SUFFIX_NAME};
  const uint32_t fn_at[3] = {F_DESTROY, F_INIT, F_NAME};
  size_t export_name[3];
  for (int i = 0; i < 3; i++) {
    export_name[i] = r.len;
    snprintf(buf, sizeof buf, "logos_%s_MODULE_%s", cname, suffix[i]);
    vb_strz(&r, buf);
  }
  size_t export_end = r.len;
  /* The debug directory: one IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS entry saying CETCOMPAT. */
  vb_align(&r, 4);
  size_t dbg = r.len;
  vb_pad_to(&r, dbg + 28);
  size_t dbg_data = r.len;
  vb_u32(&r, 0x1); /* IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT */
  size_t rdata_size = r.len;
  if (r.oom) {
    vb_free(&r);
    b->oom = 1;
    return;
  }
  /* Fill in what needed later offsets. */
  for (int i = 0; i < 2; i++) {
    put32(r.p + iat + 8 * (size_t)i, (uint32_t)(RDATA_RVA + hint[i])); /* high half stays 0 */
    put32(r.p + ilt + 8 * (size_t)i, (uint32_t)(RDATA_RVA + hint[i]));
  }
  put32(r.p + idt + 0, (uint32_t)(RDATA_RVA + ilt)); /* OriginalFirstThunk */
  put32(r.p + idt + 12, (uint32_t)(RDATA_RVA + dll_name));
  put32(r.p + idt + 16, (uint32_t)(RDATA_RVA + iat)); /* FirstThunk */
  put32(r.p + edt + 12, (uint32_t)(RDATA_RVA + export_dll_name));
  put32(r.p + edt + 16, 1); /* Base */
  put32(r.p + edt + 20, 3); /* NumberOfFunctions */
  put32(r.p + edt + 24, 3); /* NumberOfNames */
  put32(r.p + edt + 28, (uint32_t)(RDATA_RVA + eat));
  put32(r.p + edt + 32, (uint32_t)(RDATA_RVA + enpt));
  put32(r.p + edt + 36, (uint32_t)(RDATA_RVA + eot));
  for (int i = 0; i < 3; i++) {
    put32(r.p + eat + 4 * (size_t)i, TEXT_RVA + fn_at[i]);
    put32(r.p + enpt + 4 * (size_t)i, (uint32_t)(RDATA_RVA + export_name[i]));
  }
  put32(r.p + dbg + 12, 20); /* Type: IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS */
  put32(r.p + dbg + 16, 4);  /* SizeOfData */
  put32(r.p + dbg + 20, (uint32_t)(RDATA_RVA + dbg_data));
  put32(r.p + dbg + 24, (uint32_t)(RDATA_RAW + dbg_data));

  /* .text */
  uint8_t code[TEXT_SIZE];
  static const uint8_t endbr64[4] = {0xf3, 0x0f, 0x1e, 0xfa};
  const uint32_t name_rva = (uint32_t)(RDATA_RVA + module_name);
  const uint32_t iat_destroy = (uint32_t)(RDATA_RVA + iat), iat_init = iat_destroy + 8;
  memset(code, 0xcc, sizeof code);
  uint8_t *p = code + F_NAME;
  memcpy(p, endbr64, 4);
  p[4] = 0x48, p[5] = 0x8d, p[6] = 0x05; /* lea rax, [rip+name] */
  put32(p + 7, rel32(name_rva, TEXT_RVA + F_NAME + 11));
  p[11] = 0xc3; /* ret */
  p = code + F_INIT;
  memcpy(p, endbr64, 4);
  p[4] = 0x4c, p[5] = 0x8d, p[6] = 0x0d; /* lea r9, [rip+name] */
  put32(p + 7, rel32(name_rva, TEXT_RVA + F_INIT + 11));
  p[11] = 0xff, p[12] = 0x25; /* jmp [rip+iat_init] */
  put32(p + 13, rel32(iat_init, TEXT_RVA + F_INIT + 17));
  p = code + F_DESTROY;
  memcpy(p, endbr64, 4);
  p[4] = 0x48, p[5] = 0x8d, p[6] = 0x15; /* lea rdx, [rip+name] */
  put32(p + 7, rel32(name_rva, TEXT_RVA + F_DESTROY + 11));
  p[11] = 0xff, p[12] = 0x25; /* jmp [rip+iat_destroy] */
  put32(p + 13, rel32(iat_destroy, TEXT_RVA + F_DESTROY + 17));

  const uint32_t rdata_raw_size = (uint32_t)vs_align_up(rdata_size, FILE_ALIGN);
  const uint32_t image_size = (uint32_t)(RDATA_RVA + vs_align_up(rdata_size, SECT_ALIGN));
  if (rdata_size > SECT_ALIGN) b->oom = 1; /* cannot happen for a 64-byte name */

  /* The DOS header: only e_magic and e_lfanew. */
  vb_u8(b, 'M');
  vb_u8(b, 'Z');
  vb_pad_to(b, 0x3c);
  vb_u32(b, 0x40);
  /* The PE signature and the COFF header. */
  vb_str(b, "PE");
  vb_u16(b, 0);
  vb_u16(b, 0x8664); /* IMAGE_FILE_MACHINE_AMD64 */
  vb_u16(b, 2);      /* sections */
  vb_u32(b, 0);      /* TimeDateStamp */
  vb_u32(b, 0);      /* PointerToSymbolTable */
  vb_u32(b, 0);      /* NumberOfSymbols */
  vb_u16(b, 240);    /* SizeOfOptionalHeader */
  vb_u16(b, 0x2022); /* EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL; RELOCS_STRIPPED clear */
  /* The optional header (PE32+). */
  vb_u16(b, 0x20b);
  vb_u8(b, 0); /* linker version */
  vb_u8(b, 0);
  vb_u32(b, FILE_ALIGN);     /* SizeOfCode */
  vb_u32(b, rdata_raw_size); /* SizeOfInitializedData */
  vb_u32(b, 0);              /* SizeOfUninitializedData */
  vb_u32(b, 0);              /* AddressOfEntryPoint: none */
  vb_u32(b, TEXT_RVA);       /* BaseOfCode */
  vb_u64(b, IMAGE_BASE);
  vb_u32(b, SECT_ALIGN);
  vb_u32(b, FILE_ALIGN);
  vb_u16(b, 6); /* operating system 6.0 */
  vb_u16(b, 0);
  vb_u16(b, 0); /* image version */
  vb_u16(b, 0);
  vb_u16(b, 6); /* subsystem 6.0 */
  vb_u16(b, 0);
  vb_u32(b, 0); /* Win32VersionValue */
  vb_u32(b, image_size);
  vb_u32(b, FILE_ALIGN); /* SizeOfHeaders */
  vb_u32(b, 0);          /* CheckSum */
  vb_u16(b, 2);          /* IMAGE_SUBSYSTEM_WINDOWS_GUI */
  vb_u16(b, 0x0160);     /* HIGH_ENTROPY_VA | DYNAMIC_BASE | NX_COMPAT */
  vb_u64(b, 0x100000);   /* stack reserve */
  vb_u64(b, 0x1000);     /* stack commit */
  vb_u64(b, 0x100000);   /* heap reserve */
  vb_u64(b, 0x1000);     /* heap commit */
  vb_u32(b, 0);          /* LoaderFlags */
  vb_u32(b, 16);         /* NumberOfRvaAndSizes */
  for (unsigned i = 0; i < 16; i++) {
    uint32_t rva = 0, size = 0;
    switch (i) {
    case 0: /* export */
      rva = (uint32_t)(RDATA_RVA + edt), size = (uint32_t)(export_end - edt);
      break;
    case 1: /* import */
      rva = (uint32_t)(RDATA_RVA + idt), size = 40;
      break;
    case 6: /* debug */
      rva = (uint32_t)(RDATA_RVA + dbg), size = 28;
      break;
    case 12: /* IAT */
      rva = (uint32_t)(RDATA_RVA + iat), size = 24;
      break;
    default:
      break;
    }
    vb_u32(b, rva);
    vb_u32(b, size);
  }
  section_header(b, ".text", TEXT_SIZE, TEXT_RVA, FILE_ALIGN, TEXT_RAW,
                 0x60000020u); /* CNT_CODE | MEM_EXECUTE | MEM_READ */
  section_header(b, ".rdata", (uint32_t)rdata_size, RDATA_RVA, rdata_raw_size, RDATA_RAW,
                 0x40000040u); /* CNT_INITIALIZED_DATA | MEM_READ */
  vb_pad_to(b, TEXT_RAW);
  vb_bytes(b, code, sizeof code);
  vb_pad_to(b, RDATA_RAW);
  vb_bytes(b, r.p, rdata_size);
  vb_pad_to(b, RDATA_RAW + rdata_raw_size);
  vb_free(&r);
}
