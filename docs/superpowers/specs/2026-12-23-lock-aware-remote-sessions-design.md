# Lock-aware remote sessions (Linux / Hyprland)

Date: 2026-12-23
Status: draft (awaiting builder check + human approval)
Scope: TailRemote Linux host (`linux/`). Remote clients: web viewer and native apps.
Related: `2026-12-22-physical-display-privacy-design.md`,
`2026-12-23-privacy-surface-text-design.md`,
`2026-12-23-physical-input-grab-design.md`.

## Intent (the why)

Today a TailRemote Linux host has no awareness of the desktop lock state at all.
Two things the user wants are therefore missing:

1. **Remote-in while the host is locked.** Sit down at the machine, lock it, leave,
   and later connect from a phone/laptop: the session should be usable (unlock by
   typing the password at the streamed lock screen), instead of being a dead end.
2. **Back to locked when done.** When the remote session ends, the host should
   return to the locked state, so "I finished remoting and walked away" leaves the
   machine locked.

We also want idle/policy locking to not fight an active remote session (already
mostly true — see Current state).

The user has confirmed the desired semantics: **connect while locked → unlock from
the remote by typing the password → work → disconnect → host locks again**. They are
**not** asking for "keep the desktop live while it stays locked" (that is impossible
with `ext-session-lock-v1`, see Non-goals). The "locks again" behavior is a setting with
three modes (`off`/`restore`/`always`), so both "return to how I left it" and "always lock
after remoting" are available.

## Current state (what exists, verified on the target machine)

- **Input is compositor-mediated, never uinput.** Native Wayland: `zwp_virtual_keyboard_v1`
  / `zwlr_virtual_pointer_manager_v1` (`linux/src/tr_input_wayland.c`). Portal: libei/EIS
  (`linux/src/capture/tr_portal_eis.c`) or the D-Bus `NotifyKeyboard*` fallback. Because
  input goes through the compositor, it is delivered to **whatever surface has focus —
  including a session-lock surface**. So a remote client can already *type at the lock
  screen* (needs an explicit manual verification, see Verification).
- **Idle-lock and sleep are already inhibited while a session is live**:
  `zwp_idle_inhibit_manager_v1` (`tr_input_wayland.c:666`) and
  `systemd-inhibit --what=idle:sleep --mode=block cat` (`linux/src/tr_omarchy.c:585-586`),
  driven by `tr_host_refresh_idle_inhibit_locked` (`tr_host.c:188`) and
  `tr_host_sync_sleep_inhibit` (`tr_host.c:196`).
- **No lock awareness anywhere:** no `loginctl`, `LockedHint`, `ext-session-lock`,
  `hyprlock`, or `org.freedesktop.login1` usage in `linux/src`/`linux/include`.
  Locking appears only as a documented limitation (`linux/README.md:147-150`).
- **The privacy feature** moves workspaces to a headless output, covers physical
  displays, and (with `tailremote-guard`) grabs physical input, on the first session
  and releases on the last (`tr_host_privacy_maybe_activate` `tr_host_offer.c:266`,
  `tr_host_privacy_maybe_release` `tr_host.c:397`). It hooks purely off the host's own
  session table — no logind/DBus watcher.
- **Blocking pieces already present:** `libsystemd` is optional but linked
  (`TAILREMOTE_HAS_SDBUS`, used for the portal path); `sd-login` is already used by the
  guard (`linux/src/guard/tr_guard_auth.c`); process spawn helper exists
  (`tr_proc.c`, `tr_omarchy.c`); session-end hooks already exist.

### Target machine specifics (Omarchy / Hyprland, verify before relying)

- Lock trigger is a **Quickshell plugin** (`omarchy system lock` → `omarchy-shell lock lock`,
  `ext-session-lock-v1` + PAM auth). There is **no `hyprlock`/`swaylock` binary** installed.
- `hypridle` is configured to **never lock** (only DPMS-off after 5 min).
- **`loginctl lock-session` does NOT lock this host** — nothing listens to the logind
  `Lock` signal.
- Lock detection available: `omarchy hyprland session locked` (exit 0 = locked, based on
  `hyprctl -j monitors` `solitaryBlockedBy` containing `LOCK`), and logind `LockedHint`
  (`loginctl show-session <id> -p LockedHint`) if the locker sets it (unverified here).

## Goals

- A remote session is usable when the host is locked: the remote can unlock by typing
  the password at the streamed lock screen, then work normally.
- When the last remote session ends, an **opt-in** setting (`off`/`restore`/`always`)
  re-locks the host.
- The lock command is **configurable** and autodetected; no hard dependency on any one
  locker, no root.
