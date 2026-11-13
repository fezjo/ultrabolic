/*
 * ultrabolic window capture client
 *
 * Captures one foreign toplevel through ext-image-copy-capture and writes a
 * binary PPM (P6). Used by the live tests to assert that a window capture
 * returns the client's full buffer, not the field-scaled on-screen version.
 *
 *   ultrabolic-window-capture --app-id ultrabolic-test --output /tmp/win.ppm
 *   ultrabolic-window-capture --title ultrabolic-test --output /tmp/win.ppm
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

#include "ext-foreign-toplevel-list-v1.h"
#include "ext-image-capture-source-v1.h"
#include "ext-image-copy-capture-v1.h"

struct toplevel {
    struct ext_foreign_toplevel_handle_v1* handle;
    char*                                  app_id;
    char*                                  title;
    char*                                  identifier;
    bool                                   done;
    bool                                   closed;
    struct toplevel*                       next;
};

struct capture {
    struct wl_display*                                        display;
    struct wl_registry*                                       registry;
    struct wl_shm*                                            shm;
    struct ext_foreign_toplevel_list_v1*                      toplevel_list;
    struct ext_foreign_toplevel_image_capture_source_manager_v1* source_manager;
    struct ext_image_copy_capture_manager_v1*                 capture_manager;

    struct toplevel* toplevels;

    struct ext_image_capture_source_v1*          source;
    struct ext_image_copy_capture_session_v1*    session;
    struct ext_image_copy_capture_frame_v1*      frame;
    struct wl_buffer*                            buffer;
    uint8_t*                                     pixels;
    size_t                                       pixels_size;
    int                                          width;
    int                                          height;
    bool                                         constraints_done;
    bool                                         captured;
    bool                                         failed;
    const char*                                  output;
};

static void handle_title(void* data, struct ext_foreign_toplevel_handle_v1* handle, const char* title) {
    (void)handle;
    struct toplevel* t = data;
    free(t->title);
    t->title = strdup(title ? title : "");
}

static void handle_app_id(void* data, struct ext_foreign_toplevel_handle_v1* handle, const char* app_id) {
    (void)handle;
    struct toplevel* t = data;
    free(t->app_id);
    t->app_id = strdup(app_id ? app_id : "");
}

static void handle_identifier(void* data, struct ext_foreign_toplevel_handle_v1* handle, const char* identifier) {
    (void)handle;
    struct toplevel* t = data;
    free(t->identifier);
    t->identifier = strdup(identifier ? identifier : "");
}

static void handle_done(void* data, struct ext_foreign_toplevel_handle_v1* handle) {
    (void)handle;
    struct toplevel* t = data;
    t->done = true;
}

static void handle_closed(void* data, struct ext_foreign_toplevel_handle_v1* handle) {
    (void)handle;
    struct toplevel* t = data;
    t->closed = true;
}

static const struct ext_foreign_toplevel_handle_v1_listener handle_listener = {
    .title      = handle_title,
    .app_id     = handle_app_id,
    .identifier = handle_identifier,
    .done       = handle_done,
    .closed     = handle_closed,
};

static void on_toplevel(void* data, struct ext_foreign_toplevel_list_v1* list, struct ext_foreign_toplevel_handle_v1* handle) {
    (void)list;
    struct capture* c = data;
    struct toplevel* t = calloc(1, sizeof(*t));
    t->handle = handle;
    t->app_id = strdup("");
    t->title = strdup("");
    t->identifier = strdup("");
    t->next = c->toplevels;
    c->toplevels = t;
    ext_foreign_toplevel_handle_v1_add_listener(handle, &handle_listener, t);
}

static void on_finished(void* data, struct ext_foreign_toplevel_list_v1* list) {
    (void)list;
    (void)data;
}

static const struct ext_foreign_toplevel_list_v1_listener toplevel_list_listener = {
    .toplevel = on_toplevel,
    .finished = on_finished,
};

static void session_buffer_size(void* data, struct ext_image_copy_capture_session_v1* session, uint32_t width, uint32_t height) {
    (void)session;
    struct capture* c = data;
    c->width = (int)width;
    c->height = (int)height;
    fprintf(stderr, "capture: buffer_size %ux%u\n", width, height);
}

static void session_shm_format(void* data, struct ext_image_copy_capture_session_v1* session, uint32_t format) {
    (void)data;
    (void)session;
    fprintf(stderr, "capture: shm_format %u\n", format);
}

static void session_dmabuf_device(void* data, struct ext_image_copy_capture_session_v1* session, struct wl_array* device) {
    (void)data;
    (void)session;
    (void)device;
}

static void session_dmabuf_format(void* data, struct ext_image_copy_capture_session_v1* session, uint32_t format, struct wl_array* modifiers) {
    (void)data;
    (void)session;
    (void)format;
    (void)modifiers;
}

static void session_done(void* data, struct ext_image_copy_capture_session_v1* session) {
    (void)session;
    struct capture* c = data;
    if (c->constraints_done || c->width <= 0 || c->height <= 0)
        return;
    c->constraints_done = true;
    fprintf(stderr, "capture: constraints done (%dx%d)\n", c->width, c->height);
}

static void session_stopped(void* data, struct ext_image_copy_capture_session_v1* session) {
    (void)session;
    struct capture* c = data;
    c->failed = true;
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
    .buffer_size   = session_buffer_size,
    .shm_format    = session_shm_format,
    .dmabuf_device = session_dmabuf_device,
    .dmabuf_format = session_dmabuf_format,
    .done          = session_done,
    .stopped       = session_stopped,
};

static int create_shm_buffer(struct capture* c) {
    const size_t stride = (size_t)c->width * 4;
    const size_t size = stride * (size_t)c->height;

    int fd = memfd_create("ultrabolic-window-capture", MFD_CLOEXEC);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }

    c->pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (c->pixels == MAP_FAILED) {
        close(fd);
        c->pixels = NULL;
        return -1;
    }
    c->pixels_size = size;

    struct wl_shm_pool* pool = wl_shm_create_pool(c->shm, fd, (int32_t)size);
    c->buffer = wl_shm_pool_create_buffer(pool, 0, c->width, c->height, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return 0;
}

static void frame_transform(void* data, struct ext_image_copy_capture_frame_v1* frame, uint32_t transform) {
    (void)data;
    (void)frame;
    (void)transform;
}

static void frame_damage(void* data, struct ext_image_copy_capture_frame_v1* frame, int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)data;
    (void)frame;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

static void frame_presentation_time(void* data, struct ext_image_copy_capture_frame_v1* frame, uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec) {
    (void)data;
    (void)frame;
    (void)sec_hi;
    (void)sec_lo;
    (void)nsec;
}

static void frame_ready(void* data, struct ext_image_copy_capture_frame_v1* frame) {
    (void)frame;
    struct capture* c = data;
    c->captured = true;
    size_t nonzero = 0;
    for (size_t i = 0; i < c->pixels_size; i += 4)
        if (c->pixels[i] || c->pixels[i + 1] || c->pixels[i + 2])
            nonzero++;
    fprintf(stderr, "capture: ready, nonzero pixels=%zu/%d\n", nonzero, c->width * c->height);
}

static void frame_failed(void* data, struct ext_image_copy_capture_frame_v1* frame, uint32_t reason) {
    (void)frame;
    struct capture* c = data;
    fprintf(stderr, "ultrabolic-window-capture: frame failed (%u)\n", reason);
    c->failed = true;
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
    .transform         = frame_transform,
    .damage            = frame_damage,
    .presentation_time = frame_presentation_time,
    .ready             = frame_ready,
    .failed            = frame_failed,
};

static void registry_global(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    struct capture* c = data;
    if (strcmp(interface, wl_shm_interface.name) == 0) {
        c->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, ext_foreign_toplevel_list_v1_interface.name) == 0) {
        c->toplevel_list = wl_registry_bind(registry, name, &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(c->toplevel_list, &toplevel_list_listener, c);
    } else if (strcmp(interface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) == 0) {
        c->source_manager = wl_registry_bind(registry, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
        c->capture_manager = wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1);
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

static struct toplevel* find_toplevel(struct capture* c, const char* app_id, const char* title) {
    for (struct toplevel* t = c->toplevels; t; t = t->next) {
        if (t->closed)
            continue;
        if (app_id && strcmp(t->app_id, app_id) == 0)
            return t;
        if (title && strcmp(t->title, title) == 0)
            return t;
    }
    return NULL;
}

static int write_ppm(struct capture* c) {
    FILE* f = fopen(c->output, "wb");
    if (!f) {
        fprintf(stderr, "ultrabolic-window-capture: cannot write %s: %s\n", c->output, strerror(errno));
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", c->width, c->height);
    for (int y = 0; y < c->height; y++) {
        for (int x = 0; x < c->width; x++) {
            const uint8_t* p = c->pixels + ((size_t)y * (size_t)c->width + (size_t)x) * 4;
            // ARGB8888 little-endian: B, G, R, A
            fputc(p[2], f);
            fputc(p[1], f);
            fputc(p[0], f);
        }
    }
    fclose(f);
    return 0;
}

int main(int argc, char** argv) {
    const char* app_id = NULL;
    const char* title = NULL;
    struct capture c = {0};

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--app-id") == 0 && i + 1 < argc)
            app_id = argv[++i];
        else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc)
            title = argv[++i];
        else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc)
            c.output = argv[++i];
    }
    if ((!app_id && !title) || !c.output) {
        fprintf(stderr, "usage: %s (--app-id ID | --title TITLE) --output FILE.ppm\n", argv[0]);
        return 2;
    }

    c.display = wl_display_connect(NULL);
    if (!c.display) {
        fprintf(stderr, "ultrabolic-window-capture: cannot connect to Wayland\n");
        return 1;
    }
    c.registry = wl_display_get_registry(c.display);
    wl_registry_add_listener(c.registry, &registry_listener, &c);
    wl_display_roundtrip(c.display);
    wl_display_roundtrip(c.display);

    if (!c.shm || !c.toplevel_list || !c.source_manager || !c.capture_manager) {
        fprintf(stderr, "ultrabolic-window-capture: missing required protocols\n");
        return 1;
    }

    // Wait for the toplevel list to settle.
    for (int i = 0; i < 20; i++) {
        wl_display_roundtrip(c.display);
        usleep(25000);
    }

    struct toplevel* target = find_toplevel(&c, app_id, title);
    if (!target) {
        fprintf(stderr, "ultrabolic-window-capture: toplevel not found (app_id=%s title=%s)\n", app_id ? app_id : "-", title ? title : "-");
        return 1;
    }

    c.source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(c.source_manager, target->handle);
    c.session = ext_image_copy_capture_manager_v1_create_session(c.capture_manager, c.source, 0);
    ext_image_copy_capture_session_v1_add_listener(c.session, &session_listener, &c);

    for (int i = 0; i < 40 && !c.constraints_done && !c.failed; i++) {
        wl_display_roundtrip(c.display);
        usleep(25000);
    }
    if (!c.constraints_done || c.width <= 0 || c.height <= 0) {
        fprintf(stderr, "ultrabolic-window-capture: no buffer constraints\n");
        return 1;
    }

    if (create_shm_buffer(&c) != 0) {
        fprintf(stderr, "ultrabolic-window-capture: cannot create shm buffer\n");
        return 1;
    }

    c.frame = ext_image_copy_capture_session_v1_create_frame(c.session);
    ext_image_copy_capture_frame_v1_add_listener(c.frame, &frame_listener, &c);
    ext_image_copy_capture_frame_v1_attach_buffer(c.frame, c.buffer);
    ext_image_copy_capture_frame_v1_damage_buffer(c.frame, 0, 0, c.width, c.height);
    ext_image_copy_capture_frame_v1_capture(c.frame);

    for (int i = 0; i < 200 && !c.captured && !c.failed; i++) {
        if (wl_display_dispatch(c.display) < 0)
            break;
    }

    if (!c.captured) {
        fprintf(stderr, "ultrabolic-window-capture: capture did not finish\n");
        return 1;
    }

    if (write_ppm(&c) != 0)
        return 1;

    // Keep the protocol objects alive until after the copy; then destroy.
    ext_image_copy_capture_frame_v1_destroy(c.frame);
    ext_image_copy_capture_session_v1_destroy(c.session);
    ext_image_capture_source_v1_destroy(c.source);
    if (c.buffer)
        wl_buffer_destroy(c.buffer);
    if (c.pixels)
        munmap(c.pixels, c.pixels_size);
    for (struct toplevel* t = c.toplevels; t;) {
        struct toplevel* next = t->next;
        ext_foreign_toplevel_handle_v1_destroy(t->handle);
        free(t->app_id);
        free(t->title);
        free(t->identifier);
        free(t);
        t = next;
    }
    ext_foreign_toplevel_list_v1_destroy(c.toplevel_list);
    ext_foreign_toplevel_image_capture_source_manager_v1_destroy(c.source_manager);
    ext_image_copy_capture_manager_v1_destroy(c.capture_manager);
    wl_shm_destroy(c.shm);
    wl_registry_destroy(c.registry);
    wl_display_disconnect(c.display);
    return 0;
}
