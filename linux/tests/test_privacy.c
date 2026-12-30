/* Contract tests for the tr_privacy controller, driven by in-file fake ops. */
#include "host/tr_privacy.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- fake compositor state ------------------------------------------------ */

static tr_hypr_mon_t g_mons[4];
static int g_mon_n;

static tr_hypr_ws_t g_ws[130];
static int g_ws_n;

/* every move_workspace call, in order: ws id + destination monitor */
static int g_moved[256];
static char g_moved_to[256][64];
static int g_moved_n;

static int g_headless_w, g_headless_h, g_headless_fps;
static float g_headless_scale;
static int g_ensure_rc;
static bool g_ensure_created;
static int g_created;
static int g_removed;
static char g_removed_name[64];

/* per-name headless bookkeeping so N headlesses are distinguishable */
typedef struct { char name[64]; int w, h, fps; float scale; bool created; } g_head_t;
static g_head_t g_heads[16];
static int g_heads_n;

static g_head_t *find_head(const char *name) {
    for (int i = 0; i < g_heads_n; ++i)
        if (strcmp(g_heads[i].name, name) == 0) return &g_heads[i];
    return NULL;
}

static int g_move_fail_ws = -1; /* make moving this workspace fail */
static int g_move_rc_all;       /* non-zero makes every move fail */

/* when non-zero, ensure_headless seeds an empty placeholder workspace with this
   id on the newly created headless (as Omarchy does in production), so a
   workspaces list taken before creation would miss it. */
static int g_ensure_seeds_placeholder;

/* privacy-surface ops: how often draw/clear ran and the last monitor drawn */
static int g_draw_n;
static int g_clear_n;
static char g_draw_mon[64];

/* physical-input guard: how often block/unblock ran and the last block return */
static int g_block_n;
static int g_unblock_n;
static int g_block_rc;

/* orientation-rule calls, in order: headless name + direction, and return code */
static int g_orient_n;
static char g_orient_name[16][64];
static bool g_orient_vertical[16];
static int g_orient_rc;

/* Omarchy per-monitor blocks: the reported active workspace, focus calls,
   renumber calls {from,to}, and an ordered event log (m/f/c) that pins the
   focus-before-renumber order which avoids the headless placeholder collision. */
static int g_active_ws;
static int g_focus_n;
static int g_focus_ws;
static int g_renamed[256][2];
static int g_renamed_n;
static int g_rename_fail_from = -1;
static char g_ev[128][24];
static int g_ev_n;
static int g_placeholders[8]; /* empty placeholder ws ids on the privacy headlesses */
static int g_placeholder_n;

static void ev(const char *s) {
    if (g_ev_n < (int)(sizeof(g_ev) / sizeof(g_ev[0]))) snprintf(g_ev[g_ev_n++], sizeof(g_ev[0]), "%s", s);
}

static bool is_placeholder(int id) {
    for (int i = 0; i < g_placeholder_n; ++i)
        if (g_placeholders[i] == id) return true;
    return false;
}

static int fake_list_monitors(tr_hypr_mon_t *out, int cap) {
    int n = g_mon_n < cap ? g_mon_n : cap;
    for (int i = 0; i < n; ++i) out[i] = g_mons[i];
    return n;
}

static int fake_list_workspaces(tr_hypr_ws_t *out, int cap) {
    int n = g_ws_n < cap ? g_ws_n : cap;
    for (int i = 0; i < n; ++i) out[i] = g_ws[i];
    return n;
}

static int fake_ensure_headless(const char *name, int w, int h, int fps, float scale,
                                char *out_name, size_t cap, bool *out_created) {
    if (g_ensure_rc != 0) {
        if (out_created) *out_created = false;
        return g_ensure_rc;
    }
    g_headless_w = w;
    g_headless_h = h;
    g_headless_fps = fps;
    g_headless_scale = scale;
    const char *n = (name && name[0]) ? name : TR_PRIVACY_HEADLESS_NAME;
    snprintf(out_name, cap, "%s", n);
    if (out_created) *out_created = g_ensure_created;
    g_created++;

    g_head_t *gh = find_head(n);
    if (!gh) {
        gh = &g_heads[g_heads_n++];
        memset(gh, 0, sizeof(*gh));
        snprintf(gh->name, sizeof(gh->name), "%s", n);
    }
    gh->w = w;
    gh->h = h;
    gh->fps = fps;
    gh->scale = scale;
    gh->created = g_ensure_created;

    if (g_ensure_seeds_placeholder != 0) {
        tr_hypr_ws_t *pw = &g_ws[g_ws_n++];
        memset(pw, 0, sizeof(*pw));
        pw->id = g_ensure_seeds_placeholder;
        snprintf(pw->monitor, sizeof(pw->monitor), "%s", n);
    }
    return 0;
}

static int fake_remove_headless(const char *name) {
    snprintf(g_removed_name, sizeof(g_removed_name), "%s", name ? name : "");
    g_removed++;
    return 0;
}

static int fake_move_workspace(int ws, const char *mon) {
    if (g_move_rc_all != 0) return g_move_rc_all;
    if (ws == g_move_fail_ws) return -1;
    g_moved[g_moved_n] = ws;
    snprintf(g_moved_to[g_moved_n], sizeof(g_moved_to[0]), "%s", mon);
    g_moved_n++;
    { char b[24]; snprintf(b, sizeof b, "m%d", ws); ev(b); }
    /* reflect the move so list_workspaces reports the new home */
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == ws) snprintf(g_ws[i].monitor, sizeof(g_ws[i].monitor), "%s", mon);
    }
    return 0;
}

static int fake_draw_surface(const char *monitor) {
    g_draw_n++;
    snprintf(g_draw_mon, sizeof(g_draw_mon), "%s", monitor ? monitor : "");
    return 0;
}

static void fake_clear_surface(void) {
    g_clear_n++;
}

static int fake_set_headless_orientation(const char *headless, bool vertical) {
    if (g_orient_n < 16) {
        snprintf(g_orient_name[g_orient_n], sizeof(g_orient_name[0]), "%s",
                 headless ? headless : "");
        g_orient_vertical[g_orient_n] = vertical;
        g_orient_n++;
    }
    return g_orient_rc;
}

static int fake_block_input(void) {
    g_block_n++;
    ev("b");
    return g_block_rc;
}

static void fake_unblock_input(void) {
    g_unblock_n++;
    ev("u");
}

static int fake_active_workspace_id(const char *monitor, int *out_id) {
    if (out_id) *out_id = g_active_ws;
    if (!monitor) return 0;
    int n = g_mon_n < (int)(sizeof(g_mons) / sizeof(g_mons[0]))
                ? g_mon_n
                : (int)(sizeof(g_mons) / sizeof(g_mons[0]));
    for (int i = 0; i < n; ++i) {
        if (strcmp(g_mons[i].name, monitor) == 0 && g_mons[i].active_ws != 0) {
            if (out_id) *out_id = g_mons[i].active_ws;
            break;
        }
    }
    return 0;
}

static int fake_focus_workspace(int ws) {
    g_focus_n++;
    g_focus_ws = ws;
    { char b[24]; snprintf(b, sizeof b, "f%d", ws); ev(b); }
    /* Focusing a workspace on a headless releases every empty placeholder on that
       same headless, as Hyprland removes an empty workspace once it is no longer
       visible. */
    char mon[64] = "";
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == ws) {
            snprintf(mon, sizeof(mon), "%s", g_ws[i].monitor);
            break;
        }
    }
    if (mon[0]) {
        for (int i = 0; i < g_ws_n; ++i) {
            if (strcmp(g_ws[i].monitor, mon) == 0 && is_placeholder(g_ws[i].id)) {
                g_ws[i] = g_ws[g_ws_n - 1];
                g_ws_n--;
                i--;
            }
        }
    }
    return 0;
}

