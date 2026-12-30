#include "tr_host_internal.h"
#include "tr_clipboard_sync.h"
#include "tr_serve_error_log.h"
#include "tr_settings.h"
#include "tr_input.h"
#include "wol/tr_wol.h"
#include "panel/tr_privacy_surface.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TR_SESSION_CONNECT_TIMEOUT_MS 30000ULL
#define TR_SESSION_REAP_DISCONN_MS    5000ULL
#define TR_IDLE_VDISP_CLEANUP_MS      3000ULL

static const char *detect_device_type(void) {
    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) return "desktop";
    const char *result = "desktop";
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        if (strncmp(ent->d_name, "BAT", 3) == 0) {
            result = "laptop";
            break;
        }
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/type", ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char buf[32] = {0};
        bool is_battery = fgets(buf, sizeof(buf), f) && strncmp(buf, "Battery", 7) == 0;
        fclose(f);
        if (!is_battery) continue;
        n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/scope", ent->d_name);
        if (n > 0 && (size_t)n < sizeof(path)) {
            FILE *sf = fopen(path, "r");
            if (sf) {
                char scope[32] = {0};
                bool is_device = fgets(scope, sizeof(scope), sf) && strncmp(scope, "Device", 6) == 0;
                fclose(sf);
                if (is_device) continue;
            }
        }
        result = "laptop";
        break;
    }
    closedir(dir);
    return result;
}

uint64_t tr_host_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static const char TR_CROCKFORD_ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
#define TR_SHORT_DIRECT_TOKEN_LEN 6

static int read_csprng_bytes(uint8_t *buf, size_t len) {
    size_t got = 0;
#ifdef __linux__
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == ENOSYS) break;
        return -1;
    }
    if (got == len) return 0;
#endif
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int tr_host_generate_direct_token(char *out, size_t cap) {
    if (!out || cap < TR_SHORT_DIRECT_TOKEN_LEN + 1) {
        if (out && cap > 0) memset(out, 0, cap);
        return -1;
    }
    uint8_t raw[TR_SHORT_DIRECT_TOKEN_LEN];
    if (read_csprng_bytes(raw, sizeof(raw)) != 0) {
        memset(out, 0, cap);
        return -1;
    }
    for (size_t i = 0; i < TR_SHORT_DIRECT_TOKEN_LEN; ++i) {
        out[i] = TR_CROCKFORD_ALPHABET[raw[i] & 31];
    }
    out[TR_SHORT_DIRECT_TOKEN_LEN] = '\0';
    return 0;
}

bool tr_host_is_short_direct_token(const char *token) {
    if (!token) return false;
    size_t len = strlen(token);
    if (len != TR_SHORT_DIRECT_TOKEN_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        if (!strchr(TR_CROCKFORD_ALPHABET, token[i])) return false;
    }
    return true;
}

bool tr_host_direct_token_matches(const char *candidate, const char *expected) {
    if (!candidate || !expected || !expected[0]) return false;
    if (!tr_host_is_short_direct_token(expected)) {
        return tailhttp_const_time_eq(candidate, expected);
    }
    char norm[64];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)candidate; *p; ++p) {
        unsigned char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        if (c == 'O') c = '0';
        else if (c == 'I' || c == 'L') c = '1';
        if (n + 1 >= sizeof(norm)) return false;
        norm[n++] = (char)c;
    }
    norm[n] = '\0';
    return tailhttp_const_time_eq(norm, expected);
}

void tr_host_format_direct_share_url(const char *ip, uint16_t port, const char *token,
                                     char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (tr_host_is_short_direct_token(token)) {
        snprintf(out, cap, "http://%s:%u/t/%s", ip, (unsigned)port, token);
    } else {
        snprintf(out, cap, "http://%s:%u/?token=%s", ip, (unsigned)port, token);
    }
}

bool tr_host_generate_random_hex(char *out, size_t nbytes) {
    if (!out || nbytes == 0 || nbytes > 32) {
        if (out) out[0] = '\0';
        return false;
    }
    uint8_t raw[32];
    if (read_csprng_bytes(raw, nbytes) != 0) {
        out[0] = '\0';
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; ++i) {
        out[i * 2]     = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xF];
    }
    out[nbytes * 2] = '\0';
    return true;
}

static bool host_any_session_connected_locked(const tr_host_t *host) {
    if (!host || host->stopping) return false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && atomic_load(&host->sessions[i]->connected)) {
            return true;
        }
    }
    return false;
}

void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) {
    if (!host) return;
    bool any_connected = host_any_session_connected_locked(host);
    if (host->input) {
        tr_input_set_idle_inhibit(host->input, any_connected);
    }
}

void tr_host_sync_sleep_inhibit(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->sleep_inhibit_mu);
    pthread_mutex_lock(&host->mu);
    bool any_connected = host_any_session_connected_locked(host);
    pthread_mutex_unlock(&host->mu);
    tr_sleep_inhibit_set(&host->sleep_inhibit, any_connected);
    pthread_mutex_unlock(&host->sleep_inhibit_mu);
}

bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s) {
    if (!host || !s) return false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] == s) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            return true;
        }
    }
    return false;
}

void tr_host_wake_reaper(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->reaper_mu);
    pthread_cond_signal(&host->reaper_cv);
    pthread_mutex_unlock(&host->reaper_mu);
}

void tr_host_lock_suppress(tr_host_t *host) {
    if (!host) return;
    atomic_store(&host->lock_suppress, true);
}

static bool host_has_active_sessions_locked(const tr_host_t *host) {
    if (!host) return false;
    if (host->pending_offers > 0) return true;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) return true;
    }
    return false;
}

bool tr_host_update_idle_state_locked(tr_host_t *host) {
    if (!host) return false;
    return tr_vdisp_update_idle(&host->vdisp, host_has_active_sessions_locked(host), tr_host_now_ms());
}

/* Resolve the crash-marker path (config dir + "/privacy-active"). Returns false
   when the config dir is unavailable; callers then skip the marker (non-fatal). */
static bool host_privacy_marker_path(char *out, size_t cap) {
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/privacy-active", dir);
    return n > 0 && (size_t)n < cap;
}

/* Create (on) or remove (!on) the crash marker, skipping silently when the
   config dir is unavailable (non-fatal). */
static void host_privacy_marker_write(bool on) {
    char mpath[PATH_MAX];
    if (host_privacy_marker_path(mpath, sizeof(mpath))) {
        tr_privacy_marker_set(mpath, on);
    }
}

static void host_privacy_switch_sessions_locked(tr_host_t *host);

/* Perform the privacy activation with privacy_mu held and the opt-in setting
   already known to be enabled. The controller persists the complete
   per-monitor map atomically before mutating workspaces; on failure it rolls
   back and this surfaces the warning through last_session_error. On success
   clears the deferral and repoints any live session onto its privacy headless
   output. Returns true when privacy is active afterwards; on failure the
   caller decides whether a pending deferral should remain for retry. */
