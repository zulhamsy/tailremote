/* linux/tests/test_lock.c */
#include "host/tr_lock.h"

#include <assert.h>
#include <string.h>

static void test_parse_mode(void) {
    assert(tr_lock_parse_mode("off") == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("restore") == TR_LOCK_RESTORE);
    assert(tr_lock_parse_mode("always") == TR_LOCK_ALWAYS);
    assert(tr_lock_parse_mode(NULL) == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("") == TR_LOCK_OFF);
    assert(tr_lock_parse_mode("ALWAYS") == TR_LOCK_OFF);   /* strict, unknown -> off */
    assert(tr_lock_parse_mode("true") == TR_LOCK_OFF);     /* not a bool */
}

static void test_mode_name(void) {
    assert(strcmp(tr_lock_mode_name(TR_LOCK_OFF), "off") == 0);
    assert(strcmp(tr_lock_mode_name(TR_LOCK_RESTORE), "restore") == 0);
    assert(strcmp(tr_lock_mode_name(TR_LOCK_ALWAYS), "always") == 0);
}

static void test_select_command(void) {
    char out[TR_LOCK_CMD_MAX];
    /* override wins verbatim, even with spaces/metachars */
    assert(tr_lock_select_command("my locker --now; echo hi", true, true, true, true, out, sizeof out));
    assert(strcmp(out, "my locker --now; echo hi") == 0);
    /* autodetect order: omarchy > loginctl > hyprlock > swaylock */
    assert(tr_lock_select_command(NULL, true, true, true, true, out, sizeof out));
    assert(strcmp(out, "omarchy system lock") == 0);
    assert(tr_lock_select_command(NULL, false, true, true, true, out, sizeof out));
    assert(strcmp(out, "loginctl lock-session") == 0);
    assert(tr_lock_select_command(NULL, false, false, true, true, out, sizeof out));
    assert(strcmp(out, "hyprlock") == 0);
    assert(tr_lock_select_command(NULL, false, false, false, true, out, sizeof out));
    assert(strcmp(out, "swaylock") == 0);
    /* nothing available -> false, and out unchanged/empty */
    out[0] = 'x';
    assert(!tr_lock_select_command(NULL, false, false, false, false, out, sizeof out));
    /* empty override is treated as "no override" */
    assert(tr_lock_select_command("", false, true, false, false, out, sizeof out));
    assert(strcmp(out, "loginctl lock-session") == 0);
}
static void test_should_fire(void) {
    assert(!tr_lock_should_fire(TR_LOCK_OFF, false));
    assert(!tr_lock_should_fire(TR_LOCK_OFF, true));
    assert(!tr_lock_should_fire(TR_LOCK_RESTORE, false));
    assert(tr_lock_should_fire(TR_LOCK_RESTORE, true));
    assert(tr_lock_should_fire(TR_LOCK_ALWAYS, false));
    assert(tr_lock_should_fire(TR_LOCK_ALWAYS, true));
}

int main(void) {
    test_parse_mode();
    test_mode_name();
    test_select_command();
    test_should_fire();
    return 0;
}
