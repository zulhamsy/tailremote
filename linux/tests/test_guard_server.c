/* Contract tests for the guard command protocol and the connection server.

   The evdev backend is an in-file fake ops vtable (as in test_guard_evdev.c) so
   grab/ungrab is exercised without root or real input devices. The server is
   driven over a socketpair end, which exercises the accept gate, the line read
   loop and — the point of the test — grab release on peer EOF. */
#include "guard/tr_guard_server.h"

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "guard/tr_guard_auth.h"

/* ---- fake evdev surface --------------------------------------------------- */

#define FAKE_MAX 8

static const char *g_path[FAKE_MAX];
static const char *g_name[FAKE_MAX];
static unsigned short g_bus[FAKE_MAX];
static bool g_keys[FAKE_MAX];
static bool g_pointer[FAKE_MAX];
static int g_grab_rc[FAKE_MAX];
static int g_node_n;
static int g_open_n;
static int g_open_by_node[FAKE_MAX];

static void fake_reset(void) {
    g_node_n = g_open_n = 0;
    memset(g_open_by_node, 0, sizeof(g_open_by_node));
    memset(g_path, 0, sizeof(g_path));
    memset(g_name, 0, sizeof(g_name));
    memset(g_bus, 0, sizeof(g_bus));
    memset(g_keys, 0, sizeof(g_keys));
    memset(g_pointer, 0, sizeof(g_pointer));
    memset(g_grab_rc, 0, sizeof(g_grab_rc));
}

static void fake_node(int i, const char *path, const char *name, unsigned short bus,
                      bool keys, bool pointer, int grab_rc) {
    g_path[i] = path;
    g_name[i] = name;
    g_bus[i] = bus;
    g_keys[i] = keys;
    g_pointer[i] = pointer;
    g_grab_rc[i] = grab_rc;
    if (i + 1 > g_node_n) g_node_n = i + 1;
}

static int fake_list_nodes(char paths[][TR_GUARD_DEV_PATH_CAP], int cap) {
    int n = g_node_n < cap ? g_node_n : cap;
    for (int i = 0; i < n; i++) {
        strncpy(paths[i], g_path[i], TR_GUARD_DEV_PATH_CAP - 1);
        paths[i][TR_GUARD_DEV_PATH_CAP - 1] = '\0';
    }
    return n;
}

static int fake_open_node(const char *path) {
    for (int i = 0; i < g_node_n; i++) {
        if (strcmp(path, g_path[i]) == 0) {
            g_open_n++;
            g_open_by_node[i]++;
            return i + 100; /* fake fd derived from node index */
        }
    }
    return -1;
}

static bool fake_describe(int fd, tr_guard_device_t *out) {
    const int i = fd - 100;
    if (i < 0 || i >= g_node_n) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", g_name[i]);
    out->bus = g_bus[i];
    out->has_keys = g_keys[i];
    out->has_pointer = g_pointer[i];
    return true;
}

static int fake_grab(int fd) {
    const int i = fd - 100;
    return (i >= 0 && i < g_node_n) ? g_grab_rc[i] : -1;
}

static void fake_close_node(int fd) { (void)fd; }

static const tr_guard_evdev_ops_t k_fake_ops = {
    .list_nodes = fake_list_nodes,
    .open_node = fake_open_node,
    .describe = fake_describe,
    .grab = fake_grab,
    .close_node = fake_close_node,
};

/* ---- helpers -------------------------------------------------------------- */

/* The gate must accept the local test process; pin the seat uid to our own. */
static uid_t fake_seat_uid(void) { return getuid(); }

static void send_line(int fd, const char *s) {
    assert(write(fd, s, strlen(s)) == (ssize_t)strlen(s));
}

static void read_line(int fd, char *out, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        const ssize_t r = read(fd, &c, 1);
        if (r <= 0) break;
        out[n++] = c;
        if (c == '\n') break;
    }
    out[n] = '\0';
}

/* ---- command protocol ----------------------------------------------------- */

