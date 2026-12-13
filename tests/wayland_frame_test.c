// Minimal protocol peer: tests never connect to the user's compositor.
#include "screenshot_linux.h"
#include "screencopy-server.h"
#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server.h>

static void output(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    struct wl_resource *r = wl_resource_create(client,&wl_output_interface,4,id);
    wl_resource_set_implementation(r,NULL,NULL,NULL);
    wl_output_send_geometry(r,-100,0,100,100,0,"test","screen",WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_name(r,"TEST-1");
    wl_output_send_done(r);
}

static void destroy(struct wl_client *client, struct wl_resource *r) { wl_resource_destroy(r); }

static void copy(struct wl_client *client, struct wl_resource *frame, struct wl_resource *resource) {
    struct wl_shm_buffer *b = wl_shm_buffer_get(resource);
    assert(b && wl_shm_buffer_get_width(b)==2 && wl_shm_buffer_get_height(b)==1);
    assert(wl_shm_buffer_get_stride(b)==12 && wl_shm_buffer_get_format(b)==WL_SHM_FORMAT_XRGB8888);
    wl_shm_buffer_begin_access(b);
    memcpy(wl_shm_buffer_get_data(b),(uint32_t[]){0x00112233,0x00445566},8);
    wl_shm_buffer_end_access(b);
    zwlr_screencopy_frame_v1_send_flags(frame,0);
    zwlr_screencopy_frame_v1_send_ready(frame,0,0,0);
}

static void capture(struct wl_client *client, struct wl_resource *mgr, uint32_t id,
                    int32_t cursor, struct wl_resource *out) {
    assert(!cursor && out);
    static const struct zwlr_screencopy_frame_v1_interface ops = {.copy=copy,.destroy=destroy};
    struct wl_resource *r = wl_resource_create(client,&zwlr_screencopy_frame_v1_interface,1,id);
    wl_resource_set_implementation(r,&ops,NULL,NULL);
    if (wl_resource_get_user_data(mgr)) zwlr_screencopy_frame_v1_send_failed(r);
    else zwlr_screencopy_frame_v1_send_buffer(r,WL_SHM_FORMAT_XRGB8888,2,1,12);
}

static void manager(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    static const struct zwlr_screencopy_manager_v1_interface ops = {.capture_output=capture,.destroy=destroy};
    struct wl_resource *r = wl_resource_create(client,&zwlr_screencopy_manager_v1_interface,1,id);
    wl_resource_set_implementation(r,&ops,data,NULL);
}

static void disconnected(struct wl_listener *listener, void *data) {
    wl_display_terminate(wl_client_get_display(data));
}

static void test_frame(const char *name, bool denied, bool success) {
    int sockets[2];
    assert(!socketpair(AF_UNIX,SOCK_STREAM,0,sockets));
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        alarm(8);
        close(sockets[0]);
        struct wl_display *d = wl_display_create();
        assert(d && !wl_display_init_shm(d));
        assert(wl_global_create(d,&wl_output_interface,4,NULL,output));
        assert(wl_global_create(d,&zwlr_screencopy_manager_v1_interface,1,denied ? &denied : NULL,manager));
        struct wl_listener listener = {.notify=disconnected};
        wl_client_add_destroy_listener(wl_client_create(d,sockets[1]),&listener);
        wl_display_run(d);
        wl_display_destroy(d);
        _exit(0);
    }
    close(sockets[1]);
    char fd[24];
    snprintf(fd,sizeof fd,"%d",sockets[0]);
    assert(!setenv("WAYLAND_SOCKET",fd,1));
    Image image = {0};
    assert(sg_freeze(name,&image) == success);
    if (success) {
        assert(image.width==2 && image.height==1);
        assert(!memcmp(image.bgra,(uint32_t[]){0xff112233,0xff445566},8));
        free(image.bgra);
    } else assert(!image.bgra);
    int status;
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

void test_wayland(void) {
    test_frame("TEST-1",false,true);
    test_frame("TEST-1",true,false);
    test_frame("TEST-2",false,false);
    puts("private Wayland output, shm copy, denial and unknown connector: OK");
}
