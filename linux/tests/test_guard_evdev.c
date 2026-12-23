/* Contract tests for the guard evdev device predicate and grab backend.

   The pure predicate is asserted directly; the backend is driven by an
   in-file fake ops vtable so grab/ungrab is exercised without root and
   without touching real input devices. */
#include "guard/tr_guard_evdev.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ---- fake evdev surface --------------------------------------------------- */

#define FAKE_MAX 8

static const char *g_path[FAKE_MAX];
static const char *g_name[FAKE_MAX];
static unsigned short g_bus[FAKE_MAX];
static bool g_keys[FAKE_MAX];
static bool g_pointer[FAKE_MAX];
static bool g_sysbtn[FAKE_MAX];
static int g_grab_rc[FAKE_MAX];
static int g_node_n;
static int g_open_n;
static int g_open_by_node[FAKE_MAX];
static int g_close_n;
static const char *g_hotplug_path[FAKE_MAX];
static int g_hotplug_n;

static void fake_reset(void) {
    g_node_n = g_open_n = g_close_n = 0;
    g_hotplug_n = 0;
    memset(g_open_by_node, 0, sizeof(g_open_by_node));
    memset(g_hotplug_path, 0, sizeof(g_hotplug_path));
    memset(g_path, 0, sizeof(g_path));
    memset(g_name, 0, sizeof(g_name));
    memset(g_bus, 0, sizeof(g_bus));
    memset(g_keys, 0, sizeof(g_keys));
    memset(g_pointer, 0, sizeof(g_pointer));
    memset(g_sysbtn, 0, sizeof(g_sysbtn));
    memset(g_grab_rc, 0, sizeof(g_grab_rc));
}

/* Declare node index i (nodes are exposed in index order). */
static void fake_node(int i, const char *path, const char *name, unsigned short bus,
                      bool keys, bool pointer, bool sysbtn, int grab_rc) {
    g_path[i] = path;
    g_name[i] = name;
    g_bus[i] = bus;
    g_keys[i] = keys;
    g_pointer[i] = pointer;
    g_sysbtn[i] = sysbtn;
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
    /* Production describe cannot know the devnode and leaves out->path empty;
       the fake mirrors that so path-fallback bugs are not masked. */
    snprintf(out->name, sizeof(out->name), "%s", g_name[i]);
    out->bus = g_bus[i];
    out->has_keys = g_keys[i];
    out->has_pointer = g_pointer[i];
    out->is_system_button = g_sysbtn[i];
    return true;
}

static int fake_grab(int fd) {
    const int i = fd - 100;
    return (i >= 0 && i < g_node_n) ? g_grab_rc[i] : -1;
}

static void fake_close_node(int fd) {
    (void)fd;
    g_close_n++;
}

/* Hotplug source: nodes that appeared since the last drain. Consuming the list
   clears it, mirroring how draining the real netlink socket clears its
   readability. */
static int fake_list_hotplug(char paths[][TR_GUARD_DEV_PATH_CAP], int cap) {
    int n = g_hotplug_n < cap ? g_hotplug_n : cap;
    for (int i = 0; i < n; i++) {
        strncpy(paths[i], g_hotplug_path[i], TR_GUARD_DEV_PATH_CAP - 1);
        paths[i][TR_GUARD_DEV_PATH_CAP - 1] = '\0';
    }
    g_hotplug_n = 0;
    return n;
}

static const tr_guard_evdev_ops_t k_fake_ops = {
    .list_nodes = fake_list_nodes,
    .open_node = fake_open_node,
    .describe = fake_describe,
    .grab = fake_grab,
    .close_node = fake_close_node,
    .list_hotplug = fake_list_hotplug,
};

/* ---- predicate ------------------------------------------------------------ */

static void test_predicate(void) {
    tr_guard_device_t d;

    /* virtual (uinput) bus is never grabbable */
    memset(&d, 0, sizeof(d));
    d.bus = 0x06;
    d.has_keys = true;
    assert(!tr_guard_device_is_grabbable(&d));

    /* power/sleep buttons are never grabbable */
    memset(&d, 0, sizeof(d));
    d.bus = 0x03;
    d.has_keys = true;
    d.is_system_button = true;
    assert(!tr_guard_device_is_grabbable(&d));

    /* a real keyboard is grabbable */
    memset(&d, 0, sizeof(d));
    d.bus = 0x03;
    d.has_keys = true;
    assert(tr_guard_device_is_grabbable(&d));

    /* a pointer-only node is grabbable */
    memset(&d, 0, sizeof(d));
    d.bus = 0x03;
    d.has_pointer = true;
    assert(tr_guard_device_is_grabbable(&d));

    /* a node with neither keys nor pointer is not grabbable */
    memset(&d, 0, sizeof(d));
    d.bus = 0x03;
    assert(!tr_guard_device_is_grabbable(&d));

    assert(!tr_guard_device_is_grabbable(NULL));
}

