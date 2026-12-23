# BWE Loss-Aware Rate Control Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Eliminate `tailrtc` BWE `target_bps` overshoot and oscillation (10–17 Mbps swings) on shallow-buffer / loss-based links with flat RTT, without starving clean LAN/WAN links or breaking idle/ALR stability.

**Architecture:** Confine all rate-control changes to `tailrtc/src/tailrtc_bwe.h` and `tailrtc/src/bwe.c` using Approach E: (A) add loss-controller clean-streak hysteresis and time-scaled gradual recovery instead of snapping `loss_target_bps` to `max_bps`; (B) lower the loss reaction threshold to ~4% with meaningful cuts and sparse-loss protection; (C) add a 3-second decaying `goodput_bps` estimator and tighten upward AIMD/recovery bounds when acked goodput is zero or low. Prove every mechanism via TDD in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`, verify via Release + ASan/UBSan + host E2E clamp sweep, then remove the temporary diagnostic clamp while keeping read-only `/api/status` counters.

**Tech Stack:** C11, `tailrtc` (`bwe.c`, `tailrtc_bwe.h`), CMake + Ninja + OpenSSL 3 (`-DTAILRTC_CRYPTO_BACKEND=openssl`), `ctest` (Release + ASan/UBSan).

**Spec:** `docs/superpowers/specs/2026-12-23-bwe-loss-aware-rate-control-design.md`

## Global Constraints

- Pure C11, zero new dependencies, `-Wall -Wextra -Werror`, matching `tailrtc/src/bwe.c` conventions.
- Keep changes inside `tailrtc/` (`bwe.c`, `tailrtc_bwe.h`, `tests/`); do **not** modify `tailrtc/src/tailrtc_media.c` (pacer/burst D is out of scope).
- No client-side or SDP/RTP/TWCC protocol changes.
- Goodput bounding caps **upward growth only** — never pull `target_bps` down during idle/ALR or semi-idle periods.
- Do not break any existing assertion in `test_bwe` (`test_wan_app_limited_burst_and_lan_ramp` `lan >= 45 Mbps`, `test_idle_alr_jitter_and_had_overuse_decay`, `test_semi_idle_occluded_space_app_nap`) or `test_bwe_chaos` (200 seeds: `INV1_NO_STARVATION_UTIL`, `INV1_IDLE_COLLAPSE`, `INV2_QUEUE_RUNAWAY`, `INV2_NO_LOSS_BACKOFF`, `INV3_NO_LIVENESS`).
- Keep read-only `/api/status` counters in `linux/src/host/tr_host_status.c` and `linux/src/main.c`; remove ONLY the temporary diagnostic bitrate clamp (`linux/src/host/tr_diag.h`, its calls in `tr_host_offer.c`/`tr_host_sessions.c`, and `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`) in the final task.
- Build `tailrtc` standalone tests in `/tmp/tailrtc-rel` and `/tmp/tailrtc-asan` (since `.gitignore` does not ignore `tailrtc/build/`), and build the host via `cmake --build linux/build --target tailremote`.

## Review Focus

Failure modes the spec implies that must be pinned by named tests before approval:

1. **Snap-to-max oscillation after a loss burst subsides** → pinned by `test_loss_hysteresis_no_snap_and_clean_recovery` (Task 1).
2. **Moderate sustained loss (4–8%) ignored while flat RTT hides queueing** → pinned by `test_loss_responsive_moderate_loss_and_sparse_guard` and `test_loss_based_bottleneck_low_delay` (Task 2).
3. **Sparse 0.5–1.5% random drops causing false cuts** → pinned by `test_loss_responsive_moderate_loss_and_sparse_guard` (Task 2) and `NET_HIGH_RTT_MILD_LOSS` in `test_bwe_chaos` (Task 3).
4. **Idle/zero-ack or low-goodput blind ramp to 17 Mbps (and stale burst pinning `acked_bps`)** → pinned by `test_idle_goodput_cap_prevents_unacked_ramp` (Task 3).
5. **Clean-link recovery or `vbr_fill = 0.45` liveness starvation** → pinned by `test_loss_hysteresis_no_snap_and_clean_recovery` (Task 1), `test_wan_app_limited_burst_and_lan_ramp` (existing), and `test_bwe_chaos` `INV1_NO_STARVATION_UTIL` / `INV3_NO_LIVENESS` + `NET_LOSS_SHALLOW_BOTTLENECK` (Task 3).

---

## File Structure

- `tailrtc/src/tailrtc_bwe.h` — add hysteresis fields (`loss_clean_since_us`, `last_loss_recover_us`) and 3 s goodput ring/state (`goodput_ring`, `goodput_bps`, etc.) to `tailrtc_bwe_t`.
- `tailrtc/src/bwe.c` — update `loss_controller_update`, `ack_estimator_update`, and `aimd_update`.
- `tailrtc/tests/test_bwe.c` — add unit & simulation tests for hysteresis, moderate-loss reaction + sparse guard, loss-based low-delay bottleneck, and idle/low-goodput cap.
- `tailrtc/tests/test_bwe_chaos.c` — add `NET_LOSS_SHALLOW_BOTTLENECK` regime and stability check across 200 seeds.
- `linux/src/host/tr_diag.h` (delete in Task 5), `linux/src/host/tr_host_offer.c`, `linux/src/host/tr_host_sessions.c` — remove temporary clamp after verification.

---

### Task 1: Loss-controller hysteresis and gradual clean recovery (Approach A)

**Files:**
- Modify: `tailrtc/src/tailrtc_bwe.h`
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`

