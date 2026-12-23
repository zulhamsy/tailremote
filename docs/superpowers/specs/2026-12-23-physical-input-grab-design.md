# Physical input block while privacy is active (privileged input guard)

Status: draft — awaiting approval.
Scope: Linux / Hyprland (Omarchy) host. macOS / Windows later.
Author: Zulham Syafrawi (with agent assistance).
Builds on: `feat/privacy-physical-display-on-remote-connect`.

## Intent

While privacy is active (the physical display is covered during a remote
session), the **physical keyboard and pointer still work** — anyone standing at
the machine can type into and click the hidden desktop. Make that impossible:
while privacy is active, the host grabs the physical keyboards **and** pointing
devices, so local input does nothing, while the remote client keeps working (its
input is injected through the virtual keyboard/pointer, not the grabbed
devices).

## Goals

- While privacy is active, a person at the machine cannot type or click into the
  desktop.
- The remote session is unaffected (virtual injection).
- Released cleanly on session end, host stop, host restart, **host crash**, or a
  guard crash (input must come back).
- Never leave the user locked out of their own machine.
- Opt-in; only while privacy is on.

## Non-goals

- Blocking power/reset (impossible from userspace).
- macOS / Windows.

## Anti-goals

- Leaving input grabbed after privacy ends, or after **any** crash (host, guard,
  or session death).
- A guard reachable by any local process (a grab is a denial-of-input primitive;
  only the active session owner may ask).
- A silently partial or silently ineffective block (the user must not believe
  privacy is complete when it is not).
- Making the host itself privileged.

## Constraints and facts (recon)

- The `tailremote-host` user service is **unprivileged**: no caps, and the user
  has **no access** to `/dev/input/event*` (root:input 0660, no ACL). It cannot
  `EVIOCGRAB` in-process.
- The host runs as the **active seat0 graphical-session owner** (verified:
  session 1, uid 1000, seat0).
- No local input remapper (keyd/kmonad/input-remapper) and no omarchy-rdp-guard
  are present on this machine, but both are plausible elsewhere (see Limitations).
- omarchy-rdp's `omarchy-rdp-guard` is the reference: a root system service with
  a socket, an evdev backend (enumerate `/dev/input/event*`, filter real physical
  devices: bus ≠ `0x06`, not power/sleep buttons, has keys/pointer; `EVIOCGRAB`
  each; udev hotplug monitor; ungrab on stop; fail-closed), `SO_PEERCRED`-gated
  to the active seat0 owner (uid 0 never accepted), sandboxed unit
  (`ProtectSystem=strict`, `PrivateNetwork=yes`, `ProtectHome=read-only`,
  `CapabilityBoundingSet=CAP_DAC_OVERRIDE CAP_SYS_ADMIN`).
- `EVIOCGRAB` is released when the holding fd closes (process exit) — a **guard**
  crash cannot leave input dead. A **host** crash does not stop a
  socket-activated system guard, so liveness must be handled explicitly (below).
- Session lifecycle hooks exist: `tr_host_privacy_maybe_activate` /
  `_maybe_release` (`tr_host.c`), `tr_privacy_recover` on host start.

## Approaches considered

1. **Privileged helper (chosen).** Small root system service + socket; grabs and
   releases on request; `SO_PEERCRED`-gated; crash-safe. Keeps the host
   unprivileged. Matches omarchy-rdp.
2. Grant the host **`/dev/input` access** (`input` group / udev rule) and grab
   in-process. Less code, but grants broad always-on device access and moves a
   root-equivalent primitive into the network-facing service. Rejected.
3. **No block** (screen cover only). Rejected — the gap this addresses.

## Design

### Processes and units
- **`tailremote-guard`** (new): root system service, owns the grab.
- `tailremote-guard.socket` (system): `ListenStream=/run/tailremote/guard.sock`,
  `SocketMode=0666`, `DirectoryMode=0755`.
- `tailremote-guard.service` (system): `Type=simple`,
  `Requires=`/`After=` the socket, sandboxed like omarchy-rdp-guard,
  `Restart=on-failure`, `RuntimeDirectory=tailremote`.
- **`tailremote-host`** (existing user service): asks the guard; unprivileged.

### Protocol
Newline-delimited text over the socket, on a **persistent per-privacy-session
connection** (see Liveness):
- `GRAB` → `OK` / `OK DEGRADED <list>` / `ERR <reason>`
- `RELEASE` → `OK`
- `STATUS` → `GRABBED` / `RELEASED` / `DEGRADED <list>`

