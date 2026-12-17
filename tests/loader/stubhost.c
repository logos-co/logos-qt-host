/* stubhost: loads view stubs on the platform's own loader and checks each one (plan §3.5, W1).
 *
 *   stubhost load ADAPTER (MODULE STUB)...  the adapter by its full path, then every stub, all kept
 *                                           loaded at once; for each, its three exports under the
 *                                           projected name, what the adapter saw, the 32-byte
 *                                           result intact, and its import slots read-only
 *   stubhost noadapter STUB                 with no adapter loaded, the stub must be refused at load
 *   stubhost bti ADAPTER MODULE STUB        linux-aarch64: a call that skips `bti c` must trap
 *   stubhost plain PLAIN                    loads the ordinary library (W1's comparison)
 *
 * Exit 0 when every check holds, 1 on a failure, 77 when the case cannot run here.
 * The macOS build refuses to run with an LC_RPATH of its own (plan §3.2). */
#if defined(__linux__)
#define _GNU_SOURCE /* dladdr, dl_iterate_phdr */
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lcn/qml_adapter.h"
#include "lcn/viewstub.h"

#ifdef _WIN32
#include <windows.h>
typedef HMODULE lib_t;
#else
#include <dlfcn.h>
typedef void *lib_t;
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

#if defined(__linux__)
#include <link.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#ifndef HWCAP2_BTI
#define HWCAP2_BTI (1UL << 17)
#endif
#endif

typedef struct {
  unsigned init_calls, destroy_calls;
  const void *input;
  const void *out_context;
  const void *context;
  const char *init_module;
  const char *destroy_module;
} lcn_test_seen;

typedef const char *(*name_fn)(void);
typedef logos_result_t (*init_fn)(const logos_module_init_input_t *, logos_module_context_t **);
typedef void (*destroy_fn)(logos_module_context_t *);
typedef void (*seen_fn)(lcn_test_seen *, const void **, const char **, const uint8_t **, size_t *);
typedef int (*plain_fn)(void);

static int failures;

#define FAIL(...)                                                                                            \
  do {                                                                                                       \
    failures++;                                                                                              \
    fprintf(stderr, "FAIL: ");                                                                               \
    fprintf(stderr, __VA_ARGS__);                                                                            \
    fprintf(stderr, "\n");                                                                                   \
  } while (0)

/* ---- the platform's loader ---- */

static lib_t lib_open(const char *path) {
#ifdef _WIN32
  wchar_t w[1024];
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) == 0) return NULL;
  HMODULE h = LoadLibraryW(w);
  if (h == NULL) fprintf(stderr, "LoadLibraryW %s: error %lu\n", path, (unsigned long)GetLastError());
  return h;
#else
  void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (h == NULL) fprintf(stderr, "dlopen %s: %s\n", path, dlerror());
  return h;
#endif
}

/* The symbol's address, copied into the function pointer at `out` (no object-to-function cast). */
static int lib_sym(lib_t h, const char *name, void *out, size_t size) {
#ifdef _WIN32
  FARPROC p = GetProcAddress(h, name);
#else
  void *p = dlsym(h, name);
#endif
  if (p == NULL || size != sizeof p) return -1;
  memcpy(out, &p, sizeof p);
  return 0;
}

static uintptr_t fn_addr(const void *fnptr, size_t size) {
  uintptr_t a = 0;
  memcpy(&a, fnptr, size < sizeof a ? size : sizeof a);
  return a;
}

/* The base address of the image holding `addr`. */
static uintptr_t image_base(uintptr_t addr) {
#ifdef _WIN32
  HMODULE m = NULL;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCWSTR)addr, &m))
    return 0;
  return (uintptr_t)m;
#else
  Dl_info info;
  void *p;
  memcpy(&p, &addr, sizeof p);
  if (dladdr(p, &info) == 0) return 0;
  return (uintptr_t)info.dli_fbase;
#endif
}

/* ---- the import slots: found by their bound values, then their page's protection ---- */

