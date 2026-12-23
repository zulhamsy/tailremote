#include "host/tr_input_guard.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Largest reply line the guard protocol can produce (matches
   TR_GUARD_REPLY_CAP in tr_guard_server.h). */
#define TR_INPUT_GUARD_REPLY_CAP 512

static char g_last_reply[TR_INPUT_GUARD_REPLY_CAP];

static void set_last_reply(const char *line) {
    if (line == NULL) {
        g_last_reply[0] = '\0';
        return;
    }
    snprintf(g_last_reply, sizeof(g_last_reply), "%s", line);
}

/* Write the whole buffer, tolerating short writes and never dying on SIGPIPE
   (a guard that vanished must not take the host down with it). */
static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* Read up to one newline-terminated line into out (bounded). Byte-wise so a
   line split across several reads is reassembled. Strips the trailing newline
   and CR. Returns 0 on success, -1 when the peer closed before any byte. */
static int read_line(int fd, char *out, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        const ssize_t r = read(fd, &c, 1);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) break; /* EOF */
        out[n++] = c;
        if (c == '\n') break;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return n > 0 ? 0 : -1;
}

/* Map a reply line to a grab result: 0 = OK, 1 = OK DEGRADED, -1 = ERR/other. */
static int classify_reply(const char *line) {
    if (strcmp(line, "OK") == 0) return 0;
    if (strncmp(line, "OK DEGRADED", 11) == 0 &&
        (line[11] == '\0' || line[11] == ' ')) {
        return 1;
    }
    return -1;
}

int tr_input_guard_grab(tr_input_guard_t *g, const char *socket_path) {
    if (g == NULL || socket_path == NULL) return -1;

    /* Never leak an fd from a previous grab; a caller that re-grabs gets a
       fresh connection. */
    if (g->fd >= 0) {
        close(g->fd);
        g->fd = -1;
    }
    set_last_reply("");

    const size_t pathlen = strlen(socket_path);
    if (pathlen >= sizeof(((struct sockaddr_un *)0)->sun_path)) return -1;

    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, socket_path, pathlen + 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    if (write_all(fd, "GRAB\n", 5) != 0) {
        close(fd);
        return -1;
    }

    char line[TR_INPUT_GUARD_REPLY_CAP];
    if (read_line(fd, line, sizeof(line)) != 0) {
        close(fd);
        return -1;
    }
    set_last_reply(line);

    const int rc = classify_reply(line);
    if (rc < 0) {
        close(fd);
        return -1;
    }

    /* Hold the connection open: the guard keeps the physical grab for as long
       as this peer stays connected, and releases it on our EOF. */
    g->fd = fd;
    return rc;
}

void tr_input_guard_release(tr_input_guard_t *g) {
    if (g == NULL || g->fd < 0) return;

    if (write_all(g->fd, "RELEASE\n", 8) == 0) {
        char line[TR_INPUT_GUARD_REPLY_CAP];
        if (read_line(g->fd, line, sizeof(line)) == 0) set_last_reply(line);
    }

    close(g->fd);
    g->fd = -1;
}

const char *tr_input_guard_last_reply(const tr_input_guard_t *g) {
    (void)g;
    return g_last_reply;
}
