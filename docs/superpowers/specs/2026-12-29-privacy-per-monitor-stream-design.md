# Design: privacy per-monitor streaming (one headless per physical monitor)

Status: proposal — awaiting author decision before implementation.
Scope: Linux / Hyprland (Omarchy) host + web client. macOS / Windows later.
Author: Zulham Syafrawi (with agent assistance).
Builds on: `2026-12-22-physical-display-privacy-design.md`,
`2026-12-22-privacy-per-monitor-workspaces-fix-design.md`.

## Intent

While privacy is active, the client should work on the host's real desktop one
**monitor at a time**, and be able to switch which monitor it is viewing — the
same way the host has two physical monitors. Today privacy collapses every
monitor's work onto a single headless output, so the client can only ever see one
blended screen and switching is inconsistent. Give each physical monitor its own
streamed headless output so the client's monitor choice is real, isolated, and
stable.

## Symptom

On a host with two monitors, after connecting with privacy on:

- The client's display/monitor selector cannot really pick monitor 1 vs monitor 2
  — there is only one streamed output (`TAILREMOTE-PRIV`).
- Switching (or `Super+N`) produces frames that mix workspaces that came from
  monitor 1 and monitor 2, and the layout does not stay put.
- The streamed content is not persistent/consistent across a switch.

Root cause: privacy moves the workspaces of **all** non-headless monitors onto
**one** headless output (`linux/src/host/tr_privacy.c:251–277`). One output shows
one workspace at a time, so all monitors' workspaces contend for the same screen,
and the host exposes only that one output to the client
(`linux/src/host/tr_host_status.c:103`).

## Goals

- While privacy is active, the client sees one entry per physical monitor and can
  switch between them.
- Each monitor's workspaces stay on **its own** streamed output: no cross-monitor
  mixing, ever, including across switches.
- Switching is in place (same browser tab, same session); the choice persists
  across reloads.
- The physical outputs stay covered for the whole session (unchanged).
- On the last disconnect, every workspace returns to its original monitor and
  original id; no renumbering left behind; headless outputs removed.
- Degrade safely on a single monitor (behaves as today) and on plain
  Hyprland / non-Omarchy (streams, keybind integration no-op).

## Non-goals

- Streaming two monitors simultaneously in one view (both-at-once). Rejected by
  the author: one monitor per time.
- macOS / Windows hosts.
- Remote input routing changes beyond re-targeting injection at the selected
  output.
- Changing how the privacy surface (the physical cover) is drawn.

## Anti-goals

