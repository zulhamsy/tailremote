# Physical Input Guard Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** While privacy is active, block the physical keyboard and pointer via a small root `tailremote-guard` system service, so a person at the machine cannot type or click into the hidden desktop, while the remote session keeps working.

**Architecture:** A new unprivileged client in the host connects to a root system service over `/run/tailremote/guard.sock`. The service `EVIOCGRAB`s physical evdev keyboards/pointers on `GRAB`, holds them while the host keeps the connection open, and releases on `RELEASE` or peer EOF. The host drives grab/release from the privacy controller, so the tested controller owns the lifecycle.

**Tech Stack:** C11, Linux evdev (`<linux/input.h>`, `EVIOCGRAB`), libudev (hotplug), libsystemd `sd-login`/`sd_listen_fds` (seat + socket activation), CMake + Ninja, ctest.

**Spec:** `docs/superpowers/specs/2026-12-23-physical-input-grab-design.md`

## Global Constraints

- Platform: Linux / Hyprland (Omarchy). Guard is a **root system service**; the host stays **unprivileged**.
- C11, built with `-Wall -Wextra -Werror`; tests run under `ctest` from `linux/build`.
- The host must run as the **active seat0 graphical-session owner** (verified: uid 1000). Guard rejects `uid 0` callers.
- Grabs target physical devices only: bus ≠ `0x06`, not a power/sleep button, advertises keys or pointer.
- Socket path `/run/tailremote/guard.sock`, overridable by `TAILREMOTE_GUARD_SOCKET`.
- Failure policy: **warn and continue**; partial grabs reported as `DEGRADED <names>`, never silent.
- Never leave input grabbed after privacy ends or after any crash.
- Reuse omarchy-rdp-guard's patterns (evdev predicate, `sd_seat_get_active`, `SO_PEERCRED`) — a reference copy is at `/home/zulhamsy/Projects/rdp-like-for-arch/src/guard/`.

## Review Focus

- **Host crash/session death while grabbed** → input must return: guard releases on peer EOF (Task 3; held-connection in Task 5).
- **Idempotency** → a second `GRAB` while grabbed, or `RELEASE` while released, must be safe no-ops (Task 3).
- **Partial grab** (one device `EBUSY`) → `OK DEGRADED <names>`, the rest grabbed (Tasks 2, 3).
- **Wrong caller** (non-seat0 uid or `uid 0`) → rejected, no grab (Tasks 1, 3).
- **Malformed/unknown socket line** → `ERR`, no crash (Task 3).

---

### Task 1: Guard authorization

**Files:**
- Create: `linux/src/guard/tr_guard_auth.h`, `linux/src/guard/tr_guard_auth.c`
- Test: `linux/tests/test_guard_auth.c`

**Interfaces:**
- Produces:
  - `bool tr_guard_verify_peer(uid_t peer_uid, uid_t active_seat_uid);`
  - `uid_t tr_guard_peer_uid(int fd);` (SO_PEERCRED; `(uid_t)-1` on error)
  - `uid_t tr_guard_active_seat_uid(void);` (`sd_seat_get_active("seat0", …)`; `(uid_t)-1` when none)

- [ ] **Step 1: Write the failing test** (`linux/tests/test_guard_auth.c`)

```c
#include "guard/tr_guard_auth.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    assert(!tr_guard_verify_peer(0, 1000));            /* root never accepted */
    assert(!tr_guard_verify_peer(1000, 1001));          /* not the seat owner */
    assert(tr_guard_verify_peer(1000, 1000));           /* the seat owner */
    assert(!tr_guard_verify_peer((uid_t)-1, 1000));     /* unknown peer */
    assert(!tr_guard_verify_peer(1000, (uid_t)-1));     /* no active seat */
    puts("test_guard_auth: all passed");
    return 0;
}
```

