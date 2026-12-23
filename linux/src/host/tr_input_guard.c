#include "host/tr_input_guard.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* Largest reply line the guard protocol can produce (matches
   TR_GUARD_REPLY_CAP in tr_guard_server.h). */
#define TR_INPUT_GUARD_REPLY_CAP 512

/* How long a reply read may block before it is abandoned. The guard is a
   warn-and-continue dependency on a security-relevant path, so a guard that
   accepts the connection but never answers must never hang the caller. */
#define TR_INPUT_GUARD_DEFAULT_TIMEOUT_MS 5000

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

/* Reply-read timeout in milliseconds, from TAILREMOTE_GUARD_TIMEOUT_MS
   (default 5000). A missing, non-numeric or non-positive value falls back to
   the default so a bad environment can never disable the bound. */
static int reply_timeout_ms(void) {
    const char *env = getenv("TAILREMOTE_GUARD_TIMEOUT_MS");
    if (env == NULL || *env == '\0') return TR_INPUT_GUARD_DEFAULT_TIMEOUT_MS;
    char *end = NULL;
    const long v = strtol(env, &end, 10);
    if (end == env || *end != '\0' || v <= 0) return TR_INPUT_GUARD_DEFAULT_TIMEOUT_MS;
    return v > INT_MAX ? INT_MAX : (int)v;
}

static long monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Read up to one newline-terminated line into out (bounded), waiting at most
   `timeout` ms in total so a silent guard cannot block the caller. Byte-wise
   so a line split across several reads is reassembled; poll-guarded so the
   deadline is enforced before each read. Strips the trailing newline and CR.
   Returns 0 on success, -1 on timeout/error/EOF-without-data. */
static int read_line(int fd, char *out, size_t cap, int timeout) {
    size_t n = 0;
    const long deadline = monotonic_ms() + timeout;
    while (n + 1 < cap) {
        const long remaining = deadline - monotonic_ms();
        if (remaining <= 0) return -1; /* timed out */

        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        const int pr = poll(&pfd, 1, (int)remaining);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) return -1; /* timed out */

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
    if (read_line(fd, line, sizeof(line), reply_timeout_ms()) != 0) {
        /* No reply within the bound: fail the grab and never hold the fd. */
        set_last_reply("ERR timeout");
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
        if (read_line(g->fd, line, sizeof(line), reply_timeout_ms()) == 0) {
            set_last_reply(line);
        }
    }

    /* Always close, even when the guard never answered: teardown must not
       hang on a silent guard. The guard releases the grab on our EOF. */
    close(g->fd);
    g->fd = -1;
}

const char *tr_input_guard_last_reply(const tr_input_guard_t *g) {
    (void)g;
    return g_last_reply;
}
