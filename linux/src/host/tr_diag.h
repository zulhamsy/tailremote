#pragma once
/* TEMPORARY diagnostic: clamp a session's BWE/encoder max bitrate for the
   capacity sweep. TAILREMOTE_BWE_MAX_BPS (bps) wins; else the integer in the
   file named by TAILREMOTE_BWE_MAX_FILE. Returns 0 for "no clamp". Read on
   every call so the file can change between sessions without a restart.
   Delete this header, and its uses in tr_host_offer.c / tr_host_sessions.c,
   once the sweep is done. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static inline uint32_t tr_diag_bitrate_clamp(void) {
    const char *s = getenv("TAILREMOTE_BWE_MAX_BPS");
    if (s && s[0]) {
        long v = strtol(s, NULL, 10);
        if (v > 0) return (uint32_t)v;
    }
    const char *path = getenv("TAILREMOTE_BWE_MAX_FILE");
    if (path && path[0]) {
        FILE *f = fopen(path, "r");
        if (f) {
            long v = 0;
            int got = fscanf(f, "%ld", &v);
            fclose(f);
            if (got == 1 && v > 0) return (uint32_t)v;
        }
    }
    return 0;
}