**Interfaces:**
- Consumes: `tailrtc_bwe_t` (`loss_target_bps`, `max_bps`, `min_bps`, `qdelay_ms`, `loss_win_recv`, `loss_win_lost`, `loss_win_start_us`), `clamp_u32`.
- Produces (fields in `tailrtc_bwe_t` at `tailrtc/src/tailrtc_bwe.h:119-124`):
  - `int64_t loss_clean_since_us;`
  - `int64_t last_loss_recover_us;`
  - Constants in `tailrtc/src/bwe.c`: `#define BWE_LOSS_HOLD_US 1500000LL` (1.5 s sustained clean hold before recovery starts).

- [ ] **Step 1: Write the failing test** `test_loss_hysteresis_no_snap_and_clean_recovery(void)` in `tailrtc/tests/test_bwe.c` and call it from `main()`.
  - Trigger a >10% loss window (e.g. 30 packets, 6 lost = 20% loss) so `loss_target_bps` cuts below initial/max (`< 10000000u`).
  - Feed two clean `< 2%` loss windows (0 lost out of 50) at `+250 ms` and `+500 ms` (still `< BWE_LOSS_HOLD_US`): assert `bwe.loss_target_bps` stays held at the cut level (does **not** snap to `max_bps`).
  - Feed clean windows every 250 ms from `+0.75 s` through `+12.0 s`: assert `bwe.loss_target_bps` rises monotonically without single-step jumps (`<= 1.55×` per 1 s) and eventually reaches `>= 0.90 * bwe.max_bps` (or `bwe.max_bps`).

- [ ] **Step 2: Configure and run to verify RED.**

```bash
cmake -S tailrtc -B /tmp/tailrtc-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILRTC_CRYPTO_BACKEND=openssl
cmake --build /tmp/tailrtc-rel --target test_bwe
/tmp/tailrtc-rel/test_bwe
```
Expected: FAIL at the hold assertion because `bwe.c:676` snaps `loss_target_bps = bwe->max_bps` on the first `< 2%` window.