static void test_grab_ok_and_idempotent(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, 0);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    char reply[TR_GUARD_REPLY_CAP];

    assert(tr_guard_command("STATUS\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "RELEASED\n") == 0);

    assert(tr_guard_command("GRAB\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(tr_guard_evdev_grabbed(ev));

    const int opens_after_first = g_open_n;
    assert(opens_after_first > 0);

    /* A second GRAB must be a no-op: the backend is not asked to grab again. */
    assert(tr_guard_command("GRAB\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(tr_guard_evdev_grabbed(ev));
    assert(g_open_n == opens_after_first);
    assert(g_open_by_node[0] == 1);
    assert(g_open_by_node[1] == 1);

    assert(tr_guard_command("STATUS\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "GRABBED\n") == 0);

    tr_guard_evdev_free(ev);
}

static void test_release_ok_and_idempotent(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    char reply[TR_GUARD_REPLY_CAP];

    assert(tr_guard_command("RELEASE\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(!tr_guard_evdev_grabbed(ev));

    assert(tr_guard_command("GRAB\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(tr_guard_evdev_grabbed(ev));

    assert(tr_guard_command("RELEASE\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(!tr_guard_evdev_grabbed(ev));

    assert(tr_guard_command("RELEASE\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "OK\n") == 0);
    assert(!tr_guard_evdev_grabbed(ev));

    assert(tr_guard_command("STATUS\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "RELEASED\n") == 0);

    tr_guard_evdev_free(ev);
}

static void test_unknown_command(void) {
    fake_reset();
    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    char reply[TR_GUARD_REPLY_CAP];
    assert(tr_guard_command("nonsense\n", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "ERR unknown command\n") == 0);

    /* no trailing newline is still a command */
    assert(tr_guard_command("STATUS", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "RELEASED\n") == 0);

    assert(tr_guard_command("", ev, reply, sizeof(reply)) == 0);
    assert(strcmp(reply, "ERR unknown command\n") == 0);

    tr_guard_evdev_free(ev);
}

static void test_all_refused(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, -1);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, -1);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    char reply[TR_GUARD_REPLY_CAP];
    assert(tr_guard_command("GRAB\n", ev, reply, sizeof(reply)) == 0);
    assert(strncmp(reply, "ERR ", 4) == 0);
    assert(!tr_guard_evdev_grabbed(ev));

    tr_guard_evdev_free(ev);
}

static void test_partial_is_degraded(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, 0);
    fake_node(1, "/dev/input/event1", "busyboard", 0x03, true, false, -1);
    fake_node(2, "/dev/input/event2", "busy2", 0x03, false, true, -1);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    char reply[TR_GUARD_REPLY_CAP];
    assert(tr_guard_command("GRAB\n", ev, reply, sizeof(reply)) == 0);
    assert(strncmp(reply, "OK DEGRADED ", 12) == 0);
    /* Refused names are comma-separated on the wire. */
    assert(strstr(reply, "busyboard,busy2") != NULL);
    assert(tr_guard_evdev_grabbed(ev));

    /* STATUS must report the partial block, not a clean GRABBED. */
    assert(tr_guard_command("STATUS\n", ev, reply, sizeof(reply)) == 0);
    assert(strncmp(reply, "DEGRADED ", 9) == 0);
    assert(strstr(reply, "busyboard,busy2") != NULL);

    tr_guard_evdev_free(ev);
}

/* ---- server: EOF release -------------------------------------------------- */

typedef struct {
    int fd;
    tr_guard_evdev_t *ev;
} serve_arg_t;

static void *serve_thread(void *arg) {
    serve_arg_t *a = arg;
    tr_guard_serve(a->fd, a->ev);
    return NULL;
}

static void test_eof_release(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, 0);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    serve_arg_t arg = {.fd = sv[0], .ev = ev};
    pthread_t th;
    assert(pthread_create(&th, NULL, serve_thread, &arg) == 0);

    char reply[TR_GUARD_REPLY_CAP];
    send_line(sv[1], "GRAB\n");
    read_line(sv[1], reply, sizeof(reply));
    assert(strcmp(reply, "OK\n") == 0);
    assert(tr_guard_evdev_grabbed(ev));

    /* The host dies: closing the peer must release the grab. */
    close(sv[1]);
    assert(pthread_join(th, NULL) == 0);
    assert(!tr_guard_evdev_grabbed(ev));

    close(sv[0]);
    tr_guard_evdev_free(ev);
}

/* A rejected caller must not be able to grab anything. */
static uid_t reject_seat_uid(void) { return getuid() + 1; }

static void test_gate_rejects_wrong_caller(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    tr_guard_server_set_active_seat_uid(reject_seat_uid);

    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    serve_arg_t arg = {.fd = sv[0], .ev = ev};
    pthread_t th;
    assert(pthread_create(&th, NULL, serve_thread, &arg) == 0);

    send_line(sv[1], "GRAB\n");
    close(sv[1]);
    assert(pthread_join(th, NULL) == 0);
    /* The gate closed the connection before reading GRAB. */
    assert(!tr_guard_evdev_grabbed(ev));

    close(sv[0]);
    tr_guard_evdev_free(ev);
    tr_guard_server_set_active_seat_uid(NULL);
}

int main(void) {
    tr_guard_server_set_active_seat_uid(fake_seat_uid);

    test_grab_ok_and_idempotent();
    test_release_ok_and_idempotent();
    test_unknown_command();
    test_all_refused();
    test_partial_is_degraded();
    test_eof_release();
    test_gate_rejects_wrong_caller();

    puts("test_guard_server: all passed");
    return 0;
}
