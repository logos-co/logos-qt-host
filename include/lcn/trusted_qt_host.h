/* lcn/trusted_qt_host.h: host services exposed by a single-image Qt host process
 * (`lcn-qt-view-host` / `lcn-qt-host`) to trusted-native modules [G1180, Q2-C1].
 *
 * Pure C header with opaque Qt pointers so consumers (and non-Qt headers) are not forced to pull
 * Qt headers. Every callback hits the host executable's ONE static image of LcnQt::guard (or
 * LcnQt::guard_widgets in `lcn-qt-host`): a dlopen'd trusted-native module MUST NOT statically
 * link a second copy of LcnQt::guard or LcnQt::guard_widgets (guard/README.md).
 *
 * Threading:
 *   - `run_on_main` may be called from any thread; it runs `fn(arg)` synchronously on the Qt GUI
 *     thread and returns after `fn` completes.
 *   - `allow_view_window`, `refuse_view_drops`, `trust_dialog`, `register_engine_setup`, and
 *     `register_view_surface_hooks` MUST be called on the Qt GUI thread.
 *   - `on_mount` and `on_withdraw` are invoked synchronously on the Qt GUI thread. */
#ifndef LCN_TRUSTED_QT_HOST_H
#define LCN_TRUSTED_QT_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LCN_TRUSTED_QT_HOST_VERSION 1u

/* Metadata and Qt handles passed to `on_mount` / `on_withdraw` on the Qt main thread.
 * All string pointers are borrowed for the duration of the callback; copy if retained. */
typedef struct {
  uint32_t size; /* sizeof(lcn_view_surface_info_t) */
  const char *module_name;
  const char *resource_folder;
  const char *entry_path;
  const char *title;
  const char *icon_path; /* NULL when no icon was declared in view.cbor */
  void *qml_engine;      /* QQmlEngine* */
  void *root_object;     /* QObject* (typically QQuickItem*) */
} lcn_view_surface_info_t;

typedef void (*lcn_view_mount_fn)(void *user, const lcn_view_surface_info_t *info);
typedef void (*lcn_view_withdraw_fn)(void *user, const lcn_view_surface_info_t *info);
typedef void (*lcn_engine_setup_fn)(void *user, const char *module_name, void *qml_engine);
/* Invoked on liblcn_member's channel-delivery thread (NOT the Qt GUI thread) when Runtime opens
 * a host channel to this process [Q3-C3, Q3-C7]. All three `const char*` pointers are borrowed
 * only until this callback returns; the handler takes ownership of `fd` (must close or transfer). */
typedef void (*lcn_host_channel_fn)(void *user, const char *channel_name, const char *peer_module,
                                    const char *peer_instance_id, int fd);
/* Invoked synchronously on the Qt GUI thread whenever the count of open `trust_dialog` dialogs
 * transitions between 0 and >0 (`any_open` == 1 when open, 0 when all closed) [Q3-C4]. */
typedef void (*lcn_trusted_dialog_observer_fn)(void *user, int any_open);

typedef struct {
  uint32_t size;    /* sizeof(lcn_trusted_qt_host_v1_t) */
  uint32_t version; /* LCN_TRUSTED_QT_HOST_VERSION */
  void *host_ctx;

  /* Runs `fn(arg)` synchronously on the Qt GUI thread. */
  void (*run_on_main)(void *host_ctx, void (*fn)(void *), void *arg);

  /* Registers a callback invoked on each freshly configured view QQmlEngine before QML loads.
   * Returns 0 on success, -1 if already registered or invalid arguments. */
  int (*register_engine_setup)(void *host_ctx, lcn_engine_setup_fn fn, void *user);

  /* Registers callbacks invoked synchronously on the Qt GUI thread when a view mounts or
   * withdraws. Passing NULL for both unregisters. Returns 0 on success, -1 on error. */
  int (*register_view_surface_hooks)(void *host_ctx, lcn_view_mount_fn on_mount,
                                     lcn_view_withdraw_fn on_withdraw, void *user);

  /* Single-image forwarding hooks into LcnQt::guard / LcnQt::guard_widgets [Q2-C1]. */
  void (*allow_view_window)(void *host_ctx, void *qwindow); /* QWindow* */
  void (*refuse_view_drops)(void *host_ctx, void *qobject); /* QObject* */

  /* Single-image forwarding hook to lcn::qt::trustDialog(QDialog*).
   * NULL in `lcn-qt-view-host` (which links no Qt Widgets); non-NULL in `lcn-qt-host`. */
  void *(*trust_dialog)(void *host_ctx, void *qdialog); /* QDialog* -> QObject* helper */

  /* Registers a handler for C2 `on_channel` deliveries (passing NULL unregisters; when no handler
   * is registered, the host closes delivered fds) [Q3-C7]. Returns 0 on success, -1 on error. */
  int (*register_channel_handler)(void *host_ctx, lcn_host_channel_fn fn, void *user);

  /* Registers an observer notified on the Qt GUI thread when `trust_dialog` dialogs open/close
   * (passing NULL unregisters) [Q3-C4]. NULL in `lcn-qt-view-host`; non-NULL in `lcn-qt-host`. */
  int (*register_trusted_dialog_observer)(void *host_ctx, lcn_trusted_dialog_observer_fn fn, void *user);
} lcn_trusted_qt_host_v1_t;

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

/* Exported by the single host executable image; returns the process's active v1 table or NULL if
 * the host has not initialized yet. */
LCN_QT_HOST_API const lcn_trusted_qt_host_v1_t *lcn_trusted_qt_host_v1(void);

#ifdef __cplusplus
}
#endif

#endif
