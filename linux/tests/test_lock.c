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

int main(void) {
    test_parse_mode();
    test_mode_name();
    return 0;
}
