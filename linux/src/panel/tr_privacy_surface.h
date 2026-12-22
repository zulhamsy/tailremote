#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque privacy cover for a physical output.
 *
 * Creates a fullscreen, pass-through zwlr-layer-shell surface on the physical
 * output named `monitor` and paints it a solid dark fill. The surface is on the
 * TOP layer (above the host panel) and anchors to every edge with a negative
 * exclusive zone, so it spans the entire output — including any reserved
 * strip a bar reserves — without reserving space itself. Keyboard interaction
 * is NONE and the input region is empty, so input passes through.
 *
 * There is deliberately no text: rendering the "remote session active" banner
 * would pull in a font/shaping stack, which the privacy goal does not need — a
 * solid opaque cover already withholds the physical display's contents.
 *
 * Returns 0 on success, non-zero on failure. Failure is non-fatal: the caller
 * logs and carries on. Calling it while a cover already exists is idempotent.
 * A host-only symbol: it needs libwayland + the compiled layer-shell protocol. */
int tr_privacy_surface_draw(const char *monitor);

/* Destroy the cover and close its Wayland connection. No-op when none exists. */
void tr_privacy_surface_clear(void);

#ifdef __cplusplus
}
#endif
