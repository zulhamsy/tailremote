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

bool tr_lock_needs_snapshot(const tr_lock_state_t *st, tr_lock_mode_t mode,
                            bool any_connected) {
    return st && mode == TR_LOCK_RESTORE && !st->was_any && any_connected;
}

tr_privacy_defer_action_t tr_lock_privacy_defer_action(bool deferred, bool session_active,
                                                       bool locked_now) {
    if (!deferred) return TR_PRIVACY_DEFER_NONE;
    if (!session_active) return TR_PRIVACY_DEFER_CLEAR;
    return locked_now ? TR_PRIVACY_DEFER_WAIT : TR_PRIVACY_DEFER_ACTIVATE;
}

bool tr_lock_group_active(bool armed, bool connected, bool present) {
    /* Unarmed: only an actually-connected session counts, so a published but
       never-established (or in-flight offer) cannot arm the group. Armed: any
       presence counts, so a 1->1 replacement or a transient RTC drop cannot read
       as the group ending. */
    return armed ? present : connected;
}

tr_lock_action_t tr_lock_step(tr_lock_state_t *st, tr_lock_mode_t mode,
                              bool any_connected, uint64_t now_ms,
                              uint64_t debounce_ms, bool locked_now) {
    if (!st) return TR_LOCK_ACT_NONE;

    if (!st->was_any && any_connected) {           /* first connected of the group */
        st->was_any = true;
        st->pending = false;
        st->locked_at_arm = (mode == TR_LOCK_RESTORE) ? locked_now : false;
    } else if (st->was_any && !any_connected) {    /* last one left -> grace window */
        st->was_any = false;
        st->pending = true;
        st->pending_ms = now_ms;
    }
    /* A reconnect inside the grace window needs no branch of its own: branch 1
       matches first (!was_any, since the zero-transition cleared it) and clears
       `pending`, cancelling the fire. */

    if (st->pending && !any_connected && (now_ms - st->pending_ms) >= debounce_ms) {
        st->pending = false;
        if (tr_lock_should_fire(mode, st->locked_at_arm)) return TR_LOCK_ACT_FIRE;
    }
    return TR_LOCK_ACT_NONE;
}
