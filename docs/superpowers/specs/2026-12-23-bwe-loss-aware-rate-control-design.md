# BWE Loss-Aware Rate Control (Preventing Loss-Link Overshoot) — Design

Date: 2026-12-23
Status: ready for implementation (review findings resolved)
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
2. **Initial LAN start overshoots immediately (`tailrtc_bwe_on_initial_rtt`, `bwe.c:88-109`):** When `max_bps >= 30000000u` (host default is `50000000u` in `tr_host_offer.c:124`) and `rtt_ms < 15.0`, `bwe.c:96` sets `delay_target_bps` and `target_bps` straight to `18000000.0` (18 Mbps) before any TWCC feedback arrives.
3. **Loss controller reacts late and weakly (`loss_controller_update`, `bwe.c:631-687`):**
   - Only acts when `loss_rate > 0.10` (`bwe.c:655`), with cooldowns `350000LL` (350 ms) and `250000LL` (250 ms) (`bwe.c:657-658`).
   - Cut formula `factor = 1.0 - 0.5 * loss_rate` clamped at `0.72` (`bwe.c:659-660`) only cuts 5% at 10% loss and reaches the 28% cap only at >=56% loss.
4. **Instant snap-to-max causes severe oscillation (`bwe.c:675-681`):**
   - When a single 250–500 ms window drops below 2% loss (`else if (loss_rate < 0.02)` at `bwe.c:675`), `bwe->loss_target_bps = bwe->max_bps;` (`bwe.c:676`) resets the loss ceiling straight to `max_bps` (up to 50 Mbps).
   - Between 2% and 8% loss (`bwe.c:677-681`), `loss_target_bps` multiplies by `1.35` and adds `500000.0` per window.
   - Because `tailrtc_bwe_on_twcc_feedback` computes `combined = min(delay_target_bps, loss_target_bps)` (`bwe.c:877`, followed by optional queue drain at `bwe.c:878-894` and clamp to `target_bps` at `bwe.c:895`), snapping `loss_target_bps` to `max_bps` immediately hands control back to `delay_target_bps`, reproducing the observed 9.7 → 16.7 Mbps rebound within 1 s.
5. **Aggressive AIMD climb and stale/short goodput cap (`aimd_update`, `bwe.c:460-629`):**
   - Clean AIMD growth (`bwe.c:565-629`) climbs at `1.50×/s` (`2.0×/s` during `burst_ramp_until_us`), and `had_overuse` resets after `1500000LL` (1.5 s) at `bwe.c:571-576`.
   - `app_cap` (`bwe.c:605-624`) relies on `bwe->acked_bps` over a short `BWE_ACK_WINDOW_US = 350000LL` (`bwe.c:18`) that freezes on `acked_bytes == 0` (`ack_estimator_update`, `bwe.c:391`), allows `clean_cap = 4.0 * acked_bps + 2000000.0` on LAN (`wan_t = 0.0`), and imposes **no cap at all** when `acked_bps <= 0.0`.
6. **Secondary context (out of scope):** Token-bucket pacer in `tailrtc/src/tailrtc_media.c:131-169` (`compute_pacer_params`) uses `2.5×` pacing multiplier and `>= 262144.0` (256 KiB) burst allowance on clean LAN. Not the root cause (6 Mbps clamp with the same pacer was clean at 60 fps).

## Goals

- Eliminate target oscillation on shallow-buffer / loss-based links by giving `loss_target_bps` hysteresis and smooth time-scaled recovery instead of snapping to `max_bps`.
- React promptly and meaningfully to sustained moderate packet loss (4–8%) using confirmation hysteresis so sparse random drops (~1–1.5%) do not trigger false cuts.
- Bound upward target growth against demonstrated multi-second goodput so idle, zero-ack, or bursty low-rate periods cannot ramp `target_bps` far above proven delivery, and eliminate the 18 Mbps LAN initial-RTT overshoot bump.
- Preserve full recovery to `max_bps` (or `delay_target_bps`) on clean, loss-free links.

## Non-goals

