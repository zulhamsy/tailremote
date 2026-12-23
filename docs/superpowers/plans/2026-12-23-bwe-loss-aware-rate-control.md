# BWE Loss-Aware Rate Control Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Eliminate `tailrtc` BWE `target_bps` overshoot and oscillation (10–17 Mbps swings) on shallow-buffer / loss-based links with flat RTT, without starving clean LAN/WAN links or breaking idle/ALR stability.

**Architecture:** Confine all rate-control changes to `tailrtc/src/tailrtc_bwe.h` and `tailrtc/src/bwe.c` using Approach E: (A) add loss-controller clean-streak hysteresis and time-scaled gradual recovery instead of snapping `loss_target_bps` to `max_bps`; (B) add two-tier loss reaction (4% confirmed over 2 consecutive windows, 8% immediate) with meaningful cuts and sparse-loss protection; (C) decay `acked_bps` after >350 ms of zero-ack feedback, add a 3-second decaying `goodput_bps` estimator, tighten upward AIMD/recovery bounds, and remove the 18 Mbps LAN initial-RTT bump. Prove every mechanism via TDD in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`, verify via Release + ASan/UBSan + host E2E clamp sweep, then remove the temporary diagnostic clamp while keeping read-only `/api/status` counters.

**Tech Stack:** C11, `tailrtc` (`bwe.c`, `tailrtc_bwe.h`), CMake + Ninja + OpenSSL 3 (`-DTAILRTC_CRYPTO_BACKEND=openssl`), `ctest` (Release + ASan/UBSan).

**Spec:** `docs/superpowers/specs/2026-12-23-bwe-loss-aware-rate-control-design.md`

## Global Constraints

- Pure C11, zero new dependencies, `-Wall -Wextra -Werror`, matching `tailrtc/src/bwe.c` conventions.
- Keep changes inside `tailrtc/` (`bwe.c`, `tailrtc_bwe.h`, `tests/`); do **not** modify `tailrtc/src/tailrtc_media.c` (pacer/burst D is out of scope).
- No client-side or SDP/RTP/TWCC protocol changes.
- Goodput bounding caps **upward growth only** — never pull `target_bps` down during idle/ALR or semi-idle periods.
- Do not break any existing assertion in `test_bwe` (`test_wan_app_limited_burst_and_lan_ramp` `lan >= 45 Mbps`, `test_idle_alr_jitter_and_had_overuse_decay`, `test_semi_idle_occluded_space_app_nap`, `test_initial_rtt_bwe_start`) or `test_bwe_chaos` (200 seeds: `INV1_NO_STARVATION_UTIL`, `INV1_IDLE_COLLAPSE`, `INV2_QUEUE_RUNAWAY`, `INV2_NO_LOSS_BACKOFF`, `INV3_NO_LIVENESS`).
- Keep read-only `/api/status` counters in `linux/src/host/tr_host_status.c` and `linux/src/main.c`; remove ONLY the temporary diagnostic bitrate clamp (`linux/src/host/tr_diag.h`, its calls in `tr_host_offer.c`/`tr_host_sessions.c`, and `~/.config/systemd/user/tailremote-host.service.d/bwe-diag.conf`) in the final task.
- Build `tailrtc` standalone tests in `/tmp/tailrtc-rel` and `/tmp/tailrtc-asan` (since `.gitignore` does not ignore `tailrtc/build/`), and build the host via `cmake --build linux/build --target tailremote`.

## Review Focus

Failure modes the spec implies that must be pinned by named tests before approval:

1. **Snap-to-max oscillation after a loss burst subsides** → pinned by `test_loss_hysteresis_no_snap_and_clean_recovery` (Task 1).
2. **Moderate sustained loss (4–8%) ignored while flat RTT hides queueing** → pinned by `test_loss_responsive_moderate_loss_and_sparse_guard` and `test_loss_based_bottleneck_low_delay` (Task 2).
3. **Sparse 0.5–1.5% random drops causing false cuts** → pinned by `test_loss_responsive_moderate_loss_and_sparse_guard` (100-window stochastic 1.5% test, Task 2) and `NET_HIGH_RTT_MILD_LOSS` in `test_bwe_chaos` (Task 3).
4. **Idle/zero-ack or bursty low-goodput ramp and 18 Mbps LAN initial start** → pinned by `test_idle_goodput_cap_prevents_unacked_ramp` (Task 3) and `test_loss_based_bottleneck_low_delay` with `max_bps = 50M` (Task 2).
5. **Clean-link recovery or `vbr_fill = 0.45` liveness starvation** → pinned by `test_loss_hysteresis_no_snap_and_clean_recovery` (Task 1), `test_wan_app_limited_burst_and_lan_ramp` (existing), and `test_bwe_chaos` `INV1_NO_STARVATION_UTIL` / `INV3_NO_LIVENESS` + `NET_LOSS_SHALLOW_BOTTLENECK` (Task 3).

---

## File Structure

- `tailrtc/src/tailrtc_bwe.h` — add hysteresis fields (`loss_clean_since_us`, `last_loss_recover_us`, `loss_mod_streak`) and 3 s goodput ring/state (`goodput_ring`, `goodput_head`, `goodput_count`, `goodput_bucket_start_us`, `goodput_first_us`, `goodput_bps`) to `tailrtc_bwe_t`.
- `tailrtc/src/bwe.c` — update `tailrtc_bwe_on_initial_rtt`, `loss_controller_update`, `ack_estimator_update` + `goodput_estimator_update`, and `aimd_update`.
- `tailrtc/tests/test_bwe.c` — add unit & simulation tests for hysteresis, two-tier moderate-loss reaction + 1.5% stochastic guard, 8 Mbps shallow-FIFO low-delay bottleneck (`max_bps = 50M`), and bursty-idle / zero-ack goodput cap.
- `tailrtc/tests/test_bwe_chaos.c` — add `NET_LOSS_SHALLOW_BOTTLENECK` regime (`shallow_loss = 1`, flat OWD, excess-rate drop) and `INV2_SHALLOW_OVERSHOOT` check across 200 seeds.
- `linux/src/host/tr_diag.h` (delete in Task 5), `linux/src/host/tr_host_offer.c`, `linux/src/host/tr_host_sessions.c` — remove temporary clamp after verification.

---

### Task 1: Loss-controller hysteresis and smooth recovery (Approach A)

**Files:**
- Modify: `tailrtc/src/tailrtc_bwe.h`
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`

