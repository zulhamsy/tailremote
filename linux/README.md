# Linux host

Native C11 Wayland host with PipeWire audio, Wayland/portal capture and input, hardware HEVC/H.264 encoding (NVENC, VA-API, and x264/OpenH264 software fallback), native Wayland Hub UI, clipboard sync (`wl-clipboard`), sleep inhibit, Wake-on-LAN, and in-app updates.

## Install

- **Arch Linux / Omarchy (x86_64):**
  ```sh
  sudo pacman -U tailremote-*.pkg.tar.zst
  systemctl --user enable --now tailremote-host.service
  ```
- **Ubuntu 24.04+ / Debian (amd64 / arm64):**
  ```sh
  sudo apt install ./tailremote*amd64.deb   # or tailremote*arm64.deb
  systemctl --user enable --now tailremote-host.service
  ```

Enable HTTPS Certificates in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns) (or switch TailRemote to **LAN / VPN** mode), then run `tailremote status` or open the Hub UI (`tailremote`) to connect.

## Support Matrix

### Tested & Supported

These environments are actively tested on real x86_64 and ARM64 (`.deb`) setups and receive full bugfix support:

| Environment | Packaging | Capture & Input | Audio | Virtual Display | Hardware Video |
| :--- | :--- | :--- | :---: | :---: | :--- |
| **Hyprland** (Omarchy / Arch) | `.pkg.tar.zst` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **Sway** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **GNOME Wayland** (Ubuntu 24.04+ / Arch) | `.deb` / `.pkg.tar.zst` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**¹ | NVENC / VA-API / SW |
| **KDE Plasma 6 Wayland** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**² | NVENC / VA-API / SW |

<sub>¹ GNOME virtual displays use `xdg-desktop-portal` with live Match Screen resize; requires a one-time local approval (remembered automatically) and an active unlocked session.</sub><br />
<sub>² KDE virtual displays require Plasma 6.5+ (live Match Screen resize requires Plasma 6.8+) and a one-time local approval (remembered automatically).</sub><br />
<sub>System audio uses PipeWire across all supported sessions. Display wake (DPMS) works on Hyprland and Sway; sleep inhibit works everywhere.</sub>

### Best-Effort

May work via standard Wayland protocols, without per-compositor guarantees:

- Other Wayland compositors implementing `xdg-desktop-portal` (`ScreenCast` + `RemoteDesktop`) + PipeWire, or standard `wlroots` screencopy / virtual-pointer / virtual-keyboard protocols (e.g. Niri, River, COSMIC).
- Other Linux distributions (e.g. Fedora, NixOS, openSUSE) built from source with CMake + Ninja.

### Not Supported

- **X11 sessions** (Wayland only).
- Legacy distributions without PipeWire and `xdg-desktop-portal`.

## Physical display privacy (Hyprland)

Opt-in, **off by default**, and **Linux / Hyprland only**. When enabled, the host
moves the active workspaces onto a headless output that is streamed to the remote
client and covers the physical monitor with an opaque privacy surface, so anyone
standing at the machine sees a blank screen instead of the live desktop. The
physical output is never disabled (no `disabled` state, no DPMS off). When the
last session ends the host moves every workspace back — including windows and
workspaces created during the session — and normal output resumes. If anything
fails, the host rolls back, keeps the session usable, and warns the client.

### Enabling

The flag is **not** exposed in the Hub UI; set it in the host's settings file and
restart the service:

```sh
# ~/.config/tailremote/settings.json  (merge carefully — keep your other keys)
{ "shareTab": "tailscale", "privacyHidePhysical": true }

systemctl --user restart tailremote-host.service
```

Set `"privacyHidePhysical": false` (or remove the key) and restart to turn it back
off; the key being absent means `false`.

### Screen message (`privacyText`)

The cover is not blank: it draws a configurable message. Like the flag above, the
text is set in the host's settings file (not the Hub UI) and applied on restart:

```sh
# ~/.config/tailremote/settings.json  (merge carefully — keep your other keys)
{
  "shareTab": "tailscale",
  "privacyHidePhysical": true,
  "privacyText": "Remote session active\n{client} · since {since}"
}
```

The default is `Remote session active\n{client} · since {since}`. The message is
templated from live session state at paint time, so `{now}` keeps ticking (the
cover repaints about once a second while a session is live). Placeholders:

