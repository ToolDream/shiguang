// Exercise the real copy action and GTK PNG provider without a display or system clipboard.
#include <assert.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdbool.h>

static bool closed, accept_copy;
#define gtk_label_set_text(label, text) ((void)0)
#define gtk_widget_set_visible(widget, visible) ((void)0)
#define gtk_widget_get_clipboard(widget) NULL
#define gdk_clipboard_set_content(clip, source) ((void)(clip), accept_copy)
#define gdk_display_flush(display) ((void)0)
#define gtk_window_close(window) (closed = true)
#include "../src/desktop_linux.c"

static void written(GObject *provider, GAsyncResult *result, gpointer done) {
    assert(gdk_content_provider_write_mime_type_finish(GDK_CONTENT_PROVIDER(provider),result,NULL));
    *(bool *)done = true;
}

int main(void) {
    SgCanvas *s = &ui.canvas;
    s->image = (Image){180,100,calloc(180*100,4)};
    sg_begin(s,(EditPoint){10,10},false);
    sg_end(s,(EditPoint){150,85});
    s->tool = RECTANGLE;
    s->color = 0xff0000;
    sg_begin(s,(EditPoint){40,40},false);
    sg_end(s,(EditPoint){90,60});
    assert(s->history.used == 1);
    g_autoptr(GBytes) expected = sg_png(s);
    sg_action(ACT_COPY);
    assert(!closed && !ui.clipboard);
    accept_copy = true;
    sg_action(ACT_COPY);
    assert(closed && ui.clipboard);
    sg_clear(s);
    bool done = false;
    g_autoptr(GOutputStream) out = g_memory_output_stream_new_resizable();
    gdk_content_provider_write_mime_type_async(ui.clipboard,"image/png",out,G_PRIORITY_DEFAULT,
                                                NULL,written,&done);
    while (!done) g_main_context_iteration(NULL,TRUE);
    assert(g_output_stream_close(out,NULL,NULL));
    g_autoptr(GBytes) actual = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(out));
    assert(g_bytes_equal(expected,actual));
    g_clear_object(&ui.clipboard);
    puts("copy rejection, retry and selected PNG after canvas release: OK");
}
