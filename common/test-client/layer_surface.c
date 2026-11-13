/*
 * Minimal layer-shell test surface.
 *
 * Creates one anchored layer surface with a solid colour and an exclusive
 * zone. Used by the live suite to check how the compositor arranges bars,
 * docks and sidebars, and whether window drag bounds respect the reserved
 * area.
 *
 * Usage:
 *   ultrabolic-layer --namespace NAME [--edge left|right]
 *                    [--exclusive PX] [--width PX] [--height PX]
 *                    [--margin PX] [--colour 0xAARRGGBB]
 *
 * A height of 0 stretches between the top and bottom anchors. The process
 * prints "CONFIGURED <w> <h>" after the first commit and "READY" once the
 * surface is mapped, then stays alive until killed.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1.h"

static struct wl_display        *display;
static struct wl_compositor     *compositor;
static struct wl_shm            *shm;
static struct wl_output         *output;
static struct zwlr_layer_shell_v1 *layer_shell;

static struct wl_surface              *surface;
static struct zwlr_layer_surface_v1   *layer_surface;
static struct wl_buffer               *buffer;
static void                           *pixels;
static size_t                          pixels_size;

static int   configured;
static int   running = 1;
static int   arg_width = 40;
static int   arg_height = 0;
static int   arg_exclusive = 0;
static int   arg_margin = 0;
static char  arg_namespace[128] = "ultrabolic-test-layer";
static char  arg_edge[8] = "left";
static uint32_t arg_colour = 0xffff0000; /* ARGB */

static void handle_signal(int sig) {
    (void)sig;
    running = 0;
}

static void handle_usr1(int sig) {
    (void)sig;
}

static void shm_format(void *data, struct wl_shm *wl_shm, uint32_t format) {
    (void)data;
    (void)wl_shm;
    (void)format;
}

static const struct wl_shm_listener shm_listener = {
    .format = shm_format,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    (void)data;
    (void)version;

    if (strcmp(interface, wl_compositor_interface.name) == 0)
        compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    else if (strcmp(interface, wl_shm_interface.name) == 0)
        shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0)
        layer_shell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 4);
    else if (strcmp(interface, wl_output_interface.name) == 0 && !output)
        output = wl_registry_bind(registry, name, &wl_output_interface, 1);
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global        = registry_global,
    .global_remove = registry_global_remove,
};

static int create_shm_buffer(int width, int height) {
    const int stride = width * 4;
    const int size   = stride * height;
    char      name[64];

    snprintf(name, sizeof(name), "/ultrabolic-layer-%d", getpid());
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fprintf(stderr, "shm_open: %s\n", strerror(errno));
        return -1;
    }
    shm_unlink(name);

    if (ftruncate(fd, size) < 0) {
        fprintf(stderr, "ftruncate: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        fprintf(stderr, "mmap: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    pixels_size = size;

    for (int i = 0; i < size / 4; i++)
        ((uint32_t *)pixels)[i] = arg_colour;

    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    if (!buffer) {
        fprintf(stderr, "failed to create shm buffer\n");
        return -1;
    }
    return 0;
}

static void layer_surface_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t width, uint32_t height) {
    (void)data;
    (void)ls;

    if (width == 0 || height == 0) {
        fprintf(stderr, "configure with empty size %ux%u\n", width, height);
        return;
    }

    zwlr_layer_surface_v1_ack_configure(ls, serial);

    if (buffer) {
        wl_buffer_destroy(buffer);
        buffer = NULL;
        munmap(pixels, pixels_size);
        pixels = NULL;
    }

    if (create_shm_buffer((int)width, (int)height) < 0)
        return;

    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, (int)width, (int)height);
    wl_surface_commit(surface);

    configured = 1;
    printf("CONFIGURED %u %u\n", width, height);
    fflush(stdout);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    (void)ls;
    running = 0;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
    .configure = layer_surface_configure,
    .closed    = layer_surface_closed,
};

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s --namespace NAME [--edge left|right] [--exclusive PX]\n"
            "          [--width PX] [--height PX] [--margin PX] [--colour 0xAARRGGBB]\n",
            argv0);
}

static int parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--namespace") == 0 && i + 1 < argc)
            snprintf(arg_namespace, sizeof(arg_namespace), "%s", argv[++i]);
        else if (strcmp(argv[i], "--edge") == 0 && i + 1 < argc)
            snprintf(arg_edge, sizeof(arg_edge), "%s", argv[++i]);
        else if (strcmp(argv[i], "--exclusive") == 0 && i + 1 < argc)
            arg_exclusive = atoi(argv[++i]);
        else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc)
            arg_width = atoi(argv[++i]);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc)
            arg_height = atoi(argv[++i]);
        else if (strcmp(argv[i], "--margin") == 0 && i + 1 < argc)
            arg_margin = atoi(argv[++i]);
        else if (strcmp(argv[i], "--colour") == 0 && i + 1 < argc)
            arg_colour = (uint32_t)strtoul(argv[++i], NULL, 0);
        else {
            usage(argv[0]);
            return -1;
        }
    }

    if (strcmp(arg_edge, "left") != 0 && strcmp(arg_edge, "right") != 0) {
        fprintf(stderr, "--edge must be left or right\n");
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (parse_args(argc, argv) < 0)
        return 1;

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGUSR1, handle_usr1);

    display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "failed to connect to Wayland display\n");
        return 1;
    }

    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);

    if (!compositor || !shm || !layer_shell) {
        fprintf(stderr, "missing wl_compositor, wl_shm or zwlr_layer_shell_v1\n");
        return 1;
    }

    wl_shm_add_listener(shm, &shm_listener, NULL);

    surface = wl_compositor_create_surface(compositor);
    layer_surface = zwlr_layer_shell_v1_get_layer_surface(layer_shell, surface, output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, arg_namespace);
    zwlr_layer_surface_v1_add_listener(layer_surface, &layer_surface_listener, NULL);

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    if (strcmp(arg_edge, "left") == 0)
        anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    else
        anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;

    zwlr_layer_surface_v1_set_anchor(layer_surface, anchor);
    zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)arg_width, (uint32_t)arg_height);
    zwlr_layer_surface_v1_set_exclusive_zone(layer_surface, arg_exclusive);
    zwlr_layer_surface_v1_set_margin(layer_surface, arg_margin, arg_margin, arg_margin, arg_margin);
    zwlr_layer_surface_v1_set_keyboard_interactivity(layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(surface);

    while (running && !configured)
        wl_display_dispatch(display);

    if (configured) {
        puts("READY");
        fflush(stdout);
    }

    while (running)
        wl_display_dispatch(display);

    if (buffer)
        wl_buffer_destroy(buffer);
    if (pixels && pixels != MAP_FAILED)
        munmap(pixels, pixels_size);
    zwlr_layer_surface_v1_destroy(layer_surface);
    wl_surface_destroy(surface);
    wl_display_disconnect(display);
    return configured ? 0 : 1;
}