- [ ] **Step 2: Run it, watch it fail** — `cmake --build linux/build --target test_guard_auth`; undefined symbol / link error.
- [ ] **Step 3: Implement** — `tr_guard_verify_peer` is pure: `return peer_uid != 0 && peer_uid == active_seat_uid;`. `tr_guard_peer_uid` uses `getsockopt(SOL_SOCKET, SO_PEERCRED)`. `tr_guard_active_seat_uid` uses `sd_seat_get_active` from `<systemd/sd-login.h>`.
- [ ] **Step 4: Run it, watch it pass** — PASS. (Register the target in `linux/CMakeLists.txt` linking `src/guard/tr_guard_auth.c` and `pthread`; add `-lsystemd`.)
- [ ] **Step 5: Commit** — `git add` the three files + CMakeLists; `git commit -m "guard: peer-uid/active-seat authorization"`.

---

### Task 2: Evdev device predicate and grab backend

**Files:**
- Create: `linux/src/guard/tr_guard_evdev.h`, `linux/src/guard/tr_guard_evdev.c`
- Test: `linux/tests/test_guard_evdev.c`

**Interfaces:**
- Produces:
  - `typedef struct { char path[64]; char name[128]; unsigned short bus; bool has_keys; bool has_pointer; bool is_system_button; } tr_guard_device_t;`
  - `bool tr_guard_device_is_grabbable(const tr_guard_device_t *d);`
  - `typedef struct tr_guard_evdev tr_guard_evdev_t;`
  - `int tr_guard_evdev_grab_all(tr_guard_evdev_t *ev);` → grabbed count, or `-1` if **none** grabbed (all refused/`EBUSY`); attempts every grabbable node.
  - `void tr_guard_evdev_ungrab(tr_guard_evdev_t *ev);`
  - `bool tr_guard_evdev_grabbed(const tr_guard_evdev_t *ev);`
  - `int tr_guard_evdev_hotplug_fd(const tr_guard_evdev_t *ev);`
  - `void tr_guard_evdev_grab_new(tr_guard_evdev_t *ev);`
  - `const char *tr_guard_evdev_last_error(const tr_guard_evdev_t *ev);` (e.g. names of refused nodes)
  - Test seam (so grab/ungrab is testable without root): a vtable
    `typedef struct { int (*list_nodes)(char paths[][64], int cap); int (*open_node)(const char *path); bool (*describe)(int fd, tr_guard_device_t *out); int (*grab)(int fd); void (*close_node)(int fd); } tr_guard_evdev_ops_t;`
    and `tr_guard_evdev_t *tr_guard_evdev_new(const tr_guard_evdev_ops_t *ops);` / `void tr_guard_evdev_free(tr_guard_evdev_t *ev);`

- [ ] **Step 1: Write the failing test** — assert the predicate: virtual bus `0x06` → not grabbable; `is_system_button` → not grabbable; a node with `has_keys` and bus `0x03` → grabbable; a node with only `has_pointer` → grabbable. Then with a fake `ops` (3 nodes: one key, one pointer, one virtual): `grab_all` returns 2, `grabbed()==true`; a fake where every `grab` returns `-1` → `grab_all` returns `-1`, `grabbed()==false`; a fake where 2 of 3 grab → returns 2 and `last_error()` names the refused node.
- [ ] **Step 2: Run it, watch it fail.**
- [ ] **Step 3: Implement.** Predicate is pure. The production `ops` enumerates `/dev/input/event*`, describes each via `EVIOCGNAME/EVIOCGID/EVIOCGBIT`, opens `O_RDWR|O_NONBLOCK`, `ioctl(fd, EVIOCGRAB, 1)`. Hotplug uses a udev netlink monitor filtered to `input` subsystem (see the reference). Store grabbed fds; `ungrab` ioctls `0` and closes them.
- [ ] **Step 4: Run it, watch it pass.**
- [ ] **Step 5: Commit** — `git commit -m "guard: evdev keyboard/pointer grab backend"`.

---