static int is_read_only(uintptr_t addr) {
#if defined(_WIN32)
  MEMORY_BASIC_INFORMATION mbi;
  if (VirtualQuery((LPCVOID)addr, &mbi, sizeof mbi) == 0) return -1;
  DWORD w = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  return (mbi.Protect & w) == 0;
#elif defined(__APPLE__)
  mach_vm_address_t a = addr;
  mach_vm_size_t size = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t object = MACH_PORT_NULL;
  if (mach_vm_region(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count,
                     &object) != KERN_SUCCESS ||
      a > addr)
    return -1;
  return (info.protection & VM_PROT_WRITE) == 0;
#else
  FILE *f = fopen("/proc/self/maps", "r");
  if (f == NULL) return -1;
  char line[512];
  int r = -1;
  while (fgets(line, sizeof line, f) != NULL) {
    unsigned long lo, hi;
    char perms[8];
    if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3) continue;
    if (addr >= lo && addr < hi) {
      r = perms[1] != 'w';
      break;
    }
  }
  fclose(f);
  return r;
#endif
}

/* Scans [p, p+n) for pointer-sized slots holding want[0] and want[1]. */
static void scan(uintptr_t p, size_t n, const uintptr_t want[2], uintptr_t slot[2]) {
  for (size_t off = 0; off + sizeof(uintptr_t) <= n; off += sizeof(uintptr_t)) {
    uintptr_t v;
    memcpy(&v, (const void *)(p + off), sizeof v);
    for (int i = 0; i < 2; i++)
      if (v == want[i] && slot[i] == 0) slot[i] = p + off;
  }
}

#if defined(__linux__)
struct phdr_find {
  uintptr_t base;
  const uintptr_t *want;
  uintptr_t *slot;
};

static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data) {
  (void)size;
  struct phdr_find *f = data;
  if (info->dlpi_addr != f->base) return 0;
  for (int i = 0; i < info->dlpi_phnum; i++) {
    const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
    if (ph->p_type == PT_LOAD && (ph->p_flags & PF_W))
      scan(info->dlpi_addr + ph->p_vaddr, ph->p_filesz, f->want, f->slot);
  }
  return 1;
}
#endif

static void find_slots(uintptr_t base, const uintptr_t want[2], uintptr_t slot[2]) {
  slot[0] = slot[1] = 0;
#if defined(_WIN32)
  const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
  const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + (uintptr_t)dos->e_lfanew);
  IMAGE_DATA_DIRECTORY iat = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT];
  scan(base + iat.VirtualAddress, iat.Size, want, slot);
#elif defined(__APPLE__)
  unsigned long size = 0;
  uint8_t *got = getsectiondata((const struct mach_header_64 *)base, "__DATA_CONST", "__got", &size);
  if (got != NULL) scan((uintptr_t)got, size, want, slot);
#else
  struct phdr_find f = {base, want, slot};
  dl_iterate_phdr(phdr_cb, &f);
#endif
}

/* ---- the cases ---- */

#if defined(__APPLE__)
/* Fable's check (review §3): with an LC_RPATH, dyld can load the adapter itself. */
static int has_lc_rpath(void) {
  const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(0);
  const uint8_t *p = (const uint8_t *)(mh + 1);
  for (uint32_t i = 0; i < mh->ncmds; i++) {
    const struct load_command *lc = (const struct load_command *)p;
    if (lc->cmd == LC_RPATH) return 1;
    p += lc->cmdsize;
  }
  return 0;
}
#endif

struct stub {
  const char *module;
  lib_t h;
  name_fn name;
  init_fn init;
  destroy_fn destroy;
};

static int resolve(struct stub *s) {
  char cname[160], sym[200];
  if (lcn_vs_project_module(s->module, cname, sizeof cname) < 0) return -1;
  snprintf(sym, sizeof sym, "logos_%s_MODULE_name", cname);
  if (lib_sym(s->h, sym, &s->name, sizeof s->name) != 0) return -1;
  snprintf(sym, sizeof sym, "logos_%s_MODULE_init", cname);
  if (lib_sym(s->h, sym, &s->init, sizeof s->init) != 0) return -1;
  snprintf(sym, sizeof sym, "logos_%s_MODULE_destroy", cname);
  if (lib_sym(s->h, sym, &s->destroy, sizeof s->destroy) != 0) return -1;
  return 0;
}

