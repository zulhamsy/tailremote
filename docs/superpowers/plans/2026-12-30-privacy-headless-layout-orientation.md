# Privacy Headless Layout Orientation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make privacy headless outputs on portrait monitors use the same vertical workspace layout orientation as the source physical monitor.

**Architecture:** Add a pure Lua-expression builder for a per-headless Hyprland workspace rule, then wire an optional orientation callback through the pure privacy controller so activation applies it before moving workspaces and rollback/deactivate/recovery clear it.

**Tech Stack:** C11, Hyprland Lua workspace rules via `hyprctl eval`, existing `tr_privacy` fake-ops unit tests, CTest.

**Spec:** `docs/superpowers/specs/2026-12-30-privacy-headless-layout-orientation-design.md`

## Global Constraints

- Portrait is determined from effective source dimensions: `height > width`.
- Vertical rule: `hl.workspace_rule` for `m[<headless>]` with `orientation = "top"`, `direction = "down"`.
- Track created rule handles in `_G["__tailremote_wsrule_<headless>"]`; clear by calling `set_enabled(false)` and removing the global.
- Orientation failures are best-effort: log in controller, never fail activation/deactivate/recover.
- Keep `tr_privacy.c` free of `tr_hypr` / `tr_capture` includes.
- Build/test from repo root:
  - `cmake --build linux/build --target <target>`
  - `ctest --test-dir linux/build -R '<name>' --output-on-failure`
  - `node --test tests/*.test.mjs`

## Review Focus

- A monitor rotated 90/270 (effective portrait pixels) gets the vertical rule on its own per-monitor headless; a landscape monitor clears any stale rule and gets none.
- Rollback after a later failure clears orientation rules for every headless created so far.
- Recovery of a stranded privacy headless (`TAILREMOTE-PRIV-*`) clears its orientation rule after successful sweep/removal.
- A compositor failure applying/clearing the orientation rule does not abort privacy activation, restore, or workspace movement.
- Lua helper rejects unsafe/invalid monitor names and too-small buffers.

---

## File Structure

- `linux/src/tr_hypr.h` / `linux/src/tr_hypr.c` — pure Lua chunk builder for the orientation rule.
- `linux/tests/test_hypr_parse.c` — tests for the Lua chunk builder.
- `linux/src/host/tr_privacy.h` — optional `set_headless_orientation` op field.
- `linux/src/host/tr_privacy.c` — apply/clear calls in activate, rollback, deactivate, recover.
- `linux/src/host/tr_privacy_hypr.c` — production op invoking `tr_hypr_run_eval`.
- `linux/tests/test_privacy.c` — fake op and controller tests.

---

### Task 1: Hyprland Lua chunk builder for workspace orientation rule

**Files:**
- Modify: `linux/src/tr_hypr.h`
- Modify: `linux/src/tr_hypr.c`
- Test: `linux/tests/test_hypr_parse.c`

**Interfaces:**
- Produces: `int tr_hypr_workspace_orientation_lua(char *out, size_t cap, const char *monitor, bool vertical);`
  - Returns `0` on success, `-1` on invalid/NULL args, monitor name outside `[A-Za-z0-9_-]`, or insufficient buffer.
  - `vertical == true`: writes a Lua chunk storing the returned workspace rule handle in `_G["__tailremote_wsrule_<monitor>"]` with `orientation = "top"`, `direction = "down"`.
  - `vertical == false`: writes a Lua chunk disabling that stored handle and clearing the global.

- [ ] **Step 1: Write the failing test** in `linux/tests/test_hypr_parse.c`:

```c
static void test_workspace_orientation_lua(void) {
    char buf[512];
    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "TAILREMOTE-PRIV-2", true) == 0);
    assert(strstr(buf, "_G[\"__tailremote_wsrule_TAILREMOTE-PRIV-2\"]") != NULL);
    assert(strstr(buf, "workspace = \"m[TAILREMOTE-PRIV-2]\"") != NULL);
    assert(strstr(buf, "orientation = \"top\"") != NULL);
    assert(strstr(buf, "direction = \"down\"") != NULL);

    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "TAILREMOTE-PRIV-2", false) == 0);
    assert(strstr(buf, ":set_enabled(false)") != NULL);
    assert(strstr(buf, "__tailremote_wsrule_TAILREMOTE-PRIV-2") != NULL);
    assert(strstr(buf, "orientation") == NULL);

    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "bad\"name", true) == -1);
    assert(tr_hypr_workspace_orientation_lua(buf, sizeof(buf), "", true) == -1);
    assert(tr_hypr_workspace_orientation_lua(buf, 8, "TAILREMOTE-PRIV", true) == -1);
    assert(tr_hypr_workspace_orientation_lua(NULL, 0, "TAILREMOTE-PRIV", true) == -1);
}
```

Call `test_workspace_orientation_lua();` from `main()`.

- [ ] **Step 2: Run test to verify it fails**

