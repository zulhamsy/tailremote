# Physical Display Privacy Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** When a remote client connects to the Linux host (Hyprland), move the
host's working workspaces onto a headless output that is streamed to the client,
and hide the physical monitor behind an opaque privacy surface, restoring
everything when the last session ends.

**Architecture:** A new `tr_privacy` controller owns the lifecycle. It talks to
Hyprland through a thin `tr_hypr` command helper and to the existing capture
layer (`tr_capture_ensure_headless` / `tr_capture_list_displays`). The controller
is injected with an `ops` vtable so its state machine is unit-testable without a
compositor. Host wiring calls `activate` when the first session is published in
the offer path and `deactivate` when the last session is reaped.

**Tech Stack:** C11, POSIX/pthreads, Hyprland 0.57 Lua control surface
(`hyprctl eval` with `hl.monitor(...)` / `hl.dispatch(hl.dsp...)`), the repo's
`tr_json` parser, CMake + Ninja, `ctest` C contract tests.

**Spec:** docs/superpowers/specs/2026-12-22-physical-display-privacy-design.md

## Global Constraints

- Opt-in, **default off**.
- **Linux / Hyprland first.** Do not add macOS/Windows code.
- **Never disable the physical output** (`hl.monitor({disabled=true})`).
- **Never** power the physical output off with DPMS; `tr_capture_wake_dpms`
  (`linux/src/capture/tr_capture_displays.c:554`) wakes all monitors.
- **Privacy is authoritative:** while active, physical outputs are withheld from
  the display list and client display requests are redirected to the headless
  output.
- **Failure handling: rollback + continue + warn.** Never refuse the connection.
- Trigger activation in the **offer / session-publish path, before capture
  starts**; release on the **last session teardown/reap**, not a transient RTC
  disconnect.
- The headless output must be created at the **source monitor's current mode +
  scale**.
- On release, move **every** workspace currently on the headless output back —
  including workspaces created during the session.
- The privacy surface is **opaque, full-coverage, drawn above `tr_panel`**.
- Settings persist with the existing `tr_settings` mechanism.

## Review Focus

The spec implies these inputs but no task above exercises them; each gets a test
in its owning task. Most likely to bite a user first:

1. **Client selects a physical display while privacy is active** — it must be
   redirected to the headless output, not honoured.
2. **Work created during the session** (new windows/workspaces that land on the
   headless output) — must move back on release, not strand.
3. **Host crash/restart mid-session** — physical display must be restored on next
   start.
4. **Multiple physical monitors** — every physical output is hidden; restore puts
   each workspace back to the monitor it came from.
5. **Partial failure** (headless create fails, or a move fails midway) — roll back
   the moves already done and leave the session usable with a warning.

---

## File Structure

- `linux/src/host/tr_privacy.h` / `tr_privacy.c` — controller: activate/deactivate/
  recover, snapshot/restore, rollback. Owns the `ops` vtable type.
- `linux/src/tr_hypr.h` / `tr_hypr.c` — Hyprland command + query helpers
  (`tr_hypr_run_eval`, `tr_hypr_list_workspaces`, `tr_hypr_list_monitors`,
  `tr_hypr_move_workspace`, `tr_hypr_monitor_mode`). Wraps `run_hyprctl`-equivalent
  exec so `tr_privacy` stays declarative.
- `linux/src/tr_settings.h` / `tr_settings.c` — add the `privacyHidePhysical` flag.
- `linux/src/host/tr_host_internal.h` / `tr_host.c` — add a `tr_privacy_t` member,
  init/destroy, recovery on start, release hook in the reaper.
- `linux/src/host/tr_host_offer.c` — activate on publish; authoritative display
  check.
- `linux/src/host/tr_host_sessions.c` — filter `/api/displays`.
- `linux/tests/test_privacy.c` — controller state machine with fake ops.
- `linux/tests/test_hypr_parse.c` — Hyprland JSON parsing.
- `linux/tests/test_settings_privacy.c` — settings round-trip.
- `linux/CMakeLists.txt` — register the three test executables.

---

### Task 1: Settings flag `privacyHidePhysical`

**Files:**
- Modify: `linux/src/tr_settings.h`, `linux/src/tr_settings.c`
- Test: `linux/tests/test_settings_privacy.c`
- Modify: `linux/CMakeLists.txt` (register test)

**Interfaces:**
- Consumes: existing `read_settings_doc()` and `write_settings_state_locked()` in
  `tr_settings.c`.