- Modifying the pacer or burst allowance in `tailrtc/src/tailrtc_media.c` (Approach D).
- Client-side (Windows Chrome) or SDP/RTP/TWCC protocol changes.
- Reworking Trendline delay estimation (`trendline_update`) or OWD tracking (`owd_update`).
- Removing the read-only `/api/status` transport counters in `linux/src/host/tr_host_status.c:147-161` and `linux/src/main.c:453-493`.

## Anti-goals (failure modes to design against)

- **Idle / semi-idle collapse:** Goodput bounding must cap *upward growth* only; during idle/ALR or app-limited semi-idle periods, `target_bps` must never be pulled down solely because send rate dropped (`test_idle_alr_jitter_and_had_overuse_decay`, `test_semi_idle_occluded_space_app_nap`, `test_bwe_chaos` `INV1_IDLE_COLLAPSE`).
- **False backoff on sparse mild loss:** Random 0.5–1.5% loss (`NET_HIGH_RTT_MILD_LOSS` in `test_bwe_chaos`) must not trigger repeated cuts or hold resets.
- **Starving clean LAN/WAN recovery:** A clean 12 Mbps LAN path must still reach `>= 45 Mbps` in 4 s (`test_wan_app_limited_burst_and_lan_ramp`), and post-loss recovery with VBR fill as low as `0.45` (`enc_cap = 0.36 * target`) must still reach `0.50 * min(cap, dem)` within 10 s (`test_bwe_chaos` `INV1_NO_STARVATION_UTIL`, `INV3_NO_LIVENESS`).

## Constraints

- Pure C11, zero new dependencies, `-Wall -Wextra -Werror`, following `tailrtc/src/bwe.c` style.
- Changes confined to `tailrtc/` (`tailrtc/src/bwe.c`, `tailrtc/src/tailrtc_bwe.h`, and `tailrtc/tests/`); do **not** modify `tailrtc_media.c`.
- Proven by TDD unit/simulation tests in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`, with all 9 existing `tailrtc` tests passing in Release and ASan+UBSan.
- **Diagnostic clamp cleanup:** The branch currently carries temporary diagnostic instrumentation (`linux/src/host/tr_diag.h`, `#include "tr_diag.h"` + `tr_diag_bitrate_clamp()` in `linux/src/host/tr_host_offer.c:9,137-140` and `linux/src/host/tr_host_sessions.c:3,271-276`, plus `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`). Once the fix is verified by the clamp sweep, remove the diagnostic clamp and its systemd drop-in while keeping the read-only `/api/status` counters.

## Approaches Considered

- **A — Loss-controller hysteresis only:** Stops the snap-to-max oscillation after a >10% loss event, but still ignores 4–9% sustained loss and still allows idle/low-goodput AIMD ramp and 18 Mbps initial LAN start.
- **B — Responsive loss threshold/cut only:** Cuts earlier, but without hysteresis `loss_target_bps` immediately snaps back to `max_bps` on the next `< 2%` window and oscillates faster.
- **C — Goodput-bounded target only:** Prevents idle/unacked ramp to 17 Mbps, but during active motion (`acked_bps` ~7–8 Mbps) clean headroom (`3–4×`) still lets `target_bps` probe above an 8 Mbps ceiling without loss hysteresis holding it down.
- **D — Conservative pacer / burst cap (`tailrtc_media.c:131-169`):** Rejected / out of scope; not the root cause, as the 6 Mbps clamp was clean with the existing pacer.
- **E — Combined A (primary) + B (light) + C (guard), excluding D (Chosen):** Eliminates the snap-to-max oscillation (A), catches sustained moderate loss via two-tier confirmation without false cuts on 1.5% mild loss (B), and prevents unacked/low-goodput/initial-RTT overshoot (C) inside `tailrtc/src/bwe.c` + `tailrtc/src/tailrtc_bwe.h` without touching `tailrtc_media.c`.

## Design (Mechanism and Exact Changes)

### 1. (A, primary) Loss-controller hysteresis (`tailrtc_bwe.h`, `bwe.c:631-687`)

