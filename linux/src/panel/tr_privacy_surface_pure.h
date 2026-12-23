#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "tr_hypr.h"

/* Maximum number of cover slots — and thus physical outputs covered at once.
 * Shared between the surface implementation and its callers/tests so their
 * buffers stay consistently sized. */
#define TR_PRIVACY_SURFACE_MAX_OUTPUTS 16

/* Pure helpers for the privacy surface, split into their own header so they can
 * be unit-tested without a compositor, libwayland or Cairo. The surface
 * implementation (tr_privacy_surface.c) includes this; it pulls in only
 * tr_hypr.h (plain structs, no runtime dependency). All functions here are
 * stateless and side-effect free. */

/* Index of the first buffer that is free to reuse (not in use by the
 * compositor), or -1 when every buffer is still busy. `busy` may be NULL or
 * `count` <= 0, in which case there is nothing free. */
static inline int tr_privacy_pick_free_buffer(const bool *busy, int count) {
    if (!busy || count <= 0) return -1;
    for (int i = 0; i < count; ++i) {
        if (!busy[i]) return i;
    }
    return -1;
}

/* Effective output scale, floored at 1. A compositor may report 0 before it has
 * sent wl_output.scale; a scale below 1 is not meaningful. */
static inline int tr_privacy_clamp_scale(int factor) {
    return factor < 1 ? 1 : factor;
}

/* Which outputs to cover, given a monitor list: every entry of `mons[0..n)`
 * that is NOT headless, in list order, at most `cap` names. Fills `out[0..ret)`
 * with pointers INTO `mons` (not copies), so `out` must not outlive the caller's
 * array. Returns the number of names written (0 when nothing qualifies).
 * `mons`/`out` NULL, or `n`/`cap` <= 0, yields 0 and touches nothing. The
 * headless output carries the streamed capture and must never be covered. */
static inline int tr_privacy_select_cover_outputs(const tr_hypr_mon_t *mons, int n,
                                                  const char **out, int cap) {
    if (!mons || !out || n <= 0 || cap <= 0) return 0;
    int c = 0;
    for (int i = 0; i < n && c < cap; ++i) {
        if (mons[i].headless) continue;
        out[c++] = mons[i].name;
    }
    return c;
}

/* Physical buffer dimensions and byte stride for a logical size rendered at
 * `scale`. Widths/heights <= 0 yield 0. The stride is 4 bytes (ARGB8888). */
static inline void tr_privacy_physical_size(int w_logical, int h_logical, int scale,
                                            int *out_w, int *out_h, int *out_stride) {
    int s = tr_privacy_clamp_scale(scale);
    int pw = w_logical > 0 ? w_logical * s : 0;
    int ph = h_logical > 0 ? h_logical * s : 0;
    if (out_w) *out_w = pw;
    if (out_h) *out_h = ph;
    if (out_stride) *out_stride = pw * 4;
}

/* Whether the dispatch loop should repaint on this wakeup. A tick is due on the
 * poll timeout (no events pending), on an explicit wake byte, or once
 * `interval_ms` has elapsed since the last render. The last case keeps the live
 * {now} clock ticking when a display fd stays continuously readable: then poll
 * never times out, so the timeout branch alone would starve the redraw forever.
 * `since_render_ms` is the monotonic elapsed time since the previous render. */
static inline bool tr_privacy_tick_due(bool poll_timeout, bool wake,
                                       uint64_t since_render_ms, uint64_t interval_ms) {
    if (wake || poll_timeout) return true;
    return since_render_ms >= interval_ms;
}

/* Whether to stop retrying a compositor-dismissed cover and tear its slot down
 * instead of re-mapping it again. `attempts` counts consecutive failed remaps;
 * a non-positive `max_attempts` means "never give up" (retry on every tick). */
static inline bool tr_privacy_remap_give_up(int attempts, int max_attempts) {
    return max_attempts > 0 && attempts >= max_attempts;
}