- Produces:
  - `bool tr_settings_load_privacy_hide_physical(void);`
  - `bool tr_settings_save_privacy_hide_physical(bool on);`

- [ ] **Step 1: Write the failing test**

```c
/* linux/tests/test_settings_privacy.c */
#include "tr_settings.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char dir[] = "/tmp/tr-settings-privacy-XXXXXX";
    assert(mkdtemp(dir));
    setenv("XDG_CONFIG_HOME", dir, 1); /* match tr_settings_config_dir() */
    assert(tr_settings_load_privacy_hide_physical() == false); /* default off */
    assert(tr_settings_save_privacy_hide_physical(true));
    assert(tr_settings_load_privacy_hide_physical() == true);
    assert(tr_settings_save_privacy_hide_physical(false));
    assert(tr_settings_load_privacy_hide_physical() == false);
    puts("ok");
    return 0;
}
```

- [ ] **Step 2: Run test to verify it fails**

Run: `cmake --build linux/build --target test_settings_privacy` after adding the
target; or `gcc -Ilinux/src linux/tests/test_settings_privacy.c linux/src/tr_settings.c ... `
Expected: FAIL — undefined reference to `tr_settings_load_privacy_hide_physical`.

- [ ] **Step 3: Implement**

Model on `tr_settings_load_share_tab_is_direct` /
`tr_settings_save_share_tab_is_direct` (`tr_settings.c:341`, `:458`). Add a
`parse_privacy_hide_physical_from_doc(const tr_jv_t *)` that reads the bool key
`"privacyHidePhysical"` (absent → `false`). Extend `write_settings_state_locked`
to take the flag and emit `tr_jb_kv_bool(&jb, "privacyHidePhysical", ...)`, and
update its existing callers to pass the loaded value.

- [ ] **Step 4: Run to verify it passes**

Run the test binary. Expected: prints `ok`, exit 0.

- [ ] **Step 5: Commit**

```bash
git add linux/src/tr_settings.h linux/src/tr_settings.c linux/tests/test_settings_privacy.c linux/CMakeLists.txt
git commit -m "add privacyHidePhysical setting"
```

---

### Task 2: `tr_hypr` Hyprland query/command helper

**Files:**
- Create: `linux/src/tr_hypr.h`, `linux/src/tr_hypr.c`
- Test: `linux/tests/test_hypr_parse.c`
- Modify: `linux/CMakeLists.txt`

**Interfaces:**
- Consumes: `tr_json` (`tr_json_parse`, `tr_jv_*`).
- Produces:
  - `int tr_hypr_run_eval(const char *lua_expr, char **out, size_t *out_len);`
  - `typedef struct { int id; char monitor[64]; } tr_hypr_ws_t;`
  - `int tr_hypr_parse_workspaces(const char *json, size_t len, tr_hypr_ws_t *out, int cap);`
  - `typedef struct { char name[64]; bool headless; int width, height, scale_num, scale_den; char mode[32]; } tr_hypr_mon_t;`
  - `int tr_hypr_parse_monitors(const char *json, size_t len, tr_hypr_mon_t *out, int cap);`
  - `int tr_hypr_move_workspace(int ws_id, const char *monitor);`
  - `int tr_hypr_monitor_mode(const char *monitor, tr_hypr_mon_t *out);`

- [ ] **Step 1: Write failing parser tests**

```c
/* linux/tests/test_hypr_parse.c */
#include "tr_hypr.h"
#include <assert.h>
#include <string.h>

int main(void) {
    const char *ws = "[{\"id\":2,\"monitor\":\"eDP-1\",\"windows\":1},"
                     "{\"id\":131,\"monitor\":\"TAILREMOTE\",\"windows\":0}]";
    tr_hypr_ws_t w[8];
    int n = tr_hypr_parse_workspaces(ws, strlen(ws), w, 8);
    assert(n == 2);
    assert(w[0].id == 2 && strcmp(w[0].monitor, "eDP-1") == 0);
    assert(w[1].id == 131 && strcmp(w[1].monitor, "TAILREMOTE") == 0);

    const char *mon = "[{\"name\":\"eDP-1\",\"width\":1920,\"height\":1080,"
                      "\"refreshRate\":59.999,\"scale\":1.25,\"disabled\":false},"
                      "{\"name\":\"TAILREMOTE\",\"width\":1920,\"height\":1080,"
                      "\"scale\":1.0}]";
    tr_hypr_mon_t m[8];
    int mn = tr_hypr_parse_monitors(mon, strlen(mon), m, 8);
    assert(mn == 2);
    assert(strcmp(m[0].name, "eDP-1") == 0);
    assert(strstr(m[0].mode, "1920x1080") == m[0].mode);
    puts("ok");
    return 0;
}
```

