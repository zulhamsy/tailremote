/* Production tr_privacy_ops_t binding the pure controller to the real Hyprland
   command helpers (tr_hypr) and the capture layer's headless-output calls. Kept
   in its own translation unit so tr_privacy.c stays free of tr_hypr/tr_capture
   and can link into test_privacy. See tr_privacy.h. */
#include "tr_privacy.h"

#include "panel/tr_privacy_surface.h"
#include "tr_capture.h"

#include <stdio.h>

/* Forward the controller's desired output name (distinct from the host's own
   capture headless) and its created flag to the capture layer. */
static int ops_ensure_headless(const char *name, int w, int h, int fps, float scale,
                               char *out_name, size_t out_cap, bool *out_created) {
    return tr_capture_ensure_headless(name, w, h, fps, scale, out_name, out_cap, out_created);
}

/* Move compositor focus onto the headless output so the client's Super+N targets
   the swapped-in workspaces (Omarchy keys Super+N on the focused monitor). */
static int ops_focus_monitor(const char *mon) {
    if (!mon || !mon[0]) return -1;
    char expr[192];
    int n = snprintf(expr, sizeof(expr), "hl.dispatch(hl.dsp.focus({ monitor = \"%s\" }))", mon);
    if (n <= 0 || (size_t)n >= sizeof(expr)) return -1;
    return tr_hypr_run_eval(expr, NULL, NULL);
}

/* Renumber a workspace, adopting it into another monitor's block (Omarchy
   per-monitor workspaces). */
static int ops_change_workspace_id(int ws, int new_id) {
    char expr[192];
    int n = snprintf(expr, sizeof(expr),
                     "hl.dispatch(hl.dsp.workspace.change_id({ workspace = tostring(%d), id = %d }))",
                     ws, new_id);
    if (n <= 0 || (size_t)n >= sizeof(expr)) return -1;
    return tr_hypr_run_eval(expr, NULL, NULL);
}

const tr_privacy_ops_t tr_privacy_hypr_ops = {
    tr_hypr_list_monitors,
    tr_hypr_list_workspaces,
    ops_ensure_headless,
    tr_capture_remove_headless,
    tr_hypr_move_workspace,
    tr_privacy_surface_draw,
    tr_privacy_surface_clear,
    ops_focus_monitor,
    ops_change_workspace_id,
};