- [ ] **Step 3: Add `loss_clean_since_us` and `last_loss_recover_us` to `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`) and implement hysteresis in `loss_controller_update` (`tailrtc/src/bwe.c:631-687`).**
  - On a loss cut, reset `bwe->loss_clean_since_us = 0; bwe->last_loss_recover_us = 0;`.
  - When `loss_rate >= 0.02 && !sparse_sample`, reset `bwe->loss_clean_since_us = 0; bwe->last_loss_recover_us = 0;` (hold steady in `[0.02, react_thresh)` — remove the old `loss_rate <= 0.08` `1.35× + 500k` block at `bwe.c:677-681`).
  - When `loss_rate < 0.02 && bwe->loss_target_bps < bwe->max_bps`:
    - If `bwe->loss_clean_since_us == 0`, set `bwe->loss_clean_since_us = now_us; bwe->last_loss_recover_us = now_us;`.
    - Else if `(now_us - bwe->loss_clean_since_us) >= BWE_LOSS_HOLD_US && bwe->qdelay_ms < 85.0`: compute `dt_sec = (double)(now_us - bwe->last_loss_recover_us) / 1e6` clamped to `[0.0, 1.0]`; if `dt_sec > 0.0`, set `recovered = (double)bwe->loss_target_bps * pow(1.35, dt_sec) + 350000.0 * dt_sec`, update `bwe->loss_target_bps = clamp_u32(recovered, bwe->min_bps, bwe->max_bps)`, and set `bwe->last_loss_recover_us = now_us;`.
  - When `bwe->loss_target_bps == bwe->max_bps`, clear `loss_clean_since_us = 0`.

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS (both `test_bwe` and `test_bwe_chaos` 200/200 seeds).

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/tailrtc_bwe.h tailrtc/src/bwe.c tailrtc/tests/test_bwe.c
git commit -m "tailrtc/bwe: add loss-controller hysteresis and gradual recovery"
```

---

### Task 2: Responsive moderate-loss reaction + low-delay bottleneck test (Approach B)

**Files:**
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`

**Interfaces:**
- Consumes: Task 1's `loss_clean_since_us` / `last_loss_recover_us`, `loss_controller_update` (`bwe.c:631-687`), `acked_bps`, `sent_bps`, `qdelay_ms`.
- Produces (constants/logic in `tailrtc/src/bwe.c`):
  - `#define BWE_LOSS_REACT_THRESH 0.04` (4% loss trigger).
  - Updated `sparse_sample = (total < 20u || bwe->loss_win_lost < 3u)` and cut factor `clamp(0.90 - 0.75 * loss_rate, 0.65, 0.88)`.

- [ ] **Step 1: Write the failing tests** in `tailrtc/tests/test_bwe.c` and register both in `main()`:
  - `test_loss_responsive_moderate_loss_and_sparse_guard(void)`:
    - Part A (sparse guard): send 100 packets with 1 lost (1% loss) and 15 packets with 2 lost (`total < 20 || lost < 3`) across multiple windows; assert `bwe.loss_target_bps == bwe.max_bps` (no false cut).
    - Part B (moderate loss): send 100 packets with 5 lost (5% loss, non-idle `sent_bps >= 2 Mbps`); assert `bwe.loss_target_bps < init_bps` (`<= 0.90 * init_bps`).
  - `test_loss_based_bottleneck_low_delay(void)`:
    - Simulate a 60 fps video stream for 15 s (`max_bps = 25000000u`, `on_initial_rtt` at `8.0 ms` -> starts at `12 Mbps`, `demand = 18 Mbps`) over a **loss-based shallow-buffer bottleneck** (`cap_bps = 8000000.0`, flat `one_way_us = 4000LL` with **zero queueing delay** `qdelay == 0`, dropping packets probabilistically/deterministically whenever instantaneous send rate exceeds `cap_bps`: drop fraction `max(0, (send_bps - cap_bps) / send_bps)` once rate > `cap_bps`).
    - Record `min_target`, `max_target`, and `loss_pkts` over `t = 4 s .. 15 s` (after initial convergence).
    - Assert: `max_target <= 10500000u` (does not sit/oscillate up at 12.5–17 Mbps), `max_target - min_target <= 3500000u` (no large oscillation), and `bwe.target_bps >= 5000000u` (does not collapse).