static bool host_privacy_activate_now_locked(tr_host_t *host) {
    if (!host) return false;
    if (tr_privacy_is_active(&host->privacy)) {
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        return true;
    }

    /* The controller persists the complete per-monitor map atomically before
       mutating workspaces. Configure its marker path here (also set at host
       create) so activation itself owns the crash-marker write. */
    char mpath[PATH_MAX];
    bool have_marker_path = host_privacy_marker_path(mpath, sizeof(mpath));
    if (have_marker_path) {
        tr_privacy_set_marker_path(&host->privacy, mpath);
    }
    bool had_marker_before = have_marker_path && tr_privacy_marker_present(mpath);

    /* Set the message BEFORE activation draws, so the first painted frame
       already carries the session text. Uses the live session set (usually
       still empty here; the session-add hook refreshes again once the
       session is published). */
    tr_host_privacy_refresh_message(host);
    char warn[192] = {0};
    if (tr_privacy_activate_default(&host->privacy, warn, sizeof(warn)) != 0) {
        /* Activation rolled back cleanly. Remove only a marker created by
           this attempt; never wipe a retained marker from a failed earlier
           recovery (atomic save also leaves a prior marker intact on a
           pre-mutation save failure). */
        if (have_marker_path && !had_marker_before) {
            tr_privacy_marker_set(mpath, false);
        }
        pthread_mutex_lock(&host->mu);
        snprintf(host->last_session_error, sizeof(host->last_session_error), "%s",
                 warn[0] ? warn : "privacy activation failed");
        pthread_mutex_unlock(&host->mu);
        return false;
    }

    /* Activation succeeded, but the controller still fills `warn` when the
       physical-input grab is degraded (1) or unavailable (-1): warn-and-
       continue, so surface it rather than leave the block silently incomplete.
       A clean activation clears any stale warning. (Lock order is
       privacy_mu -> host->mu, as above.) */
    pthread_mutex_lock(&host->mu);
    if (warn[0]) {
        snprintf(host->last_session_error, sizeof(host->last_session_error), "%s", warn);
    } else {
        host->last_session_error[0] = '\0';
    }
    pthread_mutex_unlock(&host->mu);
    if (warn[0]) {
        fprintf(stderr, "tailremote: privacy: %s\n", warn);
    }
    host->privacy_deferred = false;
    host->privacy_deferred_retry_ms = 0;
    host_privacy_switch_sessions_locked(host);
    return true;
}

/* Called from the offer path after sampling the lock state outside privacy_mu
   (tr_lock_is_locked spawns subprocesses, so it must never run under the
   mutex). While locked activation is deferred: the lock surface must stay
   streamable, so the stream keeps the physical output until the reaper sees
   the host unlock and calls this again. Never refuses the connection: on
   failure the controller has already rolled back, and we surface the warning
   to the client through last_session_error (rollback + continue + warn). */
static void host_privacy_activate_with_lock_state(tr_host_t *host, bool locked) {
    if (!host) return;
    if (!tr_settings_load_privacy_hide_physical()) {
        pthread_mutex_lock(&host->privacy_mu);
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }

    bool wake_reaper = false;
    /* Serialise against maybe_release on the reaper thread and against a second
       concurrent offer; the controller has no internal locking. */
    pthread_mutex_lock(&host->privacy_mu);
    if (tr_privacy_is_active(&host->privacy)) {
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }

    /* A headless output created after the compositor locked may not get a lock
       surface, so activating privacy while locked would hide the very lock
       screen the remote needs to type into. Keep the physical stream and defer
       activation; the reaper retries once the host unlocks. */
    if (locked) {
        if (!host->privacy_deferred) {
            host->privacy_deferred = true;
            host->privacy_deferred_retry_ms = 0;
            wake_reaper = true;
        }
        if (!host->privacy_lock_skip_logged) {
            host->privacy_lock_skip_logged = true;
            fprintf(stderr, "tailremote: privacy: host is locked; "
                            "deferring activation until the host unlocks\n");
        }
        pthread_mutex_unlock(&host->privacy_mu);
        if (wake_reaper) tr_host_wake_reaper(host);
        return;
    }

    /* Host unlocked: attempt activation. A deferral that was already pending
       (e.g. a new offer after unlock) stays for the reaper's retry on failure;
       an ordinary failed offer-time activation falls back to the physical
       stream without leaving a retry loop behind. */
    bool was_deferred = host->privacy_deferred;
    host->privacy_deferred_retry_ms = 0;
    if (!host_privacy_activate_now_locked(host) && was_deferred) {
        host->privacy_deferred_retry_ms = tr_host_now_ms() + 5000ULL;
    }
    pthread_mutex_unlock(&host->privacy_mu);
}

void tr_host_privacy_maybe_activate(tr_host_t *host) {
    if (!host) return;
    if (!tr_settings_load_privacy_hide_physical()) return;

    /* Sample the lock state BEFORE taking privacy_mu: tr_lock_is_locked() spawns
       loginctl/omarchy (up to ~3 s), which must not be held across the mutex. */
    bool locked = tr_lock_is_locked();
    host_privacy_activate_with_lock_state(host, locked);
}

static bool host_privacy_session_needs_switch(tr_session_t *s, const char *headless) {
    if (strcmp(s->display_id, headless) != 0) return true;
    pthread_mutex_lock(&s->media_mu);
    bool missing_capture = (s->cap == NULL);
    pthread_mutex_unlock(&s->media_mu);
    return missing_capture;
}

/* Move every live session that is not capturing (or lacks a capture on) its
   privacy-authorized headless output. While privacy is active a physical
   monitor maps to its own privacy headless (and an unknown id to the primary
   headless), mirroring the offer and display-switch redirects. Caller holds
   privacy_mu (lock order privacy_mu -> host->mu). */
static void host_privacy_switch_sessions_locked(tr_host_t *host) {
    if (!host || !tr_privacy_is_active(&host->privacy)) return;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s) continue;
        const char *target = tr_privacy_effective_display(&host->privacy, s->display_id);
        if (!target || !target[0]) continue;
        if (!host_privacy_session_needs_switch(s, target)) continue;
        if (tr_host_switch_session_display_locked(s, target) != 0) {
            fprintf(stderr, "tailremote: privacy: could not move session to %s\n", target);
        }
    }
    pthread_mutex_unlock(&host->mu);
}

bool tr_host_privacy_deferred_pending(tr_host_t *host) {
    if (!host) return false;
    pthread_mutex_lock(&host->privacy_mu);
    bool pending = host->privacy_deferred;
    pthread_mutex_unlock(&host->privacy_mu);
    return pending;
}

/* Reaper-thread only. A session that connected while the host was locked
   deferred privacy activation; once the host unlocks with a session still live,
   activate privacy mid-session and move the session(s) onto the privacy
   headless output (otherwise they stay on the physical output, with the
   compositor cursor baked into the stream and compositor overlays bound to the
   physical screen). */
