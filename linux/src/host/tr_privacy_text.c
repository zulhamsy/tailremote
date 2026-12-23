/* linux/src/host/tr_privacy_text.c
   Pure privacy-message template resolver. stdio/string only: no Wayland,
   Cairo, or host calls, so it links into its own unit test. */
#include "host/tr_privacy_text.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* Append a bounded, NUL-terminating copy. Returns the number of bytes now used
   (excluding the terminator), never exceeding cap - 1. Safe with cap == 0. */
static size_t append(char *out, size_t cap, size_t used, const char *src) {
    if (used >= cap) return used; /* no room even for the terminator */
    while (*src && used < cap - 1) {
        out[used++] = *src++;
    }
    out[used] = '\0';
    return used;
}

static bool tok_is(const char *tok, size_t len, const char *name) {
    return strlen(name) == len && memcmp(tok, name, len) == 0;
}

bool tr_privacy_text_resolve(const char *tmpl, const tr_privacy_text_ctx_t *ctx,
                             const char *now, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!tmpl) return false;

    size_t used = 0;
    for (size_t i = 0; tmpl[i];) {
        if (tmpl[i] != '{') {
            if (used < cap - 1) {
                out[used++] = tmpl[i];
                out[used] = '\0';
            }
            i++;
            continue;
        }

        /* A '{': look for the closing '}' on the same scan. */
        const char *close = strchr(tmpl + i, '}');
        if (!close) {
            /* Unterminated brace: emit it literally and continue. */
            if (used < cap - 1) {
                out[used++] = tmpl[i];
                out[used] = '\0';
            }
            i++;
            continue;
        }

        const char *tok = tmpl + i + 1;
        size_t len = (size_t)(close - tok);
        const char *val = "";
        char num[16];

        if (tok_is(tok, len, "hostname")) {
            val = ctx ? ctx->hostname : "";
        } else if (tok_is(tok, len, "client")) {
            val = ctx ? ctx->client : "";
        } else if (tok_is(tok, len, "origin")) {
            val = ctx ? ctx->origin : "";
        } else if (tok_is(tok, len, "since")) {
            val = ctx ? ctx->since : "";
        } else if (tok_is(tok, len, "count")) {
            snprintf(num, sizeof num, "%d", ctx ? ctx->count : 0);
            val = num;
        } else if (tok_is(tok, len, "now")) {
            val = now ? now : "";
        }
        /* Unknown token (or {}): val stays "" -> collapses to nothing. */
        used = append(out, cap, used, val);
        i = (size_t)(close - tmpl) + 1;
    }

    return used > 0;
}

/* Bounded, NUL-terminating copy into a fixed field, mirroring the resolver's
   append(): truncates rather than overflows, always terminates. */
static void fill_field(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (src[i] && i + 1 < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

void tr_privacy_ctx_fill(const char *hostname, const char *client,
                         const char *origin, uint64_t start_ms, int count,
                         tr_privacy_text_ctx_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);

    if (count <= 0) return; /* no session: leave the context entirely empty */
    out->count = count;

    fill_field(out->hostname, sizeof out->hostname, hostname);
    fill_field(out->client, sizeof out->client, client);
    fill_field(out->origin, sizeof out->origin, origin);

    if (start_ms != 0) {
        time_t secs = (time_t)(start_ms / 1000ULL);
        struct tm tmv;
        memset(&tmv, 0, sizeof tmv);
        if (localtime_r(&secs, &tmv)) {
            snprintf(out->since, sizeof out->since, "%02d:%02d", tmv.tm_hour,
                     tmv.tm_min);
        }
    }
}

int tr_privacy_text_split_lines(
    const char *text,
    char out[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP]) {
    if (!text) return 0;

    int n = 0;
    size_t li = 0; /* bytes used in the current output line (excl. terminator) */
    out[0][0] = '\0';

    for (size_t i = 0;; ++i) {
        char c = text[i];
        if (c == '\n' || c == '\0') {
            out[n][li] = '\0';
            n++;
            if (c == '\0' || n >= TR_PRIVACY_TEXT_MAX_LINES) break;
            li = 0;
            out[n][0] = '\0';
            continue;
        }
        if (li + 1 < TR_PRIVACY_TEXT_LINE_CAP) out[n][li++] = c;
    }
    return n;
}
