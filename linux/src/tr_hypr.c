#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_hypr.h"
#include "tr_json.h"
#include "util/tr_hypr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Shared limits for the tr_hypr hyprctl runner. */
enum {
    TR_HYPR_TIMEOUT_MS = 2000,
    TR_HYPR_MAX_BYTES  = 1024 * 1024,
};

int tr_hypr_run(char *const argv[], char **out, size_t *out_len) {
    if (!argv || !argv[0]) {
        return -1;
    }
    return tr_hypr_ctl_run((const char *const *)argv, TR_HYPR_TIMEOUT_MS,
                           TR_HYPR_MAX_BYTES, out, out_len);
}

int tr_hypr_run_eval(const char *lua_expr, char **out, size_t *out_len) {
    if (!lua_expr || !lua_expr[0]) {
        return -1;
    }
    char *argv[] = {"hyprctl", "eval", (char *)lua_expr, NULL};
    return tr_hypr_run(argv, out, out_len);
}

int tr_hypr_workspace_orientation_lua(char *out, size_t cap,
                                      const char *monitor, bool vertical) {
    if (!out || cap == 0 || !monitor || !monitor[0]) {
        return -1;
    }
    for (const unsigned char *p = (const unsigned char *)monitor; *p; ++p) {
        bool ok = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                  (*p >= '0' && *p <= '9') || *p == '-' || *p == '_';
        if (!ok) {
            return -1;
        }
    }
    int n;
    if (vertical) {
        n = snprintf(out, cap,
                     "local r = _G[\"__tailremote_wsrule_%s\"]; "
                     "if r then r:set_enabled(false) end; "
                     "_G[\"__tailremote_wsrule_%s\"] = hl.workspace_rule({ "
                     "workspace = \"m[%s]\", layout_opts = { orientation = \"top\", "
                     "direction = \"down\" } })",
                     monitor, monitor, monitor);
    } else {
        n = snprintf(out, cap,
                     "local r = _G[\"__tailremote_wsrule_%s\"]; if r then "
                     "r:set_enabled(false); _G[\"__tailremote_wsrule_%s\"] = "
                     "nil end",
                     monitor, monitor);
    }
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

/* Reduce a floating-point scale to a small integer ratio: scale = num / den. */
static void scale_to_ratio(double scale, int *num, int *den) {
    if (!(scale > 0.0)) {
        *num = 1;
        *den = 1;
        return;
    }
    long n = (long)(scale * 1000.0 + 0.5);
    long d = 1000;
    long a = n;
    long b = d;
    while (b != 0) {
        long t = a % b;
        a = b;
        b = t;
    }
    if (a > 1) {
        n /= a;
        d /= a;
    }
    *num = (int)n;
    *den = (int)d;
}

static bool monitor_name_is_headless(const char *name) {
    if (!name || !name[0]) {
        return false;
    }
    /* Accept the TAILREMOTE prefix so both the capture headless ("TAILREMOTE")
       and the privacy output ("TAILREMOTE-PRIV") count, matching
       is_headless_display_id in capture/tr_capture_internal.h. */
    return strncmp(name, "TAILREMOTE", 10) == 0 ||
           strncmp(name, "HEADLESS", 8) == 0;
}

int tr_hypr_parse_workspaces(const char *json, size_t len, tr_hypr_ws_t *out, int cap) {
    if (!json || !out || cap <= 0) {
        return -1;
    }
    tr_jv_t *root = tr_json_parse(json, len);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return -1;
    }

    int count = 0;
    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n && count < cap; ++i) {
        const tr_jv_t *w = tr_jv_at(root, i);
        if (!tr_jv_is_obj(w)) {
            continue;
        }
        tr_hypr_ws_t e;
        memset(&e, 0, sizeof(e));
        e.id = (int)tr_jv_i64(tr_jv_get(w, "id"), 0);
        snprintf(e.monitor, sizeof(e.monitor), "%s",
                 tr_jv_str(tr_jv_get(w, "monitor"), ""));
        out[count++] = e;
    }

    tr_json_free(root);
    return count;
}

