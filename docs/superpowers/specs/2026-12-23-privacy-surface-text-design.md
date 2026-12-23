# Privacy surface text (configurable + live) — design

Status: draft — awaiting approval
Scope: Linux / Hyprland host (extends the existing privacy surface).
Author: Zulham Syafrawi (with agent assistance)

## Intent

While privacy mode is active (a remote client is connected and the host's physical
display is hidden), show a **message** on the physical screen instead of a bare dark
cover. The message is **configurable** (a setting) and can include **live session
information** (who is connected, since when, how many sessions, the clock), so a
person standing at the machine can see that it is in use remotely — and by whom.

Why: a plain dark screen tells a bystander nothing. A short, honest message is
better privacy etiquette and looks intentional.

## Goals

- A `privacyText` setting: a string (may be multi-line) with a sensible default.
- Placeholders resolved from the active session: `{hostname}`, `{client}`,
  `{origin}`, `{since}`, `{count}` — plus a live `{now}` clock.
- Rendered centered on the physical output, message line larger and any
  session/summary line smaller.
- **Live**: `{now}` ticks (≈1 Hz) and `{count}`/`{client}` update when the session
  set changes, without re-activating privacy.
- Reuse the panel's existing renderer (Cairo + Pango, dynamically loaded).
- Fall back to the current solid dark cover when Cairo/Pango are unavailable.
- Never captured by the stream (the stream is the headless output — already true).

## Non-goals

- Images and video (future idea; separate design).
- macOS / Windows.
- Rich layout/theming, fonts shipped with the host, or user-supplied fonts.
- Input handling changes (the input guard already blocks local input).

## Anti-goals (failure is not acceptable if…)

- A rendering failure leaves the physical screen **showing the live desktop**
  (privacy must not be weakened; on any render error fall back to the opaque cover).
- The live timer spins CPU or leaks a thread on repeated activate/deactivate.
- Text injection from a hostile client name (escape before rendering).
- The host binary grows a hard dependency on Cairo/Pango (they stay optional).

## Constraints / facts

- The privacy surface is `linux/src/panel/tr_privacy_surface.c` (host-only,
  `TR_LINUX_SOURCES`); it opens its own Wayland connection and paints a solid
  `wl_shm` buffer on an OVERLAY layer surface. It currently has **no event loop** —
  this design **adds one** (see Review resolutions), so the "no loop" property is
  deliberately dropped here.
- The panel already loads Cairo + Pango dynamically into a `tr_gfx_t`
  (`tr_panel_gfx_load`, `linux/src/panel/tr_panel_view.h`) with `has_pango` and
  function pointers, and offers `tr_panel_draw_text_box` / `tr_panel_measure_text`.
- Session context exists in the host: `host->hostname`; per session `owner` (caller
  IP), `client_id`, `created_ms`; Tailscale peer name via `host->ts.peers`.
- The privacy controller `tr_privacy.c` stays pure; the surface is driven through
  `tr_privacy_ops_t` (`draw_surface`/`clear_surface`).
- Repo ethos: tiny host, no heavy deps — Cairo/Pango must stay optional (dlopen).

## Approaches considered

1. **Extend the built-in surface to render text via the reused Cairo/Pango path**
   (chosen). Fits the existing lifecycle, no new dependency, keeps compositor
   independence. Live update = a small redraw timer in the surface module.
2. Render text by launching an external fullscreen tool (e.g. a text viewer).
   Rejected: new runtime dependency, poor control of look/placement, another
   process to supervise.
3. Have the panel process draw the message. Rejected: the panel is not running in
   host mode; it is a separate on-demand client.

## Design (how)

- **Setting** `privacyText` (string), stored with the existing settings mechanism,
  with a default such as:
  `Remote session active\n{client} · since {since}`.
- **Template resolution.** A host-side context (`hostname`, `client`, `origin`,
  `since`, `count`) is assembled when privacy activates and whenever the session
  set changes. `{now}` is filled at render time by the surface. Unknown/empty
  placeholders collapse to an empty string; all values are escaped.
- **Hand-off (boundary decided).** The host keeps `tr_privacy_ops_t` unchanged and
  calls a new surface entry point before drawing:
  `tr_privacy_surface_set_message(const char *template, const tr_privacy_text_ctx *ctx);`
  It passes the **raw template** plus a resolved context struct
  (`hostname`, `client`, `origin`, `since`, `count`). The **surface** owns
  placeholder substitution (including the live `{now}`) and escaping, so the pure
  resolver and its unit tests live next to the surface. On a session-set change the
  host calls `set_message` again (cheap; the surface re-renders).
- **Rendering.** Draw with a `tr_gfx_t` Cairo image surface sized to the output,
  centred text, then copy into the existing `wl_shm` buffer and re-commit. This is
  the **only** change to the paint path; the layer/anchors/opacity stay as they are.
- **Live loop.** On `draw`, start a single redraw thread (~1 Hz) that re-renders
  while active; on `clear`, stop and join it. A second `draw` without `clear`
  reuses the running thread (no double start). The thread only runs while active.
- **Refresh on session change.** The host calls a refresh entry point when the
  active session set changes, so `{count}` and `{client}` stay correct.
- **Fallback.** If Cairo/Pango are unavailable or rendering fails, keep the
  existing opaque cover (never show the desktop).
- **Security.** Escape `{client}`/`{origin}`/`{hostname}` before drawing; treat
  client-supplied strings as untrusted.

## Review resolutions (my calls, from the builder check)

1. **Boundary:** host passes raw template + context via `tr_privacy_surface_set_message`;
   the surface resolves placeholders and `{now}`. `tr_privacy_ops_t` is unchanged.
2. **HiDPI / scale:** render at the target output's scale. Capture the output's
   `scale`, allocate the buffer at physical pixels and call `wl_surface_set_buffer_scale`
   (today `out_scale` is a stub and no scale is applied — this must be fixed or the
   text is the wrong physical size and soft on 2×).
3. **Loop / threading:** the surface module grows a real dispatch loop. The redraw
   thread owns the Wayland connection and loops on `wl_display_dispatch` with a ~1 Hz
   tick (via `wl_display_prepare_read`/timeout so it also wakes on events), handling
   `wl_buffer.release` and layer `configure`/`closed`. Use **double-buffered** shm and
   only re-attach a buffer after its release. `clear()` stops and joins the thread;
   do not join while holding a mutex the thread also takes (deadlock). A second `draw`
   reuses the running loop rather than starting a second.
4. **All physical outputs:** cover **every non-headless physical output** with the
   message, not just the target — otherwise a bystander at a secondary monitor sees no
   cover. The surface maps one layer surface per output.
5. **Lines:** the template is split on `\n`; each line renders (first line larger,
   remaining lines smaller), capped at 8 lines. No reliance on
   `pango_layout_set_single_paragraph_mode`.

## What is left to the builder

- Exact setting key/format and default text; whether it lives in the settings JSON.
- Placeholder syntax details (escaping, missing values, `{now}` format).
- Font family/size/weight/colour and vertical layout.
- Thread/redraw mechanics and how the host detects a session-set change cheaply.
- Where the Tailscale peer name lookup for `{client}` happens.
- Tests: pure template-resolution unit tests; surface paint/thread lifecycle
  (compositor-free where possible); manual visual check on Hyprland.
- Naming.

## Size

A small-to-medium project: one host-only module extended plus settings + tests.
