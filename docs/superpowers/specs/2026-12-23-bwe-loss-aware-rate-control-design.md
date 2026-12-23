# BWE Loss-Aware Rate Control (Preventing Loss-Link Overshoot) — Design

Date: 2026-12-23
Status: draft — awaiting implementation
Scope: `tailrtc/` (`tailrtc/src/bwe.c`, `tailrtc/src/tailrtc_bwe.h`, `tailrtc/tests/`). Plus cleanup of temporary host diagnostic clamp (`linux/src/host/`).

## Intent (the why)

When streaming the Linux/Hyprland host to a Windows Chrome client over a link whose real ceiling is ~6–10 Mbps (shallow-buffer / loss-based bottleneck), screen motion (dragging windows, switching workspaces, fast scrolling) drives inbound video packet loss above 10% and drops client decode fps below 40, while the host BWE `target_bps` climbs to 10–17 Mbps. On static screens (<3 Mbps) loss is ~0%.

Host-side `/api/status` counters confirm this is **BWE rate-controller overshoot**, not host encoder starvation, slab drops, or an IDR storm:

| Target bitrate (BWE) | fps | Host frame drops | Client NACK / RTX | Outcome |
|---|---:|---:|---|---:|
| 10–17 Mbps (uncapped) | 60 | 0 | 108 / 1144 per 20 s (~44 RTX/s) | Heavy loss, fps < 40 |
| 6 Mbps (clamped) | 60 | 0 | 9 / 100 per 168 s (~0.6 RTX/s) | Clean |
| 3 Mbps (Data Saver) | 30 | 0 | ~0 | Clean |

## Root-Cause Mechanism (verified in `tailrtc/src/bwe.c`)

1. **Delay track cannot see loss-based congestion:** RTT remained flat (2–8 ms) during loss bursts, so `trendline_update` (`bwe.c:262-341`) and `owd_update` (`bwe.c:402-441`) never observe overuse and keep `delay_target_bps` high.
2. **Loss controller reacts late and weakly (`loss_controller_update`, `bwe.c:631-687`):**
   - Only acts when `loss_rate > 0.10` (`bwe.c:655`), with cooldowns `350000LL` (350 ms) and `250000LL` (250 ms) (`bwe.c:657-658`).
   - Cut formula `factor = 1.0 - 0.5 * loss_rate` clamped at `0.72` (`bwe.c:659-660`) only cuts 5% at 10% loss and reaches the 28% cap only at >=56% loss.
3. **Instant snap-to-max causes severe oscillation (`bwe.c:675-681`):**
   - When a single 250–500 ms window drops below 2% loss (`else if (loss_rate < 0.02)` at `bwe.c:675`), `bwe->loss_target_bps = bwe->max_bps;` (`bwe.c:676`) resets the loss ceiling straight to `max_bps` (up to 50 Mbps).
   - Between 2% and 8% loss (`bwe.c:677-681`), `loss_target_bps` multiplies by `1.35` and adds `500000.0` per window.
   - Because `tailrtc_bwe_on_twcc_feedback` computes `combined = min(delay_target_bps, loss_target_bps)` (`bwe.c:877, 895`), snapping `loss_target_bps` to `max_bps` immediately hands control back to `delay_target_bps`, reproducing the observed 9.7 → 16.7 Mbps rebound within 1 s.
4. **Aggressive AIMD climb and loose/short goodput cap (`aimd_update`, `bwe.c:565-628`):**
   - Clean AIMD growth climbs at `1.50×/s` (`2.0×/s` during `burst_ramp_until_us`), and `had_overuse` resets after `1500000LL` (1.5 s) at `bwe.c:571-576`.
   - `app_cap` (`bwe.c:605-624`) relies on `bwe->acked_bps` over a short `BWE_ACK_WINDOW_US = 350000LL` (`bwe.c:19`) that freezes on `acked_bytes == 0` (`ack_estimator_update`, `bwe.c:391`), allows `clean_cap = 4.0 * acked_bps + 2000000.0` on LAN (`wan_t = 0.0`), and imposes **no cap at all** when `acked_bps <= 0.0`.
5. **Secondary context (out of scope):** Token-bucket pacer in `tailrtc/src/tailrtc_media.c:136-165` (`compute_pacer_params`) uses `2.5×` pacing multiplier and `>= 262144.0` (256 KiB) burst allowance on clean LAN. Not the root cause (6 Mbps clamp with the same pacer was clean at 60 fps).

## Goals