static int fake_change_workspace_id(int ws, int new_id) {
    if (ws == g_rename_fail_from) return -1;
    /* Hyprland refuses an id already in use: "ID is taken". */
    if (new_id != ws) {
        for (int i = 0; i < g_ws_n; ++i) {
            if (g_ws[i].id == new_id) return -1;
        }
    }
    if (g_renamed_n < (int)(sizeof(g_renamed) / sizeof(g_renamed[0]))) {
        g_renamed[g_renamed_n][0] = ws;
        g_renamed[g_renamed_n][1] = new_id;
        g_renamed_n++;
    }
    { char b[24]; snprintf(b, sizeof b, "c%d_%d", ws, new_id); ev(b); }
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == ws) g_ws[i].id = new_id;
    }
    return 0;
}

static const tr_privacy_ops_t fake_ops = {
    fake_list_monitors,
    fake_list_workspaces,
    fake_ensure_headless,
    fake_remove_headless,
    fake_move_workspace,
    fake_draw_surface,
    fake_clear_surface,
    fake_active_workspace_id,
    fake_focus_workspace,
    fake_change_workspace_id,
    fake_block_input,
    fake_unblock_input,
    fake_set_headless_orientation,
};

/* ---- helpers -------------------------------------------------------------- */

static void reset(void) {
    memset(g_mons, 0, sizeof(g_mons));
    g_mon_n = 0;
    memset(g_ws, 0, sizeof(g_ws));
    g_ws_n = 0;
    g_moved_n = 0;
    g_headless_w = g_headless_h = g_headless_fps = 0;
    g_headless_scale = 0;
    g_ensure_rc = 0;
    g_ensure_created = true;
    g_created = 0;
    g_removed = 0;
    g_removed_name[0] = '\0';
    memset(g_heads, 0, sizeof(g_heads));
    g_heads_n = 0;
    g_move_fail_ws = -1;
    g_move_rc_all = 0;
    g_ensure_seeds_placeholder = 0;
    g_draw_n = 0;
    g_clear_n = 0;
    g_draw_mon[0] = '\0';
    g_block_n = 0;
    g_unblock_n = 0;
    g_block_rc = 0;
    g_orient_n = 0;
    memset(g_orient_name, 0, sizeof(g_orient_name));
    memset(g_orient_vertical, 0, sizeof(g_orient_vertical));
    g_orient_rc = 0;
    g_active_ws = 0;
    g_focus_n = 0;
    g_focus_ws = 0;
    g_renamed_n = 0;
    g_rename_fail_from = -1;
    g_ev_n = 0;
    g_placeholder_n = 0;
}

static void add_mon(const char *name, bool headless, int w, int h, const char *mode, int sn,
                    int sd) {
    tr_hypr_mon_t *m = &g_mons[g_mon_n++];
    memset(m, 0, sizeof(*m));
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->headless = headless;
    m->width = w;
    m->height = h;
    snprintf(m->mode, sizeof(m->mode), "%s", mode);
    m->scale_num = sn;
    m->scale_den = sd;
}

static void add_ws(int id, const char *monitor) {
    tr_hypr_ws_t *w = &g_ws[g_ws_n++];
    memset(w, 0, sizeof(*w));
    w->id = id;
    snprintf(w->monitor, sizeof(w->monitor), "%s", monitor);
}

/* ---- tests ---------------------------------------------------------------- */

/* activate: headless created at the source mode + scale under the privacy name,
   workspaces on every physical monitor moved and recorded; deactivate moves them
   back and removes the headless. */
static void test_activate_deactivate(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@144", 5, 4);
    add_ws(2, "eDP-1");
    add_ws(3, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(warn[0] == '\0');
    assert(tr_privacy_is_active(&p));
    assert(p.monitors_n == 1);
    assert(strcmp(p.monitors[0].headless, TR_PRIVACY_HEADLESS_NAME) == 0);

    /* created at the source monitor's mode + scale, under the distinct name */
    assert(g_created == 1);
    assert(g_headless_w == 1920 && g_headless_h == 1080);
    assert(g_headless_fps == 144);
    assert(g_headless_scale > 1.24f && g_headless_scale < 1.26f);

    /* both workspaces moved (no live desktop left) */
    assert(g_moved_n == 2);
    assert(g_moved[0] == 2 && strcmp(g_moved_to[0], TR_PRIVACY_HEADLESS_NAME) == 0);
    assert(g_moved[1] == 3 && strcmp(g_moved_to[1], TR_PRIVACY_HEADLESS_NAME) == 0);

    assert(tr_privacy_deactivate(&p) == 0);
    assert(!tr_privacy_is_active(&p));
    assert(g_removed == 1);
    /* moved back to their original monitor */
    assert(g_moved_n == 4);
    assert(g_moved[2] == 2 && strcmp(g_moved_to[2], "eDP-1") == 0);
    assert(g_moved[3] == 3 && strcmp(g_moved_to[3], "eDP-1") == 0);
}

/* workspaces already on another (host-owned) headless output are left alone. */
static void test_other_headless_untouched(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    add_ws(9, "TAILREMOTE"); /* host capture headless: must not move */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_moved_n == 1 && g_moved[0] == 2);
    assert(strcmp(g_ws[1].monitor, "TAILREMOTE") == 0); /* untouched */
    tr_privacy_deactivate(&p);
}

/* activating twice is idempotent: no second headless, no re-move. */
static void test_activate_idempotent(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_created == 1 && g_moved_n == 1);

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_activate(&p, "eDP-1", warn, sizeof warn) == 0);
    assert(g_created == 1 && g_moved_n == 1); /* unchanged */

    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 1);
}

/* a workspace that appears on the headless during the session is moved back. */
static void test_new_workspace_returns(void) {
    reset();
    add_mon("eDP-1", false, 2560, 1440, "2560x1440@120", 1, 1);
    add_ws(1, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_moved_n == 1);

    /* work created during the session lands on the headless output */
    add_ws(7, TR_PRIVACY_HEADLESS_NAME);

    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 1);
    /* both the recorded ws (1) and the new one (7) moved back */
    assert(g_moved_n == 3);
    assert(g_moved[1] == 1 && strcmp(g_moved_to[1], "eDP-1") == 0);
    assert(g_moved[2] == 7 && strcmp(g_moved_to[2], "eDP-1") == 0);
}

/* ensure_headless fails: non-zero, nothing moved/created, inactive, warned. */
static void test_rollback_ensure_failure(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    g_ensure_rc = -1;
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(warn[0] != '\0');
    assert(g_moved_n == 0);
    assert(g_created == 0);
    assert(g_removed == 0);
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0); /* untouched */
}

/* a move fails midway: already-moved workspaces are undone, headless removed. */
static void test_rollback_move_failure(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    add_ws(3, "eDP-1");
    g_move_fail_ws = 3;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(warn[0] != '\0');
    assert(g_removed == 1); /* headless rolled back */
    /* ws 2 moved to headless, then moved back; ws 3 never moved */
    assert(g_moved_n == 2);
    assert(g_moved[0] == 2 && strcmp(g_moved_to[0], TR_PRIVACY_HEADLESS_NAME) == 0);
    assert(g_moved[1] == 2 && strcmp(g_moved_to[1], "eDP-1") == 0);
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0);
    assert(strcmp(g_ws[1].monitor, "eDP-1") == 0);
}

/* more workspaces than TR_PRIVACY_MAX_MOVED: planning detects the overflow
   before mutating any workspace, rolls back the headless output, and leaves
   everything on the physical monitor. */