- A live **lock-state** is available to the host (for decisions, `status`, logging, and
  a future client indicator).
- Idle/policy locking does not fire during an active remote session (keep the existing
  inhibit correct and documented).
- The privacy feature and lock-on-disconnect compose without stranding workspaces or
  exposing the desktop.

## Non-goals

- Streaming the **live desktop while it stays locked** for the person in the room. Under
  `ext-session-lock-v1` the compositor renders only lock surfaces, so this needs a second
  seat/session (a different, much larger feature). Explicitly out.
- **Unlocking without a password** / bypassing auth / sending the password to the client.
  We never handle or transmit the credential; the user types it into the streamed lock
  screen, exactly as at the machine.
- Non-Hyprland/Omarchy compositors get **best-effort** detection/locking only.
- Changing the privacy feature's core activation/release behavior.

## Anti-goals (failure modes to design against)

- **Locking the user out.** Never end a state where the machine is locked and there is no
  viable input path (remote, or physical once the guard releases).
- **Locking without consent.** Lock-on-disconnect is default **off** and only acts on a
  real session end; a crash must not leave an unexpected lock (locking is fine, locking
  *mid-crash without a client* is acceptable only because it is the configured behavior).
- **Fighting the user's explicit lock.** If the user manually locks (or the remote does),
  we do not auto-unlock it.
- **Half-restored desktop.** Lock must not interfere with the privacy release that returns
  workspaces to the physical output.

## Constraints

- Linux / Hyprland only, like the privacy feature. Opt-in, default off.
- No new hard dependencies. Use the existing optional `libsystemd`, `tr_proc` spawn, and
  CLI autodetection. The host stays unprivileged.
- Must not require a specific locker binary; autodetect and allow override.
- Must not regress when the feature is off or on non-systemd/non-Hyprland setups.

## Approaches considered

1. **Lock-state awareness + configurable lock-on-disconnect + keep the existing inhibits.**
   Detect lock (logind `LockedHint` and/or compositor probe), expose it, and on the last
   session end run an autodetected/overridable lock command. Rely on the already-present
   compositor-mediated input for remote unlock. *(chosen)*
2. **`loginctl lock-session` only.** Portable in principle, but **does not work on the
   target machine** (nothing honors the logind `Lock` signal). Rejected as the primary
   mechanism; kept only as an autodetect fallback.
3. **Spawn `hyprlock` directly.** Not installed here; couples to one locker. Rejected as
   primary; kept as a fallback for other machines.
4. **Host-side "Remote Unlock" (unlock without a password).** Mirrors the Windows feature,
   but bypasses the lock, needs a consent model, and the compositor may ignore logind
   `Unlock`. Rejected for now (documented as a possible future opt-in), because it directly
   contradicts the "the lock is a real barrier" property the user wants.
5. **Second seat / separate compositor session for remote.** Makes the host lock irrelevant
   but is not "the same desktop", is heavy, and overlaps a different (virtual-display)
   feature. Rejected.

**Chosen:** approach 1. It satisfies the exact semantics the user asked for, reuses the
input path and session-end hooks that already exist, adds no hard dependency, and keeps the
lock a real lock.

## Design

### Setting (host settings file, like `privacyHidePhysical`/`privacyText`)

- `lockOnDisconnect` (string, one of **`off`** | `restore` | `always`, default **`off`**) —
  what to do when the last remote session ends:
  - `off` — never auto-lock.
  - `restore` — lock only if the host was **locked when the first remote session of the
    current group connected** (return to the state the user left it in). Does nothing if
    the desktop was unlocked at connect.
  - `always` — lock on every last-disconnect regardless of the prior state.
  Linux/Hyprland only; opt-in; not in the Hub UI (set in
  `~/.config/tailremote/settings.json`, applied on restart), matching the privacy settings.
- `lockCommand` (string, default empty) — an explicit command to lock the host. When empty,
  autodetect (below). Kept for machines whose locker we cannot guess.
- Both are loaded/saved with the same patterns as `tr_settings_load_privacy_hide_physical` /
  `tr_settings_load_privacy_text` (`linux/src/tr_settings.c`), preserving sibling keys. An
  unrecognized `lockOnDisconnect` value is treated as `off` (with a warning).

The tri-state (rather than a bool) is deliberate: `restore` matches "remote while locked →
back to locked when done", `always` is the stricter "walked away, so lock it", and both are
available without a recompile.

### Lock command selection (pure, testable)

A pure function decides the command from (override, autodetect candidates present):

1. If `lockCommand` is set → use it verbatim.
2. Else if an Omarchy session is present (`omarchy` on PATH and the `system lock`
   subcommand exists) → `omarchy system lock`.
