#include "guard/tr_guard_evdev.h"

#include <dirent.h>
#include <fcntl.h>
#include <libudev.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define TR_GUARD_MAX_DEVICES 64
#define TR_GUARD_LAST_ERROR_CAP 256
#define TR_GUARD_BUS_VIRTUAL 0x06

/* ---- pure predicate ------------------------------------------------------- */

bool tr_guard_device_is_grabbable(const tr_guard_device_t *d) {
    if (d == NULL) return false;
    if (d->bus == TR_GUARD_BUS_VIRTUAL) return false; /* uinput / virtual */
    if (d->is_system_button) return false;
    return d->has_keys || d->has_pointer;
}

/* ---- production evdev surface --------------------------------------------- */

static bool evdev_bit_is_set(const unsigned char *bits, int bit) {
    return (bits[bit / 8] >> (bit % 8)) & 0x1;
}

static bool evdev_has_event_type(int fd, int type) {
    unsigned char bits[(EV_MAX + 7) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGBIT(0, sizeof(bits)), bits) < 0) return false;
    return evdev_bit_is_set(bits, type);
}

static bool evdev_has_key(int fd, int code) {
    unsigned char bits[(KEY_MAX + 7) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0) return false;
    return evdev_bit_is_set(bits, code);
}

static bool evdev_has_rel(int fd, int code) {
    unsigned char bits[(REL_MAX + 7) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(bits)), bits) < 0) return false;
    return evdev_bit_is_set(bits, code);
}

static bool evdev_has_abs(int fd, int code) {
    unsigned char bits[(ABS_MAX + 7) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(bits)), bits) < 0) return false;
    return evdev_bit_is_set(bits, code);
}

static bool evdev_name_is_system_button(const char *name) {
    return strstr(name, "Power Button") != NULL ||
           strstr(name, "Sleep Button") != NULL ||
           strstr(name, "Video Bus") != NULL ||
           strstr(name, "PC Speaker") != NULL;
}

static int evdev_list_nodes(char paths[][TR_GUARD_DEV_PATH_CAP], int cap) {
    DIR *dir = opendir("/dev/input");
    if (dir == NULL) return 0;
    int n = 0;
    struct dirent *entry;
    while (n < cap && (entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, "event", 5) != 0) continue;
        snprintf(paths[n], TR_GUARD_DEV_PATH_CAP, "/dev/input/%s", entry->d_name);
        n++;
    }
    closedir(dir);
    return n;
}

static int evdev_open_node(const char *path) {
    return open(path, O_RDWR | O_NONBLOCK);
}

static bool evdev_describe(int fd, tr_guard_device_t *out) {
    memset(out, 0, sizeof(*out));

    char name[TR_GUARD_DEV_NAME_CAP];
    memset(name, 0, sizeof(name));
    if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
        snprintf(out->name, sizeof(out->name), "%s", name);
    }

    struct input_id id;
    memset(&id, 0, sizeof(id));
    if (ioctl(fd, EVIOCGID, &id) >= 0) {
        out->bus = id.bustype;
    }

    const bool key_capable = evdev_has_event_type(fd, EV_KEY);
    out->has_keys = key_capable && (evdev_has_key(fd, KEY_A) || evdev_has_key(fd, KEY_Z) ||
                                    evdev_has_key(fd, KEY_ENTER) || evdev_has_key(fd, KEY_SPACE) ||
                                    evdev_has_key(fd, KEY_1));
    out->has_pointer = evdev_has_rel(fd, REL_X) || evdev_has_abs(fd, ABS_X);
    out->is_system_button = evdev_name_is_system_button(out->name);
    return true;
}

static int evdev_grab(int fd) { return ioctl(fd, EVIOCGRAB, 1); }

static void evdev_close_node(int fd) {
    /* Release the grab explicitly, then close; closing alone also releases it,
       but being explicit keeps the release visible and matches the reference. */
    ioctl(fd, EVIOCGRAB, 0);
    close(fd);
}