static void test_move_record_overflow_rollback(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    for (int i = 0; i < TR_PRIVACY_MAX_MOVED + 1; ++i) add_ws(i + 1, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(warn[0] != '\0');
    assert(g_removed == 1); /* headless rolled back */
    assert(g_moved_n == 0); /* complete plan failed before mutating anything */
    for (int i = 0; i < g_ws_n; ++i) assert(strcmp(g_ws[i].monitor, "eDP-1") == 0);
    assert(p.moved_n == 0);
}

/* deactivating twice is safe: the second call is a no-op. */
static void test_double_deactivate(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 1);

    assert(tr_privacy_deactivate(&p) == 0); /* no-op */
    assert(g_removed == 1);
    assert(g_clear_n == 1);
}

/* the headless output is only removed when these ops actually created it. */
static void test_ensure_not_created_keeps_output(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    g_ensure_created = false; /* an existing output another subsystem owns */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_removed == 0);
    assert(tr_privacy_deactivate(&p) == 0);
    /* the workspace comes back, but the output we do not own is left alone */
    assert(g_removed == 0);
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0);
}

/* a workspace that cannot be moved off the headless output must not be lost:
   deactivate reports failure and keeps the output. */
static void test_deactivate_keeps_output_on_move_failure(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_orient_n == 1);
    g_move_fail_ws = 2; /* the restore move now fails */
    assert(tr_privacy_deactivate(&p) != 0);
    assert(g_removed == 0);                              /* output kept */
    assert(strcmp(g_ws[0].monitor, TR_PRIVACY_HEADLESS_NAME) == 0); /* work preserved */
    assert(g_orient_n == 1); /* rule left in place for the surviving headless */
}

/* unknown target and no physical monitor are both clean failures. */
static void test_bad_targets(void) {
    reset();
    add_mon("TAILREMOTE", true, 1920, 1080, "1920x1080@60", 1, 1);

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate(&p, "nope", warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p) && warn[0] != '\0');

    warn[0] = '\0';
    /* only a headless monitor present: no physical target */
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p) && warn[0] != '\0');
    assert(g_created == 0);
}

static void test_effective_display(void) {
    reset();
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(strcmp(tr_privacy_effective_display(&p, "eDP-1"), "eDP-1") == 0);

    p.active = true;
    p.monitors_n = 2;
    p.primary_index = 1;
    snprintf(p.monitors[0].physical, sizeof p.monitors[0].physical, "eDP-1");
    snprintf(p.monitors[0].headless, sizeof p.monitors[0].headless, "TAILREMOTE-PRIV-1");
    snprintf(p.monitors[1].physical, sizeof p.monitors[1].physical, "DP-2");
    snprintf(p.monitors[1].headless, sizeof p.monitors[1].headless, "TAILREMOTE-PRIV-2");

    assert(strcmp(tr_privacy_effective_display(&p, "eDP-1"), "TAILREMOTE-PRIV-1") == 0);
    assert(strcmp(tr_privacy_effective_display(&p, "DP-2"), "TAILREMOTE-PRIV-2") == 0);
    assert(strcmp(tr_privacy_effective_display(&p, "TAILREMOTE-PRIV-2"), "TAILREMOTE-PRIV-2") == 0);
    assert(strcmp(tr_privacy_effective_display(&p, "nope"), "TAILREMOTE-PRIV-2") == 0); /* primary */
    assert(strcmp(tr_privacy_effective_display(&p, NULL), "TAILREMOTE-PRIV-2") == 0);
    assert(strcmp(tr_privacy_effective_display(NULL, "eDP-1"), "eDP-1") == 0);
}

/* recover with no in-memory history (host restart): discover the headless
   output from the monitor list and sweep its workspace back to the first
   non-headless monitor. */
static void test_recover_no_history(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(42, TR_PRIVACY_HEADLESS_NAME); /* stranded on the headless output */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(p.moved_n == 0);
    assert(!tr_privacy_is_active(&p));

    assert(tr_privacy_recover(&p, NULL) == 0);

    assert(!tr_privacy_is_active(&p));
    assert(g_removed == 1); /* headless discovered + removed */
    assert(g_moved_n == 1 && g_moved[0] == 42);
    assert(strcmp(g_moved_to[0], "eDP-1") == 0); /* first non-headless */
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0);
}

/* recover with nothing stranded is a successful no-op that clears the cover. */
static void test_recover_early_return_clear(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(g_clear_n == 0);

    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_removed == 0);
    assert(g_moved_n == 0);
    assert(g_clear_n == 1); /* cover cleared even with no headless found */
}

/* a failed sweep during recovery reports failure so the marker is kept. */
static void test_recover_failure_keeps_output(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(42, TR_PRIVACY_HEADLESS_NAME);
    g_move_fail_ws = 42;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);

    assert(tr_privacy_recover(&p, NULL) != 0);
    assert(g_removed == 0); /* output left in place for a later retry */
}

/* recover must never remove the caller's own headless output (exclude). */
static void test_recover_excludes_host_headless(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("HOSTHEADLESS", true, 1920, 1080, "1920x1080@60", 1, 1); /* host vdisp */
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(5, TR_PRIVACY_HEADLESS_NAME);
    add_ws(6, "HOSTHEADLESS"); /* unrelated work on the host headless */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);

    assert(tr_privacy_recover(&p, "HOSTHEADLESS") == 0);

    /* the privacy headless was chosen and removed, not the host's own */
    assert(g_removed == 1);
    assert(strcmp(g_removed_name, TR_PRIVACY_HEADLESS_NAME) == 0);
    assert(g_moved_n == 1 && g_moved[0] == 5);
    assert(strcmp(g_moved_to[0], "eDP-1") == 0);
    assert(strcmp(g_ws[1].monitor, "HOSTHEADLESS") == 0); /* untouched */

    /* the privacy-named output is always preferred for recovery */
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("HOSTHEADLESS", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_removed == 1);
    assert(strcmp(g_removed_name, TR_PRIVACY_HEADLESS_NAME) == 0);
}

/* the privacy surface is drawn on a successful activate and cleared on
   deactivate / recover. draw is skipped on an idempotent re-activate. */
static void test_surface_draw_clear(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    /* nothing on screen before activation */
    assert(g_draw_n == 0 && g_clear_n == 0);

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    /* drawn exactly once, on the hidden physical output */
    assert(g_draw_n == 1);
    assert(strcmp(g_draw_mon, "eDP-1") == 0);
    assert(g_clear_n == 0);

    /* idempotent re-activate does not redraw */
    assert(tr_privacy_activate(&p, "eDP-1", warn, sizeof warn) == 0);
    assert(g_draw_n == 1);

    /* deactivate clears exactly once */
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_clear_n == 1);
    assert(g_draw_n == 1);

    /* a fresh activate after deactivate draws again */
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(g_draw_n == 2 && g_clear_n == 1);

    /* host-restart recovery clears the surface too */
    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_clear_n == 2);
}

/* a failed activate never draws and never clears. */
static void test_surface_not_drawn_on_failure(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    g_ensure_rc = -1;
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(g_draw_n == 0 && g_clear_n == 0);
}

/* marker round-trip on a real directory, plus failure on an unusable path. */
static void test_marker(void) {
    char tmpl[] = "/tmp/tr_privacy_markerXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);

    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    assert(!tr_privacy_marker_present(path));

    assert(tr_privacy_marker_set(path, true) == 0);
    assert(tr_privacy_marker_present(path));

    assert(tr_privacy_marker_set(path, false) == 0);
    assert(!tr_privacy_marker_present(path));

    /* the parent directory does not exist: creation must fail */
    const char *bad = "/nonexistent-tailremote-dir/x/privacy-active";
    assert(tr_privacy_marker_set(bad, true) != 0);
    assert(!tr_privacy_marker_present(bad));

    rmdir(dir);
}

