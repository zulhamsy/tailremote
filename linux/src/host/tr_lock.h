#pragma once

#include <stdbool.h>
#include <stddef.h>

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

/* Runtime: whether the host is currently locked. */
bool tr_lock_is_locked(void);

/* Runtime: fire the configured lock command, detached. */
bool tr_lock_fire(void);

#ifdef __cplusplus
}
#endif
