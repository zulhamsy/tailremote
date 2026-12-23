/* Opaque privacy cover on every physical output: each output gets a fullscreen,
 * pass-through zwlr-layer-shell surface on the OVERLAY layer. Every buffer is
 * always filled a solid dark colour first; when a message has been set and the
 * panel's Cairo renderer is available its resolved lines are drawn centred on
 * top. Any failure leaves the solid fill — a cover is never transparent. See
 * tr_privacy_surface.h for the contract. OVERLAY (not TOP) so a bar/shell
 * restart that remaps its own TOP-layer surfaces cannot re-expose a strip.
 *
 * The module owns a single Wayland connection shared by every cover. While a
 * cover is up one dispatch-loop thread (ps_loop) owns that connection: it reads
 * events (layer configure/closed, wl_buffer.release), re-renders every cover
 * about once a second so the live {now} clock ticks, and re-attaches a free
 * buffer from each cover's two-buffer pool (a buffer is only rebuilt/re-attached
 * after the compositor has released it). A layer-shell `closed` (e.g. a shell or
 * compositor reload) marks that cover for re-map; the tick re-creates its layer
 * surface and paints it again, retiring the slot cleanly if the re-map keeps
 * failing. tr_privacy_surface_draw() /
 * tr_privacy_surface_draw_all() start the thread once;
 * tr_privacy_surface_clear() / _clear_all() stop and join it before tearing the
 * connection down. The redraw thread and the teardown path never hold each
 * other's locks, so clear never deadlocks.
 *
 * Each buffer is allocated at its output's physical scale and
 * wl_surface_set_buffer_scale() is set accordingly, so text is crisp on HiDPI.
 * A failed map (or a failure to attach an opaque buffer) is reported to the
 * caller, which treats it as non-fatal. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tr_privacy_surface.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "host/tr_privacy_text.h"
#include "tr_hypr.h"
#include "tr_panel_internal.h"
#include "tr_privacy_surface_pure.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define TR_PRIVACY_SURFACE_NS "tailremote-privacy"
/* Monitor entries queried from Hyprland before the headless filter. Kept larger
 * than TR_PRIVACY_SURFACE_MAX_OUTPUTS so headless entries cannot crowd out a
 * physical output from the capped cover list. */
#define TR_PRIVACY_SURFACE_MON_LIST_MAX 64
#define PS_MSG_TMPL_CAP 1024
#define PS_NBUF 2
#define PS_TICK_MS 1000
/* Consecutive failed re-maps of a compositor-dismissed cover before the slot is
 * torn down and retired. */
#define PS_REMAP_MAX_ATTEMPTS 3

#define PS_FONT_FAMILY "sans-serif"

/* Solid, fully opaque near-black. ARGB8888, little-endian bytes B G R A. */
static const uint32_t TR_PRIVACY_FILL = 0xFF101014u;

/* Message colours (first line, remaining lines). */
static const tr_rgba_t PS_FG = { 0.94, 0.94, 0.96, 1.0 };
static const tr_rgba_t PS_FG_SECONDARY = { 0.62, 0.63, 0.70, 1.0 };

/* One shm buffer of a cover's double-buffered pool. `busy` is true while the
 * compositor may still read it (set on attach, cleared by wl_buffer.release). */
typedef struct {
    struct wl_buffer *wl;
    void *data;
    size_t size;
    bool busy;
    int w_logical;
    int h_logical;
    int scale;
} ps_buf_t;

typedef struct {
    struct wl_output *output;
    char name[64];
    int scale;
} tr_ps_output_t;

/* One cover: its own layer surface + double-buffered pool on `name`. All covers
 * share the connection, compositor, shm and message state in g_ps. */
typedef struct {
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;

    ps_buf_t bufs[PS_NBUF];

    char name[64];
    int target_scale;

    /* Configure geometry the buffers are laid out for. */
    int cfg_w;
    int cfg_h;
    int cfg_scale;
    bool configured;

    /* Set by ls_closed when the compositor dismisses the layer surface (e.g. a
       shell/compositor reload). The render tick re-maps the slot; cleared once a
       new surface has been committed. `remap_attempts` counts consecutive
       failures and retires the slot when it reaches PS_REMAP_MAX_ATTEMPTS. */
    bool remap;
    int remap_attempts;
    /* Torn down and skipped for the rest of the session (a re-map could not be
       re-created). The slot stays in g_covers[] so teardown still sees it. */
    bool retired;
} ps_cover_t;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    uint32_t compositor_ver;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    uint32_t layer_shell_ver;

    tr_ps_output_t outputs[TR_PRIVACY_SURFACE_MAX_OUTPUTS];
    int output_count;

    bool active;

    /* Message state + renderer. Persists across teardown so re-activating a
       cover keeps the message. */
    bool gfx_ok;
    tr_gfx_t gfx;
    bool msg_set;
    char msg_tmpl[PS_MSG_TMPL_CAP];
    tr_privacy_text_ctx_t msg_ctx;
} tr_ps_t;

