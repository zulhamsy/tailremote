#pragma once

#include <stdbool.h>
#include <stddef.h>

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