int tr_hypr_parse_monitors(const char *json, size_t len, tr_hypr_mon_t *out, int cap) {
    if (!json || !out || cap <= 0) {
        return -1;
    }
    tr_jv_t *root = tr_json_parse(json, len);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return -1;
    }

    int count = 0;
    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n && count < cap; ++i) {
        const tr_jv_t *m = tr_jv_at(root, i);
        if (!tr_jv_is_obj(m)) {
            continue;
        }
        tr_hypr_mon_t e;
        memset(&e, 0, sizeof(e));
        snprintf(e.name, sizeof(e.name), "%s", tr_jv_str(tr_jv_get(m, "name"), ""));
        e.headless = monitor_name_is_headless(e.name);
        int raw_w = (int)tr_jv_i64(tr_jv_get(m, "width"), 0);
        int raw_h = (int)tr_jv_i64(tr_jv_get(m, "height"), 0);
        int transform = (int)tr_jv_i64(tr_jv_get(m, "transform"), 0);
        tr_hypr_effective_size(raw_w, raw_h, transform, &e.width, &e.height);
        const tr_jv_t *aw = tr_jv_get(m, "activeWorkspace");
        if (tr_jv_is_obj(aw)) e.active_ws = (int)tr_jv_i64(tr_jv_get(aw, "id"), 0);
        e.focused = tr_jv_bool(tr_jv_get(m, "focused"), false);
        double scale = tr_jv_num(tr_jv_get(m, "scale"), 1.0);
        scale_to_ratio(scale, &e.scale_num, &e.scale_den);
        int refresh = (int)lround(tr_jv_num(tr_jv_get(m, "refreshRate"), 0.0));
        snprintf(e.mode, sizeof(e.mode), "%dx%d@%d", e.width, e.height, refresh);
        out[count++] = e;
    }

    tr_json_free(root);
    return count;
}

int tr_hypr_list_workspaces(tr_hypr_ws_t *out, int cap) {
    if (!out || cap <= 0) {
        return -1;
    }
    char *argv[] = {"hyprctl", "-j", "workspaces", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (tr_hypr_run(argv, &json, &json_len) != 0 || !json) {
        free(json);
        return -1;
    }
    int n = tr_hypr_parse_workspaces(json, json_len, out, cap);
    free(json);
    return n;
}

int tr_hypr_list_monitors(tr_hypr_mon_t *out, int cap) {
    if (!out || cap <= 0) {
        return -1;
    }
    char *argv[] = {"hyprctl", "-j", "monitors", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (tr_hypr_run(argv, &json, &json_len) != 0 || !json) {
        free(json);
        return -1;
    }
    int n = tr_hypr_parse_monitors(json, json_len, out, cap);
    free(json);
    return n;
}

int tr_hypr_move_workspace(int ws_id, const char *monitor) {
    if (!monitor || !monitor[0]) {
        return -1;
    }
    char expr[256];
    int n = snprintf(expr, sizeof(expr),
                     "hl.dispatch(hl.dsp.workspace.move({ workspace = %d, monitor = \"%s\" }))",
                     ws_id, monitor);
    if (n <= 0 || (size_t)n >= sizeof(expr)) {
        return -1;
    }
    return tr_hypr_run_eval(expr, NULL, NULL);
}

int tr_hypr_monitor_mode(const char *monitor, tr_hypr_mon_t *out) {
    if (!monitor || !monitor[0] || !out) {
        return -1;
    }
    tr_hypr_mon_t mons[64];
    int n = tr_hypr_list_monitors(mons, 64);
    if (n < 0) {
        return -1;
    }
    for (int i = 0; i < n; ++i) {
        if (strcmp(mons[i].name, monitor) == 0) {
            *out = mons[i];
            return 0;
        }
    }
    return -1;
}