### Liveness (lockout safety — critical)
The host opens the guard connection when privacy activates and **holds it until
privacy releases**. The guard releases the grab (and exits) on peer EOF, so a
**host crash or session death releases input immediately** — no lockout. The
guard also exits after a short idle timeout with no connection, so a stray
`GRAB` with no holder cannot persist. (A guard crash needs nothing: the fds
close and the kernel drops the grab.)

### Authorization
`SO_PEERCRED` on accept: caller uid must equal the **active seat0 graphical
session owner**; `uid 0` never accepted. If there is no active seat0 session
(headless edge), the guard reports unavailable and the host warns.

### What is grabbed
Physical **keyboards and pointers**: an evdev node is grabbed when it advertises
`EV_KEY` (keys) or `REL_X`/`ABS_X` (pointer), its bus is not virtual (`0x06`),
and its name is not a power/sleep button. **Hotplug**: a udev netlink monitor
grabs matching devices attached while active. Virtual devices are never grabbed
(the remote injection device is virtual).

### Lifecycle
- Grab on the first session publish (where privacy activates), only when
  `privacyHidePhysical` is on.
- Release on the last session teardown, host stop, host restart
  (`tr_privacy_recover`, idempotent), and via EOF (above).
- While grabbed, the host keeps its **idle/sleep inhibit** held so the idle
  locker cannot fire (a lock would strand a person at the machine with no input;
  see Limitations).

### Failure handling
- Guard unavailable / grab refused / partially grabbed: **warn and continue** —
  the screen cover still applies; the session is not refused (matches the
  current privacy failure policy). Partial grabs are surfaced as `DEGRADED
  <device names>`, never silently.
- Devices already grabbed by another holder (a remapper, omarchy-rdp-guard)
  cannot be taken; if none can be grabbed the block is ineffective and the host
  warns.

### Host integration
- A small `tr_input_guard` client: connect, `GRAB`, hold the connection, `RELEASE`
  + close. Driven from `tr_host_privacy_maybe_activate` / `_maybe_release` and
  `tr_privacy_recover`.
- Socket path `/run/tailremote/guard.sock` (override `TAILREMOTE_GUARD_SOCKET`).

### Packaging
`linux/packaging/arch/PKGBUILD` adds `/usr/bin/tailremote-guard` and the two
system units; `.install` prints `systemctl enable --now tailremote-guard.socket`
(the socket is enabled, not the service).

## Limitations (documented, not silent)

- **Local remappers (keyd/kmonad/input-remapper).** Already hold `EVIOCGRAB` on
  the physical node, so our grab gets `EBUSY`; their injected output is a virtual
  device we must not grab (the remote injection shares that class). On such a
  machine the block is ineffective — warned, not hidden. Out of scope to defeat.
- **Another grabber (omarchy-rdp-guard, Sunshine, QEMU passthrough).** Same
  `EBUSY`; `tailremote-guard` and `omarchy-rdp-guard` must not both hold the same
  devices — run one at a time.
- **Manual lock** while privacy is active: the remote user can trigger a
  compositor lock that also covers the stream; with input grabbed, neither side
  can type the password until the session is released. Idle-lock is inhibited;
  the manual-lock edge is the remote user's own choice.

## What is left to the builder

- `SO_PEERCRED` + active-session-uid resolution (reuse omarchy-rdp-guard's
  approach; pure and testable).
- The evdev predicate + hotplug loop (port omarchy-rdp's `EvdevBackend`, widened
  to keyboards **and** pointers), with an injectable backend so the guard is
  testable without root.
- The persistent-connection protocol and EOF release on the guard side; the held
  client and reconnect/logging policy on the host side.
- Unit sandbox flags and socket-activation wiring.
- Packaging wiring and `.install` hint.
- Test plan: guard unit tests (fake evdev backend: grab/ungrab/hotplug filter,
  peer-uid gate, EOF→release); host tests that activate→grab/hold and
  release→ungrab fire at the right lifecycle points (fake guard socket).

## Decisions (mine, from the review)

- Persistent hold + EOF release + guard idle-exit (lockout safety).
- Grab keyboard **and** pointer (your call), warn-and-continue on any failure.
- Idle/sleep inhibit held while grabbed; manual-lock edge documented.
- Remote alarmers (keyd, other grabbers) are documented limitations, not fought.
- Partial grab reported as `DEGRADED` with device names.
