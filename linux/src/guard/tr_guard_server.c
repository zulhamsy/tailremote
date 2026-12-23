#include "guard/tr_guard_server.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "guard/tr_guard_auth.h"

#define TR_GUARD_LINE_CAP 256
#define TR_GUARD_READ_CAP 1024

/* Seat-uid resolver used by the connection gate; NULL means the real one. */
static uid_t (*g_active_seat_uid)(void) = NULL;

void tr_guard_server_set_active_seat_uid(uid_t (*fn)(void)) {
    g_active_seat_uid = fn;
}

/* ---- protocol (pure) ------------------------------------------------------ */

int tr_guard_command(const char *line, tr_guard_evdev_t *ev, char *reply, size_t cap) {
    if (reply == NULL || cap == 0) return -1;
    reply[0] = '\0';

    /* Copy the command token, stopping at the newline so callers may pass the
       line with or without its terminator. */
    char cmd[TR_GUARD_LINE_CAP];
    size_t n = 0;
    if (line != NULL) {
        while (line[n] != '\0' && line[n] != '\n' && line[n] != '\r' &&
               n < sizeof(cmd) - 1) {
            cmd[n] = line[n];
            n++;
        }
    }
    cmd[n] = '\0';

    if (strcmp(cmd, "GRAB") == 0) {
        /* A second GRAB while held is an idempotent no-op: report the held
           state without reopening devices. */
        if (tr_guard_evdev_grabbed(ev)) {
            snprintf(reply, cap, "OK\n");
            return 0;
        }
        const int grabbed = tr_guard_evdev_grab_all(ev);
        const char *refused = tr_guard_evdev_last_error(ev);
        if (grabbed < 0) {
            snprintf(reply, cap, "ERR %s\n", refused[0] != '\0' ? refused : "no devices grabbed");
        } else if (refused[0] != '\0') {
            /* Partial grab: the block is effective but incomplete, so say so
               loudly rather than claiming a clean OK. */
            snprintf(reply, cap, "OK DEGRADED %s\n", refused);
        } else {
            snprintf(reply, cap, "OK\n");
        }
        return 0;
    }

    if (strcmp(cmd, "RELEASE") == 0) {
        tr_guard_evdev_ungrab(ev);
        snprintf(reply, cap, "OK\n");
        return 0;
    }

    if (strcmp(cmd, "STATUS") == 0) {
        if (!tr_guard_evdev_grabbed(ev)) {
            snprintf(reply, cap, "RELEASED\n");
        } else {
            /* A held grab with outstanding refusals is a partial (degraded)
               block: report it rather than claiming a clean GRABBED. */
            const char *refused = tr_guard_evdev_last_error(ev);
            if (refused[0] != '\0') {
                snprintf(reply, cap, "DEGRADED %s\n", refused);
            } else {
                snprintf(reply, cap, "GRABBED\n");
            }
        }
        return 0;
    }

    snprintf(reply, cap, "ERR unknown command\n");
    return 0;
}

/* ---- connection handling -------------------------------------------------- */

/* Write the whole reply, tolerating short writes and never dying on SIGPIPE
   (a client that vanished must not take the guard down with it). */
static void tr_write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

/* True when this fd is already connected (a socketpair end), false for a
   listening socket awaiting accept(). */
static bool tr_fd_is_connected(int fd) {
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    return getpeername(fd, (struct sockaddr *)&ss, &len) == 0;
}

/* Gate one caller and serve its requests until EOF. Polls the client and the
   evdev hotplug fd together so devices attached mid-session are grabbed while
   the connection is held. Releases the grab when the peer goes away so a
   crashed host cannot leave physical input dead. */
static int tr_serve_connection(int fd, tr_guard_evdev_t *ev) {
    uid_t (*seat_uid)(void) = (g_active_seat_uid != NULL) ? g_active_seat_uid : tr_guard_active_seat_uid;
    if (!tr_guard_verify_peer(tr_guard_peer_uid(fd), seat_uid())) {
        return 0; /* rejected before any command can run */
    }

    char buf[TR_GUARD_READ_CAP];
    size_t len = 0;
    for (;;) {
        const int hotplug_fd = tr_guard_evdev_hotplug_fd(ev);

        struct pollfd fds[2];
        nfds_t nfds = 0;
        fds[nfds].fd = fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        const nfds_t client_idx = nfds++;
        nfds_t hotplug_idx = (nfds_t)-1;
        if (hotplug_fd >= 0) {
            fds[nfds].fd = hotplug_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            hotplug_idx = nfds++;
        }

        const int ready = poll(fds, nfds, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            tr_guard_evdev_ungrab(ev);
            break;
        }

        if (hotplug_idx != (nfds_t)-1 && (fds[hotplug_idx].revents & POLLIN)) {
            tr_guard_evdev_grab_new(ev);
        }

        if ((fds[client_idx].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
            continue;
        }

        const ssize_t n = read(fd, buf + len, sizeof(buf) - len);
        if (n == 0) {
            tr_guard_evdev_ungrab(ev); /* peer EOF: host is gone */
            break;
        }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            tr_guard_evdev_ungrab(ev);
            break;
        }
        len += (size_t)n;

        /* Dispatch every complete line read so far; a single read may carry
           several commands. */
        char *line = buf;
        char *end = buf + len;
        while (line < end) {
            char *nl = memchr(line, '\n', (size_t)(end - line));
            if (nl == NULL) break;
            char cmd[TR_GUARD_LINE_CAP];
            size_t clen = (size_t)(nl - line) + 1;
            if (clen >= sizeof(cmd)) clen = sizeof(cmd) - 1;
            memcpy(cmd, line, clen);
            cmd[clen] = '\0';

            char reply[TR_GUARD_REPLY_CAP];
            tr_guard_command(cmd, ev, reply, sizeof(reply));
            tr_write_all(fd, reply, strlen(reply));

            line = nl + 1;
        }

        /* Keep the unconsumed tail for the next read. */
        const size_t rem = (size_t)(end - line);
        memmove(buf, line, rem);
        len = rem;
        if (len >= sizeof(buf)) {
            /* A line longer than the buffer is malformed; fail safe. */
            tr_guard_evdev_ungrab(ev);
            break;
        }
    }
    return 0;
}

int tr_guard_serve(int listen_fd, tr_guard_evdev_t *ev) {
    if (listen_fd < 0) return -1;

    /* Test/embedding seam: an already-connected fd is served directly. */
    if (tr_fd_is_connected(listen_fd)) {
        return tr_serve_connection(listen_fd, ev);
    }

    for (;;) {
        const int conn = accept(listen_fd, NULL, NULL);
        if (conn < 0) {
            if (errno == EINTR) continue;
            break; /* listener closed or errored: stop serving */
        }
        tr_serve_connection(conn, ev);
        close(conn);
    }
    return 0;
}
