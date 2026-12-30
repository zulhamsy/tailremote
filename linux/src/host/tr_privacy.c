/* Physical-display privacy controller: moves a physical monitor's workspaces
   onto a headless output while a remote session is active, and restores them
   afterwards. See tr_privacy.h for the contract. */
#include "tr_privacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* True when `name` begins with `prefix`. Recovery uses this to discover every
   TAILREMOTE-PRIV* output (the plain name for a single monitor, the numbered
   form otherwise) without ever matching the host's own capture headless
   ("TAILREMOTE") or any unrelated headless. */
static bool has_prefix(const char *name, const char *prefix) {
    if (!name || !prefix) return false;
    size_t n = strlen(prefix);
    return strncmp(name, prefix, n) == 0;
}

/* Find a recorded move matching workspace id `id` on a headless. Prefer an
   exact post-renumber `ws` match; fall back to `orig_id` so a marker written
   before renumbering (or a renumber that failed and kept the old id) still
   restores exactly. */
static bool find_moved(const tr_privacy_t *p, int id, int *out_orig,
                       const char **out_from) {
    for (int j = 0; j < p->moved_n; ++j) {
        if (p->moved[j].ws == id) {
            if (out_orig) *out_orig = p->moved[j].orig_id;
            if (out_from) *out_from = p->moved[j].from;
            return true;
        }
    }
    for (int j = 0; j < p->moved_n; ++j) {
        if (p->moved[j].orig_id == id) {
            if (out_orig) *out_orig = p->moved[j].orig_id;
            if (out_from) *out_from = p->moved[j].from;
            return true;
        }
    }
    return false;
}

/* Move every workspace currently on `headless` back to its recorded monitor
   (fallback when unknown). Shared by deactivate and recover. When
   `reconstruct_index` is >= 0 and no move record matches a workspace, recover's
   fallback reconstructs its original id from Omarchy's block of ten:
   orig = reconstruct_index * 10 + ((id - 1) % 10) + 1 (reconstruct_index is the
   0-based index of the destination monitor among non-headless monitors).
   Returns the number of workspaces that could not be moved back (so the caller
   can refuse to destroy an output that still holds user work). */
