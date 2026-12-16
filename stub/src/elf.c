/* Format 1, linux-x86_64 [G1147] and linux-aarch64 [G1148]: an ELF64 shared object.
 *
 * Layout (docs/STUB-FORMAT.md §3): the header and seven program headers, then in the read-only,
 * executable segment the GNU property note, .hash, .dynsym, .dynstr, .rela.dyn, .text and the name;
 * then in the writable segment .dynamic and .got, which PT_GNU_RELRO makes read-only after the
 * relocations, up to a page boundary; then .shstrtab and the section headers, which are not loaded.
 * The RX segment starts at address 0 and the RW one a page later, at the same offset within its
 * page as in the file, so the file stays small. A page is 4 KiB on x86-64 and 64 KiB on aarch64,
 * so code and data never share a page on 16 or 64 KiB kernels either.
 *
 * Code: each entry starts with `endbr64` or `bti c`; `name` returns the name's address; `init`
 * and `destroy` load it into the next argument register (rcx / rsi on x86-64, x2 / x1 on
 * aarch64) and jump through a GOT slot that R_*_GLOB_DAT fills at load. */
#include <stdio.h>
#include <string.h>

#include "emit.h"

/* ELF constants used here. */
#define PT_LOAD 1u
#define PT_DYNAMIC 2u
#define PT_NOTE 4u
#define PT_GNU_STACK 0x6474e551u
#define PT_GNU_RELRO 0x6474e552u
#define PT_GNU_PROPERTY 0x6474e553u
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u
#define SHT_PROGBITS 1u
#define SHT_STRTAB 3u
#define SHT_RELA 4u
#define SHT_HASH 5u
#define SHT_DYNAMIC 6u
#define SHT_NOTE 7u
#define SHT_DYNSYM 11u
#define SHF_WRITE 1u
#define SHF_ALLOC 2u
#define SHF_EXECINSTR 4u
#define SHF_MERGE 0x10u
#define SHF_STRINGS 0x20u
#define DT_NULL 0
#define DT_NEEDED 1
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_STRSZ 10
#define DT_SYMENT 11
#define DT_SONAME 14
#define DT_FLAGS 30
#define DT_FLAGS_1 0x6ffffffbu
#define DF_BIND_NOW 8u
#define DF_1_NOW 1u
#define EM_X86_64 62u
#define EM_AARCH64 183u
#define R_X86_64_GLOB_DAT 6u
#define R_AARCH64_GLOB_DAT 1025u
#define NT_GNU_PROPERTY_TYPE_0 5u
#define GNU_PROPERTY_X86_FEATURE_1_AND 0xc0000002u
#define GNU_PROPERTY_X86_FEATURE_1_IBT 1u
#define GNU_PROPERTY_X86_FEATURE_1_SHSTK 2u
#define GNU_PROPERTY_AARCH64_FEATURE_1_AND 0xc0000000u
#define GNU_PROPERTY_AARCH64_FEATURE_1_BTI 1u
#define GNU_PROPERTY_AARCH64_FEATURE_1_GCS 4u

#define N_PHDRS 7u
#define N_SYMS 6u /* null, three exports, two imports */
#define N_DYN 13u
#define N_SECTIONS 11u

/* Section indices. */
enum { S_NULL, S_NOTE, S_HASH, S_DYNSYM, S_DYNSTR, S_RELA, S_TEXT, S_RODATA, S_DYNAMIC, S_GOT, S_SHSTRTAB };

static const char *const SECTION_NAMES[N_SECTIONS] = {
    "",        ".note.gnu.property", ".hash", ".dynsym",  ".dynstr", ".rela.dyn", ".text",
    ".rodata", ".dynamic",           ".got",  ".shstrtab"};

/* Code ----------------------------------------------------------------------------------------- */

/* Function offsets within .text, the same on both: name at 0, init at 16, destroy at 48. */
#define F_NAME 0u
#define F_INIT 16u
#define F_DESTROY 48u
#define TEXT_SIZE 68u

static void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

static uint32_t rel32(size_t target, size_t next) { return (uint32_t)((int64_t)target - (int64_t)next); }

/* x86-64: the code at virtual address `text` with the name at `name`, the GOT slots at `got_init`
 * and `got_destroy`. Sizes: name 12, init 17, destroy 17; padding is int3. */