3. Else if `loginctl` is present → `loginctl lock-session`.
4. Else if `hyprlock` is present → `hyprlock`.
5. Else if `swaylock` is present → `swaylock`.
6. Else → no command (log a warning once; do not fail activation).

The decision is a pure function over "which commands exist" + the override + the mode, so it
is unit-testable without a running session.

**Execution.** The selected command string is run through `/bin/sh -c "<command>"` (one
string contract for both the override and the autodetected candidates, so arguments work
without a bespoke argv splitter). It is spawned **detached** (fork/exec, no wait, no shell
job control), mirroring the `systemd-inhibit` spawn in `tr_omarchy.c:584-594`. The child
**inherits the host's environment** — the same environment that already lets the privacy
feature drive `hyprctl` (so `HYPRLAND_INSTANCE_SIGNATURE`, `WAYLAND_DISPLAY`,
`DBUS_SESSION_BUS_ADDRESS` are present). If the environment were missing, autodetected
`omarchy system lock` would silently no-op; this is why it is a named risk, not an
assumption.

**Which session.** Detection and the `loginctl lock-session` fallback target the host's own
graphical session (the one carrying `XDG_SESSION_ID` / the Hyprland instance the host talks
to), not a different seat.

### Lock-state detection

A small module (e.g. `linux/src/host/tr_lock.c` / `.h`) exposing:

