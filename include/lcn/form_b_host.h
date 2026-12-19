/* lcn/form_b_host.h: Form B shared Qt host interface exported exclusively by `bin/lcn-qt-host`
 * (`LCN_QT_HOST_WITH_WIDGETS == 1`) [PRESENTATION-PROFILE.md §5-§8; G1222, G1223, G1224].
 *
 * Pure C11 header with opaque Qt pointers (`void *`) so `LcnQt::embed` and trusted-native embedder
 * modules never link a second static copy of `LcnQt::guard` / `LcnQt::guard_widgets` [Q3-C4].
 * `bin/lcn-qt-view-host` (Widgets-free Form A host) NEVER exports `lcn_form_b_host_v1`.
 *
 * Threading & identity contracts [Q4-C1, Q4-C5]:
 *   - All functions in `lcn_form_b_host_v1_t` MUST be called on the Qt GUI thread.
 *   - `register_embedder(host_ctx, non_null_cbs, user)` MUST be called synchronously inside the
 *     embedder's `_MODULE_init` (where `lcn_current_member_host_data()` identifies the
 *     Runtime-authenticated member). Fails closed (-1) if called outside a member scope, by a
 *     `LCN_SC_STUB` view, or by a trusted-native module not authorized under `G1222`.
 *   - `register_embedder(host_ctx, NULL, NULL)` and `teardown_embedder(...)` are permitted from the
 *     active embedder's `_MODULE_destroy` or on the Qt GUI thread during active embedder teardown;
 *     another member cannot unregister the embedder.
 *   - `on_surface_withdraw` is invoked directly and synchronously on the Qt GUI thread (NEVER
 *     queued) per `G1109`; the embedder MUST release its hold before `on_surface_withdraw` returns.
 *   - File descriptor ownership transfer [Q4-C5]: on `reply_file_pick` (`fd >= 0`) and
 *     `reply_file_save_start` (`pipe_wr_fd >= 0`), ownership of the descriptor transfers
 *     unconditionally to the host function, which wraps it immediately and guarantees closing it on
 *     every success or error path. Callers MUST pass `attachedFd.release()` and MUST NOT close it
 *     again after the call. */
#ifndef LCN_FORM_B_HOST_H
#define LCN_FORM_B_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LCN_FORM_B_HOST_VERSION 1u

/* Runtime-authenticated identity of the currently executing member [C3-C6, G1220].
 * String pointers are borrowed for the duration of the active member call; copy if retained. */
typedef struct {
  uint32_t size;       /* sizeof(lcn_member_identity_t) */
  uint64_t member_seq; /* 0 in solo mode; >= 1 in `--group` mode */
  const char *module_name;
  const char *instance_id;
  int is_trusted_native; /* 1 if `LCN_SC_TRUSTED_NATIVE`, 0 otherwise */
} lcn_member_identity_t;

/* Metadata for a mounted Form B view surface. String pointers are borrowed for the callback only. */
typedef struct {
  uint32_t size; /* sizeof(lcn_form_b_surface_info_t) */
  uint64_t surface_id;
  uint64_t member_seq;
  const char *module_name;
  const char *instance_id;
  const char *resource_folder;
  const char *entry_path;
  const char *title;
  const char *icon_path; /* NULL when no icon was declared in view.cbor */
} lcn_form_b_surface_info_t;

typedef struct {
  const char *name;
  const char *const *patterns;
  size_t pattern_count;
} lcn_form_b_file_filter_t;

typedef struct {
  uint32_t size; /* sizeof(lcn_form_b_embedder_callbacks_t) */

  /* Invoked synchronously on the Qt GUI thread when a view becomes available (and replayed
   * synchronously during `register_embedder` for views already live before the embedder joined). */
  void (*on_surface_registered)(void *user, const lcn_form_b_surface_info_t *info);

  /* Invoked directly and synchronously on the Qt GUI thread during `G1109` view withdraw.
   * The embedder MUST detach the widget and call `release_surface` before returning. */
  void (*on_surface_withdraw)(void *user, const lcn_form_b_surface_info_t *info);

  /* §8 file pick/save requests from a mounted view (invoked on the Qt GUI thread). */
  void (*on_file_pick_req)(void *user, uint64_t surface_id, uint64_t req_seq, const char *title,
                           const lcn_form_b_file_filter_t *filters, size_t filter_count);
  void (*on_file_pick_close)(void *user, uint64_t surface_id, uint64_t pick_id);
  void (*on_file_save_req)(void *user, uint64_t surface_id, uint64_t req_seq, const char *title,
                           const char *suggested_name, const lcn_form_b_file_filter_t *filters,
                           size_t filter_count);
  void (*on_file_save_done)(void *user, uint64_t surface_id, uint64_t req_seq, uint64_t save_id,
                            uint64_t total_bytes);
  void (*on_file_save_failed)(void *user, uint64_t surface_id, uint64_t save_id);

  /* Optional macOS/desktop quit hook [G1100, G1223, Q4-C3]: when non-NULL and the host worker is
   * still running, intercepts `QEvent::Quit` (e.g. Cmd-Q / Dock Quit) without terminating
   * `app.exec()` so the embedder can request an orderly Runtime group stop. */
  void (*on_quit_requested)(void *user);
} lcn_form_b_embedder_callbacks_t;

