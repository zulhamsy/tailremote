# Privacy Per-Monitor Streaming Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** While privacy is active, give every physical monitor its own streamed headless output so the web client can pick one monitor at a time, switch in place, and never see two monitors' workspaces mixed.

**Architecture:** Replace the controller's single privacy headless with an array of per-monitor entries (physical → headless), each holding its own workspaces and Omarchy block. Expose those entries to the client as display rows labelled by the source monitor; map any requested physical id to its headless in the offer / session-display paths. Persist the map in the crash marker so recovery restores each monitor and original workspace id exactly.

**Tech Stack:** C11 (Linux/Hyprland host), existing `tr_privacy` pure controller + fake-ops unit tests, existing TailHTTP status/offer/session handlers, vanilla ES-module web client + `node --test`.

**Spec:** `docs/superpowers/specs/2026-12-29-privacy-per-monitor-stream-design.md`

## Global Constraints

- One monitor per time; never stream two monitors at once.
- Each monitor's workspaces stay on its own headless output — no cross-monitor mixing, including across switches.
- Physical outputs stay covered for the whole session; physical outputs are withheld from `/api/displays` while privacy is active.
- `TAILREMOTE-PRIV` (and `TAILREMOTE-PRIV-<n>` when >1 monitor) remains the streamed output id; the client's display `name` shows the source monitor label, not the internal id.
- On last disconnect: every workspace returns to its original monitor and original id; no renumbering is left behind; headless outputs we created are removed.
- Degrade safely: single monitor behaves as today; plain Hyprland / non-Omarchy streams with keybind integration as a no-op.
- In-place switching, same browser tab — the per-row "open in new tab" link is not offered for privacy-monitor rows.
- Privacy rows carry `privacyMonitor: true` and are excluded from the client's viewer-aspect resize and remove-virtual paths; the host refuses mode changes on a privacy headless.
- Keep `linux/src/host/tr_privacy.c` free of `tr_hypr` / `tr_capture` includes so `test_privacy` still links (only `tr_privacy.c` + `tests/test_privacy.c`).
- C builds with `-Wall -Wextra -Werror`; tests compile with `-UNDEBUG`.
- Host build/test commands (from repo root):
  - Configure once: `cmake -S linux -B linux/build -DCMAKE_BUILD_TYPE=Release`
  - Build a target: `cmake --build linux/build --target <target>`
  - Run C tests: `ctest --test-dir linux/build -R '<name>' --output-on-failure`
  - Run web tests: `node --test tests/*.test.mjs`

## Review Focus

- A physical monitor with **zero workspaces** at activation: it must still get a selectable headless, and activating must not fail or move nothing incorrectly.
- A crash/restart with a **missing or partial marker map**: recovery must discover every `TAILREMOTE-PRIV*` output, restore its work, and never remove an output that still holds workspaces.
- Two privacy headlesses landing in the **same Omarchy block** (or block 0): renumbering must be skipped for the colliding output (ids kept), never creating duplicate workspace ids.
- A client that **selects a privacy headless then POSTs a mode change or DELETE**: the host must refuse it and never resize/remove the streamed headless.
- A workspace **created on a privacy headless during the session**, on a monitor whose original workspaces were all moved: deactivate must sweep it back to *that* monitor and restore recorded original ids.

---

## File Structure

**Host controller (pure, unit-tested)**
- `linux/src/host/tr_privacy.h` — per-monitor struct, moved-record gains `headless`, new API declarations, marker save/load.
- `linux/src/host/tr_privacy.c` — activation loop, per-monitor block adoption, map-based `effective_display`, deactivate/recover loops, marker map I/O.
- `linux/src/tr_hypr.h` / `linux/src/tr_hypr.c` — add `focused` to `tr_hypr_mon_t` and parse it.
- `linux/src/host/tr_privacy_hypr.c` — production ops unchanged in signature (verify it still compiles; no behavioural change needed).
- `linux/tests/test_privacy.c` — extend fake ops for N headlesses; new/updated tests.
- `linux/tests/test_hypr_parse.c` — parse `focused`.

