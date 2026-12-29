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

int main(void) {
    test_parse_workspaces();
    test_parse_monitors();
    test_parse_monitors_focused();
    puts("ok");
    return 0;
}
