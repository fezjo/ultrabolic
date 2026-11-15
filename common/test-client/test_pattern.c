/*
 * ultrabolic test-pattern client
 *
 * A deliberately simple xdg-shell client that draws a fixed, machine-readable
 * test pattern and logs pointer events. It is shared by the Hyprland, KWin and
 * Umbriel test harnesses so all implementations are measured against the same
 * input and the same pixels.
 *
 * Pattern (all coordinates inside the client surface):
 *   - dark navy base
 *   - white 8 px outer border, red 2 px inner border
 *   - four 8x8 corner markers: green / yellow / cyan / orange
 *   - 2x2 black/white checkerboard block
 *   - 1 px vertical and horizontal stripe blocks
 *   - a coarse 16x16 checkerboard block for orientation
 *
 * Pointer enter/motion/button events are appended as one JSON object per line
 * to --events, in surface-local coordinates.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <wayland-client.h>

#include "xdg-shell-client-protocol.h"

#define ARGB(a, r, g, b) (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

static const uint32_t COL_BASE        = ARGB(255, 16, 32, 64);
static const uint32_t COL_BORDER      = ARGB(255, 255, 255, 255);
static const uint32_t COL_BORDER_IN   = ARGB(255, 255, 32, 32);
static const uint32_t COL_BLACK       = ARGB(255, 0, 0, 0);
static const uint32_t COL_WHITE       = ARGB(255, 255, 255, 255);
static const uint32_t COL_CORNER_TL   = ARGB(255, 0, 255, 0);
static const uint32_t COL_CORNER_TR   = ARGB(255, 255, 255, 0);
static const uint32_t COL_CORNER_BL   = ARGB(255, 0, 255, 255);
static const uint32_t COL_CORNER_BR   = ARGB(255, 255, 128, 0);

struct client {
    struct wl_display*    display;
    struct wl_registry*   registry;
    struct wl_compositor* compositor;
    struct wl_shm*        shm;
    struct xdg_wm_base*   wm_base;
    struct wl_seat*       seat;
    struct wl_pointer*    pointer;
    struct wl_surface*    surface;
    struct xdg_surface*   xdg_surface;
    struct xdg_toplevel*  toplevel;
    struct wl_buffer*     buffer;

    uint32_t* pixels;
    size_t    pixels_size;
    int       width;
    int       height;
    bool      configured;
    bool      buffer_busy;

    const char* events_path;
    FILE*       events;
    uint32_t    enter_serial;
    double      last_x;
    double      last_y;
    int         geometry_inset;
    bool        grow_on_hover;

    // xdg popup used by the popup-anchor tests
    struct wl_surface*   popup_surface;
    struct xdg_surface*  popup_xdg;
    struct xdg_popup*    popup;
    struct wl_buffer*    popup_buffer;
    void*                popup_pixels;
    size_t               popup_pixels_size;
    int                  popup_width;
    int                  popup_height;

    struct wl_surface*   child_surface;
    struct xdg_surface*  child_xdg;
    struct xdg_popup*    child_popup;
    struct wl_buffer*    child_buffer;
    void*                child_pixels;
    size_t               child_pixels_size;
    int                  child_width;
    int                  child_height;
};

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_redraw  = 0;

static void on_signal(int sig) {
    (void)sig;
    // wl_display_dispatch retries EINTR internally; the test client has no
    // state worth unwinding, so exit from the handler instead of hanging.
    _exit(0);
}

static void on_redraw(int sig) {
    (void)sig;
    g_redraw = 1;
}

static void log_event(struct client* c, const char* fmt, ...) {
    if (!c->events)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(c->events, fmt, ap);
    va_end(ap);
    fputc('\n', c->events);
    fflush(c->events);
}

static int create_shm_file(size_t size) {
    int fd = memfd_create("ultrabolic-test-pattern", MFD_CLOEXEC);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void fill_rect(uint32_t* pix, int stride, int x, int y, int w, int h, uint32_t colour) {
    for (int yy = y; yy < y + h; yy++) {
        if (yy < 0)
            continue;
        for (int xx = x; xx < x + w; xx++) {
            if (xx < 0)
                continue;
            pix[(size_t)yy * (size_t)stride + (size_t)xx] = colour;
        }
    }
}

static void draw_pattern(struct client* c) {
    const int w = c->width;
    const int h = c->height;
    if (w <= 0 || h <= 0 || !c->pixels)
        return;

    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            c->pixels[(size_t)y * (size_t)w + (size_t)x] = COL_BASE;

    const int border = 8;
    fill_rect(c->pixels, w, 0, 0, w, border, COL_BORDER);
    fill_rect(c->pixels, w, 0, h - border, w, border, COL_BORDER);
    fill_rect(c->pixels, w, 0, 0, border, h, COL_BORDER);
    fill_rect(c->pixels, w, w - border, 0, border, h, COL_BORDER);

    const int inner = 2;
    fill_rect(c->pixels, w, border, border, w - 2 * border, inner, COL_BORDER_IN);
    fill_rect(c->pixels, w, border, h - border - inner, w - 2 * border, inner, COL_BORDER_IN);
    fill_rect(c->pixels, w, border, border, inner, h - 2 * border, COL_BORDER_IN);
    fill_rect(c->pixels, w, w - border - inner, border, inner, h - 2 * border, COL_BORDER_IN);

    // corner markers, inset so they survive a couple of pixels of rounding
    const int mark = 8;
    const int off  = border + 6;
    fill_rect(c->pixels, w, off, off, mark, mark, COL_CORNER_TL);
    fill_rect(c->pixels, w, w - off - mark, off, mark, mark, COL_CORNER_TR);
    fill_rect(c->pixels, w, off, h - off - mark, mark, mark, COL_CORNER_BL);
    fill_rect(c->pixels, w, w - off - mark, h - off - mark, mark, mark, COL_CORNER_BR);

    const int inner_x = border + 16;
    const int inner_y = border + 16;
    const int inner_w = w - 2 * inner_x;
    const int inner_h = h - 2 * inner_y;
    if (inner_w <= 32 || inner_h <= 32) {
        // tiny window: keep the border/markers, skip the fine pattern
        return;
    }

    const int gutter = 8;
    const int cell_w = (inner_w - gutter) / 2;
    const int cell_h = (inner_h - gutter) / 2;

    // top-left: 2x2 checkerboard
    const int cb_x = inner_x, cb_y = inner_y;
    for (int y = cb_y; y < cb_y + cell_h; y++)
        for (int x = cb_x; x < cb_x + cell_w; x++) {
            const bool on = (((x - cb_x) / 2) + ((y - cb_y) / 2)) % 2 == 0;
            c->pixels[(size_t)y * (size_t)w + (size_t)x] = on ? COL_WHITE : COL_BLACK;
        }

    // top-right: 1 px vertical stripes
    const int vs_x = inner_x + cell_w + gutter, vs_y = inner_y;
    for (int y = vs_y; y < vs_y + cell_h; y++)
        for (int x = vs_x; x < vs_x + cell_w; x++)
            c->pixels[(size_t)y * (size_t)w + (size_t)x] = ((x - vs_x) % 2) ? COL_WHITE : COL_BLACK;

    // bottom-left: 1 px horizontal stripes
    const int hs_x = inner_x, hs_y = inner_y + cell_h + gutter;
    for (int y = hs_y; y < hs_y + cell_h; y++)
        for (int x = hs_x; x < hs_x + cell_w; x++)
            c->pixels[(size_t)y * (size_t)w + (size_t)x] = ((y - hs_y) % 2) ? COL_WHITE : COL_BLACK;

    // bottom-right: coarse 16x16 checkerboard
    const int cc_x = inner_x + cell_w + gutter, cc_y = inner_y + cell_h + gutter;
    for (int y = cc_y; y < cc_y + cell_h; y++)
        for (int x = cc_x; x < cc_x + cell_w; x++) {
            const bool on = (((x - cc_x) / 16) + ((y - cc_y) / 16)) % 2 == 0;
            c->pixels[(size_t)y * (size_t)w + (size_t)x] = on ? COL_WHITE : COL_BLACK;
        }
}

static void buffer_release(void* data, struct wl_buffer* buffer) {
    (void)buffer;
    struct client* c = data;
    c->buffer_busy = false;
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static struct wl_buffer* make_colour_buffer(struct client* c, int width, int height, uint32_t colour, void** pixels_out, size_t* size_out) {
    const size_t stride = (size_t)width * 4;
    const size_t size = stride * (size_t)height;
    int fd = create_shm_file(size);
    if (fd < 0)
        return NULL;
    void* pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    uint32_t* p = pixels;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            p[(size_t)y * (size_t)width + (size_t)x] = colour;

    struct wl_shm_pool* pool = wl_shm_create_pool(c->shm, fd, (int32_t)size);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (pixels_out)
        *pixels_out = pixels;
    if (size_out)
        *size_out = size;
    return buffer;
}

static void popup_configure(void* data, struct xdg_popup* popup, int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)data;
    (void)popup;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

static void popup_done(void* data, struct xdg_popup* popup) {
    (void)popup;
    struct client* c = data;
    if (c->popup) {
        xdg_popup_destroy(c->popup);
        c->popup = NULL;
    }
    if (c->popup_xdg) {
        xdg_surface_destroy(c->popup_xdg);
        c->popup_xdg = NULL;
    }
    if (c->popup_surface) {
        wl_surface_destroy(c->popup_surface);
        c->popup_surface = NULL;
    }
}

static const struct xdg_popup_listener popup_listener = {
    .configure = popup_configure,
    .popup_done = popup_done,
};

static void popup_surface_configure(void* data, struct xdg_surface* surface, uint32_t serial) {
    struct client* c = data;
    xdg_surface_ack_configure(surface, serial);
    if (c->popup_buffer && c->popup_surface) {
        wl_surface_attach(c->popup_surface, c->popup_buffer, 0, 0);
        wl_surface_damage_buffer(c->popup_surface, 0, 0, c->popup_width, c->popup_height);
        wl_surface_commit(c->popup_surface);
    }
}

static const struct xdg_surface_listener popup_surface_listener = {
    .configure = popup_surface_configure,
};

static void child_popup_configure(void* data, struct xdg_popup* popup, int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)data;
    (void)popup;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

static void child_popup_done(void* data, struct xdg_popup* popup) {
    (void)popup;
    struct client* c = data;
    if (c->child_popup) {
        xdg_popup_destroy(c->child_popup);
        c->child_popup = NULL;
    }
    if (c->child_xdg) {
        xdg_surface_destroy(c->child_xdg);
        c->child_xdg = NULL;
    }
    if (c->child_surface) {
        wl_surface_destroy(c->child_surface);
        c->child_surface = NULL;
    }
}

static const struct xdg_popup_listener child_popup_listener = {
    .configure = child_popup_configure,
    .popup_done = child_popup_done,
};

static void child_surface_configure(void* data, struct xdg_surface* surface, uint32_t serial) {
    struct client* c = data;
    xdg_surface_ack_configure(surface, serial);
    if (c->child_buffer && c->child_surface) {
        wl_surface_attach(c->child_surface, c->child_buffer, 0, 0);
        wl_surface_damage_buffer(c->child_surface, 0, 0, c->child_width, c->child_height);
        wl_surface_commit(c->child_surface);
    }
}

static const struct xdg_surface_listener child_surface_listener = {
    .configure = child_surface_configure,
};

static void close_child(struct client* c) {
    if (c->child_popup) {
        xdg_popup_destroy(c->child_popup);
        c->child_popup = NULL;
    }
    if (c->child_xdg) {
        xdg_surface_destroy(c->child_xdg);
        c->child_xdg = NULL;
    }
    if (c->child_surface) {
        wl_surface_destroy(c->child_surface);
        c->child_surface = NULL;
    }
    if (c->child_buffer) {
        wl_buffer_destroy(c->child_buffer);
        c->child_buffer = NULL;
    }
    if (c->child_pixels) {
        munmap(c->child_pixels, c->child_pixels_size);
        c->child_pixels = NULL;
    }
}

static void open_child(struct client* c, uint32_t serial) {
    if (!c->popup || c->child_popup)
        return;

    c->child_width = 60;
    c->child_height = 40;
    c->child_surface = wl_compositor_create_surface(c->compositor);
    c->child_xdg = xdg_wm_base_get_xdg_surface(c->wm_base, c->child_surface);
    xdg_surface_add_listener(c->child_xdg, &child_surface_listener, c);

    struct xdg_positioner* positioner = xdg_wm_base_create_positioner(c->wm_base);
    xdg_positioner_set_size(positioner, c->child_width, c->child_height);
    xdg_positioner_set_anchor_rect(positioner, 20, 20, 1, 1);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    c->child_popup = xdg_surface_get_popup(c->child_xdg, c->popup_xdg, positioner);
    xdg_positioner_destroy(positioner);
    xdg_popup_add_listener(c->child_popup, &child_popup_listener, c);

    c->child_buffer = make_colour_buffer(c, c->child_width, c->child_height, ARGB(255, 0, 128, 255), &c->child_pixels, &c->child_pixels_size);
    wl_surface_commit(c->child_surface);
    wl_surface_commit(c->popup_surface);

    if (c->seat)
        xdg_popup_grab(c->child_popup, c->seat, serial);

    log_event(c, "{\"event\":\"child_popup\"}");
}

static void close_popup(struct client* c) {
    if (c->popup) {
        xdg_popup_destroy(c->popup);
        c->popup = NULL;
    }
    if (c->popup_xdg) {
        xdg_surface_destroy(c->popup_xdg);
        c->popup_xdg = NULL;
    }
    if (c->popup_surface) {
        wl_surface_destroy(c->popup_surface);
        c->popup_surface = NULL;
    }
    if (c->popup_buffer) {
        wl_buffer_destroy(c->popup_buffer);
        c->popup_buffer = NULL;
    }
    if (c->popup_pixels) {
        munmap(c->popup_pixels, c->popup_pixels_size);
        c->popup_pixels = NULL;
    }
}

static void open_popup(struct client* c, uint32_t serial) {
    if (c->popup)
        return;

    c->popup_width = 120;
    c->popup_height = 80;
    c->popup_surface = wl_compositor_create_surface(c->compositor);
    c->popup_xdg = xdg_wm_base_get_xdg_surface(c->wm_base, c->popup_surface);
    xdg_surface_add_listener(c->popup_xdg, &popup_surface_listener, c);

    struct xdg_positioner* positioner = xdg_wm_base_create_positioner(c->wm_base);
    xdg_positioner_set_size(positioner, c->popup_width, c->popup_height);
    xdg_positioner_set_anchor_rect(positioner, (int32_t)c->last_x, (int32_t)c->last_y, 1, 1);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    // Real menus request the full set of constraint adjustments, so they are
    // flipped/slid inside the compositor's usable box. Keep the test client
    // representative; without this, reserved areas never affect the popup.
    xdg_positioner_set_constraint_adjustment(positioner, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                             XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y |
                                                             XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y);
    c->popup = xdg_surface_get_popup(c->popup_xdg, c->xdg_surface, positioner);
    xdg_positioner_destroy(positioner);
    xdg_popup_add_listener(c->popup, &popup_listener, c);

    c->popup_buffer = make_colour_buffer(c, c->popup_width, c->popup_height, ARGB(255, 160, 0, 255), &c->popup_pixels, &c->popup_pixels_size);
    wl_surface_commit(c->popup_surface);
    wl_surface_commit(c->surface);

    if (c->seat)
        xdg_popup_grab(c->popup, c->seat, serial);

    log_event(c, "{\"event\":\"popup\",\"x\":%.3f,\"y\":%.3f}", c->last_x, c->last_y);
}

static void create_buffer(struct client* c) {
    const int stride = c->width * 4;
    const size_t size = (size_t)stride * (size_t)c->height;

    int fd = create_shm_file(size);
    if (fd < 0) {
        fprintf(stderr, "ultrabolic-test: shm file failed: %s\n", strerror(errno));
        return;
    }

    c->pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (c->pixels == MAP_FAILED) {
        fprintf(stderr, "ultrabolic-test: mmap failed: %s\n", strerror(errno));
        close(fd);
        c->pixels = NULL;
        return;
    }
    c->pixels_size = size;

    struct wl_shm_pool* pool = wl_shm_create_pool(c->shm, fd, (int32_t)size);
    c->buffer = wl_shm_pool_create_buffer(pool, 0, c->width, c->height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
}

static void toplevel_configure(void* data, struct xdg_toplevel* toplevel, int32_t width, int32_t height, struct wl_array* states) {
    (void)toplevel;
    (void)states;
    // The harness resizes us through the compositor; honour it.
    if (width <= 0 || height <= 0)
        return;
    struct client* c = data;
    log_event(c, "{\"event\":\"configure\",\"w\":%d,\"h\":%d}", width, height);
    if (width == c->width && height == c->height)
        return;

    if (c->buffer) {
        wl_buffer_destroy(c->buffer);
        c->buffer = NULL;
    }
    if (c->pixels) {
        munmap(c->pixels, c->pixels_size);
        c->pixels = NULL;
    }
    c->width  = width;
    c->height = height;
    create_buffer(c);
    if (c->buffer)
        wl_buffer_add_listener(c->buffer, &buffer_listener, c);
    c->buffer_busy = false;
    draw_pattern(c);
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel) {
    (void)toplevel;
    (void)data;
    g_running = 0;
}

static void toplevel_bounds(void* data, struct xdg_toplevel* toplevel, int32_t width, int32_t height) {
    (void)data;
    (void)toplevel;
    (void)width;
    (void)height;
}

static void toplevel_capabilities(void* data, struct xdg_toplevel* toplevel, struct wl_array* capabilities) {
    (void)data;
    (void)toplevel;
    (void)capabilities;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure         = toplevel_configure,
    .close             = toplevel_close,
    .configure_bounds  = toplevel_bounds,
    .wm_capabilities   = toplevel_capabilities,
};

static void xdg_surface_configure(void* data, struct xdg_surface* surface, uint32_t serial) {
    struct client* c = data;
    xdg_surface_ack_configure(surface, serial);
    // The main loop commits one frame for this configure, then clears the flag.
    c->configured = true;
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static void wm_base_ping(void* data, struct xdg_wm_base* base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_base_ping,
};

static void pointer_enter(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer;
    (void)surface;
    struct client* c = data;
    c->enter_serial = serial;
    c->last_x       = wl_fixed_to_double(sx);
    c->last_y       = wl_fixed_to_double(sy);
    log_event(c, "{\"event\":\"enter\",\"x\":%.6f,\"y\":%.6f}", c->last_x, c->last_y);

    // Simulate the real widget cards: raise the minimum size on hover so the
    // compositor grows the card, and release it on leave.
    if (c->grow_on_hover && c->toplevel) {
        xdg_toplevel_set_min_size(c->toplevel, c->width + 120, c->height + 80);
        wl_surface_commit(c->surface);
        wl_display_flush(c->display);
    }
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface) {
    (void)pointer;
    (void)surface;
    struct client* c = data;
    log_event(c, "{\"event\":\"leave\",\"serial\":%u}", serial);
    if (c->grow_on_hover && c->toplevel) {
        xdg_toplevel_set_min_size(c->toplevel, 32, 32);
        wl_surface_commit(c->surface);
        wl_display_flush(c->display);
    }
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer;
    (void)time;
    struct client* c = data;
    c->last_x = wl_fixed_to_double(sx);
    c->last_y = wl_fixed_to_double(sy);
    log_event(c, "{\"event\":\"motion\",\"x\":%.6f,\"y\":%.6f}", c->last_x, c->last_y);
}

static void pointer_button(void* data, struct wl_pointer* pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)pointer;
    (void)time;
    struct client* c = data;
    log_event(c, "{\"event\":\"button\",\"button\":%u,\"state\":%u,\"serial\":%u}", button, state, serial);

    if (state != WL_POINTER_BUTTON_STATE_PRESSED)
        return;
    if (button == 0x111) { // BTN_RIGHT
        if (c->child_popup)
            close_child(c);
        if (c->popup)
            close_popup(c);
        else
            open_popup(c, serial);
    } else if (button == 0x110 && c->popup && !c->child_popup) { // BTN_LEFT
        open_child(c, serial);
    }
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data;
    (void)pointer;
    (void)time;
    (void)axis;
    (void)value;
}

static void pointer_frame(void* data, struct wl_pointer* pointer) {
    (void)data;
    (void)pointer;
}

static void pointer_axis_source(void* data, struct wl_pointer* pointer, uint32_t axis_source) {
    (void)data;
    (void)pointer;
    (void)axis_source;
}

static void pointer_axis_stop(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis) {
    (void)data;
    (void)pointer;
    (void)time;
    (void)axis;
}

static void pointer_axis_discrete(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t discrete) {
    (void)data;
    (void)pointer;
    (void)axis;
    (void)discrete;
}

static void pointer_axis_value120(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t value120) {
    (void)data;
    (void)pointer;
    (void)axis;
    (void)value120;
}

static void pointer_axis_relative_direction(void* data, struct wl_pointer* pointer, uint32_t axis, uint32_t direction) {
    (void)data;
    (void)pointer;
    (void)axis;
    (void)direction;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter  = pointer_enter,
    .leave  = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis   = pointer_axis,
    .frame  = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
    .axis_value120 = pointer_axis_value120,
    .axis_relative_direction = pointer_axis_relative_direction,
};

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t caps) {
    struct client* c = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !c->pointer) {
        c->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(c->pointer, &pointer_listener, c);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && c->pointer) {
        wl_pointer_destroy(c->pointer);
        c->pointer = NULL;
    }
}

static void seat_name(void* data, struct wl_seat* seat, const char* name) {
    (void)data;
    (void)seat;
    (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name         = seat_name,
};

static void registry_global(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    struct client* c = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        c->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        c->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        c->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, version < 5 ? version : 5);
        xdg_wm_base_add_listener(c->wm_base, &wm_base_listener, c);
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        c->seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 7 ? version : 7);
        wl_seat_add_listener(c->seat, &seat_listener, c);
    }
}

static void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global        = registry_global,
    .global_remove = registry_global_remove,
};

int main(int argc, char** argv) {
    int         width  = 320;
    int         height = 240;
    const char* title  = "ultrabolic-test";
    const char* app_id = "ultrabolic-test";
    const char* events = NULL;
    const char* state  = NULL;
    const char* pattern = "default";
    int         geometry_inset = 0;
    bool        grow_on_hover = false;
    bool        unbounded_max = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc)
            width = atoi(argv[++i]);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc)
            height = atoi(argv[++i]);
        else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc)
            title = argv[++i];
        else if (strcmp(argv[i], "--app-id") == 0 && i + 1 < argc)
            app_id = argv[++i];
        else if (strcmp(argv[i], "--events") == 0 && i + 1 < argc)
            events = argv[++i];
        else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc)
            state = argv[++i];
        else if (strcmp(argv[i], "--pattern") == 0 && i + 1 < argc)
            pattern = argv[++i];
        else if (strcmp(argv[i], "--geometry-inset") == 0 && i + 1 < argc)
            geometry_inset = atoi(argv[++i]);
        else if (strcmp(argv[i], "--grow-on-hover") == 0)
            grow_on_hover = true;
        else if (strcmp(argv[i], "--unbounded-max") == 0)
            unbounded_max = true;
    }
    (void)pattern;

    // No SA_RESTART: the loop blocks in wl_display_dispatch when the client is
    // idle, so the signal must interrupt the syscall for g_running to be seen.
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_redraw;
    sigaction(SIGUSR1, &sa, NULL);

    struct client c = {.width = width, .height = height, .events_path = events, .geometry_inset = geometry_inset, .grow_on_hover = grow_on_hover};
    if (events) {
        c.events = fopen(events, "a");
        if (!c.events)
            fprintf(stderr, "ultrabolic-test: cannot open events file %s: %s\n", events, strerror(errno));
    }

    c.display = wl_display_connect(NULL);
    if (!c.display) {
        fprintf(stderr, "ultrabolic-test: cannot connect to Wayland\n");
        return 1;
    }

    c.registry = wl_display_get_registry(c.display);
    wl_registry_add_listener(c.registry, &registry_listener, &c);
    wl_display_roundtrip(c.display);
    wl_display_roundtrip(c.display);

    if (!c.compositor || !c.shm || !c.wm_base) {
        fprintf(stderr, "ultrabolic-test: missing wl_compositor/wl_shm/xdg_wm_base\n");
        return 1;
    }

    c.surface = wl_compositor_create_surface(c.compositor);
    c.xdg_surface = xdg_wm_base_get_xdg_surface(c.wm_base, c.surface);
    xdg_surface_add_listener(c.xdg_surface, &xdg_surface_listener, &c);
    c.toplevel = xdg_surface_get_toplevel(c.xdg_surface);
    xdg_toplevel_add_listener(c.toplevel, &toplevel_listener, &c);
    xdg_toplevel_set_title(c.toplevel, title);
    xdg_toplevel_set_app_id(c.toplevel, app_id);
    xdg_toplevel_set_min_size(c.toplevel, 32, 32);
    if (unbounded_max)
        xdg_toplevel_set_max_size(c.toplevel, 0xFFFFFFFFu, 0xFFFFFFFFu);

    create_buffer(&c);
    if (!c.buffer) {
        fprintf(stderr, "ultrabolic-test: buffer creation failed\n");
        return 1;
    }
    wl_buffer_add_listener(c.buffer, &buffer_listener, &c);
    draw_pattern(&c);

    wl_surface_commit(c.surface);
    wl_display_flush(c.display);

    if (state) {
        FILE* f = fopen(state, "w");
        if (f) {
            fprintf(f, "pid=%d\nwidth=%d\nheight=%d\ntitle=%s\napp_id=%s\ngeometry_inset=%d\n", (int)getpid(), width, height, title, app_id,
                    geometry_inset);
            fclose(f);
        }
    }

    while (g_running) {
        if (g_redraw && c.buffer && !c.buffer_busy) {
            g_redraw = 0;
            draw_pattern(&c);
            wl_surface_attach(c.surface, c.buffer, 0, 0);
            wl_surface_damage_buffer(c.surface, 0, 0, c.width, c.height);
            wl_surface_commit(c.surface);
            wl_display_flush(c.display);
            c.buffer_busy = true;
            c.configured = false;
        }
        if (wl_display_dispatch(c.display) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        // If the configure produced a new buffer, draw and commit it once.
        if (c.configured && c.buffer && !c.buffer_busy) {
            draw_pattern(&c);
            wl_surface_attach(c.surface, c.buffer, 0, 0);
            wl_surface_damage_buffer(c.surface, 0, 0, c.width, c.height);
            wl_surface_commit(c.surface);
            wl_display_flush(c.display);
            c.buffer_busy = true;
            c.configured = false;
        }
    }

    close_child(&c);
    close_popup(&c);
    if (c.pointer)
        wl_pointer_destroy(c.pointer);
    if (c.seat)
        wl_seat_destroy(c.seat);
    if (c.buffer)
        wl_buffer_destroy(c.buffer);
    if (c.pixels)
        munmap(c.pixels, c.pixels_size);
    if (c.toplevel)
        xdg_toplevel_destroy(c.toplevel);
    if (c.xdg_surface)
        xdg_surface_destroy(c.xdg_surface);
    if (c.surface)
        wl_surface_destroy(c.surface);
    if (c.wm_base)
        xdg_wm_base_destroy(c.wm_base);
    if (c.shm)
        wl_shm_destroy(c.shm);
    if (c.compositor)
        wl_compositor_destroy(c.compositor);
    if (c.registry)
        wl_registry_destroy(c.registry);
    if (c.events)
        fclose(c.events);
    wl_display_disconnect(c.display);
    return 0;
}
