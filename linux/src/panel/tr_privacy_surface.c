/* Opaque privacy cover on a physical output: a fullscreen, pass-through
 * zwlr-layer-shell surface on the OVERLAY layer. The buffer is always filled a
 * solid dark colour first; when a message has been set and the panel's Cairo
 * renderer is available its resolved lines are drawn centred on top. Any
 * failure leaves the solid fill — the cover is never transparent. See
 * tr_privacy_surface.h for the contract. OVERLAY (not TOP) so a bar/shell
 * restart that remaps its own TOP-layer surfaces cannot re-expose a strip.
 *
 * The cover owns its own Wayland connection, kept open for the duration of the
 * remote session and torn down by tr_privacy_surface_clear(). There is no event
 * loop: we only roundtrip while mapping the surface, then leave the connection
 * idle. The surface has an empty input region and keyboard interactivity NONE,
 * so the compositor has essentially nothing to send it afterwards. A failed
 * map is reported to the caller, which treats it as non-fatal. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tr_privacy_surface.h"

#include <errno.h>
#include <fcntl.h>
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
#include "tr_panel_internal.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define TR_PRIVACY_SURFACE_NS "tailremote-privacy"
#define TR_PRIVACY_SURFACE_MAX_OUTPUTS 16
#define PS_MSG_TMPL_CAP 1024

#define PS_FONT_FAMILY "sans-serif"

/* Solid, fully opaque near-black. ARGB8888, little-endian bytes B G R A. */
static const uint32_t TR_PRIVACY_FILL = 0xFF101014u;

/* Message colours (first line, remaining lines). */
static const tr_rgba_t PS_FG = { 0.94, 0.94, 0.96, 1.0 };
static const tr_rgba_t PS_FG_SECONDARY = { 0.62, 0.63, 0.70, 1.0 };

typedef struct {
    struct wl_output *output;
    char name[64];
} tr_ps_output_t;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    uint32_t layer_shell_ver;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;
    tr_ps_output_t outputs[TR_PRIVACY_SURFACE_MAX_OUTPUTS];
    int output_count;
    bool configured;
    bool active;

    /* Message state + renderer. Persists across teardown so re-activating a
       cover keeps the message. */
    bool gfx_ok;
    tr_gfx_t gfx;
    bool msg_set;
    char msg_tmpl[PS_MSG_TMPL_CAP];
    tr_privacy_text_ctx_t msg_ctx;
    int paint_w;
    int paint_h;
    int paint_scale;
} tr_ps_t;

static tr_ps_t g_ps;
static pthread_mutex_t g_ps_mu = PTHREAD_MUTEX_INITIALIZER;

/* ---- shm buffer ----------------------------------------------------------- */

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

static void ps_destroy_buffer(void) {
    if (g_ps.buffer) {
        wl_buffer_destroy(g_ps.buffer);
        g_ps.buffer = NULL;
    }
    if (g_ps.shm_data && g_ps.shm_size > 0) {
        munmap(g_ps.shm_data, g_ps.shm_size);
        g_ps.shm_data = NULL;
        g_ps.shm_size = 0;
    }
}

/* Allocate and fill an opaque buffer of w x h logical pixels. */
static bool ps_create_buffer(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    int fd = ps_create_shm_fd(size);
    if (fd < 0) return false;

    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return false;
    }
    uint32_t *px = (uint32_t *)mem;
    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; ++i) px[i] = TR_PRIVACY_FILL;

    struct wl_shm_pool *pool = wl_shm_create_pool(g_ps.shm, fd, (int32_t)size);
    close(fd);
    if (!pool) {
        munmap(mem, size);
        return false;
    }
    struct wl_buffer *buf =
        wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!buf) {
        munmap(mem, size);
        return false;
    }

    ps_destroy_buffer();
    g_ps.buffer = buf;
    g_ps.shm_data = mem;
    g_ps.shm_size = size;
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

/* Fill the current buffer opaque, then draw the resolved message centred when a
   message is set and Cairo is loaded. On ANY failure this returns having left
   (or restored) the solid dark fill — the cover stays fully opaque. Logical
   sizes are used for layout; `scale` maps them onto the physical buffer. */
static void ps_paint(int w_logical, int h_logical, int scale) {
    if (w_logical <= 0 || h_logical <= 0 || !g_ps.shm_data) return;
    if (scale < 1) scale = 1;
    int phys_w = w_logical * scale;
    int phys_h = h_logical * scale;

    size_t count = (size_t)phys_w * (size_t)phys_h;
    if (g_ps.shm_size < count * sizeof(uint32_t)) return; /* too small: keep fill */
    uint32_t *px = (uint32_t *)g_ps.shm_data;
    for (size_t i = 0; i < count; ++i) px[i] = TR_PRIVACY_FILL;

    if (!g_ps.msg_set || !g_ps.gfx_ok) return; /* solid cover only */

    char now[16];
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) {
        strftime(now, sizeof now, "%H:%M", &tmv);
    } else {
        now[0] = '\0';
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
        (unsigned char *)px, TR_CAIRO_FORMAT_ARGB32, phys_w, phys_h, phys_w * 4);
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

/* ---- surface listeners ---------------------------------------------------- */