/* ---- grab backend via the fake ops ---------------------------------------- */

static void test_grab_all_success(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, false, 0);
    fake_node(2, "/dev/input/event2", "uinput-virtual", 0x06, true, true, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    assert(tr_guard_evdev_grab_all(ev) == 2); /* key + pointer, virtual skipped */
    assert(tr_guard_evdev_grabbed(ev));
    assert(tr_guard_evdev_last_error(ev)[0] == '\0');
    assert(g_open_n == 3);  /* every node was opened for inspection */
    assert(g_close_n == 1); /* only the virtual node was closed (rejected) */

    /* a second grab is a safe no-op: the grabbed nodes are not reopened */
    assert(tr_guard_evdev_grab_all(ev) == 2);
    assert(g_open_by_node[0] == 1);
    assert(g_open_by_node[1] == 1);

    tr_guard_evdev_ungrab(ev);
    assert(!tr_guard_evdev_grabbed(ev));

    tr_guard_evdev_free(ev);
}

static void test_grab_all_all_refused(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, -1);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, false, -1);
    fake_node(2, "/dev/input/event2", "uinput-virtual", 0x06, true, true, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    assert(tr_guard_evdev_grab_all(ev) == -1); /* none grabbed */
    assert(!tr_guard_evdev_grabbed(ev));
    assert(tr_guard_evdev_last_error(ev)[0] != '\0'); /* refused nodes named */

    tr_guard_evdev_free(ev);
}

static void test_grab_partial(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, false, 0);
    fake_node(2, "/dev/input/event2", "busyboard", 0x03, true, false, false, -1);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    assert(tr_guard_evdev_grab_all(ev) == 2); /* partial: two of three */
    assert(tr_guard_evdev_grabbed(ev));
    assert(strstr(tr_guard_evdev_last_error(ev), "busyboard") != NULL);
    assert(strstr(tr_guard_evdev_last_error(ev), "kbd") == NULL);

    tr_guard_evdev_ungrab(ev);
    tr_guard_evdev_free(ev);
}

static void test_refusal_label_is_never_empty(void) {
    /* A grabbable but nameless node that refuses its grab must still be named
       in last_error via its devnode path (finding: empty refusal label). */
    fake_reset();
    fake_node(0, "/dev/input/event0", "", 0x03, true, false, false, -1);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    assert(tr_guard_evdev_grab_all(ev) == -1);
    assert(!tr_guard_evdev_grabbed(ev));
    assert(tr_guard_evdev_last_error(ev)[0] != '\0');
    assert(strstr(tr_guard_evdev_last_error(ev), "/dev/input/event0") != NULL);

    tr_guard_evdev_free(ev);
}

static void test_grab_new_records_refusals(void) {
    /* Hotplug must be as loud as grab_all: a refused or unopenable device is
       named, while an ungrabbable (virtual) device is filtered and not named. */
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);
    assert(tr_guard_evdev_grab_all(ev) == 1);
    assert(tr_guard_evdev_last_error(ev)[0] == '\0');

    /* Three devices appear: a refused keyboard, an unopenable node, and a
       virtual pointer that must be ignored. */
    fake_node(1, "/dev/input/event1", "hotplug-kbd", 0x03, true, false, false, -1);
    fake_node(2, "/dev/input/event2", "uinput-remote", 0x06, true, true, false, 0);
    g_hotplug_path[0] = "/dev/input/event1"; /* refused */
    g_hotplug_path[1] = "/dev/input/event9"; /* never registered: open fails */
    g_hotplug_path[2] = "/dev/input/event2"; /* virtual: filtered */
    g_hotplug_n = 3;

    tr_guard_evdev_grab_new(ev);

    const char *err = tr_guard_evdev_last_error(ev);
    assert(strstr(err, "hotplug-kbd") != NULL);          /* refused, named */
    assert(strstr(err, "/dev/input/event9") != NULL);    /* unopenable, named */
    assert(strstr(err, "uinput-remote") == NULL);        /* filtered, silent */
    /* Refused names are comma-joined so the wire DEGRADED list is unambiguous
       even when a device name contains spaces. */
    assert(strstr(err, "hotplug-kbd,/dev/input/event9") != NULL);
    assert(tr_guard_evdev_grabbed(ev));                  /* original grab kept */

    tr_guard_evdev_ungrab(ev);
    tr_guard_evdev_free(ev);
}

