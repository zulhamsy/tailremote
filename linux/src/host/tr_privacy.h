#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "tr_hypr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Injected operations, mirroring the real tr_hypr / tr_capture calls so the
   controller's state machine is testable without a compositor. Task 7 grows
   this with the privacy-surface draw/clear ops. */
typedef struct {
    int (*list_monitors)(tr_hypr_mon_t *out, int cap);
    int (*list_workspaces)(tr_hypr_ws_t *out, int cap);
    /* Create/resize a headless output named `name` (the privacy output owns a
       distinct name so it never collides with the host's own capture headless).
       Sets *out_created when the call actually created the output. */
    int (*ensure_headless)(const char *name, int w, int h, int fps, float scale,
                           char *out_name, size_t out_cap, bool *out_created);
    int (*remove_headless)(const char *name);
    int (*move_workspace)(int ws, const char *mon);
    /* Task 7: cover the physical output while privacy is active. draw is
       best-effort (a non-zero return is logged/ignored by the caller and never
       fails activation); clear is idempotent. */
    int (*draw_surface)(const char *monitor);
    void (*clear_surface)(void);
    /* Omarchy per-monitor workspaces integration (optional; may be NULL).
       Every monitor owns a block of ten ids and Super+N follows the focused
       monitor's block, so a workspace moved to the headless must be adopted into
       that block or Super+N will never reach it. `active_workspace_id` reports
       the workspace shown on `monitor` (so the user's work can be re-focused on
       the headless first); `focus_workspace` focuses a workspace and its
       monitor; `change_workspace_id` renumbers a workspace into another block. */
    int (*active_workspace_id)(const char *monitor, int *out_id);
    int (*focus_workspace)(int ws);
    int (*change_workspace_id)(int ws, int new_id);
    /* Physical-input guard (optional; may be NULL). block_input grabs the
       machine's physical keyboard/pointer so a person at the console cannot
       type or click into the hidden desktop: returns 0 when grabbed, 1 when
       only partially grabbed (degraded), -1 when unavailable. The last two are
       warn-and-continue and never fail activation. unblock_input releases the
       grab and is idempotent. The controller owns the lifecycle: block once at
       the end of a successful activation, unblock on deactivate, on recover, and
       on every activation rollback (never leave input grabbed). Both are wired
       to the real guard client in Task 7. */
    int (*block_input)(void);
    void (*unblock_input)(void);
    /* Per-headless workspace layout orientation (optional; may be NULL).
       Applies the portrait/landscape workspace orientation rule for `headless`
       (vertical when the source physical monitor is taller than wide) or clears
       it (vertical=false). Best-effort: non-zero is logged and never fails
       activation, deactivate, or recovery. */
    int (*set_headless_orientation)(const char *headless, bool vertical);
} tr_privacy_ops_t;

/* Production ops backed by tr_hypr + tr_capture. Declared here so the host can
   bind the controller; defined in tr_privacy_hypr.c (kept out of tr_privacy.c
   so the pure controller keeps linking into test_privacy without those deps). */
extern const tr_privacy_ops_t tr_privacy_hypr_ops;

#define TR_PRIVACY_MAX_MOVED 64

/* One streamed headless per physical monitor. Enough for any realistic
   multi-output desktop (and more than the 2-4 the client switcher handles). */
#define TR_PRIVACY_MAX_MONITORS 8

/* Fixed storage for the crash-marker path copied into the controller. */
#define TR_PRIVACY_MARKER_PATH_MAX 1024

/* Distinct name for the privacy headless output (single-monitor case), and the
   prefix for the numbered per-monitor outputs (multi-monitor case). Chosen so
   the privacy path can never remove (or be confused with) the host's own capture
   headless output. */
#define TR_PRIVACY_HEADLESS_NAME "TAILREMOTE-PRIV"
#define TR_PRIVACY_HEADLESS_PREFIX "TAILREMOTE-PRIV"

/* One hidden physical monitor and the headless output streamed in its place. */
typedef struct {
    char physical[64];       /* source physical monitor hidden while active */
    char headless[64];       /* its streamed headless output */
    bool headless_created;   /* this controller created `headless` and owns removal */
    int headless_block;      /* block of ten ids the headless owns (Omarchy); 0 = unknown */
    int width, height, fps;  /* the source monitor's mode */
    float scale;             /* the source monitor's scale */
    int active_ws;           /* workspace the source monitor was showing at activation */
} tr_privacy_monitor_t;

typedef struct tr_privacy {
    bool active;
    /* One entry per non-headless monitor that was hidden, in monitor order. */
    tr_privacy_monitor_t monitors[TR_PRIVACY_MAX_MONITORS];
    int monitors_n;
    int primary_index; /* index into monitors[] of the primary (target) monitor */
    struct {
        int ws;      /* id while moved (post-renumber) */
        int orig_id; /* id before activation, to restore on release */
        char from[64];
        char headless[64];
    } moved[TR_PRIVACY_MAX_MOVED];
    int moved_n;
    const tr_privacy_ops_t *ops;
    /* Optional crash-marker path configured by the host. Activation atomically
       persists the complete map here before moving any workspace; empty skips
       marker I/O (as in unit tests that exercise the pure controller). */
    char marker_path[TR_PRIVACY_MARKER_PATH_MAX];
} tr_privacy_t;

