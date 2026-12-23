# Lock-aware Remote Sessions Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let a remote client use a locked Linux/Hyprland host (unlocking by typing the password at the streamed lock screen) and optionally re-lock the host when the last remote session ends.

**Architecture:** A small lock module provides a pure, testable core (mode parsing, lock-command selection, the should-fire decision) plus a thin runtime layer that detects the lock state and spawns a configurable locker detached. The host drives a debounced "≥1 connected → 0 connected" state machine from its existing reaper thread, after the privacy release, and suppresses privacy activation while the host is locked.

**Tech Stack:** C11, existing `tr_proc` helpers (`tr_proc_find_in_path`, `tr_proc_capture`, `tr_proc_spawn_detached`), `tr_settings` JSON store, the host reaper thread. No new dependencies.

**Spec:** `docs/superpowers/specs/2026-12-23-lock-aware-remote-sessions-design.md`

## Global Constraints

- **Linux / Hyprland only**, like the privacy feature. The lock-on-disconnect behavior is **opt-in, default `off`**.
- **No new hard dependencies.** Use the existing optional helpers; do not add a new library.
- The host stays **unprivileged**; it must never require or use root.
- The settings keys are `lockOnDisconnect` (string: `off` | `restore` | `always`, default `off`, unknown → `off`) and `lockCommand` (string, default empty). Set in `~/.config/tailremote/settings.json`, applied on restart — same as `privacyHidePhysical`/`privacyText`.
- Never lock on host stop / restart / upgrade; never on token rotation; never on a 1→1 session replacement.
- Never end in a state where the host is locked with no input path: the remote path (virtual devices) is never grabbed, and the physical path returns when privacy releases.
- The privacy release always runs **before** the disconnect lock, and a failed privacy release must **still** lock.
- Build with `-Wall -Wextra -Werror` (Release). `test_mdns` is pre-existing/flaky — ignore its failures.
- Naming: the spec's terms are `lockOnDisconnect`, `lockCommand`, "arm", "fire", "debounce".

## Review Focus

Failure modes the spec implies and no task's unit tests exercise; each is pinned by the listed test in its owning task.

1. A live session across `systemctl --user restart tailremote-host` (or an in-app upgrade) must **not** lock the machine — the stop path does not fire. (Task 4 test: `should_fire` is only reached on the ≥1→0 transition; plus the manual restart check.)
2. A `lockCommand` with spaces/arguments/metacharacters must run verbatim through `/bin/sh -c`, not be split or quoted-wrong. (Task 2 test: `select_command` returns the override byte-for-byte; Task 3 runs it via `sh -c`.)
3. On a machine with **no** locker (`omarchy`, `loginctl`, `hyprlock`, `swaylock` all absent), the host must not crash or spam: selection returns false and firing is skipped with one log line. (Task 2 test: all-false selection.)
4. `restore` with the host never locked: repeated connect/disconnect cycles must never lock. (Task 4 test + manual E2E step.)
5. A reconnect inside the debounce window must cancel the pending lock. (Task 4 state-machine note + manual E2E step.)

---

### Task 1: `lockOnDisconnect` / `lockCommand` settings + mode parsing

**Files:**
- Create: `linux/src/host/tr_lock.h`
- Create: `linux/src/host/tr_lock_pure.c`
- Modify: `linux/src/tr_settings.h`
- Modify: `linux/src/tr_settings.c`
- Modify: `linux/CMakeLists.txt`
- Test: `linux/tests/test_lock.c`
- Test: `linux/tests/test_settings_privacy.c`

**Interfaces:**
- Consumes: existing `read_settings_doc`, `tr_settings_path`, `tr_settings_lock_acquire/release`, `write_settings_state_locked`, `tr_jb_kv_str`, `tr_jv_get`/`tr_jv_str`.
- Produces:
  - `typedef enum { TR_LOCK_OFF = 0, TR_LOCK_RESTORE, TR_LOCK_ALWAYS } tr_lock_mode_t;`
  - `tr_lock_mode_t tr_lock_parse_mode(const char *value);`
  - `const char *tr_lock_mode_name(tr_lock_mode_t mode);` — returns `"off"`/`"restore"`/`"always"`.
  - `bool tr_settings_load_lock_on_disconnect(char *out, size_t cap);` — writes the mode string, default `"off"`.
  - `bool tr_settings_save_lock_on_disconnect(const char *mode);`
  - `bool tr_settings_load_lock_command(char *out, size_t cap);` — default `""`.
  - `bool tr_settings_save_lock_command(const char *cmd);`