static const tr_guard_evdev_ops_t k_production_ops = {
    .list_nodes = evdev_list_nodes,
    .open_node = evdev_open_node,
    .describe = evdev_describe,
    .grab = evdev_grab,
    .close_node = evdev_close_node,
};

/* ---- backend -------------------------------------------------------------- */

struct tr_guard_node {
    int fd;
    char path[TR_GUARD_DEV_PATH_CAP];
};

struct tr_guard_evdev {
    const tr_guard_evdev_ops_t *ops;
    struct tr_guard_node nodes[TR_GUARD_MAX_DEVICES];
    int node_count;
    bool grabbed;
    int hotplug_fd;
    struct udev *udev;
    struct udev_monitor *monitor;
    char last_error[TR_GUARD_LAST_ERROR_CAP];
};

static bool ev_is_grabbed_path(const tr_guard_evdev_t *ev, const char *path) {
    for (int i = 0; i < ev->node_count; i++) {
        if (strcmp(ev->nodes[i].path, path) == 0) return true;
    }
    return false;
}

/* Append a refused node to last_error. The device name is preferred; a nameless
   (or undescribed) node falls back to its devnode path so the label is never
   empty. Names are comma-joined: device names commonly contain spaces, so a
   comma is the only unambiguous separator for the wire DEGRADED list. */
static void ev_record_refused(tr_guard_evdev_t *ev, const char *fallback_path,
                              const tr_guard_device_t *dev) {
    const char *label = (dev != NULL && dev->name[0] != '\0') ? dev->name : fallback_path;
    if (label == NULL || label[0] == '\0') label = "unknown";
    const size_t used = strlen(ev->last_error);
    if (used < TR_GUARD_LAST_ERROR_CAP - 1) {
        snprintf(ev->last_error + used, TR_GUARD_LAST_ERROR_CAP - used,
                 "%s%s", used ? "," : "", label);
    }
}

/* Attempt to grab one devnode. Returns true when a node was grabbed. An
   already-grabbed path or an ungrabbable node is skipped; a node that cannot be
   opened or whose grab is refused is named in last_error (never silent). */
static bool ev_try_grab_path(tr_guard_evdev_t *ev, const char *path) {
    if (ev_is_grabbed_path(ev, path)) return false;
    if (ev->node_count >= TR_GUARD_MAX_DEVICES) return false;
    if (ev->ops->open_node == NULL) return false;

    const int fd = ev->ops->open_node(path);
    if (fd < 0) {
        ev_record_refused(ev, path, NULL);
        return false;
    }

    tr_guard_device_t dev;
    memset(&dev, 0, sizeof(dev));
    const bool described = (ev->ops->describe != NULL) && ev->ops->describe(fd, &dev);
    if (!described || !tr_guard_device_is_grabbable(&dev)) {
        if (ev->ops->close_node != NULL) ev->ops->close_node(fd);
        return false;
    }

    if (ev->ops->grab != NULL && ev->ops->grab(fd) == 0) {
        struct tr_guard_node *node = &ev->nodes[ev->node_count++];
        node->fd = fd;
        snprintf(node->path, sizeof(node->path), "%s", path);
        return true;
    }

    if (ev->ops->close_node != NULL) ev->ops->close_node(fd);
    ev_record_refused(ev, path, &dev);
    return false;
}

/* Grab one newly hotplugged path and, when it is refused (open failure or
   EVIOCGRAB refusal), say so on stderr. A device attached mid-session that
   cannot be grabbed must not be silent: a partial block is surfaced in the
   journal. last_error still records the refusal for the wire DEGRADED list. */
static void ev_grab_new_path(tr_guard_evdev_t *ev, const char *path) {
    const size_t before = strlen(ev->last_error);
    ev_try_grab_path(ev, path);
    if (strlen(ev->last_error) > before) {
        fprintf(stderr, "tailremote-guard: refused hotplug device %s\n", path);
    }
}