static tr_ps_t g_ps;

/* The mapped covers (one per selected, non-headless output). g_cover_count is
 * only mutated with the loop stopped (setup before start; teardown after join)
 * and is read by the loop under g_ps_mu. */
static ps_cover_t g_covers[TR_PRIVACY_SURFACE_MAX_OUTPUTS];
static int g_cover_count;

static pthread_mutex_t g_ps_mu = PTHREAD_MUTEX_INITIALIZER;

/* Dispatch-loop thread state. g_loop_mu only guards the start/stop handshake and
 * the wake pipe; it is never held while joining, and the loop never takes
 * g_ps_mu while dispatching. */
static pthread_t g_loop_thread;
static pthread_mutex_t g_loop_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_loop_started;
static bool g_loop_stop;
static int g_wake_rd = -1;
static int g_wake_wr = -1;

/* ---- shm buffers ---------------------------------------------------------- */

static int ps_create_shm_fd(size_t size) {
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, TR_PRIVACY_SURFACE_NS, 1U /* MFD_CLOEXEC */);
#endif
    if (fd < 0) {
        char name[64];
        snprintf(name, sizeof(name), "/tailremote-privacy-%d", (int)getpid());
        fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            shm_unlink(name);
            int flags = fcntl(fd, F_GETFD, 0);
            if (flags >= 0) (void)fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
        }
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Compositor has finished with this buffer; it is safe to reuse. Runs in the
 * dispatch thread (the loop, or the setup path before the loop starts), which is
 * also the only reader of `busy`, so no lock is needed. */
static void ps_buf_release(void *data, struct wl_buffer *wl) {
    (void)wl;
    ps_buf_t *b = (ps_buf_t *)data;
    b->busy = false;
}

static const struct wl_buffer_listener g_buf_listener = {
    .release = ps_buf_release,
};

static void ps_destroy_buffer(ps_buf_t *b) {
    if (b->wl) {
        wl_buffer_destroy(b->wl);
        b->wl = NULL;
    }
    if (b->data && b->size > 0) {
        munmap(b->data, b->size);
    }
    b->data = NULL;
    b->size = 0;
    b->busy = false;
    b->w_logical = 0;
    b->h_logical = 0;
    b->scale = 1;
}

static void ps_destroy_buffers(ps_cover_t *c) {
    for (int i = 0; i < PS_NBUF; ++i) ps_destroy_buffer(&c->bufs[i]);
}

/* Allocate and fill one opaque buffer for a w x h logical surface at `scale`
 * (physical pixels). */
static bool ps_create_buffer(ps_buf_t *b, int w, int h, int scale) {
    if (w <= 0 || h <= 0) return false;
    int pw = 0, ph = 0, stride = 0;
    tr_privacy_physical_size(w, h, scale, &pw, &ph, &stride);
    if (pw <= 0 || ph <= 0 || stride <= 0) return false;
    size_t size = (size_t)stride * (size_t)ph;
    int fd = ps_create_shm_fd(size);
    if (fd < 0) return false;

    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return false;
    }
    uint32_t *px = (uint32_t *)mem;
    size_t count = (size_t)pw * (size_t)ph;
    for (size_t i = 0; i < count; ++i) px[i] = TR_PRIVACY_FILL;

    struct wl_shm_pool *pool = wl_shm_create_pool(g_ps.shm, fd, (int32_t)size);
    close(fd);
    if (!pool) {
        munmap(mem, size);
        return false;
    }
    struct wl_buffer *wl =
        wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!wl) {
        munmap(mem, size);
        return false;
    }

    b->wl = wl;
    b->data = mem;
    b->size = size;
    b->busy = false;
    b->w_logical = w;
    b->h_logical = h;
    b->scale = scale;
    wl_buffer_add_listener(wl, &g_buf_listener, b);
    return true;
}

/* The scale to render at, clamped and gated on compositor support for
 * wl_surface.set_buffer_scale (v3). */
static int ps_effective_scale(int target_scale) {
    if (g_ps.compositor_ver < 3) return 1;
    return tr_privacy_clamp_scale(target_scale);
}

/* True when the pool already holds buffers laid out for this geometry. */
static bool ps_buffers_match(const ps_cover_t *c, int w, int h, int scale) {
    for (int i = 0; i < PS_NBUF; ++i) {
        const ps_buf_t *b = &c->bufs[i];
        if (!b->wl || b->w_logical != w || b->h_logical != h || b->scale != scale) {
            return false;
        }
    }
    return true;
}