- `bool tr_lock_is_locked(void)` — best-effort current state.
- A way to (re)query on demand and, when `TAILREMOTE_HAS_SDBUS` is available, subscribe to
  `org.freedesktop.login1.Session` `Lock`/`Unlock` signals on this session (and/or poll at a
  low rate) so the value stays fresh. On non-sdbus builds, poll `loginctl show-session
  <id> -p LockedHint` via `tr_proc`, and on Hyprland additionally treat
  `omarchy hyprland session locked` / `hyprctl -j monitors` `solitaryBlockedBy` containing
  `LOCK` as evidence (this machine's actual source of truth).

Used for: skipping a redundant lock when already locked, `tailremote status`, logging, and
a future client indicator. It is **not** on any critical path that can lock the user out.

### Host wiring (session lifecycle)

- **Arming rule.** Record, per host, an `armed` flag plus (for `restore`) the lock state at
  the moment the **first actually-connected session** of the group appears. Only a
  session that was **published and connected** arms it — not a reserved-but-aborted offer,
  not a programmatic/control detach (token rotation, `tr_host_http.c:272-307`), not a
  session replacement (which goes 1→1).
- **Firing rule.** Fire only on the transition **≥1 connected → 0 connected**, on the reap
  and normal-teardown paths (the same paths that call `tr_host_privacy_maybe_release` /
  `tr_host_refresh_idle_inhibit_locked`: `tr_host.c:397,441-449`, `tr_host_sessions.c`,
  `tr_host_offer.c`). **Never** on `tr_host_stop` / restart / upgrade (which call
  `tr_privacy_deactivate` directly, not the release helper) — otherwise every
  `systemctl --user restart tailremote-host` would lock the machine.
- **Debounce.** Debounce the zero-transition by a short grace (order ~1–2 s) so churn or a
  fast reconnect does not lock. Exact window is left to the builder.
- **Decision.** `off` → never fire. `always` → fire. `restore` → fire only if the flag
  recorded at first connect was "locked". If armed and firing, spawn the selected lock
  command detached (see execution above).
- **Ordering with privacy:** **release privacy first** (restore workspaces to the physical
  output, drop the cover, release the guard), **then lock**. This keeps the "workspaces
  return" guarantee intact; the lock surface simply covers the restored desktop.
- **If the privacy release fails** (`tr_privacy_deactivate` returns `-1`, workspaces
  stranded on the headless, marker kept for next-start recovery): **still lock** and log a
  warning. The requested end-state is a locked machine; a locked session does not block the
  existing crash-recovery path on the next host start.
- **On first session connect while the host is locked:** privacy is **deferred** (see
  below). The stream shows the physical output, which carries the lock surface; the remote
  types the password to unlock.
- The existing idle/sleep inhibits stay as they are; this design only adds the disconnect
  lock and the detection/exposure.

### Privacy interaction (explicit)

- **Connect while locked: privacy is deferred, not activated.** The lock surface already
  covers the physical output, so the privacy cover is redundant, and activating privacy
  would only create a headless output that may not receive a lock surface. Instead the host
  streams the **physical** output until the host unlocks; when the lock state changes to
  unlocked (detected by the lock module), privacy activates then — it moves workspaces to
  the headless output and covers the physical displays, mid-session. This deliberately
  avoids depending on "does a locker draw a lock surface on a headless output created after
  it locked", which is uncertain and would otherwise be the load-bearing assumption of the
  whole remote-unlock story.
  - Risk: activating privacy mid-session switches the capture target while the client is
    connected. This is new (activation previously happened before capture). The builder must
    confirm the capture target can change mid-stream, or choose a fallback (e.g. skip privacy
    for the whole session if it began locked, and document that).
- **Lock mid-session** (user or remote triggers the locker): the lock covers the streamed
  output too; the remote types the password to unlock. Privacy stays as it is; no host
  action required.
- **Ordering with the guard:** the guard `EVIOCGRAB`s physical input only and is released on
  the host's socket EOF / when privacy releases — unchanged. The remote input path is virtual
  devices the guard never grabs.
- The `linux/README.md:147-150` claim that "with input grabbed neither side can type the
  password" must be **re-verified**: remote input is injected via virtual devices that the
  guard never grabs, so it should remain typeable. If verification shows a real gap, that
  becomes its own fix; it is not assumed away here.

### Docs

- `linux/README.md`: a new subsection under the privacy area (or its own short section)
  documenting `lockOnDisconnect` (`off`/`restore`/`always`) + `lockCommand`, the autodetect
  order, the locked-host workflow, Linux/Hyprland-only + opt-in + default-off, and the
  same-seat limitation.
- `tailremote status` / journal: surface the detected lock state and whether a disconnect
  lock is armed.

## Decisions settled after the builder check

1. **Lock-on-disconnect is tri-state**, not a bool: `off` | `restore` | `always`, default
   `off` (see Setting). `restore` is the documented primary behavior.
2. **Arming/firing**: only a published, connected session arms; only a
   `≥1 connected → 0 connected` transition fires, debounced, never on host stop/restart/
   upgrade, token rotation, or 1→1 replacement.
3. **Failed privacy release still locks**, with a warning.
4. **Privacy is deferred while the host is locked** and activates on unlock, so we never
   depend on a lock surface appearing on a headless output created after the lock.
5. **`lockCommand` runs via `/bin/sh -c`**, spawned detached, inheriting the host's
   environment (the same one that already drives `hyprctl`).

## What is left to the builder

- Exact module boundary for detection (new file vs. folded into `tr_host.c`) and the precise
  sdbus subscription vs. polling implementation.
- The autodetect probe for "Omarchy `system lock` exists" (e.g. `omarchy commands` grep vs.
  binary presence) and how to run it without slowing startup.
- Whether/how to add a client-visible "host locked" indicator (protocol change) — deferred;
  not required for the core behavior.
- The exact debounce window for the zero-transition.
- Whether the capture target can be switched mid-session for the deferred-privacy path, or
  whether the documented fallback (skip privacy for a session that began locked) is needed.
- Test seams and the exact pure-function signatures.

## Verification

- **Unit:** lock-command selection (override, each fallback, none) and the
  should-lock-on-disconnect decision (all three modes, armed/not, locked/flat) as pure
  functions.
- **Manual E2E (needs a real client, on the target host):**
  1. Lock the host (`omarchy system lock`). Connect from a native client. The stream shows
     the lock screen; **type the password from the remote and confirm it unlocks** (this
     validates the compositor-mediated input path to the lock surface, including while the
     privacy guard is holding). Confirm privacy activates on unlock (workspaces move).
  2. `lockOnDisconnect: restore`, host locked at connect: disconnect → host locks again
     (`omarchy hyprland session locked` exits 0 / `LockedHint=yes`).
  3. `lockOnDisconnect: restore`, host **unlocked** at connect: disconnect → host stays
     unlocked.
  4. `lockOnDisconnect: always`, host unlocked at connect: disconnect → host locks.
  5. `lockOnDisconnect: off`: disconnect → never locks.
  6. `systemctl --user restart tailremote-host` while a session is live/just ended → **no**
     lock (stop path does not fire).
  7. With privacy on: connect while locked → unlock → create a window → disconnect →
     confirm workspaces returned to the physical output **and** the host is locked.
  8. Non-Hyprland/absent-locker machine: feature off-or-on does not break the host (warn,
     no lock).
- **Regression:** feature off behaves exactly as today (no spawn, no probe side effects).

## Accepted risks / open questions

- Lock-state detection is inherently heuristic across locker implementations (logind
  `LockedHint` vs. compositor probe). We treat it as advisory, never as a gate that can
  strand the session.
- `loginctl lock-session` is a portable *fallback* but is known not to lock the target
  machine; the Omarchy command is the primary path there.
- Whether the streamed lock screen accepts remote input **must** be confirmed by hand; the
  whole "unlock from the remote" story rests on it.
