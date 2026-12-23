#include "host/tr_lock.h"

#include <string.h>

tr_lock_mode_t tr_lock_parse_mode(const char *value) {
    if (!value) return TR_LOCK_OFF;
    if (strcmp(value, "restore") == 0) return TR_LOCK_RESTORE;
    if (strcmp(value, "always") == 0) return TR_LOCK_ALWAYS;
    return TR_LOCK_OFF;
}

const char *tr_lock_mode_name(tr_lock_mode_t mode) {
    switch (mode) {
        case TR_LOCK_RESTORE: return "restore";
        case TR_LOCK_ALWAYS:  return "always";
        case TR_LOCK_OFF:
        default:              return "off";
    }
}