/* True when the compositor may still be reading at least one buffer. */
static bool ps_any_busy(const ps_cover_t *c) {
    for (int i = 0; i < PS_NBUF; ++i) {
        if (c->bufs[i].busy) return true;
    }
    return false;
}

/* Ensure a cover's pool holds buffers for this geometry. Rebuilds only when
 * every buffer is free, so a buffer the compositor still reads is never
 * destroyed under it. Returns true when the pool matches the requested
 * geometry. */
static bool ps_ensure_buffers(ps_cover_t *c, int w, int h, int scale) {
    scale = tr_privacy_clamp_scale(scale);
    if (ps_buffers_match(c, w, h, scale)) return true;
    if (ps_any_busy(c)) return false; /* defer: cannot rebuild safely yet */

    ps_destroy_buffers(c);
    if (g_ps.compositor_ver >= 3 && c->surface) {
        wl_surface_set_buffer_scale(c->surface, scale);
    }
    for (int i = 0; i < PS_NBUF; ++i) {
        if (!ps_create_buffer(&c->bufs[i], w, h, scale)) {
            ps_destroy_buffers(c);
            return false;
        }
    }
    return true;
}

/* ---- text painting -------------------------------------------------------- */

/* Bounded, NUL-safe copy of a possibly-unterminated source field: copies up to
   cap-1 bytes (stopping early at a NUL) and always terminates. */
static void copy_field(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    }
    dst[i] = '\0';
}

/* Fill `b` opaque, then draw the resolved message centred when a message is set
   and Cairo is loaded. On ANY failure this returns having left (or restored) the
   solid dark fill — the cover stays fully opaque. Logical sizes are used for
   layout; `scale` maps them onto the physical buffer. */
static void ps_paint(ps_buf_t *b, int w_logical, int h_logical, int scale) {
    if (!b || !b->data || w_logical <= 0 || h_logical <= 0) return;
    if (scale < 1) scale = 1;
    int phys_w = 0, phys_h = 0, stride = 0;
    tr_privacy_physical_size(w_logical, h_logical, scale, &phys_w, &phys_h, &stride);
    if (phys_w <= 0 || phys_h <= 0 || stride <= 0) return;

    size_t count = (size_t)phys_w * (size_t)phys_h;
    if (b->size < count * sizeof(uint32_t)) return; /* too small: keep fill */
    uint32_t *px = (uint32_t *)b->data;
    for (size_t i = 0; i < count; ++i) px[i] = TR_PRIVACY_FILL;

    if (!g_ps.msg_set || !g_ps.gfx_ok) return; /* solid cover only */

    char now[16] = "";
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) {
        strftime(now, sizeof now, "%H:%M", &tmv);
    }

    char text[1024];
    if (!tr_privacy_text_resolve(g_ps.msg_tmpl, &g_ps.msg_ctx, now, text,
                                 sizeof text) ||
        !text[0]) {
        return;
    }

    char lines[TR_PRIVACY_TEXT_MAX_LINES][TR_PRIVACY_TEXT_LINE_CAP];
    int n = tr_privacy_text_split_lines(text, lines);
    if (n <= 0) return;

    cairo_surface_t *surf = g_ps.gfx.image_surface_create_for_data(
        (unsigned char *)px, TR_CAIRO_FORMAT_ARGB32, phys_w, phys_h, stride);
    if (!surf) return;
    cairo_t *cr = g_ps.gfx.create(surf);
    if (!cr) {
        g_ps.gfx.surface_destroy(surf);
        return;
    }
    g_ps.gfx.scale(cr, (double)scale, (double)scale);

    tr_text_style_t style_first = { PS_FONT_FAMILY, 30.0, TR_PANGO_WEIGHT_BOLD,
                                    TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_NONE };
    tr_text_style_t style_rest = { PS_FONT_FAMILY, 17.0, TR_PANGO_WEIGHT_NORMAL,
                                   TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_NONE };

    const double margin = 40.0;
    const double gap = 10.0;
    double max_w = (double)w_logical - 2.0 * margin;
    if (max_w < 1.0) max_w = 1.0;

    double heights[TR_PRIVACY_TEXT_MAX_LINES];
    double total = gap * (double)(n - 1);
    for (int i = 0; i < n; ++i) {
        const tr_text_style_t *st = (i == 0) ? &style_first : &style_rest;
        double hh = st->size_px * 1.4;
        tr_panel_measure_text(&g_ps.gfx, cr, lines[i], st, max_w, NULL, &hh);
        if (hh < 1.0) hh = st->size_px * 1.4;
        heights[i] = hh;
        total += hh;
    }

    double y = ((double)h_logical - total) * 0.5;
    if (y < margin) y = margin;
    for (int i = 0; i < n; ++i) {
        const tr_text_style_t *st = (i == 0) ? &style_first : &style_rest;
        tr_rgba_t col = (i == 0) ? PS_FG : PS_FG_SECONDARY;
        tr_panel_draw_text_box(&g_ps.gfx, cr, lines[i], margin, y, max_w,
                               heights[i], st, col);
        y += heights[i] + gap;
    }

    g_ps.gfx.surface_flush(surf);
    g_ps.gfx.destroy(cr);
    g_ps.gfx.surface_destroy(surf);
}