**Host wiring**
- `linux/src/host/tr_host.c` — save marker map after successful activation; load marker map before recovery.
- `linux/src/host/tr_host_internal.h` — declare the new privacy map helpers.
- `linux/src/host/tr_host_status.c` — expose privacy-monitor rows (label, `privacyMonitor`, `primary`), keep user virtuals, exclude physical + `TAILREMOTE`.
- `linux/src/host/tr_host_offer.c` — resolve requested display through the privacy map.
- `linux/src/host/tr_host_sessions.c` — resolve display switch through the map; refuse mode changes on a privacy headless.

**Web client**
- `web/display-switcher.js` — pure predicates: `isPrivacyMonitor`, `canRemoveDisplay`, `canOpenInNewTab`, `canMatchViewerAspect`.
- `web/app.js` — skip viewer-aspect resize for privacy rows.
- `web/panels.js` — hide open-in-new-tab link and remove button for privacy rows; hide mode controls.
- `tests/display-switcher.test.mjs` — new pure tests.

---

### Task 1: Parse the monitor `focused` flag

**Files:**
- Modify: `linux/src/tr_hypr.h`
- Modify: `linux/src/tr_hypr.c`
- Test: `linux/tests/test_hypr_parse.c`

**Interfaces:**
- Produces: `tr_hypr_mon_t` gains `bool focused;` — true when hyprctl reports the monitor focused.

- [ ] **Step 1: Write the failing test** — add to `linux/tests/test_hypr_parse.c`:

```c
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
```
Call `test_parse_monitors_focused();` from `main()`.

- [ ] **Step 2: Run the test and confirm it fails**

Run: `cmake -S linux -B linux/build -DCMAKE_BUILD_TYPE=Release && cmake --build linux/build --target test_hypr_parse && ctest --test-dir linux/build -R '^test_hypr_parse$' --output-on-failure`
Expected: compile fails — `tr_hypr_mon_t` has no member `focused`.

- [ ] **Step 3: Add the field and parse it**

In `linux/src/tr_hypr.h`, add to `tr_hypr_mon_t` (after `active_ws`):

```c
    bool focused;   /* true when hyprctl reports this monitor focused */
```

In `linux/src/tr_hypr.c` inside `tr_hypr_parse_monitors`'s loop (after `active_ws`), add:

```c
        e.focused = tr_jv_bool(tr_jv_get(m, "focused"), false);
```

- [ ] **Step 4: Run the test and confirm it passes**

Run: `cmake --build linux/build --target test_hypr_parse && ctest --test-dir linux/build -R '^test_hypr_parse$' --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/tr_hypr.h linux/src/tr_hypr.c linux/tests/test_hypr_parse.c
git commit -m "host: parse focused flag on hypr monitors"
```

---

### Task 2: Per-monitor privacy state and multi-headless activation

**Files:**
- Modify: `linux/src/host/tr_privacy.h`
- Modify: `linux/src/host/tr_privacy.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Produces:
  - `#define TR_PRIVACY_MAX_MONITORS 8`
  - `#define TR_PRIVACY_HEADLESS_PREFIX "TAILREMOTE-PRIV"`
  - `typedef struct { char physical[64]; char headless[64]; bool headless_created; int headless_block; int width, height, fps; float scale; int active_ws; } tr_privacy_monitor_t;`
  - `tr_privacy_t` gains `tr_privacy_monitor_t monitors[TR_PRIVACY_MAX_MONITORS]; int monitors_n; int primary_index;` and `moved[]` gains `char headless[64];`; the old singular fields `headless`, `target`, `headless_block`, `headless_created` are removed.
  - `const tr_privacy_monitor_t *tr_privacy_primary(const tr_privacy_t *p);` returns `&p->monitors[p->primary_index]` when `primary_index` is valid, else NULL.
  - `int tr_privacy_activate(tr_privacy_t *p, const char *monitor, char warn[], size_t warn_cap);` — `monitor` names the **primary** physical monitor; every non-headless monitor gets its own headless.
  - `int tr_privacy_activate_default(tr_privacy_t *p, char warn[], size_t warn_cap);` — prefers the `focused` non-headless monitor, else the first non-headless monitor.

- [ ] **Step 1: Extend the fake ops** in `linux/tests/test_privacy.c` so N headlesses are distinguishable:

