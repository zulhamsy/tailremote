/* Runtime lock helpers: sample the host lock state and fire the configured
   locker detached. See tr_lock.h for the contract.

   Lock detection here is HEURISTIC and ADVISORY only: it consults whatever
   locker happens to be present (loginctl, omarchy) with a short timeout, and
   anything undetermined is reported as "not locked". It is deliberately not a
   gate: the caller must still keep an input path open (the remote virtual
   devices are never grabbed), so a false answer can never strand a locked
   session with no way back in. */
#include "host/tr_lock.h"

#include "tr_proc.h"
#include "tr_settings.h"

#include <stdlib.h>
#include <string.h>

bool tr_lock_is_locked(void) {
    /* loginctl reports a `LockedHint=yes` property for the session. Resolve the
       session from the environment: on systemd 262, `self` fails when the caller
       belongs to no known session, so fall back to it only when unset. */
    if (tr_proc_find_in_path("loginctl")) {
        const char *sid = getenv("XDG_SESSION_ID");
        /* Reject a leading '-' so the value can never be parsed by loginctl as an
           option; fall back to `self` in that (or empty/unset) case. */
        const char *sel = (sid && sid[0] && sid[0] != '-') ? sid : "self";
        const char *argv[] = {"loginctl", "show-session", sel, "-p", "LockedHint", NULL};
        char *out = NULL;
        size_t len = 0;
        int rc = 0;
        int r = tr_proc_capture(argv, 1500, 4096, false, &out, &len, &rc);
        if (r == 0 && out && strstr(out, "LockedHint=yes")) {
            free(out);
            return true;
        }
        free(out);
    }

    /* Omarchy's own status command exits 0 when the session is locked. */
    if (tr_proc_find_in_path("omarchy")) {
        const char *argv[] = {"omarchy", "hyprland", "session", "locked", NULL};
        int rc = 0;
        int r = tr_proc_capture(argv, 1500, 1024, false, NULL, NULL, &rc);
        if (r == 0 && rc == 0) return true;
    }

    return false;
}

bool tr_lock_fire(void) {
    char override[TR_LOCK_CMD_MAX];
    (void)tr_settings_load_lock_command(override, sizeof(override));

    char cmd[TR_LOCK_CMD_MAX];
    if (!tr_lock_select_command(override[0] ? override : NULL,
                                tr_proc_find_in_path("omarchy"),
                                tr_proc_find_in_path("loginctl"),
                                tr_proc_find_in_path("hyprlock"),
                                tr_proc_find_in_path("swaylock"),
                                cmd, sizeof(cmd))) {
        return false; /* nothing to run; the caller logs once */
    }

    /* Run the selected command verbatim through a shell so overrides with
       spaces, arguments, or metacharacters behave as the user wrote them. */
    const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
    return tr_proc_spawn_detached(argv, NULL) == 0;
}