- Add hysteresis tracking fields to `struct tailrtc_bwe_s` (`tailrtc/src/tailrtc_bwe.h:119-124`):
  - `int64_t loss_clean_since_us;` — timestamp when the current `< 2.5%` clean-loss streak started (`0` when reset by a loss cut or sustained `>= 4%` loss).
  - `int64_t last_loss_recover_us;` — timestamp of the last gradual upward step in `loss_target_bps`; updated to `now_us` while waiting inside the hold or neutral/high-qdelay states so recovery begins smoothly at `t = BWE_LOSS_HOLD_US` with zero initial 1 s step jump.
- In `loss_controller_update` (`bwe.c:655-682`):
  - Remove `else if (loss_rate < 0.02) { bwe->loss_target_bps = bwe->max_bps; }` (`bwe.c:675-676`) and remove per-window `1.35× + 500k` recovery during 2–8% loss (`bwe.c:677-681`).
  - On a loss cut or any non-sparse window with `loss_rate >= BWE_LOSS_REACT_THRESH` (`0.04`), reset `bwe->loss_clean_since_us = 0; bwe->last_loss_recover_us = 0;`.
  - In the neutral band (`0.025 <= loss_rate < 0.04` or sparse while `loss_target_bps < max_bps`), pause recovery and set `bwe->last_loss_recover_us = now_us;` without wiping `loss_clean_since_us` (preventing 1.5% random drops from starving clean hold progress).
  - When `loss_rate < 0.025 && bwe->loss_target_bps < bwe->max_bps`:
    - If `bwe->loss_clean_since_us == 0`, set `bwe->loss_clean_since_us = now_us; bwe->last_loss_recover_us = now_us;`.
    - Else if `(now_us - bwe->loss_clean_since_us) < BWE_LOSS_HOLD_US` (`1500000LL`, 1.5 s) or `bwe->qdelay_ms >= 85.0`, set `bwe->last_loss_recover_us = now_us;`.
    - Else if `bwe->goodput_bps > 0.0 || bwe->acked_bps > 0.0`: advance by `dt_sec = clamp((now_us - last_loss_recover_us) / 1e6, 0.0, 1.0)`:
      `recovered = (double)bwe->loss_target_bps * pow(1.35, dt_sec) + 350000.0 * dt_sec;`
      capped by `3.85 * fmax(bwe->goodput_bps, bwe->acked_bps) + 1500000.0` (so `vbr_fill = 0.45` has `0.36 * 3.85 = 1.386 > 1.0` and never stalls `INV3_NO_LIVENESS`, while idle links cannot blind-ramp). Update `bwe->last_loss_recover_us = now_us;`.

### 2. (B, light) Responsive two-tier loss reaction (`tailrtc_bwe.h`, `bwe.c:640-674`)

- Add `uint8_t loss_mod_streak;` to `struct tailrtc_bwe_s`.
- Keep `sparse_sample = (total < 20u || bwe->loss_win_lost < 3u);` (`bwe.c:650`, raised from `15u` to `20u`).
- Use two-tier confirmation so 1.5% random mild loss (`P(>=4/100) = 6.4%` per window, `P(2 consecutive) ≈ 0.4%`) does not cause repeated false cuts:
  - **Moderate tier (`BWE_LOSS_REACT_THRESH = 0.04 <= loss_rate < 0.08`):** when `!sparse_sample && bwe->loss_win_lost >= 4u`, increment `loss_mod_streak`; cut only when `loss_mod_streak >= 2u` (two consecutive windows >= 4%). Reset `loss_mod_streak = 0u` when `loss_rate < 0.04` or sparse.
  - **Immediate tier (`loss_rate >= 0.08`):** cut immediately when `!sparse_sample` and reset `loss_mod_streak = 0u`.
- Cut formula (`bwe.c:659-660`): split the two tiers so sustained moderate loss reacts firmly while heavy bufferbloat loss (16–28% in `test_bwe_chaos` `BUFFERBLOAT_LOSS`) does not collapse `loss_target_bps` down to `min_bps` and miss the 9 s `INV1_NO_STARVATION_UTIL` recovery deadline (seed 191):
  - **Moderate tier (`0.04 <= loss_rate < 0.08`, confirmed):** `factor = 0.85` (15% cut).
  - **Immediate tier (`loss_rate >= 0.08`):** `factor = clamp(0.94 - 0.50 * loss_rate, 0.75, 0.88)` (12% cut at 8–12% loss, 19% at 25%, capped at 25% cut >= 38%).
