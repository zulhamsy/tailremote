# Adopt Upstream Tier 1 Features — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Port the Tier 1 high-value upstream features from `LewisOrton/tailremote` (`v2.6.1`) onto the Zulhamsy fork (`main` at `b432482`) without disturbing the fork's privacy/guard/lock-aware/BWE changes.

**Architecture:** Cherry-pick and manually adapt upstream commits per subsystem, keeping the fork's existing unique modules intact. Each task is independently buildable and testable, ending in a commit.

**Tech Stack:** C11 (CMake/Ninja), TailRTC/TailHTTP, Wayland/PipeWire/VA-API/NVENC, vanilla JS web viewer, Node 26 test runner.

**Spec:** Prior analysis in conversation; upstream reference clone at `/home/zulhamsy/Projects/tailremote-lewis` (branch `main`, `322f71e`, v2.6.1). Worktree at `/home/zulhamsy/Projects/tailremote-worktrees/adopt-tier1`, branch `feat/adopt-upstream-tier1`.

## Global Constraints

- Start from `b432482` (fork main). Do not merge upstream wholesale.
- Keep fork-only features working: privacy per-monitor, tailremote-guard, lock-aware sessions, loss-aware BWE (`tailrtc/src/bwe.c` custom), clipboard sync.
- No new external dependencies beyond what the fork already uses.
- Build: `cmake --build linux/build -j$(nproc)`; C tests: `ctest --test-dir linux/build --output-on-failure`; JS tests: `node --test tests/*.test.mjs`.
- Baseline: 28/29 C tests pass (test_mdns flaky due to live multicast; fixed by `056cfe4`), 45/45 JS tests pass.

## Review Focus

- `test_mdns` live multicast must not pick up unrelated LAN responders; verify repeated runs pass.
- OpenSSL SRTP tags must stay byte-identical to RFC 3711 for both RTP and RTCP after HMAC refactor.
- Clipboard/file download must not regress fork's privacy per-monitor session handling or existing `tr_clipboard_sync`.
- GPU offload must keep software fallback and DMA-BUF fallback paths working.
- Web IME/soft-keyboard changes must preserve fork's existing Space + latched modifier test.

---

### Task 1: Stabilize test_mdns baseline (upstream `056cfe4`)

**Files:**
- Modify: `linux/tests/test_mdns.c`

**Interfaces:** none (test-only).

- [ ] **Step 1: Cherry-pick `056cfe4`** from `/home/zulhamsy/Projects/tailremote-lewis`.
- [ ] **Step 2: Build + run `test_mdns` 5x** and verify pass each time.
- [ ] **Step 3: Commit** as `test(linux): match test_mdns replies by unique instance identity`.

### Task 2: SRTP HMAC via reusable EVP_MD_CTX (upstream `2e7405c`)

**Files:**
- Modify: `tailrtc/src/srtp_wrap.c`
- Test: `tailrtc/tests/test_dtls_srtp.c`

**Interfaces:** internal SRTP wrap only; no public API change.

- [ ] **Step 1: Cherry-pick `2e7405c`**.
- [ ] **Step 2: Build + ctest** (all passing except known-unrelated if any).
- [ ] **Step 3: Commit**.

### Task 3: Web IME key normalization + flush (upstream `f1f1583`, web subset)

**Files:**
- Modify: `web/input-soft-keyboard.js`, `web/input.js`
- Test: `tests/input-sender.test.mjs`

**Interfaces:** `installInput`/`installSoftKeyboard` unchanged externally; adds IME key mapping + committed-text flush before Enter/blur.

- [ ] **Step 1: Port web-only hunks** of `f1f1583` (skip macOS/e2e files).
- [ ] **Step 2: Add/port the 18-line test from upstream `tests/input-sender.test.mjs`**.
- [ ] **Step 3: `node --test tests/*.test.mjs`** → all pass (49+ tests).
- [ ] **Step 4: Commit**.

### Task 4: Clipboard broadcast, file downloads, Unicode keyboard input (upstream `c3a2376`)

**Files:**
- Modify: `linux/CMakeLists.txt`, `linux/src/host/tr_host_http.c`, `tr_host_internal.h`, `tr_host_media.c`, `linux/src/input/tr_input_xkb.[ch]`, `linux/src/tr_input_keyboard.c`, `tr_input_wayland.[ch]`
- Create: `linux/src/transfer/tr_transfer_export.c`, transfer header additions
- Test: `linux/tests/test_host_media_wire.c`, `test_peers_auth.c`, `test_input_xkb.c`, `test_transfer_export.c`

**Interfaces:** transfer export API from `tr_transfer_internal.h`; clipboard datachannel frames documented by `c3a2376`.

