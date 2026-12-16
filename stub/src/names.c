/* The two spec rules the emitter needs, a second copy of common's `iface/names.nim`
 * (`checkModuleName`, `projectModule`), held to it by the exhaustive name test (tests/names). */
#include <stdio.h>
#include <string.h>

#include "lcn/viewstub.h"

#define MAX_MODULE_NAME_BYTES 64 /* [SPEC RUNTIME l.284] */

static void set_err(char *err, size_t errlen, const char *msg, const char *name) {
  if (err == NULL || errlen == 0) return;
  snprintf(err, errlen, "module name \"%.80s\" %s", name, msg);
}

int lcn_vs_check_module_name(const char *name, int system, char *err, size_t errlen) {
  if (name == NULL || name[0] == '\0') {
    set_err(err, errlen, "is empty", "");
    return -1;
  }
  /* [SPEC RUNTIME l.284] `[a-z][a-z0-9_]*`, at most 64 bytes. */
  if (!(name[0] >= 'a' && name[0] <= 'z')) {
    set_err(err, errlen, "does not begin with a lowercase letter", name);
    return -1;
  }
  size_t n = 0;
  for (const char *c = name; *c != '\0'; c++, n++) {
    unsigned char u = (unsigned char)*c;
    if (!((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '_')) {
      set_err(err, errlen, "has a character outside [a-z0-9_]", name);
      return -1;
    }
    if (n >= MAX_MODULE_NAME_BYTES) {
      set_err(err, errlen, "is longer than 64 bytes", name);
      return -1;
    }
  }
  /* [SPEC RUNTIME l.285] */
  if (strstr(name, "_call_") != NULL || strstr(name, "_publish_") != NULL) {
    set_err(err, errlen, "contains _call_ or _publish_", name);
    return -1;
  }
  /* [SPEC INTERFACE l.252] `logos_` is for Logos-defined runtime and system modules. */
  if (!system && strncmp(name, "logos_", 6) == 0) {
    set_err(err, errlen, "is reserved for Logos system modules", name);
    return -1;
  }
  return 0;
}

int lcn_vs_project_module(const char *name, char *out, size_t cap) {
  /* [SPEC INTERFACE l.666-669] An underscore followed by another underscore, or ending the name,
   * becomes `_U`; every other character is kept. */
  size_t o = 0;
  for (size_t i = 0; name[i] != '\0'; i++) {
    int escape = name[i] == '_' && (name[i + 1] == '\0' || name[i + 1] == '_');
    size_t need = escape ? 2 : 1;
    if (o + need >= cap) return -1;
    out[o++] = name[i];
    if (escape) out[o++] = 'U';
  }
  if (o >= cap) return -1;
  out[o] = '\0';
  return (int)o;
}
