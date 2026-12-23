/* linux/tests/test_privacy_text.c */
#include "host/tr_privacy_text.h"
#include "panel/tr_privacy_surface_pure.h"
#include "tr_hypr.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static tr_privacy_text_ctx_t sample_ctx(void) {
    tr_privacy_text_ctx_t c;
    memset(&c, 0, sizeof c);
    snprintf(c.hostname, sizeof c.hostname, "%s", "workstation");
    snprintf(c.client, sizeof c.client, "%s", "alice-phone");
    snprintf(c.origin, sizeof c.origin, "%s", "100.64.0.5");
    snprintf(c.since, sizeof c.since, "%s", "09:41");
    c.count = 2;
    return c;
}

static void test_full_substitution(void) {
    tr_privacy_text_ctx_t c = sample_ctx();
    char out[256];
    assert(tr_privacy_text_resolve(
        "{hostname} {client} {origin} {since} {count} {now}", &c, "12:00",
        out, sizeof out));
    assert(strcmp(out, "workstation alice-phone 100.64.0.5 09:41 2 12:00") == 0);

    /* A multiline template (the default shape) resolves line by line. */
    assert(tr_privacy_text_resolve("Remote session active\n{client} - since {since}",
                                   &c, "12:00", out, sizeof out));
    assert(strcmp(out, "Remote session active\nalice-phone - since 09:41") == 0);
}

static void test_unknown_token_empty(void) {
    tr_privacy_text_ctx_t c = sample_ctx();
    char out[64];

    assert(tr_privacy_text_resolve("a{x}b", &c, "n", out, sizeof out));
    assert(strcmp(out, "ab") == 0);

    /* An empty name collapse too. */
    assert(tr_privacy_text_resolve("a{}b", &c, "n", out, sizeof out));
    assert(strcmp(out, "ab") == 0);

    /* An unterminated brace is literal, not a token. */
    assert(tr_privacy_text_resolve("a{hostname", &c, "n", out, sizeof out));
    assert(strcmp(out, "a{hostname") == 0);
}

static void test_now_null_or_empty(void) {
    tr_privacy_text_ctx_t c = sample_ctx();
    char out[64];

    assert(tr_privacy_text_resolve("[{now}]", &c, NULL, out, sizeof out));
    assert(strcmp(out, "[]") == 0);

    assert(tr_privacy_text_resolve("[{now}]", &c, "", out, sizeof out));
    assert(strcmp(out, "[]") == 0);

    assert(tr_privacy_text_resolve("[{now}]", &c, "23:59", out, sizeof out));
    assert(strcmp(out, "[23:59]") == 0);
}

static void test_values_verbatim_no_reexpansion(void) {
    tr_privacy_text_ctx_t c;
    memset(&c, 0, sizeof c);
    /* A hostile/odd client: braces, a quote, and a token-looking substring that
       must NOT be expanded. */
    snprintf(c.client, sizeof c.client, "%s", "e{now}\"vil");
    c.count = 0;

    char out[128];
    assert(tr_privacy_text_resolve("<{client}>", &c, "12:00", out, sizeof out));
    assert(strcmp(out, "<e{now}\"vil>") == 0);

    /* {now} itself still expands when it is in the template, not the value. */
    assert(tr_privacy_text_resolve("{client}@{now}", &c, "12:00", out, sizeof out));
    assert(strcmp(out, "e{now}\"vil@12:00") == 0);
}

static void test_truncation_bounded_nul_terminated(void) {
    tr_privacy_text_ctx_t c = sample_ctx();
    char out[8];
    memset(out, 'X', sizeof out);

    assert(tr_privacy_text_resolve("{hostname}-{client}-tail", &c, "now", out,
                                   sizeof out));
    assert(out[sizeof out - 1] == '\0');   /* NUL-terminated */
    assert(strlen(out) == sizeof out - 1); /* exactly capped, no overflow */
    assert(strcmp(out, "worksta") == 0);

    /* cap 1 leaves only the terminator. */
    char one[1] = { 'Z' };
    (void)tr_privacy_text_resolve("abc", &c, "now", one, sizeof one);
    assert(one[0] == '\0');
}

static void test_null_and_empty(void) {
    tr_privacy_text_ctx_t c = sample_ctx();
    char out[32];

    assert(tr_privacy_text_resolve(NULL, &c, "now", out, sizeof out) == false);

    /* An empty template writes nothing. */
    assert(tr_privacy_text_resolve("", &c, "now", out, sizeof out) == false);

    /* A template that is only an unknown token writes nothing. */
    assert(tr_privacy_text_resolve("{nope}", &c, "now", out, sizeof out) == false);
}