- `{hostname}` — the host's name.
- `{client}` — the peer name for the caller when known, else the caller IP.
- `{origin}` — the caller address of the first session.
- `{since}` — the first session's start as local `HH:MM`.
- `{count}` — the number of live sessions.
- `{now}` — the current local time, refreshed on every repaint.

A `\n` in the value splits the message into lines (up to eight). Substituted
values are drawn as literal text, never as Pango markup, and a hostile name
(quotes, braces, newlines) is emitted verbatim without being re-scanned, so it
cannot inject formatting or break the message; an unknown placeholder renders as
nothing.

`privacyText` is **Linux / Hyprland only** and, like `privacyHidePhysical`, is
opt-in: it only appears while privacy is active. If the message cannot be drawn —
Cairo/Pango unavailable, or a template that resolves to nothing — the cover still
paints a solid opaque dark fill, never the live desktop.

### Locking the host on disconnect (`lockOnDisconnect`)

A locked host is not a dead host: the remote client is **expected** to still
connect to it and type the password at the streamed lock screen to unlock it,
exactly as at the keyboard (this remote-unlock flow is documented but **pending
manual verification** — see the Workflow note below). This setting controls
whether the host **re-locks itself** when the last remote session ends, so the
machine is not left unlocked after a remote session.

Opt-in, **off by default**, and **Linux / Hyprland only**. Like the flags above it
is not in the Hub UI; set it in the host's settings file and restart the service:

```sh
# ~/.config/tailremote/settings.json  (merge carefully — keep your other keys)
{
  "shareTab": "tailscale",
  "lockOnDisconnect": "restore"
}

systemctl --user restart tailremote-host.service
```

`lockOnDisconnect` takes one of three values (anything else, or the key being
absent, means `off`):

- **`off`** — never lock. The default.
- **`restore`** — lock only if the host was already locked when the **first**
  remote session connected. A host that was in use beforehand is left as it was;
  a host that was locked (say, after the screen went idle) is put back to locked.
- **`always`** — lock whenever the last remote session ends.

