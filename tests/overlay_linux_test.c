// Use gtk4-layer-shell's private compositor. Its outputs have no connector
// names or screencopy support, so supply only those two parts of the fixture.
#include "integration-test-common.h"
#include "screenshot_linux.h"
#include <leaf/backends/gtk4/views.h>

static GdkMonitor *target;
#define gdk_monitor_get_connector(m) ((m) == target ? "TEST-2" : "TEST-1")
#include "../src/desktop_linux.c"

bool sg_freeze(const char *connector, Image *image) {
    ASSERT_STR_EQ(connector,"TEST-2");
    *image = (Image){640,480,calloc(640*480,4)};
    return true;
}

static void second_output(void) {
    send_command("create_output 640 480","output_created");
}

// destroy_output sends both .closed and monitor invalidation. Suppress
// invalidation in one run to exercise compositor-only close handling.
static void ignore_invalidation(GdkMonitor *monitor, gpointer data) {
    g_signal_stop_emission_by_name(monitor,"invalidate");
}

static void present(void) {
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    target = g_list_model_get_item(monitors,1);
    ASSERT(target);
    if (!g_strcmp0(g_getenv("SG_OVERLAY_TEST"),"closed"))
        g_signal_connect(target,"invalidate",G_CALLBACK(ignore_invalidation),NULL);
    int cols;
    ASSERT(sg_start("TEST-2",NULL,&cols)>0);

    UNEXPECT_MESSAGE(xdg_surface .get_toplevel);
    EXPECT_MESSAGE(zwlr_layer_shell_v1 .get_layer_surface wl_output 3 "shiguang-screenshot");
    EXPECT_MESSAGE(zwlr_layer_surface_v1 .set_keyboard_interactivity(1));
    EXPECT_MESSAGE(zwlr_layer_surface_v1 .set_exclusive_zone(-1));
    EXPECT_MESSAGE(zwlr_layer_surface_v1 .set_anchor(15));
    EXPECT_MESSAGE(wl_surface .commit);
    GtkWindow *window = leaf_gtk_open("Toolbar",400,40);
    ASSERT(ui.window == window && !gtk_widget_get_realized(GTK_WIDGET(window)));
    ASSERT(gtk_layer_is_layer_window(window));
    ASSERT(gtk_layer_get_monitor(window) == target);
    gtk_window_present(window);
}

static void check_canvas(void) {
    ASSERT_EQ(gtk_widget_get_width(ui.view),640,"%d");
    ASSERT_EQ(gtk_widget_get_height(ui.view),480,"%d");
    UNEXPECT_MESSAGE(zwlr_layer_shell_v1 .get_layer_surface);
    if (!g_strcmp0(g_getenv("SG_OVERLAY_TEST"),"esc")) {
        ASSERT(key(NULL,GDK_KEY_Escape,0,0,NULL));
    } else if (!g_strcmp0(g_getenv("SG_OVERLAY_TEST"),"invalidate")) {
        // No .closed: invalidation must synchronously prevent the fallback map.
        g_signal_emit_by_name(target,"invalidate");
        ASSERT(!gtk_widget_get_mapped(GTK_WIDGET(ui.window)));
    } else {
        EXPECT_MESSAGE(zwlr_layer_surface_v1 .closed);
        send_command("destroy_output 1","output_destroyed");
    }
}

static void check_closed(void) {
    ASSERT(leaf_gtk_closing(ui.window));
    ASSERT(!gtk_widget_get_mapped(GTK_WIDGET(ui.window)));
    gtk_window_destroy(ui.window);
    sg_finish();
    g_object_unref(target);
}

TEST_CALLBACKS(second_output, present, check_canvas, check_closed,)