static void test_null_ctx_values_empty(void) {
    char out[32];
    /* ctx == NULL: every value placeholder is empty, literals still emit. */
    assert(tr_privacy_text_resolve("a{client}b{now}", NULL, "12:00", out, sizeof out));
    assert(strcmp(out, "ab12:00") == 0);
}

static void test_split_lines_basic(void) {
    char lines[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP];
    int n = tr_privacy_text_split_lines("a\nb\nc", lines);
    assert(n == 3);
    assert(strcmp(lines[0], "a") == 0);
    assert(strcmp(lines[1], "b") == 0);
    assert(strcmp(lines[2], "c") == 0);

    /* A single line has no separators. */
    n = tr_privacy_text_split_lines("solo", lines);
    assert(n == 1);
    assert(strcmp(lines[0], "solo") == 0);

    /* NULL is empty. */
    assert(tr_privacy_text_split_lines(NULL, lines) == 0);
}

static void test_split_lines_empty_preserved(void) {
    char lines[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP];
    /* Interior empty line is kept. */
    int n = tr_privacy_text_split_lines("a\n\nb", lines);
    assert(n == 3);
    assert(strcmp(lines[0], "a") == 0);
    assert(strcmp(lines[1], "") == 0);
    assert(strcmp(lines[2], "b") == 0);

    /* Leading and trailing empty lines are kept too. */
    n = tr_privacy_text_split_lines("\nx\n", lines);
    assert(n == 3);
    assert(strcmp(lines[0], "") == 0);
    assert(strcmp(lines[1], "x") == 0);
    assert(strcmp(lines[2], "") == 0);
}

static void test_split_lines_capped_at_eight(void) {
    char lines[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP];
    /* Ten lines: only the first eight survive. */
    int n = tr_privacy_text_split_lines("0\n1\n2\n3\n4\n5\n6\n7\n8\n9", lines);
    assert(n == TR_PRIVACY_TEXT_MAX_LINES);
    assert(n == 8);
    assert(strcmp(lines[0], "0") == 0);
    assert(strcmp(lines[7], "7") == 0);

    /* Exactly eight lines is not truncated. */
    n = tr_privacy_text_split_lines("0\n1\n2\n3\n4\n5\n6\n7", lines);
    assert(n == 8);
    assert(strcmp(lines[7], "7") == 0);
}

static void test_split_lines_bounded_copy(void) {
    char lines[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP];
    /* A line longer than the cap is truncated and NUL-terminated. */
    char big[TR_PRIVACY_TEXT_LINE_CAP + 40];
    memset(big, 'x', sizeof big);
    big[sizeof big - 1] = '\0';
    int n = tr_privacy_text_split_lines(big, lines);
    assert(n == 1);
    assert(strlen(lines[0]) == TR_PRIVACY_TEXT_LINE_CAP - 1);
    assert(lines[0][TR_PRIVACY_TEXT_LINE_CAP - 1] == '\0');
}

static void test_pick_free_buffer(void) {
    bool all_free[3] = { false, false, false };
    assert(tr_privacy_pick_free_buffer(all_free, 3) == 0);

    bool first_busy[3] = { true, false, false };
    assert(tr_privacy_pick_free_buffer(first_busy, 3) == 1);

    bool none_free[2] = { true, true };
    assert(tr_privacy_pick_free_buffer(none_free, 2) == -1);

    assert(tr_privacy_pick_free_buffer(NULL, 2) == -1);
    assert(tr_privacy_pick_free_buffer(all_free, 0) == -1);
}

static void test_clamp_scale(void) {
    assert(tr_privacy_clamp_scale(0) == 1);
    assert(tr_privacy_clamp_scale(-3) == 1);
    assert(tr_privacy_clamp_scale(1) == 1);
    assert(tr_privacy_clamp_scale(2) == 2);
    assert(tr_privacy_clamp_scale(3) == 3);
}

static void test_physical_size(void) {
    int w = 0, h = 0, stride = 0;

    tr_privacy_physical_size(1920, 1080, 1, &w, &h, &stride);
    assert(w == 1920 && h == 1080 && stride == 1920 * 4);

    /* 2x HiDPI: the buffer doubles in each dimension; stride follows physical. */
    tr_privacy_physical_size(1920, 1080, 2, &w, &h, &stride);
    assert(w == 3840 && h == 2160 && stride == 3840 * 4);

    /* A scale below 1 is floored to 1 (0 before wl_output.scale arrives). */
    tr_privacy_physical_size(100, 50, 0, &w, &h, &stride);
    assert(w == 100 && h == 50 && stride == 400);

    /* A non-positive logical dimension yields zero (no overflow). */
    tr_privacy_physical_size(0, 50, 2, &w, &h, &stride);
    assert(w == 0 && h == 100 && stride == 0);
}