- `base` (`bwe.c:661-665`): use `bwe->acked_bps` when `bwe->acked_bps > 0.0 && bwe->acked_bps < (double)bwe->target_bps` and either `bwe->qdelay_ms > 100.0` or non-app-limited heavy loss (`bwe->sent_bps >= 0.65 * (double)bwe->target_bps && loss_rate >= 0.08`); otherwise use `(double)bwe->target_bps`.

### 3. (C, guard) Goodput decay, 3-second goodput bound, and LAN initial RTT (`tailrtc_bwe.h`, `bwe.c:94-98, 389-400, 565-629`)

- **Initial LAN RTT (`tailrtc_bwe_on_initial_rtt`, `bwe.c:94-98`):** Remove the `18000000.0` bump when `max_bps >= 30000000u` — initialize `rtt_ms < 15.0` uniformly at `12000000.0` (12 Mbps), matching `test_initial_rtt_bwe_start` (`max_bps = 25M -> 12M`) and preserving `test_wan_app_limited_burst_and_lan_ramp` (`lan >= 45M` in 4 s) while cutting initial static-screen overshoot by 6 Mbps.
- **Zero-ack decay (`ack_estimator_update`, `bwe.c:389-400`):** Keep `rate_window_estimate` unchanged for `sent_estimator_update` (so `test_idle_alr_jitter_and_had_overuse_decay` Phase 3's +9 s gap preserves `sent_bps > 0` for `bwe_is_idle_alr`). In `ack_estimator_update`, when `acked_bytes == 0u` and `bwe->ack_count > 0u`, check the newest slot `(ack_head + TAILRTC_BWE_ACK_WINDOW - 1u) % TAILRTC_BWE_ACK_WINDOW`: if `(now_us - time_us) > BWE_ACK_WINDOW_US` (350 ms), reset `bwe->acked_bps = 0.0;` and `bwe->fast_acked_bps = 0.0;`.
- **3-second sustained `goodput_bps` estimator (`goodput_estimator_update`, called unconditionally from `ack_estimator_update`):**
  - `TAILRTC_BWE_GOODPUT_SLOTS = 16u`, `BWE_GOODPUT_BUCKET_US = 250000LL`, `BWE_GOODPUT_WINDOW_US = 3000000LL`.
  - Fields on `tailrtc_bwe_t`: `goodput_ring[16]`, `goodput_head`, `goodput_count`, `goodput_bucket_start_us`, `goodput_first_us`, `goodput_bps`.
  - On `acked_bytes > 0u`: record `goodput_first_us = now_us` if `0`, and accumulate into the current 250 ms bucket or push a new bucket.
  - Unconditionally (including `acked_bytes == 0u`): if `goodput_first_us == 0 || now_us <= goodput_first_us`, set `goodput_bps = 0.0` and return. Sum `bytes` in `(now_us - BWE_GOODPUT_WINDOW_US, now_us]`. If `sum_bytes == 0u`, set `goodput_bps = 0.0` and return. Else `elapsed_us = now_us - goodput_first_us`, `span_us = clamp(elapsed_us, 40000LL, BWE_GOODPUT_WINDOW_US)`, `goodput_bps = ((double)sum_bytes * 8.0 * 1e6) / (double)span_us`.
- **AIMD bounds (`aimd_update`, `bwe.c:577-629`):**
  - When `bwe->acked_bps <= 0.0`, skip upward `delay_target_bps` growth (`bwe->last_rate_update_us = now_us; return;`).
  - Define `cap_ref = (bwe->goodput_first_us > 0 && (now_us - bwe->goodput_first_us) >= 1000000LL && bwe->goodput_bps > 0.0) ? bwe->goodput_bps : bwe->acked_bps;` (definitive, no burst inflation).
  - Tighten `clean_cap = (3.85 - 2.10 * wan_t) * cap_ref + (1500000.0 - 500000.0 * wan_t)` and `low_rate_cap = fmin(3.85 * cap_ref + 1500000.0, 12000000.0)` (`47.7 Mbps >= 45 Mbps` at `12 Mbps` LAN). Keep `post_cap = 2.25 * cap_ref + 1000000.0` (`had_overuse` clears after 1.5 s clean, handing over to `clean_cap`) and `1.50 * cap_ref + 500000.0` (`last_loss_rate >= 0.06`).
  - Preserve the non-shrinking clamp (`bwe.c:619-623`): `next_bps = fmax(app_cap, (double)bwe->delay_target_bps)` when `next_bps > app_cap`, so idle/ALR never collapses `delay_target_bps`.

## What Is Left to the Builder

- Implement the exact structures, constants, and functions specified above and in the plan, verifying all 9 `tailrtc` tests (Release + ASan/UBSan) and the host E2E clamp sweep.

## Verification

1. **Automated Unit & Simulation Tests (`tailrtc/tests/test_bwe.c` & `test_bwe_chaos.c`):**
   - `test_loss_hysteresis_no_snap_and_clean_recovery`: verifies no snap to `max_bps` on `< 2%` windows during the 1.5 s hold, then smooth monotonic recovery on 10 Mbps clean traffic back to `>= 0.90 * max_bps`.
   - `test_loss_responsive_moderate_loss_and_sparse_guard`: verifies sparse drops + 100 windows of stochastic 1.5% mild loss cause `<= 2` cuts (`loss_target_bps >= 20 Mbps`), while consecutive 5% loss windows cut cleanly (`<= 0.90 * before`).
   - `test_loss_based_bottleneck_low_delay`: simulates a 60 fps stream (`max_bps = 50M`, `on_initial_rtt(6 ms)`, `4 ms` intra-frame packet burst pacing matching `run_two_phase_link_sim`) over an 8 Mbps shallow-buffer FIFO (10 ms buffer, flat 6 ms RTT, 2.5 s motion / 1.5 s pause); asserts `target_bps` stays in `[4.0, 10.5] Mbps` after settle with packet loss `< 5%` (replaces pre-Task-2 `7.25%` loss with `~4.12%`).
   - `test_idle_goodput_cap_prevents_unacked_ramp`: verifies static 1.2 Mbps traffic with periodic 200 ms 6 Mbps bursts stays `<= 10.5 Mbps` (unfixed ramps past `10.5 Mbps`), and 3.25 s of zero-ack feedback decays `acked_bps` and `goodput_bps` to `0.0` while freezing upward target growth.
   - `test_bwe_chaos.c` `NET_LOSS_SHALLOW_BOTTLENECK`: adds a shallow-buffer excess-rate-drop regime (`6–10 Mbps`, flat 2–6 ms OWD) to the 200-seed chaos suite across 30/60/120 fps, asserting `0.80 * vbr_fill * target_bps <= 1.25 * cap_bps` after 4.5 s active and preserving `INV1`–`INV3`.
   - Run all 9 `tailrtc` tests in Release and Debug+ASan+UBSan, plus `cmake --build linux/build --target tailremote` and `ctest --test-dir linux/build -E test_mdns --output-on-failure`.
2. **Manual Host-Side E2E (on Linux/Hyprland -> Windows Chrome):**
   - Sweep `/tmp/opencode/bwe-max-bps` at `6000000`, `8000000`, `10000000` bps using `TAILREMOTE_BWE_MAX_FILE`, then uncapped, dragging windows and scrolling rapidly.
   - Sample `/api/status` (`rtcTargetBps`, `rtcAvailableBps`, `rtcNack`, `rtcRetransPkts`, `rtcFramesSent`) across 20 s motion windows and confirm `rtcAvailableBps` stabilizes near capacity without 9.7 → 16.7 Mbps oscillation or NACK/RTX storms at 60 fps.
3. **Diagnostic Cleanup:**
   - Delete `linux/src/host/tr_diag.h`, remove its includes/calls from `tr_host_offer.c` and `tr_host_sessions.c`, and remove `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`, keeping `tr_host_status.c` and `main.c` counters intact.
