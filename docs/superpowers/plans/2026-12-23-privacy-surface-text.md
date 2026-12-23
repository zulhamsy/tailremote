# Privacy Surface Text Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** While privacy mode is active, render a configurable message with live session information on the physical display(s), reusing the panel's Cairo/Pango renderer.

**Architecture:** A pure template resolver turns a `privacyText` template + a session context into display lines. The privacy surface module (`tr_privacy_surface.c`) renders those lines with the panel's `tr_gfx_t` (Cairo/Pango, dynamically loaded) into a double-buffered `wl_shm` surface and drives a small dispatch loop (~1 Hz) for the live clock, buffer release, and layer events. The host assembles the context and pushes it via `tr_privacy_surface_set_message`.

**Tech Stack:** C11, POSIX/pthreads, Wayland (`wlr-layer-shell`, `wl_shm`), Cairo + Pango (dlopen via `tr_gfx_t`), CMake + Ninja, `ctest`.

**Spec:** docs/superpowers/specs/2026-12-23-privacy-surface-text-design.md

## Global Constraints

- Linux / Hyprland only.
- Opt-in, default off (`privacyHidePhysical` gates the whole feature).
- **On any render failure, fall back to the current opaque dark cover — never show the live desktop.**
- Cairo/Pango stay **optional** (dynamically loaded); the host must build and run without them.
- `tr_privacy.c` (the controller) stays pure; the surface is host-only.
- Never disable the physical output; never use DPMS.
- Escape client-supplied values (`{client}`, `{origin}`, `{hostname}`) before rendering.
- Cover **every non-headless physical output**.
- Default text: `Remote session active\n{client} · since {since}`.

## Review Focus

Inputs/conditions the spec implies but no task fully exercises; each gets a test in its task.

1. **Cairo/Pango unavailable** → the cover must still appear (opaque), feature degrades quietly.
2. **A hostile/odd client name or hostname** (quotes, `{}`, newlines, very long) must not break or inject into the rendered text.
3. **Output scale 2× (HiDPI)** → text renders at the correct physical size, not blurry/half-size.
4. **Repeated activate/deactivate** → no thread leak, no double-start, no deadlock on `clear()`.
5. **Buffer still held by the compositor** when the 1 Hz redraw fires → no tearing/reuse-without-release.

---

## File Structure

- `linux/src/host/tr_privacy_text.h` / `tr_privacy_text.c` — pure resolver + `tr_privacy_text_ctx_t` (stdio only).
- `linux/src/tr_settings.h` / `tr_settings.c` — add `privacyText`.
- `linux/src/panel/tr_privacy_surface.h` / `.c` — add text rendering, double buffer, dispatch loop, per-output cover, `tr_privacy_surface_set_message`.
- `linux/src/host/tr_host.c` / `tr_host_internal.h` — assemble context, push message on activate + session-set change.
- `linux/tests/test_privacy_text.c` — resolver unit tests.
- `linux/tests/test_settings_privacy.c` — extend for `privacyText`.
- `linux/CMakeLists.txt` — register `tr_privacy_text.c` + the new test.

---

### Task 1: `privacyText` setting

**Files:** Modify `linux/src/tr_settings.h`, `linux/src/tr_settings.c`; Test `linux/tests/test_settings_privacy.c`.

**Interfaces — Produces:**
- `#define TR_PRIVACY_TEXT_DEFAULT "Remote session active\n{client} · since {since}"`
- `bool tr_settings_load_privacy_text(char *out, size_t cap);` (absent → copies the default; returns false only on a hard read error)
- `bool tr_settings_save_privacy_text(const char *text);`

- [ ] **Step 1: Write the failing test.** In `test_settings_privacy.c`, add: with a fresh temp config dir, `tr_settings_load_privacy_text(buf,sizeof)` returns the default and equals `TR_PRIVACY_TEXT_DEFAULT`; after `tr_settings_save_privacy_text("X {now}")`, load returns exactly `"X {now}"`; saving again preserves `privacyHidePhysical`.
- [ ] **Step 2: Run** `cmake --build linux/build --target test_settings_privacy` → FAIL (undefined symbols).
- [ ] **Step 3: Implement** the JSON key `"privacyText"` alongside `"privacyHidePhysical"`, following the existing `read_settings_doc`/`write_settings_state_locked` pattern (extend the writer to carry the text and update its callers).
- [ ] **Step 4: Run** the test → PASS; run ctest once.
- [ ] **Step 5: Commit** (`add privacyText setting`).