The lock fires on a debounced "last session closed" transition (about 1–2
seconds, checked on the host's reaper cadence, so a fire can lag a few seconds),
so a quick reconnect cancels it. It never fires on host stop, restart, or
upgrade, and never when one session simply replaces another.

Which locker is used is autodetected, in order: `omarchy system lock` →
`loginctl lock-session` → `hyprlock` → `swaylock`. Override it with `lockCommand`,
a command line run verbatim through `/bin/sh -c` (spaces, arguments, and
metacharacters are preserved):

```sh
# ~/.config/tailremote/settings.json
{ "lockOnDisconnect": "always", "lockCommand": "hyprlock --immediate" }
```

**Workflow.** Connect while the host is locked: the client shows the lock screen
and you type the password into it to unlock, then work normally. On disconnect the
host re-locks according to the mode. **This remote-unlock flow is expected but not
yet verified by hand** — it is the one item the design calls out as needing a
manual confirmation on real hardware. The remote input path uses virtual devices
and is never grabbed, so the remote side always has a way back in.

#### Limitations

- **The desktop is not shown live while the host stays locked.** The streamed
  image is the compositor's lock screen for a same-seat `ext-session-lock`
  session, not the hidden desktop behind it — the desktop only becomes visible
  once the remote user types the password and unlocks.
- **Privacy is deferred for a session that begins while the host is locked.**
  Connecting to a locked host streams the physical output carrying the lock
  screen so the remote can type the password; once the host unlocks,
  `privacyHidePhysical` activates mid-session (moves the workspaces onto the
  headless output, covers the physical displays, and switches the live session's
  capture to the headless output).

### Blocking physical input (`tailremote-guard`)

Covering the screen behind a headless output still leaves the physical keyboard
and pointer live: anyone standing at the machine can type into or click the
hidden desktop. The privileged **`tailremote-guard`** helper closes that gap.
While privacy is active the unprivileged host opens a persistent connection to
the guard over `/run/tailremote/guard.sock`; the guard (running as **root**)
`EVIOCGRAB`s the machine's physical keyboards and pointing devices, so local
input does nothing while the remote session keeps working (its input is injected
through virtual devices, which are never grabbed).

Installing the Arch package lays down `/usr/bin/tailremote-guard` plus the two
**system** units and prints the enable hint. Enable the **socket** (not the
service):

```sh
sudo systemctl enable --now tailremote-guard.socket
```

The socket activates the service on first connect. The grab is released when the
host disconnects, exits, or crashes — the guard releases on peer EOF — so a
crashed host can never leave the keyboard and pointer dead. If the guard is
missing or only partially grabs, privacy still activates (warn-and-continue), but
the host warns the client (`lastSessionError` in `tailremote status`) and logs the
degradation to the journal, so the block is never silently incomplete. Point the
host at a non-default socket with `TAILREMOTE_GUARD_SOCKET`.

#### Limitations (documented, not defeated)

- **Local input remappers (keyd / kmonad / input-remapper).** These already hold
  `EVIOCGRAB` on the physical nodes, so the guard's grab is refused (`EBUSY`), and
  their injected output is a virtual device the guard must not grab. On such a
  machine the block is ineffective; the host warns instead of hiding it. Out of
  scope to defeat.
- **Another grabber (`omarchy-rdp-guard`, Sunshine, QEMU passthrough).** Same
  `EBUSY`: only one holder may grab a device. Run at most one at a time.
- **Manual lock while grabbed.** If the remote user triggers a compositor lock,
  with input grabbed neither side can type the password until the session is
  released. Idle-lock is inhibited; the manual-lock edge is the remote user's own
  choice.

#### Accepted deviations

- **No idle-exit.** The guard holds the connection open for as long as physical
  input must stay blocked and releases the grab on peer EOF, so it never needs to
  time out an idle session. The held-connection/EOF design makes an idle-exit
  redundant.
- **Refused hotplug devices are logged, not pushed.** A device attached
  mid-session whose `EVIOCGRAB` is refused is recorded and written to the journal
  (`tailremote-guard: refused hotplug device ...`); it is also folded into the
  wire `DEGRADED` list (`GRAB` reply and `STATUS`) for the host to read. It is not
  pushed to the client as an unsolicited line — that is a deferred enhancement.

`tailremote-guard` is **Linux / Hyprland-only** and only engages while
`privacyHidePhysical` is on.

### Manual verification (needs a real remote client)

The end-to-end behaviour requires an Android app or desktop viewer and is checked
by hand on the host machine:

1. **Hide on connect** — setting on, start a session. The physical monitor shows
   the opaque privacy surface; the client sees the live, working desktop.
2. **Work created mid-session returns** — create a new window/workspace while
   connected, disconnect, and confirm it is back on the physical monitor (not
   stranded on the removed headless output).
3. **Crash recovery** — `kill -9` the host mid-session, restart it, and confirm the
   desktop is restored and `~/.config/tailremote/privacy-active` is cleared.
4. **Regression when off** — setting off, connecting behaves exactly as before (no
   headless output, no privacy surface).

## Requesting New Distros or Compositors

To keep issues organized, please upvote or comment on the pinned **[Linux Support Tracking Issue (#1)](https://github.com/LewisOrton/tailremote/issues/1)** for additional distributions, package formats (`.rpm`, Nix, Flatpak), Wayland compositors, or architectures. Open a separate issue only for concrete bugs on **Tested & Supported** setups above.

## LAN media for Tailscale sessions (`tailscaleLanMedia`)

Opt-in, **off by default**. When enabled, Tailscale sessions also advertise the
host's local IPv4 addresses and allow TailRTC to use a direct LAN UDP path when
the viewer and host share a local network, instead of keeping media on the
Tailscale (WireGuard) path. Media stays SRTP-encrypted and signaling still goes
through the authenticated Tailscale HTTPS session; only the UDP media path may
leave the tunnel for the local network.

Toggle it from the web viewer's **Stream → Advanced** panel once connected, or
set it in the host settings file and restart:

```sh
# ~/.config/tailremote/settings.json  (merge carefully — keep your other keys)
{ "tailscaleLanMedia": true }
```

The setting applies to new sessions; existing sessions keep their negotiated
path. Direct Network sessions and local (`allow_local_offer`) sessions are
unaffected — they already allow LAN candidates.

## Build from source

Requires CMake 3.20+, Ninja, pkg-config, a C11 compiler, Wayland development headers (`wayland-protocols`), and OpenSSL (`libssl-dev` / `openssl`). Install PipeWire (`libpipewire-0.3-dev`) for audio/portal capture and `libsystemd` (`libsystemd-dev`) for `xdg-desktop-portal` support, plus `libei` (`libei-dev`) for virtual display input (`libxkbcommon` and `wl-clipboard` are runtime dependencies):

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Run the C contract test suite with:

```sh
ctest --test-dir linux/build --output-on-failure
```