/* Omarchy per-monitor workspaces: the headless owns a block of ten ids. The
   user's active workspace is moved first (keeping its id), focused (which
   releases the headless's empty placeholder), and only then adopted into the
   headless block — so the client resumes the user's work and its Super+N reaches
   it. On release every id is restored. */
static void test_renumber_into_headless_block(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(1, "eDP-1"); /* the user's active workspace */
    add_ws(2, "eDP-1");
    add_ws(711, TR_PRIVACY_HEADLESS_NAME); /* Omarchy's empty placeholder, block 71 */
    g_placeholders[g_placeholder_n++] = 711;
    g_active_ws = 1;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);

    /* the headless block is learned from its own (placeholder) workspace */
    assert(p.monitors[0].headless_block == 71);

    /* order matters: move keeping ids, focus the user's workspace (releasing the
       placeholder), then adopt 1->711 and 2->712, then grab the input last */
    const char *want[] = { "m1", "m2", "f1", "c1_711", "c2_712", "b" };
    assert(g_ev_n == 6);
    for (int i = 0; i < 6; ++i) assert(strcmp(g_ev[i], want[i]) == 0);
    assert(g_focus_n == 1 && g_focus_ws == 1);
    assert(g_renamed_n == 2);
    assert(g_renamed[0][0] == 1 && g_renamed[0][1] == 711);
    assert(g_renamed[1][0] == 2 && g_renamed[1][1] == 712);

    /* release: moved back and renumbered to the original ids */
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 1);
    int seen1 = 0, seen2 = 0;
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == 1 && strcmp(g_ws[i].monitor, "eDP-1") == 0) seen1 = 1;
        if (g_ws[i].id == 2 && strcmp(g_ws[i].monitor, "eDP-1") == 0) seen2 = 1;
    }
    assert(seen1 && seen2);
}

/* Without a workspace on the headless yet, its block is unknown: ids are kept
   (no adoption), but the user's workspace is still focused so the client
   resumes it. */
static void test_no_block_keeps_ids(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    g_active_ws = 2;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);

    assert(p.monitors[0].headless_block == 0);
    assert(g_renamed_n == 0);
    assert(g_focus_n == 1 && g_focus_ws == 2); /* resumed */
    assert(g_moved_n == 1 && g_moved[0] == 2); /* id unchanged */
    tr_privacy_deactivate(&p);
}

/* the physical-input guard is grabbed exactly once at the end of a successful
   activation (after the workspace moves), released on deactivate, and neither an
   idempotent re-activate nor a second deactivate calls it again. */
static void test_block_activate_deactivate(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(g_block_n == 0 && g_unblock_n == 0);
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_is_active(&p));
    assert(g_block_n == 1);   /* grabbed exactly once */
    assert(g_unblock_n == 0);

    /* ordered after the workspace move: m2 then b */
    assert(g_ev_n == 2);
    assert(strcmp(g_ev[0], "m2") == 0);
    assert(strcmp(g_ev[1], "b") == 0);

    /* idempotent re-activate must not grab again */
    assert(tr_privacy_activate(&p, "eDP-1", warn, sizeof warn) == 0);
    assert(g_block_n == 1);

    /* deactivate releases exactly once */
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_unblock_n == 1);
    assert(!tr_privacy_is_active(&p));

    /* second deactivate is a no-op */
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_unblock_n == 1);
}

/* a failed activation must never leave the input grabbed. */
static void test_block_not_called_on_rollback(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    add_ws(3, "eDP-1");
    g_move_fail_ws = 3; /* the second move fails, triggering rollback */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(g_block_n == 0);
}

/* recover releases any grab a crashed run may have left, both when a stranded
   output is found and on the nothing-stranded early return. */
static void test_block_recover_unblocks(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon(TR_PRIVACY_HEADLESS_NAME, true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(42, TR_PRIVACY_HEADLESS_NAME);

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);

    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_unblock_n == 1);

    /* nothing stranded: recovery still releases the input on its way out */
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_unblock_n == 1);
}

/* block_input returning -1 (unavailable) or 1 (degraded) is warn-and-continue:
   activation still succeeds and stays active. */
static void test_block_unavailable_continues(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};

    g_block_rc = -1; /* guard unavailable */
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_is_active(&p));
    assert(g_block_n == 1);
    assert(warn[0] != '\0'); /* warned, but did not fail */
    assert(tr_privacy_deactivate(&p) == 0);

    /* degraded (partial grab) is likewise not a failure */
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    tr_privacy_init(&p, &fake_ops);
    g_block_rc = 1;
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_is_active(&p));
    assert(g_block_n == 1);
    assert(tr_privacy_deactivate(&p) == 0);
}

/* two physical monitors: each gets its own headless at its own mode/scale,
   each monitor's workspaces move only to its own headless, focused wins primary */
static void test_per_monitor_activation(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@144", 5, 4);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    g_mons[1].focused = true;
    add_ws(2, "eDP-1");
    add_ws(3, "DP-2");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);

    assert(p.monitors_n == 2);
    assert(p.primary_index == 1);
    assert(strcmp(p.monitors[0].physical, "eDP-1") == 0);
    assert(strcmp(p.monitors[0].headless, "TAILREMOTE-PRIV-1") == 0);
    assert(strcmp(p.monitors[1].headless, "TAILREMOTE-PRIV-2") == 0);
    assert(find_head("TAILREMOTE-PRIV-1")->w == 1920 && find_head("TAILREMOTE-PRIV-1")->fps == 144);
    assert(find_head("TAILREMOTE-PRIV-2")->w == 2560 && find_head("TAILREMOTE-PRIV-2")->fps == 60);
    assert(strcmp(g_moved_to[0], "TAILREMOTE-PRIV-1") == 0);
    assert(strcmp(g_moved_to[1], "TAILREMOTE-PRIV-2") == 0);
}

/* a physical monitor with no workspaces still gets a selectable headless */
static void test_per_monitor_zero_workspaces(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(2, "eDP-1");
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors_n == 2);
    assert(find_head("TAILREMOTE-PRIV-2") != NULL); /* created even with 0 ws */
    assert(g_moved_n == 1);
}

/* the headless block must be learned from workspaces listed *after* the headless
   output exists: the fake seeds the placeholder during ensure, so a list taken
   before creation would miss it and report block 0 (skipping Super+N renumber). */
static void test_block_learned_after_creation(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(2, "eDP-1");
    g_ensure_seeds_placeholder = 711; /* appears on the headless only after ensure */
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors[0].headless_block == 71);
    assert(tr_privacy_deactivate(&p) == 0);
}

/* each monitor adopts into its own headless block and restores its own ids */
static void test_per_monitor_blocks_and_restore(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1"); add_ws(2, "eDP-1");
    add_ws(11, "DP-2"); add_ws(12, "DP-2");
    add_ws(711, "TAILREMOTE-PRIV-1"); g_placeholders[g_placeholder_n++] = 711;
    add_ws(721, "TAILREMOTE-PRIV-2"); g_placeholders[g_placeholder_n++] = 721;
    g_mons[0].active_ws = 1; g_mons[1].active_ws = 11;

    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors[0].headless_block == 71);
    assert(p.monitors[1].headless_block == 72);

    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 2);
    /* original ids restored on the original monitors */
    bool e1=false,e2=false,d11=false,d12=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==1 && !strcmp(g_ws[i].monitor,"eDP-1")) e1=true;
        if (g_ws[i].id==2 && !strcmp(g_ws[i].monitor,"eDP-1")) e2=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
        if (g_ws[i].id==12 && !strcmp(g_ws[i].monitor,"DP-2")) d12=true;
    }
    assert(e1 && e2 && d11 && d12);
}

