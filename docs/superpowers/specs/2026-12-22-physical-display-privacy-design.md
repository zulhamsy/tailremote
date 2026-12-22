# Physical display privacy while a remote session is active

Status: draft — awaiting approval
Scope: Linux / Hyprland first (Omarchy). macOS / Windows later.
Author: Zulham Syafrawi (with agent assistance)

## Intent

When a client connects to the host, the host's **physical screen** should look
locked / hidden, while the remote client keeps working on the host's **actual
desktop** — the same apps and windows that were already open. The remote session
"resumes the host's work"; the physical monitor does not show it.

The purpose is **privacy from someone physically at the machine**: a bystander
standing at the host should not be able to see what is on screen during a remote
session.

## Goals

- On the **first** client connect (opt-in), the physical monitor stops showing the
  working desktop.
- The remote client sees and controls the host's **existing** work (windows /
  workspaces), not a blank desktop.
- On the **last** disconnect, the desktop returns to the physical monitor as it
  was, and the privacy surface disappears.
- Reuses the existing virtual-display + capture pipeline; does not regress the
  case where a user deliberately selects a display.
- Opt-in, **default off**.

## Non-goals

- Blocking local keyboard/mouse (input capture / grab). Future phase.
- macOS / Windows support. Future phase.
- Hiding the host from the **remote** client (that is authentication's job).
- Shipping a real OS lock (`hyprlock`). It is compositor-global and would lock the
  streamed output too, which defeats the goal.

## Anti-goals (these would make it a failure even if it "works")

- Losing, closing, or renumbering the user's workspaces/windows after a session.
- Leaving the desktop stranded on the headless output after a crash or restart.
- Fighting TailRemote's own DPMS wake logic.
- Making the compositor unusable if the privacy surface fails to draw.

## Constraints and facts (from a spike on this machine)

Hyprland **0.57.2** on Omarchy 4.6.1, Lua-based configuration:

- Runtime changes go through `hyprctl eval` with `hl.monitor({...})` /
  `hl.dispatch(hl.dsp...)`. The legacy `hyprctl keyword monitor ...` returns
  `unknown request`.
- Headless output + capture works: `hyprctl output create headless TAILREMOTE`,
  then `grim -o TAILREMOTE` produced a valid frame.
- Moving a workspace works:
  `hyprctl eval 'hl.dispatch(hl.dsp.workspace.move({ workspace = 2, monitor = "TAILREMOTE" }))'`.
- **Disabling** the physical monitor (`hl.monitor({output="eDP-1", disabled=true})`)
  does **not** migrate workspaces to the headless output; the headless gets a fresh
  empty workspace and existing workspace ids are renumbered. Fragile for restore.
- `tr_capture_wake_dpms` (`linux/src/capture/tr_capture_displays.c:554`) dispatches
  DPMS `on` for **all** monitors on capture init, so a DPMS-off physical monitor is
  fought and would wake up.
- Session lifecycle hooks already exist and are called on connect/disconnect:
  `tr_host_refresh_idle_inhibit_locked` / `tr_host_sync_sleep_inhibit`
  (`tr_host_media.c`, `tr_host_sessions.c`, `tr_host_offer.c`, `tr_host.c`).
- Settings persist via `tr_settings` (config dir), following the
  `tr_settings_load_* / tr_settings_save_*` pattern (`linux/src/tr_settings.h`).
- The host already owns a Wayland layer-shell client for its panel (`tr_panel`),
  which can be reused to draw the privacy surface.
- Virtual-display lifecycle/leases already exist (`tr_vdisp*`, `tr_host_sessions.c`),
  so headless creation/removal must not fight that logic.

## Approaches considered

1. **Disable the physical monitor on connect.**
   Rejected: no workspace migration; workspace renumbering; fragile restore.
2. **DPMS-off the physical monitor.**
   Rejected: fought by `tr_capture_wake_dpms`, so it does not stay off.
3. **Chosen:** move the physical monitor's workspaces onto the headless output,
   stream the headless output, and draw a fullscreen privacy surface on the
   physical output. Restore by moving the workspaces back and removing the surface
   on last disconnect, with a recovery pass on host start.

Why 3 wins: the streamed output (headless) is independent of the physical output,
so whatever we show on the physical is never captured; and we never disable an
output, so restore is a workspace move plus removing a surface.

## Design (how)

### Setting
- New opt-in boolean, e.g. `privacy_hide_physical` (default `false`), persisted
  with the existing settings mechanism. CLI/flag toggle first; UI later.

### Activation (first session is published)
Trigger in the **offer / session-publish path, before capture starts**, so the
physical output is hidden before the first frame is streamed. (Triggering on the
later RTC `connected` flag would leave a brief window where the working desktop is
visible, and would re-arm on transient reconnects.) If the setting is on and the
compositor supports the Lua API:

1. Ensure the headless output `TAILREMOTE` exists (reuse
   `tr_capture_ensure_headless`), created at the **source physical monitor's
   current mode (resolution + refresh) and scale**, so window sizes and layout are
   preserved.
2. **Snapshot**: the physical target monitor and the set of workspace ids currently
   on it (`hyprctl -j monitors` / `hyprctl -j workspaces`).
3. Move each snapshotted workspace to `TAILREMOTE`
   (`hl.dsp.workspace.move`).
4. Point capture at `TAILREMOTE` and make privacy **authoritative**: withhold
   physical outputs from the display list and redirect any client display request
   to the headless output.
5. Draw the privacy surface on the physical output.

### Deactivation (last session is torn down / reaped)
Release when the **last session is actually torn down/reaped**, not on a transient
RTC disconnect (`connected = false`), so a momentary blip does not move workspaces
back and thrash the layout.

1. Move **every workspace currently on the headless output** back to the original
   monitor — not only the snapshotted ids — so work created during the session is
   not stranded on the headless output.
2. Remove the privacy surface.
3. Remove the headless output if the host created it (coordinate with `tr_vdisp`).

### Recovery
On host start, if a "privacy active" marker is present (crash while active), run
the deactivation restore before serving sessions.

### Privacy surface
- A fullscreen Wayland layer-shell surface on the physical output, drawn by the
  host (reuse `tr_panel`'s Wayland/layer-shell setup): a dark background plus a
  short "TailRemote — remote session active, display hidden" message.
- Input-transparent (pass-through) so local input keeps working in the MVP.
- Never captured, because capture streams the headless output.
- Opaque and full-coverage, drawn **above the host's own panel layer** (`tr_panel`),
  so the panel (which may show session/peer information) is not visible while
  privacy is active.

## Decisions (confirmed)

- **Privacy is authoritative over the client's display choice.** While privacy is
  active, physical outputs are withheld from the display list (`/api/displays`) and
  any client display request is redirected to the headless output; the client's
  advertised resolution follows the headless mode. May require a small host API/UI
  change so the client reflects what it actually gets.
- **Failure handling: rollback + continue + warn.** If headless creation or the
  workspace move fails, roll back any partial change, keep the session usable, and
  surface a clear warning (session UI / status) that privacy is not active. The
  connection is not refused.

## What is left to the builder

- Robust workspace snapshot/restore: multiple workspaces, special workspaces,
  multiple monitors, and Hyprland's workspace renumbering.
- Correct interaction with existing virtual-display leases and cleanup (`tr_vdisp`).
- Where the setting is surfaced (CLI flag vs settings file vs Hub/web UI).
- Privacy-surface rendering details, and which monitor to target when several are
  present.
- Test strategy: C contract tests for the state machine; E2E on Hyprland via the
  existing harness; manual verification with `grim`.
- Naming of the setting, marker file, and functions.

## Size

A medium project: Linux/Hyprland host code plus a small settings/UI surface.
