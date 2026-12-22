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
