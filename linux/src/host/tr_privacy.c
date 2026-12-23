/* Physical-display privacy controller: moves a physical monitor's workspaces
   onto a headless output while a remote session is active, and restores them
   afterwards. See tr_privacy.h for the contract. */
#include "tr_privacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Workspace snapshot buffer for activation/sweep. Deliberately larger than
   TR_PRIVACY_MAX_MOVED so the move-record overflow path below is reachable and
   tested rather than dead code. */
#define TR_PRIVACY_MAX_WS 128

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

/* Move every workspace this activation recorded back to where it came from,
   undoing any block renumber. Returns the number of moves that failed. */
static int undo_moves(tr_privacy_t *p) {
    if (!p->ops || !p->ops->move_workspace) return 0;
    int fails = 0;
    for (int i = 0; i < p->moved_n; ++i) {
        int id = p->moved[i].ws;
        if (p->ops->move_workspace(id, p->moved[i].from) != 0) {
            fails++;
            continue;
        }
        if (id != p->moved[i].orig_id && p->ops->change_workspace_id) {
            (void)p->ops->change_workspace_id(id, p->moved[i].orig_id);
        }
    }
    p->moved_n = 0;
    return fails;
}

/* True when `name` is a headless output: the privacy output, or any monitor the
   compositor reports as headless (e.g. the host's own capture headless). Used to
   avoid moving workspaces that already live on a virtual output. */
