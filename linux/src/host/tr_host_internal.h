#pragma once

#include "tr_host.h"
#include "tr_capture_fit.h"
#include "tr_vdisp_state.h"
#include "tr_update.h"
#include "tr_audio.h"
#include "tr_capture.h"
#include "tr_encoder.h"
#include "tr_privacy.h"
#include "tr_lock.h"
#include "tailhttp/tailhttp.h"
#include "tr_input.h"
#include "tr_json.h"
#include "tr_omarchy.h"
#include "tr_tailscale.h"
#include "mdns/tr_mdns.h"
#include "transfer/tr_transfer.h"
#include "tailrtc.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>

#define TR_MAX_SESSIONS              8
#define TR_MAX_DISPLAYS              16
#define TR_MAX_AUTH_TRACK            64

typedef struct {
    bool active;
    uint64_t id;
    char owner[64];
    char client_id[65];
    bool invalidated;
    bool replaced;
} pending_offer_t;

typedef struct {
    char ip[64];
    int fails;
    uint64_t window_start_ms;
} auth_fail_entry_t;

typedef struct tr_session {
    bool in_use;
    char id[40];
    char owner[64];
    char client_id[65];
    char display_id[64];
    char host_ip[64];
    bool direct;
    int fps;
    uint32_t max_bitrate_bps;
    bool show_cursor;
    bool clipboard_ready;
    uint64_t clipboard_revision;
    bool audio_enabled;
    tr_codec_t codec;
    tr_capture_limits_t capture_limits;
    uint32_t max_capture_width;
    uint32_t max_capture_height;
    int enc_fps;

    struct tr_host *host;
    tailrtc_t *rtc;
    tr_capture_t *cap;
    tr_encoder_t *enc;
    tr_audio_t *audio;
    tr_input_t *input;

    pthread_mutex_t media_mu;
    atomic_bool force_idr;
    atomic_bool connected;
    atomic_bool pacer_active;
    atomic_bool tearing_down;
    atomic_bool capture_dmabuf;
    atomic_bool codec_mismatch;
    atomic_uint_least32_t pending_bitrate_bps;
    atomic_bool pending_bitrate_dirty;
    atomic_uint_fast64_t frames_encoded;
    atomic_uint_fast64_t disconnected_ms;
    uint64_t created_ms;
    double total_encode_sec;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t target_bitrate_bps;
    char backend[64];
    char last_error[128];
    bool codec_renegotiate_sent;
    int64_t first_video_pts_us;
    int64_t first_audio_pts_us;
    uint32_t last_pointer_seq;
} tr_session_t;

struct tr_host {
    tr_host_config_t cfg;
    char web_dir[PATH_MAX];
    char hostname[128];
    const char *device_type;
    char direct_token[65];
    char local_key[65];
    bool local_key_written;
    char url[320];
    tr_vdisp_state_t vdisp;
    bool serve_started;
    bool serve_owned;

    tailhttp_server_t *http;
    tailhttp_server_t *direct_http;
    tr_mdns_t *direct_mdns;
    uint16_t direct_port;
    bool direct_want_enabled;
    char direct_error[192];
    tr_transfer_t *transfer;
    tr_input_t *input;
    tr_ts_status_t ts;
    tr_omarchy_theme_t omarchy;
    tr_sleep_inhibit_t sleep_inhibit;
    tr_lock_mode_t lock_mode;   /* loaded once at create; immutable after */
    /* Request the lock tick to swallow its next zero-gap. Set by control-plane
       detach paths (token rotation in tr_host_http.c) whose momentary empty
       session table must not be read as a "last session left" transition.
       Written off the reaper thread, so an atomic. */
    atomic_bool lock_suppress;
    /* The fields below are touched only by the reaper thread. */
    tr_lock_state_t lock_state;
    tr_privacy_t privacy;
    tr_update_info_t update;
    bool update_launching;
    uint64_t update_launch_ms;
    char notified_update_version[64];

    pthread_mutex_t mu;
    pthread_mutex_t direct_ctrl_mu;
    pthread_mutex_t vdisp_mu;
    pthread_mutex_t sleep_inhibit_mu;
    pthread_mutex_t privacy_mu;
    /* One-shot for the host lifetime: set after activation is skipped because
       the host was locked, so the notice logs once rather than per offer.
       Protected by privacy_mu. */
    bool privacy_lock_skip_logged;
    /* Set when privacy activation was deferred because the host was locked;
       the reaper retries activation once the host unlocks while a session is
       still live, then moves the session onto the privacy headless output.
       Protected by privacy_mu. */
    bool privacy_deferred;
    /* Earliest monotonic-ms retry after a failed deferred activation attempt.
       Protected by privacy_mu. */
    uint64_t privacy_deferred_retry_ms;
    bool stopping;
    uint64_t direct_auth_gen;
    int pending_offers;
    uint64_t next_pending_offer_id;
    pending_offer_t pending_offers_list[TR_MAX_SESSIONS];
    tr_session_t *sessions[TR_MAX_SESSIONS];
    auth_fail_entry_t auth_fails[TR_MAX_AUTH_TRACK];
    char last_session_error[256];

    pthread_t reaper_thread;
    bool reaper_started;
    pthread_mutex_t reaper_mu;
    pthread_cond_t reaper_cv;
    bool reaper_stop;
    atomic_bool update_stop;

    pthread_t clipboard_thread;
    bool clipboard_started;
    atomic_bool clipboard_stop;
};

/* tr_host.c */
uint64_t tr_host_now_ms(void);
bool tr_host_generate_random_hex(char *out, size_t nbytes);
int tr_host_generate_direct_token(char *out, size_t cap);
bool tr_host_is_short_direct_token(const char *token);
bool tr_host_direct_token_matches(const char *candidate, const char *expected);
void tr_host_format_direct_share_url(const char *ip, uint16_t port, const char *token,
                                     char *out, size_t cap);
