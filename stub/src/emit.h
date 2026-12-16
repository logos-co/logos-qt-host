/* emit.h: the per-format writers behind lcn_vs_emit. Internal.
 *
 * Each writer gets a module name already checked by lcn_vs_check_module_name (system = 0) and its
 * C projection, and appends the whole stub to `b`. */
#ifndef LCN_VS_EMIT_H
#define LCN_VS_EMIT_H

#include "buf.h"
#include "lcn/viewstub.h"

/* The three exports' common prefix is "logos_" <C> "_MODULE_"; their suffixes in byte order. */
#define VS_SUFFIX_DESTROY "destroy"
#define VS_SUFFIX_INIT "init"
#define VS_SUFFIX_NAME "name"

/* The adapter's two entry points (include/lcn/qml_adapter.h), part of format 1. */
#define VS_ADAPTER_INIT "lcn_qml_adapter_init"
#define VS_ADAPTER_DESTROY "lcn_qml_adapter_destroy"

void vs_emit_macho_arm64(vs_buf *b, const char *module, const char *cname);
void vs_emit_elf(vs_buf *b, const char *module, const char *cname, lcn_vs_platform platform);
void vs_emit_pe_x64(vs_buf *b, const char *module, const char *cname);

/* BLAKE3-256 over `n` bytes. */
void vs_blake3(const uint8_t *data, size_t n, uint8_t out[32]);

#endif
