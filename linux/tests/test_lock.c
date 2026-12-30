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
    assert(out[0] == 'x'); /* no candidate leaves `out` untouched */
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

static void test_needs_snapshot(void) {
    tr_lock_state_t st = {0};
    /* Only RESTORE, only at the first connected tick of a group. */
    assert(tr_lock_needs_snapshot(&st, TR_LOCK_RESTORE, true));
    assert(!tr_lock_needs_snapshot(&st, TR_LOCK_ALWAYS, true));
    assert(!tr_lock_needs_snapshot(&st, TR_LOCK_OFF, true));
    assert(!tr_lock_needs_snapshot(&st, TR_LOCK_RESTORE, false));
    /* Once the group is armed, no further snapshot. */
    st.was_any = true;
    assert(!tr_lock_needs_snapshot(&st, TR_LOCK_RESTORE, true));
}

static void test_group_active(void) {
    /* Unarmed: only an actually-connected session counts. A published-but-never-
       connected slot or an in-flight offer (present, not connected) does not arm. */
    assert(!tr_lock_group_active(false, false, true));
    assert(tr_lock_group_active(false, true, true));
    assert(!tr_lock_group_active(false, false, false));
    assert(tr_lock_group_active(false, true, false)); /* connected implies present anyway */
    /* Armed: presence governs, so a replacement or a transient RTC drop (present,
       not connected) still reads as the group being active. */
    assert(tr_lock_group_active(true, false, true));
    assert(tr_lock_group_active(true, true, true));
    assert(!tr_lock_group_active(true, false, false));
    assert(!tr_lock_group_active(true, true, false)); /* connected implies present anyway */
}

/* Drive a host locked at connect for `mode` and assert the fire decision after
   the debounce window elapses. */
static void test_restore_locked_fires_after_debounce(void) {
    tr_lock_state_t st = {0};
    /* First connected tick: the caller snapshots the (locked) host. */
    assert(tr_lock_needs_snapshot(&st, TR_LOCK_RESTORE, true));
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 0, TR_LOCK_DEBOUNCE_MS, true) ==
           TR_LOCK_ACT_NONE);
    assert(st.was_any && st.locked_at_arm);
    /* Last session leaves: pending, no fire yet. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 100, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(st.pending);
    /* Still inside the window. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 100 + TR_LOCK_DEBOUNCE_MS - 1,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_NONE);
    /* Window elapsed: fire, and pending is cleared. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 100 + TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_FIRE);
    assert(!st.pending);
    /* A further disconnected tick does nothing (already fired). */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 5000, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
}

static void test_restore_unlocked_never_locks(void) {
    tr_lock_state_t st = {0};
    /* Host was NOT locked at arm: restore must never lock. Two full cycles. */
    for (int cycle = 0; cycle < 2; ++cycle) {
        assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 0, TR_LOCK_DEBOUNCE_MS, false) ==
               TR_LOCK_ACT_NONE);
        assert(st.was_any && !st.locked_at_arm);
        assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 10, TR_LOCK_DEBOUNCE_MS, false) ==
               TR_LOCK_ACT_NONE);
        assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 10 + TR_LOCK_DEBOUNCE_MS,
                            TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_NONE);
        assert(!st.pending);
    }
}