---

### Task 2: Template resolver (`tr_privacy_text`)

**Files:** Create `linux/src/host/tr_privacy_text.h`, `.c`; Test `linux/tests/test_privacy_text.c`; Modify `linux/CMakeLists.txt`.

**Interfaces — Produces:**
```c
typedef struct {
    char hostname[128];
    char client[128];
    char origin[64];
    char since[32];
    int  count;
} tr_privacy_text_ctx_t;

/* Substitute {hostname} {client} {origin} {since} {count} {now} in tmpl.
   Unknown tokens -> empty. Values are used verbatim (already safe), but are
   length-bounded. Returns true if anything was written. */
bool tr_privacy_text_resolve(const char *tmpl, const tr_privacy_text_ctx_t *ctx,
                             const char *now, char *out, size_t cap);
```

- [ ] **Step 1: Write failing tests** (pure): full substitution; unknown token → empty; `now` empty → `{now}` empty; a value containing `{`/`"` is emitted verbatim (no re-expansion); output truncation is bounded and NUL-terminated; NULL tmpl → false.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** a single left-to-right scan (no recursion) so a substituted value is never re-scanned. Register `tr_privacy_text.c` in `TR_LINUX_SOURCES` and add `test_privacy_text` to CMake.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** (`add privacy text template resolver`).

---

### Task 3: Render the message into the surface (opaque fallback kept)

**Files:** Modify `linux/src/panel/tr_privacy_surface.h`, `.c`; Test `linux/tests/test_privacy_text.c` (resolver already) + a pure `choose_lines` helper test if extracted.

**Interfaces — Consumes:** `tr_privacy_text_resolve`, `tr_privacy_text_ctx_t`, `tr_gfx_t`/`tr_panel_gfx_load`/`tr_panel_draw_text_box` (`linux/src/panel/tr_panel_view.h`). **Produces:**
- `void tr_privacy_surface_set_message(const char *tmpl, const tr_privacy_text_ctx_t *ctx);` (stores a copy; safe to call before `draw` and repeatedly)
- `static void ps_paint(int w_logical, int h_logical, int scale);` — fills dark, draws centred text when a message is set and Cairo/Pango loaded, else leaves the opaque fill.

- [ ] **Step 1: Write failing test** for the extracted line-splitting helper: `privacy_split_lines("a\nb\nc", ...)` → 3 lines; `>8` lines → capped at 8; empty line preserved. (Pure, no compositor.)
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** `ps_paint`: load `tr_gfx_t` once (`tr_panel_gfx_load`); create a Cairo image surface over the shm bytes; fill dark; if `g.has_cairo` (and text set) draw the resolved lines — first line larger/bold, rest smaller — centred, using the same font helpers as the panel; if Cairo is unavailable or drawing errors, leave the solid fill. Add `set_message` (bounded copy; NUL-safe).
- [ ] **Step 4: Run** the pure test → PASS; build the host.
- [ ] **Step 5: Commit** (`render privacy message into the surface`).

---

### Task 4: HiDPI scale, double buffer, and the dispatch loop (live + safe reuse)

**Files:** Modify `linux/src/panel/tr_privacy_surface.c`.

**Interfaces — Produces:** internal only (`ps_loop` thread, two `wl_buffer`s, `wl_buffer_listener` release handling, `ls_configure`/`ls_closed` handling). `tr_privacy_surface_draw`/`clear` signatures unchanged.

- [ ] **Step 1: Write failing test** — no compositor available, so this task's "test" is a compile/link + a documented manual check; add a pure assertion if any helper is extracted. State explicitly in the report what is manual.
- [ ] **Step 2: Implement:**
  - capture the target output's `scale`; allocate the buffer at physical pixels and call `wl_surface_set_buffer_scale(scale)` so text is crisp (Review Focus 3);
  - allocate **two** shm buffers; attach one; only rebuild/re-attach a buffer after its `wl_buffer.release` callback (Review Focus 5);
  - run one dispatch loop in a thread: `wl_display_prepare_read` + poll with a ~1 s timeout, `wl_display_dispatch` on readable; on each tick re-render (for `{now}`) and re-attach a free buffer; handle `configure` and `closed`;
  - `draw` starts the thread once (idempotent); `clear` signals the thread to stop and joins it **without holding a mutex the thread takes** (Review Focus 4); handle Cairo-unavailable by keeping the static fill (Review Focus 1).