- [ ] **Step 2: Run to verify RED.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe && /tmp/tailrtc-rel/test_bwe
```
Expected: FAIL — `loss_controller_update` ignores 5% loss (`> 0.10`) and `test_loss_based_bottleneck_low_delay` fails `max_target <= 10500000u`.

- [ ] **Step 3: Update `loss_controller_update` (`tailrtc/src/bwe.c:649-674`).**
  - Set `int sparse_sample = (total < 20u || bwe->loss_win_lost < 3u);`.
  - Change reaction condition from `loss_rate > 0.10` to `loss_rate >= BWE_LOSS_REACT_THRESH` (`0.04`).
  - Compute `double factor = 0.90 - 0.75 * loss_rate;` clamped to `[0.65, 0.88]`.
  - Set `base`: if `bwe->acked_bps > 0.0 && bwe->acked_bps < (double)bwe->target_bps && (bwe->qdelay_ms > 100.0 || (bwe->sent_bps >= 0.65 * (double)bwe->target_bps && loss_rate >= 0.08))`, use `bwe->acked_bps`; else use `(double)bwe->target_bps`.

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS.

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/bwe.c tailrtc/tests/test_bwe.c
git commit -m "tailrtc/bwe: react to sustained moderate loss and add low-delay bottleneck test"
```

---

### Task 3: Goodput-bounded target growth + chaos regime (Approach C)

**Files:**
- Modify: `tailrtc/src/tailrtc_bwe.h`
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`
- Test: `tailrtc/tests/test_bwe_chaos.c`

**Interfaces:**
- Consumes: `ack_estimator_update` (`bwe.c:389-400`), `aimd_update` (`bwe.c:565-628`), `loss_controller_update` (`bwe.c:631-687`).
- Produces:
  - In `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`):
    - `#define TAILRTC_BWE_GOODPUT_SLOTS 16u`
    - `tailrtc_bwe_ack_sample_t goodput_ring[TAILRTC_BWE_GOODPUT_SLOTS];`
    - `size_t goodput_head; size_t goodput_count; int64_t goodput_bucket_start_us; double goodput_bps;`
  - In `tailrtc/src/bwe.c`:
    - `#define BWE_GOODPUT_WINDOW_US 3000000LL`
    - `#define BWE_GOODPUT_BUCKET_US 250000LL`
    - `goodput_estimator_update(tailrtc_bwe_t *bwe, int64_t now_us, uint32_t acked_bytes)` called on every TWCC feedback (even when `acked_bytes == 0u` so silence decays `goodput_bps`).

