/* Format 1, darwin-arm64 [G1145]: the qt-host spike's layout (G1108), byte for byte.
 *
 * An arm64 MH_DYLIB: __TEXT (the three functions and the name), __DATA_CONST (a two-slot __got,
 * SG_READ_ONLY), __LINKEDIT (bind opcodes, export trie, symbols, indirect symbols, strings and an
 * ad-hoc code signature written here: no codesign at run time). `name` is `adr x0, name; ret`;
 * `init` and `destroy` put the name in x2 or x1 and jump through the GOT to the adapter. The
 * adapter is @rpath/liblcn_qml_adapter.dylib; the stub has no LC_RPATH of its own. */
#include <stdio.h>
#include <string.h>

#include "emit.h"
#include "sha256.h"

#define SEG_PAGE 0x4000u /* arm64 macOS segment alignment */
#define CS_PAGE 4096u    /* CodeDirectory page size */
#define CODE_SIZE 40u    /* the three functions */

static const char ADAPTER_INSTALL_NAME[] = "@rpath/liblcn_qml_adapter.dylib";
static const char LIBSYSTEM[] = "/usr/lib/libSystem.B.dylib";

/* arm64 instructions ---------------------------------------------------------------------------- */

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

#define A64_RET 0xD65F03C0u
#define A64_BR_X16 0xD61F0200u

/* The export trie: a root with one edge (`prefix`) to a node with one edge per leaf. The offsets
 * are ULEB128, laid out until they are stable. */
static void export_trie(vs_buf *out, const char *prefix, const char *const names[3],
                        const uint64_t addrs[3]) {
  size_t offs[5] = {0, 0, 0, 0, 0}; /* 0 root, 1 node, 2.. leaves */
  size_t plen = strlen(prefix);
  for (int round = 0; round < 8; round++) {
    size_t sizes[5];
    sizes[0] = 1 + 1 + plen + 1 + vs_uleb_len(offs[1]);
    sizes[1] = 1 + 1;
    for (int i = 0; i < 3; i++) sizes[1] += strlen(names[i]) + 1 + vs_uleb_len(offs[i + 2]);
    for (int i = 0; i < 3; i++) {
      size_t term = 1 + vs_uleb_len(addrs[i]); /* flags 0, address */
      sizes[i + 2] = vs_uleb_len(term) + term + 1;
    }
    size_t next[5], at = 0;
    int same = 1;
    for (int i = 0; i < 5; i++) {
      next[i] = at;
      at += sizes[i];
      if (next[i] != offs[i]) same = 0;
    }
    if (same) break;
    memcpy(offs, next, sizeof offs);
  }
  vb_u8(out, 0); /* root: not terminal */
  vb_u8(out, 1);
  vb_str(out, prefix);
  vb_u8(out, 0);
  vb_uleb(out, offs[1]);
  vb_u8(out, 0); /* node: not terminal */
  vb_u8(out, 3);
  for (int i = 0; i < 3; i++) {
    vb_strz(out, names[i]);
    vb_uleb(out, offs[i + 2]);
  }
  for (int i = 0; i < 3; i++) {
    vb_uleb(out, 1 + vs_uleb_len(addrs[i]));
    vb_u8(out, 0); /* EXPORT_SYMBOL_FLAGS_KIND_REGULAR */
    vb_uleb(out, addrs[i]);
    vb_u8(out, 0);
  }
}

static void dylib_cmd(vs_buf *b, uint32_t cmd, const char *name, uint32_t current, uint32_t compat) {
  size_t size = vs_align_up(24 + strlen(name) + 1, 8);
  size_t start = b->len;
  vb_u32(b, cmd);
  vb_u32(b, size);
  vb_u32(b, 24);
  vb_u32(b, 2); /* timestamp: fixed */
  vb_u32(b, current);
  vb_u32(b, compat);
  vb_str(b, name);
  vb_pad_to(b, start + size);
}

static void section(vs_buf *b, const char *sect, const char *seg, uint64_t addr, uint64_t size,
                    uint32_t offset, uint32_t align, uint32_t flags, uint32_t reserved1) {
  vb_fixed16(b, sect);
  vb_fixed16(b, seg);
  vb_u64(b, addr);
  vb_u64(b, size);
  vb_u32(b, offset);
  vb_u32(b, align);
  vb_u32(b, 0); /* reloff */
  vb_u32(b, 0); /* nreloc */
  vb_u32(b, flags);
  vb_u32(b, reserved1);
  vb_u32(b, 0);
  vb_u32(b, 0);
}

