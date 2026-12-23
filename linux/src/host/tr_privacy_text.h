#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Session context for the privacy message. All values are used verbatim by the
   resolver (escaped later, at render time); they are already length-bounded by
   these fixed arrays. */
typedef struct {
    char hostname[128];
    char client[128];
    char origin[64];
    char since[32];
    int  count;
} tr_privacy_text_ctx_t;

/* Substitute {hostname} {client} {origin} {since} {count} {now} in tmpl.
   Unknown tokens -> empty. Values are used verbatim (already safe), but are
   length-bounded. A single left-to-right scan, so a substituted value is never
   re-scanned (no recursion): braces or token-looking text inside a value are
   emitted as-is. `now` may be NULL/empty, in which case {now} is empty.
   `ctx` may be NULL, in which case every value placeholder is empty.
   Output is always NUL-terminated and bounded by `cap` (truncated if needed).
   Returns true if anything was written. */
bool tr_privacy_text_resolve(const char *tmpl, const tr_privacy_text_ctx_t *ctx,
                             const char *now, char *out, size_t cap);

/* Fill `out` with the privacy-message context for one active session set.
   `hostname`, `client`, `origin` may be NULL (treated as empty) and are copied,
   length-bounded, and NUL-terminated into their fixed fields. `start_ms` is the
   session start as epoch milliseconds; 0 (or an unrepresentable time) leaves
   `since` empty, otherwise it is formatted as local "HH:MM". `count` is the
   number of live sessions: when it is <= 0 the context is left entirely empty
   (no session), otherwise all fields are filled. Safe with `out == NULL`. */
void tr_privacy_ctx_fill(const char *hostname, const char *client,
                         const char *origin, uint64_t start_ms, int count,
                         tr_privacy_text_ctx_t *out);

/* A line of the resolved message, and the render cap. */
enum {
    TR_PRIVACY_TEXT_MAX_LINES = 8,
    TR_PRIVACY_TEXT_LINE_CAP  = 256,
};

/* Split `text` on '\n' into display lines, copying each (bounded by
   TR_PRIVACY_TEXT_LINE_CAP, always NUL-terminated) into out[i]. At most
   TR_PRIVACY_TEXT_MAX_LINES lines are produced; any further lines are
   dropped. Empty lines — leading, interior, and trailing — are preserved.
   Returns the number of lines written (0 when `text` is NULL). */
int tr_privacy_text_split_lines(
    const char *text,
    char out[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP]);

#ifdef __cplusplus
}
#endif
