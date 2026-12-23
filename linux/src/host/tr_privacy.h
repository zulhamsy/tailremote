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
} tr_privacy_ops_t;

/* Production ops backed by tr_hypr + tr_capture. Declared here so the host can
   bind the controller; defined in tr_privacy_hypr.c (kept out of tr_privacy.c
   so the pure controller keeps linking into test_privacy without those deps). */
extern const tr_privacy_ops_t tr_privacy_hypr_ops;

#define TR_PRIVACY_MAX_MOVED 64

/* Distinct name for the privacy headless output. Chosen so the privacy path can
   never remove (or be confused with) the host's own capture headless output. */
#define TR_PRIVACY_HEADLESS_NAME "TAILREMOTE-PRIV"

typedef struct tr_privacy {
    bool active;
    /* True when this controller created p->headless and so owns its removal.
       Never remove an output another subsystem created. */
    bool headless_created;
    char headless[64];
    char target[64]; /* physical monitor hidden while active */
    /* Block of ten workspace ids the headless output owns (Omarchy per-monitor
       workspaces). 0 when unknown / not renumbering: workspaces then keep their
       ids, which is correct only when the compositor does not key Super+N on the
       focused monitor's block. */
    int headless_block;
    struct {
        int ws;      /* id while moved (post-renumber) */
        int orig_id; /* id before activation, to restore on release */
        char from[64];
    } moved[TR_PRIVACY_MAX_MOVED];
    int moved_n;
    const tr_privacy_ops_t *ops;
} tr_privacy_t;

/* Zero the controller and bind it to ops (ops is borrowed, not copied). */
void tr_privacy_init(tr_privacy_t *p, const tr_privacy_ops_t *ops);

/* Host-restart crash marker: a file the host creates just before privacy turns
   active and removes when it is released. A stale marker at start means the
   previous run died while active, so the host must run tr_privacy_recover.
   Filesystem-only (stdio), so the pure controller keeps linking into
   test_privacy without the Hyprland/capture deps. Initialised with the resolved
   marker path (config dir + "/privacy-active"); the host computes it. */
int tr_privacy_marker_set(const char *path, bool on); /* 0 on success */
bool tr_privacy_marker_present(const char *path);

/* Hide every physical monitor's workspaces behind a headless output created at
   the target monitor's current mode + scale, and draw the cover on the target.
   Workspaces on all non-headless monitors are moved (so no physical output keeps
   showing live work); `monitor` selects the headless mode and the covered output.
   Idempotent while active. On failure rolls back any partial change, sets a
   human-readable warn, and returns non-zero with active == false. */
int tr_privacy_activate(tr_privacy_t *p, const char *monitor, char *warn, size_t warn_cap);

/* Activate using the first non-headless monitor as the target (its mode/scale),
   moving workspaces off every non-headless monitor. */
int tr_privacy_activate_default(tr_privacy_t *p, char *warn, size_t warn_cap);

/* Move everything currently on the headless output back (recorded monitor, or
   the physical target for work created during the session) and remove the
   headless output when this controller created it. No-op when inactive. Returns
   0 only when every workspace was moved back and the output removed; a non-zero
   return means user work may still sit on the headless output, which is then
   deliberately left in place. */
int tr_privacy_deactivate(tr_privacy_t *p);

/* Deactivate-like restore that is safe when no in-memory history exists (host
   restart / crash while active). Discovers the headless output from the monitor
   list (preferring the privacy name) when p->headless is unset, sweeps every
   workspace on it back to its recorded monitor (else the first non-headless
   monitor), removes it, and leaves active == false. Works with moved_n == 0.
   `exclude_name` (may be NULL) is skipped when discovering the headless output,
   so a caller can protect its own headless monitor (e.g. the host's capture
   headless) from removal. Returns 0 only on full success; on failure the caller
   must keep the crash marker so a later start retries. */
int tr_privacy_recover(tr_privacy_t *p, const char *exclude_name);

bool tr_privacy_is_active(const tr_privacy_t *p);

/* Privacy is authoritative over the client's display choice: while active and a
   headless output is known, return that output's id so a physical display
   request is redirected to the streamed output; otherwise return requested
   unchanged. Pure: no tr_hypr / tr_capture calls. */
const char *tr_privacy_effective_display(const tr_privacy_t *p, const char *requested);

#ifdef __cplusplus
}
#endif
