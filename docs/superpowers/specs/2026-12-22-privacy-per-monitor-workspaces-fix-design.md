# Design: privacy + Omarchy per-monitor workspaces (Bug 2)

Status: proposal — awaiting author decision before implementation.
Context: `feat/privacy-physical-display-on-remote-connect`, Omarchy 4.6.1 /
Hyprland 0.57.2.

## Symptom

While privacy is active, the streamed (client) workspace behaves wrongly: the
workspace that was moved is not the one `Super + N` reaches; switching
`Super + 1` then `Super + 2` lands on a *new/empty* workspace 2 instead of the
original, and the original can be yanked back to the physical screen.

## Root cause (confirmed on this machine)

Omarchy ships per-monitor workspaces (`/usr/share/omarchy/default/hypr/monitor-workspaces.lua`):

- Every monitor owns a **block of ten** workspace ids (panel = 1-10, next
  monitor = 11-20, …); the block is keyed by monitor identity and persisted in
  `~/.local/state/omarchy/monitors/workspaces`.
- `Super + N` runs `o.workspaces.focus(N)`, which targets the **focused
  monitor's** block (`M.workspace_id(monitor, slot)`).
- `o.workspaces.reclaim()` moves a workspace of a monitor's block back if it is
  found elsewhere; `reconcile()` runs on monitor add/remove.

The privacy controller (`linux/src/host/tr_privacy.c`) moves the physical
monitor's workspaces onto the headless output `TAILREMOTE-PRIV`, **keeping their
original ids**. On this machine eDP-1 owns block 0 (ids 1-10) and
`TAILREMOTE-PRIV` owns block 71 (ids 711-720), so a moved workspace (e.g. id 2)
is a *foreign guest* on the headless:

1. The physical monitor is left empty → Hyprland/Omarchy fill it with a
   workspace from its own block.
2. `Super + N` from the client targets the **focused** monitor (eDP-1). It never
   addresses the moved workspace; `reclaim()` actively moves it **back** to the
   physical screen. The streamed headless is left with nothing.

Live confirmation: eDP-1 had workspace 1 (empty) and `TAILREMOTE-PRIV` had
workspace 2 (the user's window) right after activation; a `Super + 2` moved
workspace 2 back to eDP-1.

This is the open item the original design flagged: *"Robust workspace
snapshot/restore … Hyprland's workspace renumbering."*

## Requirements

- From the client, `Super + 1..10` reaches the swapped-in workspaces, matching
  the labels the Omarchy bar shows.
- The physical monitor keeps showing the privacy surface (never the desktop).
- On the **last** disconnect the desktop returns with the **same workspace
  numbers/ids** it had before (anti-goal: no renumbering left behind).
- Degrade safely on plain Hyprland / non-Omarchy (feature still streams, keybind
  integration is a no-op).

## Options

### A. Adopt moved workspaces into the headless block, focus the headless
After moving each physical workspace to the headless:
- focus the headless monitor (`hl.dsp.focus({ monitor = "TAILREMOTE-PRIV" })`),
  so client input and `Super + N` act on the headless's block; and
- renumber the moved workspaces into the headless's block slots
  (`hl.dsp.workspace.change_id`), recording `moved_original_id` for each.

On deactivate, move everything back to the physical monitor and renumber each
back to its recorded original id.

- Pros: works with Omarchy's model unchanged; `Super + N` and the bar agree;
  fully reversible.
- Cons: ids change *during* the session; must restore exactly or the anti-goal is
  violated; needs the headless block (query the state file or derive
  `block_of_id`); must avoid racing Omarchy's own `reconcile`.

### B. Delegate to Omarchy's own logic
Move the workspaces, then invoke `o.workspaces.reconcile()` so Omarchy adopts
them into the headless block and settles both monitors; record originals and
reconcile-rewrite them back on deactivate.

- Pros: reuses Omarchy's tested placement/renumber code; stays aligned as
  Omarchy evolves.
- Cons: Omarchy's `adopt`/`merge` does not remember a foreign workspace's origin,
  so the host must still record and restore ids; couples the host to an Omarchy
  internal API (`o.workspaces`).

### C. Give the headless the physical monitor's block
Make `Super + N` on the headless resolve to the physical block (ids 1-10), so the
moved workspaces stay put and no renumbering is needed.

- Pros: ideal — the client's numbers match the original exactly; nothing to
  restore.
- Cons: Omarchy assigns one block per monitor identity; a headless output cannot
  carry the physical monitor's make/model/serial, and two monitors may not share a
  block. Would require an Omarchy change to allow an "alias/continuation" output.

### D. Capture the physical output, exclude the privacy surface
Keep workspaces on the physical monitor (Omarchy untouched) and stream that
output, drawing the cover as a surface the capture omits.

- Pros: no workspace movement at all; `Super + N` just works.
- Cons: wlr-screencopy / ext-image-copy-capture / portal all capture the
  composited output including layer-shell, so the cover cannot be excluded today.
  Not viable with current capture paths.

## Recommendation

- Short term, **Option A**, gated to Omarchy (detect the per-monitor config):
  focus the headless, record `workspace id → original id`, renumber into the
  headless block for the session, and renumber back on release. This removes the
  user-visible bug (client keys reach the swapped workspaces) while keeping the
  physical screen covered and the restore exact.
- Medium term, pursue **Option C** with Omarchy upstream: let an output declare
  itself a *continuation* of another monitor's block. That is the only design
  where the client's workspace numbers match the originals with no renumbering.

## Open questions for the author

1. Is renumbering during the session acceptable if it is restored exactly? (The
   anti-goal only forbids *leaving* renumbering behind.)
2. Should the host hard-depend on `o.workspaces`, or detect and no-op when the
   per-monitor config is absent (plain Hyprland)?
3. Is the privacy headless meant to be the focused monitor for the session (so
   client input lands on the streamed workspaces), or does input routing already
   handle that separately?