```c
typedef struct { char name[64]; int w, h, fps; float scale; bool created; } g_head_t;
static g_head_t g_heads[16];
static int g_heads_n;

static g_head_t *find_head(const char *name) {
    for (int i = 0; i < g_heads_n; ++i)
        if (strcmp(g_heads[i].name, name) == 0) return &g_heads[i];
    return NULL;
}
```
Change `fake_ensure_headless` to upsert a `g_heads[]` entry named `(name && name[0]) ? name : TR_PRIVACY_HEADLESS_NAME` (keeping the existing `g_headless_w/h/fps/scale` "last created" globals for old tests), `fake_remove_headless` to also increment `g_removed` and record the name, and `reset()` to zero `g_heads_n`. Keep `g_removed_name` = last removed name.

- [ ] **Step 2: Write the failing tests** in `linux/tests/test_privacy.c`:

```c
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
```
Register both in `main()`. Update the existing single-monitor tests that referenced the removed fields (`p.headless`, `p.headless_block`): a single-monitor activation now has `p.monitors_n == 1`, `p.monitors[0].headless == TR_PRIVACY_HEADLESS_NAME`, `p.monitors[0].headless_block`.

- [ ] **Step 3: Run the tests and confirm they fail**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: compile fails on the removed/absent fields.

- [ ] **Step 4: Implement the data model and activation loop**

In `linux/src/host/tr_privacy.h`: add the two defines, `tr_privacy_monitor_t`, the new `tr_privacy_t` fields, and shrink `moved[]` to `{int ws; int orig_id; char from[64]; char headless[64];}`.

In `linux/src/host/tr_privacy.c`:
- Helper `static void privacy_headless_name(int count, int index, char *out, size_t cap)` → `count == 1` gives `TR_PRIVACY_HEADLESS_NAME`; otherwise `snprintf(out, cap, "%s-%d", TR_PRIVACY_HEADLESS_PREFIX, index + 1)`.
- `tr_privacy_primary`: bounds-check `primary_index`.
- Activation: collect indices of non-headless monitors; `primary_index` = index of the `monitor` argument (found among non-headless), else fail "target monitor not found" as today (existing bad-target tests must still pass). For each non-headless monitor (in monitor order) create `privacy_headless_name(count, i, ...)`, record `width/height/fps/scale/active_ws`, then move only that monitor's workspaces (loop `ws[]` where `strcmp(ws[i].monitor, m.name)==0`) onto its headless, recording `moved[].headless`. Adopt block + focus per monitor in Task 4 (for now implement the existing single-headless focus/renumber loop generalized enough to compile and keep `test_renumber_into_headless_block` green, or move focus/renumber into Task 4 — keep this task's tests focused on creation/moves).
- Keep rollback on `ensure_headless`/move failure: undo all moves since activation start, remove every headless this activation created, unblock input, set `active=false`, warn, return non-zero.
- Keep the host compiling after the struct change: update `tr_host_privacy_snapshot` in `linux/src/host/tr_host.c` (~line 411) to read `tr_privacy_primary(&host->privacy)` → `monitors[primary_index].headless` instead of the removed `host->privacy.headless`. Task 6 replaces its call sites with the map helpers.

- [ ] **Step 5: Run the tests and confirm they pass**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/tests/test_privacy.c
git commit -m "privacy: one headless output per physical monitor on activation"
```

---

### Task 3: Map-based selection resolution and primary

**Files:**
- Modify: `linux/src/host/tr_privacy.h`
- Modify: `linux/src/host/tr_privacy.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Produces: `const char *tr_privacy_effective_display(const tr_privacy_t *p, const char *requested);` — when active: a physical name maps to its `monitors[i].headless`; a privacy headless id returns itself; NULL/unknown maps to the primary headless (NULL only if no monitors). Inactive or NULL controller returns `requested` unchanged.

- [ ] **Step 1: Replace `test_effective_display`** in `linux/tests/test_privacy.c`:

```c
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
```

- [ ] **Step 2: Run the test and confirm it fails**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: FAIL (old function returns the single headless / wrong mapping).

- [ ] **Step 3: Implement `tr_privacy_effective_display` and `tr_privacy_primary`**

Rewrite `tr_privacy_effective_display` in `linux/src/host/tr_privacy.c` to iterate `p->monitors[0..monitors_n)` per the interface block (physical match → that headless; headless match → itself; fall through → `tr_privacy_primary(p)` headless; NULL if none). Define `tr_privacy_primary` (declared in Task 2).

