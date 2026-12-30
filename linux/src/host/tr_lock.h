#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lock-on-disconnect mode, parsed from the settings string
   `lockOnDisconnect` (off | restore | always). Strict: an unknown or malformed
   value falls back to TR_LOCK_OFF. */
typedef enum {
    TR_LOCK_OFF = 0,
    TR_LOCK_RESTORE,
    TR_LOCK_ALWAYS
} tr_lock_mode_t;

/* Upper bound for a lock command string. */
#define TR_LOCK_CMD_MAX 256

/* Debounce window (ms) for the "last session ended" transition. */
#define TR_LOCK_DEBOUNCE_MS 1500u

/* Parse a mode string. NULL, empty, or anything that is not exactly
   "off"/"restore"/"always" (case-sensitive) yields TR_LOCK_OFF. */
tr_lock_mode_t tr_lock_parse_mode(const char *value);

/* The canonical string for a mode: "off", "restore", or "always". */
const char *tr_lock_mode_name(tr_lock_mode_t mode);

/* Pick the lock command: a non-empty `override` wins; otherwise the first
   available locker (omarchy, loginctl, hyprlock, swaylock), else none.
   Writes the selected command into `out` (bounded by `cap`) and returns true
   when one was chosen. */
bool tr_lock_select_command(const char *override, bool has_omarchy, bool has_loginctl,
                            bool has_hyprlock, bool has_swaylock, char *out, size_t cap);

/* Whether the disconnect lock should fire for `mode` given the host lock state
   sampled when the state machine was armed. */
bool tr_lock_should_fire(tr_lock_mode_t mode, bool locked_at_arm);

/* Pure: whether the disconnect-lock group is active. Before the group is armed,
   activity follows an actually-connected session; once armed, it follows session
   presence (any slot or pending offer), so a replacement or a transient RTC drop
   cannot look like the group ending. */
bool tr_lock_group_active(bool armed, bool connected, bool present);

/* Debounced "≥1 connected → 0 connected" arm/fire state machine, driven one
   tick per reaper pass. Owned by the reaper thread; start zero-initialised. */
typedef struct {
    bool was_any;        /* a connected session was seen this group */
    bool locked_at_arm;  /* host was locked when the group's first session connected */
    bool pending;        /* >=1 -> 0 seen, waiting out the debounce */
    uint64_t pending_ms; /* when pending began (monotonic ms) */
} tr_lock_state_t;

typedef enum { TR_LOCK_ACT_NONE = 0, TR_LOCK_ACT_FIRE } tr_lock_action_t;

/* Pure. True when the caller should query the lock state before calling
   tr_lock_step (only at the first connected session of a group, and only for
   TR_LOCK_RESTORE). */
bool tr_lock_needs_snapshot(const tr_lock_state_t *st, tr_lock_mode_t mode,
                            bool any_connected);

/* Deferred privacy activation. When a remote session connects while the host is
   locked, privacy cannot activate yet (the lock screen must stay streamable), so
   the host records a deferral. Once the host unlocks with a session still live,
   privacy activates mid-session. */
typedef enum {
    TR_PRIVACY_DEFER_NONE = 0,     /* nothing deferred */
    TR_PRIVACY_DEFER_CLEAR,        /* deferred but no session remains: drop it */
    TR_PRIVACY_DEFER_WAIT,         /* deferred, session live, still locked */
    TR_PRIVACY_DEFER_ACTIVATE,     /* deferred, session live, now unlocked */
} tr_privacy_defer_action_t;

/* Pure. Decide what the reaper does with a pending privacy deferral this tick. */
tr_privacy_defer_action_t tr_lock_privacy_defer_action(bool deferred, bool session_active,
                                                       bool locked_now);

/* Pure. Advance the state machine one tick and return the required action.
   locked_now is the caller's current lock state, consulted only when arming a
   group. */
tr_lock_action_t tr_lock_step(tr_lock_state_t *st, tr_lock_mode_t mode,
                              bool any_connected, uint64_t now_ms,
                              uint64_t debounce_ms, bool locked_now);

/* Runtime: whether the host is currently locked. */
bool tr_lock_is_locked(void);

/* Runtime: fire the configured lock command, detached. */
bool tr_lock_fire(void);

#ifdef __cplusplus
}
#endif