static void test_ctx_fill_all_fields(void) {
    tr_privacy_text_ctx_t c;
    /* created_ms 0 -> no wall time, so `since` stays empty. */
    tr_privacy_ctx_fill("workstation", "alice-phone", "100.64.0.5", 0, 2, &c);
    assert(strcmp(c.hostname, "workstation") == 0);
    assert(strcmp(c.client, "alice-phone") == 0);
    assert(strcmp(c.origin, "100.64.0.5") == 0);
    assert(c.since[0] == '\0');
    assert(c.count == 2);
}

static void test_ctx_fill_since_formatted(void) {
    /* A fixed epoch ms; the expected HH:MM is derived in-process so the test is
       independent of the machine's timezone. */
    uint64_t start_ms = 1600000000000ULL; /* 2020-09-13T12:26:40Z */
    time_t secs = (time_t)(start_ms / 1000ULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    localtime_r(&secs, &tmv);
    char want[32];
    snprintf(want, sizeof want, "%02d:%02d", tmv.tm_hour, tmv.tm_min);

    tr_privacy_text_ctx_t c;
    tr_privacy_ctx_fill("h", "c", "o", start_ms, 1, &c);
    assert(strcmp(c.since, want) == 0);
    assert(c.count == 1);
}

static void test_ctx_fill_truncates_bounded_nul(void) {
    char big_host[200], big_client[200], big_origin[200];
    memset(big_host, 'h', sizeof big_host);
    big_host[sizeof big_host - 1] = '\0';
    memset(big_client, 'c', sizeof big_client);
    big_client[sizeof big_client - 1] = '\0';
    memset(big_origin, 'o', sizeof big_origin);
    big_origin[sizeof big_origin - 1] = '\0';

    tr_privacy_text_ctx_t c;
    memset(&c, 'Z', sizeof c);
    tr_privacy_ctx_fill(big_host, big_client, big_origin, 0, 3, &c);

    assert(strlen(c.hostname) == sizeof c.hostname - 1);
    assert(c.hostname[sizeof c.hostname - 1] == '\0');
    assert(strlen(c.client) == sizeof c.client - 1);
    assert(c.client[sizeof c.client - 1] == '\0');
    assert(strlen(c.origin) == sizeof c.origin - 1);
    assert(c.origin[sizeof c.origin - 1] == '\0');
    assert(c.count == 3);
}

static void test_ctx_fill_empty_without_session(void) {
    tr_privacy_text_ctx_t c;
    /* Poison first: fill must overwrite everything. */
    memset(&c, 'Z', sizeof c);
    tr_privacy_ctx_fill("host", "client", "1.2.3.4", 1600000000000ULL, 0, &c);
    assert(c.count == 0);
    assert(c.hostname[0] == '\0');
    assert(c.client[0] == '\0');
    assert(c.origin[0] == '\0');
    assert(c.since[0] == '\0');

    /* A negative count is treated as no session too, not passed through. */
    tr_privacy_ctx_fill("host", "client", "1.2.3.4", 0, -4, &c);
    assert(c.count == 0);
    assert(c.hostname[0] == '\0');
}

static void test_ctx_fill_degenerate_inputs(void) {
    tr_privacy_text_ctx_t c;
    /* NULL out is a no-op. */
    tr_privacy_ctx_fill("h", "c", "o", 0, 1, NULL);

    /* NULL string fields are treated as empty, still bounded and terminated. */
    memset(&c, 'Z', sizeof c);
    tr_privacy_ctx_fill(NULL, NULL, NULL, 0, 1, &c);
    assert(c.count == 1);
    assert(c.hostname[0] == '\0');
    assert(c.client[0] == '\0');
    assert(c.origin[0] == '\0');
    assert(c.since[0] == '\0');
}

static void test_select_cover_outputs(void) {
    /* A monitor list mixing physical and headless (the streaming) outputs. */
    tr_hypr_mon_t mons[5];
    memset(mons, 0, sizeof mons);
    snprintf(mons[0].name, sizeof mons[0].name, "%s", "eDP-1");
    mons[0].headless = false;
    snprintf(mons[1].name, sizeof mons[1].name, "%s", "HEADLESS-1");
    mons[1].headless = true;
    snprintf(mons[2].name, sizeof mons[2].name, "%s", "DP-2");
    mons[2].headless = false;
    snprintf(mons[3].name, sizeof mons[3].name, "%s", "HDMI-A-1");
    mons[3].headless = false;
    snprintf(mons[4].name, sizeof mons[4].name, "%s", "HEADLESS-2");
    mons[4].headless = true;

    /* Only the physical outputs, in list order. */
    const char *out[8];
    int n = tr_privacy_select_cover_outputs(mons, 5, out, 8);
    assert(n == 3);
    assert(strcmp(out[0], "eDP-1") == 0);
    assert(strcmp(out[1], "DP-2") == 0);
    assert(strcmp(out[2], "HDMI-A-1") == 0);

    /* Capped safely: fewer slots than qualifying outputs; never writes past cap. */
    n = tr_privacy_select_cover_outputs(mons, 5, out, 2);
    assert(n == 2);
    assert(strcmp(out[0], "eDP-1") == 0);
    assert(strcmp(out[1], "DP-2") == 0);

    /* A list of only headless outputs covers nothing. */
    tr_hypr_mon_t only_headless[1];
    memset(only_headless, 0, sizeof only_headless);
    snprintf(only_headless[0].name, sizeof only_headless[0].name, "%s", "HEADLESS-1");
    only_headless[0].headless = true;
    assert(tr_privacy_select_cover_outputs(only_headless, 1, out, 8) == 0);

    /* Degenerate inputs never read or write. */
    assert(tr_privacy_select_cover_outputs(NULL, 5, out, 8) == 0);
    assert(tr_privacy_select_cover_outputs(mons, 5, NULL, 8) == 0);
    assert(tr_privacy_select_cover_outputs(mons, 0, out, 8) == 0);
    assert(tr_privacy_select_cover_outputs(mons, 5, out, 0) == 0);
}

/* A large monitor list with headless entries before the physical ones: with a
 * query cap larger than the cover cap, physical outputs are still selected in
 * list order. */
static void test_select_cover_outputs_many(void) {
    enum { N = 40 };
    tr_hypr_mon_t mons[N];
    memset(mons, 0, sizeof mons);
    /* Two headless entries at the front, then physical outputs. */
    for (int i = 0; i < N; ++i) {
        bool headless = (i < 2);
        snprintf(mons[i].name, sizeof mons[i].name, "%s-%d",
                 headless ? "HEADLESS" : "DP", i);
        mons[i].headless = headless;
    }
    const char *out[TR_PRIVACY_SURFACE_MAX_OUTPUTS];
    int n = tr_privacy_select_cover_outputs(mons, N, out,
                                            TR_PRIVACY_SURFACE_MAX_OUTPUTS);
    assert(n == TR_PRIVACY_SURFACE_MAX_OUTPUTS);
    /* The first selected output is the first physical monitor, not a headless. */
    assert(strcmp(out[0], "DP-2") == 0);
    assert(strcmp(out[15], "DP-17") == 0);
}

/* A tick is due on the poll timeout, on an explicit wake, or once the interval
 * has elapsed since the last render (the fd-readable starvation fix). */
static void test_tick_due(void) {
    const uint64_t interval = 1000;
    assert(tr_privacy_tick_due(true, false, 0, interval));      /* timeout */
    assert(tr_privacy_tick_due(false, true, 0, interval));      /* wake */
    assert(tr_privacy_tick_due(false, false, 1000, interval));  /* elapsed */
    assert(tr_privacy_tick_due(false, false, 1500, interval));  /* elapsed past */
    assert(!tr_privacy_tick_due(false, false, 0, interval));    /* nothing due */
    assert(!tr_privacy_tick_due(false, false, 999, interval));  /* just short */
    /* A zero interval makes every wakeup due. */
    assert(tr_privacy_tick_due(false, false, 0, 0));
}

/* A dismissed cover is retried a bounded number of times, then retired; a
 * non-positive max means "never give up". */
static void test_remap_give_up(void) {
    assert(!tr_privacy_remap_give_up(0, 3));
    assert(!tr_privacy_remap_give_up(2, 3));
    assert(tr_privacy_remap_give_up(3, 3));
    assert(tr_privacy_remap_give_up(4, 3));
    assert(!tr_privacy_remap_give_up(100, 0));  /* never give up */
    assert(!tr_privacy_remap_give_up(100, -1)); /* never give up */
}

int main(void) {
    test_full_substitution();
    test_unknown_token_empty();
    test_now_null_or_empty();
    test_values_verbatim_no_reexpansion();
    test_truncation_bounded_nul_terminated();
    test_null_and_empty();
    test_null_ctx_values_empty();
    test_split_lines_basic();
    test_split_lines_empty_preserved();
    test_split_lines_capped_at_eight();
    test_split_lines_bounded_copy();
    test_pick_free_buffer();
    test_clamp_scale();
    test_physical_size();
    test_select_cover_outputs();
    test_select_cover_outputs_many();
    test_tick_due();
    test_remap_give_up();
    test_ctx_fill_all_fields();
    test_ctx_fill_since_formatted();
    test_ctx_fill_truncates_bounded_nul();
    test_ctx_fill_empty_without_session();
    test_ctx_fill_degenerate_inputs();
    puts("ok");
    return 0;
}