void tr_host_privacy_deferred_tick(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->privacy_mu);
    bool deferred = host->privacy_deferred;
    uint64_t retry_ms = host->privacy_deferred_retry_ms;
    pthread_mutex_unlock(&host->privacy_mu);
    if (!deferred) return;
    if (!tr_settings_load_privacy_hide_physical()) {
        pthread_mutex_lock(&host->privacy_mu);
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    if (retry_ms > tr_host_now_ms()) return;

    pthread_mutex_lock(&host->mu);
    bool live = host_has_active_sessions_locked(host);
    bool stopping = host->stopping;
    pthread_mutex_unlock(&host->mu);
    if (stopping) return;

    bool locked = live ? tr_lock_is_locked() : false;
    tr_privacy_defer_action_t action =
        tr_lock_privacy_defer_action(deferred, live, locked);
    if (action == TR_PRIVACY_DEFER_CLEAR) {
        /* Re-check under the locks so a session that appeared during the probe
           (or a newer deferral) is never cleared from under it. */
        pthread_mutex_lock(&host->privacy_mu);
        pthread_mutex_lock(&host->mu);
        bool still_live = host_has_active_sessions_locked(host);
        pthread_mutex_unlock(&host->mu);
        if (!still_live) {
            host->privacy_deferred = false;
            host->privacy_deferred_retry_ms = 0;
        }
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    if (action != TR_PRIVACY_DEFER_ACTIVATE) return;

    /* Unlocked with a live session. The lock probe above spawns subprocesses
       with the mutexes released; re-validate the deferral and session under
       privacy_mu -> host->mu before mutating anything. */
    bool enabled = tr_settings_load_privacy_hide_physical();
    pthread_mutex_lock(&host->privacy_mu);
    if (!enabled) {
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    if (!host->privacy_deferred) {
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    pthread_mutex_lock(&host->mu);
    bool still_live = host_has_active_sessions_locked(host);
    bool still_stopping = host->stopping;
    pthread_mutex_unlock(&host->mu);
    if (!still_live || still_stopping) {
        if (!still_live) {
            host->privacy_deferred = false;
            host->privacy_deferred_retry_ms = 0;
        }
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    if (tr_privacy_is_active(&host->privacy)) {
        host->privacy_deferred = false;
        host->privacy_deferred_retry_ms = 0;
        pthread_mutex_unlock(&host->privacy_mu);
        return;
    }
    if (!host_privacy_activate_now_locked(host)) {
        /* Keep the deferral and retry after a cooldown while the session is
           still live. */
        host->privacy_deferred_retry_ms = tr_host_now_ms() + 5000ULL;
        fprintf(stderr, "tailremote: privacy: deferred activation failed; "
                        "will retry while the session is live\n");
    }
    pthread_mutex_unlock(&host->privacy_mu);
}

void tr_host_privacy_reconcile_sessions(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->privacy_mu);
    host_privacy_switch_sessions_locked(host);
    pthread_mutex_unlock(&host->privacy_mu);
}

/* Format the session start as an epoch-ms wall time so the pure assembler can
   render "HH:MM". Session `created_ms` is CLOCK_MONOTONIC (ms since boot), so
   anchor it to the current wall clock. A start in the future (clock skew, or a
   just-created session) clamps to "now". */
static uint64_t host_monotonic_to_epoch_ms(uint64_t mono_ms) {
    uint64_t now_mono = tr_host_now_ms();
    uint64_t now_epoch = (uint64_t)time(NULL) * 1000ULL;
    if (now_mono <= mono_ms) return now_epoch;
    return now_epoch - (now_mono - mono_ms);
}

/* Assemble the privacy message context from live host/session state, load the
   configured template, and hand both to the surface. set_message copies and
   wakes the render loop, so this never touches Wayland and is safe from any
   host thread. `{client}` is the tailnet peer name for the caller IP when known,
   else the raw caller IP; `{since}` is the first (oldest) session's start. */
void tr_host_privacy_refresh_message(tr_host_t *host) {
    if (!host) return;

    char hostname[128];
    char client[128];
    char origin[64];
    uint64_t start_epoch_ms = 0;
    int count = 0;

    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof hostname, "%s", host->hostname);
    client[0] = '\0';
    origin[0] = '\0';

    const tr_session_t *first = NULL;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            if (!first) first = host->sessions[i];
            count++;
        }
    }
    if (first) {
        start_epoch_ms = host_monotonic_to_epoch_ms(first->created_ms);
        snprintf(origin, sizeof origin, "%s", first->owner);
        /* Match the offer path's self guard (tr_host_offer.c): a self/local
           caller has no tailnet peer entry, so skip the lookup and fall back to
           the raw caller IP rather than mismatching the host's own address. */
        bool is_self = (host->ts.ipv4[0] && strcmp(host->ts.ipv4, first->owner) == 0) ||
                       (host->ts.ipv6[0] && strcmp(host->ts.ipv6, first->owner) == 0);
        if (!is_self && host->ts.running) {
            for (size_t j = 0; j < host->ts.peer_count; ++j) {
                const tr_ts_peer_t *p = &host->ts.peers[j];
                bool ip_match = (p->ipv4[0] && strcmp(p->ipv4, first->owner) == 0) ||
                                (p->ipv6[0] && strcmp(p->ipv6, first->owner) == 0);
                if (ip_match && p->dns[0]) {
                    snprintf(client, sizeof client, "%s", p->dns);
                    break;
                }
            }
        }
        if (!client[0]) snprintf(client, sizeof client, "%s", first->owner);
    }
    pthread_mutex_unlock(&host->mu);

    tr_privacy_text_ctx_t ctx;
    tr_privacy_ctx_fill(hostname, client, origin, start_epoch_ms, count, &ctx);

    char tmpl[TR_PRIVACY_TEXT_MAX + 1];
    tr_settings_load_privacy_text(tmpl, sizeof tmpl);
    tr_privacy_surface_set_message(tmpl, &ctx);
}

/* Snapshot the privacy state under privacy_mu. Lock order is privacy_mu ->
   host->mu, so callers that already hold host->mu must call this *before*
   taking it. Returns whether privacy is active and copies the headless output
   name into headless_out (empty when inactive or unavailable). */
bool tr_host_privacy_snapshot(tr_host_t *host, char *headless_out, size_t cap) {
    if (!host) return false;
    bool active = false;
    pthread_mutex_lock(&host->privacy_mu);
    active = tr_privacy_is_active(&host->privacy);
    if (headless_out && cap > 0) {
        const tr_privacy_monitor_t *primary = tr_privacy_primary(&host->privacy);
        snprintf(headless_out, cap, "%s",
                 (active && primary) ? primary->headless : "");
    }
    pthread_mutex_unlock(&host->privacy_mu);
    return active;
}