static int cmd_load(int argc, char **argv) {
  if (argc < 5 || (argc - 3) % 2 != 0) return 2;
  lib_t adapter = lib_open(argv[2]);
  if (adapter == NULL) return 1;
  seen_fn seen_of;
  void (*a_init)(void), (*a_destroy)(void);
  if (lib_sym(adapter, "lcn_test_adapter_seen", &seen_of, sizeof seen_of) != 0 ||
      lib_sym(adapter, "lcn_qml_adapter_init", &a_init, sizeof a_init) != 0 ||
      lib_sym(adapter, "lcn_qml_adapter_destroy", &a_destroy, sizeof a_destroy) != 0) {
    FAIL("the adapter lacks its entry points");
    return 1;
  }
  uintptr_t want[2] = {fn_addr(&a_init, sizeof a_init), fn_addr(&a_destroy, sizeof a_destroy)};
  size_t n = (size_t)(argc - 3) / 2;
  struct stub *stubs = calloc(n, sizeof *stubs);
  if (stubs == NULL) return 1;

  /* All of them loaded before any is called: they share one preferred base. */
  for (size_t i = 0; i < n; i++) {
    stubs[i].module = argv[3 + 2 * i];
    stubs[i].h = lib_open(argv[4 + 2 * i]);
    if (stubs[i].h == NULL) {
      FAIL("%s: not loaded", stubs[i].module);
      continue;
    }
    if (resolve(&stubs[i]) != 0) FAIL("%s: an export is missing", stubs[i].module);
  }

  for (size_t i = 0; i < n; i++) {
    struct stub *s = &stubs[i];
    if (s->h == NULL || s->name == NULL || s->init == NULL || s->destroy == NULL) continue;
    const char *nm = s->name();
    if (nm == NULL || strcmp(nm, s->module) != 0) {
      FAIL("%s: name() gave %s", s->module, nm == NULL ? "NULL" : nm);
      continue;
    }
    uintptr_t base = image_base(fn_addr(&s->name, sizeof s->name));
    if (base == 0 || image_base((uintptr_t)nm) != base)
      FAIL("%s: the name is not in the stub's image", s->module);

    lcn_test_seen before, after;
    const void *sc;
    const char *sm;
    const uint8_t *sd;
    size_t sdl;
    seen_of(&before, &sc, &sm, &sd, &sdl);
    logos_module_init_input_t input;
    memset(&input, 0, sizeof input);
    logos_module_context_t *ctx = NULL;
    logos_result_t r = s->init(&input, &ctx);
    seen_of(&after, &sc, &sm, &sd, &sdl);
    if (after.init_calls != before.init_calls + 1) FAIL("%s: init did not reach the adapter", s->module);
    if (after.input != &input || after.out_context != (const void *)&ctx)
      FAIL("%s: init's arguments did not reach the adapter unchanged", s->module);
    if (after.init_module != nm) FAIL("%s: init passed another module pointer", s->module);
    if ((const void *)ctx != sc) FAIL("%s: the context did not come back", s->module);
    if ((int)r.code != 7 || r.message != sm || r.detail != sd || r.detail_len != sdl)
      FAIL("%s: the 32-byte result did not come back intact", s->module);

    s->destroy(ctx);
    seen_of(&after, &sc, &sm, &sd, &sdl);
    if (after.destroy_calls != before.destroy_calls + 1)
      FAIL("%s: destroy did not reach the adapter", s->module);
    if (after.context != (const void *)ctx || after.destroy_module != nm)
      FAIL("%s: destroy's arguments did not reach the adapter unchanged", s->module);

    uintptr_t slot[2];
    find_slots(base, want, slot);
    for (int k = 0; k < 2; k++) {
      if (slot[k] == 0) {
        FAIL("%s: import slot %d not found", s->module, k);
        continue;
      }
      int ro = is_read_only(slot[k]);
      if (ro != 1)
        FAIL("%s: import slot %d is %s after the load", s->module, k,
             ro == 0 ? "writable" : "of unknown protection");
    }
    if (i < 3 || i + 1 == n) printf("ok %s\n", s->module);
  }
  /* The same module from two files (a view restarted while its old copy is still mapped): both work,
   * checked above; say whether the loader made two images or gave back the first. */
  for (size_t i = 0; i < n; i++)
    for (size_t j = i + 1; j < n; j++) {
      if (strcmp(stubs[i].module, stubs[j].module) != 0 || stubs[i].name == NULL || stubs[j].name == NULL)
        continue;
      uintptr_t a = image_base(fn_addr(&stubs[i].name, sizeof stubs[i].name));
      uintptr_t b = image_base(fn_addr(&stubs[j].name, sizeof stubs[j].name));
      printf("%s from two files: %s\n", stubs[i].module,
             a != b ? "two images, both work" : "one image, both work");
    }
  printf("%zu stubs loaded at once, %d failures\n", n, failures);
#if defined(__linux__)
  /* Whether the calls ran under a shadow stack (x86-64, Linux 6.6+), for the record. */
  FILE *st = fopen("/proc/self/status", "r");
  char line[256];
  while (st != NULL && fgets(line, sizeof line, st) != NULL)
    if (strncmp(line, "x86_Thread_features:", 20) == 0) printf("%s", line);
  if (st != NULL) fclose(st);
#endif
  free(stubs);
  return failures == 0 ? 0 : 1;
}