/* colliding blocks: the second headless skips renumber, ids kept */
static void test_block_collision_keeps_ids(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1"); add_ws(2, "DP-2");
    add_ws(711, "TAILREMOTE-PRIV-1"); g_placeholders[g_placeholder_n++] = 711;
    add_ws(712, "TAILREMOTE-PRIV-2"); g_placeholders[g_placeholder_n++] = 712; /* same block 71 */
    /* focus the active workspaces so each headless's placeholder is released and
       the renumber would otherwise *succeed* for both monitors -- the collision
       must be the thing that stops the second, not "id taken". */
    g_mons[0].active_ws = 1; g_mons[1].active_ws = 2;

    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors[0].headless_block == 71);
    assert(p.monitors[1].headless_block == 71); /* collision tolerated */

    /* monitor 0 adopted into block 71 ... */
    bool got711 = false;
    for (int i = 0; i < g_ws_n; ++i)
        if (g_ws[i].id == 711 && !strcmp(g_ws[i].monitor, "TAILREMOTE-PRIV-1")) got711 = true;
    assert(got711);

    /* ... while monitor 1's workspace kept its original id (renumber skipped). */
    bool got2 = false;
    for (int i = 0; i < g_ws_n; ++i)
        if (g_ws[i].id == 2 && !strcmp(g_ws[i].monitor, "TAILREMOTE-PRIV-2")) got2 = true;
    assert(got2);
    bool got712 = false;
    for (int i = 0; i < g_ws_n; ++i)
        if (g_ws[i].id == 712) got712 = true;
    assert(!got712); /* nothing was renumbered into 712 */

    /* no duplicate workspace id exists */
    for (int i = 0; i < g_ws_n; ++i)
        for (int j = i + 1; j < g_ws_n; ++j)
            assert(g_ws[i].id != g_ws[j].id);

    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_removed == 2);
    /* original ids restored on the original monitors */
    bool e1 = false, d2 = false;
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == 1 && !strcmp(g_ws[i].monitor, "eDP-1")) e1 = true;
        if (g_ws[i].id == 2 && !strcmp(g_ws[i].monitor, "DP-2")) d2 = true;
    }
    assert(e1 && d2);
}

/* two headlesses with no placeholder (block 0): neither renumbers, ids kept */
static void test_block_zero_two_headlesses_keeps_ids(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1"); add_ws(2, "DP-2");

    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors[0].headless_block == 0);
    assert(p.monitors[1].headless_block == 0);
    assert(g_renamed_n == 0); /* no adoption into an unknown block */
    bool a = false, b = false;
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == 1 && !strcmp(g_ws[i].monitor, "TAILREMOTE-PRIV-1")) a = true;
        if (g_ws[i].id == 2 && !strcmp(g_ws[i].monitor, "TAILREMOTE-PRIV-2")) b = true;
    }
    assert(a && b);
    assert(tr_privacy_deactivate(&p) == 0);
}

/* a move failure on the second monitor rolls back the first */
static void test_rollback_second_monitor_move(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(2, "eDP-1"); add_ws(3, "DP-2");
    g_move_fail_ws = 3;
    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(g_removed == 2); /* both created headlesses removed */
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0);
    assert(strcmp(g_ws[1].monitor, "DP-2") == 0);
}

/* new work created on headless 2 sweeps back to DP-2, not the first monitor */
static void test_new_workspace_on_second_headless(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(2, "eDP-1"); add_ws(3, "DP-2");
    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    add_ws(9, "TAILREMOTE-PRIV-2");
    assert(tr_privacy_deactivate(&p) == 0);
    bool ok = false;
    for (int i=0;i<g_ws_n;++i)
        if (g_ws[i].id==9 && !strcmp(g_ws[i].monitor,"DP-2")) ok = true;
    assert(ok);
}

/* marker map round-trip: save after activation, load into a fresh controller,
   and get the same primary, monitor state (mode/scale/block/active) and move
   records (including the renumbered ws id) back. */
static void test_marker_map_round_trip(void) {
    char tmpl[] = "/tmp/tr_privacy_mapXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@144", 5, 4); /* scale 1.25 */
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 2, 1);   /* scale 2.0 */
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@144", 5, 4);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 2, 1);
    add_ws(2, "eDP-1");
    add_ws(3, "DP-2");
    add_ws(711, "TAILREMOTE-PRIV-1");
    g_placeholders[g_placeholder_n++] = 711;
    add_ws(721, "TAILREMOTE-PRIV-2");
    g_placeholders[g_placeholder_n++] = 721;
    g_mons[0].active_ws = 2;
    g_mons[1].active_ws = 3;
    g_mons[1].focused = true;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_marker_save(path, &p) == 0);

    tr_privacy_t restored;
    tr_privacy_init(&restored, &fake_ops);
    assert(tr_privacy_marker_load(path, &restored) == 0);

    assert(restored.primary_index == 1);
    assert(restored.monitors_n == 2);

    assert(strcmp(restored.monitors[0].physical, "eDP-1") == 0);
    assert(strcmp(restored.monitors[0].headless, "TAILREMOTE-PRIV-1") == 0);
    assert(restored.monitors[0].width == 1920);
    assert(restored.monitors[0].height == 1080);
    assert(restored.monitors[0].fps == 144);
    assert(restored.monitors[0].scale > 1.24f && restored.monitors[0].scale < 1.26f);
    assert(restored.monitors[0].active_ws == 2);
    assert(restored.monitors[0].headless_block == 71);

    assert(strcmp(restored.monitors[1].physical, "DP-2") == 0);
    assert(strcmp(restored.monitors[1].headless, "TAILREMOTE-PRIV-2") == 0);
    assert(restored.monitors[1].scale > 1.99f && restored.monitors[1].scale < 2.01f);
    assert(restored.monitors[1].active_ws == 3);
    assert(restored.monitors[1].headless_block == 72);

    /* every move record field round-trips, including the renumbered id */
    assert(restored.moved_n == 2);
    assert(restored.moved[0].ws == 712 && restored.moved[0].orig_id == 2);
    assert(strcmp(restored.moved[0].from, "eDP-1") == 0);
    assert(strcmp(restored.moved[0].headless, "TAILREMOTE-PRIV-1") == 0);
    assert(restored.moved[1].ws == 723 && restored.moved[1].orig_id == 3);
    assert(strcmp(restored.moved[1].from, "DP-2") == 0);
    assert(strcmp(restored.moved[1].headless, "TAILREMOTE-PRIV-2") == 0);

    remove(path);
    rmdir(dir);
}

/* save → load → recover: workspaces return to their exact original monitors
   and ids after a crash, via the persisted map (not the empty-history
   fallback). Swapping ws/orig_id in `mov` serialization must fail this. */
static void test_recover_exact_restore_from_map(void) {
    char tmpl[] = "/tmp/tr_privacy_mapXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1");
    add_ws(2, "eDP-1");
    add_ws(11, "DP-2");
    add_ws(12, "DP-2");
    add_ws(711, "TAILREMOTE-PRIV-1");
    g_placeholders[g_placeholder_n++] = 711;
    add_ws(721, "TAILREMOTE-PRIV-2");
    g_placeholders[g_placeholder_n++] = 721;
    g_mons[0].active_ws = 1;
    g_mons[1].active_ws = 11;
    g_mons[1].focused = true;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_marker_save(path, &p) == 0);

    /* crash: a fresh controller reloads the map, then recovers */
    tr_privacy_t restored;
    tr_privacy_init(&restored, &fake_ops);
    assert(tr_privacy_marker_load(path, &restored) == 0);
    assert(restored.primary_index == 1);
    assert(restored.monitors_n == 2);
    assert(strcmp(restored.monitors[0].headless, "TAILREMOTE-PRIV-1") == 0);
    assert(strcmp(restored.monitors[1].headless, "TAILREMOTE-PRIV-2") == 0);

    assert(tr_privacy_recover(&restored, "TAILREMOTE") == 0);
    assert(g_removed == 2);

    /* every workspace is back on its exact original monitor with its exact id */
    bool e1 = false, e2 = false, d11 = false, d12 = false;
    for (int i = 0; i < g_ws_n; ++i) {
        if (g_ws[i].id == 1 && !strcmp(g_ws[i].monitor, "eDP-1")) e1 = true;
        if (g_ws[i].id == 2 && !strcmp(g_ws[i].monitor, "eDP-1")) e2 = true;
        if (g_ws[i].id == 11 && !strcmp(g_ws[i].monitor, "DP-2")) d11 = true;
        if (g_ws[i].id == 12 && !strcmp(g_ws[i].monitor, "DP-2")) d12 = true;
    }
    assert(e1 && e2 && d11 && d12);

    remove(path);
    rmdir(dir);
}