- [ ] **Step 2: Run to verify it fails** — FAIL, symbols undefined.

- [ ] **Step 3: Implement**

`tr_hypr_run_eval` execs `hyprctl eval <expr>` (reuse the exec pattern of the
static `run_hyprctl` in `tr_capture_displays.c`; move that helper into `tr_hypr.c`
as the shared implementation and have capture call it, or duplicate the small
`posix_spawn`/pipe loop). `tr_hypr_parse_*` walk the `tr_json` tree and fill the
arrays, clamping to `cap`. `tr_hypr_move_workspace` builds
`hl.dispatch(hl.dsp.workspace.move({ workspace = <id>, monitor = "<mon>" }))` and
calls `tr_hypr_run_eval`. `tr_hypr_monitor_mode` parses `hyprctl -j monitors` and
picks the entry whose `name` matches.

- [ ] **Step 4: Run to verify it passes** — PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/tr_hypr.h linux/src/tr_hypr.c linux/tests/test_hypr_parse.c linux/CMakeLists.txt
git commit -m "add tr_hypr Hyprland query/command helper"
```

---

### Task 3: `tr_privacy` controller with injected ops

**Files:**
- Create: `linux/src/host/tr_privacy.h`, `linux/src/host/tr_privacy.c`
- Test: `linux/tests/test_privacy.c`
- Modify: `linux/CMakeLists.txt`

**Interfaces:**
- Produces:
  - `typedef struct { int (*list_monitors)(tr_hypr_mon_t*,int); int (*list_workspaces)(tr_hypr_ws_t*,int); int (*ensure_headless)(const char *mon,int w,int h,int fps,double scale); int (*remove_headless)(const char *mon); int (*move_workspace)(int ws,const char *mon); } tr_privacy_ops_t;`
  - `typedef struct tr_privacy { bool active; char headless[64]; struct { int ws; char from[64]; } moved[64]; int moved_n; } tr_privacy_t;`
  - `void tr_privacy_init(tr_privacy_t *p, const tr_privacy_ops_t *ops);`
  - `int tr_privacy_activate(tr_privacy_t *p, const char *monitor, char *warn, size_t warn_cap);`
  - `void tr_privacy_deactivate(tr_privacy_t *p);`
  - `int tr_privacy_activate_default(tr_privacy_t *p, char *warn, size_t warn_cap);` (finds the focused physical monitor itself)
  - `void tr_privacy_recover(tr_privacy_t *p);`
  - `bool tr_privacy_is_active(const tr_privacy_t *p);`

- [ ] **Step 1: Write failing tests** (`test_privacy.c`, fake ops in-file):

```c
/* activate: creates headless at the source mode, moves the physical workspaces,
   records them; deactivate moves them back and removes headless. */
static tr_hypr_mon_t g_mons[2]; static tr_hypr_ws_t g_ws[3];
static int g_moved[8]; static int g_moved_n; static int g_headless_w, g_headless_h;
/* ...fake impls... */
int main(void){
  tr_privacy_t p; tr_privacy_init(&p,&fake_ops);
  char warn[160]={0};
  assert(tr_privacy_activate_default(&p,warn,sizeof warn)==0);
  assert(tr_privacy_is_active(&p));
  assert(g_headless_w==1920 && g_headless_h==1080);
  assert(g_moved_n==1 && g_moved[0]==2);          /* ws 2 moved */
  tr_privacy_deactivate(&p);
  assert(!tr_privacy_is_active(&p));
  assert(g_moved_n==2 && g_moved[1]==2);          /* moved back */
}
```

Plus: a **redirect** test (activating twice is idempotent), a **new-workspace**
test (a workspace that appears on the headless during the session is moved back on
deactivate), a **rollback** test (ops `ensure_headless` fails → returns non-zero,
no workspace left moved, `active==false`, `warn` non-empty), and a **recover**
test (marks active, then `recover` moves back and clears).

- [ ] **Step 2: Run to verify it fails** — FAIL, symbols undefined.

- [ ] **Step 3: Implement**

`activate`: `list_monitors` → find target (or focused in `_default`); build the
headless with the target's width/height/refresh and scale via `ensure_headless`;
on success, `list_workspaces`, and for each whose `monitor` matches the target,
`move_workspace(ws, headless)` and record `{ws, from}`. Any failure → undo the
moves recorded so far, `remove_headless`, set `warn`, return non-zero.
`deactivate`: `list_workspaces`, move **every** workspace whose monitor is the
headless back to its recorded `from` (fallback: the original monitor), then
`remove_headless`. `recover`: same as deactivate without needing ops recorded fs.
`_default` target: the focused/enabled physical monitor (first non-headless in the
list).

- [ ] **Step 4: Run to verify it passes** — PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/tests/test_privacy.c linux/CMakeLists.txt
git commit -m "add tr_privacy controller"
```