static int cmd_noadapter(int argc, char **argv) {
  if (argc != 3) return 2;
  lib_t h = lib_open(argv[2]);
  if (h != NULL) {
    FAIL("%s: loaded with no adapter in the process", argv[2]);
    return 1;
  }
  printf("refused at load, as it must be\n");
  return 0;
}

static int cmd_bti(int argc, char **argv) {
  if (argc != 5) return 2;
#if defined(__linux__) && defined(__aarch64__)
  if ((getauxval(AT_HWCAP2) & HWCAP2_BTI) == 0) {
    printf("bti: this CPU has no BTI; not run\n");
    return 77;
  }
  if (lib_open(argv[2]) == NULL) return 1;
  struct stub s = {argv[3], lib_open(argv[4]), NULL, NULL, NULL};
  if (s.h == NULL || resolve(&s) != 0) return 1;
  if (strcmp(s.name(), s.module) != 0) return 1; /* through `bti c`: allowed */
  pid_t pid = fork();
  if (pid == 0) {
    name_fn skip;
    uintptr_t a = fn_addr(&s.name, sizeof s.name) + 4; /* past `bti c` */
    memcpy(&skip, &a, sizeof skip);
    (void)skip();
    _exit(0);
  }
  int st = 0;
  if (pid < 0 || waitpid(pid, &st, 0) != pid) return 1;
  if (WIFSIGNALED(st) && WTERMSIG(st) == SIGILL) {
    printf("bti: an indirect call past `bti c` trapped (SIGILL): the stub's code is guarded\n");
    return 0;
  }
  FAIL("bti: an indirect call past `bti c` did not trap (status %d): BTI is not enforced", st);
  return 1;
#else
  (void)argv;
  printf("bti: linux-aarch64 only; not run\n");
  return 77;
#endif
}

static int cmd_plain(int argc, char **argv) {
  if (argc != 3) return 2;
  lib_t h = lib_open(argv[2]);
  if (h == NULL) return 1;
  plain_fn f;
  if (lib_sym(h, "plain_answer", &f, sizeof f) != 0 || f() != 42) {
    FAIL("plain: the export did not answer");
    return 1;
  }
  printf("plain: loaded and called\n");
  return 0;
}

int main(int argc, char **argv) {
#if defined(__APPLE__)
  if (has_lc_rpath()) {
    fprintf(stderr, "stubhost: this test host has an LC_RPATH; it must have none\n");
    return 1;
  }
#endif
  int rc = 2;
  if (argc >= 2 && strcmp(argv[1], "load") == 0)
    rc = cmd_load(argc, argv);
  else if (argc >= 2 && strcmp(argv[1], "noadapter") == 0)
    rc = cmd_noadapter(argc, argv);
  else if (argc >= 2 && strcmp(argv[1], "bti") == 0)
    rc = cmd_bti(argc, argv);
  else if (argc >= 2 && strcmp(argv[1], "plain") == 0)
    rc = cmd_plain(argc, argv);
  if (rc == 2)
    fprintf(stderr, "usage: stubhost load ADAPTER (MODULE STUB)... | noadapter STUB |"
                    " bti ADAPTER MODULE STUB | plain PLAIN\n");
  return rc;
}
