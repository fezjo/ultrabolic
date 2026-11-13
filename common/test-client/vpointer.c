/*
 * ultrabolic virtual pointer injector
 *
 * Connects to a compositor that implements zwlr_virtual_pointer_manager_v1 and
 * reads a tiny command language from stdin so the test harness can script
 * gestures without a physical device:
 *
 *   move X Y          absolute position, normalised to --extent
 *   motion DX DY      relative motion in logical pixels
 *   press BUTTON      button press (linux/input-event-codes, default 272=left)
 *   release BUTTON
 *   click BUTTON
 *   frame
 *   sleep MS
 *   quit
 *
 * This is used inside the nested test compositor, so it works for every
 * implementation that supports the protocol (Hyprland, KWin, ...).
 */

#define _GNU_SOURCE

#include <errno.h>
#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "wlr-virtual-pointer-unstable-v1.h"

struct state {
    struct wl_display*                         display;
    struct wl_registry*                        registry;
    struct wl_seat*                            seat;
    struct zwlr_virtual_pointer_manager_v1*    manager;
    struct zwlr_virtual_pointer_v1*            pointer;
    uint32_t                                   extent_w;
    uint32_t                                   extent_h;
};

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void registry_global(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    struct state* s = data;
    if (strcmp(interface, wl_seat_interface.name) == 0) {
        s->seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 7 ? version : 7);
    } else if (strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        s->manager = wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, version < 2 ? version : 2);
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

static void flush(struct state* s) {
    zwlr_virtual_pointer_v1_frame(s->pointer);
    wl_display_flush(s->display);
    usleep(5000);
}

int main(int argc, char** argv) {
    struct state s = {.extent_w = 0, .extent_h = 0};

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--extent") == 0 && i + 2 < argc) {
            s.extent_w = (uint32_t)atoi(argv[++i]);
            s.extent_h = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--help") == 0) {
            fprintf(stderr, "usage: %s --extent W H  (commands on stdin)\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "ultrabolic-vpointer: unknown argument %s\n", argv[i]);
            return 1;
        }
    }

    s.display = wl_display_connect(NULL);
    if (!s.display) {
        fprintf(stderr, "ultrabolic-vpointer: cannot connect to Wayland\n");
        return 1;
    }

    s.registry = wl_display_get_registry(s.display);
    wl_registry_add_listener(s.registry, &registry_listener, &s);
    wl_display_roundtrip(s.display);
    wl_display_roundtrip(s.display);

    if (!s.manager || !s.seat) {
        fprintf(stderr, "ultrabolic-vpointer: missing virtual pointer manager or wl_seat\n");
        return 1;
    }

    s.pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(s.manager, s.seat);
    wl_display_flush(s.display);
    usleep(20000);

    char*    line = NULL;
    size_t   cap  = 0;
    ssize_t  len;
    while ((len = getline(&line, &cap, stdin)) > 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0)
            continue;

        char     command[32] = {0};
        unsigned a = 0, b = 0;
        int      n = sscanf(line, "%31s %u %u", command, &a, &b);
        if (n < 1)
            continue;

        if (strcmp(command, "quit") == 0) {
            break;
        } else if (strcmp(command, "move") == 0 && n >= 3) {
            if (s.extent_w == 0 || s.extent_h == 0) {
                fprintf(stderr, "ultrabolic-vpointer: move needs --extent\n");
                continue;
            }
            zwlr_virtual_pointer_v1_motion_absolute(s.pointer, now_ms(), a, b, s.extent_w, s.extent_h);
            flush(&s);
        } else if (strcmp(command, "motion") == 0 && n >= 3) {
            zwlr_virtual_pointer_v1_motion(s.pointer, now_ms(), wl_fixed_from_int((int)a), wl_fixed_from_int((int)b));
            flush(&s);
        } else if (strcmp(command, "press") == 0) {
            zwlr_virtual_pointer_v1_button(s.pointer, now_ms(), n >= 2 ? a : BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
            flush(&s);
        } else if (strcmp(command, "release") == 0) {
            zwlr_virtual_pointer_v1_button(s.pointer, now_ms(), n >= 2 ? a : BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            flush(&s);
        } else if (strcmp(command, "click") == 0) {
            zwlr_virtual_pointer_v1_button(s.pointer, now_ms(), n >= 2 ? a : BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
            flush(&s);
            usleep(30000);
            zwlr_virtual_pointer_v1_button(s.pointer, now_ms(), n >= 2 ? a : BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            flush(&s);
        } else if (strcmp(command, "frame") == 0) {
            flush(&s);
        } else if (strcmp(command, "sleep") == 0 && n >= 2) {
            usleep(a * 1000);
        } else {
            fprintf(stderr, "ultrabolic-vpointer: unknown command: %s\n", line);
        }
    }

    free(line);
    if (s.pointer)
        zwlr_virtual_pointer_v1_destroy(s.pointer);
    if (s.manager)
        zwlr_virtual_pointer_manager_v1_destroy(s.manager);
    if (s.seat)
        wl_seat_destroy(s.seat);
    if (s.registry)
        wl_registry_destroy(s.registry);
    wl_display_disconnect(s.display);
    return 0;
}