/* ---- render tick ---------------------------------------------------------- */

/* Defined with the covers below; used here to re-map a dismissed cover. */
static bool ps_remap_cover(ps_cover_t *c);
static void ps_destroy_cover(ps_cover_t *c);

/* Ensure buffers for a cover, paint a free one, and attach/commit it. Returns
 * true when an opaque buffer is attached (so the cover is present); false when
 * no opaque buffer could be ensured. Called on the setup thread (once, before
 * the loop starts) and by the loop about once a second. */
static bool ps_render_tick(ps_cover_t *c) {
    if (!c || c->retired) return false;

    /* A compositor-dismissed cover is re-mapped here, on the tick rather than in
       the `closed` handler: while the old surface is gone nothing is mapped (a
       surface with no buffer is not shown), so no transparent cover is ever
       exposed, and the new surface paints itself on a later tick once the
       compositor has sent it a configure. */
    if (c->remap) {
        if (!ps_remap_cover(c)) {
            c->remap_attempts++;
            if (tr_privacy_remap_give_up(c->remap_attempts, PS_REMAP_MAX_ATTEMPTS)) {
                ps_destroy_cover(c); /* free a partially built slot */
                c->retired = true;
            }
            return false;
        }
        c->remap = false;
        c->remap_attempts = 0;
        return false; /* the new surface needs a configure before painting */
    }

    if (!c->configured || !c->surface) return false;
    int w = c->cfg_w;
    int h = c->cfg_h;
    if (w <= 0 || h <= 0) return false;
    int scale = tr_privacy_clamp_scale(c->cfg_scale);

    if (!ps_ensure_buffers(c, w, h, scale)) {
        return ps_any_busy(c); /* previous frame still shown, if any */
    }

    bool busy[PS_NBUF];
    for (int i = 0; i < PS_NBUF; ++i) busy[i] = c->bufs[i].busy;
    int idx = tr_privacy_pick_free_buffer(busy, PS_NBUF);
    if (idx < 0) return ps_any_busy(c); /* all held: keep the current frame */

    ps_buf_t *b = &c->bufs[idx];
    ps_paint(b, w, h, scale);
    wl_surface_attach(c->surface, b->wl, 0, 0);
    wl_surface_damage(c->surface, 0, 0, w, h);
    wl_surface_commit(c->surface);
    b->busy = true;
    return true;
}

/* Re-render every configured cover. Only on a tick (or an explicit wake), so a
 * static cover is not repainted at compositor frame rate. */
static void ps_render_all(void) {
    for (int i = 0; i < g_cover_count; ++i) {
        (void)ps_render_tick(&g_covers[i]);
    }
}

/* ---- dispatch loop -------------------------------------------------------- */

static void ps_loop_wake(void) {
    pthread_mutex_lock(&g_loop_mu);
    int wr = g_wake_wr;
    pthread_mutex_unlock(&g_loop_mu);
    if (wr >= 0) {
        char c = 'x';
        ssize_t n = write(wr, &c, 1);
        (void)n;
    }
}