/* missing marker: fall back to prefix discovery, sweep every privacy headless */
static void test_recover_all_prefix_headlesses(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(4, "TAILREMOTE-PRIV-1");
    add_ws(5, "TAILREMOTE-PRIV-2");
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    for (int i = 0; i < g_ws_n; ++i) assert(strcmp(g_ws[i].monitor, "eDP-1") == 0);
}

/* recover discovers every TAILREMOTE-PRIV* output and sweeps each back. */
static void test_recover_multiple_headlesses(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(41, "TAILREMOTE-PRIV-1");
    add_ws(42, "TAILREMOTE-PRIV-2");

    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, NULL) == 0);
    assert(g_removed == 2);
    assert(strcmp(g_ws[0].monitor, "eDP-1") == 0);
    assert(strcmp(g_ws[1].monitor, "eDP-1") == 0);
}


/* failed atomic save must not clobber an existing marker, and a successful save
   leaves no temp file behind. */
static void test_marker_atomic_save(void) {
    char tmpl[] = "/tmp/tr_privacy_atomicXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256], tmp[288];
    snprintf(path, sizeof path, "%s/privacy-active", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    p.monitors_n = 1;
    p.primary_index = 0;
    snprintf(p.monitors[0].physical, sizeof p.monitors[0].physical, "eDP-1");
    snprintf(p.monitors[0].headless, sizeof p.monitors[0].headless, "TAILREMOTE-PRIV");
    p.monitors[0].width = 1920;
    p.monitors[0].height = 1080;
    p.monitors[0].fps = 60;
    p.monitors[0].scale = 1.0f;
    p.moved_n = 1;
    p.moved[0].ws = 711;
    p.moved[0].orig_id = 1;
    snprintf(p.moved[0].from, sizeof p.moved[0].from, "eDP-1");
    snprintf(p.moved[0].headless, sizeof p.moved[0].headless, "TAILREMOTE-PRIV");
    assert(tr_privacy_marker_save(path, &p) == 0);
    assert(access(tmp, F_OK) != 0); /* temp renamed away */

    /* Make the temp path unopenable (a directory): save must fail and leave the
       existing marker byte-for-byte loadable. */
    assert(mkdir(tmp, 0700) == 0);
    tr_privacy_t other;
    tr_privacy_init(&other, &fake_ops);
    other.monitors_n = 1;
    other.primary_index = 0;
    snprintf(other.monitors[0].physical, sizeof other.monitors[0].physical, "OTHER");
    snprintf(other.monitors[0].headless, sizeof other.monitors[0].headless, "TAILREMOTE-PRIV");
    assert(tr_privacy_marker_save(path, &other) != 0);

    tr_privacy_t loaded;
    tr_privacy_init(&loaded, &fake_ops);
    assert(tr_privacy_marker_load(path, &loaded) == 0);
    assert(loaded.monitors_n == 1);
    assert(strcmp(loaded.monitors[0].physical, "eDP-1") == 0);
    assert(loaded.moved_n == 1 && loaded.moved[0].ws == 711 &&
           loaded.moved[0].orig_id == 1);

    rmdir(tmp);
    remove(path);
    rmdir(dir);
}

/* load rejects malformed headers/lines without touching the caller's controller,
   and preserves ops + marker path on a successful partial-map load. */
static void test_marker_load_malformed_and_partial(void) {
    char tmpl[] = "/tmp/tr_privacy_malformedXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    snprintf(p.monitors[0].physical, sizeof p.monitors[0].physical, "KEEP");
    p.monitors_n = 1;
    p.primary_index = 0;
    tr_privacy_set_marker_path(&p, "/keep/marker/path");

    const char *bad[] = {
        "v1 \n",
        "v1\r\n",
        "v1\nbogus\n",
        "v1\nmov 1 2 eDP\n",
        "v1\nmon eDP-1 HEAD 0 71\n",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        FILE *f = fopen(path, "w");
        assert(f);
        assert(fputs(bad[i], f) >= 0);
        assert(fclose(f) == 0);
        assert(tr_privacy_marker_load(path, &p) != 0);
        assert(p.monitors_n == 1);
        assert(strcmp(p.monitors[0].physical, "KEEP") == 0);
        assert(strcmp(p.marker_path, "/keep/marker/path") == 0);
    }

    /* Partial map (monitor entries, no mov lines) is allowed to load. */
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs("v1\nmon eDP-1 TAILREMOTE-PRIV-1 0 71 1920 1080 60 1000 1\n"
                 "primary 0\n", f) >= 0);
    assert(fclose(f) == 0);
    tr_privacy_t partial;
    tr_privacy_init(&partial, &fake_ops);
    tr_privacy_set_marker_path(&partial, "/keep/marker/path");
    assert(tr_privacy_marker_load(path, &partial) == 0);
    assert(partial.monitors_n == 1);
    assert(strcmp(partial.monitors[0].physical, "eDP-1") == 0);
    assert(partial.moved_n == 0);
    assert(strcmp(partial.marker_path, "/keep/marker/path") == 0);

    remove(path);
    rmdir(dir);
}

/* activation with a marker path persists the exact post-renumber map
   automatically; load preserves the marker path. */
static void test_activation_writes_marker_map(void) {
    char tmpl[] = "/tmp/tr_privacy_autoXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1");
    add_ws(2, "eDP-1");
    add_ws(11, "DP-2");
    add_ws(12, "DP-2");
    add_ws(711, "TAILREMOTE-PRIV-1");
    g_placeholders[g_placeholder_n++] = 711;
    add_ws(721, "TAILREMOTE-PRIV-2");
    g_placeholders[g_placeholder_n++] = 721;
    g_mons[0].active_ws = 1;
    g_mons[1].active_ws = 11;

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    tr_privacy_set_marker_path(&p, path);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_marker_present(path));

    tr_privacy_t restored;
    tr_privacy_init(&restored, &fake_ops);
    tr_privacy_set_marker_path(&restored, "/keep/me");
    assert(tr_privacy_marker_load(path, &restored) == 0);
    assert(strcmp(restored.marker_path, "/keep/me") == 0);
    assert(restored.monitors_n == 2);
    assert(restored.moved_n == 4);
    assert(restored.moved[0].ws == 711 && restored.moved[0].orig_id == 1);
    assert(restored.moved[1].ws == 712 && restored.moved[1].orig_id == 2);
    assert(restored.moved[2].ws == 721 && restored.moved[2].orig_id == 11);
    assert(restored.moved[3].ws == 722 && restored.moved[3].orig_id == 12);

    assert(tr_privacy_deactivate(&p) == 0);
    remove(path);
    rmdir(dir);
}

/* unwritable marker path: activation fails before any workspace move, removes
   the headlesses it created, unblocks input, and leaves the desktop untouched. */
