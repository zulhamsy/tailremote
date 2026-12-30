#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Run a hyprctl argv[] using the shared timeout/size limits.
   Returns 0 only when hyprctl exits cleanly with status 0. out/out_len may be
   NULL when the caller does not need the captured output. */
int tr_hypr_run(char *const argv[], char **out, size_t *out_len);

/* Run `hyprctl eval <lua_expr>`. Returns 0 on success. */
int tr_hypr_run_eval(const char *lua_expr, char **out, size_t *out_len);

/* Build a Hyprland Lua chunk for a per-monitor headless workspace orientation
   rule. vertical=true creates/updates the rule and stores its handle in
   _G["__tailremote_wsrule_<monitor>"]; vertical=false disables that stored
   handle and clears the global. Returns 0 on success, -1 on invalid/NULL
   args, a monitor name outside [A-Za-z0-9_-], or insufficient buffer. */
int tr_hypr_workspace_orientation_lua(char *out, size_t cap,
                                      const char *monitor, bool vertical);

typedef struct {
    int  id;
    char monitor[64];
} tr_hypr_ws_t;

/* Parse `hyprctl -j workspaces` JSON into out[0..cap). Returns the number of
   entries filled (clamped to cap), or -1 on malformed JSON. */
int tr_hypr_parse_workspaces(const char *json, size_t len, tr_hypr_ws_t *out, int cap);

/* Run `hyprctl -j workspaces` and parse it. Returns entries filled or -1. */
int tr_hypr_list_workspaces(tr_hypr_ws_t *out, int cap);

/* Effective orientation pixel size for a Hyprland monitor. Hyprland reports
   the raw panel mode plus wl_output transform; 90/270-degree transforms
   (including their flipped variants, i.e. odd transform values) swap the
   width and height. */
static inline void tr_hypr_effective_size(int raw_w, int raw_h, int transform,
                                          int *out_w, int *out_h) {
    bool rotated = (transform & 1) != 0;
    if (out_w) *out_w = rotated ? raw_h : raw_w;
    if (out_h) *out_h = rotated ? raw_w : raw_h;
}

typedef struct {
    char name[64];
    bool headless;
    int  width;     /* effective pixel width, after applying `transform` */
    int  height;    /* effective pixel height, after applying `transform` */
    int  scale_num;
    int  scale_den; /* scale = scale_num / scale_den */
    char mode[32];  /* "<width>x<height>@<refresh>" in effective orientation */
    int  active_ws; /* id of the workspace the monitor is showing, 0 if unknown */
    bool focused;   /* true when hyprctl reports this monitor focused */
} tr_hypr_mon_t;

/* Parse `hyprctl -j monitors` JSON into out[0..cap). Returns the number of
   entries filled (clamped to cap), or -1 on malformed JSON. */
int tr_hypr_parse_monitors(const char *json, size_t len, tr_hypr_mon_t *out, int cap);

/* Run `hyprctl -j monitors` and parse it. Returns entries filled or -1. */
int tr_hypr_list_monitors(tr_hypr_mon_t *out, int cap);

/* Move workspace ws_id onto monitor. Returns 0 on success. */
int tr_hypr_move_workspace(int ws_id, const char *monitor);

/* Fill *out from the monitor entry whose name matches. Returns 0 on found,
   -1 otherwise. */
int tr_hypr_monitor_mode(const char *monitor, tr_hypr_mon_t *out);

#ifdef __cplusplus
}
#endif
