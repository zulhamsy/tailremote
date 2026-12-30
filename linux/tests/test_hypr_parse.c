/* Contract tests for the tr_hypr Hyprland JSON parsers. */
#include "tr_hypr.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_parse_workspaces(void) {
    const char *ws = "[{\"id\":2,\"monitor\":\"eDP-1\",\"windows\":1},"
                     "{\"id\":131,\"monitor\":\"TAILREMOTE\",\"windows\":0}]";
    tr_hypr_ws_t w[8];
    int n = tr_hypr_parse_workspaces(ws, strlen(ws), w, 8);
    assert(n == 2);
    assert(w[0].id == 2 && strcmp(w[0].monitor, "eDP-1") == 0);
    assert(w[1].id == 131 && strcmp(w[1].monitor, "TAILREMOTE") == 0);

    /* Clamped to cap. */
    assert(tr_hypr_parse_workspaces(ws, strlen(ws), w, 1) == 1);

    /* Malformed / non-array input is rejected. */
    assert(tr_hypr_parse_workspaces("{}", 2, w, 8) == -1);
    assert(tr_hypr_parse_workspaces(NULL, 0, w, 8) == -1);
    assert(tr_hypr_parse_workspaces(ws, strlen(ws), w, 0) == -1);

    /* Entry objects are tolerant of missing keys. */
    const char *sparse = "[{\"windows\":0}]";
    assert(tr_hypr_parse_workspaces(sparse, strlen(sparse), w, 8) == 1);
    assert(w[0].id == 0 && w[0].monitor[0] == '\0');
}

static void test_parse_monitors(void) {
    const char *mon = "[{\"name\":\"eDP-1\",\"width\":1920,\"height\":1080,"
                      "\"refreshRate\":59.999,\"scale\":1.25,\"disabled\":false},"
                      "{\"name\":\"TAILREMOTE\",\"width\":1920,\"height\":1080,"
                      "\"scale\":1.0}]";
    tr_hypr_mon_t m[8];
    int mn = tr_hypr_parse_monitors(mon, strlen(mon), m, 8);
    assert(mn == 2);
    assert(strcmp(m[0].name, "eDP-1") == 0);
    assert(strstr(m[0].mode, "1920x1080") == m[0].mode);
    assert(m[0].width == 1920 && m[0].height == 1080);
    assert(!m[0].headless);
    assert(m[0].scale_num == 5 && m[0].scale_den == 4); /* 1.25 -> 5/4 */

    assert(strcmp(m[1].name, "TAILREMOTE") == 0);
    assert(m[1].headless);
    assert(m[1].scale_num == 1 && m[1].scale_den == 1); /* 1.0 -> 1/1 */

    /* The privacy output is headless too (TAILREMOTE prefix). */
    const char *priv = "[{\"name\":\"TAILREMOTE-PRIV\",\"width\":1920,\"height\":1080,\"scale\":1.0}]";
    assert(tr_hypr_parse_monitors(priv, strlen(priv), m, 8) == 1);
    assert(strcmp(m[0].name, "TAILREMOTE-PRIV") == 0);
    assert(m[0].headless);

    assert(tr_hypr_parse_monitors(mon, strlen(mon), m, 1) == 1);
    assert(tr_hypr_parse_monitors("[]", 2, m, 8) == 0);
    assert(tr_hypr_parse_monitors("not json", 8, m, 8) == -1);
    assert(tr_hypr_parse_monitors(NULL, 0, m, 8) == -1);
    assert(tr_hypr_parse_monitors(mon, strlen(mon), m, 0) == -1);
}

static void test_parse_monitors_focused(void) {
    const char *json =
        "[{\"name\":\"eDP-1\",\"width\":1920,\"height\":1080,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"focused\":false,\"activeWorkspace\":{\"id\":2}},"
         "{\"name\":\"DP-2\",\"width\":2560,\"height\":1440,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"focused\":true,\"activeWorkspace\":{\"id\":11}}]";
    tr_hypr_mon_t m[8];
    int n = tr_hypr_parse_monitors(json, strlen(json), m, 8);
    assert(n == 2);
    assert(m[0].focused == false);
    assert(m[1].focused == true);
}

/* Hyprland reports the raw panel mode (1920x1080) plus a wl_output transform.
   Rotated outputs (90/270, including flipped variants) occupy the swapped
   effective pixel size; privacy headless outputs must inherit that portrait
   orientation rather than the raw landscape mode. */
static void test_parse_monitors_transform(void) {
    const char *json =
        "[{\"name\":\"DP-3\",\"width\":1920,\"height\":1080,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"transform\":1},"
         "{\"name\":\"DP-4\",\"width\":1920,\"height\":1200,\"refreshRate\":75.0,"
         "\"scale\":1.0,\"transform\":0},"
         "{\"name\":\"DP-5\",\"width\":2560,\"height\":1440,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"transform\":3},"
         "{\"name\":\"DP-6\",\"width\":1920,\"height\":1080,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"transform\":5},"
         "{\"name\":\"DP-7\",\"width\":1920,\"height\":1080,\"refreshRate\":60.0,"
         "\"scale\":1.0,\"transform\":2}]";
    tr_hypr_mon_t m[8];
    int n = tr_hypr_parse_monitors(json, strlen(json), m, 8);
    assert(n == 5);

    /* 90 degrees: effective portrait pixels and matching mode string. */
    assert(strcmp(m[0].name, "DP-3") == 0);
    assert(m[0].width == 1080 && m[0].height == 1920);
    assert(strcmp(m[0].mode, "1080x1920@60") == 0);

    /* Normal orientation keeps the raw mode. */
    assert(m[1].width == 1920 && m[1].height == 1200);
    assert(strcmp(m[1].mode, "1920x1200@75") == 0);

    /* 270 and flipped 90 also swap; 180 keeps the dimensions. */
    assert(m[2].width == 1440 && m[2].height == 2560);
    assert(m[3].width == 1080 && m[3].height == 1920);
    assert(m[4].width == 1920 && m[4].height == 1080);
}

static void test_workspace_orientation_lua(void) {
    char buf[512];
    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "TAILREMOTE-PRIV-2", true) == 0);
    assert(strcmp(buf,
                  "local r = _G[\"__tailremote_wsrule_TAILREMOTE-PRIV-2\"]; "
                  "if r then r:set_enabled(false) end; "
                  "_G[\"__tailremote_wsrule_TAILREMOTE-PRIV-2\"] = hl.workspace_rule({ "
                  "workspace = \"m[TAILREMOTE-PRIV-2]\", layout_opts = { orientation = \"top\", "
                  "direction = \"down\" } })") == 0);

    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "TAILREMOTE-PRIV-2", false) == 0);
    assert(strcmp(buf,
                  "local r = _G[\"__tailremote_wsrule_TAILREMOTE-PRIV-2\"]; "
                  "if r then r:set_enabled(false); "
                  "_G[\"__tailremote_wsrule_TAILREMOTE-PRIV-2\"] = nil end") == 0);

    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "bad\"name", true) == -1);
    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "", true) == -1);
    buf[0] = 'x';
    assert(tr_hypr_workspace_orientation_lua(buf, 8, "TAILREMOTE-PRIV", true) == -1);
    assert(buf[0] == '\0');
    assert(tr_hypr_workspace_orientation_lua(NULL, 0, "TAILREMOTE-PRIV", true) == -1);
}

int main(void) {
    test_parse_workspaces();
    test_parse_monitors();
    test_parse_monitors_focused();
    test_parse_monitors_transform();
    test_workspace_orientation_lua();
    puts("ok");
    return 0;
}