tr_guard_evdev_t *tr_guard_evdev_new(const tr_guard_evdev_ops_t *ops) {
    tr_guard_evdev_t *ev = calloc(1, sizeof(*ev));
    if (ev == NULL) return NULL;
    ev->ops = (ops != NULL) ? ops : &k_production_ops;
    ev->hotplug_fd = -1;

    ev->udev = udev_new();
    if (ev->udev != NULL) {
        ev->monitor = udev_monitor_new_from_netlink(ev->udev, "udev");
        if (ev->monitor != NULL) {
            udev_monitor_filter_add_match_subsystem_devtype(ev->monitor, "input", NULL);
            udev_monitor_enable_receiving(ev->monitor);
            const int fd = udev_monitor_get_fd(ev->monitor);
            const int flags = fcntl(fd, F_GETFL, 0);
            if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            ev->hotplug_fd = fd;
        }
    }
    return ev;
}

void tr_guard_evdev_free(tr_guard_evdev_t *ev) {
    if (ev == NULL) return;
    tr_guard_evdev_ungrab(ev);
    if (ev->monitor != NULL) udev_monitor_unref(ev->monitor);
    if (ev->udev != NULL) udev_unref(ev->udev);
    free(ev);
}

int tr_guard_evdev_grab_all(tr_guard_evdev_t *ev) {
    if (ev == NULL) return -1;
    ev->last_error[0] = '\0';

    char paths[TR_GUARD_MAX_DEVICES][TR_GUARD_DEV_PATH_CAP];
    const int n = (ev->ops->list_nodes != NULL)
                      ? ev->ops->list_nodes(paths, TR_GUARD_MAX_DEVICES)
                      : 0;

    for (int i = 0; i < n; i++) {
        ev_try_grab_path(ev, paths[i]);
    }

    ev->grabbed = ev->node_count > 0;
    return ev->grabbed ? ev->node_count : -1;
}

void tr_guard_evdev_ungrab(tr_guard_evdev_t *ev) {
    if (ev == NULL) return;
    for (int i = 0; i < ev->node_count; i++) {
        if (ev->ops->close_node != NULL) ev->ops->close_node(ev->nodes[i].fd);
    }
    ev->node_count = 0;
    ev->grabbed = false;
}

bool tr_guard_evdev_grabbed(const tr_guard_evdev_t *ev) {
    return ev != NULL && ev->grabbed;
}

int tr_guard_evdev_hotplug_fd(const tr_guard_evdev_t *ev) {
    return (ev != NULL) ? ev->hotplug_fd : -1;
}

void tr_guard_evdev_grab_new(tr_guard_evdev_t *ev) {
    if (ev == NULL) return;

    /* Always drain the hotplug source so a level-triggered readable fd clears;
       only open/grab newly seen devices while a grab is being held. */

    /* Test seam: a fake surface may drive hotplug directly. */
    if (ev->ops->list_hotplug != NULL) {
        char paths[TR_GUARD_MAX_DEVICES][TR_GUARD_DEV_PATH_CAP];
        const int n = ev->ops->list_hotplug(paths, TR_GUARD_MAX_DEVICES);
        if (ev->grabbed) {
            for (int i = 0; i < n; i++) {
                ev_grab_new_path(ev, paths[i]);
            }
        }
        return;
    }

    if (ev->monitor == NULL) return;

    struct udev_device *device;
    while ((device = udev_monitor_receive_device(ev->monitor)) != NULL) {
        const char *action = udev_device_get_action(device);
        const char *devnode = udev_device_get_devnode(device);
        if (ev->grabbed && action != NULL && devnode != NULL && strcmp(action, "add") == 0) {
            /* Same handling as grab_all, so a refused hotplugged device is named
               in last_error and logged rather than going unblocked unnoticed. */
            ev_grab_new_path(ev, devnode);
        }
        udev_device_unref(device);
    }
}

const char *tr_guard_evdev_last_error(const tr_guard_evdev_t *ev) {
    return (ev != NULL) ? ev->last_error : "";
}