- [ ] **Step 3: Build** the host under Release; run ctest once.
- [ ] **Step 4: Manual check** on Hyprland: activate → message shows and the clock ticks; deactivate/activate twice → no leak; `hyprctl monitors`/`grim` unchanged otherwise.
- [ ] **Step 5: Commit** (`live privacy surface: scale, double buffer, dispatch loop`).

---

### Task 5: Cover every non-headless physical output

**Files:** Modify `linux/src/panel/tr_privacy_surface.c`, `linux/src/host/tr_privacy_hypr.c` (ops wrapper).

**Interfaces — Produces:** `int tr_privacy_surface_draw_all(void);` (maps one cover per non-headless output using `tr_hypr_list_monitors`), `void tr_privacy_surface_clear_all(void);`. `ops.draw_surface`/`clear_surface` call these.

- [ ] **Step 1: Write failing test** for the pure "which outputs to cover" selector: given a monitor list with headless + physical entries, returns only the physical ones.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** the selector + `*_all` entry points (map one layer surface per selected output); point the ops at them; keep single-output helpers working.
- [ ] **Step 4: Run** the pure test → PASS; build.
- [ ] **Step 5: Commit** (`cover every physical output with the privacy message`).

---

### Task 6: Host wiring — assemble context, push on activate and on session change

**Files:** Modify `linux/src/host/tr_host.c`, `tr_host_internal.h`.

**Interfaces — Consumes:** `tr_settings_load_privacy_text`, `tr_privacy_text_ctx_t`, `tr_privacy_surface_set_message`. **Produces:** `void tr_host_privacy_refresh_message(tr_host_t *host);`

- [ ] **Step 1: Write failing test** for the pure context assembler (e.g. `tr_privacy_ctx_fill(hostname, owner, client_lookup, created_ms, count, out)`): fills fields, truncates safely, empty when no session.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** `tr_host_privacy_refresh_message`: build the ctx (hostname from `host->hostname`; `client` from the tailnet peer name when known else `owner`; `origin=owner`; `since` from the first session's `created_ms`; `count` from live sessions), load `privacyText`, and call `tr_privacy_surface_set_message`. Call it inside `tr_host_privacy_maybe_activate` (before/at draw) and whenever the active session set changes (the existing session-add/reap hook points).
- [ ] **Step 4: Run** → PASS; full ctest.
- [ ] **Step 5: Commit** (`fill and push the privacy message from the host`).

---

### Task 7: End-to-end + docs

**Files:** `linux/README.md` (document `privacyText`), no code.

- [ ] **Step 1:** Build + install the host locally; enable `privacyHidePhysical`.
- [ ] **Step 2: Manual E2E** on Hyprland: connect a client → physical output shows the message with `{client}`/`{since}`/ticking `{now}`; a second client → `{count}` updates; disconnect → cover clears.
- [ ] **Step 3:** With Cairo/Pango hypothetically unavailable (or text empty) → opaque cover still hides (Review Focus 1).
- [ ] **Step 4:** Set `privacyText` to a multi-line template and to a hostile string (`{}`/quotes/newline) → renders safely (Review Focus 2).
- [ ] **Step 5: Commit** the README update.

---

## Self-Review

- **Spec coverage:** setting (T1), resolver + placeholders + escaping (T2), rendering + fallback (T3), live + scale + safe buffer reuse + no-leak (T4), all outputs (T5), host context + refresh (T6), E2E/docs (T7).
- **Type consistency:** `tr_privacy_text_ctx_t`, `tr_privacy_text_resolve`, `tr_privacy_surface_set_message`, `tr_privacy_surface_draw_all/clear_all`, `tr_host_privacy_refresh_message` are used identically across tasks.
- **Review Focus:** Cairo-unavailable (T3/T4), hostile input (T2/T7), HiDPI scale (T4), repeated activate/deactivate (T4), buffer-in-use redraw (T4).
- **Proportion:** signatures + tests named; rendering/threshold bodies left to the implementer.