static void test_always_and_off(void) {
    /* ALWAYS fires regardless of the lock state at arm. */
    tr_lock_state_t st = {0};
    assert(!tr_lock_needs_snapshot(&st, TR_LOCK_ALWAYS, true));
    assert(tr_lock_step(&st, TR_LOCK_ALWAYS, true, 0, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(!st.locked_at_arm);
    assert(tr_lock_step(&st, TR_LOCK_ALWAYS, false, 0, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&st, TR_LOCK_ALWAYS, false, TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_FIRE);

    /* OFF never fires, even if the host was locked at connect. */
    tr_lock_state_t off = {0};
    assert(!tr_lock_needs_snapshot(&off, TR_LOCK_OFF, true));
    assert(tr_lock_step(&off, TR_LOCK_OFF, true, 0, TR_LOCK_DEBOUNCE_MS, true) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&off, TR_LOCK_OFF, false, 0, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&off, TR_LOCK_OFF, false, 10 * TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, true) == TR_LOCK_ACT_NONE);
}

static void test_reconnect_cancels_pending_fire(void) {
    tr_lock_state_t st = {0};
    /* Arm locked (RESTORE). */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 0, TR_LOCK_DEBOUNCE_MS, true) ==
           TR_LOCK_ACT_NONE);
    assert(st.was_any && st.locked_at_arm && !st.pending);
    /* Disconnect starts the window. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 100, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(st.pending && !st.was_any);
    /* Reconnect inside the window cancels the pending fire. The group re-arms
       (needs_snapshot is true again), and the host is still locked. */
    assert(tr_lock_needs_snapshot(&st, TR_LOCK_RESTORE, true));
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 1000, TR_LOCK_DEBOUNCE_MS, true) ==
           TR_LOCK_ACT_NONE);
    assert(st.was_any && st.locked_at_arm && !st.pending);
    /* At the original window's expiry there is no fire: still connected. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 100 + TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_NONE);
    /* A real disconnect now starts a fresh window from that moment. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 2000, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 2000 + TR_LOCK_DEBOUNCE_MS - 1,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 2000 + TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_FIRE);
}

/* A reconnect that finds the host unlocked re-snapshots locked_at_arm=false, so
   restore never locks on the next disconnect (the restore-never-locks rule). */
static void test_reconnect_unlocked_cancels_future_fire(void) {
    tr_lock_state_t st = {0};
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 0, TR_LOCK_DEBOUNCE_MS, true) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 100, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    /* Reconnect, host now unlocked. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, true, 300, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(!st.locked_at_arm);
    /* Later real disconnect: restore must not lock. */
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 5000, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(tr_lock_step(&st, TR_LOCK_RESTORE, false, 5000 + TR_LOCK_DEBOUNCE_MS,
                        TR_LOCK_DEBOUNCE_MS, false) == TR_LOCK_ACT_NONE);
}

static void test_idle_tick_is_inert(void) {
    /* Never connected, never zero-transition: no action, no state change. */
    tr_lock_state_t st = {0};
    assert(tr_lock_step(&st, TR_LOCK_ALWAYS, false, 0, TR_LOCK_DEBOUNCE_MS, false) ==
           TR_LOCK_ACT_NONE);
    assert(!st.was_any && !st.pending && !st.locked_at_arm);
}

/* Deferred privacy: a session that began while the host was locked skipped
   privacy. The reaper must clear the deferral once no session remains, wait
   while the host is still locked, and activate privacy once it unlocks. */
static void test_privacy_defer_action(void) {
    /* Nothing deferred: never act, even with a session and an unlocked host. */
    assert(tr_lock_privacy_defer_action(false, true, true) == TR_PRIVACY_DEFER_NONE);
    assert(tr_lock_privacy_defer_action(false, true, false) == TR_PRIVACY_DEFER_NONE);
    assert(tr_lock_privacy_defer_action(false, false, false) == TR_PRIVACY_DEFER_NONE);
    /* Deferred but the session is gone: drop the deferral (never activate later). */
    assert(tr_lock_privacy_defer_action(true, false, true) == TR_PRIVACY_DEFER_CLEAR);
    assert(tr_lock_privacy_defer_action(true, false, false) == TR_PRIVACY_DEFER_CLEAR);
    /* Deferred with a live session: wait while locked, activate on unlock. */
    assert(tr_lock_privacy_defer_action(true, true, true) == TR_PRIVACY_DEFER_WAIT);
    assert(tr_lock_privacy_defer_action(true, true, false) == TR_PRIVACY_DEFER_ACTIVATE);
}

int main(void) {
    test_parse_mode();
    test_mode_name();
    test_select_command();
    test_should_fire();
    test_needs_snapshot();
    test_group_active();
    test_restore_locked_fires_after_debounce();
    test_restore_unlocked_never_locks();
    test_always_and_off();
    test_reconnect_cancels_pending_fire();
    test_reconnect_unlocked_cancels_future_fire();
    test_idle_tick_is_inert();
    test_privacy_defer_action();
    return 0;
}