- [ ] **Step 1: Write the failing pure test** in `linux/tests/test_lock.c`

```c
#include "host/tr_lock.h"
#include <assert.h>
#include <string.h>

static void test_parse_mode(void) {
    assert(tr_lock_parse_mode("off") == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("restore") == TR_LOCK_RESTORE);
    assert(tr_lock_parse_mode("always") == TR_LOCK_ALWAYS);
    assert(tr_lock_parse_mode(NULL) == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("") == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("ALWAYS") == TR_LOCK_OFF);   /* strict, unknown -> off */
    assert(tr_lock_parse_mode("true") == TR_LOCK_OFF);     /* not a bool */
}
static void test_mode_name(void) {
    assert(strcmp(tr_lock_mode_name(TR_LOCK_OFF), "off") == 0);
    assert(strcmp(tr_lock_mode_name(TR_LOCK_RESTORE), "restore") == 0);
    assert(strcmp(tr_lock_mode_name(TR_LOCK_ALWAYS), "always") == 0);
}
int main(void) { test_parse_mode(); test_mode_name(); return 0; }
```

- [ ] **Step 2: Run test to verify it fails**

Run: `cmake --build linux/build --target test_lock` (after Step 5 wires CMake)
Expected: FAIL — `tr_lock.h` / symbols undefined.

- [ ] **Step 3: Create `linux/src/host/tr_lock.h`**

Declare the enum, the two pure functions above, plus the Task 2/3 declarations so the header is complete in one place (bodies come later; keep the runtime ones until Task 3):
`bool tr_lock_select_command(const char *override, bool has_omarchy, bool has_loginctl, bool has_hyprlock, bool has_swaylock, char *out, size_t cap);`
`bool tr_lock_should_fire(tr_lock_mode_t mode, bool locked_at_arm);`
`bool tr_lock_is_locked(void);`
`bool tr_lock_fire(void);`
and `#define TR_LOCK_CMD_MAX 256` and `#define TR_LOCK_DEBOUNCE_MS 1500u`.

- [ ] **Step 4: Create `linux/src/host/tr_lock_pure.c`** with `tr_lock_parse_mode` and `tr_lock_mode_name` (only these two now). `parse_mode`: empty/NULL/anything not exactly `"off"`/`"restore"`/`"always"` → `TR_LOCK_OFF`.

- [ ] **Step 5: Register sources and the test in `linux/CMakeLists.txt`**

- Add `src/host/tr_lock_pure.c` to the `TR_LINUX_SOURCES` list (near `src/host/tr_privacy_text.c`, line ~138).
- Add a `test_lock` executable mirroring the `test_privacy_text` block (lines 411-424): sources `tests/test_lock.c` + `src/host/tr_lock_pure.c`, include dirs `include` and `src`, `target_compile_definitions(... _GNU_SOURCE)`, `-Wall -Wextra -Werror -UNDEBUG`, `add_test(NAME test_lock COMMAND test_lock)`.

- [ ] **Step 6: Run the test to verify it passes**

Run: `cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build linux/build --target test_lock && ./linux/build/test_lock`
Expected: PASS, no output.

- [ ] **Step 7: Write the failing settings tests** — extend `linux/tests/test_settings_privacy.c`, mirroring its existing `privacyText` cases: save `"restore"` then `tr_settings_load_lock_on_disconnect` returns `"restore"`; save `lockCommand` `"/usr/bin/foo --bar"` and load it back byte-identical; absent keys load as `"off"` / `""`; writing one key preserves the others (including `privacyHidePhysical` and `privacyText`).

- [ ] **Step 8: Run to verify it fails**

Run: `cmake --build linux/build --target test_settings_privacy && ./linux/build/test_settings_privacy`
Expected: FAIL — undefined `tr_settings_load_lock_on_disconnect`.

- [ ] **Step 9: Implement the settings** in `linux/src/tr_settings.c` / `.h`

