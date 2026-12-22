/* Production tr_privacy_ops_t binding the pure controller to the real Hyprland
   command helpers (tr_hypr) and the capture layer's headless-output calls. Kept
   in its own translation unit so tr_privacy.c stays free of tr_hypr/tr_capture
   and can link into test_privacy. See tr_privacy.h. */
#include "tr_privacy.h"

#include "panel/tr_privacy_surface.h"
#include "tr_capture.h"

/* Adapt tr_capture_ensure_headless (which reports whether it created the output
   via an out-param) to the controller's simpler 6-arg signature. */
static int ops_ensure_headless(int w, int h, int fps, float scale, char *out_name, size_t out_cap) {
    bool created = false;
    return tr_capture_ensure_headless(w, h, fps, scale, out_name, out_cap, &created);
}

const tr_privacy_ops_t tr_privacy_hypr_ops = {
    tr_hypr_list_monitors,
    tr_hypr_list_workspaces,
    ops_ensure_headless,
    tr_capture_remove_headless,
    tr_hypr_move_workspace,
    tr_privacy_surface_draw,
    tr_privacy_surface_clear,
};