- Losing, closing, or renumbering the user's workspaces/windows after a session.
- Leaving any workspace or headless output stranded after a crash/restart.
- A switch that shows a frame from the wrong monitor, even transiently.
- Making the client's monitor list depend on physical outputs while privacy is
  active (a bystander's monitor must never be the thing streamed un-hidden).

## Constraints and facts (recon)

- `tr_privacy_t` holds **one** headless (`headless[64]`, `headless_block`,
  `headless_created`) and one `target[64]`; `moved[]` records `{ws, orig_id,
  from}` (`linux/src/host/tr_privacy.h:64–83`).
- Activation moves workspaces off **every** non-headless monitor onto the one
  headless and renumbers them into its Omarchy block
  (`tr_privacy.c:251–296`).
- Privacy is authoritative in two places, both using the **single** headless:
  the display list (`tr_host_status.c:97–106`) and the offer / session-display
  redirect (`tr_host_offer.c:266–292`, `tr_host_sessions.c:319–327`).
- The host snapshots privacy via `tr_host_privacy_snapshot` (returns one headless
  name; `tr_host.c:405–415`), and `tr_host.c:411` builds `headless_out` from
  `host->privacy.headless`.
- Session display switch already exists and works in place: client
  `selectDisplay` → `POST /api/sessions/{id}/display` → capture recreated on the
  new `display_id`, input re-targeted (`tr_host_sessions.c:305–385`;
  `web/app.js:365–461`). No new tab.
- Input injection follows the session's `display_id` via `tr_input_set_output`
  (`tr_host_sessions.c:360–363`, `tr_host_offer.c:358`), so switching the streamed
  output also switches where input lands.
- Headless names: capture headless is `TAILREMOTE`; privacy headless is
  `TAILREMOTE-PRIV` (`tr_privacy.h:62`); the `-PRIV` id is recognised as headless
  by capture (`tr_capture_internal.h:194–198`).
- Omarchy per-monitor workspaces: every monitor owns a block of ten ids and
  `Super+N` follows the focused monitor's block; a moved workspace must be adopted
  into the streamed output's block (`tr_privacy.c:231–296`).
- The web client already has an inline display switcher for 2–4 displays plus a
  "Displays" panel; both switch in place. The panel adds an explicit per-row
  "open in new tab" link (`web/display-switcher.js`,
  `web/panels.js:263–270`).
- Tests: pure controller unit tests exist (`linux/tests/test_privacy.c`); the
  controller is kept free of tr_hypr/tr_capture so it links there
  (`tr_privacy_hypr.c` is the production binding).

## Approaches considered

1. **One headless per physical monitor (chosen).** Create a headless output per
   non-headless monitor, move each monitor's workspaces onto its own headless,
   expose them to the client as "Monitor 1 / Monitor 2", and switch the captured
   output on selection.
   - Pros: true per-monitor isolation → no mixing; works with the existing
     switcher, session switch, and input targeting; resolution/refresh per
     monitor; the streamed output is still a headless, so the physical cover is
     untouched.
   - Cons: more Hyprland state (N outputs); the Omarchy block-adoption and the
     restore/recovery passes become per-output; more edge cases (sources with no
     workspaces, hotplug).
2. **One headless + refocus per monitor.** Keep a single headless; selecting a
   monitor focuses that monitor's active workspace on it.
   - Rejected: still one output, so the mixing/consistency problem (the observed
     symptom) remains.
3. **One union headless (both monitors at once).**
   - Rejected by the author: one monitor per time.

## Design (how)

### Data model (`tr_privacy_t`)

Replace the single-headless fields with a small array, one entry per physical
monitor that was hidden:

```
#define TR_PRIVACY_MAX_MONITORS 8
struct {
    char physical[64];      /* source monitor name (e.g. eDP-1) */
    char surface_name[96];  /* label shown to the client (monitor description) */
    char headless[64];      /* streamed output (e.g. TAILREMOTE-PRIV-1) */
    bool headless_created;  /* we own its removal */
    int  headless_block;    /* Omarchy block of the headless output, 0 = unknown */
    int  width, height, fps;
    float scale;
    int  active_ws;         /* workspace shown on the source at activation */
} monitors[TR_PRIVACY_MAX_MONITORS];
int monitors_n;
```

- `moved[]` gains the destination headless (name or index) so restore targets the
  right output: `{ ws, orig_id, from, headless }`.
- `tr_privacy_effective_display` becomes a lookup over `monitors[]`: given a
  requested id (a physical name, or a privacy headless id), return the mapped
  privacy headless id; return `requested` when privacy is inactive or the id is
  unknown.

### Naming

- More than one monitor: `TAILREMOTE-PRIV-<n>` (1-based) per monitor.
- Exactly one monitor: keep `TAILREMOTE-PRIV` (today's name) so existing
  behaviour, recovery, and the capture headless predicate are unchanged.
- Recovery's named discovery must match the `TAILREMOTE-PRIV` prefix, not just the
  exact name.

### Activation

For each non-headless monitor (in monitor order):

1. `ensure_headless` at that monitor's current mode (w/h/refresh) and scale.
   Record `headless`, `headless_created`, `headless_block` (learned from the
   workspace Omarchy placed on it), and `active_ws` (the workspace it shows).
2. Move that monitor's workspaces onto its own headless, recording each move's
   origin and original id (and the destination headless).
3. Focus the monitor's `active_ws` on its headless (releases the empty
   placeholder), then adopt every moved workspace into that headless's block
   (per-monitor renumber), recording the renumbered id.

After all monitors: draw the cover on every physical output (unchanged,
`tr_privacy_surface_draw_all`), then grab physical input (unchanged).

Failure handling is unchanged in spirit: roll back any partial change across all
monitors (undo moves, remove headlesses we created, unblock input), set the warn,
return non-zero with `active == false`.

### Display exposure (`/api/status`)

While privacy is active, list one entry per privacy headless and **withhold all
physical outputs** (as today). Each entry:

- `id` = the headless id (the streamed output).
- `name` = the source monitor's label (`surface_name`) so the client shows
  "Monitor 1 / Monitor 2" as the user knows them, not the internal `-PRIV` name.
- `isVirtual` = true (it is a headless); plus a marker field (e.g.
  `privacyMonitor: true`) so the client can treat these rows specially.
- `primary` = true for the entry whose source monitor was focused (so the initial
  connect resumes the focused screen); exactly one when any source exists.
- `width/height/pixelWidth/pixelHeight/refreshRate` from the headless (== source
  mode).

`tr_host_write_display_json` gains the privacy label/marker; `build_status_json`
iterates the privacy monitor array instead of the single headless.

### Selection and redirect

- Offer (`tr_host_offer.c`) and session display switch
  (`tr_host_sessions.c`): replace the "redirect any request to the one headless"
  with a mapping — a requested physical monitor id maps to **its** privacy
  headless; a request already naming a privacy headless passes through; an unknown
  id falls back to the primary privacy headless. Existence check and capture then
  target the mapped headless.
- `tr_host_privacy_snapshot` grows a form that returns the full monitor→headless
  map (or exposes the array under `privacy_mu`), so the status builder, offer, and
  session-display handlers share it. Lock order stays `privacy_mu → host->mu`.
- Switching between two privacy headlesses uses the existing session-display
  path: recreate capture on the new `display_id`, `tr_input_set_output` to it,
  force an IDR. Because each headless holds only its own monitor's workspaces,
  the new frame cannot contain the other monitor's work.

### Input targeting

Unchanged mechanism: input follows `s->display_id`. Selecting monitor 2 re-targets
injection to headless 2. Nothing new beyond the id resolution above.

### Restore and recovery

- Deactivate: for every privacy headless, move its workspaces back to the
  recorded source monitor (fallback: the primary source) and renumber back to the
  original id; then remove each headless we created. Report a non-zero result if
  any workspace could not be moved back, and leave that output (and the crash
  marker) in place for a later recovery.
- Recover (host restart / crash while active): discover **all** outputs named with
  the `TAILREMOTE-PRIV` prefix (excluding the host's capture headless), sweep each
  one's workspaces back, remove them, clear the cover and the input grab. Works
  with `moved_n == 0`.

### Client (web)

- The existing inline switcher already gives numbered buttons that switch in
  place for 2–4 displays; with per-monitor headlesses it now has two real entries,
  so "one monitor per time, switch in place" works without new chrome.
- Do not open a new tab for these: hide the per-row "open in new tab" link for
  privacy-monitor rows (`web/panels.js`), and keep selection on the in-place path
  (`main.onclick` / the inline switcher). This addresses the reported "new tab"
  (which is that link, not `selectDisplay`).
- Persistence: the client already stores the last display id
  (`tailremote.lastDisplay`) and, on load, prefers the routed id → last id →
  `primary` (`web/app.js:334–352`). With `primary` = the focused source monitor,
  the choice survives reloads.

## Decisions (mine, to confirm on review)

- **One headless per physical monitor**, named `TAILREMOTE-PRIV-<n>` when there is
  more than one (keep `TAILREMOTE-PRIV` for the single-monitor case).
- **Client shows monitor labels, not `-PRIV`**: `name` = source monitor label;
  `id` stays the internal headless (the `-PRIV` output remains what is streamed —
  the author confirmed this is expected).
- **In-place toggle, no new tab**: rely on the existing switcher; hide the
  "open in new tab" link on privacy-monitor rows.
- **`primary` = the focused source monitor**, so the first frame resumes it.
- **Marker field** `privacyMonitor` on the display JSON to let the client special-
  case these rows.

## What is left to the builder

- The exact `tr_privacy_t` shape and whether `effective_display` returns a name or
  a resolved index; keeping `tr_privacy.c` free of tr_hypr/tr_capture so
  `test_privacy` still links.
- The prefix-aware named discovery in `tr_privacy_recover`, and the per-headless
  sweep/restore loop.
- Per-headless Omarchy block adoption and the interactive timing (placeholder
  release before renumber), including the multi-output retry loop.
- Handling sources with zero workspaces (create the headless anyway so it is
  selectable, or skip it — recommend: create an empty headless so the monitor is
  still selectable), and monitor hotplug during a session (recommend: out of
  scope, documented).
- The status JSON field names and how the client distinguishes privacy-monitor
  rows (`privacyMonitor` vs reusing `isVirtual`).
- How the client renders two privacy entries: switcher numbering/labels, and
  whether to also add an explicit "Monitor 1 ⇄ Monitor 2" toggle button in the
  toolbar (recommend: rely on the switcher first).
- Rollback correctness across multiple partially-created headlesses.
- Test plan: extend `test_privacy.c` (fake ops) for N monitors — activate moves
  each monitor's workspaces to its own headless; selection maps a physical id to
  its headless; deactivate/recover sweep every headless and restore original ids;
  single-monitor path unchanged; rollback on a mid-way failure. Manual Hyprland
  verification with two outputs and `grim -o TAILREMOTE-PRIV-<n>`.

## Review resolutions (builder check)

A reviewer read this document and raised five places that would otherwise be
guessed. Settled here so the plan can proceed. Where these conflict with an
earlier section, these win. Items 1 and 3 are the ones most worth a second look.

1. **Crash/restart recovery of origin (my call).** An empty crash marker carries
   no map, so after a crash recovery could not restore the right monitor or the
   original ids — the anti-goal would be unachievable. Decision: the marker
   becomes a small JSON map, written at activation *before* mutating anything and
   removed on a clean release, holding per privacy output `{physical, headless}`
   and each moved workspace's `{ws_now, orig_id, from}`. Recovery reads it and
   restores exactly. When the marker is missing or unreadable (e.g. an older
   host), recovery falls back to naming/block reconstruction (headless
   `-PRIV-<n>` → n-th non-headless monitor; original id from the block math) and
   still never destroys an output that holds work.

2. **Client-facing label, and privacy rows in client paths (my call).**
   `tr_hypr_mon_t` carries no description, so `surface_name` comes from the
   physical monitor's entry in `tr_capture_list_displays` (its `name` is the
   hyprctl description, else the monitor name); the host can still list
   physicals internally while withholding them from the client. Privacy rows are
   marked `privacyMonitor: true`. Because they are headless, `isVirtual: true`
   would otherwise drag them into existing client paths: `selectDisplay` would
   POST a viewer-aspect `/api/displays/{id}/mode` resize, and the panel would
   offer a "remove virtual display" button (the host already 409s). Decision:
   exclude privacy rows from both client paths (no viewer-aspect resize, no
   remove), and have the host refuse mode changes on a privacy headless. This is
   required so selecting a monitor never resizes the streamed headless away from
   the source mode.

3. **Other headless displays while privacy is active (my call).** The list keeps
   the privacy-monitor rows and any user-created virtual displays, and excludes
   the host's internal capture headless. Physical outputs stay withheld. Only the
   privacy rows are special-cased in the client.

4. **Per-headless Omarchy blocks and collisions (my call).** Isolation does not
   depend on renumbering — separate outputs already give "no cross-monitor
   mixing"; renumbering only affects `Super+N` reachability. Decision: learn each
   headless's block from its placeholder as today and require the learned blocks
   to be distinct. If two outputs collide on a block (or the per-monitor config is
   absent, block 0), skip renumbering for the colliding output and keep its ids,
   with a logged warning — nothing to restore, so the anti-goal holds. Exact
   block-distinctness on a two-headless Omarchy host is to be verified during
   implementation.

5. **Determining the focused source monitor for `primary` (my call).** Read the
   `focused` flag from the monitor list the capture layer already uses
   (`tr_capture_displays.c` reads hyprctl's `focused` into `primary`); the privacy
   ops gain the same signal. Fallback when no monitor is focused or sessions are
   ambiguous: the first non-headless monitor.

## Size

A project: Linux/Hyprland host code (privacy controller, status JSON, offer,
session-display switch, recovery), web client changes, and unit + manual tests.