- Add to `.h`: `bool tr_settings_load_lock_on_disconnect(char *out, size_t cap);`, `bool tr_settings_save_lock_on_disconnect(const char *mode);`, `bool tr_settings_load_lock_command(char *out, size_t cap);`, `bool tr_settings_save_lock_command(const char *cmd);`.
- Add `static const char *parse_lock_on_disconnect_from_doc(const tr_jv_t *root)` → `tr_jv_str(tr_jv_get(root, "lockOnDisconnect"), NULL)` else `"off"`; and `parse_lock_command_from_doc` → else `""`.
- Extend `write_settings_state_locked(...)` with two trailing params `const char *lock_on_disconnect, const char *lock_command` and emit `tr_jb_kv_str(&jb, "lockOnDisconnect", lock_on_disconnect && lock_on_disconnect[0] ? lock_on_disconnect : "off");` and `tr_jb_kv_str(&jb, "lockCommand", lock_command ? lock_command : "");`.
- Update **all** existing callers of `write_settings_state_locked` (`tr_settings_save_direct`, `tr_settings_save_share_tab_is_direct`, `tr_settings_save_privacy_hide_physical`, `tr_settings_save_privacy_text`) to parse and pass the two values, so every save preserves them.
- Implement the four new load/save functions mirroring `tr_settings_load_privacy_text` / `save_privacy_text`.

- [ ] **Step 10: Run both tests**

Run: `cmake --build linux/build --target test_lock test_settings_privacy && ./linux/build/test_lock && ./linux/build/test_settings_privacy`
Expected: PASS.

- [ ] **Step 11: Commit**

```bash
git add linux/src/host/tr_lock.h linux/src/host/tr_lock_pure.c linux/src/tr_settings.c linux/src/tr_settings.h linux/CMakeLists.txt linux/tests/test_lock.c linux/tests/test_settings_privacy.c
git commit -m "lock: add lockOnDisconnect/lockCommand settings and mode parsing"
```

---

### Task 2: Lock-command selection and should-fire decision (pure)

**Files:**
- Modify: `linux/src/host/tr_lock_pure.c`
- Test: `linux/tests/test_lock.c`

**Interfaces:**
- Consumes: Task 1's `tr_lock_mode_t`, `TR_LOCK_CMD_MAX`.
- Produces:
  - `bool tr_lock_select_command(const char *override, bool has_omarchy, bool has_loginctl, bool has_hyprlock, bool has_swaylock, char *out, size_t cap);`
  - `bool tr_lock_should_fire(tr_lock_mode_t mode, bool locked_at_arm);`

- [ ] **Step 1: Write the failing tests** (append to `linux/tests/test_lock.c`)

