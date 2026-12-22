/* Physical-display privacy controller: moves a physical monitor's workspaces
   onto a headless output while a remote session is active, and restores them
   afterwards. See tr_privacy.h for the contract. */
#include "tr_privacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_warn(char *warn, size_t cap, const char *msg) {
    if (warn && cap > 0) {
        snprintf(warn, cap, "%s", msg ? msg : "privacy activation failed");
    }
}

/* Refresh (Hz) from a "<w>x<h>@<refresh>" mode string; 60 when unparsable. */
static int refresh_from_mode(const char *mode) {
    if (!mode) return 60;
    const char *at = strchr(mode, '@');
    if (!at || !at[1]) return 60;
    int r = atoi(at + 1);
    return r > 0 ? r : 60;
}

/* Move every workspace this activation recorded back to where it came from. */
static void undo_moves(tr_privacy_t *p) {
    if (!p->ops || !p->ops->move_workspace) return;
    for (int i = 0; i < p->moved_n; ++i) {
        p->ops->move_workspace(p->moved[i].ws, p->moved[i].from);
    }
    p->moved_n = 0;
}

/* Fill out with the first monitor matching headless (true/false) from the
   monitor list, skipping one named `exclude` (the host's own capture headless,
   which recovery must never remove). Returns true when one was found. */
static bool find_monitor(tr_privacy_t *p, bool headless, const char *exclude, char *out, size_t cap) {
    if (!p->ops || !p->ops->list_monitors) return false;
    tr_hypr_mon_t mons[64];
    int n = p->ops->list_monitors(mons, 64);
    for (int i = 0; i < n; ++i) {
        if (mons[i].headless != headless) continue;
        if (exclude && exclude[0] && strcmp(mons[i].name, exclude) == 0) continue;
        snprintf(out, cap, "%s", mons[i].name);
        return true;
    }
    return false;
}

/* Move every workspace currently on `headless` back to its recorded monitor
   (fallback when unknown). Shared by deactivate and recover. */
static void sweep_off_headless(tr_privacy_t *p, const char *headless, const char *fallback) {
    if (!headless || !headless[0]) return;
    if (!p->ops || !p->ops->list_workspaces || !p->ops->move_workspace) return;
    tr_hypr_ws_t ws[64];
    int wn = p->ops->list_workspaces(ws, 64);
    if (wn <= 0) return;
    for (int i = 0; i < wn; ++i) {
        if (strcmp(ws[i].monitor, headless) != 0) continue;
        const char *dest = fallback;
        for (int j = 0; j < p->moved_n; ++j) {
            if (p->moved[j].ws == ws[i].id) {
                dest = p->moved[j].from;
                break;
            }
        }
        if (dest) p->ops->move_workspace(ws[i].id, dest);
    }
}

void tr_privacy_init(tr_privacy_t *p, const tr_privacy_ops_t *ops) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->ops = ops;
}

bool tr_privacy_is_active(const tr_privacy_t *p) {
    return p && p->active;
}

int tr_privacy_marker_set(const char *path, bool on) {
    if (!path || !path[0]) return -1;
    if (on) {
        FILE *f = fopen(path, "w");
        if (!f) return -1;
        fclose(f);
        return 0;
    }
    if (!tr_privacy_marker_present(path)) return 0; /* already gone */
    return remove(path) == 0 ? 0 : -1;
}

bool tr_privacy_marker_present(const char *path) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    fclose(f);
    return true;
}

const char *tr_privacy_effective_display(const tr_privacy_t *p, const char *requested) {
    if (p && p->active && p->headless[0]) return p->headless;
    return requested;
}