/* Resolve a requested display through the per-monitor privacy map under
   privacy_mu (lock order privacy_mu -> host->mu). Returns false when privacy is
   inactive or no headless could be resolved. */
bool tr_host_privacy_effective_display(tr_host_t *host, const char *requested, char *out,
                                       size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    if (!host || !out || cap == 0) return false;
    bool resolved_ok = false;
    pthread_mutex_lock(&host->privacy_mu);
    if (tr_privacy_is_active(&host->privacy)) {
        const char *resolved = tr_privacy_effective_display(&host->privacy, requested);
        if (resolved && resolved[0]) {
            snprintf(out, cap, "%s", resolved);
            resolved_ok = true;
        }
    }
    pthread_mutex_unlock(&host->privacy_mu);
    return resolved_ok;
}

/* Copy the active per-monitor privacy map under privacy_mu. Returns the number
   of entries copied (0 when inactive); primary_index may be NULL. */
int tr_host_privacy_monitors(tr_host_t *host, tr_privacy_monitor_t *out, int cap,
                             int *primary_index) {
    if (primary_index) *primary_index = -1;
    if (!host || !out || cap <= 0) return 0;
    int count = 0;
    pthread_mutex_lock(&host->privacy_mu);
    if (tr_privacy_is_active(&host->privacy)) {
        int n = host->privacy.monitors_n;
        if (n < 0) n = 0;
        if (n > TR_PRIVACY_MAX_MONITORS) n = TR_PRIVACY_MAX_MONITORS;
        if (n > cap) n = cap;
        if (n > 0) {
            memcpy(out, host->privacy.monitors, (size_t)n * sizeof(*out));
        }
        if (primary_index) *primary_index = host->privacy.primary_index;
        count = n;
    }
    pthread_mutex_unlock(&host->privacy_mu);
    return count;
}

/* True while privacy is active and `id` is one of its streamed headless ids. */
bool tr_host_privacy_is_headless(tr_host_t *host, const char *id) {
    if (!host || !id || !id[0]) return false;
    bool match = false;
    pthread_mutex_lock(&host->privacy_mu);
    if (tr_privacy_is_active(&host->privacy)) {
        int n = host->privacy.monitors_n;
        if (n > TR_PRIVACY_MAX_MONITORS) n = TR_PRIVACY_MAX_MONITORS;
        for (int i = 0; i < n; ++i) {
            if (strcmp(host->privacy.monitors[i].headless, id) == 0) {
                match = true;
                break;
            }
        }
    }
    pthread_mutex_unlock(&host->privacy_mu);
    return match;
}

/* Restore the physical display once no session and no pending offer remain.
   Transient RTC disconnects keep the session counted, so this only fires on the
   last teardown. */
void tr_host_privacy_maybe_release(tr_host_t *host) {
    if (!host) return;

    pthread_mutex_lock(&host->privacy_mu);
    if (tr_privacy_is_active(&host->privacy)) {
        pthread_mutex_lock(&host->mu);
        bool busy = host_has_active_sessions_locked(host);
        pthread_mutex_unlock(&host->mu);
        if (!busy) {
            /* Clear the crash marker only on a clean restore; a failure (work
               still on the headless output) leaves it so the next start
               retries recovery. */
            if (tr_privacy_deactivate(&host->privacy) == 0) {
                host_privacy_marker_write(false);
            }
        }
    } else if (host->privacy_deferred) {
        pthread_mutex_lock(&host->mu);
        bool busy = host_has_active_sessions_locked(host);
        pthread_mutex_unlock(&host->mu);
        if (!busy) {
            host->privacy_deferred = false;
            host->privacy_deferred_retry_ms = 0;
        }
    }
    pthread_mutex_unlock(&host->privacy_mu);
}

void tr_host_reap_stale_sessions(tr_host_t *host) {
    if (!host) return;
    uint64_t now = tr_host_now_ms();
    tr_session_t *dead[TR_MAX_SESSIONS];
    int dead_count = 0;
    bool need_wake = false;

    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s || atomic_load(&s->connected)) continue;
        uint64_t disc = atomic_load(&s->disconnected_ms);
        bool expired = false;
        if (disc > 0) {
            expired = (now >= disc && (now - disc) >= TR_SESSION_REAP_DISCONN_MS);
        } else {
            expired = (now >= s->created_ms && (now - s->created_ms) >= TR_SESSION_CONNECT_TIMEOUT_MS);
        }
        if (expired) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            dead[dead_count++] = s;
        }
    }
    if (dead_count > 0) {
        tr_host_refresh_idle_inhibit_locked(host);
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);

    if (dead_count > 0) {
        tr_host_sync_sleep_inhibit(host);
    }
    for (int i = 0; i < dead_count; ++i) {
        tr_host_teardown_session_resources(dead[i]);
    }
    if (dead_count > 0) {
        tr_host_privacy_refresh_message(host);
    }
    /* While privacy is active, refresh on every reap tick too: that both keeps
       the live message current (template/peer-name changes) and converges the
       one close path that cannot call the helper directly (direct-token
       rotation in tr_host_http.c, whose focused tests link without tr_host.c). */
    else {
        char headless_ignored[64];
        if (tr_host_privacy_snapshot(host, headless_ignored, sizeof headless_ignored)) {
            tr_host_privacy_refresh_message(host);
        }
    }
    /* Also fires for sessions closed through the explicit close paths (which
       never reach the dead list); the reaper walks this every few seconds. */
    tr_host_privacy_maybe_release(host);
    if (need_wake) {
        tr_host_wake_reaper(host);
    }
}

/* Advance the lock-on-disconnect state machine one reaper tick. This runs only
   on the reap path (after the privacy release), never from tr_host_stop, so a
   host stop/restart/upgrade can never lock the machine. The group-activity input
   is tr_lock_group_active(): before the group is armed it follows an
   actually-connected session (the spec's arming rule), and once armed it follows
   session presence, so a 1->1 replacement or a transient RTC drop cannot read as
   the group ending. The lock state is snapshotted (RESTORE only) at the first
   connected session of a group, and the lock is fired after the debounce on the
   last teardown. Detection and firing spawn subprocesses, so they run with
   host->mu released. `lock_state` is reaper-thread-owned and `lock_mode` is
   immutable after create. */