**Interfaces:**
- Consumes: `tailrtc_bwe_t` (`loss_target_bps`, `max_bps`, `min_bps`, `qdelay_ms`, `loss_win_recv`, `loss_win_lost`, `loss_win_start_us`), `clamp_u32`.
- Produces (fields in `tailrtc_bwe_t` at `tailrtc/src/tailrtc_bwe.h:119-124`):
  - `int64_t loss_clean_since_us;`
  - `int64_t last_loss_recover_us;`
  - Constant in `tailrtc/src/bwe.c`: `#define BWE_LOSS_HOLD_US 1500000LL` (1.5 s sustained clean hold before recovery starts).

- [ ] **Step 1: Write the failing test** `test_loss_hysteresis_no_snap_and_clean_recovery(void)` in `tailrtc/tests/test_bwe.c` and call it from `main()`.
  - Establish a `10 Mbps` clean baseline (`15` batches of `100` × `1250 B` packets at `1000 us` spacing = `100 ms` per batch).
  - Trigger a `20%` loss cut (`100` packets, every 5th lost) so `loss_target_bps` cuts below `10 Mbps` (`cut_bps < 10000000u`).
  - Feed `5` clean `< 2%` windows (`0` lost out of `100`, `500 ms < BWE_LOSS_HOLD_US`): assert `bwe.loss_target_bps == cut_bps` on every window (must **not** snap to `max_bps`).
  - Feed `120` clean `10 Mbps` windows (`12 s` at `100 ms`/batch): assert monotonic recovery with bounded step size (`<= prev * 1.15 + 150000.0`, verifying no 1.0 s step jump at hold expiry) and `bwe.loss_target_bps >= 22500000u` (`>= 0.90 * max_bps`).