static int sweep_off_headless(tr_privacy_t *p, const char *headless, const char *fallback,
                              int reconstruct_index) {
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
        if (!find_moved(p, ws[i].id, &orig, &dest) && reconstruct_index >= 0) {
            int slot = (ws[i].id - 1) % 10;
            if (slot < 0) slot += 10;
            orig = reconstruct_index * 10 + slot + 1;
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

/* Apply/clear a headless output's workspace orientation rule if the op is bound.
   Best-effort: a failure is logged to stderr and never aborts activation,
   rollback, deactivate, or recovery. */
static void set_orientation_best_effort(tr_privacy_t *p, const char *headless, bool vertical) {
    if (!p || !p->ops || !p->ops->set_headless_orientation) return;
    if (!headless || !headless[0]) return;
    int rc = p->ops->set_headless_orientation(headless, vertical);
    if (rc != 0) {
        fprintf(stderr, "privacy: could not %s orientation rule for %s (rc=%d)\n",
                vertical ? "apply" : "clear", headless, rc);
    }
}

void tr_privacy_init(tr_privacy_t *p, const tr_privacy_ops_t *ops) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->primary_index = -1;
    p->ops = ops;
}

void tr_privacy_set_marker_path(tr_privacy_t *p, const char *path) {
    if (!p) return;
    if (!path || !path[0]) {
        p->marker_path[0] = '\0';
        return;
    }
    snprintf(p->marker_path, sizeof(p->marker_path), "%s", path);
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

/* Plain-text map format (v1): a header line, one `mon` line per monitor, one
   `primary` line, then one `mov` line per recorded move. Monitor names never
   contain whitespace, so tokens are unambiguous.
   Atomic save: write `<path>.tmp`, check every write/fflush/fsync/fclose, then
   rename over the marker. On any failure unlink the temp and leave any existing
   marker untouched so recovery never sees a truncated map. */
int tr_privacy_marker_save(const char *path, const tr_privacy_t *p) {
    if (!path || !path[0] || !p) return -1;
    size_t tmp_cap = strlen(path) + 5; /* ".tmp" + NUL */
    char *tmp = (char *)malloc(tmp_cap);
    if (!tmp) return -1;
    int tn = snprintf(tmp, tmp_cap, "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= tmp_cap) {
        free(tmp);
        return -1;
    }

    FILE *f = fopen(tmp, "w");
    if (!f) {
        free(tmp);
        return -1;
    }

    bool ok = true;
    if (fprintf(f, "v1\n") < 0) ok = false;
    for (int i = 0; i < p->monitors_n && ok; ++i) {
        const tr_privacy_monitor_t *m = &p->monitors[i];
        int scale_milli = (int)(m->scale * 1000.0f + 0.5f);
        if (fprintf(f, "mon %s %s %d %d %d %d %d %d %d\n",
                    m->physical, m->headless,
                    m->headless_created ? 1 : 0,
                    m->headless_block, m->width, m->height, m->fps,
                    scale_milli, m->active_ws) < 0) {
            ok = false;
        }
    }
    if (ok && fprintf(f, "primary %d\n", p->primary_index) < 0) ok = false;
    for (int i = 0; i < p->moved_n && ok; ++i) {
        if (fprintf(f, "mov %d %d %s %s\n",
                    p->moved[i].ws, p->moved[i].orig_id,
                    p->moved[i].from, p->moved[i].headless) < 0) {
            ok = false;
        }
    }
    if (ok && fflush(f) != 0) ok = false;
    if (ok) {
        int fd = fileno(f);
        if (fd < 0 || fsync(fd) != 0) ok = false;
    }
    if (fclose(f) != 0) ok = false;

    if (!ok) {
        (void)unlink(tmp);
        free(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

int tr_privacy_marker_load(const char *path, tr_privacy_t *p) {
    if (!path || !path[0] || !p) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[512];
    if (!fgets(line, sizeof(line), f) || strcmp(line, "v1\n") != 0) {
        fclose(f);
        return -1;
    }

    /* Build into a scratch controller so a malformed file never leaves the
       caller half-populated; commit wholesale on success. */
    tr_privacy_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    loaded.primary_index = -1;

    while (fgets(line, sizeof(line), f)) {
        char key[16];
        if (sscanf(line, "%15s", key) != 1) { fclose(f); return -1; }
        if (strcmp(key, "mon") == 0) {
            if (loaded.monitors_n >= TR_PRIVACY_MAX_MONITORS) { fclose(f); return -1; }
            tr_privacy_monitor_t *m = &loaded.monitors[loaded.monitors_n];
            char phys[64], head[64];
            int created, block, w, h, fps, scale_milli, active_ws;
            if (sscanf(line, "mon %63s %63s %d %d %d %d %d %d %d",
                       phys, head, &created, &block, &w, &h, &fps, &scale_milli,
                       &active_ws) != 9) {
                fclose(f);
                return -1;
            }
            snprintf(m->physical, sizeof(m->physical), "%s", phys);
            snprintf(m->headless, sizeof(m->headless), "%s", head);
            m->headless_created = created != 0;
            m->headless_block = block;
            m->width = w;
            m->height = h;
            m->fps = fps;
            m->scale = (float)scale_milli / 1000.0f;
            m->active_ws = active_ws;
            loaded.monitors_n++;
        } else if (strcmp(key, "primary") == 0) {
            if (sscanf(line, "primary %d", &loaded.primary_index) != 1) {
                fclose(f);
                return -1;
            }
        } else if (strcmp(key, "mov") == 0) {
            if (loaded.moved_n >= TR_PRIVACY_MAX_MOVED) { fclose(f); return -1; }
            int ws, orig;
            char from[64], head[64];
            if (sscanf(line, "mov %d %d %63s %63s", &ws, &orig, from, head) != 4) {
                fclose(f);
                return -1;
            }
            loaded.moved[loaded.moved_n].ws = ws;
            loaded.moved[loaded.moved_n].orig_id = orig;
            snprintf(loaded.moved[loaded.moved_n].from, sizeof(loaded.moved[0].from),
                     "%s", from);
            snprintf(loaded.moved[loaded.moved_n].headless, sizeof(loaded.moved[0].headless),
                     "%s", head);
            loaded.moved_n++;
        } else {
            fclose(f);
            return -1;
        }
    }
    if (fclose(f) != 0) return -1;

    if (loaded.primary_index < 0 || loaded.primary_index >= loaded.monitors_n) {
        loaded.primary_index = loaded.monitors_n > 0 ? 0 : -1;
    }

    const tr_privacy_ops_t *ops = p->ops;
    char marker_path[sizeof(p->marker_path)];
    memcpy(marker_path, p->marker_path, sizeof(marker_path));
    memcpy(p, &loaded, sizeof(loaded));
    p->ops = ops;
    memcpy(p->marker_path, marker_path, sizeof(p->marker_path));
    return 0;
}

/* The privacy headless name for the `index`-th (0-based, in monitor order) of
   `count` non-headless monitors: the plain name for a single monitor, the
   numbered form otherwise. */
static void privacy_headless_name(int count, int index, char *out, size_t cap) {
    if (count == 1) {
        snprintf(out, cap, "%s", TR_PRIVACY_HEADLESS_NAME);
    } else {
        snprintf(out, cap, "%s-%d", TR_PRIVACY_HEADLESS_PREFIX, index + 1);
    }
}

const tr_privacy_monitor_t *tr_privacy_primary(const tr_privacy_t *p) {
    if (!p || p->primary_index < 0 || p->primary_index >= p->monitors_n) return NULL;
    return &p->monitors[p->primary_index];
}

const char *tr_privacy_effective_display(const tr_privacy_t *p, const char *requested) {
    if (!p || !p->active) return requested;
    int n = p->monitors_n;
    if (n > TR_PRIVACY_MAX_MONITORS) n = TR_PRIVACY_MAX_MONITORS;
    for (int i = 0; i < n; ++i) {
        const tr_privacy_monitor_t *m = &p->monitors[i];
        if (requested && m->physical[0] && strcmp(m->physical, requested) == 0) {
            return m->headless;
        }
        if (requested && m->headless[0] && strcmp(m->headless, requested) == 0) {
            return m->headless;
        }
    }
    const tr_privacy_monitor_t *primary = tr_privacy_primary(p);
    return primary ? primary->headless : NULL;
}

/* Clear workspace orientation rules and remove headless outputs created by this
   activation, reset the controller's activation state (ops and marker_path
   survive), release any input grab, and remove the attempt's marker only when
   none existed before this attempt. */
static void rollback_activation(tr_privacy_t *p, int headless_count, bool had_marker_before) {
    if (p->ops) {
        for (int k = 0; k < headless_count && k < TR_PRIVACY_MAX_MONITORS; ++k) {
            const char *headless = p->monitors[k].headless;
            if (!headless[0]) continue;
            set_orientation_best_effort(p, headless, false);
            if (p->monitors[k].headless_created && p->ops->remove_headless) {
                (void)p->ops->remove_headless(headless);
            }
        }
    }
    memset(p->monitors, 0, sizeof(p->monitors));
    p->monitors_n = 0;
    p->primary_index = 0;
    p->moved_n = 0;
    unblock_if_bound(p);
    if (p->marker_path[0] && !had_marker_before) {
        (void)tr_privacy_marker_set(p->marker_path, false);
    }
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

    /* Collect the non-headless monitors, in monitor order, and locate the
       primary among them (the `monitor` argument). */
    int idx[TR_PRIVACY_MAX_MONITORS];
    int cnt = 0;
    for (int i = 0; i < mn && cnt < TR_PRIVACY_MAX_MONITORS; ++i) {
        if (!mons[i].headless) idx[cnt++] = i;
    }
    int primary = -1;
    for (int i = 0; i < cnt; ++i) {
        if (strcmp(mons[idx[i]].name, monitor) == 0) {
            primary = i;
            break;
        }
    }
    if (primary < 0) {
        set_warn(warn, warn_cap, "target monitor not found");
        return -1;
    }

    /* A retained marker from an earlier failed recovery must survive a failed
       activation attempt; only mark whether one existed before we start. */
    bool had_marker_before = p->marker_path[0] && tr_privacy_marker_present(p->marker_path);

    p->monitors_n = cnt;
    p->primary_index = primary;
    p->moved_n = 0;

    /* Create one headless per non-headless monitor at that monitor's mode/scale,
       recording the workspace each source monitor is showing. */
    for (int i = 0; i < cnt; ++i) {
        const tr_hypr_mon_t *m = &mons[idx[i]];
        tr_privacy_monitor_t *pm = &p->monitors[i];
        memset(pm, 0, sizeof(*pm));
        snprintf(pm->physical, sizeof(pm->physical), "%s", m->name);
        pm->width = m->width;
        pm->height = m->height;
        pm->fps = refresh_from_mode(m->mode);
        pm->scale = m->scale_den > 0 ? (float)m->scale_num / (float)m->scale_den : 1.0f;
        pm->active_ws = 0;
        if (p->ops->active_workspace_id) {
            (void)p->ops->active_workspace_id(m->name, &pm->active_ws);
        }

        char name[64];
        privacy_headless_name(cnt, i, name, sizeof(name));
        bool created = false;
        if (p->ops->ensure_headless(name, pm->width, pm->height, pm->fps, pm->scale,
                                    pm->headless, sizeof(pm->headless), &created) != 0) {
            rollback_activation(p, i, had_marker_before);
            set_warn(warn, warn_cap, "could not create headless output");
            return -1;
        }
        pm->headless_created = created;
        set_orientation_best_effort(p, pm->headless, pm->height > pm->width);
    }

    /* List workspaces *after* the headless outputs exist, so the empty
       placeholder Omarchy places on each new headless is visible and its block
       can be learned (a list taken before creation would always find block 0 and
       silently skip the Super+N renumbering). */
    tr_hypr_ws_t ws[TR_PRIVACY_MAX_WS];
    int wn = p->ops->list_workspaces(ws, TR_PRIVACY_MAX_WS);
    if (wn < 0) {
        rollback_activation(p, cnt, had_marker_before);
        set_warn(warn, warn_cap, "could not list workspaces");
        return -1;
    }

    /* Omarchy gives every monitor a block of ten ids and keys Super+N on the
       focused monitor's block; learn each headless's block from the placeholder
       Omarchy placed on it so moved workspaces can be adopted into it. */
    for (int i = 0; i < cnt; ++i) {
        if (!p->ops->change_workspace_id) break;
        for (int j = 0; j < wn; ++j) {
            if (ws[j].id > 0 && strcmp(ws[j].monitor, p->monitors[i].headless) == 0) {
                p->monitors[i].headless_block = (ws[j].id - 1) / 10;
                break;
            }
        }
    }

    /* Compute the complete planned map (monitors + every move record with its
       origin, original id, destination headless and planned post-renumber ws)
       before mutating any workspace. Two headlesses landing in the same non-zero
       block would renumber onto the same ids, so only the first renumbers; later
       colliders keep their original ids (with a warning). */
    int used_blocks[TR_PRIVACY_MAX_MONITORS];
    int used_n = 0;
    for (int i = 0; i < cnt; ++i) {
        tr_privacy_monitor_t *pm = &p->monitors[i];
        int block = pm->headless_block;
        bool adopt = false;
        if (block > 0 && p->ops->change_workspace_id) {
            bool collides = false;
            for (int k = 0; k < used_n; ++k) {
                if (used_blocks[k] == block) {
                    collides = true;
                    break;
                }
            }
            if (collides) {
                fprintf(stderr,
                        "privacy: headless %s block %d already in use by another "
                        "headless; keeping workspace ids\n",
                        pm->headless, block);
            } else {
                used_blocks[used_n++] = block;
                adopt = true;
            }
        }
        for (int j = 0; j < wn; ++j) {
            if (strcmp(ws[j].monitor, pm->physical) != 0) continue;
            if (p->moved_n >= TR_PRIVACY_MAX_MOVED) {
                rollback_activation(p, cnt, had_marker_before);
                set_warn(warn, warn_cap,
                         "too many workspaces to record for privacy activation");
                return -1;
            }
            int orig = ws[j].id;
            int planned = orig;
            if (adopt) {
                int slot = (orig - 1) % 10;
                if (slot < 0) slot += 10;
                int target = block * 10 + slot + 1;
                if (target != orig) planned = target;
            }
            p->moved[p->moved_n].ws = planned;
            p->moved[p->moved_n].orig_id = orig;
            snprintf(p->moved[p->moved_n].from, sizeof(p->moved[0].from), "%s", ws[j].monitor);
            snprintf(p->moved[p->moved_n].headless, sizeof(p->moved[0].headless), "%s",
                     pm->headless);
            p->moved_n++;
        }
    }

    /* Persist the complete planned map atomically BEFORE the first workspace
       move, so a crash at any point after the moves begin can still restore the
       exact monitor and (via orig_id) original workspace id. */
    if (p->marker_path[0] && tr_privacy_marker_save(p->marker_path, p) != 0) {
        rollback_activation(p, cnt, had_marker_before);
        set_warn(warn, warn_cap, "could not write crash marker");
        return -1;
    }

    /* Move each monitor's workspaces onto its own headless. Records are already
       complete; on a mid-move failure undo the moves made so far. */
    for (int i = 0; i < p->moved_n; ++i) {
        if (p->ops->move_workspace(p->moved[i].orig_id, p->moved[i].headless) != 0) {
            for (int k = i - 1; k >= 0; --k) {
                (void)p->ops->move_workspace(p->moved[k].orig_id, p->moved[k].from);
            }
            rollback_activation(p, cnt, had_marker_before);
            set_warn(warn, warn_cap, "could not move a workspace to the headless output");
            return -1;
        }
    }

    /* Focus each monitor's active workspace on its headless (releasing the empty
       placeholder), then adopt every moved workspace into that headless's block
       so the client's Super+N reaches it. Update moved[].ws to the actual
       post-renumber id, including renames that failed and stayed at orig_id. */
    for (int i = 0; i < cnt; ++i) {
        tr_privacy_monitor_t *pm = &p->monitors[i];
        if (pm->active_ws > 0 && p->ops->focus_workspace) {
            (void)p->ops->focus_workspace(pm->active_ws);
        }
        for (int j = 0; j < p->moved_n; ++j) {
            if (strcmp(p->moved[j].headless, pm->headless) != 0) continue;
            int orig = p->moved[j].orig_id;
            int target = p->moved[j].ws; /* planned target (orig when not adopted) */
            if (target != orig) {
                if (p->ops->change_workspace_id(orig, target) == 0) {
                    p->moved[j].ws = target;
                } else {
                    p->moved[j].ws = orig;
                }
            } else {
                p->moved[j].ws = orig;
            }
        }
    }

    /* Save the post-renumber map atomically. If this fails, the earlier atomic
       save still holds the pre-move map (with orig_id matching actual ids), so
       exact crash recovery remains possible; warn rather than report clean
       success. The desktop is fully hidden and active at this point, so keep it
       active and surface the warning. */
    bool marker_update_failed = false;
    if (p->marker_path[0] && tr_privacy_marker_save(p->marker_path, p) != 0) {
        marker_update_failed = true;
        fprintf(stderr, "tailremote: privacy: could not update crash marker; "
                        "recovery will use the pre-move map\n");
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
    if (marker_update_failed) {
        set_warn(warn, warn_cap,
                 "could not update crash marker; recovery will use the pre-move map");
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
    int focused = -1, first = -1;
    for (int i = 0; i < mn; ++i) {
        if (mons[i].headless) continue;
        if (first < 0) first = i;
        if (mons[i].focused) {
            focused = i;
            break;
        }
    }
    int chosen = focused >= 0 ? focused : first;
    if (chosen < 0) {
        set_warn(warn, warn_cap, "no physical monitor available");
        return -1;
    }
    return tr_privacy_activate(p, mons[chosen].name, warn, warn_cap);
}

int tr_privacy_deactivate(tr_privacy_t *p) {
    if (!p || !p->active || !p->ops) return 0;

    int rc = 0;
    for (int i = 0; i < p->monitors_n; ++i) {
        const char *headless = p->monitors[i].headless;
        const char *fallback = p->monitors[i].physical[0] ? p->monitors[i].physical : NULL;
        int fails = sweep_off_headless(p, headless, fallback, -1);
        if (fails > 0) {
            /* Do not destroy the output: user work still sits on it. Leave it for
               a later recovery and report the failure to the caller. */
            rc = -1;
        } else {
            bool removed_ok = true;
            if (p->monitors[i].headless_created && p->ops->remove_headless && headless[0]) {
                if (p->ops->remove_headless(headless) != 0) removed_ok = false;
            }
            if (!removed_ok) {
                rc = -1;
            } else {
                set_orientation_best_effort(p, headless, false);
            }
        }
    }

    if (p->ops->clear_surface) p->ops->clear_surface();
    unblock_if_bound(p);
    p->active = false;
    p->moved_n = 0;
    p->monitors_n = 0;
    p->primary_index = 0;
    memset(p->monitors, 0, sizeof(p->monitors));
    return rc;
}

/* Parse a privacy headless name: 0 for the plain single-monitor name
   ("TAILREMOTE-PRIV"), a positive n for "TAILREMOTE-PRIV-<n>" with a strictly
   positive all-digits suffix, or -1 for anything else. */
static int headless_number(const char *name) {
    if (!name) return -1;
    size_t plen = strlen(TR_PRIVACY_HEADLESS_PREFIX);
    if (strncmp(name, TR_PRIVACY_HEADLESS_PREFIX, plen) != 0) return -1;
    const char *s = name + plen;
    if (!s[0]) return 0;
    if (s[0] != '-') return -1;
    ++s;
    if (s[0] < '0' || s[0] > '9') return -1;
    char *end = NULL;
    long value = strtol(s, &end, 10);
    if (!end || *end != '\0' || value <= 0 || value > 1000000) return -1;
    return (int)value;
}

int tr_privacy_recover(tr_privacy_t *p, const char *exclude_name) {
    if (!p || !p->ops) return 0;

    /* A restart has no in-memory history, so discover every stranded privacy
       output (TAILREMOTE-PRIV and TAILREMOTE-PRIV-<n>) from the monitor list.
       Each output's destination comes from the recorded map when present, else
       from naming (TAILREMOTE-PRIV-<n> -> nth non-headless monitor; plain or
       malformed -> first non-headless). Each workspace is restored to its
       recorded origin/id when a match exists (by post-renumber ws OR orig_id),
       else to the resolved destination with its original id reconstructed from
       Omarchy's block of ten. Only outputs emptied by a fully successful sweep
       are removed; work is never destroyed. */
    if (!p->ops->list_monitors) {
        if (p->ops->clear_surface) p->ops->clear_surface();
        unblock_if_bound(p);
        p->active = false;
        p->moved_n = 0;
        p->monitors_n = 0;
        p->primary_index = 0;
        memset(p->monitors, 0, sizeof(p->monitors));
        return 0;
    }

    tr_hypr_mon_t mons[64];
    int mn = p->ops->list_monitors(mons, 64);
    if (mn < 0) mn = 0;

    /* Collect every non-headless monitor (in monitor-list order) and every
       privacy headless (single or numbered), never the excluded name (the
       host's own capture headless). */
    char phys[64][64];
    int pn = 0;
    for (int i = 0; i < mn && pn < 64; ++i) {
        if (mons[i].headless) continue;
        snprintf(phys[pn], sizeof(phys[0]), "%s", mons[i].name);
        pn++;
    }
    char heads[TR_PRIVACY_MAX_MONITORS][64];
    int hn = 0;
    for (int i = 0; i < mn && hn < TR_PRIVACY_MAX_MONITORS; ++i) {
        if (!mons[i].headless) continue;
        if (!has_prefix(mons[i].name, TR_PRIVACY_HEADLESS_PREFIX)) continue;
        if (exclude_name && exclude_name[0] && strcmp(mons[i].name, exclude_name) == 0) continue;
        snprintf(heads[hn], sizeof(heads[0]), "%s", mons[i].name);
        hn++;
    }

    if (hn == 0) {
        if (p->ops->clear_surface) p->ops->clear_surface();
        unblock_if_bound(p);
        p->active = false;
        p->moved_n = 0;
        p->monitors_n = 0;
        p->primary_index = 0;
        memset(p->monitors, 0, sizeof(p->monitors));
        return 0; /* nothing stranded: safe to clear the marker */
    }

    int rc = 0;
    for (int i = 0; i < hn; ++i) {
        /* Resolve destination: recorded monitor entry first, else name-based
           mapping, else the first non-headless monitor. dest_index is the
           destination's 0-based position among non-headless monitors in
           monitor-list order, used for the block-math id reconstruction. */
        char dest[64];
        dest[0] = '\0';
        int dest_index = 0;
        for (int j = 0; j < p->monitors_n; ++j) {
            if (strcmp(p->monitors[j].headless, heads[i]) == 0 && p->monitors[j].physical[0]) {
                snprintf(dest, sizeof(dest), "%s", p->monitors[j].physical);
                break;
            }
        }
        if (dest[0]) {
            for (int k = 0; k < pn; ++k) {
                if (strcmp(phys[k], dest) == 0) {
                    dest_index = k;
                    break;
                }
            }
        } else {
            int num = headless_number(heads[i]);
            if (num > 0 && num <= pn) {
                dest_index = num - 1;
                snprintf(dest, sizeof(dest), "%s", phys[dest_index]);
            } else if (pn > 0) {
                dest_index = 0;
                snprintf(dest, sizeof(dest), "%s", phys[0]);
            }
        }

        int fails = sweep_off_headless(p, heads[i], dest[0] ? dest : NULL, dest_index);
        if (fails > 0) {
            rc = -1; /* leave the output and the marker: a later start retries */
        } else {
            bool removed_ok = true;
            if (p->ops->remove_headless) {
                if (p->ops->remove_headless(heads[i]) != 0) removed_ok = false;
            }
            if (!removed_ok) {
                rc = -1; /* leave the rule in place alongside the output */
            } else {
                set_orientation_best_effort(p, heads[i], false);
            }
        }
    }

    if (p->ops->clear_surface) p->ops->clear_surface();
    unblock_if_bound(p);
    p->active = false;
    p->moved_n = 0;
    p->monitors_n = 0;
    p->primary_index = 0;
    memset(p->monitors, 0, sizeof(p->monitors));
    return rc;
}