static uint64_t ps_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void *ps_loop(void *arg) {
    (void)arg;
    struct wl_display *dpy = g_ps.display;
    if (!dpy) return NULL;
    int dfd = wl_display_get_fd(dpy);
    uint64_t last_render = ps_now_ms();

    for (;;) {
        pthread_mutex_lock(&g_loop_mu);
        bool stop = g_loop_stop;
        int rd = g_wake_rd;
        pthread_mutex_unlock(&g_loop_mu);
        if (stop) break;

        if (wl_display_dispatch_pending(dpy) < 0) break;

        while (wl_display_prepare_read(dpy) != 0) {
            if (wl_display_dispatch_pending(dpy) < 0) goto out;
        }
        if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(dpy);
            break;
        }

        struct pollfd pfds[2];
        pfds[0].fd = dfd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = rd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        int pr = poll(pfds, 2, PS_TICK_MS);
        if (pr < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }

        /* Events (a wl_buffer.release, layer configure/closed, …) are dispatched
           so buffers return to the pool and a reconfigure is absorbed — but they
           must NOT trigger a repaint: a commit released the buffer that was on
           screen, whose release would wake poll again, so repainting on every
           event would self-sustain a full-screen redraw at compositor frame
           rate. Repaint only on the poll timeout, an explicit wake byte, or once
           the tick interval has elapsed (which also covers the case of an fd that
           stays continuously readable). */
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(dpy) < 0) break;
        } else {
            wl_display_cancel_read(dpy);
        }
        if (wl_display_dispatch_pending(dpy) < 0) break;

        /* Connection gone: do not spin on a permanently readable fd. */
        if (pr > 0 && (pfds[0].revents & (POLLHUP | POLLERR))) break;

        bool poll_timeout = (pr == 0);
        bool wake = (pr > 0 && (pfds[1].revents & POLLIN));
        if (wake) {
            char buf[64];
            while (read(rd, buf, sizeof buf) > 0) { }
        }

        /* A tick is due on the poll timeout, an explicit wake, or once the tick
           interval has elapsed since the last render. The elapsed-time test
           keeps the live {now} clock moving when the display fd stays
           continuously readable, which would otherwise starve the timeout. */
        uint64_t now = ps_now_ms();
        if (tr_privacy_tick_due(poll_timeout, wake, now - last_render, PS_TICK_MS)) {
            last_render = now;
            /* Re-render for the live {now} clock / a pending message change. */
            pthread_mutex_lock(&g_ps_mu);
            if (g_ps.active) ps_render_all();
            pthread_mutex_unlock(&g_ps_mu);
        }
    }

out:
    return NULL;
}

/* Start the loop once. Idempotent: a second call while it runs is a no-op. */
static bool ps_loop_start(void) {
    pthread_mutex_lock(&g_loop_mu);
    if (g_loop_started) {
        pthread_mutex_unlock(&g_loop_mu);
        return true;
    }

    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) {
        pthread_mutex_unlock(&g_loop_mu);
        return false;
    }
    g_wake_rd = fds[0];
    g_wake_wr = fds[1];
    g_loop_stop = false;

    if (pthread_create(&g_loop_thread, NULL, ps_loop, NULL) != 0) {
        close(g_wake_rd);
        close(g_wake_wr);
        g_wake_rd = -1;
        g_wake_wr = -1;
        pthread_mutex_unlock(&g_loop_mu);
        return false;
    }
    g_loop_started = true;
    pthread_mutex_unlock(&g_loop_mu);
    return true;
}

/* Signal the loop to stop and join it. Deliberately takes no g_ps_mu: the loop
 * takes g_ps_mu for its render tick, so holding it here would deadlock. */
static void ps_loop_stop_and_join(void) {
    pthread_mutex_lock(&g_loop_mu);
    bool started = g_loop_started;
    if (started) {
        g_loop_stop = true;
        int wr = g_wake_wr;
        if (wr >= 0) {
            char c = 'x';
            ssize_t n = write(wr, &c, 1);
            (void)n;
        }
    }
    pthread_mutex_unlock(&g_loop_mu);

    if (started) pthread_join(g_loop_thread, NULL);

    pthread_mutex_lock(&g_loop_mu);
    g_loop_started = false;
    g_loop_stop = false;
    if (g_wake_rd >= 0) {
        close(g_wake_rd);
        g_wake_rd = -1;
    }
    if (g_wake_wr >= 0) {
        close(g_wake_wr);
        g_wake_wr = -1;
    }
    pthread_mutex_unlock(&g_loop_mu);
}

/* ---- surface listeners ---------------------------------------------------- */

/* Runs in the dispatch thread while it holds no g_ps_mu (the setup path holds
 * g_ps_mu but is also the dispatch thread), so these must not lock g_ps_mu.
 * `data` is the ps_cover_t this layer surface belongs to. */
static void ls_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial,
                         uint32_t w, uint32_t h) {
    ps_cover_t *c = (ps_cover_t *)data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (!c || !c->surface) return;
    if (w == 0 || h == 0) return; /* compositor has not fixed a size yet */

    c->cfg_w = (int)w;
    c->cfg_h = (int)h;
    c->cfg_scale = ps_effective_scale(c->target_scale);
    c->configured = true;

    if (g_ps.compositor) {
        struct wl_region *opaque = wl_compositor_create_region(g_ps.compositor);
        if (opaque) {
            wl_region_add(opaque, 0, 0, (int32_t)w, (int32_t)h);
            wl_surface_set_opaque_region(c->surface, opaque);
            wl_region_destroy(opaque);
        }
    }
}

static void ls_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    ps_cover_t *c = (ps_cover_t *)data;
    (void)ls;
    if (c) {
        c->configured = false;
        /* The compositor dismissed the cover (e.g. shell/compositor reload).
           Nothing is mapped now, so the slot is safe to leave briefly; the
           render tick re-maps it and re-attaches an opaque buffer. */
        c->remap = true;
    }
}