- Eliminate target oscillation on shallow-buffer / loss-based links by giving `loss_target_bps` hysteresis and gradual recovery instead of snapping to `max_bps`.
- React earlier and meaningfully to sustained moderate packet loss (~4%) without over-reacting to isolated sparse packet drops.
- Bound upward target growth against demonstrated multi-second goodput so idle or low-send periods cannot ramp `target_bps` far above proven delivery.
- Preserve full recovery to `max_bps` (or `delay_target_bps`) on clean, loss-free links.

## Non-goals

- Modifying the pacer or burst allowance in `tailrtc/src/tailrtc_media.c` (Approach D).
- Client-side (Windows Chrome) or SDP/RTP/TWCC protocol changes.
- Reworking Trendline delay estimation (`trendline_update`) or OWD tracking (`owd_update`).
- Removing the read-only `/api/status` transport counters in `linux/src/host/tr_host_status.c:147-161` and `linux/src/main.c:453-493`.

## Anti-goals (failure modes to design against)

- **Idle / semi-idle collapse:** Goodput bounding must cap *upward growth* only; during idle/ALR or app-limited semi-idle periods, `target_bps` must never be pulled down solely because send rate dropped (`test_idle_alr_jitter_and_had_overuse_decay`, `test_semi_idle_occluded_space_app_nap`, `test_bwe_chaos` `INV1_IDLE_COLLAPSE`).
- **False backoff on sparse mild loss:** Random 0.5–1.5% loss (`NET_HIGH_RTT_MILD_LOSS` in `test_bwe_chaos`) must not trigger repeated cuts.
- **Starving clean LAN/WAN recovery:** A clean 12 Mbps LAN path must still reach `>= 45 Mbps` in 4 s (`test_wan_app_limited_burst_and_lan_ramp`), and post-loss recovery with VBR fill as low as `0.45` (`enc_cap = 0.36 * target`) must still reach `0.50 * min(cap, dem)` within 10 s (`test_bwe_chaos` `INV1_NO_STARVATION_UTIL`, `INV3_NO_LIVENESS`).

## Constraints

- Pure C11, zero new dependencies, `-Wall -Wextra -Werror`, following `tailrtc/src/bwe.c` style.
- Changes confined to `tailrtc/` (`tailrtc/src/bwe.c`, `tailrtc/src/tailrtc_bwe.h`, and `tailrtc/tests/`); do not modify `tailrtc_media.c` unless strictly needed.
- Proven by TDD unit/simulation tests in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`, with all 9 existing `tailrtc` tests passing in Release and ASan+UBSan.
- **Diagnostic clamp cleanup:** The branch currently carries temporary diagnostic instrumentation (`linux/src/host/tr_diag.h`, `#include "tr_diag.h"` + `tr_diag_bitrate_clamp()` in `linux/src/host/tr_host_offer.c:9,137-140` and `linux/src/host/tr_host_sessions.c:3,271-276`, plus `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`). Once the fix is verified by the clamp sweep, remove the diagnostic clamp and its systemd drop-in while keeping the read-only `/api/status` counters.

## Approaches Considered

- **A — Loss-controller hysteresis only:** Stops the snap-to-max oscillation after a >10% loss event, but still ignores 4–9% sustained loss and still allows idle/low-goodput AIMD ramp.
- **B — Responsive loss threshold/cut only:** Cuts earlier, but without hysteresis `loss_target_bps` immediately snaps back to `max_bps` on the next `< 2%` window and oscillates faster.
- **C — Goodput-bounded target only:** Prevents idle/unacked ramp to 17 Mbps, but during active motion (`acked_bps` ~7–8 Mbps) clean headroom (`3–4×`) still lets `target_bps` probe above an 8 Mbps ceiling without loss hysteresis holding it down.
- **D — Conservative pacer / burst cap (`tailrtc_media.c:136-165`):** Rejected / out of scope; not the root cause, as the 6 Mbps clamp was clean with the existing pacer.
- **E — Combined A (primary) + B (light) + C (guard), excluding D (Chosen):** Eliminates the snap-to-max oscillation (A), catches moderate loss before packet loss escalates past 10% (B), and prevents unacked/low-goodput ramp (C) inside `tailrtc/src/bwe.c` + `tailrtc/src/tailrtc_bwe.h` without touching `tailrtc_media.c`.

## Design (Mechanism and Exact Changes)

### 1. (A, primary) Loss-controller hysteresis (`tailrtc_bwe.h`, `bwe.c:631-687`)

- Add hysteresis tracking fields to `struct tailrtc_bwe_s` (`tailrtc/src/tailrtc_bwe.h:119-124`):
  - `int64_t loss_clean_since_us;` — timestamp when the current `< 2%` clean-loss streak started (`0` when not in a clean streak or after any loss cut).
  - `int64_t last_loss_recover_us;` — timestamp of the last gradual upward step in `loss_target_bps` so recovery scales smoothly with elapsed time `dt_sec`.