- [ ] **Step 2: Configure and run to verify RED.**

```bash
cmake -S tailrtc -B /tmp/tailrtc-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILRTC_CRYPTO_BACKEND=openssl
cmake --build /tmp/tailrtc-rel --target test_bwe
/tmp/tailrtc-rel/test_bwe
```
Expected: FAIL at `bwe.loss_target_bps == cut_bps` because `bwe.c:676` snaps `loss_target_bps = bwe->max_bps` on the first clean window.

- [ ] **Step 3: Add `loss_clean_since_us` and `last_loss_recover_us` to `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`) and implement hysteresis in `loss_controller_update` (`tailrtc/src/bwe.c:631-687`).**
  - On a loss cut, reset `bwe->loss_clean_since_us = 0; bwe->last_loss_recover_us = 0;`.
  - When `loss_rate >= 0.04 && !sparse_sample`, reset `bwe->loss_clean_since_us = 0; bwe->last_loss_recover_us = 0;` (remove the old `loss_rate <= 0.08` `1.35× + 500k` block at `bwe.c:677-681`).
  - When `loss_rate < 0.025 && bwe->loss_target_bps < bwe->max_bps`:
    - If `bwe->loss_clean_since_us == 0`, set `bwe->loss_clean_since_us = now_us; bwe->last_loss_recover_us = now_us;`.
    - Else if `(now_us - bwe->loss_clean_since_us) < BWE_LOSS_HOLD_US || bwe->qdelay_ms >= 85.0`, update `bwe->last_loss_recover_us = now_us;` (prevents a 1.0 s step jump when hold expires).
    - Else compute `dt_sec = clamp((now_us - bwe->last_loss_recover_us) / 1e6, 0.0, 1.0)`; if `dt_sec > 0.0`, set `recovered = (double)bwe->loss_target_bps * pow(1.35, dt_sec) + 350000.0 * dt_sec`, update `bwe->loss_target_bps = clamp_u32(recovered, bwe->min_bps, bwe->max_bps)`, and set `bwe->last_loss_recover_us = now_us;`.
  - In `[0.025, 0.04)` or sparse while `loss_target_bps < max_bps`, set `bwe->last_loss_recover_us = now_us;` (pause recovery without wiping `loss_clean_since_us`).
  - When `bwe->loss_target_bps >= bwe->max_bps`, clear `loss_clean_since_us = 0; last_loss_recover_us = 0;`.

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS (`test_bwe` + `test_bwe_chaos` 200/200 seeds).

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/tailrtc_bwe.h tailrtc/src/bwe.c tailrtc/tests/test_bwe.c
git commit -m "tailrtc/bwe: add loss-controller hysteresis and gradual recovery"
```

---

### Task 2: Two-tier loss reaction, 12 Mbps LAN initial RTT, and shallow-FIFO test (Approach B + Initial RTT)

**Files:**
- Modify: `tailrtc/src/tailrtc_bwe.h`
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`

**Interfaces:**
- Consumes: Task 1's `loss_clean_since_us` / `last_loss_recover_us`, `loss_controller_update` (`bwe.c:631-687`), `tailrtc_bwe_on_initial_rtt` (`bwe.c:88-109`), `acked_bps`, `sent_bps`, `qdelay_ms`.
- Produces:
  - Field in `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`): `uint8_t loss_mod_streak;`
  - Constant in `tailrtc/src/bwe.c`: `#define BWE_LOSS_REACT_THRESH 0.04`
  - Updated `sparse_sample = (total < 20u || bwe->loss_win_lost < 3u)`, two-tier trigger (`loss_rate >= 0.08` immediate, `[0.04, 0.08)` with `loss_win_lost >= 4u` confirmed over `loss_mod_streak >= 2u`), cut factor `clamp(0.90 - 0.75 * loss_rate, 0.65, 0.88)`, and `12000000.0` LAN start in `tailrtc_bwe_on_initial_rtt` (`bwe.c:96`).