void tr_host_refresh_idle_inhibit_locked(tr_host_t *host);
void tr_host_sync_sleep_inhibit(tr_host_t *host);
void tr_host_privacy_maybe_activate(tr_host_t *host);
void tr_host_privacy_maybe_release(tr_host_t *host);
/* Whether a lock-deferred privacy activation is waiting for the host to
   unlock (for the reaper's short-tick decision). */
bool tr_host_privacy_deferred_pending(tr_host_t *host);
/* Reaper-thread only: when a deferred privacy activation is pending, sample the
   lock state and activate privacy once the host is unlocked with a live session. */
void tr_host_privacy_deferred_tick(tr_host_t *host);
/* Move any session still capturing a different output onto the active privacy
   headless (privacy is authoritative). No-op while privacy is inactive. */
void tr_host_privacy_reconcile_sessions(tr_host_t *host);
/* Rebuild the privacy cover message from live host/session state and push it to
   the surface (set_message copies + wakes the render loop; it is the only thing
   that touches Wayland). Safe to call from any host thread and while inactive. */
void tr_host_privacy_refresh_message(tr_host_t *host);
bool tr_host_privacy_snapshot(tr_host_t *host, char *headless_out, size_t cap);
/* Resolve a requested display through the privacy map under privacy_mu.
   Returns false (out emptied) when privacy is inactive or unresolved. */
bool tr_host_privacy_effective_display(tr_host_t *host, const char *requested, char *out, size_t cap);
/* Copy the active per-monitor privacy map under privacy_mu. Returns the count
   copied (0 when inactive); sets *primary_index to the primary entry index. */
int tr_host_privacy_monitors(tr_host_t *host, tr_privacy_monitor_t *out, int cap,
                             int *primary_index);
/* True while privacy is active and `id` is one of its streamed headless ids. */
bool tr_host_privacy_is_headless(tr_host_t *host, const char *id);
bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s);
void tr_host_wake_reaper(tr_host_t *host);
bool tr_host_update_idle_state_locked(tr_host_t *host);
void tr_host_reap_stale_sessions(tr_host_t *host);
/* Ask the lock tick to swallow its next zero-gap (token rotation and similar
   control-plane churn). Set off the reaper thread; consumed atomically by
   tr_host_lock_tick. */
void tr_host_lock_suppress(tr_host_t *host);
/* Reaper-thread only: advance the lock-on-disconnect state machine one tick.
   Runs only on the reap path, so a stop/restart/upgrade never locks. */
void tr_host_lock_tick(tr_host_t *host);

/* tr_host_http.c */
void tr_host_get_caller_ip(const tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req,
                           char *out, size_t cap);
bool tr_host_is_local_request(const tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req);
tailhttp_server_t *tr_host_start_direct_listener(tr_host_t *host, uint16_t port);
void tr_host_sync_direct_mdns(tr_host_t *host);
int tr_host_start_http(tr_host_t *host);

/* tr_host_status.c */
void tr_host_write_display_json(tr_jb_t *jb, const tr_display_t *d);
void tr_host_write_privacy_display_json(tr_jb_t *jb, const tr_display_t *d, const char *label,
                                        bool primary);
void tr_host_handle_status(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req);
void tr_host_handle_update_install(tr_host_t *host, tailhttp_conn_t *conn);
void tr_host_handle_index_html(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                               bool is_direct_req, bool inline_status, const char *extra_headers);
void tr_host_handle_device(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req);
void tr_host_handle_wake(tr_host_t *host, tailhttp_conn_t *conn,
                         const tailhttp_req_t *req, bool is_direct_req, bool local);

/* tr_host_peers.c */
void tr_host_handle_peers(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);

/* tr_host_media.c */
void tr_host_media_on_datachannel_open(tr_session_t *s, const char *label);
void tr_host_media_on_datachannel_message(tr_session_t *s, const uint8_t *data, size_t len);
tailrtc_t *tr_host_create_rtc(tr_session_t *s);
tr_capture_t *tr_host_create_capture(tr_session_t *s);
void tr_host_start_audio(tr_session_t *s);
void tr_host_teardown_session_resources(tr_session_t *s);

/* Clipboard text larger than this is sent as a 0x12 "fetch" frame instead of
   inlined into the datachannel message. */
#define TR_HOST_CLIPBOARD_INLINE_MAX (1u << 20)

/* Push a clipboard-text change to one session (inline 0x12 frame, or a fetch
   frame when the text is too large to inline). */
void tr_host_media_send_clipboard_text(tr_session_t *s, const uint8_t *text, size_t len);

/* tr_host_offer.c */
void tr_host_handle_offer(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                          bool is_direct_req, uint64_t offer_direct_gen);

/* tr_host_sessions.c */
bool tr_host_parse_valid_fps(const tr_jv_t *v, int *out);
bool tr_host_parse_bitrate_limit(const tr_jv_t *obj, uint32_t *out);
/* Stop s's capture and restart it on disp_id, updating s->display_id and the
   input target and forcing a keyframe. Caller holds host->mu. Returns 0 on
   success. */
int tr_host_switch_session_display_locked(tr_session_t *s, const char *disp_id);
void tr_host_handle_control_state(tr_host_t *host, tailhttp_conn_t *conn,
                                  const tailhttp_req_t *req, bool is_direct_req);
void tr_host_handle_session_routes(tr_host_t *host, tailhttp_conn_t *conn,
                                   const tailhttp_req_t *req, bool is_direct_req);
void tr_host_handle_displays(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);

/* tr_host_transfer.c */
void tr_host_handle_drop_target(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
void tr_host_handle_clipboard(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
void tr_host_handle_upload(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