- [ ] **Step 4: Run the test and confirm it passes**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/tests/test_privacy.c
git commit -m "privacy: resolve requested display through the per-monitor map"
```

---

### Task 4: Per-headless block adoption, deactivate restore, rollback

**Files:**
- Modify: `linux/src/host/tr_privacy.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Consumes: Task 2's `monitors[]` / `moved[]` and Task 3's map.
- Produces: activation focuses each monitor's `active_ws` on its own headless, then adopts that monitor's moved workspaces into that headless's block (block learned from the placeholder on that headless); deactivate sweeps every headless back and restores original ids; recover handles N outputs.

- [ ] **Step 1: Extend the fakes** in `linux/tests/test_privacy.c`:
  - Replace single `g_placeholder_id` with `int g_placeholders[8]; int g_placeholder_n;` (helper `is_placeholder(id)`).
  - `fake_active_workspace_id(monitor, out)` returns the matching `g_mons[i].active_ws` when non-zero, else `g_active_ws`.
  - `fake_focus_workspace(ws)`: find `ws`'s monitor in `g_ws`, then remove every placeholder entry on that same monitor (not just any placeholder).

- [ ] **Step 2: Write the failing tests**:

```c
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
    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(p.monitors[0].headless_block == 71);
    assert(p.monitors[1].headless_block == 71); /* collision tolerated */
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
```
Register all in `main()`.

- [ ] **Step 3: Run the tests and confirm they fail**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: FAIL (renumber/restore still single-output).

- [ ] **Step 4: Implement per-headless block adoption, restore, and recover**