- [ ] **Step 1: Write the failing tests** in `tailrtc/tests/test_bwe.c` and register both in `main()`:
  - `test_loss_responsive_moderate_loss_and_sparse_guard(void)`:
    - Part A (sparse + stochastic 1.5% mild loss): drive at `10 Mbps`, feed `15` pkts with `2` lost (assert `loss_target_bps == 25000000u`), then run `100` windows of `100` packets (`~10 s`) with deterministic PRNG `1.5%` random drops; assert `cuts <= 2` and `bwe.loss_target_bps >= 20000000u`.
    - Part B (sustained 5% loss): drive at `10 Mbps`, feed `6` windows of `100` packets with `5` lost (`5%` loss, `250 ms` spacing); assert `bwe.loss_target_bps <= (uint32_t)(0.90 * (double)before)`.
  - `test_loss_based_bottleneck_low_delay(void)`:
    - Initialize `tailrtc_bwe_init(&bwe, 300000u, 50000000u);` and call `tailrtc_bwe_on_initial_rtt(&bwe, 6.0, &init_bps);` (exercises the `max_bps = 50M` host path).
    - Simulate 16 s at 60 fps over an `8.0 Mbps` shallow-buffer FIFO (`qmax_us = 10000LL`, flat `one_way_us = 3000LL` -> `qdelay <= 10 ms`), cycling `2.5 s` motion (`18 Mbps` demand) and `1.5 s` static pause (`1.5 Mbps` demand).
    - Measure `min_target`, `max_target`, and `post_loss` over `t = 4.0 s .. 16.0 s`: assert `max_target <= 10500000u`, `min_target >= 4000000u`, and `post_loss < 0.05`.

- [ ] **Step 2: Run to verify RED.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe && /tmp/tailrtc-rel/test_bwe
```
Expected: FAIL — `5%` loss is ignored (`> 0.10`) in Part B and `test_loss_based_bottleneck_low_delay` fails `post_loss < 0.05` (~10.56% loss).

- [ ] **Step 3: Implement two-tier loss reaction and 12 Mbps LAN initial RTT.**
  - Add `uint8_t loss_mod_streak;` to `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`).
  - In `tailrtc_bwe_on_initial_rtt` (`tailrtc/src/bwe.c:96`), replace `(bwe->max_bps >= 30000000u) ? 18000000.0 : 12000000.0` with `12000000.0`.
  - In `loss_controller_update` (`tailrtc/src/bwe.c:649-674`):
    - `int sparse_sample = (total < 20u || bwe->loss_win_lost < 3u);`
    - `int mod_hit = (!sparse_sample && loss_rate >= BWE_LOSS_REACT_THRESH && loss_rate < 0.08 && bwe->loss_win_lost >= 4u);`
    - Update `loss_mod_streak` (increment up to 255 on `mod_hit`, else reset to `0`).
    - `int loss_trigger = !sparse_sample && !is_idle_alr && (loss_rate >= 0.08 || (mod_hit && bwe->loss_mod_streak >= 2u));`
    - On trigger: `factor = clamp(0.90 - 0.75 * loss_rate, 0.65, 0.88)`; `base` uses `bwe->acked_bps` when `acked_bps > 0.0 && acked_bps < (double)target_bps && (qdelay_ms > 100.0 || (sent_bps >= 0.65 * (double)target_bps && loss_rate >= 0.08))`, else `(double)bwe->target_bps`; reset `loss_clean_since_us = 0`, `last_loss_recover_us = 0`, `loss_mod_streak = 0`.

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS.

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/tailrtc_bwe.h tailrtc/src/bwe.c tailrtc/tests/test_bwe.c
git commit -m "tailrtc/bwe: add two-tier loss reaction, 12M LAN init, and shallow-FIFO test"
```