static void segment(vs_buf *b, const char *name, uint64_t vmaddr, uint64_t vmsize, uint64_t fileoff,
                    uint64_t filesize, uint32_t prot, uint32_t nsects, uint32_t flags) {
  vb_u32(b, 0x19); /* LC_SEGMENT_64 */
  vb_u32(b, 72 + 80 * nsects);
  vb_fixed16(b, name);
  vb_u64(b, vmaddr);
  vb_u64(b, vmsize);
  vb_u64(b, fileoff);
  vb_u64(b, filesize);
  vb_u32(b, prot); /* maxprot */
  vb_u32(b, prot); /* initprot */
  vb_u32(b, nsects);
  vb_u32(b, flags);
}

void vs_emit_macho_arm64(vs_buf *b, const char *module, const char *cname) {
  char prefix[160];
  snprintf(prefix, sizeof prefix, "_logos_%s_MODULE_", cname);
  const char *const exp_names[3] = {VS_SUFFIX_DESTROY, VS_SUFFIX_INIT, VS_SUFFIX_NAME};
  const size_t exp_at[3] = {24, 8, 0}; /* offsets of destroy, init, name in the code */
  const char *const imports[2] = {"_" VS_ADAPTER_DESTROY, "_" VS_ADAPTER_INIT}; /* GOT order */
  const uint32_t ns_text_sects = 2;
  size_t mlen = strlen(module);
  char id_name[128];
  snprintf(id_name, sizeof id_name, "@rpath/lib%s.view.dylib", module);
  size_t cmds_size = (72 + 80 * ns_text_sects) + (72 + 80) + 72 + 48 +
                     vs_align_up(24 + strlen(id_name) + 1, 8) +
                     vs_align_up(24 + strlen(ADAPTER_INSTALL_NAME) + 1, 8) +
                     vs_align_up(24 + strlen(LIBSYSTEM) + 1, 8) + 24 + 80 + 24 + 24 + 16;
  const uint32_t ncmds = 12;
  size_t text_off = vs_align_up(32 + cmds_size, 16);
  size_t name_off = text_off + CODE_SIZE;
  size_t got_addr = SEG_PAGE;

  /* The code. */
  uint32_t code[10];
  code[0] = a64_adr(0, text_off, name_off);
  code[1] = A64_RET;
  code[2] = a64_adr(2, text_off + 8, name_off);
  code[3] = a64_adrp(16, text_off + 12, got_addr + 8);
  code[4] = a64_ldr_x(16, 16, got_addr + 8);
  code[5] = A64_BR_X16;
  code[6] = a64_adr(1, text_off + 24, name_off);
  code[7] = a64_adrp(16, text_off + 28, got_addr);
  code[8] = a64_ldr_x(16, 16, got_addr);
  code[9] = A64_BR_X16;

  /* __LINKEDIT: bind opcodes, export trie, symbols, indirect symbols, strings, signature. */
  vs_buf bind, trie, strtab, syms, indirect;
  vb_init(&bind);
  vb_init(&trie);
  vb_init(&strtab);
  vb_init(&syms);
  vb_init(&indirect);
  vb_u8(&bind, 0x11); /* BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | 1 */
  vb_u8(&bind, 0x51); /* BIND_OPCODE_SET_TYPE_IMM | BIND_TYPE_POINTER */
  vb_u8(&bind, 0x71); /* BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | segment 1 (__DATA_CONST) */
  vb_uleb(&bind, 0);
  for (int i = 0; i < 2; i++) {
    vb_u8(&bind, 0x40); /* BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM */
    vb_strz(&bind, imports[i]);
    vb_u8(&bind, 0x90); /* BIND_OPCODE_DO_BIND (advances by 8) */
  }
  vb_u8(&bind, 0x00); /* BIND_OPCODE_DONE */
  vb_align(&bind, 8);

  uint64_t leaf_addrs[3];
  for (int i = 0; i < 3; i++) leaf_addrs[i] = text_off + exp_at[i];
  export_trie(&trie, prefix, exp_names, leaf_addrs);
  vb_align(&trie, 8);

  size_t strx[5];
  vb_str(&strtab, " ");
  vb_u8(&strtab, 0);
  for (int i = 0; i < 3; i++) {
    strx[i] = strtab.len;
    vb_str(&strtab, prefix);
    vb_strz(&strtab, exp_names[i]);
  }
  for (int i = 0; i < 2; i++) {
    strx[3 + i] = strtab.len;
    vb_strz(&strtab, imports[i]);
  }
  vb_align(&strtab, 8);

  for (int i = 0; i < 3; i++) {
    vb_u32(&syms, strx[i]);
    vb_u8(&syms, 0x0f); /* N_SECT | N_EXT */
    vb_u8(&syms, 1);    /* __text */
    vb_u16(&syms, 0);
    vb_u64(&syms, text_off + exp_at[i]);
  }
  for (int i = 0; i < 2; i++) {
    vb_u32(&syms, strx[3 + i]);
    vb_u8(&syms, 0x01); /* N_UNDF | N_EXT */
    vb_u8(&syms, 0);
    vb_u16(&syms, 1u << 8); /* library ordinal 1: the adapter */
    vb_u64(&syms, 0);
  }
  vb_u32(&indirect, 3);
  vb_u32(&indirect, 4);
  vb_pad_to(&indirect, 8);

  size_t le = 2 * SEG_PAGE;
  size_t bind_off = le;
  size_t trie_off = bind_off + bind.len;
  size_t sym_off = trie_off + trie.len;
  size_t ind_off = sym_off + syms.len;
  size_t str_off = ind_off + indirect.len;
  size_t sig_off = vs_align_up(str_off + strtab.len, 16);
  /* The signature's size depends only on the pages it covers. */
  char ident[128];
  snprintf(ident, sizeof ident, "logos.view.%s", module);
  size_t n_code_slots = (sig_off + CS_PAGE - 1) / CS_PAGE;
  const size_t cd_header = 88;
  size_t ident_len = strlen(ident) + 1;
  size_t hash_off = cd_header + ident_len + 2 * 32;
  size_t cd_len = hash_off + n_code_slots * 32;
  const size_t req_len = 12;
  size_t sb_len = 12 + 2 * 8 + cd_len + req_len;
  size_t sig_size = vs_align_up(sb_len, 16);
  size_t file_end = sig_off + sig_size;
  size_t le_size = file_end - le;

  /* The header and the load commands. */
  vb_u32(b, 0xfeedfacfu); /* MH_MAGIC_64 */
  vb_u32(b, 0x0100000cu); /* CPU_TYPE_ARM64 */
  vb_u32(b, 0);           /* CPU_SUBTYPE_ARM64_ALL */
  vb_u32(b, 6);           /* MH_DYLIB */
  vb_u32(b, ncmds);
  vb_u32(b, cmds_size);
  vb_u32(b, 0x00100085u); /* MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL | MH_NO_REEXPORTED_DYLIBS */
  vb_u32(b, 0);
  segment(b, "__TEXT", 0, SEG_PAGE, 0, SEG_PAGE, 5, ns_text_sects, 0);
  section(b, "__text", "__TEXT", text_off, CODE_SIZE, (uint32_t)text_off, 2, 0x80000400u, 0);
  section(b, "__cstring", "__TEXT", name_off, mlen + 1, (uint32_t)name_off, 0, 0x2, 0);
  segment(b, "__DATA_CONST", SEG_PAGE, SEG_PAGE, SEG_PAGE, SEG_PAGE, 3, 1, 0x10); /* SG_READ_ONLY */
  section(b, "__got", "__DATA_CONST", got_addr, 16, (uint32_t)got_addr, 3, 0x6, 0);
  segment(b, "__LINKEDIT", le, vs_align_up(le_size, SEG_PAGE), le, le_size, 1, 0, 0);
  vb_u32(b, 0x80000022u); /* LC_DYLD_INFO_ONLY */
  vb_u32(b, 48);
  vb_u32(b, 0); /* rebase */
  vb_u32(b, 0);
  vb_u32(b, bind_off);
  vb_u32(b, bind.len);
  vb_u32(b, 0); /* weak bind */
  vb_u32(b, 0);
  vb_u32(b, 0); /* lazy bind */
  vb_u32(b, 0);
  vb_u32(b, trie_off);
  vb_u32(b, trie.len);
  dylib_cmd(b, 0xd, id_name, 0x10000, 0x10000);       /* LC_ID_DYLIB */
  dylib_cmd(b, 0xc, ADAPTER_INSTALL_NAME, 0, 0);      /* LC_LOAD_DYLIB, ordinal 1 */
  dylib_cmd(b, 0xc, LIBSYSTEM, 0x05410000u, 0x10000); /* ordinal 2 */
  vb_u32(b, 0x2);                                     /* LC_SYMTAB */
  vb_u32(b, 24);
  vb_u32(b, sym_off);
  vb_u32(b, 5);
  vb_u32(b, str_off);
  vb_u32(b, strtab.len);
  vb_u32(b, 0xb); /* LC_DYSYMTAB */
  vb_u32(b, 80);
  const uint64_t dysym[18] = {0, 0, 0, 3, 3, 2, 0, 0, 0, 0, 0, 0, ind_off, 2, 0, 0, 0, 0};
  for (int i = 0; i < 18; i++) vb_u32(b, dysym[i]);
  vb_u32(b, 0x1b); /* LC_UUID */
  vb_u32(b, 24);
  {
    vs_buf hu;
    vb_init(&hu);
    vb_strz(&hu, "logos.view-stub");
    vb_strz(&hu, module);
    vb_strz(&hu, "1");
    vb_str(&hu, "darwin-arm64");
    uint8_t uuid[32];
    if (hu.oom) {
      b->oom = 1;
      memset(uuid, 0, sizeof uuid);
    } else {
      vs_blake3(hu.p, hu.len, uuid);
    }
    vb_free(&hu);
    uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x80); /* version 8: name-derived */
    uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
    vb_bytes(b, uuid, 16);
  }
  vb_u32(b, 0x32); /* LC_BUILD_VERSION */
  vb_u32(b, 24);
  vb_u32(b, 1);           /* PLATFORM_MACOS */
  vb_u32(b, 0x000c0000u); /* minos 12.0 */
  vb_u32(b, 0x000c0000u); /* sdk 12.0 */
  vb_u32(b, 0);           /* no tools */
  vb_u32(b, 0x1d);        /* LC_CODE_SIGNATURE */
  vb_u32(b, 16);
  vb_u32(b, sig_off);
  vb_u32(b, sig_size);
  if (b->len != 32 + cmds_size) b->oom = 1;
  vb_pad_to(b, text_off);
  for (int i = 0; i < 10; i++) vb_u32(b, code[i]);
  vb_strz(b, module);
  vb_pad_to(b, SEG_PAGE);
  vb_pad_to(b, 2 * SEG_PAGE); /* __got: 16 zero bytes, bound by dyld */
  vb_bytes(b, bind.p, bind.len);
  vb_bytes(b, trie.p, trie.len);
  vb_bytes(b, syms.p, syms.len);
  vb_bytes(b, indirect.p, indirect.len);
  vb_bytes(b, strtab.p, strtab.len);
  vb_pad_to(b, sig_off);
  int part_oom = bind.oom || trie.oom || strtab.oom || syms.oom || indirect.oom;
  vb_free(&bind);
  vb_free(&trie);
  vb_free(&strtab);
  vb_free(&syms);
  vb_free(&indirect);
  if (part_oom) b->oom = 1;
  if (b->oom) return;

  /* The ad-hoc signature over everything before it. */
  vs_buf cd;
  vb_init(&cd);
  vb_be32(&cd, 0xfade0c02u); /* CSMAGIC_CODEDIRECTORY */
  vb_be32(&cd, cd_len);
  vb_be32(&cd, 0x20400); /* version: execSeg fields */
  vb_be32(&cd, 0x2);     /* CS_ADHOC */
  vb_be32(&cd, hash_off);
  vb_be32(&cd, cd_header); /* identOffset */
  vb_be32(&cd, 2);         /* nSpecialSlots: info, requirements */
  vb_be32(&cd, n_code_slots);
  vb_be32(&cd, sig_off);  /* codeLimit */
  vb_u8(&cd, 32);         /* hashSize */
  vb_u8(&cd, 2);          /* CS_HASHTYPE_SHA256 */
  vb_u8(&cd, 0);          /* platform */
  vb_u8(&cd, 12);         /* log2 page size */
  vb_be32(&cd, 0);        /* spare2 */
  vb_be32(&cd, 0);        /* scatterOffset */
  vb_be32(&cd, 0);        /* teamOffset */
  vb_be32(&cd, 0);        /* spare3 */
  vb_be64(&cd, 0);        /* codeLimit64 */
  vb_be64(&cd, 0);        /* execSegBase */
  vb_be64(&cd, SEG_PAGE); /* execSegLimit */
  vb_be64(&cd, 0);        /* execSegFlags */
  vb_strz(&cd, ident);
  uint8_t req[12] = {0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0}; /* CSMAGIC_REQUIREMENTS, empty */
  uint8_t h[32];
  vs_sha256(req, sizeof req, h);
  vb_bytes(&cd, h, 32);        /* slot -2: requirements */
  vb_pad_to(&cd, cd.len + 32); /* slot -1: no Info.plist */
  for (size_t p = 0; p < n_code_slots; p++) {
    size_t s = p * CS_PAGE;
    size_t e = s + CS_PAGE < sig_off ? s + CS_PAGE : sig_off;
    vs_sha256(b->p + s, e - s, h);
    vb_bytes(&cd, h, 32);
  }
  if (cd.oom || cd.len != cd_len) {
    vb_free(&cd);
    b->oom = 1;
    return;
  }
  vb_be32(b, 0xfade0cc0u); /* CSMAGIC_EMBEDDED_SIGNATURE */
  vb_be32(b, sb_len);
  vb_be32(b, 2);
  vb_be32(b, 0); /* CSSLOT_CODEDIRECTORY */
  vb_be32(b, 12 + 16);
  vb_be32(b, 2); /* CSSLOT_REQUIREMENTS */
  vb_be32(b, 12 + 16 + cd_len);
  vb_bytes(b, cd.p, cd.len);
  vb_bytes(b, req, sizeof req);
  vb_pad_to(b, file_end);
  vb_free(&cd);
}
