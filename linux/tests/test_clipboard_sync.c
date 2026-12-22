/* Contract tests for the host->client clipboard control frames and change
   detection used by the Linux host clipboard watcher.

   Wire format (shared with macOS BinaryControlFrame / web input-sender.js):
     0x12 clipboard-text: [0x12][flags][u32 LE len][text...]
       flags 0x00 = inline text follows; flags 0x01 = "fetch it yourself" (len 0). */

#include "host/tr_clipboard_sync.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static int test_encode_text_frame(void) {
    const char *text = "hello";
    uint8_t out[64];
    size_t n = tr_clipboard_sync_encode_text((const uint8_t *)text, strlen(text),
                                             out, sizeof(out));
    CHECK(n == 11);
    CHECK(out[0] == 0x12);
    CHECK(out[1] == 0x00);
    CHECK(out[2] == 0x05 && out[3] == 0x00 && out[4] == 0x00 && out[5] == 0x00);
    CHECK(memcmp(out + 6, "hello", 5) == 0);

    /* UTF-8 text, length is bytes not characters. */
    const char *utf8 = "hi \xE4\xB8\x96"; /* 3-byte char -> 6 bytes */
    n = tr_clipboard_sync_encode_text((const uint8_t *)utf8, strlen(utf8), out, sizeof(out));
    CHECK(n == 6 + 6);
    CHECK(out[2] == 6 && out[3] == 0);
    CHECK(memcmp(out + 6, utf8, 6) == 0);
    return 0;
}

static int test_encode_text_frame_bounds(void) {
    uint8_t small[8];
    /* "hello" needs 11 bytes; cap 8 must refuse. */
    CHECK(tr_clipboard_sync_encode_text((const uint8_t *)"hello", 5, small, sizeof(small)) == 0);
    /* empty text is valid: header only. */
    uint8_t out[8];
    size_t n = tr_clipboard_sync_encode_text((const uint8_t *)"", 0, out, sizeof(out));
    CHECK(n == 6);
    CHECK(out[0] == 0x12 && out[1] == 0x00);
    CHECK(out[2] == 0 && out[3] == 0 && out[4] == 0 && out[5] == 0);
    /* NULL text with len 0 also yields the empty header. */
    CHECK(tr_clipboard_sync_encode_text(NULL, 0, out, sizeof(out)) == 6);
    return 0;
}

static int test_encode_fetch_frame(void) {
    uint8_t out[8];
    size_t n = tr_clipboard_sync_encode_fetch(out, sizeof(out));
    CHECK(n == 6);
    uint8_t want[6] = { 0x12, 0x01, 0x00, 0x00, 0x00, 0x00 };
    CHECK(memcmp(out, want, 6) == 0);
    /* Too small a buffer refuses. */
    CHECK(tr_clipboard_sync_encode_fetch(out, 5) == 0);
    return 0;
}

static int test_change_detection(void) {
    tr_clipboard_sync_t st;
    tr_clipboard_sync_init(&st);

    /* First value is always new. */
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"a", 1) == true);
    /* Same value again is not. */
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"a", 1) == false);
    /* Different length, same prefix -> new. */
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"ab", 2) == true);
    /* Back to a previous value is still a change from the current one. */
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"a", 1) == true);
    /* Embedded NUL is compared by length, not as a C string. */
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"x\0y", 3) == true);
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"x\0y", 3) == false);
    CHECK(tr_clipboard_sync_is_new(&st, (const uint8_t *)"x\0z", 3) == true);

    tr_clipboard_sync_free(&st);
    return 0;
}

int main(void) {
    if (test_encode_text_frame()) return 1;
    if (test_encode_text_frame_bounds()) return 1;
    if (test_encode_fetch_frame()) return 1;
    if (test_change_detection()) return 1;
    printf("test_clipboard_sync: all passed\n");
    return 0;
}