- In `loss_controller_update` (`bwe.c:655-682`):
  - Remove `else if (loss_rate < 0.02) { bwe->loss_target_bps = bwe->max_bps; }` (`bwe.c:675-676`) and remove per-window `1.35× + 500k` recovery during 2–8% loss (`bwe.c:677-681`).
  - On any non-sparse loss window with `loss_rate >= 0.02` (or when a loss cut fires), reset `bwe->loss_clean_since_us = 0;` and `bwe->last_loss_recover_us = 0;` — holding `loss_target_bps` steady in the `[2%, react_thresh)` neutral band.
  - When `loss_rate < 0.02` and `bwe->loss_target_bps < bwe->max_bps`:
    - Start streak if `bwe->loss_clean_since_us == 0`: set `bwe->loss_clean_since_us = now_us; bwe->last_loss_recover_us = now_us;`.
    - Hold `loss_target_bps` flat until `(now_us - bwe->loss_clean_since_us) >= BWE_LOSS_HOLD_US` (`1500000LL`, 1.5 s).
    - Once sustained past `BWE_LOSS_HOLD_US` (and `bwe->qdelay_ms < 85.0` and `bwe->goodput_bps > 0.0`), advance smoothly by `dt_sec = clamp((now_us - last_loss_recover_us) / 1e6, 0.0, 1.0)`:
      `recovered = (double)bwe->loss_target_bps * pow(1.35, dt_sec) + 350000.0 * dt_sec`
      (and cap against the goodput ceiling below so recovery cannot blind-ramp during idle). Update `bwe->last_loss_recover_us = now_us;`.

### 2. (B, light) Responsive loss reaction (`bwe.c:640-674`)

- Lower reaction threshold from `0.10` (`bwe.c:655`) to `BWE_LOSS_REACT_THRESH = 0.04` (4%).
- Keep/strengthen sparse-sample protection: `sparse_sample = (total < 20u || bwe->loss_win_lost < 3u);` (`bwe.c:650`, raised from `15u` to `20u`) so isolated drops or 0.5–1.5% random loss (`NET_HIGH_RTT_MILD_LOSS`) do not trigger cuts.
- Replace the weak cut `1.0 - 0.5 * loss_rate` (`bwe.c:659-660`) with:
  `double factor = 0.90 - 0.75 * loss_rate;` clamped to `[0.65, 0.88]` (12–13% cut at 4% loss, ~19% at 12%, 25% at 20%, 35% cap >=33%).
- For `base` (`bwe.c:661-665`): when `bwe->acked_bps > 0.0 && bwe->acked_bps < (double)bwe->target_bps` AND either `bwe->qdelay_ms > 100.0` OR (non-app-limited moderate/heavy loss: `bwe->sent_bps >= 0.65 * (double)bwe->target_bps && loss_rate >= 0.08`), use `bwe->acked_bps`; otherwise use `(double)bwe->target_bps`.

### 3. (C, guard) Bound growth against demonstrated goodput (`tailrtc_bwe.h`, `bwe.c:389-400, 565-628, 675-682`)

- Add a sustained multi-second goodput tracker to `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h:97-103`):
  - `BWE_GOODPUT_BUCKET_US = 250000LL` (250 ms buckets), `BWE_GOODPUT_WINDOW_US = 3000000LL` (3.0 s window), 16-entry ring `goodput_ring[16]` + `goodput_head`, `goodput_count`, `goodput_bucket_start_us`, `goodput_bps`.
  - Update `goodput_bps` (and decay `acked_bps` / `goodput_bps` on `now_us` even when `acked_bytes == 0` in `ack_estimator_update` / `bwe.c:389-400, 868`) so silent periods decay goodput rather than pinning the last burst rate.