---

### Task 3: Zero-ack decay, 3-second goodput guard, and shallow-loss chaos regime (Approach C)

**Files:**
- Modify: `tailrtc/src/tailrtc_bwe.h`
- Modify: `tailrtc/src/bwe.c`
- Test: `tailrtc/tests/test_bwe.c`
- Test: `tailrtc/tests/test_bwe_chaos.c`

**Interfaces:**
- Consumes: `ack_estimator_update` (`bwe.c:389-400`), `aimd_update` (`bwe.c:565-629`), `loss_controller_update` (`bwe.c:631-687`).
- Produces:
  - In `tailrtc/src/tailrtc_bwe.h`:
    - `#define TAILRTC_BWE_GOODPUT_SLOTS 16u`
    - `tailrtc_bwe_ack_sample_t goodput_ring[TAILRTC_BWE_GOODPUT_SLOTS];`
    - `size_t goodput_head; size_t goodput_count; int64_t goodput_bucket_start_us; int64_t goodput_first_us; double goodput_bps;`
  - In `tailrtc/src/bwe.c`:
    - `#define BWE_GOODPUT_WINDOW_US 3000000LL`
    - `#define BWE_GOODPUT_BUCKET_US 250000LL`
    - `static void goodput_estimator_update(tailrtc_bwe_t *bwe, int64_t now_us, uint32_t acked_bytes);`

- [ ] **Step 1: Write the failing tests** in `tailrtc/tests/test_bwe.c` and `tailrtc/tests/test_bwe_chaos.c`:
  - In `tailrtc/tests/test_bwe.c`, add `test_idle_goodput_cap_prevents_unacked_ramp(void)` and register in `main()`:
    - Part A (bursty low-rate static screen): run `1.2 s` static `1.2 Mbps`, then `8` cycles of (`200 ms` `6.0 Mbps` burst + `1.3 s` `1.2 Mbps` static, avg `~1.84 Mbps`); assert `bwe.target_bps <= 10500000u`.
    - Part B (zero-ack silence decay): ramp at `10 Mbps` for `36` batches (`>= 12 Mbps` and `< 22 Mbps`), then feed `13` rounds (`3.25 s` at `250 ms` intervals) of TWCC feedback with `0` newly acked bytes (`sym=3` on already-acked `seq - 1`), recording `settled_bps` at `r == 2` (after `> 350 ms` ack window expires); assert `bwe.acked_bps == 0.0`, `bwe.goodput_bps == 0.0`, and `bwe.target_bps == settled_bps` (freezes growth without collapsing).
  - In `tailrtc/tests/test_bwe_chaos.c`:
    - Add `int shallow_loss;` to `sim_net_t`; in `sim_step_frame`, when `net->shallow_loss` is set, skip FIFO queue accumulation (flat OWD `send_us + prop_one_way_ms + jitter_ms`, `cur_queue_ms = 0.0`) and drop packets with `drop_p = (send_bps > cap_bps) ? ((send_bps - cap_bps) / send_bps) : 0.0`.
    - Add `NET_LOSS_SHALLOW_BOTTLENECK` to `net_regime_t`, `net_name()`, and `pick_net_regime()` (`cap_bps` in `6–10 Mbps`, `prop_one_way_ms` in `2–6 ms`, `shallow_loss = 1`, `8–14 s`, ~10% regime weight).
    - Add `INV2_SHALLOW_OVERSHOOT` in `run_trajectory`: after `4.5 s` in `NET_LOSS_SHALLOW_BOTTLENECK && SRC_ACTIVE_4K`, assert `fmin(0.80 * net.vbr_fill * smp.target_bps, net.demand_bps) <= 1.25 * net.cap_bps`.