static bool monitor_is_headless(const tr_hypr_mon_t *mons, int mn, const char *name) {
    if (!name || !name[0]) return false;
    if (strcmp(name, TR_PRIVACY_HEADLESS_NAME) == 0) return true;
    for (int i = 0; i < mn; ++i) {
        if (mons[i].headless && strcmp(mons[i].name, name) == 0) return true;
    }
    return false;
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

/* Fill out with the monitor named exactly `want`, skipping `exclude`. Recovery
   prefers this so a stranded privacy output is targeted precisely. */
static bool find_monitor_named(tr_privacy_t *p, const char *want, const char *exclude,
                               char *out, size_t cap) {
    if (!p->ops || !p->ops->list_monitors || !want || !want[0]) return false;
    tr_hypr_mon_t mons[64];
    int n = p->ops->list_monitors(mons, 64);
    for (int i = 0; i < n; ++i) {
        if (strcmp(mons[i].name, want) != 0) continue;
        if (exclude && exclude[0] && strcmp(mons[i].name, exclude) == 0) continue;
        snprintf(out, cap, "%s", mons[i].name);
        return true;
    }
    return false;
}

/* Move every workspace currently on `headless` back to its recorded monitor
   (fallback when unknown). Shared by deactivate and recover. Returns the number
   of workspaces that could not be moved back (so the caller can refuse to
   destroy an output that still holds user work). */
static int sweep_off_headless(tr_privacy_t *p, const char *headless, const char *fallback) {
    if (!headless || !headless[0]) return 0;
    if (!p->ops || !p->ops->list_workspaces || !p->ops->move_workspace) return 0;
    tr_hypr_ws_t ws[TR_PRIVACY_MAX_WS];
    int wn = p->ops->list_workspaces(ws, TR_PRIVACY_MAX_WS);
    if (wn <= 0) return 0;
    int fails = 0;
    for (int i = 0; i < wn; ++i) {
        if (strcmp(ws[i].monitor, headless) != 0) continue;
        const char *dest = fallback;
        int orig = 0;
        for (int j = 0; j < p->moved_n; ++j) {
            if (p->moved[j].ws == ws[i].id) {
                dest = p->moved[j].from;
                orig = p->moved[j].orig_id;
                break;
            }
        }
        if (dest && p->ops->move_workspace(ws[i].id, dest) == 0) {
            /* Undo the block renumber so the workspace returns under its old id. */
            if (orig != 0 && orig != ws[i].id && p->ops->change_workspace_id) {
                (void)p->ops->change_workspace_id(ws[i].id, orig);
            }
            continue;
        }
        fails++;
    }
    return fails;
}

/* Release the physical-input grab if the guard op is bound. Idempotent: the
   real op tolerates a release when nothing is grabbed, so it is safe to call on
   every teardown and rollback path even when this activation never blocked. */
static void unblock_if_bound(tr_privacy_t *p) {
    if (p->ops && p->ops->unblock_input) p->ops->unblock_input();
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
    bool created = false;
    if (p->ops->ensure_headless(TR_PRIVACY_HEADLESS_NAME, target->width, target->height, fps,
                                scale, headless, sizeof(headless), &created) != 0) {
        set_warn(warn, warn_cap, "could not create headless output");
        return -1;
    }
    snprintf(p->headless, sizeof(p->headless), "%s", headless);
    snprintf(p->target, sizeof(p->target), "%s", monitor);
    p->moved_n = 0;
    p->headless_created = created;

    tr_hypr_ws_t ws[TR_PRIVACY_MAX_WS];
    int wn = p->ops->list_workspaces(ws, TR_PRIVACY_MAX_WS);
    if (wn < 0) {
        unblock_if_bound(p);
        if (created && p->ops->remove_headless) p->ops->remove_headless(p->headless);
        p->headless[0] = '\0';
        p->headless_created = false;
        p->target[0] = '\0';
        set_warn(warn, warn_cap, "could not list workspaces");
        return -1;
    }

    /* Omarchy gives every monitor a block of ten workspace ids and keys Super+N
       on the focused monitor's block. The headless already owns a block (from
       the workspace Omarchy placed on it); learn it so moved workspaces can be
       adopted into that block, otherwise Super+N would never reach them. */
    p->headless_block = 0;
    if (p->ops->change_workspace_id) {
        for (int i = 0; i < wn; ++i) {
            if (ws[i].id > 0 && strcmp(ws[i].monitor, p->headless) == 0) {
                p->headless_block = (ws[i].id - 1) / 10;
                break;
            }
        }
    }

    /* The workspace the target monitor is showing, so the client resumes it. */
    int active_ws = 0;
    if (p->ops->active_workspace_id) {
        (void)p->ops->active_workspace_id(monitor, &active_ws);
    }

    /* Move workspaces off *every* non-headless monitor, not just the target, so
       no physical output keeps showing live work. Ids are kept for now: the
       headless's own (empty) placeholder still owns the first slot of its block,
       so a moved workspace cannot be renumbered into that block until the
       placeholder is released — which happens once we focus the user's
       workspace on the headless. Each move records its origin and original id
       for an exact restore. */
    for (int i = 0; i < wn; ++i) {
        if (strcmp(ws[i].monitor, p->headless) == 0) continue; /* already on ours */
        if (monitor_is_headless(mons, mn, ws[i].monitor)) continue; /* another headless */
        if (p->moved_n >= TR_PRIVACY_MAX_MOVED ||
            p->ops->move_workspace(ws[i].id, p->headless) != 0) {
            undo_moves(p);
            unblock_if_bound(p);
            if (created && p->ops->remove_headless) p->ops->remove_headless(p->headless);
            p->headless[0] = '\0';
            p->headless_created = false;
            p->target[0] = '\0';
            p->headless_block = 0;
            set_warn(warn, warn_cap, "could not move a workspace to the headless output");
            return -1;
        }
        p->moved[p->moved_n].ws = ws[i].id;
        p->moved[p->moved_n].orig_id = ws[i].id;
        snprintf(p->moved[p->moved_n].from, sizeof(p->moved[0].from), "%s", ws[i].monitor);
        p->moved_n++;
    }

    /* Focus the workspace the user was on, on the headless, so the streamed
       output resumes their work (and the headless's empty placeholder is
       released). Then adopt every moved workspace into the headless block so the
       client's Super+N reaches it. */
    if (active_ws > 0 && p->ops->focus_workspace) {
        (void)p->ops->focus_workspace(active_ws);
    }
    if (p->headless_block > 0 && p->ops->change_workspace_id) {
        for (int i = 0; i < p->moved_n; ++i) {
            int orig = p->moved[i].orig_id;
            int slot = (orig - 1) % 10;
            if (slot < 0) slot += 10;
            int target = p->headless_block * 10 + slot + 1;
            if (target != orig && p->ops->change_workspace_id(orig, target) == 0) {
                p->moved[i].ws = target;
            }
        }
    }

    if (p->ops->draw_surface) {
        /* Best-effort: a failed cover must not fail activation. */
        (void)p->ops->draw_surface(monitor);
    }

    /* Grab the physical keyboard/pointer last, once the desktop is fully hidden
       (workspaces moved/adopted and focused). A guard that is unavailable (-1)
       or only partially grabbed (1) is warn-and-continue: the desktop is still
       hidden, so activation stays successful. */
    if (p->ops->block_input) {
        int brc = p->ops->block_input();
        if (brc != 0) {
            set_warn(warn, warn_cap,
                     brc < 0 ? "physical input guard unavailable; console input not blocked"
                             : "physical input guard degraded; some console input may reach the desktop");
        }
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

int tr_privacy_deactivate(tr_privacy_t *p) {
    if (!p || !p->active || !p->ops) return 0;
    const char *fallback = p->target[0] ? p->target : NULL;

    int fails = sweep_off_headless(p, p->headless, fallback);
    int rc = 0;
    if (fails > 0) {
        /* Do not destroy the output: user work still sits on it. Leave it for a
           later recovery and report the failure to the caller. */
        rc = -1;
    } else if (p->headless_created && p->ops->remove_headless && p->headless[0]) {
        if (p->ops->remove_headless(p->headless) != 0) rc = -1;
    }

    if (p->ops->clear_surface) p->ops->clear_surface();
    unblock_if_bound(p);
    p->active = false;
    p->moved_n = 0;
    p->headless[0] = '\0';
    p->headless_created = false;
    p->target[0] = '\0';
    p->headless_block = 0;
    return rc;
}

int tr_privacy_recover(tr_privacy_t *p, const char *exclude_name) {
    if (!p || !p->ops) return 0;

    char headless[64];
    snprintf(headless, sizeof(headless), "%s", p->headless);
    bool ours = p->headless_created; /* in-memory ownership; false after a restart */
    if (!headless[0]) {
        if (find_monitor_named(p, TR_PRIVACY_HEADLESS_NAME, exclude_name, headless,
                               sizeof(headless))) {
            ours = true; /* the privacy-named output is ours */
        } else if (find_monitor(p, true, exclude_name, headless, sizeof(headless))) {
            ours = true; /* marker present: the stranded output is ours */
        } else {
            if (p->ops->clear_surface) p->ops->clear_surface();
            unblock_if_bound(p);
            p->active = false;
            p->headless_block = 0;
            return 0; /* nothing stranded: safe to clear the marker */
        }
    }

    char fallback[64];
    snprintf(fallback, sizeof(fallback), "%s", p->target);
    if (!fallback[0]) find_monitor(p, false, exclude_name, fallback, sizeof(fallback));

    int fails = sweep_off_headless(p, headless, fallback[0] ? fallback : NULL);
    int rc = 0;
    if (fails > 0) {
        rc = -1; /* leave the output and the marker: a later start retries */
    } else if (ours && p->ops->remove_headless) {
        if (p->ops->remove_headless(headless) != 0) rc = -1;
    }

    if (p->ops->clear_surface) p->ops->clear_surface();
    unblock_if_bound(p);
    p->active = false;
    p->moved_n = 0;
    p->headless[0] = '\0';
    p->headless_created = false;
    p->target[0] = '\0';
    p->headless_block = 0;
    return rc;
}