static void test_activation_marker_failure_rolls_back(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "eDP-1");
    add_ws(11, "DP-2");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    tr_privacy_set_marker_path(&p, "/nonexistent-tailremote-dir/x/privacy-active");
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(!tr_privacy_is_active(&p));
    assert(strstr(warn, "crash marker") != NULL);
    assert(g_moved_n == 0);
    assert(g_created == 2 && g_removed == 2); /* created headlesses rolled back */
    assert(g_block_n == 0);
    assert(p.moved_n == 0 && p.monitors_n == 0);
    for (int i = 0; i < g_ws_n; ++i) {
        assert(strcmp(g_ws[i].monitor, (i == 0) ? "eDP-1" : "DP-2") == 0);
    }
}

/* activation failure must not delete a marker retained from an earlier failed
   recovery when the new attempt did not persist a new map. */
static void test_activation_failure_keeps_prior_marker(void) {
    char tmpl[] = "/tmp/tr_privacy_keepXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    tr_privacy_t prior;
    tr_privacy_init(&prior, &fake_ops);
    prior.monitors_n = 1;
    prior.primary_index = 0;
    snprintf(prior.monitors[0].physical, sizeof prior.monitors[0].physical, "OLD");
    snprintf(prior.monitors[0].headless, sizeof prior.monitors[0].headless, "TAILREMOTE-PRIV");
    assert(tr_privacy_marker_save(path, &prior) == 0);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(1, "eDP-1");
    g_ensure_rc = -1; /* activation fails before the controller saves a map */

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    tr_privacy_set_marker_path(&p, path);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(tr_privacy_marker_present(path));
    tr_privacy_t loaded;
    tr_privacy_init(&loaded, &fake_ops);
    assert(tr_privacy_marker_load(path, &loaded) == 0);
    assert(strcmp(loaded.monitors[0].physical, "OLD") == 0);

    remove(path);
    rmdir(dir);
}

/* a marker written pre-renumber (ws == orig_id records) recovers exact monitor
   and id, including both pre-renumber and already-renumbered workspace ids. */
static void test_recover_pre_and_mixed_renumber_map(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(1, "TAILREMOTE-PRIV-1");
    add_ws(2, "TAILREMOTE-PRIV-1");
    add_ws(11, "TAILREMOTE-PRIV-2");
    add_ws(12, "TAILREMOTE-PRIV-2");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    p.monitors_n = 2;
    p.primary_index = 0;
    snprintf(p.monitors[0].physical, sizeof p.monitors[0].physical, "eDP-1");
    snprintf(p.monitors[0].headless, sizeof p.monitors[0].headless, "TAILREMOTE-PRIV-1");
    snprintf(p.monitors[1].physical, sizeof p.monitors[1].physical, "DP-2");
    snprintf(p.monitors[1].headless, sizeof p.monitors[1].headless, "TAILREMOTE-PRIV-2");
    p.moved_n = 4;
    p.moved[0].ws = 1; p.moved[0].orig_id = 1;
    snprintf(p.moved[0].from, sizeof p.moved[0].from, "eDP-1");
    snprintf(p.moved[0].headless, sizeof p.moved[0].headless, "TAILREMOTE-PRIV-1");
    p.moved[1].ws = 2; p.moved[1].orig_id = 2;
    snprintf(p.moved[1].from, sizeof p.moved[1].from, "eDP-1");
    snprintf(p.moved[1].headless, sizeof p.moved[1].headless, "TAILREMOTE-PRIV-1");
    p.moved[2].ws = 11; p.moved[2].orig_id = 11;
    snprintf(p.moved[2].from, sizeof p.moved[2].from, "DP-2");
    snprintf(p.moved[2].headless, sizeof p.moved[2].headless, "TAILREMOTE-PRIV-2");
    p.moved[3].ws = 12; p.moved[3].orig_id = 12;
    snprintf(p.moved[3].from, sizeof p.moved[3].from, "DP-2");
    snprintf(p.moved[3].headless, sizeof p.moved[3].headless, "TAILREMOTE-PRIV-2");

    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    bool e1=false,e2=false,d11=false,d12=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==1 && !strcmp(g_ws[i].monitor,"eDP-1")) e1=true;
        if (g_ws[i].id==2 && !strcmp(g_ws[i].monitor,"eDP-1")) e2=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
        if (g_ws[i].id==12 && !strcmp(g_ws[i].monitor,"DP-2")) d12=true;
    }
    assert(e1 && e2 && d11 && d12);

    /* Mixed state: marker has planned post-renumber ids (711,712,721,722) but
       the crash happened after moving and only part-way through renumbering, so
       actual workspaces are mostly still at orig_id. Recovery matches ORIG_ID as
       well as ws. */
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(711, "TAILREMOTE-PRIV-1");
    add_ws(2, "TAILREMOTE-PRIV-1");
    add_ws(11, "TAILREMOTE-PRIV-2");
    add_ws(722, "TAILREMOTE-PRIV-2");

    tr_privacy_init(&p, &fake_ops);
    p.monitors_n = 2;
    p.primary_index = 0;
    snprintf(p.monitors[0].physical, sizeof p.monitors[0].physical, "eDP-1");
    snprintf(p.monitors[0].headless, sizeof p.monitors[0].headless, "TAILREMOTE-PRIV-1");
    snprintf(p.monitors[1].physical, sizeof p.monitors[1].physical, "DP-2");
    snprintf(p.monitors[1].headless, sizeof p.monitors[1].headless, "TAILREMOTE-PRIV-2");
    p.moved_n = 4;
    p.moved[0].ws = 711; p.moved[0].orig_id = 1;
    snprintf(p.moved[0].from, sizeof p.moved[0].from, "eDP-1");
    snprintf(p.moved[0].headless, sizeof p.moved[0].headless, "TAILREMOTE-PRIV-1");
    p.moved[1].ws = 712; p.moved[1].orig_id = 2;
    snprintf(p.moved[1].from, sizeof p.moved[1].from, "eDP-1");
    snprintf(p.moved[1].headless, sizeof p.moved[1].headless, "TAILREMOTE-PRIV-1");
    p.moved[2].ws = 721; p.moved[2].orig_id = 11;
    snprintf(p.moved[2].from, sizeof p.moved[2].from, "DP-2");
    snprintf(p.moved[2].headless, sizeof p.moved[2].headless, "TAILREMOTE-PRIV-2");
    p.moved[3].ws = 722; p.moved[3].orig_id = 12;
    snprintf(p.moved[3].from, sizeof p.moved[3].from, "DP-2");
    snprintf(p.moved[3].headless, sizeof p.moved[3].headless, "TAILREMOTE-PRIV-2");

    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    e1=e2=d11=d12=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==1 && !strcmp(g_ws[i].monitor,"eDP-1")) e1=true;
        if (g_ws[i].id==2 && !strcmp(g_ws[i].monitor,"eDP-1")) e2=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
        if (g_ws[i].id==12 && !strcmp(g_ws[i].monitor,"DP-2")) d12=true;
    }
    assert(e1 && e2 && d11 && d12);
}

/* missing marker: two physical monitors with TAILREMOTE-PRIV-1/2 holding
   renumbered 711,712/721,722 reconstruct destinations by name and original ids
   by Omarchy block math (dest_index * 10 + slot + 1). */
static void test_recover_missing_map_named_blocks(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(711, "TAILREMOTE-PRIV-1");
    add_ws(712, "TAILREMOTE-PRIV-1");
    add_ws(721, "TAILREMOTE-PRIV-2");
    add_ws(722, "TAILREMOTE-PRIV-2");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    bool e1=false,e2=false,d11=false,d12=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==1 && !strcmp(g_ws[i].monitor,"eDP-1")) e1=true;
        if (g_ws[i].id==2 && !strcmp(g_ws[i].monitor,"eDP-1")) e2=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
        if (g_ws[i].id==12 && !strcmp(g_ws[i].monitor,"DP-2")) d12=true;
    }
    assert(e1 && e2 && d11 && d12);
    assert(g_ws_n == 4);
}