static void ls_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial,
                         uint32_t w, uint32_t h) {
    (void)data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (!g_ps.surface) return;
    if (w == 0 || h == 0) return; /* compositor has not fixed a size yet */
    if (!ps_create_buffer((int)w, (int)h)) return;

    g_ps.paint_w = (int)w;
    g_ps.paint_h = (int)h;
    g_ps.paint_scale = 1;
    ps_paint(g_ps.paint_w, g_ps.paint_h, g_ps.paint_scale);

    if (g_ps.compositor) {
        struct wl_region *opaque = wl_compositor_create_region(g_ps.compositor);
        if (opaque) {
            wl_region_add(opaque, 0, 0, (int32_t)w, (int32_t)h);
            wl_surface_set_opaque_region(g_ps.surface, opaque);
            wl_region_destroy(opaque);
        }
    }
    wl_surface_attach(g_ps.surface, g_ps.buffer, 0, 0);
    wl_surface_damage(g_ps.surface, 0, 0, (int32_t)w, (int32_t)h);
    wl_surface_commit(g_ps.surface);
    g_ps.configured = true;
}

static void ls_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    (void)ls;
    g_ps.configured = false; /* compositor dismissed the cover */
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
    (void)data; (void)o; (void)factor;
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
        g_ps.compositor = (struct wl_compositor *)wl_registry_bind(
            reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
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

static struct wl_output *ps_find_output(const char *name) {
    for (int i = 0; i < g_ps.output_count; ++i) {
        if (strcmp(g_ps.outputs[i].name, name) == 0) return g_ps.outputs[i].output;
    }
    return NULL;
}

/* ---- teardown ------------------------------------------------------------- */

static void ps_teardown(void) {
    ps_destroy_buffer();
    if (g_ps.layer_surface) {
        zwlr_layer_surface_v1_destroy(g_ps.layer_surface);
        g_ps.layer_surface = NULL;
    }
    if (g_ps.surface) {
        wl_surface_destroy(g_ps.surface);
        g_ps.surface = NULL;
    }
    for (int i = 0; i < g_ps.output_count; ++i) {
        if (g_ps.outputs[i].output) wl_output_destroy(g_ps.outputs[i].output);
    }
    g_ps.output_count = 0;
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
    g_ps.paint_w = 0;
    g_ps.paint_h = 0;
    g_ps.paint_scale = 1;
    g_ps.configured = false;
    g_ps.active = false;
}

/* ---- public API ----------------------------------------------------------- */

int tr_privacy_surface_draw(const char *monitor) {
    if (!monitor || !monitor[0]) return -1;

    pthread_mutex_lock(&g_ps_mu);
    if (g_ps.active) { /* idempotent while a cover is up */
        pthread_mutex_unlock(&g_ps_mu);
        return 0;
    }

    int rc = -1;

    /* Optional renderer: loaded once; failure is fine (solid cover remains). */
    if (!g_ps.gfx_ok && tr_panel_gfx_load(&g_ps.gfx)) g_ps.gfx_ok = true;

    g_ps.display = wl_display_connect(NULL);
    if (!g_ps.display) goto done;

    g_ps.registry = wl_display_get_registry(g_ps.display);
    if (!g_ps.registry) goto done;
    wl_registry_add_listener(g_ps.registry, &g_reg_listener, NULL);
    if (wl_display_roundtrip(g_ps.display) < 0) goto done; /* globals */
    if (wl_display_roundtrip(g_ps.display) < 0) goto done; /* output names */

    if (!g_ps.compositor || !g_ps.shm || !g_ps.layer_shell) goto done;

    struct wl_output *out = ps_find_output(monitor);
    if (!out) goto done;

    g_ps.surface = wl_compositor_create_surface(g_ps.compositor);
    if (!g_ps.surface) goto done;

    /* pass-through: empty input region so pointer input reaches what is below */
    struct wl_region *empty = wl_compositor_create_region(g_ps.compositor);
    if (empty) {
        wl_surface_set_input_region(g_ps.surface, empty);
        wl_region_destroy(empty);
    }

    g_ps.layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        g_ps.layer_shell, g_ps.surface, out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        TR_PRIVACY_SURFACE_NS);
    if (!g_ps.layer_surface) goto done;
    zwlr_layer_surface_v1_add_listener(g_ps.layer_surface, &g_ls_listener, NULL);

    zwlr_layer_surface_v1_set_anchor(g_ps.layer_surface,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    /* Negative exclusive zone: reserve no space AND ignore every other
       surface's exclusive zone, so the cover spans the full output (a plain 0
       leaves the compositor's reserved bar strip — e.g. omarchy-bar's 26px —
       visible on top of us). Full coverage is the whole point of the cover. */
    zwlr_layer_surface_v1_set_exclusive_zone(g_ps.layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        g_ps.layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_size(g_ps.layer_surface, 0, 0);

    wl_surface_commit(g_ps.surface);
    for (int i = 0; i < 4 && !g_ps.configured; ++i) {
        if (wl_display_roundtrip(g_ps.display) < 0) goto done;
    }
    if (!g_ps.configured) goto done;

    if (wl_display_flush(g_ps.display) < 0 && errno != EAGAIN) goto done;

    g_ps.active = true;
    rc = 0;

done:
    if (rc != 0) ps_teardown();
    pthread_mutex_unlock(&g_ps_mu);
    return rc;
}

void tr_privacy_surface_clear(void) {
    pthread_mutex_lock(&g_ps_mu);
    ps_teardown();
    pthread_mutex_unlock(&g_ps_mu);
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

    /* Re-render a cover that is already up so a session-set change (or a
       template edit) shows immediately. An empty/malformed message just falls
       back to the opaque fill in ps_paint. */
    if (g_ps.configured && g_ps.buffer && g_ps.surface) {
        ps_paint(g_ps.paint_w, g_ps.paint_h, g_ps.paint_scale);
        wl_surface_damage(g_ps.surface, 0, 0, g_ps.paint_w, g_ps.paint_h);
        wl_surface_attach(g_ps.surface, g_ps.buffer, 0, 0);
        wl_surface_commit(g_ps.surface);
        if (g_ps.display) wl_display_flush(g_ps.display);
    }

    pthread_mutex_unlock(&g_ps_mu);
}