static void code_x86_64(uint8_t out[TEXT_SIZE], size_t text, size_t name, size_t got_init,
                        size_t got_destroy) {
  static const uint8_t endbr64[4] = {0xf3, 0x0f, 0x1e, 0xfa};
  memset(out, 0xcc, TEXT_SIZE);
  uint8_t *p = out + F_NAME;
  memcpy(p, endbr64, 4);
  p[4] = 0x48, p[5] = 0x8d, p[6] = 0x05; /* lea rax, [rip+name] */
  put32(p + 7, rel32(name, text + F_NAME + 11));
  p[11] = 0xc3; /* ret */
  p = out + F_INIT;
  memcpy(p, endbr64, 4);
  p[4] = 0x48, p[5] = 0x8d, p[6] = 0x0d; /* lea rcx, [rip+name] */
  put32(p + 7, rel32(name, text + F_INIT + 11));
  p[11] = 0xff, p[12] = 0x25; /* jmp [rip+got_init] */
  put32(p + 13, rel32(got_init, text + F_INIT + 17));
  p = out + F_DESTROY;
  memcpy(p, endbr64, 4);
  p[4] = 0x48, p[5] = 0x8d, p[6] = 0x35; /* lea rsi, [rip+name] */
  put32(p + 7, rel32(name, text + F_DESTROY + 11));
  p[11] = 0xff, p[12] = 0x25; /* jmp [rip+got_destroy] */
  put32(p + 13, rel32(got_destroy, text + F_DESTROY + 17));
}

static uint32_t a64_adr(unsigned rd, size_t pc, size_t target) {
  int64_t imm = (int64_t)target - (int64_t)pc;
  uint32_t u = (uint32_t)(imm & 0x1fffff);
  return 0x10000000u | ((u & 3u) << 29) | (((u >> 2) & 0x7ffffu) << 5) | rd;
}

static uint32_t a64_adrp(unsigned rd, size_t pc, size_t target) {
  int64_t imm = (int64_t)(target & ~(size_t)0xfff) - (int64_t)(pc & ~(size_t)0xfff);
  uint32_t u = (uint32_t)((imm >> 12) & 0x1fffff);
  return 0x90000000u | ((u & 3u) << 29) | (((u >> 2) & 0x7ffffu) << 5) | rd;
}

static uint32_t a64_ldr_x(unsigned rt, unsigned rn, size_t target) {
  uint32_t off = (uint32_t)(target & 0xfff);
  return 0xF9400000u | ((off / 8u) << 10) | (rn << 5) | rt;
}

#define A64_BTI_C 0xD503245Fu
#define A64_RET 0xD65F03C0u
#define A64_BR_X16 0xD61F0200u

/* aarch64: name 12 bytes, init 20, destroy 20; padding is zero (udf #0). */
static void code_aarch64(uint8_t out[TEXT_SIZE], size_t text, size_t name, size_t got_init,
                         size_t got_destroy) {
  memset(out, 0, TEXT_SIZE);
  size_t f = text + F_NAME;
  put32(out + F_NAME + 0, A64_BTI_C);
  put32(out + F_NAME + 4, a64_adr(0, f + 4, name));
  put32(out + F_NAME + 8, A64_RET);
  f = text + F_INIT;
  put32(out + F_INIT + 0, A64_BTI_C);
  put32(out + F_INIT + 4, a64_adr(2, f + 4, name));
  put32(out + F_INIT + 8, a64_adrp(16, f + 8, got_init));
  put32(out + F_INIT + 12, a64_ldr_x(16, 16, got_init));
  put32(out + F_INIT + 16, A64_BR_X16);
  f = text + F_DESTROY;
  put32(out + F_DESTROY + 0, A64_BTI_C);
  put32(out + F_DESTROY + 4, a64_adr(1, f + 4, name));
  put32(out + F_DESTROY + 8, a64_adrp(16, f + 8, got_destroy));
  put32(out + F_DESTROY + 12, a64_ldr_x(16, 16, got_destroy));
  put32(out + F_DESTROY + 16, A64_BR_X16);
}

