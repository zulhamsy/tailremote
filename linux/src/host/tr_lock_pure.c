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

/* Bounded, NUL-terminating copy into a fixed field, mirroring fill_field() in
   tr_privacy_text.c: truncates rather than overflows, always terminates. */
static void copy_bounded(char *dst, size_t cap, const char *src) {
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

bool tr_lock_select_command(const char *override, bool has_omarchy, bool has_loginctl,
                            bool has_hyprlock, bool has_swaylock, char *out, size_t cap) {
    const char *cmd;
    if (override && override[0]) {
        cmd = override; /* run verbatim through sh -c, spaces and metachars included */
    } else if (has_omarchy) {
        cmd = "omarchy system lock";
    } else if (has_loginctl) {
        cmd = "loginctl lock-session";
    } else if (has_hyprlock) {
        cmd = "hyprlock";
    } else if (has_swaylock) {
        cmd = "swaylock";
    } else {
        return false; /* nothing available: leave `out` untouched */
    }

    if (!out || cap == 0) return false;
    copy_bounded(out, cap, cmd);
    return true;
}

bool tr_lock_should_fire(tr_lock_mode_t mode, bool locked_at_arm) {
    switch (mode) {
        case TR_LOCK_ALWAYS:  return true;
        case TR_LOCK_RESTORE: return locked_at_arm;
        case TR_LOCK_OFF:
        default:              return false;
    }
}