---

### Task 4: Wire the controller into the host lifecycle

**Files:**
- Modify: `linux/src/host/tr_host_internal.h` (member + decls), `linux/src/host/tr_host.c` (init/destroy + reap hook), `linux/src/host/tr_host_offer.c` (publish hook)

**Interfaces:**
- Consumes: `tr_privacy_*` from Task 3, `tr_hypr` ops from Task 2, and
  `tr_settings_load_privacy_hide_physical` from Task 1.
- Produces: `void tr_host_privacy_maybe_activate(tr_host_t *host);` and
  `void tr_host_privacy_maybe_release(tr_host_t *host);` in `tr_host.c`.

- [ ] **Step 1: Write the failing test**

Because this task crosses the host struct, the test is the controller-level
"activate is idempotent and release only fires on the last session" — add it to
`test_privacy.c` using a counter ops:

```c
/* two activate calls -> one headless create; one release -> one remove. */
```

- [ ] **Step 2: Run to verify it fails** — FAIL (no such helper / counter not
honoured).

- [ ] **Step 3: Implement**

Add `tr_privacy_t privacy;` to `struct tr_host`. In host init, call
`tr_privacy_init(&host->privacy, &tr_privacy_hypr_ops)` (a `tr_privacy_ops_t`
backed by `tr_hypr` + `tr_capture_ensure_headless`/`tr_capture_remove_headless`
declared in `tr_privacy.c`). `tr_host_privacy_maybe_activate` runs only if the
setting is on, a session/pending offer now exists, and `!active`. Call it in
`tr_host_handle_offer` right after the pending offer is reserved (line ~215) and
again after the session is published. `tr_host_privacy_maybe_release` runs in
`tr_host_reap_stale_sessions` after `dead_count` handling and when no session and
no pending offer remain; it calls `tr_privacy_deactivate`. Log `warn` into
`host->last_session_error` on failure (rollback path) so the client sees a
warning.

- [ ] **Step 4: Run to verify it passes** — PASS; also run `ctest` for the existing
suite to check no regressions.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_host_internal.h linux/src/host/tr_host.c linux/src/host/tr_host_offer.c linux/tests/test_privacy.c
git commit -m "wire privacy controller into host lifecycle"
```

---

### Task 5: Privacy-authoritative display list

**Files:**
- Modify: `linux/src/host/tr_host_sessions.c` (`tr_host_handle_displays`), `linux/src/host/tr_host_offer.c` (display check)
- Test: `linux/tests/test_privacy.c` (pure helper)

**Interfaces:**
- Produces: `bool tr_privacy_redirect_display(const tr_privacy_t *p, const char *requested, const tr_display_t *list, int n, char *out, size_t out_cap);` — while active, returns the headless id; otherwise returns `requested` unchanged.

- [ ] **Step 1: Write the failing test**

```c
/* active: request "eDP-1" -> out == headless name; inactive: unchanged. */
```

- [ ] **Step 2: Run to verify it fails** — FAIL.

- [ ] **Step 3: Implement**

Implement the helper in `tr_privacy.c`. In `tr_host_handle_displays`, skip
physical (`!headless`) displays while `tr_privacy_is_active`, so the client list
only offers the headless output. In `tr_host_handle_offer`, run `display_id`
through the helper before the existence check so a physical request lands on the
headless.

- [ ] **Step 4: Run to verify it passes** — PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_privacy.h linux/src/host/tr_privacy.c linux/src/host/tr_host_sessions.c linux/src/host/tr_host_offer.c linux/tests/test_privacy.c
git commit -m "make privacy authoritative for display selection"
```

---

### Task 6: Recovery on host start

**Files:**
- Modify: `linux/src/host/tr_host.c` (start path), `linux/src/host/tr_privacy.c`
- Test: `linux/tests/test_privacy.c`