static void phdr(vs_buf *b, uint32_t type, uint32_t flags, uint64_t off, uint64_t vaddr, uint64_t filesz,
                 uint64_t memsz, uint64_t align) {
  vb_u32(b, type);
  vb_u32(b, flags);
  vb_u64(b, off);
  vb_u64(b, vaddr);
  vb_u64(b, vaddr); /* p_paddr */
  vb_u64(b, filesz);
  vb_u64(b, memsz);
  vb_u64(b, align);
}

static void shdr(vs_buf *b, uint32_t name, uint32_t type, uint64_t flags, uint64_t addr, uint64_t off,
                 uint64_t size, uint32_t link, uint32_t info, uint64_t align, uint64_t entsize) {
  vb_u32(b, name);
  vb_u32(b, type);
  vb_u64(b, flags);
  vb_u64(b, addr);
  vb_u64(b, off);
  vb_u64(b, size);
  vb_u32(b, link);
  vb_u32(b, info);
  vb_u64(b, align);
  vb_u64(b, entsize);
}

void vs_emit_elf(vs_buf *b, const char *module, const char *cname, lcn_vs_platform platform) {
  const int arm = platform == LCN_VS_LINUX_AARCH64;
  const size_t page = arm ? 0x10000u : 0x1000u;
  const uint32_t reloc_type = arm ? R_AARCH64_GLOB_DAT : R_X86_64_GLOB_DAT;

  /* .dynstr: NUL, the soname, the adapter's soname, the five symbol names. */
  char soname[96], sym[3][160];
  snprintf(soname, sizeof soname, "lib%s.view.so", module);
  const char *const suffix[3] = {VS_SUFFIX_DESTROY, VS_SUFFIX_INIT, VS_SUFFIX_NAME};
  for (int i = 0; i < 3; i++) snprintf(sym[i], sizeof sym[i], "logos_%s_MODULE_%s", cname, suffix[i]);
  const char *const import_names[2] = {VS_ADAPTER_DESTROY, VS_ADAPTER_INIT};
  vs_buf dynstr;
  vb_init(&dynstr);
  vb_u8(&dynstr, 0);
  size_t str_soname = dynstr.len;
  vb_strz(&dynstr, soname);
  size_t str_needed = dynstr.len;
  vb_strz(&dynstr, "liblcn_qml_adapter.so");
  size_t str_sym[N_SYMS] = {0};
  for (int i = 0; i < 3; i++) {
    str_sym[1 + i] = dynstr.len;
    vb_strz(&dynstr, sym[i]);
  }
  for (int i = 0; i < 2; i++) {
    str_sym[4 + i] = dynstr.len;
    vb_strz(&dynstr, import_names[i]);
  }

  /* .shstrtab */
  vs_buf shstr;
  vb_init(&shstr);
  uint32_t sh_name[N_SECTIONS];
  for (unsigned i = 0; i < N_SECTIONS; i++) {
    sh_name[i] = (uint32_t)shstr.len;
    vb_strz(&shstr, SECTION_NAMES[i]);
  }

  /* File offsets of the RX segment's sections (also their addresses: it starts at 0). */
  const size_t note_size = 32, hash_size = 4 * (2 + 1 + N_SYMS), dynsym_size = 24 * N_SYMS,
               rela_size = 24 * 2, dynamic_size = 16 * N_DYN, got_size = 16;
  size_t note_off = 64 + 56 * N_PHDRS;
  size_t hash_off = vs_align_up(note_off + note_size, 8);
  size_t dynsym_off = vs_align_up(hash_off + hash_size, 8);
  size_t dynstr_off = dynsym_off + dynsym_size;
  size_t rela_off = vs_align_up(dynstr_off + dynstr.len, 8);
  size_t text_off = vs_align_up(rela_off + rela_size, 16);
  size_t name_off = text_off + TEXT_SIZE;
  size_t rx_end = name_off + strlen(module) + 1;
  /* The RW segment: the next 8-byte offset in the file, mapped one page higher. */
  size_t dynamic_off = vs_align_up(rx_end, 8);
  size_t got_off = dynamic_off + dynamic_size;
  size_t rw_end = got_off + got_size;
  size_t dynamic_addr = dynamic_off + page, got_addr = got_off + page;
  size_t rw_mem_end = 2 * page; /* RELRO and the segment end on a page boundary */
  size_t shstr_off = rw_end;
  size_t shdr_off = vs_align_up(shstr_off + shstr.len, 8);
  if (rx_end > page || rw_end > page) b->oom = 1; /* cannot happen for a 64-byte name */
  size_t got_destroy = got_addr, got_init = got_addr + 8;

  /* The ELF header. */
  static const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  vb_bytes(b, ident, 16);
  vb_u16(b, 3); /* ET_DYN */
  vb_u16(b, arm ? EM_AARCH64 : EM_X86_64);
  vb_u32(b, 1); /* EV_CURRENT */
  vb_u64(b, 0); /* no entry */
  vb_u64(b, 64);
  vb_u64(b, shdr_off);
  vb_u32(b, 0); /* e_flags */
  vb_u16(b, 64);
  vb_u16(b, 56);
  vb_u16(b, N_PHDRS);
  vb_u16(b, 64);
  vb_u16(b, N_SECTIONS);
  vb_u16(b, S_SHSTRTAB);

  /* The program headers. */
  phdr(b, PT_LOAD, PF_R | PF_X, 0, 0, rx_end, rx_end, page);
  phdr(b, PT_LOAD, PF_R | PF_W, dynamic_off, dynamic_addr, rw_end - dynamic_off, rw_mem_end - dynamic_addr,
       page);
  phdr(b, PT_DYNAMIC, PF_R | PF_W, dynamic_off, dynamic_addr, dynamic_size, dynamic_size, 8);
  phdr(b, PT_NOTE, PF_R, note_off, note_off, note_size, note_size, 8);
  phdr(b, PT_GNU_PROPERTY, PF_R, note_off, note_off, note_size, note_size, 8);
  phdr(b, PT_GNU_STACK, PF_R | PF_W, 0, 0, 0, 0, 16);
  phdr(b, PT_GNU_RELRO, PF_R, dynamic_off, dynamic_addr, rw_end - dynamic_off, rw_mem_end - dynamic_addr, 1);

  /* .note.gnu.property */
  vb_pad_to(b, note_off);
  vb_u32(b, 4);  /* n_namesz */
  vb_u32(b, 16); /* n_descsz */
  vb_u32(b, NT_GNU_PROPERTY_TYPE_0);
  vb_strz(b, "GNU");
  vb_u32(b, arm ? GNU_PROPERTY_AARCH64_FEATURE_1_AND : GNU_PROPERTY_X86_FEATURE_1_AND);
  vb_u32(b, 4); /* pr_datasz */
  vb_u32(b, arm ? (GNU_PROPERTY_AARCH64_FEATURE_1_BTI | GNU_PROPERTY_AARCH64_FEATURE_1_GCS)
                : (GNU_PROPERTY_X86_FEATURE_1_IBT | GNU_PROPERTY_X86_FEATURE_1_SHSTK));
  vb_u32(b, 0); /* padding to 8 */

  /* .hash: one bucket, so every name's hash leads to it, and every symbol chained from the last
   * down to the first. */
  vb_pad_to(b, hash_off);
  vb_u32(b, 1);      /* nbucket */
  vb_u32(b, N_SYMS); /* nchain */
  vb_u32(b, N_SYMS - 1);
  vb_u32(b, 0); /* chain[0] */
  for (unsigned i = 1; i < N_SYMS; i++) vb_u32(b, i - 1);

  /* .dynsym */
  vb_pad_to(b, dynsym_off);
  const size_t fn_at[3] = {F_DESTROY, F_INIT, F_NAME};
  const size_t fn_size[3] = {arm ? 20u : 17u, arm ? 20u : 17u, 12u};
  for (unsigned i = 0; i < N_SYMS; i++) {
    vb_u32(b, str_sym[i]);
    if (i == 0) {
      vb_u8(b, 0);
      vb_u8(b, 0);
      vb_u16(b, 0);
      vb_u64(b, 0);
      vb_u64(b, 0);
    } else if (i <= 3) {
      vb_u8(b, 0x12); /* STB_GLOBAL, STT_FUNC */
      vb_u8(b, 0);    /* STV_DEFAULT */
      vb_u16(b, S_TEXT);
      vb_u64(b, text_off + fn_at[i - 1]);
      vb_u64(b, fn_size[i - 1]);
    } else {
      vb_u8(b, 0x12); /* STB_GLOBAL, STT_FUNC */
      vb_u8(b, 0);
      vb_u16(b, 0); /* SHN_UNDEF */
      vb_u64(b, 0);
      vb_u64(b, 0);
    }
  }

  /* .dynstr */
  vb_bytes(b, dynstr.p, dynstr.len);

  /* .rela.dyn: the GOT's two slots, adapter_destroy then adapter_init. */
  vb_pad_to(b, rela_off);
  vb_u64(b, got_destroy);
  vb_u64(b, ((uint64_t)4 << 32) | reloc_type);
  vb_u64(b, 0);
  vb_u64(b, got_init);
  vb_u64(b, ((uint64_t)5 << 32) | reloc_type);
  vb_u64(b, 0);

  /* .text and the name. */
  vb_pad_to(b, text_off);
  uint8_t code[TEXT_SIZE];
  if (arm)
    code_aarch64(code, text_off, name_off, got_init, got_destroy);
  else
    code_x86_64(code, text_off, name_off, got_init, got_destroy);
  vb_bytes(b, code, TEXT_SIZE);
  vb_strz(b, module);

  /* .dynamic */
  vb_pad_to(b, dynamic_off);
  const uint64_t dyn[N_DYN][2] = {{DT_NEEDED, str_needed},
                                  {DT_SONAME, str_soname},
                                  {DT_HASH, hash_off},
                                  {DT_STRTAB, dynstr_off},
                                  {DT_SYMTAB, dynsym_off},
                                  {DT_STRSZ, dynstr.len},
                                  {DT_SYMENT, 24},
                                  {DT_RELA, rela_off},
                                  {DT_RELASZ, rela_size},
                                  {DT_RELAENT, 24},
                                  {DT_FLAGS, DF_BIND_NOW},
                                  {DT_FLAGS_1, DF_1_NOW},
                                  {DT_NULL, 0}};
  for (unsigned i = 0; i < N_DYN; i++) {
    vb_u64(b, dyn[i][0]);
    vb_u64(b, dyn[i][1]);
  }
  /* .got: filled at load. */
  vb_pad_to(b, rw_end);

  /* .shstrtab and the section headers. */
  vb_bytes(b, shstr.p, shstr.len);
  vb_pad_to(b, shdr_off);
  shdr(b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  shdr(b, sh_name[S_NOTE], SHT_NOTE, SHF_ALLOC, note_off, note_off, note_size, 0, 0, 8, 0);
  shdr(b, sh_name[S_HASH], SHT_HASH, SHF_ALLOC, hash_off, hash_off, hash_size, S_DYNSYM, 0, 8, 4);
  shdr(b, sh_name[S_DYNSYM], SHT_DYNSYM, SHF_ALLOC, dynsym_off, dynsym_off, dynsym_size, S_DYNSTR, 1, 8, 24);
  shdr(b, sh_name[S_DYNSTR], SHT_STRTAB, SHF_ALLOC, dynstr_off, dynstr_off, dynstr.len, 0, 0, 1, 0);
  shdr(b, sh_name[S_RELA], SHT_RELA, SHF_ALLOC, rela_off, rela_off, rela_size, S_DYNSYM, 0, 8, 24);
  shdr(b, sh_name[S_TEXT], SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, text_off, text_off, TEXT_SIZE, 0, 0, 16,
       0);
  shdr(b, sh_name[S_RODATA], SHT_PROGBITS, SHF_ALLOC | SHF_MERGE | SHF_STRINGS, name_off, name_off,
       strlen(module) + 1, 0, 0, 1, 1);
  shdr(b, sh_name[S_DYNAMIC], SHT_DYNAMIC, SHF_ALLOC | SHF_WRITE, dynamic_addr, dynamic_off, dynamic_size,
       S_DYNSTR, 0, 8, 16);
  shdr(b, sh_name[S_GOT], SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, got_addr, got_off, got_size, 0, 0, 8, 8);
  shdr(b, sh_name[S_SHSTRTAB], SHT_STRTAB, 0, 0, shstr_off, shstr.len, 0, 0, 1, 0);

  if (dynstr.oom || shstr.oom) b->oom = 1;
  vb_free(&dynstr);
  vb_free(&shstr);
}