/* A refused hotplug device must be surfaced on stderr, not only recorded in
   last_error: while the host holds the connection a partial block is otherwise
   invisible in the journal. */
static void test_grab_new_logs_refusal(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);
    assert(tr_guard_evdev_grab_all(ev) == 1);

    fake_node(1, "/dev/input/event1", "hotplug-kbd", 0x03, true, false, false, -1);
    g_hotplug_path[0] = "/dev/input/event1"; /* refused */
    g_hotplug_n = 1;

    /* Redirect stderr to a temp file and capture what the guard logs. */
    FILE *cap = tmpfile();
    assert(cap != NULL);
    const int saved = dup(fileno(stderr));
    assert(saved >= 0);
    assert(dup2(fileno(cap), fileno(stderr)) >= 0);

    tr_guard_evdev_grab_new(ev);

    fflush(stderr);
    assert(dup2(saved, fileno(stderr)) >= 0);
    close(saved);

    rewind(cap);
    char buf[256];
    size_t rn = fread(buf, 1, sizeof(buf) - 1, cap);
    buf[rn] = '\0';
    fclose(cap);

    assert(strstr(buf, "tailremote-guard: refused hotplug device /dev/input/event1") != NULL);

    tr_guard_evdev_ungrab(ev);
    tr_guard_evdev_free(ev);
}

static void test_grab_new_drains_while_released(void) {
    /* Regression: the guard's serve loop polls the hotplug fd unconditionally,
       so grab_new must drain it even while no grab is held — otherwise the
       level-triggered netlink fd stays readable and the loop spins (~100% CPU).
       Draining must NOT open or grab anything while released. */
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);

    /* A device is hotplugged while nothing is grabbed. It is not registered as
       a node yet, so any attempt to open it would fail loudly if made. */
    g_hotplug_path[0] = "/dev/input/event1";
    g_hotplug_n = 1;

    tr_guard_evdev_grab_new(ev);
    assert(g_hotplug_n == 0);              /* source drained */
    assert(g_open_n == 0);                 /* nothing opened while released */
    assert(!tr_guard_evdev_grabbed(ev));   /* and nothing grabbed */

    /* Now hold a grab. */
    assert(tr_guard_evdev_grab_all(ev) == 1);
    assert(tr_guard_evdev_grabbed(ev));

    /* A new device appears and is registered; the held connection must pick it
       up on the next hotplug drain. */
    fake_node(1, "/dev/input/event1", "hotplug-kbd", 0x03, true, false, false, 0);
    g_hotplug_path[0] = "/dev/input/event1";
    g_hotplug_n = 1;

    tr_guard_evdev_grab_new(ev);
    assert(g_hotplug_n == 0);              /* source drained */
    assert(g_open_by_node[1] == 1);        /* newly seen device opened... */
    assert(tr_guard_evdev_grabbed(ev));    /* ...and the grab is still held */

    tr_guard_evdev_ungrab(ev);
    assert(!tr_guard_evdev_grabbed(ev));
    tr_guard_evdev_free(ev);
}

static void test_ungrab(void) {
    fake_reset();
    fake_node(0, "/dev/input/event0", "kbd", 0x03, true, false, false, 0);
    fake_node(1, "/dev/input/event1", "mouse", 0x03, false, true, false, 0);

    tr_guard_evdev_t *ev = tr_guard_evdev_new(&k_fake_ops);
    assert(ev != NULL);
    assert(tr_guard_evdev_grab_all(ev) == 2);
    assert(tr_guard_evdev_grabbed(ev));

    tr_guard_evdev_ungrab(ev);
    assert(!tr_guard_evdev_grabbed(ev));
    assert(g_close_n == 2);

    /* ungrab while already released is a safe no-op */
    tr_guard_evdev_ungrab(ev);
    assert(!tr_guard_evdev_grabbed(ev));
    assert(g_close_n == 2);

    tr_guard_evdev_free(ev);
}

int main(void) {
    test_predicate();
    test_grab_all_success();
    test_grab_all_all_refused();
    test_grab_partial();
    test_refusal_label_is_never_empty();
    test_grab_new_records_refusals();
    test_grab_new_logs_refusal();
    test_grab_new_drains_while_released();
    test_ungrab();

    puts("test_guard_evdev: all passed");
    return 0;
}
