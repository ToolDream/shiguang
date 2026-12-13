#define _GNU_SOURCE
#include "screenshot_linux.h"
#include "screencopy.h"
#include <errno.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

// Keep capture on a private connection. Only the selected monitor is copied,
// before creating any Shiguang window. No temporary image file or cursor.
typedef struct {
    struct wl_output *output;
    char *name;
    int transform;
} Monitor;

typedef struct {
    struct zwlr_screencopy_manager_v1 *manager;
    struct wl_shm *shm;
    GPtrArray *monitors;
    struct wl_buffer *buffer;
    void *mapping;
    uint32_t width, height, stride, format;
    bool done, ready, inverted;
} Capture;

static void geometry(void *data, struct wl_output *out, int32_t x, int32_t y,
                     int32_t w, int32_t h, int32_t subpixel, const char *make,
                     const char *model, int32_t transform) {
    ((Monitor *)data)->transform = transform;
}
static void name(void *data, struct wl_output *out, const char *value) {
    Monitor *m = data;
    g_free(m->name);
    m->name = g_strdup(value);
}
static void mode(void *data, struct wl_output *out, uint32_t flags, int32_t w, int32_t h, int32_t rate) {}
static void done(void *data, struct wl_output *out) {}
static void scale(void *data, struct wl_output *out, int32_t factor) {}
static void description(void *data, struct wl_output *out, const char *value) {}
static const struct wl_output_listener output_events = {geometry,mode,done,scale,name,description};

static void release_monitor(void *data) {
    Monitor *m = data;
    wl_output_destroy(m->output);
    g_free(m->name);
    g_free(m);
}

static void global(void *data, struct wl_registry *r, uint32_t id, const char *iface, uint32_t version) {
    Capture *c = data;
    if (!strcmp(iface,wl_output_interface.name) && version >= 4) {
        Monitor *m = g_new0(Monitor,1);
        m->output = wl_registry_bind(r,id,&wl_output_interface,4);
        wl_output_add_listener(m->output,&output_events,m);
        g_ptr_array_add(c->monitors,m);
    } else if (!strcmp(iface,wl_shm_interface.name)) {
        c->shm = wl_registry_bind(r,id,&wl_shm_interface,1);
    } else if (!strcmp(iface,zwlr_screencopy_manager_v1_interface.name)) {
        // Version 1 advertises one shm format; copy immediately on buffer.
        c->manager = wl_registry_bind(r,id,&zwlr_screencopy_manager_v1_interface,1);
    }
}
static void global_remove(void *data, struct wl_registry *r, uint32_t id) {}
static const struct wl_registry_listener registry_events = {global,global_remove};

static void buffer(void *data, struct zwlr_screencopy_frame_v1 *frame,
                   uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
    Capture *c = data;
    c->done = true;
    if (c->buffer || !image_bytes(w,h) || w > 32767 || h > 32767 ||
        stride < w*4 || stride%4 || stride > (512u*1024*1024)/h) return;
    int size = stride*h;
    int fd = memfd_create("shiguang-frame",MFD_CLOEXEC);
    if (fd < 0) return;
    if (!ftruncate(fd,size)) {
        c->mapping = mmap(NULL,size,PROT_READ,MAP_SHARED,fd,0);
        if (c->mapping != MAP_FAILED) {
            c->width=w; c->height=h; c->stride=stride; c->format=format;
            struct wl_shm_pool *pool = wl_shm_create_pool(c->shm,fd,size);
            c->buffer = wl_shm_pool_create_buffer(pool,0,w,h,stride,format);
            wl_shm_pool_destroy(pool);
        }
    }
    close(fd);
    if (!c->buffer) return;
    c->done = false;
    zwlr_screencopy_frame_v1_copy(frame,c->buffer);
}

static void flags(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t value) {
    ((Capture *)data)->inverted = value & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
}
static void ready(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t hi, uint32_t lo, uint32_t ns) {
    Capture *c = data;
    c->done = c->ready = true;
}
static void failed(void *data, struct zwlr_screencopy_frame_v1 *frame) {
    ((Capture *)data)->done = true;
}
static const struct zwlr_screencopy_frame_v1_listener events = {
    .buffer=buffer, .flags=flags, .ready=ready, .failed=failed
};

static void synced(void *data, struct wl_callback *cb, uint32_t serial) { *(bool *)data = true; }
static const struct wl_callback_listener sync_events = {synced};

static bool wait_events(struct wl_display *display, bool *complete, gint64 deadline) {
    struct pollfd p = {.fd=wl_display_get_fd(display),.events=POLLIN};
    while (!*complete) {
        int ms = (deadline-g_get_monotonic_time())/1000;
        if (ms <= 0 || wl_display_flush(display) < 0) return false;
        if (poll(&p,1,ms) <= 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (wl_display_dispatch(display) < 0) return false;
    }
    return true;
}

bool sg_freeze(const char *connector, Image *image) {
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return false;
    Capture c = {.monitors=g_ptr_array_new_with_free_func(release_monitor)};
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry,&registry_events,&c);
    gint64 deadline = g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    bool ok = false;
    // Registry, then initial output names/transforms. Both share the frame deadline.
    for (int i=0; i<2; ++i) {
        bool complete = false;
        struct wl_callback *cb = wl_display_sync(display);
        wl_callback_add_listener(cb,&sync_events,&complete);
        bool success = wait_events(display,&complete,deadline);
        wl_callback_destroy(cb);
        if (!success) goto cleanup;
    }
    if (!c.shm || !c.manager) goto cleanup;
    for (guint i=0; i<c.monitors->len; ++i) {
        Monitor *m = g_ptr_array_index(c.monitors,i);
        if (!m->name || strcmp(m->name,connector) || m->transform != WL_OUTPUT_TRANSFORM_NORMAL) continue;
        struct zwlr_screencopy_frame_v1 *frame =
            zwlr_screencopy_manager_v1_capture_output(c.manager,0,m->output);
        zwlr_screencopy_frame_v1_add_listener(frame,&events,&c);
        if (wait_events(display,&c.done,deadline) && c.ready && c.buffer)
            ok = sg_pixels(image,c.mapping,c.width,c.height,c.stride,c.format,c.inverted);
        zwlr_screencopy_frame_v1_destroy(frame);
        break;
    }
cleanup:
    if (c.buffer) wl_buffer_destroy(c.buffer);
    if (c.mapping && c.mapping != MAP_FAILED) munmap(c.mapping,c.stride*c.height);
    if (c.manager) zwlr_screencopy_manager_v1_destroy(c.manager);
    if (c.shm) wl_shm_destroy(c.shm);
    g_ptr_array_unref(c.monitors);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return ok;
}
