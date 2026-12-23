#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Evdev device predicate and EVIOCGRAB backend for the privileged
   tailremote-guard service.

   The guard only isolates real physical keyboards and pointers: virtual
   (uinput) devices, power/sleep buttons and pure-event nodes are left alone.
   `tr_guard_evdev_ops_t` is the injectable device surface so grab/ungrab can be
   tested without root; passing NULL to `tr_guard_evdev_new` selects the real
   evdev/udev backend. */

#define TR_GUARD_DEV_PATH_CAP 64
#define TR_GUARD_DEV_NAME_CAP 128

/* Snapshot of one input device, as reported by evdev ioctls. */
typedef struct {
    char path[TR_GUARD_DEV_PATH_CAP];
    char name[TR_GUARD_DEV_NAME_CAP];
    unsigned short bus;
    bool has_keys;
    bool has_pointer;
    bool is_system_button;
} tr_guard_device_t;

/* Pure predicate: true only for a real physical keyboard or pointer. Excludes
   virtual (uinput) devices (bus 0x06), power/sleep buttons and nodes that
   advertise neither keys nor a pointer. */
bool tr_guard_device_is_grabbable(const tr_guard_device_t *d);

typedef struct tr_guard_evdev tr_guard_evdev_t;

/* Injectable evdev surface. */
typedef struct {
    /* Fill paths[0..cap) with candidate devnodes and return their count. */
    int (*list_nodes)(char paths[][TR_GUARD_DEV_PATH_CAP], int cap);
    /* Open a devnode for grabbing; return a fd, or -1. */
    int (*open_node)(const char *path);
    /* Describe an open fd; false when the fd is unusable. */
    bool (*describe)(int fd, tr_guard_device_t *out);
    /* Take EVIOCGRAB on an open fd; 0 on success, -1 on refusal (EBUSY...). */
    int (*grab)(int fd);
    /* Release any grab and close the fd. */
    void (*close_node)(int fd);
    /* Optional hotplug source for tests: fill paths[0..cap) with newly added
       devnodes and return their count. The production backend leaves this NULL
       and drains the udev netlink monitor instead. */
    int (*list_hotplug)(char paths[][TR_GUARD_DEV_PATH_CAP], int cap);
} tr_guard_evdev_ops_t;

/* Allocate a backend. ops == NULL uses the production evdev/udev surface. */
tr_guard_evdev_t *tr_guard_evdev_new(const tr_guard_evdev_ops_t *ops);
void tr_guard_evdev_free(tr_guard_evdev_t *ev);

/* Grab every grabbable node, attempting all of them even if some refuse.
   Returns the number grabbed, or -1 when none could be grabbed. A partial
   result is not an error: last_error() names the refused nodes. A second call
   while already grabbed is a safe no-op. */
int tr_guard_evdev_grab_all(tr_guard_evdev_t *ev);

/* Release every grabbed node. Safe to call when already released. */
void tr_guard_evdev_ungrab(tr_guard_evdev_t *ev);

/* True while at least one device is grabbed. */
bool tr_guard_evdev_grabbed(const tr_guard_evdev_t *ev);

/* Non-blocking udev netlink monitor fd for the poll loop, or -1. */
int tr_guard_evdev_hotplug_fd(const tr_guard_evdev_t *ev);

/* Drain pending hotplug events. The drain is unconditional (a level-triggered
   hotplug fd must be cleared even while not grabbed); newly attached physical
   devices are opened and grabbed only while a grab is held. */
void tr_guard_evdev_grab_new(tr_guard_evdev_t *ev);

/* Human-readable reason for the last partial/failed grab: the comma-separated
   names of refused nodes, or an empty string. Never NULL. */
const char *tr_guard_evdev_last_error(const tr_guard_evdev_t *ev);

#ifdef __cplusplus
}
#endif