/* partial marker map (monitor entry, no mov lines): the recorded headless uses
   its recorded monitor; missing headlesses fall back to numbered naming and
   block math. A sweep failure keeps that output instead of removing residual
   work. */
static void test_recover_partial_map(void) {
    char tmpl[] = "/tmp/tr_privacy_partialXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);

    tr_privacy_t marker;
    tr_privacy_init(&marker, &fake_ops);
    marker.monitors_n = 1;
    marker.primary_index = 0;
    snprintf(marker.monitors[0].physical, sizeof marker.monitors[0].physical, "DP-2");
    snprintf(marker.monitors[0].headless, sizeof marker.monitors[0].headless,
             "TAILREMOTE-PRIV-1");
    assert(tr_privacy_marker_save(path, &marker) == 0);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-3", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(711, "TAILREMOTE-PRIV-1");
    add_ws(712, "TAILREMOTE-PRIV-1");
    add_ws(732, "TAILREMOTE-PRIV-3");
    add_ws(735, "TAILREMOTE-PRIV-3");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_marker_load(path, &p) == 0);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);

    bool d11=false,d12=false,e2=false,e5=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
        if (g_ws[i].id==12 && !strcmp(g_ws[i].monitor,"DP-2")) d12=true;
        if (g_ws[i].id==2 && !strcmp(g_ws[i].monitor,"eDP-1")) e2=true;
        if (g_ws[i].id==5 && !strcmp(g_ws[i].monitor,"eDP-1")) e5=true;
    }
    assert(d11 && d12 && e2 && e5);
    assert(g_ws_n == 4);

    /* Failure on one headless's sweep: it keeps its leftover workspace and is
       not removed, while a later recovery retries it. */
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-3", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_ws(711, "TAILREMOTE-PRIV-1");
    add_ws(712, "TAILREMOTE-PRIV-1");
    add_ws(732, "TAILREMOTE-PRIV-3");
    g_move_fail_ws = 712;
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_marker_load(path, &p) == 0);
    assert(tr_privacy_recover(&p, "TAILREMOTE") != 0);
    assert(g_removed == 1); /* only PRIV-3 emptied; PRIV-1 kept */
    bool kept712 = false, moved711 = false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==712 && !strcmp(g_ws[i].monitor,"TAILREMOTE-PRIV-1")) kept712=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) moved711=true;
    }
    assert(kept712 && moved711);

    remove(path);
    rmdir(dir);
}

/* malformed marker (load fails) leaves history empty and recovery still uses
   the same naming/block fallback. */
static void test_recover_malformed_map_fallback(void) {
    char tmpl[] = "/tmp/tr_privacy_badmapXXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char path[256];
    snprintf(path, sizeof path, "%s/privacy-active", dir);
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs("v1\ntruncated", f) >= 0);
    assert(fclose(f) == 0);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(711, "TAILREMOTE-PRIV-1");
    add_ws(721, "TAILREMOTE-PRIV-2");

    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_marker_load(path, &p) != 0);
    assert(p.moved_n == 0 && p.monitors_n == 0);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    bool e1=false,d11=false;
    for (int i=0;i<g_ws_n;++i) {
        if (g_ws[i].id==1 && !strcmp(g_ws[i].monitor,"eDP-1")) e1=true;
        if (g_ws[i].id==11 && !strcmp(g_ws[i].monitor,"DP-2")) d11=true;
    }
    assert(e1 && d11);

    remove(path);
    rmdir(dir);
}

/* orientation rule applied per headless from the source monitor dimensions and
   cleared on deactivate. */
static void test_orientation_rule_applied_and_cleared(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-3", false, 1080, 1920, "1080x1920@60", 1, 1);
    add_ws(2, "eDP-1");
    add_ws(5, "DP-3");
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate(&p, "DP-3", warn, sizeof warn) == 0);
    assert(g_orient_n == 2);
    assert(strcmp(g_orient_name[0], "TAILREMOTE-PRIV-1") == 0 && !g_orient_vertical[0]);
    assert(strcmp(g_orient_name[1], "TAILREMOTE-PRIV-2") == 0 && g_orient_vertical[1]);
    assert(tr_privacy_deactivate(&p) == 0);
    assert(g_orient_n == 4);
    assert(strcmp(g_orient_name[2], "TAILREMOTE-PRIV-1") == 0 && !g_orient_vertical[2]);
    assert(strcmp(g_orient_name[3], "TAILREMOTE-PRIV-2") == 0 && !g_orient_vertical[3]);
}

static void test_orientation_rule_cleared_on_rollback_and_recover(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-3", false, 1080, 1920, "1080x1920@60", 1, 1);
    add_ws(11, "eDP-1");
    g_move_rc_all = -1;
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) != 0);
    assert(g_orient_n == 4);
    assert(!g_orient_vertical[2] && !g_orient_vertical[3]);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-3", false, 1080, 1920, "1080x1920@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 1080, 1920, "1080x1920@60", 1, 1);
    add_ws(21, "TAILREMOTE-PRIV-2");
    tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_orient_n == 1);
    assert(strcmp(g_orient_name[0], "TAILREMOTE-PRIV-2") == 0 && !g_orient_vertical[0]);
}

static void test_orientation_rule_failure_does_not_abort_activation(void) {
    reset();
    add_mon("DP-3", false, 1080, 1920, "1080x1920@60", 1, 1);
    add_ws(5, "DP-3");
    g_orient_rc = -1;
    tr_privacy_t p;
    tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_is_active(&p));
    assert(g_orient_n >= 1);
}

int main(void) {
    test_marker();
    test_activate_deactivate();
    test_renumber_into_headless_block();
    test_no_block_keeps_ids();
    test_other_headless_untouched();
    test_activate_idempotent();
    test_new_workspace_returns();
    test_rollback_ensure_failure();
    test_rollback_move_failure();
    test_move_record_overflow_rollback();
    test_double_deactivate();
    test_ensure_not_created_keeps_output();
    test_deactivate_keeps_output_on_move_failure();
    test_bad_targets();
    test_effective_display();
    test_recover_no_history();
    test_recover_early_return_clear();
    test_recover_failure_keeps_output();
    test_recover_excludes_host_headless();
    test_surface_draw_clear();
    test_surface_not_drawn_on_failure();
    test_block_activate_deactivate();
    test_block_not_called_on_rollback();
    test_block_recover_unblocks();
    test_block_unavailable_continues();
    test_per_monitor_activation();
    test_per_monitor_zero_workspaces();
    test_block_learned_after_creation();
    test_per_monitor_blocks_and_restore();
    test_block_collision_keeps_ids();
    test_block_zero_two_headlesses_keeps_ids();
    test_rollback_second_monitor_move();
    test_new_workspace_on_second_headless();
    test_marker_map_round_trip();
    test_recover_exact_restore_from_map();
    test_recover_all_prefix_headlesses();
    test_recover_multiple_headlesses();
    test_marker_atomic_save();
    test_marker_load_malformed_and_partial();
    test_activation_writes_marker_map();
    test_activation_marker_failure_rolls_back();
    test_activation_failure_keeps_prior_marker();
    test_recover_pre_and_mixed_renumber_map();
    test_recover_missing_map_named_blocks();
    test_recover_partial_map();
    test_recover_malformed_map_fallback();
    test_orientation_rule_applied_and_cleared();
    test_orientation_rule_cleared_on_rollback_and_recover();
    test_orientation_rule_failure_does_not_abort_activation();
    puts("ok");
    return 0;
}
