/* linux/tests/test_privacy_text.c */
#include "host/tr_privacy_text.h"
#include "panel/tr_privacy_surface_pure.h"
#include "tr_hypr.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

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
    puts("ok");
    return 0;
}