```c
static void test_select_command(void) {
    char out[TR_LOCK_CMD_MAX];
    /* override wins verbatim, even with spaces/metachars */
    assert(tr_lock_select_command("my locker --now; echo hi", true, true, true, true, out, sizeof out));
    assert(strcmp(out, "my locker --now; echo hi") == 0);
    /* autodetect order: omarchy > loginctl > hyprlock > swaylock */
    assert(tr_lock_select_command(NULL, true, true, true, true, out, sizeof out));
    assert(strcmp(out, "omarchy system lock") == 0);
    assert(tr_lock_select_command(NULL, false, true, true, true, out, sizeof out));
    assert(strcmp(out, "loginctl lock-session") == 0);
    assert(tr_lock_select_command(NULL, false, false, true, true, out, sizeof out));
    assert(strcmp(out, "hyprlock") == 0);
    assert(tr_lock_select_command(NULL, false, false, false, true, out, sizeof out));
    assert(strcmp(out, "swaylock") == 0);
    /* nothing available -> false, and out unchanged/empty */
    out[0] = 'x';
    assert(!tr_lock_select_command(NULL, false, false, false, false, out, sizeof out));
    /* empty override is treated as "no override" */
    assert(tr_lock_select_command("", false, true, false, false, out, sizeof out));
    assert(strcmp(out, "loginctl lock-session") == 0);
}
static void test_should_fire(void) {
    assert(!tr_lock_should_fire(TR_LOCK_OFF, false));
    assert(!tr_lock_should_fire(TR_LOCK_OFF, true));
    assert(!tr_lock_should_fire(TR_LOCK_RESTORE, false));
    assert(tr_lock_should_fire(TR_LOCK_RESTORE, true));
    assert(tr_lock_should_fire(TR_LOCK_ALWAYS, false));
    assert(tr_lock_should_fire(TR_LOCK_ALWAYS, true));
}
```
Add both to `main()`.

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build linux/build --target test_lock && ./linux/build/test_lock`
Expected: FAIL — undefined `tr_lock_select_command`.

- [ ] **Step 3: Implement both in `linux/src/host/tr_lock_pure.c`**

`tr_lock_select_command`: if `override && override[0]` → bounded copy, return true. Else pick the first true candidate in order `omarchy system lock`, `loginctl lock-session`, `hyprlock`, `swaylock`; else return false. Bounded, NUL-terminating (mirror the `fill_field` pattern used in `host/tr_privacy_text.c`).

`tr_lock_should_fire`: `TR_LOCK_ALWAYS` → true; `TR_LOCK_RESTORE` → `locked_at_arm`; `TR_LOCK_OFF` → false.

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build linux/build --target test_lock && ./linux/build/test_lock`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_lock_pure.c linux/tests/test_lock.c
git commit -m "lock: pure command selection and should-fire decision"
```

---

### Task 3: Lock detection and detached firing (runtime)

**Files:**
- Create: `linux/src/host/tr_lock.c`
- Modify: `linux/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1 settings loaders, Task 2 `tr_lock_select_command`, `tr_proc_find_in_path`, `tr_proc_capture`, `tr_proc_spawn_detached`.
- Produces: `bool tr_lock_is_locked(void);` and `bool tr_lock_fire(void);` (declared in Task 1's `tr_lock.h`).

- [ ] **Step 1: Create `linux/src/host/tr_lock.c`**

`tr_lock_is_locked` (best-effort, advisory):
1. If `loginctl` is in PATH, run `{"loginctl","show-session","self","-p","LockedHint",NULL}` via `tr_proc_capture(argv, 1500, 4096, false, &out, &len, &rc)`; if it returns 0 and the buffer contains `LockedHint=yes`, return true (free the buffer).
2. If `omarchy` is in PATH, run `{"omarchy","hyprland","session","locked",NULL}` via `tr_proc_capture(..., NULL, NULL, &rc)`; if `rc == 0`, return true (exit 0 == locked).
3. Otherwise return false.
Add a short file-header comment: heuristic, advisory; not a gate that may strand a session.

`tr_lock_fire`:
1. Load the override with `tr_settings_load_lock_command`.
2. Probe candidates with `tr_proc_find_in_path` for `omarchy`, `loginctl`, `hyprlock`, `swaylock` and call `tr_lock_select_command(override[0] ? override : NULL, ...)`.
3. If nothing was selected, return false (the caller logs once).
4. Spawn `{ "/bin/sh", "-c", cmd, NULL }` via `tr_proc_spawn_detached(argv, NULL) == 0`.

- [ ] **Step 2: Register the source** — add `src/host/tr_lock.c` to `TR_LINUX_SOURCES` next to `tr_lock_pure.c`.

- [ ] **Step 3: Build the host**

Run: `cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build linux/build --target tailremote`
Expected: builds clean under `-Wall -Wextra -Werror`.

- [ ] **Step 4: Manual runtime check (no lock yet)**

Run these on the host to confirm detection reads the real machine (do **not** rely on them locking anything yet):
```
loginctl show-session self -p LockedHint
omarchy hyprland session locked; echo "exit=$?"
```
Expected: both run; note which one reports the current state (used by Task 6 status).

- [ ] **Step 5: Run the full suite once**

Run: `ctest --test-dir linux/build` (ignore `test_mdns`).
Expected: everything else passes.

- [ ] **Step 6: Commit**

```bash
git add linux/src/host/tr_lock.c linux/CMakeLists.txt
git commit -m "lock: detect lock state and spawn the locker detached"
```

---

### Task 4: Host wiring — arm, debounce, and fire the disconnect lock

**Files:**
- Modify: `linux/src/host/tr_host_internal.h`
- Modify: `linux/src/host/tr_host.c`

**Interfaces:**
- Consumes: `tr_lock_mode_t`, `tr_lock_parse_mode`, `tr_lock_is_locked`, `tr_lock_fire`, `tr_lock_should_fire`, `TR_LOCK_DEBOUNCE_MS`, `tr_settings_load_lock_on_disconnect`, `TR_LOCK_CMD_MAX`, existing `host_any_session_connected_locked` and `tr_host_reap_stale_sessions`.
- Produces: `void tr_host_lock_tick(tr_host_t *host);` (declared in `tr_host_internal.h`, called from the reaper loop).

- [ ] **Step 1: Add state to `struct tr_host`** (near `tr_sleep_inhibit_t sleep_inhibit;`, line ~115)

```c
    tr_lock_mode_t lock_mode;      /* loaded once at create; immutable after */
    /* The fields below are touched only by the reaper thread. */
    bool lock_was_any;             /* a connected session was seen this group */
    bool lock_locked_at_arm;       /* host was locked when the group's first session connected */
    bool lock_pending;             /* ≥1→0 seen, waiting out the debounce */
    uint64_t lock_pending_ms;
```
Include `host/tr_lock.h` in the header (it is in `src/`, so `#include "tr_lock.h"`).

- [ ] **Step 2: Load the mode at create.** In `tr_host_create` (after settings/privacy init, ~line 719), load the string and set `host->lock_mode = tr_lock_parse_mode(modestr);`.

- [ ] **Step 3: Implement `tr_host_lock_tick`** in `tr_host.c` (place near `tr_host_reap_stale_sessions`)

Reaper-thread only; reads `any_connected` under `host->mu`, then acts outside it. Detection (`tr_lock_is_locked`) and firing must run **without** `host->mu` held (they spawn subprocesses):

```
lock host->mu; any = host_any_session_connected_locked(host); mode = host->lock_mode; unlock
now = tr_host_now_ms();

if (!lock_was_any && any) {                 /* first connected session of the group */
    lock_was_any = true; lock_pending = false;
    lock_locked_at_arm = (mode == TR_LOCK_RESTORE) ? tr_lock_is_locked() : false;
} else if (lock_was_any && !any) {          /* last one left -> start the grace window */
    lock_was_any = false; lock_pending = true; lock_pending_ms = now;
} else if (lock_pending && any) {           /* reconnected inside the window */
    lock_pending = false; lock_was_any = true;
}

if (lock_pending && !any && (now - lock_pending_ms) >= TR_LOCK_DEBOUNCE_MS) {
    lock_pending = false;
    if (tr_lock_should_fire(mode, lock_locked_at_arm) && !tr_lock_is_locked()) {
        if (!tr_lock_fire()) { /* log one line: no locker available */ }
    }
}
```
Do **not** clear `lock_locked_at_arm` before firing; leave it so repeated groups re-snapshot at the next arm. `!tr_lock_is_locked()` provides idempotency (never double-lock).

- [ ] **Step 4: Call it from the reaper loop.** In `reaper_thread_main`, after `tr_host_reap_stale_sessions(host);` (line 648) — i.e. after the privacy release that `reap` performs — add `tr_host_lock_tick(host);`.

- [ ] **Step 5: Confirm the stop path does not fire.** Verify `tr_host_stop` in `tr_host.c` does not call `tr_host_lock_tick` or the reap path (it calls `tr_privacy_deactivate` directly). Add a one-line comment at the tick call noting it is only on the reap path so restart/upgrade never locks.

- [ ] **Step 6: Build**

Run: `cmake --build linux/build --target tailremote`
Expected: clean under `-Wall -Wextra -Werror`.

- [ ] **Step 7: Manual E2E (the real acceptance for this task)** — needs a real client:

1. `lockOnDisconnect: "restore"`, host **locked** (`omarchy system lock`) at connect → connect, unlock from the remote, disconnect → host locks again (`omarchy hyprland session locked` exit 0).
2. `restore`, host **unlocked** at connect → connect/disconnect twice → host stays unlocked.
3. `always`, host unlocked at connect → disconnect → host locks.
4. `off` → disconnect → never locks.
5. Reconnect within ~1.5 s of disconnecting → **no** lock.
6. `systemctl --user restart tailremote-host` while connected → **no** lock.
Record exact commands and observed output; note anything manual you could not verify.

- [ ] **Step 8: Commit**

```bash
git add linux/src/host/tr_host_internal.h linux/src/host/tr_host.c
git commit -m "lock: arm and fire the disconnect lock from the reaper"
```

---

### Task 5: Suppress privacy while the host is locked

**Files:**
- Modify: `linux/src/host/tr_host.c`

**Interfaces:**
- Consumes: `tr_lock_is_locked`.
- Produces: no new symbol; changes `tr_host_privacy_maybe_activate` behavior.

Rationale (spec decision 4 / named fallback): a headless output created *after* the compositor locked may not receive a lock surface, which would make the remote-unlock story collapse. The shipped behavior is the documented fallback: **privacy does not activate for a session group that begins while the host is locked**; it applies normally for the next group.

- [ ] **Step 1: Guard activation.** In `tr_host_privacy_maybe_activate`, after the `!tr_settings_load_privacy_hide_physical()` early return and **before** taking `privacy_mu`, add:

```c
    /* A headless output created after the compositor locked may not get a lock
       surface, so activating privacy while locked would hide the very lock
       screen the remote needs to type into. Skip privacy for this session
       group (documented); it applies normally next time. */
    if (tr_lock_is_locked()) {
        tr_log_warn_once_privacy_deferred();   /* see Step 2 */
        return;
    }
```

- [ ] **Step 2: Log once.** Add a small static helper (or a one-shot `static bool logged` guard) that writes one journal line (use the same logging the file already uses — check the top of `tr_host.c` for the log macro; if none, `fprintf(stderr, ...)` like neighboring code). Do not call it on every offer.

- [ ] **Step 3: Build**

Run: `cmake --build linux/build --target tailremote`
Expected: clean.

- [ ] **Step 4: Manual check** — with `privacyHidePhysical: true`: lock the host, connect → confirm privacy does **not** move workspaces / cover the physical (the lock screen should be what the stream shows), and that on disconnect + next unlocked connect privacy works as before. Record commands/output.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_host.c
git commit -m "lock: skip privacy activation while the host is locked"
```

---

### Task 6: Expose lock state in status, and document

**Files:**
- Modify: `linux/src/host/tr_host_status.c` (or wherever the status JSON is assembled — confirm the field list there)
- Modify: `linux/README.md`

**Interfaces:**
- Consumes: `tr_lock_is_locked`, `host->lock_mode`, `tr_lock_mode_name`.
- Produces: a `locked` boolean and `lockOnDisconnect` string in the host status payload (read-only; no client behavior change required).

- [ ] **Step 1: Add the fields.** In the host status JSON assembly, add `"locked": <bool from tr_lock_is_locked()>` and `"lockOnDisconnect": "<mode name>"`. Keep it cheap: `tr_lock_is_locked()` here spawns once per status request — acceptable. If the status handler runs under `host->mu`, call `tr_lock_is_locked()` **before** taking that lock and only serialize the cached value.

- [ ] **Step 2: Build + smoke**

Run: `cmake --build linux/build --target tailremote && ./linux/build/tailremote status`
Expected: the status output includes `lockOnDisconnect` and a `locked` value.

- [ ] **Step 3: Document in `linux/README.md`** — add a subsection under the physical-display privacy area (near `privacyText`, ~line 75-110):

- `lockOnDisconnect` (`off` | `restore` | `always`, default `off`) and what each does;
- `lockCommand` and the autodetect order (`omarchy system lock` → `loginctl lock-session` → `hyprlock` → `swaylock`);
- the locked-host workflow: connect while locked, type the password at the streamed lock screen to unlock, work, disconnect re-locks (per the mode);
- Linux/Hyprland only, opt-in, default off, and the limitation that the desktop is **not** shown live while the host stays locked (same-seat `ext-session-lock`), plus that privacy does not activate for a session that begins while locked.

Use the README's existing tone and ` ```sh ` settings-file examples like the `privacyText` section.

- [ ] **Step 4: Run the full suite once**

Run: `ctest --test-dir linux/build` (ignore `test_mdns`).
Expected: all others pass.

- [ ] **Step 5: Commit**

```bash
git add linux/src/host/tr_host_status.c linux/README.md
git commit -m "lock: surface lock state in status and document the settings"
```

---

## Self-Review

- **Spec coverage:** Setting tri-state → Task 1; autodetect/selection → Task 2; detection + `/bin/sh -c` detached spawn → Task 3; arming/firing/debounce/ordering/stop-path → Task 4; privacy deferral → Task 5; status + docs → Task 6. Non-goals (live-while-locked, password bypass, non-Hyprland) are honored by omission. The spec's `lockCommand`/`lockOnDisconnect` names match Tasks 1/6.
- **Types:** `tr_lock_mode_t`, `tr_lock_parse_mode`, `tr_lock_select_command`, `tr_lock_should_fire`, `tr_lock_is_locked`, `tr_lock_fire`, `tr_host_lock_tick`, `TR_LOCK_CMD_MAX`, `TR_LOCK_DEBOUNCE_MS` are defined once (Tasks 1-3) and reused verbatim (Tasks 4-6).
- **Review Focus tests:** items 1-5 are pinned in Tasks 4 (1,4,5) and 2 (2,3), plus the Task 4 restart/manual step for item 1.
- **Proportion:** tasks are interface + test shaped; no full function bodies transcribed except the small pure decision/state logic the spec fixes.