- In `aimd_update` (`bwe.c:580-628`):
  - **Zero-ack guard:** if `bwe->acked_bps <= 0.0`, do not grow `delay_target_bps` upward.
  - Anchor `clean_cap` and `post_cap` (`bwe.c:605-624`) using `cap_ref_bps`:
    - When clean (`!bwe->had_overuse && bwe->loss_target_bps == bwe->max_bps && bwe->last_loss_rate < 0.02`):
      Use `cap_ref_bps = (bwe->goodput_bps > bwe->acked_bps) ? bwe->goodput_bps : bwe->acked_bps;` (Wait: to prevent brief bursts from letting clean target leap ahead while preserving steady 12 Mbps LAN ramp, tighten `clean_cap` slightly from `4.0 - 2.25 * wan_t` + `2.0M - 1.0M * wan_t` to `(3.75 - 2.00 * wan_t) * cap_ref_bps + (1500000.0 - 500000.0 * wan_t)` and `low_rate_cap = 3.75 * cap_ref_bps + 1500000.0`, clamped at 12 Mbps — which gives `46.5 Mbps >= 45 Mbps` on the 12 Mbps LAN test and `<= 9.0 Mbps` on a <=2 Mbps static screen).
      *(Builder note: if `goodput_bps` alone vs `min/max` with `acked_bps` behaves better on brief bursts vs `test_wan_app_limited_burst_and_lan_ramp`, prefer `goodput_bps` when `goodput_count >= 4` / >= 1 s of history, or `min(acked_bps, goodput_bps)` whenever `loss_target_bps < max_bps`.)*
    - On `loss_target_bps` gradual recovery (`loss_controller_update`): cap `recovered` against `2.75 * cap_ref_bps + 1000000.0` (where `cap_ref_bps = goodput_bps > 0 ? goodput_bps : acked_bps`), preventing `loss_target_bps` from blind-ramping while still allowing `test_bwe_chaos` `INV3_NO_LIVENESS` (`vbr_fill = 0.45`, `0.36 * 11M * 2.75 + 1M = 11.89M > 11M`) to pass within 10 s.
  - Preserve the non-shrinking clamp (`bwe.c:619-623`): `next_bps = (app_cap > (double)bwe->delay_target_bps) ? app_cap : (double)bwe->delay_target_bps;` so idle/ALR never collapses an already-established target.

## What Is Left to the Builder

- Exact choice of `BWE_LOSS_HOLD_US` (target `1.5 s`, tunable within `1.0–2.0 s`), recovery slope (`pow(1.35, dt) + 350k * dt`), and `BWE_LOSS_REACT_THRESH` (`0.04`, tunable within `0.03–0.05`) if `test_bwe_chaos` 200-seed sweeps show a tighter edge case.
- Exact ring size / bucket math for the 3 s `goodput_bps` window in `tailrtc_bwe_t` and whether `rate_window_estimate` or a dedicated helper computes it cleanly without duplicating loop logic.
- Whether `tailrtc_bwe_on_initial_rtt` (`bwe.c:96`, 18 Mbps initial LAN guess when `max_bps >= 30 Mbps`) needs any adjustment or is fine as-is once loss reaction + hysteresis engage on first motion burst.

## Verification

1. **Automated Unit & Simulation Tests (`tailrtc/tests/test_bwe.c` & `test_bwe_chaos.c`):**
   - `test_loss_hysteresis_no_snap_and_clean_recovery`: verifies no snap to `max_bps` on `< 2%` window during hold, followed by smooth recovery to `max_bps`.
   - `test_loss_responsive_moderate_loss_and_sparse_guard`: verifies 4–6% sustained loss cuts `loss_target_bps`, while sparse 1–1.5% drops do not.
   - `test_loss_based_bottleneck_low_delay`: simulates a 60 fps stream over an 8 Mbps shallow-buffer / loss-only bottleneck with flat 8 ms RTT and 0 ms queueing delay; asserts `target_bps` settles `<= 10.5 Mbps` and does not oscillate (`>= 12.5 Mbps`) after settling.
   - `test_idle_goodput_cap_prevents_unacked_ramp`: verifies zero-ack and low-rate (<2 Mbps) traffic do not ramp `target_bps` up to 10–17 Mbps, while preserving existing target during idle/ALR.
   - `test_bwe_chaos.c` `NET_LOSS_SHALLOW_BOTTLENECK`: adds a loss-only shallow-buffer regime (flat delay, capacity 6–10 Mbps, drops excess) to the 200-seed chaos suite (30/60/120 fps).
   - Run all 9 `tailrtc` tests in both Release and Debug+ASan+UBSan, plus `cmake --build linux/build --target tailremote`.
2. **Manual Host-Side E2E (on Linux/Hyprland -> Windows Chrome):**
   - Sweep `/tmp/opencode/bwe-max-bps` at `6000000`, `8000000`, `10000000` bps using `TAILREMOTE_BWE_MAX_FILE`, then uncapped (`0` / removed), dragging windows and scrolling rapidly.
   - Read `/api/status` counters (`rtcTargetBps`, `rtcAvailableBps`, `rtcNack`, `rtcRetransPkts`, `rtcFramesSent`) across 20 s motion windows and confirm `rtcAvailableBps` stabilizes near capacity without 9.7 → 16.7 Mbps oscillation and without NACK/RTX storms (~0.6–5 RTX/s instead of ~44 RTX/s) at 60 fps.
3. **Diagnostic Cleanup:**
   - Delete `linux/src/host/tr_diag.h`, remove its includes/calls from `tr_host_offer.c` and `tr_host_sessions.c`, and remove `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`, keeping `tr_host_status.c` and `main.c` counters intact.