void tr_host_lock_tick(tr_host_t *host) {
    if (!host) return;

    /* Under host->mu compute both signals: `conn` is the RTC-connected truth
       (the arming rule) and `present` counts any slot or pending offer (a
       replacement). tr_lock_group_active picks which governs, keyed on whether
       the group is already armed (reaper-thread-owned, read below). */
    pthread_mutex_lock(&host->mu);
    bool conn = host_any_session_connected_locked(host);
    bool present = host_has_active_sessions_locked(host);
    tr_lock_mode_t mode = host->lock_mode;
    pthread_mutex_unlock(&host->mu);

    bool any = tr_lock_group_active(host->lock_state.was_any, conn, present);

    /* A token rotation raises `lock_suppress`; while it is set we must not fire.
       Clear it only once a session is genuinely connected again (the client
       reconnected with the new token), so it survives the debounce ticks between
       the rotation and the eventual FIRE. */
    if (conn) atomic_store(&host->lock_suppress, false);
    bool suppress = atomic_load(&host->lock_suppress);

    uint64_t now = tr_host_now_ms();
    bool locked_now =
        tr_lock_needs_snapshot(&host->lock_state, mode, any) ? tr_lock_is_locked() : false;
    tr_lock_action_t act = tr_lock_step(&host->lock_state, mode, any, now,
                                        TR_LOCK_DEBOUNCE_MS, locked_now);
    if (act == TR_LOCK_ACT_FIRE && !suppress && !tr_lock_is_locked()) {
        /* A fail-open "not locked" here is harmless: it simply re-runs a locker
           that is idempotent when the host is already locked. */
        if (!tr_lock_fire()) {
            fprintf(stderr, "tailremote: lock: no locker available; skipping lock-on-disconnect\n");
        }
    } else if (act == TR_LOCK_ACT_FIRE && suppress) {
        /* This zero-transition was the rotation itself: swallow the fire and drop
           the flag so a later genuine disconnect locks normally. */
        atomic_store(&host->lock_suppress, false);
    }
}

static bool refresh_tailscale_state(tr_host_t *host, bool force_query) {
    if (!host || host->cfg.direct_mode) return false;

    pthread_mutex_lock(&host->mu);
    bool stopping = host->stopping;
    bool serve_started = host->serve_started;
    bool no_serve = host->cfg.no_serve;
    uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
    uint16_t https_port = host->cfg.https_port;
    bool was_ready = host->ts.running && host->ts.url[0] != '\0' &&
                     (no_serve || serve_started) && host->ts.error[0] == '\0';
    pthread_mutex_unlock(&host->mu);

    if (stopping) return false;
    if (was_ready && !force_query) return false;

    tr_ts_status_t fresh;
    tr_tailscale_query(&fresh, https_port);
    if (fresh.running && fresh.url[0] == '\0' && fresh.error[0] == '\0') {
        snprintf(fresh.error, sizeof(fresh.error), "Tailscale MagicDNS URL unavailable");
    }

    pthread_mutex_lock(&host->mu);
    stopping = host->stopping;
    serve_started = host->serve_started;
    pthread_mutex_unlock(&host->mu);
    if (stopping) return false;

    if (fresh.running && fresh.url[0] != '\0') {
        if (!no_serve && !serve_started) {
            char serr[256] = {0};
            int serve_rc = tr_tailscale_serve_start(bound_port, https_port, serr, sizeof(serr));

            char prev_err[sizeof(host->ts.error)];
            const char *cur_err = serr[0] ? serr : "tailscale serve failed";
            pthread_mutex_lock(&host->mu);
            if (host->stopping) {
                pthread_mutex_unlock(&host->mu);
                if (serve_rc == 0) {
                    tr_tailscale_serve_stop(https_port);
                }
                return false;
            }
            snprintf(prev_err, sizeof(prev_err), "%s", host->ts.error);
            host->ts = fresh;
            if (fresh.hostname[0]) {
                snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
            }
            if (serve_rc == 0) {
                host->serve_started = true;
                host->serve_owned = true;
                snprintf(host->url, sizeof(host->url), "%s", fresh.url);
                pthread_mutex_unlock(&host->mu);
                if (!was_ready) {
                    char note[384];
                    snprintf(note, sizeof(note), "Listening at %s", fresh.url);
                    tr_omarchy_notify("TailRemote ready", note);
                }
                return false;
            }
            snprintf(host->ts.error, sizeof(host->ts.error), "%s", cur_err);
            host->serve_started = false;
            snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
            pthread_mutex_unlock(&host->mu);
            tr_serve_log_error_if_changed(stderr, prev_err, cur_err);
            return true;
        }

        pthread_mutex_lock(&host->mu);
        if (!host->stopping) {
            host->ts = fresh;
            snprintf(host->url, sizeof(host->url), "%s", fresh.url);
            if (fresh.hostname[0]) {
                snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
            }
        }
        pthread_mutex_unlock(&host->mu);
        return false;
    }

    pthread_mutex_lock(&host->mu);
    if (!host->stopping) {
        host->ts = fresh;
        host->serve_started = false;
        snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
        if (fresh.hostname[0]) {
            snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
        }
    }
    pthread_mutex_unlock(&host->mu);
    return true;
}

static void cleanup_idle_virtual_display(tr_host_t *host) {
    if (!host) return;
    char vdisp[64] = {0};
    uint64_t now = tr_host_now_ms();

    pthread_mutex_lock(&host->vdisp_mu);
    pthread_mutex_lock(&host->mu);
    bool should_remove = tr_vdisp_poll_cleanup(&host->vdisp, host_has_active_sessions_locked(host),
                                               now, TR_IDLE_VDISP_CLEANUP_MS, vdisp, sizeof(vdisp));
    pthread_mutex_unlock(&host->mu);

    if (should_remove && vdisp[0]) {
        tr_capture_remove_headless(vdisp);
    }
    pthread_mutex_unlock(&host->vdisp_mu);
}

static uint64_t run_update_check(tr_host_t *host, uint64_t now) {
    tr_update_info_t info;
    if (!tr_update_fetch(TAILREMOTE_VERSION, &host->update_stop, &info)) {
        return now + 30ULL * 60ULL * 1000ULL;
    }

    char notify_ver[64] = {0};
    pthread_mutex_lock(&host->mu);
    if (!host->stopping) {
        host->update = info;
        if (info.available && info.latest[0] &&
            strcmp(host->notified_update_version, info.latest) != 0) {
            snprintf(host->notified_update_version, sizeof(host->notified_update_version),
                     "%s", info.latest);
            snprintf(notify_ver, sizeof(notify_ver), "%s", info.latest);
        }
    }
    pthread_mutex_unlock(&host->mu);

    if (notify_ver[0]) {
        char body[192];
        snprintf(body, sizeof(body),
                 "TailRemote v%s is available. Click Update in the TailRemote panel to upgrade.",
                 notify_ver);
        (void)tr_omarchy_notify("TailRemote update available", body);
    }
    return now + 6ULL * 3600ULL * 1000ULL;
}