typedef struct {
  uint32_t size;    /* sizeof(lcn_form_b_host_v1_t) */
  uint32_t version; /* LCN_FORM_B_HOST_VERSION */
  void *host_ctx;

  /* Populates `out` with the calling thread's Runtime-authenticated member identity.
   * Returns 0 on success, -1 if outside a member scope or invalid arguments. */
  int (*get_current_member)(void *host_ctx, lcn_member_identity_t *out);

  /* Registers (`cbs != NULL`) or unregisters (`cbs == NULL`) the Form B embedder [G1222, Q4-C1].
   * Returns 0 on success, -1 on refusal or error. */
  int (*register_embedder)(void *host_ctx, const lcn_form_b_embedder_callbacks_t *cbs, void *user);

  /* Acquires a hold on `surface_id` (increments hold count) and returns its `QWidget *`
   * (`QQuickWidget *`), or NULL if `surface_id` is unknown, withdrawing, or no embedder is active. */
  void *(*acquire_surface)(void *host_ctx, uint64_t surface_id);

  /* Releases one hold on `surface_id` (decrements hold count; deletes any kept empty widget once
   * hold count reaches 0). Returns 0 on success, -1 on error. */
  int (*release_surface)(void *host_ctx, uint64_t surface_id);

  /* Sets the authoritative active Form B view (at most one active at a time; updates `_lcnViewHost`
   * and `Logos.View 1.0` `Host.active`). Returns 0 on success, -1 on error. */
  int (*set_surface_active)(void *host_ctx, uint64_t surface_id, int active);

  /* Updates density across all mounted Form B views (and future views). Returns 0 on success. */
  int (*set_density)(void *host_ctx, const char *density);

  /* Delivers a §8 file pick reply to `surface_id`. Transfers ownership of `fd >= 0` [Q4-C5]. */
  int (*reply_file_pick)(void *host_ctx, uint64_t surface_id, uint64_t req_seq, int ok, uint64_t pick_id,
                         const char *name, uint64_t file_size, int fd, const char *err_code,
                         const char *err_message);

  /* Delivers a §8 file save start reply to `surface_id`. Transfers ownership of `pipe_wr_fd >= 0`
   * [Q4-C5]. */
  int (*reply_file_save_start)(void *host_ctx, uint64_t surface_id, uint64_t req_seq, int ok,
                               uint64_t save_id, const char *name, uint64_t max_bytes, int pipe_wr_fd,
                               const char *err_code, const char *err_message);

  /* Delivers a §8 file save commit reply to `surface_id`. */
  int (*reply_file_save_commit)(void *host_ctx, uint64_t surface_id, uint64_t req_seq, uint64_t save_id,
                                int ok, const char *err_code, const char *err_message);

  /* Runs revised `G1109` embedder teardown: drops callbacks, closes open dialogs/menus, detaches
   * all mounted views (leaving them headless), releases kept empty widgets, interrupts
   * `embedder_qml_engine` (if non-NULL), and deletes or defers (`loopLevel > 1 || hasActiveJsFrame`)
   * `embedder_qwidget` and `embedder_qml_engine`. */
  void (*teardown_embedder)(void *host_ctx, void *embedder_qwidget, void *embedder_qml_engine);
} lcn_form_b_host_v1_t;

#if !defined(LCN_QT_HOST_API)
#if defined(_WIN32)
#if defined(LCN_QT_HOST_EXPORTS)
#define LCN_QT_HOST_API __declspec(dllexport)
#else
#define LCN_QT_HOST_API
#endif
#else
#define LCN_QT_HOST_API __attribute__((visibility("default")))
#endif
#endif

/* Exported exclusively by `bin/lcn-qt-host`; returns the active Form B v1 table or NULL if not
 * initialized. */
LCN_QT_HOST_API const lcn_form_b_host_v1_t *lcn_form_b_host_v1(void);

#ifdef __cplusplus
}
#endif

#endif
