#pragma once

#include <stddef.h>
#include <sys/types.h>

#include "guard/tr_guard_evdev.h"

/* Reply buffers handed to tr_guard_command must be at least this large. */
#define TR_GUARD_REPLY_CAP 512

#ifdef __cplusplus
extern "C" {
#endif

/* Newline-delimited command server for the privileged tailremote-guard
   service.

   `tr_guard_command` is pure over the evdev grab state: it never touches a
   socket and never blocks. `tr_guard_serve` owns the connection gate (only the
   active seat0 session owner may ask) and the read loop, and it releases any
   grab when the caller disconnects so a host crash can never leave physical
   input dead. */

/* Evaluate one request line ("GRAB", "RELEASE", "STATUS", optionally with a
   trailing newline) and write the reply into reply[0..cap), including its
   trailing newline: "OK\n", "OK DEGRADED <names>\n", "ERR <reason>\n",
   "GRABBED\n" or "RELEASED\n". Returns 0. GRAB when already grabbed and RELEASE
   when released are idempotent OK replies. An unrecognised line yields
   "ERR unknown command\n". */
int tr_guard_command(const char *line, tr_guard_evdev_t *ev, char *reply, size_t cap);

/* Serve requests on a listening socket (or on an already-connected fd). Each
   accepted caller is authorized via SO_PEERCRED against the active seat0
   session owner before any command runs; a rejected caller is closed without a
   grab. Lines are read into a bounded buffer and dispatched to
   `tr_guard_command`. On peer EOF or a read error the current grab is released
   and the function returns to accepting. Runs until listen_fd errors or is
   closed. Returns 0. */
int tr_guard_serve(int listen_fd, tr_guard_evdev_t *ev);

/* Test seam: override the active-seat-uid resolver used by the accept gate.
   Pass NULL to restore the default (`tr_guard_active_seat_uid`). */
void tr_guard_server_set_active_seat_uid(uid_t (*fn)(void));

#ifdef __cplusplus
}
#endif