Run: `cmake --build linux/build --target test_hypr_parse && ./linux/build/test_hypr_parse`
Expected: compile failure / missing `tr_hypr_workspace_orientation_lua`.

- [ ] **Step 3: Implement `tr_hypr_workspace_orientation_lua`** in `linux/src/tr_hypr.c` and declare it in `linux/src/tr_hypr.h`.

Implementation detail: validate every monitor character is ASCII alnum, `-`, or `_`; build with `snprintf`; return `-1` if `snprintf` truncates. Vertical chunk:
`_G["__tailremote_wsrule_%s"] = hl.workspace_rule({ workspace = "m[%s]", layout_opts = { orientation = "top", direction = "down" } })`.
Clear chunk:
`local r = _G["__tailremote_wsrule_%s"]; if r then r:set_enabled(false); _G["__tailremote_wsrule_%s"] = nil end`.

- [ ] **Step 4: Run test to verify it passes**

Run: `cmake --build linux/build --target test_hypr_parse && ./linux/build/test_hypr_parse`
Expected: `ok` and exit 0.

- [ ] **Step 5: Commit**

```bash
git add linux/src/tr_hypr.h linux/src/tr_hypr.c linux/tests/test_hypr_parse.c
git commit -m "hypr: build workspace orientation Lua chunks for privacy headlesses"
```

---

### Task 2: Privacy controller orientation hook + production wiring

**Files:**
- Modify: `linux/src/host/tr_privacy.h`
- Modify: `linux/src/host/tr_privacy.c`
- Modify: `linux/src/host/tr_privacy_hypr.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Consumes: `tr_hypr_workspace_orientation_lua` (Task 1).
- Produces: `tr_privacy_ops_t` gains optional trailing field `int (*set_headless_orientation)(const char *headless, bool vertical);`.

- [ ] **Step 1: Add the optional op field and test fake**

Add the field to `tr_privacy_ops_t` and `NULL`/`ops_set_headless_orientation` to the production initializer so the tree builds. In `linux/tests/test_privacy.c` add fake recording state reset in `reset()`:

```c
static int g_orient_n;
static char g_orient_name[16][64];
static bool g_orient_vertical[16];
static int g_orient_rc;

static int fake_set_headless_orientation(const char *headless, bool vertical) {
    if (g_orient_n < 16) {
        snprintf(g_orient_name[g_orient_n], sizeof(g_orient_name[0]), "%s",
                 headless ? headless : "");
        g_orient_vertical[g_orient_n] = vertical;
        g_orient_n++;
    }
    return g_orient_rc;
}
```

Append it to `fake_ops`.

- [ ] **Step 2: Write failing controller tests** in `linux/tests/test_privacy.c`:

```c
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
```

Call all three from `main()`.

- [ ] **Step 3: Run tests to verify failure**

Run: `cmake --build linux/build --target test_privacy && ./linux/build/test_privacy`
Expected: assertions fail because controller never calls `set_headless_orientation`.

- [ ] **Step 4: Implement controller calls** in `linux/src/host/tr_privacy.c`:

- In `tr_privacy_activate` loop after `ensure_headless` succeeds and before later workspace listing/moves:
  `bool vertical = pm->height > pm->width;`
  call `set_headless_orientation(pm->headless, vertical)` if non-NULL; on non-zero log to stderr and continue.
- In `rollback_activation`, for each monitor entry with non-empty `headless`, call `set_headless_orientation(headless, false)` before removing the headless.
- In `tr_privacy_deactivate`, after a headless's sweep succeeds and its removal (if owned) succeeds, call `set_headless_orientation(headless, false)`. If sweep/removal fails, leave the rule in place.
- In `tr_privacy_recover`, after a stranded headless's sweep and removal succeed, call `set_headless_orientation(heads[i], false)`. If sweep/removal fails, leave the rule.

- [ ] **Step 5: Run controller tests to verify pass**

Run: `cmake --build linux/build --target test_privacy && ./linux/build/test_privacy`
Expected: `ok` and exit 0.

- [ ] **Step 6: Wire production op** in `linux/src/host/tr_privacy_hypr.c`:

```c
static int ops_set_headless_orientation(const char *headless, bool vertical) {
    char expr[512];
    if (tr_hypr_workspace_orientation_lua(expr, sizeof(expr), headless, vertical) != 0) {
        return -1;
    }
    return tr_hypr_run_eval(expr, NULL, NULL);
}
```

Add it to `tr_privacy_hypr_ops` initializer (trailing field).

- [ ] **Step 7: Full verification**

Run:
`cmake --build linux/build --parallel $(nproc) && ctest --test-dir linux/build --output-on-failure && node --test tests/*.test.mjs && git diff --check`
Expected: build exit 0; all tests pass (known unrelated flaky `test_mdns` may fail at `linux/tests/test_mdns.c:100`; report it explicitly); web 45/45; diff check clean.

- [ ] **Step 8: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/src/host/tr_privacy_hypr.c linux/tests/test_privacy.c
git commit -m "privacy: apply portrait workspace orientation to privacy headless outputs"
```
