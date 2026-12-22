#include "tr_clipboard_sync.h"

#include <stdlib.h>
#include <string.h>

/* Guard against pathological clipboard payloads; larger values are never sent
   inline (the watcher falls back to a fetch frame). */
#define TR_CLIPBOARD_MAX_INLINE (1u << 20)

static void put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

size_t tr_clipboard_sync_encode_text(const uint8_t *text, size_t len, uint8_t *out, size_t cap) {
    if (!out) return 0;
    if (len > 0 && !text) return 0;
    if (len > TR_CLIPBOARD_MAX_INLINE) return 0;
    if (cap < 6u + len) return 0;
    out[0] = 0x12u;
    out[1] = 0x00u;
    put_u32le(out + 2, (uint32_t)len);
    if (len > 0) memcpy(out + 6, text, len);
    return 6u + len;
}

size_t tr_clipboard_sync_encode_fetch(uint8_t *out, size_t cap) {
    if (!out || cap < 6u) return 0;
    static const uint8_t frame[6] = { 0x12u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u };
    memcpy(out, frame, sizeof(frame));
    return 6u;
}

void tr_clipboard_sync_init(tr_clipboard_sync_t *st) {
    if (!st) return;
    st->last = NULL;
    st->last_len = 0;
    st->have = false;
}

void tr_clipboard_sync_free(tr_clipboard_sync_t *st) {
    if (!st) return;
    free(st->last);
    st->last = NULL;
    st->last_len = 0;
    st->have = false;
}

bool tr_clipboard_sync_is_new(tr_clipboard_sync_t *st, const uint8_t *text, size_t len) {
    if (!st) return false;
    if (st->have && st->last_len == len && (len == 0 || memcmp(st->last, text, len) == 0)) {
        return false;
    }
    uint8_t *copy = NULL;
    if (len > 0) {
        copy = (uint8_t *)malloc(len);
        if (!copy) return false; /* on OOM, report "not new" and keep old state */
        memcpy(copy, text, len);
    }
    free(st->last);
    st->last = copy;
    st->last_len = len;
    st->have = true;
    return true;
}