- [ ] **Step 1: Write the failing tests** in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`:
  - In `tailrtc/tests/test_bwe.c`, add `test_idle_goodput_cap_prevents_unacked_ramp(void)` and register in `main()`:
    - Part A (low-rate / static cap): initialize at `min=300k, max=25M` (default `4M`), send 1.2 Mbps static traffic with 0% loss and flat delay for 6 s; assert `bwe.target_bps <= 7500000u` (cannot blind-ramp to 10–17 Mbps on <1.5 Mbps goodput).
    - Part B (zero-ack hold): ramp to 15 Mbps at 15 Mbps active traffic, then feed 3 s of TWCC feedback reporting 0 acked bytes (or pure keepalive): assert `bwe.goodput_bps` decays (`< 2000000.0`) while `bwe.target_bps` does **not** collapse (`>= 12000000u`) and does **not** climb higher during unacked silence.
  - In `tailrtc/tests/test_bwe_chaos.c`:
    - Add `NET_LOSS_SHALLOW_BOTTLENECK` to `net_regime_t` (`cap_bps` 6–10 Mbps, `prop_one_way_ms` 2–6 ms, `queue_max_ms = 5.0` or excess-rate probabilistic drop with flat OWD — simulating a shallow-buffer loss-only link where delay does not build!).
    - In `run_trajectory`, assert that during `NET_LOSS_SHALLOW_BOTTLENECK` + `SRC_ACTIVE_4K` after a 4.0 s settle window, `smp.target_bps <= (uint32_t)(1.45 * net.cap_bps)` (never sits far above the shallow bottleneck's capacity).

- [ ] **Step 2: Run to verify RED.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: FAIL — `test_idle_goodput_cap_prevents_unacked_ramp` fails `target_bps <= 7500000u` (since `4.0 * 1.2M + 2.0M = 6.8M` or unacked/burst reaches higher) and/or `NET_LOSS_SHALLOW_BOTTLENECK` exceeds `1.45 * cap_bps` or oscillates.

- [ ] **Step 3: Implement `goodput_bps` tracking and goodput bounds in `tailrtc/src/tailrtc_bwe.h` and `tailrtc/src/bwe.c`.**
  - Add `goodput_ring`, `goodput_head`, `goodput_count`, `goodput_bucket_start_us`, `goodput_bps` to `tailrtc_bwe_t`.
  - Implement `goodput_estimator_update(bwe, now_us, acked_bytes)` (250 ms buckets over `BWE_GOODPUT_WINDOW_US = 3000000LL`, summing bytes in `[now_us - BWE_GOODPUT_WINDOW_US, now_us]` over `span = max(elapsed_span, 1000000LL)` once >= 1 s has elapsed, else `elapsed_span`). Call it from `tailrtc_bwe_on_twcc_feedback` unconditionally (`bwe.c:868`), even when `acked_bytes == 0`.
  - In `aimd_update` (`bwe.c:580-628`):
    - Skip upward `delay_target_bps` growth when `bwe->acked_bps <= 0.0`.
    - Compute `cap_ref_bps`: when `bwe->goodput_bps > 0.0`, use `bwe->goodput_bps` if `bwe->loss_target_bps < bwe->max_bps` or `bwe->had_overuse`, else `fmax(bwe->goodput_bps, bwe->acked_bps)` (Wait: verify against Part A of `test_idle_goodput_cap_prevents_unacked_ramp` and `test_wan_app_limited_burst_and_lan_ramp` `lan`!).
    - Tighten `clean_cap` to `(3.75 - 2.00 * wan_t) * cap_ref_bps + (1500000.0 - 500000.0 * wan_t)` and `low_rate_cap = 3.75 * cap_ref_bps + 1500000.0` (capped at `12000000.0`).
    - Keep `next_bps = (app_cap > (double)bwe->delay_target_bps) ? app_cap : (double)bwe->delay_target_bps;` so idle/ALR never collapses `delay_target_bps`.
  - In `loss_controller_update` (`bwe.c:675-682`):
    - Require `bwe->goodput_bps > 0.0 || bwe->acked_bps > 0.0` to step `loss_target_bps` upward, and cap `recovered` by `2.75 * rec_ref + 1000000.0` (`rec_ref = bwe->goodput_bps > 0.0 ? bwe->goodput_bps : bwe->acked_bps`).

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS (all `test_bwe` assertions + 200/200 `test_bwe_chaos` seeds).

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/tailrtc_bwe.h tailrtc/src/bwe.c tailrtc/tests/test_bwe.c tailrtc/tests/test_bwe_chaos.c
git commit -m "tailrtc/bwe: bound target growth against 3s goodput and add shallow-loss chaos regime"
```

---

### Task 4: Full build verification (Release + ASan/UBSan + Linux host) and manual E2E sweep

**Files:** None modified (verification only).

- [ ] **Step 1: Run the entire `tailrtc` test suite in Release.**

```bash
cmake -S tailrtc -B /tmp/tailrtc-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILRTC_CRYPTO_BACKEND=openssl
cmake --build /tmp/tailrtc-rel
ctest --test-dir /tmp/tailrtc-rel --output-on-failure
```
Expected: 9/9 tests pass.

- [ ] **Step 2: Run the entire `tailrtc` test suite under ASan + UBSan.**

```bash
cmake -S tailrtc -B /tmp/tailrtc-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTAILRTC_CRYPTO_BACKEND=openssl -DTAILRTC_ENABLE_SANITIZERS=ON
cmake --build /tmp/tailrtc-asan
ctest --test-dir /tmp/tailrtc-asan --output-on-failure
```
Expected: 9/9 tests pass with zero sanitizer errors.

- [ ] **Step 3: Rebuild the Linux host binary.**

```bash
cmake --build linux/build --target tailremote
```
Expected: builds cleanly with `-Wall -Wextra -Werror`.