static const struct zwlr_layer_surface_v1_listener g_ls_listener = {
    .configure = ls_configure,
    .closed = ls_closed,
};

/* ---- output discovery ----------------------------------------------------- */

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw,
                         int32_t ph, int32_t subpixel, const char *make, const char *model,
                         int32_t transform) {
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model; (void)transform;
}
static void out_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h,
                     int32_t refresh) {
    (void)data; (void)o; (void)flags; (void)w; (void)h; (void)refresh;
}
static void out_done(void *data, struct wl_output *o) { (void)data; (void)o; }
static void out_scale(void *data, struct wl_output *o, int32_t factor) {
    tr_ps_output_t *out = (tr_ps_output_t *)data;
    (void)o;
    out->scale = factor;
}
static void out_name(void *data, struct wl_output *o, const char *name) {
    tr_ps_output_t *out = (tr_ps_output_t *)data;
    (void)o;
    if (name) snprintf(out->name, sizeof(out->name), "%s", name);
}
static void out_description(void *data, struct wl_output *o, const char *desc) {
    (void)data; (void)o; (void)desc;
}

static const struct wl_output_listener g_out_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_description,
};

static void reg_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface,
                       uint32_t ver) {
    (void)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        g_ps.compositor_ver = ver < 4 ? ver : 4;
        g_ps.compositor = (struct wl_compositor *)wl_registry_bind(
            reg, name, &wl_compositor_interface, g_ps.compositor_ver);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        g_ps.shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_ps.layer_shell_ver = ver < 4 ? ver : 4;
        g_ps.layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(
            reg, name, &zwlr_layer_shell_v1_interface, g_ps.layer_shell_ver);
    } else if (strcmp(iface, wl_output_interface.name) == 0 &&
               g_ps.output_count < TR_PRIVACY_SURFACE_MAX_OUTPUTS) {
        tr_ps_output_t *out = &g_ps.outputs[g_ps.output_count];
        out->output = (struct wl_output *)wl_registry_bind(
            reg, name, &wl_output_interface, ver < 4 ? ver : 4);
        if (out->output) {
            wl_output_add_listener(out->output, &g_out_listener, out);
            g_ps.output_count++;
        }
    }
}

static const struct wl_registry_listener g_reg_listener = {
    .global = reg_global,
    .global_remove = reg_global_remove,
};

/* Find the named output and its scale. */
static void ps_find_output(const char *name, struct wl_output **out, int *scale) {
    if (out) *out = NULL;
    if (scale) *scale = 1;
    for (int i = 0; i < g_ps.output_count; ++i) {
        if (strcmp(g_ps.outputs[i].name, name) == 0) {
            if (out) *out = g_ps.outputs[i].output;
            if (scale) *scale = tr_privacy_clamp_scale(g_ps.outputs[i].scale);
            return;
        }
    }
}

/* ---- covers --------------------------------------------------------------- */

/* True when every mapped cover has been configured. */
static bool ps_all_configured(void) {
    if (g_cover_count == 0) return false;
    for (int i = 0; i < g_cover_count; ++i) {
        if (!g_covers[i].configured) return false;
    }
    return true;
}

/* Destroy one cover (buffers, layer surface, wl_surface). Safe on a partially
 * mapped slot. */
static void ps_destroy_cover(ps_cover_t *c) {
    ps_destroy_buffers(c);
    if (c->layer_surface) {
        zwlr_layer_surface_v1_destroy(c->layer_surface);
        c->layer_surface = NULL;
    }
    if (c->surface) {
        wl_surface_destroy(c->surface);
        c->surface = NULL;
    }
    c->configured = false;
}

/* Create and commit one fullscreen, pass-through OVERLAY cover on `c->name`.
 * `c->name` must already be set; on success a layer-surface configure arrives
 * later (on the roundtrip or the loop) and marks the slot configured. On
 * failure the slot is left safe to ps_destroy_cover(). Shared by the initial
 * map and the re-map of a compositor-dismissed cover, so the two paths cannot
 * drift. */