In `linux/src/host/tr_privacy.c`:
- Activation: per monitor, after its moves, learn `headless_block` from a workspace currently on that headless (`(id-1)/10`), focus `active_ws` on that headless, then adopt only that monitor's moved workspaces into its block (`slot = (orig-1)%10; target = block*10+slot+1`). If the block is 0, skip renumber (keep ids). If two monitors learn the same non-zero block, only the first renumbers; later colliders keep ids (log a warning to stderr).
- `deactivate`: iterate `monitors[]`; for each, sweep workspaces currently on that headless back to the recorded `from` (else that monitor's `physical`), renumber back to `orig_id`; remove the headless if `headless_created`. Aggregate failures (non-zero) and keep outputs that still hold work.
- `recover`: discover **all** monitors whose name starts with `TR_PRIVACY_HEADLESS_PREFIX` (excluding `exclude_name`); for each, sweep back (using loaded `moved[]`/`monitors[]` when present, else the first non-headless monitor), remove ours. Update existing `test_recover_*` (single-headless behavior still holds since `TAILREMOTE-PRIV` matches the prefix).

- [ ] **Step 5: Run the tests and confirm they pass**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add linux/src/host/tr_privacy.c linux/tests/test_privacy.c
git commit -m "privacy: per-headless block adoption, restore and rollback"
```

---

### Task 5: Crash marker map and recovery

**Files:**
- Modify: `linux/src/host/tr_privacy.h`
- Modify: `linux/src/host/tr_privacy.c`
- Modify: `linux/src/host/tr_host.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Produces:
  - `int tr_privacy_marker_save(const char *path, const tr_privacy_t *p);` — writes a plain-text map (controller stays dependency-free): header `v1`, per monitor `mon <physical> <headless> <created 0|1> <block> <w> <h> <fps> <scale_milli> <active_ws>`, per move `mov <ws> <orig_id> <from> <headless>`.
  - `int tr_privacy_marker_load(const char *path, tr_privacy_t *p);` — fills `monitors[]/monitors_n/moved[]/moved_n/primary_index`; returns non-zero on missing/malformed file.
  - `tr_privacy_recover` first uses in-memory history; when absent it falls back to prefix discovery and first non-headless monitor.

- [ ] **Step 1: Write the failing tests**:

```c
static void test_marker_map_round_trip(void) {
    char tmpl[] = "/tmp/tr_privacy_mapXXXXXX";
    char *dir = mkdtemp(tmpl); assert(dir);
    char path[256]; snprintf(path, sizeof path, "%s/privacy-active", dir);

    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("DP-2", false, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(2, "eDP-1"); add_ws(3, "DP-2");
    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    char warn[160] = {0};
    assert(tr_privacy_activate_default(&p, warn, sizeof warn) == 0);
    assert(tr_privacy_marker_save(path, &p) == 0);

    tr_privacy_t restored; tr_privacy_init(&restored, &fake_ops);
    assert(tr_privacy_marker_load(path, &restored) == 0);
    assert(restored.monitors_n == 2);
    assert(strcmp(restored.monitors[0].physical, "eDP-1") == 0);
    assert(strcmp(restored.monitors[1].headless, "TAILREMOTE-PRIV-2") == 0);
    assert(restored.moved_n == 2);
    remove(path); rmdir(dir);
}

/* missing marker: fall back to prefix discovery, sweep every privacy headless */
static void test_recover_all_prefix_headlesses(void) {
    reset();
    add_mon("eDP-1", false, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-1", true, 1920, 1080, "1920x1080@60", 1, 1);
    add_mon("TAILREMOTE-PRIV-2", true, 2560, 1440, "2560x1440@60", 1, 1);
    add_ws(4, "TAILREMOTE-PRIV-1"); add_ws(5, "TAILREMOTE-PRIV-2");
    tr_privacy_t p; tr_privacy_init(&p, &fake_ops);
    assert(tr_privacy_recover(&p, "TAILREMOTE") == 0);
    assert(g_removed == 2);
    for (int i=0;i<g_ws_n;++i) assert(strcmp(g_ws[i].monitor, "eDP-1") == 0);
}
```
Also update `test_marker` (unchanged expectations for `set`/`present`) and note `test_recover_excludes_host_headless` must still pass with prefix discovery.

- [ ] **Step 2: Run the tests and confirm they fail**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Expected: FAIL (marker save/load not defined).

- [ ] **Step 3: Implement marker save/load and host wiring**

- `linux/src/host/tr_privacy.c`: implement `tr_privacy_marker_save`/`tr_privacy_marker_load` with stdio (`fopen`/`fprintf`/`fgets`+`sscanf`), no new includes beyond stdio/stdlib/string. Also default `tr_privacy_init` sets `primary_index = -1`.
- `linux/src/host/tr_host.c`:
  - after a successful `tr_privacy_activate_default` (line ~304), call `tr_privacy_marker_save(mpath, &host->privacy)` (compute `mpath` via `host_privacy_marker_path`); on failure keep going (best effort, log).
  - in the recovery block (lines ~909–924), when the marker is present, call `tr_privacy_marker_load(mpath, &host->privacy)` before `tr_privacy_recover` (ignore load failure → falls back to prefix discovery).

- [ ] **Step 4: Run the tests and confirm they pass**

Run: `cmake --build linux/build --target test_privacy && ctest --test-dir linux/build -R '^test_privacy$' --output-on-failure`
Then build the host: `cmake --build linux/build --target tailremote`
Expected: PASS and host compiles.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/src/host/tr_host.c linux/tests/test_privacy.c
git commit -m "privacy: persist per-monitor map in the crash marker and recover all outputs"
```

---

### Task 6: Host status, offer, and session-display wiring

**Files:**
- Modify: `linux/src/host/tr_host_internal.h`
- Modify: `linux/src/host/tr_host_status.c`
- Modify: `linux/src/host/tr_host_offer.c`
- Modify: `linux/src/host/tr_host_sessions.c`
- Modify: `linux/src/host/tr_host.c`

**Interfaces:**
- Produces (declare in `tr_host_internal.h`, implement in `tr_host.c`):
  - `bool tr_host_privacy_effective_display(tr_host_t *host, const char *requested, char *out, size_t cap);` — under `privacy_mu`, resolves via `tr_privacy_effective_display`; false when inactive.
  - `int tr_host_privacy_monitors(tr_host_t *host, tr_privacy_monitor_t *out, int cap, int *primary_index);` — copies `host->privacy.monitors` under `privacy_mu`; returns count (0 when inactive).
  - `bool tr_host_privacy_is_headless(tr_host_t *host, const char *id);` — true when `id` equals any `monitors[i].headless` while active.
  - `void tr_host_write_privacy_display_json(tr_jb_t *jb, const tr_display_t *d, const char *label, bool primary);` in `tr_host_status.c` — emits the display object with `name = label`, `isVirtual = true`, `primary = primary`, and `privacyMonitor = true`.
- Consumes: Task 3's map via `tr_privacy_effective_display`, Task 2's `monitors[]`.

- [ ] **Step 1: Replace the single-headless redirect** in `tr_host_offer.c` (~lines 266–292) and `tr_host_sessions.c` (~lines 319–327) with:

```c
char privacy_disp[64] = {0};
if (tr_host_privacy_effective_display(host, display_id, privacy_disp, sizeof privacy_disp)) {
    display_id = privacy_disp; /* or copy into the local buffer */
}
```
Keep the existing "display exists" check that follows.

- [ ] **Step 2: Expose privacy-monitor rows** in `build_status_json` (`tr_host_status.c` ~lines 97–106):
  - Read `tr_host_privacy_monitors(host, pms, TR_PRIVACY_MAX_MONITORS, &primary_idx)`.
  - If count > 0: for each entry find the matching `displays[]` entry by `m.headless` (dimensions/refresh/scale) and the source label from the `displays[]` entry whose `id == m.physical` (use its `name`, fallback `m.physical`); emit via `tr_host_write_privacy_display_json`. Track emitted privacy headless ids.
  - Then emit any remaining `displays[i]` that is `headless` (user virtuals) except a privacy headless or the host capture headless id `TAILREMOTE`.
  - If privacy is inactive: keep today's loop over all `displays[i]`.

- [ ] **Step 3: Refuse mode changes on a privacy headless** in `tr_host_sessions.c` (`/api/displays/{id}/mode` handler, ~line 556): before `apply_virtual_display_request`, add:

```c
if (tr_host_privacy_is_headless(host, disp_id)) {
    tailhttp_send_error(conn, 409, "Display is in use by privacy.", NULL, false);
    return;
}
```
Keep the existing DELETE guard (it already refuses the single headless); update it to use `tr_host_privacy_is_headless(host, id)`.

- [ ] **Step 4: Build and run the host test suite**

Run: `cmake --build linux/build --target tailremote && ctest --test-dir linux/build --output-on-failure`
Expected: build succeeds; all C tests PASS. (These handlers have no unit harness; this is the compile + regression gate. Manual Hyprland verification is the final task.)

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_host_internal.h linux/src/host/tr_host_status.c linux/src/host/tr_host_offer.c linux/src/host/tr_host_sessions.c linux/src/host/tr_host.c
git commit -m "host: expose per-monitor privacy displays and route selection through the map"
```

---

### Task 7: Web client privacy-row behaviour

**Files:**
- Modify: `web/display-switcher.js`
- Modify: `web/app.js`
- Modify: `web/panels.js`
- Test: `tests/display-switcher.test.mjs` (new)

**Interfaces:**
- Produces (exported from `web/display-switcher.js`):
  - `export function isPrivacyMonitor(display)` → `Boolean(display?.privacyMonitor)`
  - `export function canRemoveDisplay(display)` → `Boolean(display?.isVirtual) && !isPrivacyMonitor(display)`
  - `export function canOpenInNewTab(display)` → `!isPrivacyMonitor(display)`
  - `export function canMatchViewerAspect(display)` → `Boolean(display?.isVirtual) && !isPrivacyMonitor(display)`

- [ ] **Step 1: Write the failing test** in `tests/display-switcher.test.mjs`:

```js
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  isPrivacyMonitor, canRemoveDisplay, canOpenInNewTab, canMatchViewerAspect, shouldShowInlineSwitcher,
} from '../web/display-switcher.js';

test('privacy monitor rows are not removable, not new-tab, not aspect-matched', () => {
  const mon = { id: 'TAILREMOTE-PRIV-1', isVirtual: true, privacyMonitor: true };
  assert.equal(isPrivacyMonitor(mon), true);
  assert.equal(canRemoveDisplay(mon), false);
  assert.equal(canOpenInNewTab(mon), false);
  assert.equal(canMatchViewerAspect(mon), false);
});

test('user virtual rows keep their existing affordances', () => {
  const v = { id: 'VIRTUAL-1', isVirtual: true };
  assert.equal(canRemoveDisplay(v), true);
  assert.equal(canOpenInNewTab(v), true);
  assert.equal(canMatchViewerAspect(v), true);
});

test('two privacy displays still show the inline switcher', () => {
  const displays = [
    { id: 'TAILREMOTE-PRIV-1', privacyMonitor: true },
    { id: 'TAILREMOTE-PRIV-2', privacyMonitor: true },
  ];
  assert.equal(shouldShowInlineSwitcher(displays, false), true);
});
```

- [ ] **Step 2: Run the test and confirm it fails**

Run: `node --test tests/display-switcher.test.mjs`
Expected: FAIL (exports not defined).

- [ ] **Step 3: Implement the predicates** in `web/display-switcher.js`:

```js
export function isPrivacyMonitor(display) {
  return Boolean(display?.privacyMonitor);
}
export function canRemoveDisplay(display) {
  return Boolean(display?.isVirtual) && !isPrivacyMonitor(display);
}
export function canOpenInNewTab(display) {
  return !isPrivacyMonitor(display);
}
export function canMatchViewerAspect(display) {
  return Boolean(display?.isVirtual) && !isPrivacyMonitor(display);
}
```

- [ ] **Step 4: Wire them into the client**
  - `web/app.js` `selectDisplay`: change the virtual-resize condition
    `if (next.isVirtual && matchViewer && !phoneViewer)` to
    `if (canMatchViewerAspect(next) && matchViewer && !phoneViewer)` (import `canMatchViewerAspect` from `./display-switcher.js`).
  - `web/panels.js`:
    - import `canRemoveDisplay`, `canOpenInNewTab` from `./display-switcher.js`;
    - remove button: `if (d.isVirtual)` → `if (canRemoveDisplay(d))`;
    - new-tab link block (lines ~263–270): wrap so it is only appended when `canOpenInNewTab(d)`;
    - `showModes` condition: also require `!isPrivacyMonitor(getDisplay())` so mode controls are hidden for privacy rows.

- [ ] **Step 5: Run all web tests and confirm they pass**

Run: `node --test tests/*.test.mjs`
Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add web/display-switcher.js web/app.js web/panels.js tests/display-switcher.test.mjs
git commit -m "web: treat privacy monitor rows as fixed, in-place displays"
```

---

### Task 8: Manual two-monitor Hyprland verification

**Files:** none (verification only).

- [ ] **Step 1: Build and restart the host** with two physical monitors and `privacyHidePhysical` on.
- [ ] **Step 2: Connect the web client** and confirm the switcher shows two monitor entries labelled by the physical monitors (not `-PRIV`), and the initial view is the focused source monitor.
- [ ] **Step 3: Switch monitor → the option toggles and the stream stays in the same tab** (no new tab), showing only that monitor's workspaces.
- [ ] **Step 4: Confirm no mixing** — workspaces from monitor 1 never appear when monitor 2 is selected (`grim -o TAILREMOTE-PRIV-1` vs `-2` show their own sets).
- [ ] **Step 5: Disconnect** and confirm every workspace is back on its original monitor with its original id (`hyprctl -j workspaces`), and both privacy headless outputs are gone (`hyprctl -j monitors`).
- [ ] **Step 6: Crash test** — kill the host mid-session while privacy is active, restart, confirm recovery restores both monitors and removes all `TAILREMOTE-PRIV*` outputs with no work stranded.

---

## Self-Review

- **Spec coverage:** per-monitor data model + activation (Task 2), display exposure & selection mapping (Tasks 3, 6), per-headless blocks/restore/rollback (Task 4), crash marker map + recovery (Task 5), host redirect + mode guard (Task 6), client in-place/no-new-tab + no resize/remove (Task 7), manual two-monitor verification (Task 8). All spec sections map to a task.
- **Type consistency:** `tr_privacy_monitor_t` fields (`physical`, `headless`, `headless_created`, `headless_block`, `width`, `height`, `fps`, `scale`, `active_ws`) used identically in Tasks 2–6; `tr_privacy_effective_display`, `tr_privacy_primary`, `tr_host_privacy_*` signatures repeated verbatim where consumed; client predicate names match across `display-switcher.js`, `app.js`, `panels.js`, tests.
- **Review Focus coverage:** zero-workspace monitor (Task 2), missing/partial marker recovery (Task 4/5), block collision (Task 4), client mode/delete on privacy headless (Task 6 guard + Task 7 predicate test), new work on a privacy headless (Task 4).
- **Proportion:** steps give signatures, exact test assertions, and commands; implementation bodies are left to the implementer except the map/redirect snippets that fix the contract.