- [ ] **Step 4: Manual host-side E2E clamp sweep (Linux/Hyprland host -> Windows Chrome client).**
  - Restart user service (`systemctl --user restart tailremote-host`), then sweep `/tmp/opencode/bwe-max-bps` across `6000000`, `8000000`, `10000000`, and uncapped (`rm -f /tmp/opencode/bwe-max-bps` or `0`), dragging windows / switching workspaces / fast scrolling for 20 s per step.
  - Sample `/api/status` before and after each 20 s motion window and record `rtcTargetBps`, `rtcAvailableBps`, `rtcNack`, `rtcRetransPkts`, `rtcSlabDrops`, `rtcFramesSent`, and client decode fps.
  - Confirm uncapped motion no longer oscillates to 10–17 Mbps or drives >10% loss / ~44 RTX/s.

- [ ] **Step 5: Clean up temporary build dirs in `/tmp`.**

```bash
rm -rf /tmp/tailrtc-rel /tmp/tailrtc-asan
```

---

### Task 5: Remove temporary diagnostic clamp and systemd drop-in

**Files:**
- Delete: `linux/src/host/tr_diag.h`
- Modify: `linux/src/host/tr_host_offer.c`
- Modify: `linux/src/host/tr_host_sessions.c`
- Remove external drop-in: `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`
- Keep unchanged: `linux/src/host/tr_host_status.c` and `linux/src/main.c` (read-only `/api/status` counters).

**Interfaces:** Removes `tr_diag_bitrate_clamp()`; restores direct `max_bps` / `new_cap` handling in `tr_host_offer.c` and `tr_host_sessions.c`.

- [ ] **Step 1: Delete `linux/src/host/tr_diag.h` and remove its `#include` and clamp blocks from `linux/src/host/tr_host_offer.c` (lines 9, 137–140) and `linux/src/host/tr_host_sessions.c` (lines 3, 270–276).**

- [ ] **Step 2: Remove the temporary systemd drop-in and reload systemd.**

```bash
rm -f ~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf /tmp/opencode/bwe-max-bps
systemctl --user daemon-reload
```

- [ ] **Step 3: Verify `git grep` shows zero remaining references to `tr_diag_bitrate_clamp` or `TAILREMOTE_BWE_MAX` while `/api/status` `rtc*` fields remain intact.**

```bash
rg -n "tr_diag_bitrate_clamp|TAILREMOTE_BWE_MAX|tr_diag\.h" linux/ || true
rg -n "rtcTargetBps|rtcAvailableBps" linux/src/host/tr_host_status.c linux/src/main.c
```

- [ ] **Step 4: Rebuild host and run Linux + `tailrtc` tests.**

```bash
cmake --build linux/build --target tailremote
cmake -S tailrtc -B /tmp/tailrtc-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILRTC_CRYPTO_BACKEND=openssl && cmake --build /tmp/tailrtc-rel && ctest --test-dir /tmp/tailrtc-rel --output-on-failure && rm -rf /tmp/tailrtc-rel
```
Expected: `tailremote` builds clean and 9/9 `tailrtc` tests pass.

- [ ] **Step 5: Commit.**

```bash
git rm linux/src/host/tr_diag.h
git add linux/src/host/tr_host_offer.c linux/src/host/tr_host_sessions.c
git commit -m "diag: remove temporary BWE max bitrate clamp after verification"
```

---

## Self-Review

- **Spec coverage:** Hysteresis + gradual recovery (T1), moderate loss reaction + sparse guard + low-delay bottleneck test (T2), 3 s goodput bound + chaos regime (T3), Release/ASan/host build + manual E2E sweep (T4), diagnostic clamp removal while keeping `/api/status` counters (T5).
- **Review Focus coverage:** Snap-to-max oscillation (T1), 4–8% moderate loss on flat RTT (T2), sparse random drops (T2/T3), idle/zero-ack blind ramp (T3), clean recovery / VBR `0.45` liveness (T1/T3).
- **Constraints check:** Zero changes outside `tailrtc/` for the BWE fix (`tailrtc_media.c` untouched); `tr_host_status.c` and `main.c` counters preserved; exact build/test commands verified with `-DTAILRTC_CRYPTO_BACKEND=openssl`.