static void *reaper_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    uint64_t start_ms = tr_host_now_ms();
    uint64_t last_ts_check_ms = start_ms;
    const char *upd_env = getenv("TAILREMOTE_UPDATE_URL");
    uint64_t next_update_check_ms = start_ms + ((upd_env && upd_env[0]) ? 1000ULL : 5000ULL);
    bool ts_needs_recovery = false;

    pthread_mutex_lock(&host->mu);
    if (!host->cfg.direct_mode) {
        ts_needs_recovery = !host->ts.running || !host->ts.url[0] ||
                            (!host->cfg.no_serve && !host->serve_started) ||
                            host->ts.error[0] != '\0';
    }
    pthread_mutex_unlock(&host->mu);

    pthread_mutex_lock(&host->reaper_mu);
    while (!host->reaper_stop) {
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_mutex_lock(&host->mu);
        bool idle_pending = tr_vdisp_idle_pending(&host->vdisp);
        pthread_mutex_unlock(&host->mu);
        /* A lock-deferred privacy activation polls the lock state on the short
           tick so it activates promptly once the remote user unlocks. */
        bool privacy_retry = tr_host_privacy_deferred_pending(host);
        pthread_mutex_lock(&host->reaper_mu);
        if (host->reaper_stop) break;

        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t cur_ms = tr_host_now_ms();
        bool update_soon = (next_update_check_ms <= cur_ms + 2000ULL);
        ts.tv_sec += (idle_pending || update_soon || privacy_retry) ? 1 : (ts_needs_recovery ? 4 : 5);
        pthread_cond_timedwait(&host->reaper_cv, &host->reaper_mu, &ts);
        if (host->reaper_stop) break;
        pthread_mutex_unlock(&host->reaper_mu);

        tr_host_reap_stale_sessions(host);
        /* Runs only on this reap path (which already released privacy), never
           from tr_host_stop, so restart/upgrade never locks the machine. */
        tr_host_lock_tick(host);
        tr_host_privacy_deferred_tick(host);
        tr_host_privacy_reconcile_sessions(host);
        cleanup_idle_virtual_display(host);
        uint64_t now = tr_host_now_ms();
        bool periodic_check = (now >= last_ts_check_ms && (now - last_ts_check_ms) >= 30000ULL);
        if (ts_needs_recovery || periodic_check) {
            last_ts_check_ms = now;
            ts_needs_recovery = refresh_tailscale_state(host, periodic_check);
            tr_host_sync_direct_mdns(host);
        }
        if (now >= next_update_check_ms) {
            next_update_check_ms = run_update_check(host, tr_host_now_ms());
        }

        pthread_mutex_lock(&host->reaper_mu);
    }
    pthread_mutex_unlock(&host->reaper_mu);
    return NULL;
}

tr_host_t *tr_host_create(const tr_host_config_t *cfg) {
    if (!cfg) return NULL;
    tr_host_t *host = (tr_host_t *)calloc(1, sizeof(*host));
    if (!host) return NULL;

    host->cfg = *cfg;
    if (host->cfg.https_port == 0) host->cfg.https_port = TR_TS_DEFAULT_HTTPS_PORT;
    if (host->cfg.port == 0) host->cfg.port = 7442;

    if (cfg->web_dir && cfg->web_dir[0]) {
        snprintf(host->web_dir, sizeof(host->web_dir), "%s", cfg->web_dir);
    } else {
        snprintf(host->web_dir, sizeof(host->web_dir), "web");
    }

    if (gethostname(host->hostname, sizeof(host->hostname) - 1) != 0 || !host->hostname[0]) {
        snprintf(host->hostname, sizeof(host->hostname), "linux-host");
    }
    host->device_type = detect_device_type();

    host->direct_port = TR_DIRECT_DEFAULT_PORT;
    if (!cfg->direct_mode) {
        tr_direct_settings_t ds;
        tr_settings_load_direct(&ds);
        host->direct_want_enabled = tr_settings_resolve_direct_enabled(&ds, tr_tailscale_is_installed());
        if (tr_settings_is_valid_direct_port((int)ds.port, cfg->port)) {
            host->direct_port = ds.port;
        }
        if (ds.token[0]) {
            snprintf(host->direct_token, sizeof(host->direct_token), "%s", ds.token);
        }
    }
    if (cfg->direct_token && cfg->direct_token[0]) {
        snprintf(host->direct_token, sizeof(host->direct_token), "%s", cfg->direct_token);
    } else if (!host->direct_token[0]) {
        if (tr_host_generate_direct_token(host->direct_token, sizeof(host->direct_token)) != 0) {
            free(host);
            return NULL;
        }
    }

    pthread_mutex_init(&host->mu, NULL);
    pthread_mutex_init(&host->direct_ctrl_mu, NULL);
    pthread_mutex_init(&host->vdisp_mu, NULL);
    pthread_mutex_init(&host->sleep_inhibit_mu, NULL);
    pthread_mutex_init(&host->privacy_mu, NULL);
    pthread_mutex_init(&host->reaper_mu, NULL);
    pthread_condattr_t cv_attr;
    pthread_condattr_init(&cv_attr);
    pthread_condattr_setclock(&cv_attr, CLOCK_MONOTONIC);
    pthread_cond_init(&host->reaper_cv, &cv_attr);
    pthread_condattr_destroy(&cv_attr);
    tr_sleep_inhibit_init(&host->sleep_inhibit);
    tr_privacy_init(&host->privacy, &tr_privacy_hypr_ops);
    {
        char mpath[PATH_MAX];
        if (host_privacy_marker_path(mpath, sizeof(mpath))) {
            tr_privacy_set_marker_path(&host->privacy, mpath);
        }
    }
    char lock_mode_str[16];
    tr_settings_load_lock_on_disconnect(lock_mode_str, sizeof lock_mode_str);
    host->lock_mode = tr_lock_parse_mode(lock_mode_str);
    host->transfer = tr_transfer_create();
    host->input = tr_input_create();
    tr_omarchy_read_theme(&host->omarchy);
    return host;
}

/* --- clipboard watcher: propagate host clipboard changes to connected peers ---
   The client cannot observe the host clipboard by itself (it only fetches over
   HTTP on a paste round-trip), so a copy performed on the host never reaches the
   viewer on Linux. macOS and Windows push a 0x12 control frame on change; this
   watcher gives the Linux host the same behaviour. Only text is synced here. */
#define TR_CLIP_CLIPBOARD_POLL_MS 400ULL
#define TR_CLIP_CLIPBOARD_IDLE_MS 1500ULL

static bool host_has_active_session(tr_host_t *host) {
    bool any = false;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (s && atomic_load(&s->connected)) { any = true; break; }
    }
    pthread_mutex_unlock(&host->mu);
    return any;
}

static void host_broadcast_clipboard_text(tr_host_t *host, const uint8_t *text, size_t len) {
    tr_session_t *peers[TR_MAX_SESSIONS];
    int n = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (s && atomic_load(&s->connected)) peers[n++] = s;
    }
    pthread_mutex_unlock(&host->mu);
    for (int i = 0; i < n; ++i) {
        tr_host_media_send_clipboard_text(peers[i], text, len);
    }
}

static bool clipboard_mime_is_text(const char *mime) {
    return mime && (strncmp(mime, "text/", 5) == 0 || strcmp(mime, "UTF8_STRING") == 0);
}