int tr_privacy_activate(tr_privacy_t *p, const char *monitor, char *warn, size_t warn_cap) {
    if (!p || !p->ops) {
        set_warn(warn, warn_cap, "privacy controller not initialised");
        return -1;
    }
    if (p->active) return 0; /* idempotent */
    if (!p->ops->list_monitors || !p->ops->list_workspaces || !p->ops->ensure_headless ||
        !p->ops->move_workspace) {
        set_warn(warn, warn_cap, "privacy ops unavailable");
        return -1;
    }
    if (!monitor || !monitor[0]) {
        set_warn(warn, warn_cap, "no target monitor");
        return -1;
    }

    tr_hypr_mon_t mons[64];
    int mn = p->ops->list_monitors(mons, 64);
    if (mn < 0) {
        set_warn(warn, warn_cap, "could not list monitors");
        return -1;
    }
    const tr_hypr_mon_t *target = NULL;
    for (int i = 0; i < mn; ++i) {
        if (!mons[i].headless && strcmp(mons[i].name, monitor) == 0) {
            target = &mons[i];
            break;
        }
    }
    if (!target) {
        set_warn(warn, warn_cap, "target monitor not found");
        return -1;
    }

    int fps = refresh_from_mode(target->mode);
    float scale = target->scale_den > 0 ? (float)target->scale_num / (float)target->scale_den
                                        : 1.0f;

    char headless[64] = {0};
    if (p->ops->ensure_headless(target->width, target->height, fps, scale, headless,
                                sizeof(headless)) != 0) {
        set_warn(warn, warn_cap, "could not create headless output");
        return -1;
    }
    snprintf(p->headless, sizeof(p->headless), "%s", headless);
    snprintf(p->target, sizeof(p->target), "%s", monitor);
    p->moved_n = 0;

    tr_hypr_ws_t ws[64];
    int wn = p->ops->list_workspaces(ws, 64);
    if (wn < 0) {
        if (p->ops->remove_headless) p->ops->remove_headless(p->headless);
        p->headless[0] = '\0';
        p->target[0] = '\0';
        set_warn(warn, warn_cap, "could not list workspaces");
        return -1;
    }

    for (int i = 0; i < wn; ++i) {
        if (strcmp(ws[i].monitor, monitor) != 0) continue;
        if (p->moved_n >= TR_PRIVACY_MAX_MOVED ||
            p->ops->move_workspace(ws[i].id, p->headless) != 0) {
            undo_moves(p);
            if (p->ops->remove_headless) p->ops->remove_headless(p->headless);
            p->headless[0] = '\0';
            p->target[0] = '\0';
            set_warn(warn, warn_cap, "could not move a workspace to the headless output");
            return -1;
        }
        p->moved[p->moved_n].ws = ws[i].id;
        snprintf(p->moved[p->moved_n].from, sizeof(p->moved[0].from), "%s", monitor);
        p->moved_n++;
    }

    if (p->ops->draw_surface) {
        /* Best-effort: a failed cover must not fail activation. */
        (void)p->ops->draw_surface(monitor);
    }
    p->active = true;
    return 0;
}

int tr_privacy_activate_default(tr_privacy_t *p, char *warn, size_t warn_cap) {
    if (!p || !p->ops) {
        set_warn(warn, warn_cap, "privacy controller not initialised");
        return -1;
    }
    if (p->active) return 0; /* idempotent */
    if (!p->ops->list_monitors) {
        set_warn(warn, warn_cap, "privacy ops unavailable");
        return -1;
    }

    tr_hypr_mon_t mons[64];
    int mn = p->ops->list_monitors(mons, 64);
    if (mn < 0) {
        set_warn(warn, warn_cap, "could not list monitors");
        return -1;
    }
    for (int i = 0; i < mn; ++i) {
        if (!mons[i].headless) {
            return tr_privacy_activate(p, mons[i].name, warn, warn_cap);
        }
    }
    set_warn(warn, warn_cap, "no physical monitor available");
    return -1;
}

void tr_privacy_deactivate(tr_privacy_t *p) {
    if (!p || !p->active || !p->ops) return;
    const char *fallback = p->target[0] ? p->target : NULL;

    sweep_off_headless(p, p->headless, fallback);
    if (p->ops->remove_headless && p->headless[0]) {
        p->ops->remove_headless(p->headless);
    }

    if (p->ops->clear_surface) p->ops->clear_surface();
    p->active = false;
    p->moved_n = 0;
    p->headless[0] = '\0';
    p->target[0] = '\0';
}

void tr_privacy_recover(tr_privacy_t *p, const char *exclude_name) {
    if (!p || !p->ops) return;

    char headless[64];
    snprintf(headless, sizeof(headless), "%s", p->headless);
    if (!headless[0] && !find_monitor(p, true, exclude_name, headless, sizeof(headless))) {
        if (p->ops->clear_surface) p->ops->clear_surface();
        p->active = false;
        return; /* no headless output to recover from */
    }

    char fallback[64];
    snprintf(fallback, sizeof(fallback), "%s", p->target);
    if (!fallback[0]) find_monitor(p, false, exclude_name, fallback, sizeof(fallback));

    sweep_off_headless(p, headless, fallback[0] ? fallback : NULL);
    if (p->ops->remove_headless) p->ops->remove_headless(headless);

    if (p->ops->clear_surface) p->ops->clear_surface();
    p->active = false;
    p->moved_n = 0;
    p->headless[0] = '\0';
    p->target[0] = '\0';
}
