/* Production tr_privacy_ops_t binding the pure controller to the real Hyprland
   command helpers (tr_hypr) and the capture layer's headless-output calls. Kept
   in its own translation unit so tr_privacy.c stays free of tr_hypr/tr_capture
   and can link into test_privacy. See tr_privacy.h. */
#include "tr_privacy.h"

#include "host/tr_input_guard.h"
#include "panel/tr_privacy_surface.h"
#include "tr_capture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Forward the controller's desired output name (distinct from the host's own
   capture headless) and its created flag to the capture layer. */
static int ops_ensure_headless(const char *name, int w, int h, int fps, float scale,
                               char *out_name, size_t out_cap, bool *out_created) {
    return tr_capture_ensure_headless(name, w, h, fps, scale, out_name, out_cap, out_created);
}

/* The workspace id `monitor` is currently showing (0 when unknown). */
static int ops_active_workspace_id(const char *monitor, int *out_id) {
    if (!monitor || !monitor[0] || !out_id) return -1;
    tr_hypr_mon_t mons[64];
    int n = tr_hypr_list_monitors(mons, 64);
    for (int i = 0; i < n; ++i) {
        if (strcmp(mons[i].name, monitor) == 0) {
            *out_id = mons[i].active_ws;
            return 0;
        }
    }
    return -1;
}

/* Focus a workspace (and, implicitly, its monitor). */
static int ops_focus_workspace(int ws) {
    char expr[128];
    int n = snprintf(expr, sizeof(expr),
                     "hl.dispatch(hl.dsp.focus({ workspace = tostring(%d) }))", ws);
    if (n <= 0 || (size_t)n >= sizeof(expr)) return -1;
    return tr_hypr_run_eval(expr, NULL, NULL);
}

/* Renumber a workspace, adopting it into another monitor's block (Omarchy
   per-monitor workspaces).

   `hyprctl eval` exits 0 even when the dispatch fails ("ID is taken",
   "no such workspace"), so success is confirmed by re-reading the workspace
   list; the retry also absorbs the brief window before Hyprland releases the
   headless's empty placeholder. */
static int ops_change_workspace_id(int ws, int new_id) {
    if (ws == new_id) return 0;
    char expr[192];
    int n = snprintf(expr, sizeof(expr),
                     "hl.dispatch(hl.dsp.workspace.change_id({ workspace = tostring(%d), id = %d }))",
                     ws, new_id);
    if (n <= 0 || (size_t)n >= sizeof(expr)) return -1;

    for (int attempt = 0; attempt < 5; ++attempt) {
        (void)tr_hypr_run_eval(expr, NULL, NULL);
        tr_hypr_ws_t list[128];
        int wn = tr_hypr_list_workspaces(list, 128);
        for (int i = 0; i < wn; ++i) {
            if (list[i].id == new_id) return 0;
        }
        struct timespec ts = { 0, 60 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return -1;
}

/* Physical-input guard client, one per process. The struct has no constructor
   and tr_input_guard_grab defensively closes g->fd when it is >= 0, so it must
   start at -1: an uninitialised (0) fd would make the first grab close stdin. */
static tr_input_guard_t g_guard = { .fd = -1 };

/* Resolve the guard socket path, honouring the TAILREMOTE_GUARD_SOCKET
   override so tests and non-standard deployments can point elsewhere. */
static const char *ops_guard_socket_path(void) {
    const char *env = getenv("TAILREMOTE_GUARD_SOCKET");
    if (env && env[0]) return env;
    return "/run/tailremote/guard.sock";
}

/* Grab the machine's physical keyboard/pointer so a person at the console
   cannot type or click into the hidden desktop. Returns 0 (grabbed), 1 (only
   partially grabbed / degraded) or -1 (guard unavailable). Warn-and-continue:
   the controller turns a non-zero return into a warning and never fails
   activation, so the caller surfaces the degradation instead of refusing. */
static int ops_block_input(void) {
    return tr_input_guard_grab(&g_guard, ops_guard_socket_path());
}

/* Release the physical-input grab. Idempotent and safe when nothing is held
   (the client tolerates a release on a never-grabbed connection). */
static void ops_unblock_input(void) {
    tr_input_guard_release(&g_guard);
}

/* Cover every non-headless physical output. The controller still passes the
   target monitor, but the cover is global: a bystander at any physical output
   must see the message, not the live desktop. Best-effort (the caller ignores
   the return and never fails activation). */
static int ops_draw_surface(const char *monitor) {
    (void)monitor;
    return tr_privacy_surface_draw_all();
}

static void ops_clear_surface(void) {
    tr_privacy_surface_clear_all();
}

/* Apply or clear the per-headless workspace orientation rule through hyprctl
   eval. Best-effort: the controller logs a non-zero return but never fails
   activation, deactivate, or recovery on it. */
static int ops_set_headless_orientation(const char *headless, bool vertical) {
    char expr[512];
    if (tr_hypr_workspace_orientation_lua(expr, sizeof(expr), headless, vertical) != 0) {
        return -1;
    }
    return tr_hypr_run_eval(expr, NULL, NULL);
}

const tr_privacy_ops_t tr_privacy_hypr_ops = {
    tr_hypr_list_monitors,
    tr_hypr_list_workspaces,
    ops_ensure_headless,
    tr_capture_remove_headless,
    tr_hypr_move_workspace,
    ops_draw_surface,
    ops_clear_surface,
    ops_active_workspace_id,
    ops_focus_workspace,
    ops_change_workspace_id,
    /* Physical-input guard: the real client holds a persistent connection to
       the root tailremote-guard service while privacy is active. */
    ops_block_input,
    ops_unblock_input,
    /* Per-headless workspace layout orientation for portrait monitors. */
    ops_set_headless_orientation,
};