static void *clipboard_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    tr_clipboard_sync_t sync_state;
    tr_clipboard_sync_init(&sync_state);
    bool had_session = false;

    while (!atomic_load(&host->clipboard_stop)) {
        uint64_t wait_ms = host_has_active_session(host) ? TR_CLIP_CLIPBOARD_POLL_MS
                                                          : TR_CLIP_CLIPBOARD_IDLE_MS;
        /* nanosleep takes a RELATIVE duration. */
        struct timespec ts = {
            .tv_sec = (time_t)(wait_ms / 1000ULL),
            .tv_nsec = (long)((wait_ms % 1000ULL) * 1000000ULL),
        };
        nanosleep(&ts, NULL);
        if (atomic_load(&host->clipboard_stop)) break;

        if (!host_has_active_session(host)) { had_session = false; continue; }

        /* A newly connected viewer should receive the current clipboard even if
           it has not changed since a previous session. */
        if (!had_session) {
            tr_clipboard_sync_free(&sync_state);
            tr_clipboard_sync_init(&sync_state);
            had_session = true;
        }

        char mime[128] = {0};
        uint8_t *data = NULL;
        size_t len = 0;
        if (tr_clipboard_read(mime, sizeof(mime), &data, &len) != 0 || !data) {
            free(data);
            continue;
        }
        if (clipboard_mime_is_text(mime) && tr_clipboard_sync_is_new(&sync_state, data, len)) {
            host_broadcast_clipboard_text(host, data, len);
        }
        free(data);
    }

    tr_clipboard_sync_free(&sync_state);
    return NULL;
}

int tr_host_start(tr_host_t *host) {
    if (!host) return -1;

    pthread_mutex_lock(&host->mu);
    host->stopping = false;
    pthread_mutex_unlock(&host->mu);

    if (!host->cfg.direct_mode) {
        if (!tr_host_generate_random_hex(host->local_key, TR_LOCAL_KEY_BYTES) ||
            !tr_settings_write_local_key(host->local_key)) {
            host->local_key[0] = '\0';
            return -1;
        }
        host->local_key_written = true;
    }

    /* Crash recovery: a leftover marker means the previous run died while
       privacy was active and left the physical display hidden. Restore it
       before serving any session. Also run recovery even with no marker, so a
       crash during headless creation (before the marker could be persisted)
       still cleans up stranded privacy headlesses. INVARIANT: this must run
       before the host creates its own `--headless` capture headless below, and
       passes that headless name as an exclusion so recovery can never remove
       it. */
    {
        char mpath[PATH_MAX];
        bool have_marker_path = host_privacy_marker_path(mpath, sizeof(mpath));
        if (have_marker_path) {
            tr_privacy_set_marker_path(&host->privacy, mpath);
        }
        bool marker_present = have_marker_path && tr_privacy_marker_present(mpath);
        /* Clear the marker only when recovery fully restored the display;
           otherwise keep it so a later start retries. The exclude must be the
           host's own capture headless so recovery can never remove it: the
           headless is created below, so at this point its name is only known
           when a previous run recorded one; otherwise fall back to the default
           name tr_capture_ensure_headless uses when given none. */
        const char *exclude = host->vdisp.name[0] ? host->vdisp.name : "TAILREMOTE";
        /* Load the persisted per-monitor map so recovery restores each
           workspace to its exact monitor and original id. A missing or
           malformed map is non-fatal: recovery then falls back to naming/block
           reconstruction (the controller preserves ops + marker path either
           way). */
        if (marker_present) {
            (void)tr_privacy_marker_load(mpath, &host->privacy);
        }
        if (tr_privacy_recover(&host->privacy, exclude) == 0 && marker_present) {
            tr_privacy_marker_set(mpath, false);
        }
    }

    if (host->cfg.headless) {
        tr_display_t d[4];
        if (tr_capture_list_displays(d, 4) <= 0) {
            char name[64] = {0};
            if (tr_capture_ensure_headless(NULL, 1920, 1080, 60, 1.0f,
                                           name, sizeof(name), NULL) == 0) {
                tr_vdisp_record_startup(&host->vdisp, name);
            }
        }
    }

    tr_tailscale_query(&host->ts, host->cfg.https_port);
    if (host->ts.hostname[0]) {
        snprintf(host->hostname, sizeof(host->hostname), "%s", host->ts.hostname);
    }

    if (tr_host_start_http(host) != 0) {
        if (host->local_key_written) {
            tr_settings_remove_local_key(host->local_key);
            host->local_key_written = false;
        }
        return -1;
    }

    uint16_t bound_port = tailhttp_port(host->http);
    if (host->cfg.direct_mode) {
        char ips[4][64];
        size_t n = tr_tailscale_local_ipv4s(ips, 4);
        tr_host_format_direct_share_url(n > 0 ? ips[0] : "127.0.0.1", bound_port,
                                        host->direct_token, host->url, sizeof(host->url));
    } else if (host->ts.running && host->ts.url[0] && !host->cfg.no_serve) {
        char serr[256] = {0};
        if (tr_tailscale_serve_start(bound_port, host->cfg.https_port, serr, sizeof(serr)) == 0) {
            host->serve_started = true;
            host->serve_owned = true;
            snprintf(host->url, sizeof(host->url), "%s", host->ts.url);
        } else {
            const char *cur_err = serr[0] ? serr : "tailscale serve failed";
            pthread_mutex_lock(&host->mu);
            snprintf(host->ts.error, sizeof(host->ts.error), "%s", cur_err);
            snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
            pthread_mutex_unlock(&host->mu);
            tr_serve_log_error_if_changed(stderr, "", cur_err);
        }
    } else if (host->ts.running && host->ts.url[0]) {
        snprintf(host->url, sizeof(host->url), "%s", host->ts.url);
    } else {
        if (host->ts.running && !host->ts.url[0] && !host->ts.error[0]) {
            snprintf(host->ts.error, sizeof(host->ts.error), "Tailscale MagicDNS URL unavailable");
        }
        snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
    }

    if (!host->cfg.direct_mode && host->direct_want_enabled) {
        uint16_t dp = host->direct_port ? host->direct_port : TR_DIRECT_DEFAULT_PORT;
        tailhttp_server_t *srv = tr_host_start_direct_listener(host, dp);
        pthread_mutex_lock(&host->mu);
        if (srv) {
            host->direct_http = srv;
            host->direct_port = tailhttp_port(srv);
            host->direct_error[0] = '\0';
        } else {
            snprintf(host->direct_error, sizeof(host->direct_error),
                     "Failed to bind Direct Network port %u.", (unsigned)dp);
        }
        pthread_mutex_unlock(&host->mu);
    }

    tr_host_sync_direct_mdns(host);

    host->reaper_stop = false;
    atomic_store(&host->update_stop, false);
    if (pthread_create(&host->reaper_thread, NULL, reaper_thread_main, host) == 0) {
        host->reaper_started = true;
    }

    atomic_store(&host->clipboard_stop, false);
    if (pthread_create(&host->clipboard_thread, NULL, clipboard_thread_main, host) == 0) {
        host->clipboard_started = true;
    }

    char note[384];
    snprintf(note, sizeof(note), "Listening at %s", host->url);
    tr_omarchy_notify("TailRemote ready", note);
    return 0;
}