**Interfaces:**
- Produces: marker file path via `tr_settings_config_dir()` + `"/privacy-active"`;
  `void tr_privacy_mark_active(bool on);` and `bool tr_privacy_mark_present(void);`.

- [ ] **Step 1: Write the failing test**

```c
/* with the marker present and a fake ops showing workspaces on TAILREMOTE,
   tr_privacy_recover() moves them back and clears the marker. */
```

- [ ] **Step 2: Run to verify it fails** — FAIL.

- [ ] **Step 3: Implement**

`tr_privacy_activate` writes the marker on success and `deactivate` removes it.
On host start (before serving sessions), if `tr_privacy_mark_present()` run
`tr_privacy_recover(&host->privacy)` using the ops (workspaces tracked back to the
computed original monitor) and clear the marker. If the state dir is unavailable,
skip silently (non-fatal).

- [ ] **Step 4: Run to verify it passes** — PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_privacy.c linux/src/host/tr_host.c linux/tests/test_privacy.c
git commit -m "recover privacy state on host start"
```

---

### Task 7: Privacy surface on the physical output

**Files:**
- Modify: `linux/src/panel/tr_panel*.c` (add a draw mode) or create
  `linux/src/panel/tr_privacy_surface.c`; wire from `tr_privacy.c` via the ops
  `draw_surface` / `clear_surface` hooks introduced here.
- Test: unit test for the surface's pure text/layout selection in
  `linux/tests/test_privacy.c`; visual/manual verification offline.

**Interfaces:**
- Produces: ops `draw_surface(const char *monitor)` / `clear_surface(void)`;
  `void tr_privacy_surface_draw(const char *monitor);`
  `void tr_privacy_surface_clear(void);`

- [ ] **Step 1: Write the failing test** — the surface selects the correct target
monitor and message string for a given active state (pure function extracted for
testability).

- [ ] **Step 2: Run to verify it fails** — FAIL.

- [ ] **Step 3: Implement**

Reuse `tr_panel`'s existing Wayland + layer-shell setup to create one opaque,
full-coverage layer surface on the target physical output, drawn on the **top**
layer so it covers `tr_panel`. Draw a dark background and the text
`TailRemote — remote session active · display hidden`. Input remains
pass-through. `clear` destroys the surface. Hook `draw_surface`/`clear_surface`
into `tr_privacy` activate/deactivate.

- [ ] **Step 4: Run to verify it passes** — PASS; verify manually on Hyprland:
`hyprctl monitors` shows `TAILREMOTE` active, `grim -o TAILREMOTE` shows the
desktop, and the physical output shows only the privacy surface.

- [ ] **Step 5: Commit**

```bash
git add linux/src/panel/... linux/src/host/tr_privacy.c linux/tests/test_privacy.c
git commit -m "add privacy surface on the physical output"
```

---

### Task 8: End-to-end verification on Hyprland

**Files:**
- Modify: `docs/` runbook or `linux/README.md` (usage note) if the project keeps
  one; no code.

- [ ] **Step 1:** Enable the setting, start the host, connect a client, and confirm:
physical output shows the privacy surface; the client sees the working desktop.
- [ ] **Step 2:** Create a new window/workspace during the session; disconnect;
confirm it returns to the physical monitor.
- [ ] **Step 3:** Kill the host mid-session (`kill -9`); restart; confirm the
desktop is restored and the marker is cleared.
- [ ] **Step 4:** With the setting off, confirm behaviour is unchanged (regression).
- [ ] **Step 5:** Commit any docs update.

---

## Self-Review

- **Spec coverage:** opt-in setting (T1), Hyprland control (T2), move/restore +
  rollback (T3), activation trigger + release-on-reap (T4), authoritative display
  (T5), crash recovery (T6), privacy surface (T7), E2E (T8). DPMS/disable
  constraints enforced by not using them.
- **Type consistency:** `tr_hypr_ws_t`, `tr_hypr_mon_t`, `tr_privacy_ops_t`,
  `tr_privacy_*` names are used identically across tasks 2–6.
- **Review Focus:** each of the five items maps to a named test (redirect, T5;
  new-workspace restore, T3; crash recovery, T6; multi-monitor, T3; rollback, T3).
- **Proportion:** the plan names signatures and tests; bodies are left to the
  implementer except for the two algorithms the tests do not determine (activate
  rollback ordering, deactivate sweep).