### Task 3: Guard protocol and connection handling

**Files:**
- Create: `linux/src/guard/tr_guard_server.h`, `linux/src/guard/tr_guard_server.c`
- Test: `linux/tests/test_guard_server.c`

**Interfaces:**
- Consumes: `tr_guard_evdev_*` (Task 2), `tr_guard_verify_peer`/`tr_guard_peer_uid` (Task 1).
- Produces:
  - `int tr_guard_command(const char *line, tr_guard_evdev_t *ev, char *reply, size_t cap);`
    Line in `GRAB`/`RELEASE`/`STATUS` (+ trailing `\n`). Reply (with trailing newline) is one of
    `OK\n`, `OK DEGRADED <comma-names>\n`, `ERR <reason>\n`, `GRABBED\n`, `RELEASED\n`. Returns 0.
    `GRAB` grabs all devices; unknown line → `ERR unknown command\n`. `GRAB` when already grabbed and `RELEASE` when released are idempotent `OK`.
  - `int tr_guard_serve(int listen_fd, tr_guard_evdev_t *ev);` — accept a caller, verify peer uid (`tr_guard_peer_uid` vs `tr_guard_active_seat_uid`), then read lines and call `tr_guard_command`; on **peer EOF** (or read error) call `tr_guard_evdev_ungrab(ev)` and return to accepting. Reject (close) a failing peer before any grab. Runs until `listen_fd` is closed/errors.

- [ ] **Step 1: Write the failing test** — with a fake `tr_guard_evdev_t` (Task 2 fake ops) and a `socketpair`:
  - `tr_guard_command("GRAB\n", …)` → `OK\n`, evdev grabbed;
  - `"GRAB\n"` again → `OK\n` and `grab_all` not called twice (idempotent);
  - `"RELEASE\n"` → `OK\n`, ungrabbed; `"RELEASE\n"` again → `OK\n`;
  - `"STATUS\n"` → `GRABBED\n` after a grab, `RELEASED\n` after release;
  - `"nonsense\n"` → `ERR unknown command\n`;
  - all-refused fake → `"GRAB\n"` → `ERR …` (or `OK DEGRADED` if some grabbed);
  - **EOF release**: drive `tr_guard_serve` on one end of a socketpair with a fake evdev, `GRAB`, then `close` the peer end; assert `tr_guard_evdev_grabbed(ev)` becomes false.
- [ ] **Step 2: Run it, watch it fail.**
- [ ] **Step 3: Implement.** Line-based read with a bounded buffer; `tr_guard_command` is pure over the evdev state. `tr_guard_serve` does the `SO_PEERCRED` gate then the read loop; EOF/error unsets the grab.
- [ ] **Step 4: Run it, watch it pass.**
- [ ] **Step 5: Commit** — `git commit -m "guard: socket protocol with EOF release"`.

---

### Task 4: `tailremote-guard` executable, CMake, units

**Files:**
- Create: `linux/src/guard/tr_guard_main.c`
- Create: `linux/packaging/tailremote-guard.socket`, `linux/packaging/tailremote-guard.service`
- Modify: `linux/CMakeLists.txt`

**Interfaces:**
- Consumes: `tr_guard_serve` (Task 3), `tr_guard_evdev_new` (Task 2).
- Produces: the `tailremote-guard` binary; on SIGTERM/SIGINT it ungrabs and exits.

