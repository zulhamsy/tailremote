# Design: privacy headless workspace layout orientation

Status: approved — approach 1 selected by author.
Scope: Linux / Hyprland (Omarchy) privacy headless outputs.
Builds on: `2026-12-30` rotated-monitor effective-size fix.

## Intent

When privacy streams a rotated (portrait) monitor, the remote client must see
the same layout orientation as the physical monitor. On Omarchy, the display
panel adds a per-monitor workspace rule for vertical monitors
(`m[DP-3]` -> `layout_opts = { orientation = "top", direction = "down" }`, used
by the scrolling and master layouts). Privacy moves workspaces to a differently
named headless output (`TAILREMOTE-PRIV-*`), so that rule stops matching and
scrolling falls back to horizontal (`direction = "right"`).

## Goal

Give each privacy headless output the same vertical layout orientation as its
portrait source monitor before workspaces are moved onto it, and disable the
rule when that headless is no longer used.

## Non-goals

- Parsing or copying arbitrary workspace rules from Hyprland user config.
- Changing the client rendering layer.
- Changing privacy headless naming, mode sizing, or non-Hyprland backends.

## Approach

Use Hyprland's runtime Lua workspace-rule API through `tr_hypr_run_eval`:

- Vertical source (effective `height > width`): create/update a workspace rule
  for `m[<headless>]` with `layout_opts = { orientation = "top",
  direction = "down" }`, and keep the returned rule handle in a per-headless
  Lua global so it can be disabled later.
- Non-vertical source or cleanup: disable the stored rule handle
  (`set_enabled(false)`) and clear the Lua global.

The pure privacy controller calls an optional
`set_headless_orientation(headless, vertical)` op after each successful
`ensure_headless` (before workspace moves), on activation rollback, on
deactivation after the headless is emptied/removed, and on crash recovery after
a stranded headless is emptied/removed. Failures are best-effort and never fail
activation or restore.

## Constraints

- Keep `linux/src/host/tr_privacy.c` free of `tr_hypr` / `tr_capture` includes.
- C builds with `-Wall -Wextra -Werror`; tests compile with `-UNDEBUG`.
- Lua expressions are built by a pure helper in `tr_hypr.c` and unit-tested
  without a live compositor.
