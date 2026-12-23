#pragma once

#include <stdbool.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Authorization primitives for the privileged tailremote-guard service.

   The guard only accepts the owner of the active seat0 graphical session and
   never root: a caller is authorized when its kernel-reported UID is both
   non-zero and equal to the seat owner's. */

/* Pure predicate: true only for the active seat0 session owner. Rejects uid 0
   (root) and any uid that is not the seat owner, including the "unknown" value
   (uid_t)-1. */
bool tr_guard_verify_peer(uid_t peer_uid, uid_t active_seat_uid);

/* UID of the process on the other end of a connected unix socket, taken from
   the kernel via SO_PEERCRED. Returns (uid_t)-1 on error. */
uid_t tr_guard_peer_uid(int fd);

/* UID of the active graphical session on seat0 via sd_seat_get_active. Returns
   (uid_t)-1 when there is no active session or the query fails. */
uid_t tr_guard_active_seat_uid(void);

#ifdef __cplusplus
}
#endif