- [ ] **Step 1: Write the test** — an integration smoke test `linux/tests/test_guard_integration.c`: fork/exec the built `tailremote-guard` with `TAILREMOTE_GUARD_SOCKET=/tmp/<tmp>/guard.sock` and `--no-socket-activation`, connect, send `STATUS\n` (expect `RELEASED\n` — no seat/grab needed for STATUS), close. (Grab itself needs root+seat, so it is not exercised here.)
- [ ] **Step 2: Run it, watch it fail.**
- [ ] **Step 3: Implement `tr_guard_main.c`** — get the listen fd from `sd_listen_fds(0)` (fd 3) when socket-activated, else create/listen on `TAILREMOTE_GUARD_SOCKET` (default `/run/tailremote/guard.sock`); build the real evdev backend; `tr_guard_serve`. Install `SIGTERM`/`SIGINT` handlers that unset `g_run`, `tr_guard_evdev_ungrab`, and exit. Add the CMake `add_executable(tailremote-guard …)` linking `src/guard/*.c` with `udev` and `systemd`, plus the integration test.
- [ ] **Step 4: Run it, watch it pass.**
- [ ] **Step 5: Add the units.** `tailremote-guard.socket`:
```ini
[Unit]
Description=TailRemote privileged input guard socket
[Socket]
ListenStream=/run/tailremote/guard.sock
SocketMode=0666
DirectoryMode=0755
[Install]
WantedBy=sockets.target
```
`tailremote-guard.service`: `Type=simple`, `Requires=`,`After=` the socket, `ExecStart=/usr/bin/tailremote-guard`, `RuntimeDirectory=tailremote`, `NoNewPrivileges=true`, `ProtectSystem=strict`, `ProtectHome=read-only`, `PrivateNetwork=yes`, `CapabilityBoundingSet=CAP_DAC_OVERRIDE CAP_SYS_ADMIN`, `Restart=on-failure`, `RestartSec=2`, `WantedBy=multi-user.target`.
- [ ] **Step 6: Commit** — `git commit -m "guard: executable, units, build"`.

---

### Task 5: Host guard client

**Files:**
- Create: `linux/src/host/tr_input_guard.h`, `linux/src/host/tr_input_guard.c`
- Test: `linux/tests/test_input_guard.c`
- Modify: `linux/CMakeLists.txt` (add to `TR_LINUX_SOURCES`)

**Interfaces:**
- Produces:
  - `typedef struct { int fd; } tr_input_guard_t;`
  - `int tr_input_guard_grab(tr_input_guard_t *g, const char *socket_path);` → 0 on `OK` (keeps `g->fd` open and holds it), 1 on `OK DEGRADED …` (grabbed, degraded), `-1` on connect failure / `ERR`.
  - `void tr_input_guard_release(tr_input_guard_t *g);` → send `RELEASE`, close `g->fd` (`fd = -1`). Idempotent.
  - `const char *tr_input_guard_last_reply(const tr_input_guard_t *g);`

- [ ] **Step 1: Write the failing test** — a helper thread serves a fake unix socket that replies `OK\n` / `OK DEGRADED foo\n` / `ERR busy\n`. Assert: `grab` returns `0` / `1` / `-1`; on 0/1 the connection stays open (server sees no EOF until release); `release` sends `RELEASE\n` and closes; a second `release` is a no-op; `grab` to a non-existent path returns `-1`.
- [ ] **Step 2: Run it, watch it fail.**
- [ ] **Step 3: Implement** — `socket(AF_UNIX)` + `connect`; write `GRAB\n`; read one line; parse the reply; keep the fd. `release` writes `RELEASE\n`, reads `OK\n`, closes.
- [ ] **Step 4: Run it, watch it pass.**
- [ ] **Step 5: Commit** — `git commit -m "host: input-guard client"`.

---

### Task 6: Privacy controller drives the block

**Files:**
- Modify: `linux/src/host/tr_privacy.h`, `linux/src/host/tr_privacy.c`
- Modify: `linux/tests/test_privacy.c`

**Interfaces:**
- Consumes: nothing new from the host (the block is an injected op).
- Produces: two new ops in `tr_privacy_ops_t` (optional, may be NULL):
  - `int (*block_input)(void);` → `0` grabbed, `1` grabbed-degraded, `-1` unavailable (warn, continue).
  - `void (*unblock_input)(void);` (idempotent)
  Called: `block_input` once at the end of a successful `tr_privacy_activate*`; `unblock_input` in `tr_privacy_deactivate` and `tr_privacy_recover`, and on any activation rollback path (so a failed activate never leaves input grabbed).