static bool ps_init_cover_surface(ps_cover_t *c) {
    struct wl_output *out = NULL;
    int out_scale = 1;
    ps_find_output(c->name, &out, &out_scale);
    if (!out) return false;

    c->target_scale = out_scale;
    c->configured = false;

    c->surface = wl_compositor_create_surface(g_ps.compositor);
    if (!c->surface) return false;

    /* pass-through: empty input region so pointer input reaches what is below */
    struct wl_region *empty = wl_compositor_create_region(g_ps.compositor);
    if (empty) {
        wl_surface_set_input_region(c->surface, empty);
        wl_region_destroy(empty);
    }

    c->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        g_ps.layer_shell, c->surface, out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        TR_PRIVACY_SURFACE_NS);
    if (!c->layer_surface) return false;
    zwlr_layer_surface_v1_add_listener(c->layer_surface, &g_ls_listener, c);

    zwlr_layer_surface_v1_set_anchor(c->layer_surface,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    /* Negative exclusive zone: reserve no space AND ignore every other
       surface's exclusive zone, so the cover spans the full output (a plain 0
       leaves the compositor's reserved bar strip — e.g. omarchy-bar's 26px —
       visible on top of us). Full coverage is the whole point of the cover. */
    zwlr_layer_surface_v1_set_exclusive_zone(c->layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        c->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_size(c->layer_surface, 0, 0);

    wl_surface_commit(c->surface);
    return true;
}

/* Map one fullscreen, pass-through OVERLAY cover on the named output. On
 * failure the caller tears the whole connection down; a slot that was started
 * is left for ps_teardown (g_cover_count already counts it). Returns true when
 * the surface was committed (configure arrives later, on the roundtrip or the
 * loop). */
static bool ps_map_cover(const char *name) {
    if (!name || !name[0]) return false;
    if (g_cover_count >= TR_PRIVACY_SURFACE_MAX_OUTPUTS) return false;

    struct wl_output *out = NULL;
    ps_find_output(name, &out, NULL);
    if (!out) return false;

    ps_cover_t *c = &g_covers[g_cover_count];
    memset(c, 0, sizeof *c);
    g_cover_count++; /* count the slot now so teardown cleans a partial map */
    snprintf(c->name, sizeof c->name, "%s", name);

    return ps_init_cover_surface(c);
}

/* Re-map a cover whose layer surface the compositor dismissed: tear the stale
 * surface down first (freeing its buffers) and build a fresh one on the same
 * output. `name` and the slot's position survive. Returns true when the new
 * surface was committed; on failure the slot is left safe to destroy or retry. */
static bool ps_remap_cover(ps_cover_t *c) {
    ps_destroy_cover(c);
    return ps_init_cover_surface(c);
}

/* ---- teardown ------------------------------------------------------------- */

/* Runs only with the dispatch thread stopped (or never started) and g_ps_mu
   held. */
static void ps_teardown(void) {
    for (int i = 0; i < g_cover_count; ++i) ps_destroy_cover(&g_covers[i]);
    g_cover_count = 0;
    /* zwlr_layer_shell_v1.destroy exists since v3; skip it otherwise and let
       the disconnect clean up. */
    if (g_ps.layer_shell && g_ps.layer_shell_ver >= 3) {
        zwlr_layer_shell_v1_destroy(g_ps.layer_shell);
    }
    g_ps.layer_shell = NULL;
    g_ps.layer_shell_ver = 0;
    if (g_ps.shm) {
        wl_shm_destroy(g_ps.shm);
        g_ps.shm = NULL;
    }
    if (g_ps.compositor) {
        wl_compositor_destroy(g_ps.compositor);
        g_ps.compositor = NULL;
    }
    g_ps.compositor_ver = 0;
    if (g_ps.registry) {
        wl_registry_destroy(g_ps.registry);
        g_ps.registry = NULL;
    }
    if (g_ps.display) {
        wl_display_flush(g_ps.display);
        wl_display_disconnect(g_ps.display);
        g_ps.display = NULL;
    }
    if (g_ps.gfx_ok) {
        tr_panel_gfx_unload(&g_ps.gfx);
        g_ps.gfx_ok = false;
    }
    g_ps.output_count = 0;
    g_ps.active = false;
}

/* ---- public API ----------------------------------------------------------- */

/* Shared draw path: connect, discover globals/outputs, map one cover per name,
 * wait for a configure, attach an opaque buffer, and start the loop. Requires
 * g_ps_mu held and no cover active. */
static int ps_draw_common(const char **names, int count) {
    int rc = -1;

    /* Optional renderer: loaded once; failure is fine (solid cover remains). */
    if (!g_ps.gfx_ok && tr_panel_gfx_load(&g_ps.gfx)) g_ps.gfx_ok = true;

    g_ps.display = wl_display_connect(NULL);
    if (!g_ps.display) goto done;

    g_ps.registry = wl_display_get_registry(g_ps.display);
    if (!g_ps.registry) goto done;
    wl_registry_add_listener(g_ps.registry, &g_reg_listener, NULL);
    if (wl_display_roundtrip(g_ps.display) < 0) goto done; /* globals */
    if (wl_display_roundtrip(g_ps.display) < 0) goto done; /* output names + scale */

    if (!g_ps.compositor || !g_ps.shm || !g_ps.layer_shell) goto done;

    /* Map every requested output we can. An output whose connector name the
       compositor does not expose is skipped; the others are still covered. */
    for (int i = 0; i < count && g_cover_count < TR_PRIVACY_SURFACE_MAX_OUTPUTS; ++i) {
        if (!ps_map_cover(names[i])) {
            fprintf(stderr, "privacy surface: cannot cover output '%s'\n", names[i]);
        }
    }
    if (g_cover_count == 0) goto done; /* no surface at all */

    for (int i = 0; i < 8 && !ps_all_configured(); ++i) {
        if (wl_display_roundtrip(g_ps.display) < 0) goto done;
    }

    /* Attach the first opaque buffer on every configured cover before handing
       the connection to the loop; if none could be attached, fail so a bare
       transparent surface is never mapped. A cover that has not configured yet
       is (re)painted by the loop once its configure arrives. */
    bool any = false;
    for (int i = 0; i < g_cover_count; ++i) {
        if (ps_render_tick(&g_covers[i])) any = true;
    }
    if (!any) goto done;

    if (wl_display_flush(g_ps.display) < 0 && errno != EAGAIN) goto done;

    if (!ps_loop_start()) goto done;

    g_ps.active = true;
    rc = 0;

done:
    if (rc != 0) ps_teardown();
    return rc;
}

/* Single-output testing seam: map a cover on just `monitor`. Production wiring
 * always covers every physical output via tr_privacy_surface_draw_all(); this
 * entry point is retained (and declared in the header) for manual/isolated
 * checks of one output and is not called from the host. Behaviour, idempotence
 * and return values match tr_privacy_surface_draw_all(). */
int tr_privacy_surface_draw(const char *monitor) {
    if (!monitor || !monitor[0]) return -1;

    pthread_mutex_lock(&g_ps_mu);
    if (g_ps.active) { /* idempotent while a cover is up */
        pthread_mutex_unlock(&g_ps_mu);
        return 0;
    }

    const char *names[1] = { monitor };
    int rc = ps_draw_common(names, 1);

    pthread_mutex_unlock(&g_ps_mu);
    return rc;
}

int tr_privacy_surface_draw_all(void) {
    pthread_mutex_lock(&g_ps_mu);
    if (g_ps.active) { /* idempotent while a cover is up */
        pthread_mutex_unlock(&g_ps_mu);
        return 0;
    }

    /* Query into a buffer larger than the cover cap so headless entries cannot
       push a physical output past the cap before tr_privacy_select_cover_outputs
       filters them out. */
    tr_hypr_mon_t mons[TR_PRIVACY_SURFACE_MON_LIST_MAX];
    int n = tr_hypr_list_monitors(mons, TR_PRIVACY_SURFACE_MON_LIST_MAX);
    const char *names[TR_PRIVACY_SURFACE_MAX_OUTPUTS];
    int sel = (n > 0)
                  ? tr_privacy_select_cover_outputs(mons, n, names,
                                                    TR_PRIVACY_SURFACE_MAX_OUTPUTS)
                  : 0;
    int rc = ps_draw_common(names, sel);

    pthread_mutex_unlock(&g_ps_mu);
    return rc;
}

void tr_privacy_surface_clear(void) {
    /* Stop the loop without holding g_ps_mu (the loop takes it), then tear down
       with the connection no longer in use. */
    ps_loop_stop_and_join();
    pthread_mutex_lock(&g_ps_mu);
    ps_teardown();
    pthread_mutex_unlock(&g_ps_mu);
}

void tr_privacy_surface_clear_all(void) {
    tr_privacy_surface_clear();
}

void tr_privacy_surface_set_message(const char *tmpl, const tr_privacy_text_ctx_t *ctx) {
    pthread_mutex_lock(&g_ps_mu);

    copy_field(g_ps.msg_tmpl, sizeof g_ps.msg_tmpl, tmpl);
    if (ctx) {
        copy_field(g_ps.msg_ctx.hostname, sizeof g_ps.msg_ctx.hostname, ctx->hostname);
        copy_field(g_ps.msg_ctx.client, sizeof g_ps.msg_ctx.client, ctx->client);
        copy_field(g_ps.msg_ctx.origin, sizeof g_ps.msg_ctx.origin, ctx->origin);
        copy_field(g_ps.msg_ctx.since, sizeof g_ps.msg_ctx.since, ctx->since);
        g_ps.msg_ctx.count = ctx->count;
    } else {
        memset(&g_ps.msg_ctx, 0, sizeof g_ps.msg_ctx);
    }
    g_ps.msg_set = (g_ps.msg_tmpl[0] != '\0');

    pthread_mutex_unlock(&g_ps_mu);

    /* Wake the dispatch loop so a session-set change repaints promptly. The
       loop owns the Wayland connection, so we never touch it from here. */
    ps_loop_wake();
}