- [ ] **Step 2: Run to verify RED** (comment out `CHECK(bwe.goodput_bps == 0.0);` only if checking before adding the field, or run after adding the field and before implementing `bwe.c` logic).

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && /tmp/tailrtc-rel/test_bwe
```
Expected: FAIL — `test_idle_goodput_cap_prevents_unacked_ramp` Part A exceeds `10.5 Mbps` and Part B fails `acked_bps == 0.0` / `target_bps == settled_bps`.

- [ ] **Step 3: Implement `goodput_estimator_update`, zero-ack `acked_bps` decay, and AIMD/recovery bounds.**
  - Add `goodput_ring`, `goodput_head`, `goodput_count`, `goodput_bucket_start_us`, `goodput_first_us`, `goodput_bps` to `tailrtc_bwe_t` (`tailrtc/src/tailrtc_bwe.h`).
  - Implement `goodput_estimator_update(bwe, now_us, acked_bytes)`:
    - If `acked_bytes > 0u`: initialize `goodput_first_us = now_us` if `0`; coalesce into latest bucket if `now_us - goodput_bucket_start_us < BWE_GOODPUT_BUCKET_US` (`250 ms`), else push a new bucket.
    - Always: if `goodput_first_us == 0 || now_us <= goodput_first_us`, set `goodput_bps = 0.0` and return. Sum `bytes` in `(now_us - BWE_GOODPUT_WINDOW_US, now_us]`. If `sum_bytes == 0u`, set `goodput_bps = 0.0` and return. Compute `span_us = clamp(now_us - goodput_first_us, 40000LL, BWE_GOODPUT_WINDOW_US)` and `goodput_bps = ((double)sum_bytes * 8.0 * 1e6) / (double)span_us`.
  - Update `ack_estimator_update(bwe, now_us, acked_bytes)` (keeping `rate_window_estimate` itself unchanged so `sent_estimator_update` keeps working across >1 s gaps):
    - When `acked_bytes > 0u`: push to `ack_ring` and call `rate_window_estimate` for `acked_bps` and `fast_acked_bps` as before.
    - Else if `bwe->ack_count > 0u`: check newest slot `last = (ack_head + TAILRTC_BWE_ACK_WINDOW - 1u) % TAILRTC_BWE_ACK_WINDOW`; if `(now_us - bwe->ack_ring[last].time_us) > BWE_ACK_WINDOW_US`, set `bwe->acked_bps = 0.0; bwe->fast_acked_bps = 0.0;`.
    - Always call `goodput_estimator_update(bwe, now_us, acked_bytes);`.
  - In `aimd_update` (`bwe.c:577-629`):
    - If `dt_sec >= 0.02 && bwe->acked_bps <= 0.0`: `bwe->last_rate_update_us = now_us; return;`.
    - Set `cap_ref = (bwe->goodput_first_us > 0 && (now_us - bwe->goodput_first_us) >= 1000000LL && bwe->goodput_bps > 0.0) ? bwe->goodput_bps : bwe->acked_bps;`.
    - Compute `clean_cap = (3.85 - 2.10 * wan_t) * cap_ref + (1500000.0 - 500000.0 * wan_t)` and `low_rate_cap = fmin(3.85 * cap_ref + 1500000.0, 12000000.0)`; keep `post_cap = 2.25 * cap_ref + 1000000.0` and `1.50 * cap_ref + 500000.0`; preserve the non-shrinking clamp (`fmax(app_cap, delay_target_bps)`).
  - In `loss_controller_update`: cap `loss_target_bps` recovery by `3.85 * fmax(bwe->goodput_bps, bwe->acked_bps) + 1500000.0` (matches `clean_cap` and clears `vbr_fill = 0.45` `INV3_NO_LIVENESS`).

- [ ] **Step 4: Run `test_bwe` and `test_bwe_chaos` (200 seeds) to verify GREEN.**

```bash
cmake --build /tmp/tailrtc-rel --target test_bwe test_bwe_chaos && ctest --test-dir /tmp/tailrtc-rel -R "test_bwe" --output-on-failure
```
Expected: PASS (`test_bwe` + `test_bwe_chaos` 200/200 seeds).

- [ ] **Step 5: Commit.**

```bash
git add tailrtc/src/tailrtc_bwe.h tailrtc/src/bwe.c tailrtc/tests/test_bwe.c tailrtc/tests/test_bwe_chaos.c
git commit -m "tailrtc/bwe: decay acked_bps on zero-ack, add 3s goodput guard, and shallow-loss chaos regime"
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

