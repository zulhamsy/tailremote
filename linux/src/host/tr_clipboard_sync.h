#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host -> client clipboard control frames (binary "input"/control datachannel),
   matching macOS BinaryControlFrame.encodeClipboardText / encodeClipboardTextFetch
   and the web viewer's BIN_CLIPBOARD_TEXT (0x12) decoder.

   Layout: [0x12][flags][u32 LE text length][text bytes...]
     flags 0x00 -> inline text follows (length = byte count)
     flags 0x01 -> "clipboard changed, fetch it" (length always 0) */

/* Encode an inline clipboard-text frame. Returns the number of bytes written,
   or 0 when the payload does not fit `cap` (or the text is too large). */
size_t tr_clipboard_sync_encode_text(const uint8_t *text, size_t len, uint8_t *out, size_t cap);

/* Encode the "fetch it yourself" frame (exactly 6 bytes). Returns 6, or 0 when
   `cap` is smaller than the frame. */
size_t tr_clipboard_sync_encode_fetch(uint8_t *out, size_t cap);

/* Remembers the last clipboard value so the watcher only emits a frame when the
   host clipboard actually changes. Comparison is by byte length and content. */
typedef struct {
    uint8_t *last;
    size_t   last_len;
    bool     have;
} tr_clipboard_sync_t;

void tr_clipboard_sync_init(tr_clipboard_sync_t *st);
void tr_clipboard_sync_free(tr_clipboard_sync_t *st);

/* True when `text` differs from the previously noted value, and records it as the
   new value. The first value after init is always new. */
bool tr_clipboard_sync_is_new(tr_clipboard_sync_t *st, const uint8_t *text, size_t len);

#ifdef __cplusplus
}
#endif