- [ ] **Step 1: Cherry-pick `c3a2376`**, resolve conflict in `tr_host_internal.h` (keep fork's privacy/lock/clipboard fields + add upstream transfer/clipboard fields).
- [ ] **Step 2: Build + ctest + node tests**.
- [ ] **Step 3: Commit**.
- [ ] **Step 4 (follow-up): Portal clipboard sync (`0d6608f`, `51a6d02`, `313d895`)** as separate task if feasible after core build passes.

### Task 5: Linux GPU offload — VA-API SHM upload + NVENC scaling (upstream `774c95f`)

**Files:**
- Modify: `linux/CMakeLists.txt`, `linux/src/encoder/tr_encoder_nvenc.c`, `tr_encoder_nvenc_internal.h`, `tr_encoder_nvenc_probe.c`, `tr_encoder_vaapi.c`, `tr_vaapi_internal.h`, `tr_vaapi_upload.c`
- Create: `linux/src/encoder/tr_nvenc_scale.c`, `tr_nvenc_abi.h`

**Interfaces:** existing `tr_encoder` backend ops unchanged.

- [ ] **Step 1: Cherry-pick `774c95f`**, resolve conflicts in `tr_encoder_nvenc.c` and `tr_vaapi_upload.c` preserving fork state (no upstream HDR10 dependency expected).
- [ ] **Step 2: Build + ctest**; verify encoder contract tests.
- [ ] **Step 3: Commit**.

### Task 6: TailRTC/media reliability & security fixes

**Files (upstream refs):** `8502567`, `2196ed8`, `524a712`, `fc97f0c`, `a2b5497`, `d445749`, `1118214`, `cfccbb6`.
- [ ] **Step 1: Port commit-by-commit smallest first** (`524a712`, `2196ed8`, `8502567`), adapting test harness references if absent.
- [ ] **Step 2: Port media/VA-API fixes** only if they apply without conflicting with fork BWE (`d445749` touches `bwe.c` — adapt to fork `bwe.c` or skip BWE hunk).
- [ ] **Step 3: Build + ctest**, commit per logical fix.

### Task 7: Web mobile UX fixes + top bar drag

**Files (upstream refs):** `382fb7c`, `4f07f9c`, `f1f1583` (done), `bce1424`, `033b56a`, `c2f3b26`, `43fe250`, `78de7a6`, `c76be4c`, `e6baf38`, `7c358ba`.
- [ ] **Step 1: Port web production code per commit** (skip upstream e2e test infra; add node tests where fork has harness).
- [ ] **Step 2: `node --test tests/*.test.mjs`**.
- [ ] **Step 3: Commit per feature**.

### Task 8: Final verification

- [ ] Full clean build (`cmake -S linux -B linux/build -G Ninja ...` + build).
- [ ] `ctest --test-dir linux/build --output-on-failure` → all pass.
- [ ] `node --test tests/*.test.mjs` → all pass.
- [ ] Review diff for accidental removal of fork features.
- [ ] Summarize adopted commits and remaining Tier 1 gaps.

## Status (2027-01-01)

Done:
- [x] Task 1 — stabilize test_mdns baseline (`056cfe4`)
- [x] Task 2 — SRTP HMAC EVP_MD_CTX (`2e7405c`)
- [x] Task 3 — web IME key normalization + flush (`f1f1583`, web subset)
- [x] Task 4 (core) — clipboard broadcast, file downloads, Unicode input (`c3a2376`) + reconciled fork clipboard watcher removed in favour of upstream transfer monitor
- [x] Task 5 — Linux GPU offload VA-API SHM upload + NVENC scaling (`774c95f`, HDR10 bits skipped because fork baseline lacks HDR10)
- [x] Task 6 (partial) — SCTP ABORT validation (`524a712`), NACK early keyframe (`2196ed8`), queue-expiry frame boundary fix (`8502567`)
- [x] Task 7 (partial) — draggable top control bar + guarded storage (`e6baf38`, `7c358ba`, `78de7a6` storage helpers)

Remaining:
- [ ] Task 4 follow-up — portal clipboard sync (`0d6608f`, `51a6d02`, `313d895`)
- [ ] Task 6 remaining — media/VA-API fixes (`fc97f0c`, `a2b5497`, `d445749`, `1118214`, `cfccbb6`)
- [ ] Task 7 remaining — touch long-press (`382fb7c`), soft keyboard/IME (`4f07f9c`, `bce1424`, `033b56a`), tap-to-resume (`c2f3b26`), refresh re-probe (`43fe250`), pinch/audio unlock (`c76be4c`)

## Status update (portal clipboard + web mobile UX)

Done:
- [x] Portal clipboard: `313d895` (Wayland shared-data-control poll guard), `0d6608f` (portal Clipboard sync for RemoteDesktop sessions, adapted to fork's older portal flow), `51a6d02` (empty clipboard ownership + repeated external selections) — production code; portal contract/e2e tests not ported (fork lacks upstream `test_portal_pipewire` CLI harness)
- [x] Touch long-press split (`382fb7c`)
- [x] JIS/shift empty-code resolver (`033b56a`, adapted to keep fork Space+latched-modifier fix)
- [x] Tap-to-resume prompt + video playback controller (`c2f3b26`)
- [x] Pinch during audio unlock + resume muted video (`c76be4c`)

Deferred (depend on upstream refactors not in Tier 1):
- [ ] `bce1424` JIS IME release (needs upstream Android fallback/soft-keyboard refactor)
- [ ] `4f07f9c` soft keyboard spacers / IME commit (needs upstream soft keyboard state refactor)
- [ ] `43fe250` refresh-rate re-probe (needs upstream `streamQueue`/`enqueueStreamUpdate` refactor)