- [ ] **Step 3: Rebuild the Linux host binary and run Linux tests.**

```bash
cmake --build linux/build --target tailremote && ctest --test-dir linux/build -E test_mdns --output-on-failure
```
Expected: `tailremote` builds cleanly with `-Wall -Wextra -Werror` and Linux unit tests pass (`test_mdns` excluded as pre-existing/flaky).

- [ ] **Step 4: Manual host-side E2E clamp sweep (Linux/Hyprland host -> Windows Chrome client).**
  - Restart user service (`systemctl --user restart tailremote-host`), then sweep `/tmp/opencode/bwe-max-bps` across `6000000`, `8000000`, `10000000`, and uncapped (`rm -f /tmp/opencode/bwe-max-bps`), dragging windows / switching workspaces / fast scrolling for 20 s per step.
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

- [ ] **Step 3: Verify `rg` shows zero remaining references to the temporary clamp while unrelated `util/tr_diag.h` and `/api/status` `rtc*` fields remain intact.**

```bash
rg -n 'tr_diag_bitrate_clamp|TAILREMOTE_BWE_MAX|"tr_diag\.h"|host/tr_diag\.h' linux/ || true
rg -n "rtcTargetBps|rtcAvailableBps" linux/src/host/tr_host_status.c linux/src/main.c
```

- [ ] **Step 4: Rebuild host and run Linux + `tailrtc` tests.**

```bash
cmake --build linux/build --target tailremote && ctest --test-dir linux/build -E test_mdns --output-on-failure
cmake -S tailrtc -B /tmp/tailrtc-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILRTC_CRYPTO_BACKEND=openssl && cmake --build /tmp/tailrtc-rel && ctest --test-dir /tmp/tailrtc-rel --output-on-failure && rm -rf /tmp/tailrtc-rel
```
Expected: `tailremote` builds clean, Linux unit tests pass, and 9/9 `tailrtc` tests pass.

- [ ] **Step 5: Commit.**

```bash
git rm linux/src/host/tr_diag.h
git add linux/src/host/tr_host_offer.c linux/src/host/tr_host_sessions.c
git commit -m "diag: remove temporary BWE max bitrate clamp after verification"
```

---

## Self-Review

- **Spec coverage:** Hysteresis + smooth recovery without initial jump (T1), two-tier loss reaction + 12M LAN initial RTT + shallow-FIFO test (T2), zero-ack `acked_bps` decay + 3 s goodput bound + shallow-loss chaos regime (T3), Release/ASan/host/Linux tests + manual E2E sweep (T4), diagnostic clamp removal while keeping `/api/status` counters (T5).
- **Review Focus coverage:** Snap-to-max oscillation (T1), 4–8% moderate loss on flat RTT (T2), sparse & 1.5% mild random drops (T2/T3), idle/zero-ack & 18 Mbps LAN initial overshoot (T2/T3), clean recovery / VBR `0.45` liveness (T1/T3).
- **Constraints check:** Zero `(Wait: ...)` or TBD items; zero changes outside `tailrtc/` for the BWE fix (`tailrtc_media.c` untouched); `tr_host_status.c` and `main.c` counters preserved; all build/test commands verified.
