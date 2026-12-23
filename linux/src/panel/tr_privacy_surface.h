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
 * A host-only symbol: it needs libwayland + the compiled layer-shell protocol. */
int tr_privacy_surface_draw(const char *monitor);

/* Set (or clear) the message drawn on the cover. `tmpl` is a raw template such
 * as "Remote session active\n{client} · since {since}"; placeholders are
 * resolved at paint time, so `{now}` stays live. `ctx` supplies the session
 * values; both arguments are copied, length-bounded, and may be NULL to clear.
 * Safe to call before draw(), repeatedly, and while a cover is up (it repaints).
 * Host-only, like the rest of this module. */
void tr_privacy_surface_set_message(const char *tmpl, const tr_privacy_text_ctx_t *ctx);

/* Destroy the cover and close its Wayland connection. No-op when none exists. */
void tr_privacy_surface_clear(void);

#ifdef __cplusplus
}
#endif