- [ ] **Step 1: Write the failing tests** (extend `test_privacy.c`): with fake ops recording calls —
  - activate → `block_input` called exactly once, after the moves;
  - idempotent re-activate → not called again;
  - deactivate → `unblock_input` called once; second deactivate → no extra call;
  - a move-failure rollback → `block_input` **not** called (or `unblock_input` called if it was);
  - `recover` → `unblock_input` called;
  - `block_input` returning `-1` → activate still returns 0 (warn-and-continue), `active` is true.
- [ ] **Step 2: Run them, watch them fail.**
- [ ] **Step 3: Implement** the two ops and the calls (guard every call for NULL; call `unblock_input` on rollback before freeing the headless).
- [ ] **Step 4: Run them, watch them pass** — full `ctest` green.
- [ ] **Step 5: Commit** — `git commit -m "privacy: block physical input while active"`.

---

### Task 7: Wire the guard into the host, package it, document

**Files:**
- Modify: `linux/src/host/tr_privacy_hypr.c` (add `block_input`/`unblock_input` binding using Task 5's client; a single `static tr_input_guard_t`)
- Modify: `linux/src/host/tr_host.c` (resolve the socket path from `TAILREMOTE_GUARD_SOCKET` or the default and hand it to the binding; release on host stop via `tr_privacy_recover`)
- Modify: `linux/packaging/arch/PKGBUILD` (install `/usr/bin/tailremote-guard`; install the two system units to `/usr/lib/systemd/system`)
- Modify: `linux/packaging/arch/tailremote.install` (print `systemctl enable --now tailremote-guard.socket` hint)
- Modify: `README.md` / `linux/README.md` (document the guard: what it does, that installation enables the socket, the remapper/coexistence limitations)

**Interfaces:**
- Consumes: `tr_input_guard_*` (Task 5), the new ops (Task 6).
- Produces: the production `tr_privacy_hypr_ops` now fills `block_input`/`unblock_input`.

- [ ] **Step 1: Implement the binding** — `block_input` calls `tr_input_guard_grab(&g, socket_path)`; `1`/`-1` log a warning (`DEGRADED`/unavailable) and return; `unblock_input` calls `tr_input_guard_release(&g)`.
- [ ] **Step 2: Build the whole host** — `cmake --build linux/build`; the full `ctest` suite stays green.
- [ ] **Step 3: Manual end-to-end (needs root once)** — build the package (`makepkg`), `sudo pacman -U`, `sudo systemctl enable --now tailremote-guard.socket`, `systemctl --user restart tailremote-host.service`; connect a client with `privacyHidePhysical` on; confirm the physical keyboard/pointer are dead during the session and return on disconnect; `journalctl` shows no errors.
- [ ] **Step 4: Commit** — `git commit -m "privacy: grab physical input via tailremote-guard; package it"`.

---

## Self-Review

- **Spec coverage:** guard process/units (T4), protocol + EOF liveness (T3), SO_PEERCRED seat gate (T1), keyboard+pointer evdev grab + hotplug (T2), host client held connection (T5), lifecycle block/unblock (T6), production wiring + packaging + docs (T7), warn-and-continue + DEGRADED (T2/T3/T6). All covered.
- **Review Focus** lines each map to a test: EOF→release (T3), idempotency (T3), partial DEGRADED (T2/T3), wrong caller (T1/T3), malformed line (T3).
- **Type consistency:** `tr_guard_evdev_grabbed`/`ungrab`/`grab_all`/`last_error` names match across T2→T3; `tr_input_guard_grab` return codes (`0/1/-1`) match T5→T7; ops `block_input`/`unblock_input` match T6→T7.
- **Proportion:** signatures + assertions only; no bodies except the tiny pure `verify_peer`.
