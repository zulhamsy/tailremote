#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Unprivileged host-side client for the privileged tailremote-guard service.

   The client talks the newline-delimited guard protocol over
   /run/tailremote/guard.sock (override with TAILREMOTE_GUARD_SOCKET) and, while
   a grab is active, keeps the connection open. The guard releases the physical
   input grab when the peer goes away (EOF), so a crashed host can never leave
   the keyboard and pointer dead. The guard protocol is implemented by
   tr_guard_server.c; the reply of a command is the first line of its response. */

typedef struct { int fd; } tr_input_guard_t;

/* Connect to the guard at `socket_path`, send GRAB and read the first reply
   line.

   Returns 0 on "OK" (the grab is held cleanly), 1 on "OK DEGRADED <names>"
   (the block is effective but incomplete), and -1 on connect/send/read failure
   or "ERR <reason>". On success (0 or 1) the connection is left open in g->fd
   and must be held: the guard keeps the grab for as long as the peer stays
   connected. On failure g->fd is left < 0 and nothing is held.

   The reply read is bounded by TAILREMOTE_GUARD_TIMEOUT_MS (default 5000 ms) so
   a guard that accepts the connection but never answers cannot hang the caller;
   on timeout grab returns -1 (last_reply "ERR timeout"). */
int tr_input_guard_grab(tr_input_guard_t *g, const char *socket_path);

/* Send RELEASE on a held connection, read the reply, then close it (g->fd
   becomes -1). Idempotent and safe on a guard that was never grabbed. The
   reply read is bounded by TAILREMOTE_GUARD_TIMEOUT_MS (default 5000 ms); on
   timeout it still closes and returns, so teardown never hangs. */
void tr_input_guard_release(tr_input_guard_t *g);

/* The first reply line of the most recent grab/release, with its trailing
   newline stripped (e.g. "OK", "OK DEGRADED kbd", "ERR busy", or "ERR timeout"
   when the guard did not answer in time). Never NULL. Backed by a static buffer
   shared by all guard clients: valid until the next guard call. */
const char *tr_input_guard_last_reply(const tr_input_guard_t *g);

#ifdef __cplusplus
}
#endif