void tr_host_stop(tr_host_t *host) {
    if (!host) return;
    atomic_store(&host->update_stop, true);
    pthread_mutex_lock(&host->mu);
    host->stopping = true;
    pthread_mutex_unlock(&host->mu);
    if (host->reaper_started) {
        pthread_mutex_lock(&host->reaper_mu);
        host->reaper_stop = true;
        pthread_cond_broadcast(&host->reaper_cv);
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_join(host->reaper_thread, NULL);
        host->reaper_started = false;
    }
    if (host->clipboard_started) {
        atomic_store(&host->clipboard_stop, true);
        pthread_join(host->clipboard_thread, NULL);
        host->clipboard_started = false;
    }
    /* Stop main control server before direct_http */
    if (host->http) {
        tailhttp_stop(host->http);
        tailhttp_destroy(host->http);
        host->http = NULL;
    }
    if (host->local_key_written) {
        tr_settings_remove_local_key(host->local_key);
        host->local_key_written = false;
    }
    tr_host_sync_direct_mdns(host);
    if (host->direct_http) {
        tailhttp_stop(host->direct_http);
        tailhttp_destroy(host->direct_http);
        host->direct_http = NULL;
        host->direct_port = 0;
    }
    if (host->serve_owned || host->serve_started) {
        tr_tailscale_serve_stop(host->cfg.https_port);
        host->serve_started = false;
        host->serve_owned = false;
    }
    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            tr_session_t *s = host->sessions[i];
            tr_host_detach_session_locked(host, s);
            to_close[close_count++] = s;
        }
    }
    tr_host_refresh_idle_inhibit_locked(host);
    pthread_mutex_unlock(&host->mu);

    for (int i = 0; i < close_count; ++i) {
        tr_host_teardown_session_resources(to_close[i]);
    }
    tr_host_sync_sleep_inhibit(host);

    /* Restore the physical display on clean shutdown; the reaper (the normal
       release path) is already stopped by this point. tr_privacy_deactivate
       also releases the physical-input grab (unblock_input), so a stop can
       never leave the keyboard/pointer dead. Clear the crash marker so this
       clean exit is not misread as a crash on next start — but only when the
       restore actually succeeded; a failure leaves it for recovery. */
    pthread_mutex_lock(&host->privacy_mu);
    int restore_rc = tr_privacy_deactivate(&host->privacy);
    pthread_mutex_unlock(&host->privacy_mu);
    if (restore_rc == 0) host_privacy_marker_write(false);

    if (host->vdisp.name[0]) {
        tr_capture_remove_headless(host->vdisp.name);
        tr_vdisp_clear(&host->vdisp);
    }
}

void tr_host_destroy(tr_host_t *host) {
    if (!host) return;
    tr_host_stop(host);
    if (host->input) tr_input_destroy(host->input);
    if (host->transfer) tr_transfer_destroy(host->transfer);
    pthread_cond_destroy(&host->reaper_cv);
    pthread_mutex_destroy(&host->reaper_mu);
    pthread_mutex_destroy(&host->sleep_inhibit_mu);
    pthread_mutex_destroy(&host->privacy_mu);
    pthread_mutex_destroy(&host->vdisp_mu);
    pthread_mutex_destroy(&host->direct_ctrl_mu);
    pthread_mutex_destroy(&host->mu);
    free(host);
}

uint16_t tr_host_http_port(const tr_host_t *host) {
    return (host && host->http) ? tailhttp_port(host->http) : 0;
}

const char *tr_host_url(const tr_host_t *host) {
    return host ? host->url : "";
}

static void pick_primary_lan_ip(char *out, size_t cap) {
    out[0] = '\0';
    tr_lan_iface_t lans[16];
    if (tr_wol_active_lan_interfaces(lans, 16) > 0 && lans[0].ip[0]) {
        snprintf(out, cap, "%s", lans[0].ip);
        return;
    }
    char ips[8][64];
    size_t n = tr_tailscale_local_ipv4s(ips, 8);
    for (size_t i = 0; i < n; ++i) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (sscanf(ips[i], "%u.%u.%u.%u", &a, &b, &c, &d) == 4 &&
            !(a == 169 && b == 254) && !(a == 100 && b >= 64 && b <= 127)) {
            snprintf(out, cap, "%s", ips[i]);
            return;
        }
    }
    if (n > 0) snprintf(out, cap, "%s", ips[0]);
}

void tr_host_sync_direct_mdns(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->direct_ctrl_mu);
    pthread_mutex_lock(&host->mu);
    bool ts_active = !host->stopping && !host->cfg.direct_mode && host->ts.running &&
                     host->ts.url[0] != '\0' && (host->cfg.no_serve || host->serve_started) &&
                     host->ts.error[0] == '\0';
    bool direct_active = !host->stopping &&
                         ((host->cfg.direct_mode && host->http != NULL) || host->direct_http != NULL);
    uint16_t ts_port = host->cfg.https_port ? host->cfg.https_port : TR_TS_DEFAULT_HTTPS_PORT;
    uint16_t direct_port = host->cfg.direct_mode
                               ? (host->http ? tailhttp_port(host->http) : host->cfg.port)
                               : (host->direct_http ? tailhttp_port(host->direct_http) : host->direct_port);
    char ts_url[256] = {0};
    if (ts_active) snprintf(ts_url, sizeof(ts_url), "%s", host->ts.url);
    char hostname[128];
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    pthread_mutex_unlock(&host->mu);

    if (ts_active && !tr_tailscale_serve_is_active(ts_port)) {
        ts_active = false;
        ts_url[0] = '\0';
    }
    uint16_t port = ts_active ? ts_port : (direct_active ? direct_port : 0);
    if ((!ts_active && !direct_active) || port == 0) {
        tr_mdns_stop(host->direct_mdns);
        host->direct_mdns = NULL;
        pthread_mutex_unlock(&host->direct_ctrl_mu);
        return;
    }

    tr_mdns_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.display_name, sizeof(cfg.display_name), "%s", hostname);
    pick_primary_lan_ip(cfg.host_ip, sizeof(cfg.host_ip));
    cfg.port = port;
    if (ts_url[0]) snprintf(cfg.url, sizeof(cfg.url), "%s", ts_url);
    else snprintf(cfg.scheme, sizeof(cfg.scheme), "http");
    if (!tr_mdns_matches(host->direct_mdns, &cfg)) {
        tr_mdns_stop(host->direct_mdns);
        host->direct_mdns = tr_mdns_start(&cfg);
    }
    pthread_mutex_unlock(&host->direct_ctrl_mu);
}

const char *tr_host_direct_token(const tr_host_t *host) {
    return host ? host->direct_token : "";
}
