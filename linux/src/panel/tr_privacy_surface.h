#pragma once

#include "host/tr_privacy_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque privacy cover for a physical output.
 *
 * Creates a fullscreen, pass-through zwlr-layer-shell surface on the physical
 * output named `monitor` and paints it. The surface is on the OVERLAY layer
 * (above the host panel) and anchors to every edge with a negative exclusive
 * zone, so it spans the entire output — including any reserved strip a bar
 * reserves — without reserving space itself. Keyboard interaction is NONE and
 * the input region is empty, so input passes through.
 *
 * The cover always paints a solid, fully opaque dark fill first. When a message
 * has been set with tr_privacy_surface_set_message() and the panel's Cairo
 * renderer loads, the resolved message is drawn centred on top of that fill.
 * On any render failure — Cairo unavailable, an empty or malformed message, a
 * draw error — the solid fill is what remains: the cover is never transparent.
 *
 * Returns 0 on success, non-zero on failure. Failure is non-fatal: the caller
 * logs and carries on. Calling it while a cover already exists is idempotent.
 * A host-only symbol: it needs libwayland + the compiled layer-shell protocol.
 *
 * Single-output testing seam: production covers every physical output through
 * tr_privacy_surface_draw_all(); this variant exists for manual/isolated checks
 * of one named output. */
int tr_privacy_surface_draw(const char *monitor);

/* Map one cover per NON-HEADLESS output (via tr_hypr_list_monitors), so every
 * physical display shows the message — a bystander at a secondary monitor must
 * not keep seeing the live desktop. The headless output (the streamed capture)
 * is never covered. All covers share one Wayland connection and one dispatch
 * loop. Returns 0 when a cover was mapped for at least one output; non-zero
 * when none could be. Idempotent while a cover is up. Host-only. */
int tr_privacy_surface_draw_all(void);

/* Set (or clear) the message drawn on the cover. `tmpl` is a raw template such
 * as "Remote session active\n{client} · since {since}"; placeholders are
 * resolved at paint time, so `{now}` stays live. `ctx` supplies the session
 * values; both arguments are copied, length-bounded, and may be NULL to clear.
 * Safe to call before draw(), repeatedly, and while a cover is up (it repaints).
 * Host-only, like the rest of this module. */
void tr_privacy_surface_set_message(const char *tmpl, const tr_privacy_text_ctx_t *ctx);

/* Destroy the cover(s) and close the Wayland connection. No-op when none
 * exists. */
void tr_privacy_surface_clear(void);

/* Destroy every mapped cover and close the shared connection. Equivalent to
 * tr_privacy_surface_clear() (which already clears them all); kept as a named
 * counterpart so the ops wiring reads symmetrically with draw_all. */
void tr_privacy_surface_clear_all(void);

#ifdef __cplusplus
}
#endif