/* Zero the controller and bind it to ops (ops is borrowed, not copied). */
void tr_privacy_init(tr_privacy_t *p, const tr_privacy_ops_t *ops);

/* Set (or clear with NULL/"") the crash-marker path. The path is copied; when
   configured, tr_privacy_activate persists the complete per-monitor map there
   atomically before mutating workspaces so a crash can be recovered exactly. */
void tr_privacy_set_marker_path(tr_privacy_t *p, const char *path);

/* Host-restart crash marker: a file holding the active per-monitor map, written
   atomically by activation before any workspace moves and removed by the host
   when privacy is cleanly released. A stale marker at start means the previous
   run died while active, so the host must run tr_privacy_recover. Filesystem-only
   (stdio/POSIX), so the pure controller keeps linking into test_privacy without
   the Hyprland/capture deps. The resolved path is config dir +
   "/privacy-active"; the host computes it. */
int tr_privacy_marker_set(const char *path, bool on); /* 0 on success */
bool tr_privacy_marker_present(const char *path);

/* Persist / reload the active per-monitor map as a plain-text file so a crashed
   run can restore each monitor and workspace id exactly. save writes the whole
   map (monitors, moved records, primary index) to a temporary file in the same
   directory, fsyncs it, and atomically renames it over `path`; on any failure it
   unlinks the temp and leaves an existing marker intact. load refills the map
   (preserving ops and marker path) and returns non-zero on a missing or
   malformed file. Filesystem-only (stdio/POSIX), so the pure controller keeps
   linking into test_privacy without the Hyprland/capture deps. */
int tr_privacy_marker_save(const char *path, const tr_privacy_t *p);
int tr_privacy_marker_load(const char *path, tr_privacy_t *p);

/* The primary (target) monitor's entry, or NULL when primary_index is invalid. */
const tr_privacy_monitor_t *tr_privacy_primary(const tr_privacy_t *p);

/* Hide every physical monitor's workspaces behind one headless output per
   non-headless monitor, each created at its source monitor's current mode +
   scale, and draw the cover on every physical output. `monitor` names the
   primary physical monitor (its headless is `monitors[primary_index]`). When a
   marker path is configured, the complete planned map is atomically persisted
   before any workspace is moved and again after block renumbering so a crash
   can recover exact monitors and ids. Idempotent while active. On failure rolls
   back any partial change (including headless outputs and an attempt marker
   when no prior marker existed), sets a human-readable warn, and returns
   non-zero with active == false. */
int tr_privacy_activate(tr_privacy_t *p, const char *monitor, char *warn, size_t warn_cap);

/* Activate using the focused non-headless monitor as the primary (its mode/scale),
   else the first non-headless monitor, moving workspaces off every non-headless
   monitor. */
int tr_privacy_activate_default(tr_privacy_t *p, char *warn, size_t warn_cap);

/* Move everything currently on the headless output back (recorded monitor, or
   the physical target for work created during the session) and remove the
   headless output when this controller created it. No-op when inactive. Returns
   0 only when every workspace was moved back and the output removed; a non-zero
   return means user work may still sit on the headless output, which is then
   deliberately left in place. */
int tr_privacy_deactivate(tr_privacy_t *p);

/* Deactivate-like restore that is safe when no in-memory history exists (host
   restart / crash while active). Discovers every privacy headless from the
   monitor list and resolves each destination from the recorded map, else from
   its name (TAILREMOTE-PRIV-<n> -> nth non-headless monitor; plain/malformed ->
   first non-headless). For each workspace it prefers a recorded move (matched
   by its post-renumber ws id OR its orig_id, covering crashes before/after
   renumber); otherwise it moves it to the resolved destination and reconstructs
   the original id from Omarchy's block math (dest_index * 10 + slot + 1).
   Removes an output only after a fully successful sweep, leaving active ==
   false. Works with moved_n == 0 or a partial/malformed map. `exclude_name`
   (may be NULL) is skipped when discovering outputs, so a caller can protect
   its own headless monitor (e.g. the host's capture headless) from removal.
   Returns 0 only on full success; on failure the caller must keep the crash
   marker so a later start retries. */
int tr_privacy_recover(tr_privacy_t *p, const char *exclude_name);

bool tr_privacy_is_active(const tr_privacy_t *p);

/* Privacy is authoritative over the client's display choice. While active: a
   physical monitor name maps to its own headless output; a privacy headless id
   maps to itself; NULL/unknown maps to the primary headless (NULL only when no
   primary monitor is known). Inactive or NULL controller returns requested
   unchanged. Pure: no tr_hypr / tr_capture calls. */
const char *tr_privacy_effective_display(const tr_privacy_t *p, const char *requested);

#ifdef __cplusplus
}
#endif
