#include "screenshot_linux.h"
#include "panel_linux.h"
#include <gtk/gtk.h>
#include <gdk/wayland/gdkwayland.h>
#include <gtk4-layer-shell.h>
#include <stdlib.h>
#include <math.h>

typedef struct {
    GtkWidget *host, *controls, *face, *buttons[BAR_BUTTONS];
    int first, count;
} PanelView;

static struct {
    SgCanvas canvas;
    SgPanel panel;
    PanelView bar, shapes, colors;
    char **labels;
    GdkMonitor *monitor;
    GtkWindow *window;
    GtkWidget *view, *prompt, *entry, *hint;
    cairo_surface_t *frozen;
    bool saving;
    double start_x, start_y;
    GdkContentProvider *clipboard;
    gulong hook;
} ui;

static void hint(const char *msg) {
    gtk_label_set_text(GTK_LABEL(ui.hint),msg);
    gtk_widget_set_visible(ui.hint,*msg != 0);
}

static void place(GtkWidget *w, int x, int y) {
    gtk_widget_set_margin_start(w,MAX(0,x));
    gtk_widget_set_margin_top(w,MAX(0,y));
}

static void paint_panel(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data) {
    PanelView *v = data;
    unsigned states[BAR_BUTTONS] = {0};
    for (int i=0; i<v->count; ++i) {
        if (!v->buttons[i]) continue;
        GtkStateFlags flags = gtk_widget_get_state_flags(v->buttons[i]);
        if (flags & GTK_STATE_FLAG_PRELIGHT) states[i] |= HOT;
        if (flags & GTK_STATE_FLAG_ACTIVE) states[i] |= PRESSED;
        if (flags & GTK_STATE_FLAG_FOCUS_VISIBLE) states[i] |= FOCUSED;
    }
    sg_draw_panel(cr,&ui.panel,v->first,states);
}

static void bind_button(PanelView *v, GtkWidget *button, int index, const char *label) {
    v->buttons[index] = button;
    gtk_widget_set_tooltip_text(button,label);
    g_signal_connect_object(button,"state-flags-changed",G_CALLBACK(gtk_widget_queue_draw),v->face,G_CONNECT_SWAPPED);
}

// Leaf retains native controls, accessibility and event delivery. Match their
// labels rather than relying on GtkFixed insertion order (Leaf uses a table).
static void bind_leaf(GtkWidget *widget) {
    if (GTK_IS_BUTTON(widget)) {
        GtkWidget *child = gtk_button_get_child(GTK_BUTTON(widget));
        GtkWidget *label = GTK_IS_LABEL(child) ? child : gtk_widget_get_last_child(child);
        if (!GTK_IS_LABEL(label)) return;
        for (int i=0; i<BAR_BUTTONS; ++i)
            if (!strcmp(gtk_label_get_text(GTK_LABEL(label)),ui.labels[i]))
                bind_button(&ui.bar,widget,i,ui.labels[i]);
        return;
    }
    for (GtkWidget *w=gtk_widget_get_first_child(widget); w; w=gtk_widget_get_next_sibling(w))
        bind_leaf(w);
}

static void menu_click(GtkButton *button, gpointer data) { sg_action(GPOINTER_TO_INT(data)); }

// GTK can keep :focus-visible on a button clicked again after Shift+Tab.
// Only switch cue mode; the original Leaf/GTK button still receives the click.
static void pointer_press(GtkGestureClick *gesture, int count, double x, double y, gpointer data) {
    gtk_window_set_focus_visible(ui.window,FALSE);
}

static void panel_view(GtkWidget *overlay, PanelView *v, GtkWidget *controls, int first, int count) {
    v->first = first;
    v->count = count;
    v->host = gtk_overlay_new();
    v->face = gtk_drawing_area_new();
    v->controls = controls;
    GtkGesture *pointer = gtk_gesture_click_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(pointer),GTK_PHASE_CAPTURE);
    g_signal_connect(pointer,"pressed",G_CALLBACK(pointer_press),NULL);
    gtk_widget_add_controller(v->host,GTK_EVENT_CONTROLLER(pointer));
    gtk_overlay_set_child(GTK_OVERLAY(v->host),controls);
    gtk_widget_set_can_target(v->face,FALSE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(v->face),paint_panel,v,NULL);
    gtk_overlay_add_overlay(GTK_OVERLAY(v->host),v->face);
    gtk_widget_add_css_class(v->host,"sg-controls");
    gtk_widget_set_halign(v->host,GTK_ALIGN_START);
    gtk_widget_set_valign(v->host,GTK_ALIGN_START);
    gtk_widget_set_visible(v->host,FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay),v->host);
    if (first==ACT_SHAPES) return;
    for (int i=0; i<count; ++i) {
        const char *label = first==ACT_RECTANGLE ? sg_shapes[i] : sg_swatches[i];
        GtkWidget *item = gtk_button_new_with_label(label);
        gtk_fixed_put(GTK_FIXED(controls),item,0,0);
        bind_button(v,item,i,label);
        g_signal_connect(item,"clicked",G_CALLBACK(menu_click),GINT_TO_POINTER(first+i));
    }
}

static void show_panel(PanelView *v, Dock dock, bool show) {
    gtk_widget_set_visible(v->host,show);
    if (!show) return;
    Rect b = dock.bounds;
    place(v->host,b.left,b.top);
    gtk_widget_set_size_request(v->host,b.right-b.left,b.bottom-b.top);
    for (int i=0; i<v->count; ++i) {
        GtkWidget *item = v->buttons[i];
        if (!item) continue;
        gtk_widget_set_sensitive(item,sg_enabled(&ui.panel,v->first+i));
        // Leaf lays out its own row(s); only the popup uses native fixed positioning.
        if (v->first!=ACT_SHAPES) {
            Rect r = sg_button(dock,v->first,i);
            gtk_fixed_move(GTK_FIXED(gtk_widget_get_parent(item)),item,r.left,r.top);
            gtk_widget_set_size_request(item,r.right-r.left,r.bottom-r.top);
        }
    }
    gtk_widget_queue_draw(v->face);
}

static void layout(void) {
    int w = gtk_widget_get_width(ui.view), h = gtk_widget_get_height(ui.view);
    SgCanvas *s = &ui.canvas;
    Rect r = s->area;
    if (!w || !h) return;
    double sx = (double)w/s->image.width, sy = (double)h/s->image.height;
    s->scale = 1/sx;
    bool visible = !rect_empty(r) && (s->drag==IDLE || s->drag==TYPING) && !ui.saving;
    if (visible) {
        if (!ui.bar.buttons[0]) bind_leaf(ui.bar.controls);
        Rect area = {lround(r.left*sx),lround(r.top*sy),lround(r.right*sx),lround(r.bottom*sy)};
        sg_layout(&ui.panel,area,(Rect){0,0,w,h});
        ui.panel.undo = s->history.used>0;
        ui.panel.redo = s->history.used<s->history.total;
    }
    show_panel(&ui.bar,ui.panel.bar,visible);
    show_panel(&ui.shapes,ui.panel.popup,visible && ui.panel.menu==SHAPE_MENU);
    show_panel(&ui.colors,ui.panel.popup,visible && ui.panel.menu==COLOR_MENU);
    if (s->drag == TYPING)
        place(ui.prompt,MIN(w-300,(int)(s->anchor.x*sx)),MIN(h-35,(int)(s->anchor.y*sy)));
    else if (ui.saving)
        place(ui.prompt,(w-560)/2,(h-54)/2);
}

static void refresh(void) {
    layout();
    gtk_widget_queue_draw(ui.view);
}

static void draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data) {
    SgCanvas *s = &ui.canvas;
    Rect r = s->area;
    double scale = (double)s->image.width/width;
    cairo_save(cr);
    cairo_scale(cr,1/scale,(double)height/s->image.height);
    cairo_set_source_surface(cr,ui.frozen,0,0);
    cairo_pattern_set_extend(cairo_get_source(cr),CAIRO_EXTEND_PAD);
    cairo_paint(cr);
    cairo_set_fill_rule(cr,CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr,0,0,s->image.width,s->image.height);
    cairo_rectangle(cr,r.left,r.top,r.right-r.left,r.bottom-r.top);
    cairo_set_source_rgba(cr,0,0,0,97./255.);
    cairo_fill(cr);
    if (rect_empty(r)) { cairo_restore(cr); return; }
    sg_paint(s,cr);
    const UiPalette *p = &ui.panel.palette;
    sg_ink(cr,p->accent);
    cairo_set_line_width(cr,1);
    cairo_rectangle(cr,r.left+.5,r.top+.5,r.right-r.left-1,r.bottom-r.top-1);
    cairo_stroke(cr);
    if (s->drag==IDLE || s->drag==TYPING) {
        EditPoint grips[SELECTION_GRIPS];
        selection_grips(r,(Rect){0,0,s->image.width,s->image.height},grips);
        for (int i=0; i<SELECTION_GRIPS; ++i) {
            int x = grips[i].x, y = grips[i].y;
            sg_ink(cr,p->accent);
            cairo_rectangle(cr,x-4,y-4,9,9);
            cairo_fill(cr);
            cairo_set_source_rgb(cr,1,1,1);
            cairo_rectangle(cr,x-2,y-2,5,5);
            cairo_fill(cr);
        }
    }
    cairo_restore(cr);
    int x = MIN(width-108,(int)(r.left/scale));
    int y = (int)((double)r.top*height/s->image.height)-29;
    if (y<0) y=5;
    Rect hud = {x,y,x+108,y+24};
    if (x<0 || y+24>height ||
        (s->drag==IDLE && !rect_empty(intersect_rect(hud,ui.panel.bar.bounds)))) return;
    sg_round(cr,hud,6);
    sg_ink(cr,p->hint);
    cairo_fill(cr);
    char size[64];
    g_snprintf(size,sizeof size,"%d × %d",r.right-r.left,r.bottom-r.top);
    cairo_set_font_size(cr,13);
    cairo_text_extents_t ext;
    cairo_text_extents(cr,size,&ext);
    sg_ink(cr,p->hint_ink);
    cairo_move_to(cr,x+(108-ext.width)/2,y+17);
    cairo_show_text(cr,size);
}

static void prompt(bool save) {
    ui.saving = save;
    for (GtkWidget *w=gtk_widget_get_next_sibling(ui.entry); w; w=gtk_widget_get_next_sibling(w))
        gtk_widget_set_visible(w,save);
    gtk_widget_set_size_request(ui.prompt,save ? 560 : 300,save ? 48 : 35);
    gtk_entry_set_placeholder_text(GTK_ENTRY(ui.entry),save ? "绝对路径（.png）" : "输入文字，回车确认");
    g_autofree char *path = NULL;
    if (save) {
        const char *dir = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
        if (!dir || !g_file_test(dir,G_FILE_TEST_IS_DIR)) dir = g_get_home_dir();
        g_autoptr(GDateTime) time = g_date_time_new_now_local();
        g_autofree char *file = g_date_time_format(time,"拾光-%Y%m%d-%H%M%S.png");
        path = g_build_filename(dir,file,NULL);
    }
    gtk_editable_set_text(GTK_EDITABLE(ui.entry),save ? path : "");
    gtk_widget_set_visible(ui.prompt,TRUE);
    gtk_widget_grab_focus(ui.entry);
    hint(save ? "另存 PNG · 不覆盖已有文件" : "回车添加文字 · Esc 取消输入");
    refresh();
}

static void dismiss(void) {
    ui.saving = false;
    if (ui.canvas.drag == TYPING) sg_text(&ui.canvas,"");
    gtk_widget_set_visible(ui.prompt,FALSE);
    gtk_widget_grab_focus(ui.view);
    hint("");
    refresh();
}

static void accept(void) {
    const char *text = gtk_editable_get_text(GTK_EDITABLE(ui.entry));
    if (ui.saving) {
        g_autoptr(GBytes) png = sg_png(&ui.canvas);
        if (!png || !sg_save(text,png)) {
            hint("保存失败 · 请检查目录权限、.png 后缀或更换文件名");
            return;
        }
        gtk_window_close(ui.window);
    } else if (sg_text(&ui.canvas,text)) dismiss();
    else hint("文字添加失败，请重试");
}

void sg_action(int action) {
    SgCanvas *s = &ui.canvas;
    if (action == ACT_CANCEL) { gtk_window_close(ui.window); return; }
    if (s->drag==TYPING) accept();
    if (s->drag != IDLE || ui.saving || rect_empty(s->area)) return;
    hint("");
    sg_choose(&ui.panel,action);
    s->tool = ui.panel.tool;
    s->color = sg_colors[ui.panel.color];
    switch (action) {
    case ACT_UNDO: history_undo(&s->history); break;
    case ACT_REDO: history_redo(&s->history); break;
    case ACT_SAVE: prompt(true); return;
    case ACT_COPY: {
        g_autoptr(GBytes) png = sg_png(s);
        if (!png) { hint("截图编码失败，请调整选区后重试"); return; }
        GdkClipboard *clip = gtk_widget_get_clipboard(ui.view);
        GdkContentProvider *source = gdk_content_provider_new_for_bytes("image/png",png);
        if (!gdk_clipboard_set_content(clip,source)) {
            g_object_unref(source);
            hint("剪贴板不可用，可重试或另存 PNG");
            return;
        }
        ui.clipboard = source;
        gdk_display_flush(gtk_widget_get_display(ui.view));
        gtk_window_close(ui.window);
        return;
    }
    }
    gtk_widget_set_cursor_from_name(ui.view,s->tool == TEXT ? "text" : "crosshair");
    refresh();
}

static EditPoint point(double dx, double dy) {
    return sg_point(&ui.canvas,gtk_widget_get_width(ui.view),gtk_widget_get_height(ui.view),
                    ui.start_x+dx,ui.start_y+dy);
}
static void begin(GtkGestureDrag *gesture, double x, double y, gpointer data) {
    if (ui.canvas.drag==TYPING) accept();
    if (ui.saving || ui.canvas.drag==TYPING) return;
    gtk_widget_grab_focus(ui.view);
    hint("");
    ui.panel.menu = CLOSED;
    ui.start_x = x; ui.start_y = y;
    GdkModifierType mods = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
    sg_begin(&ui.canvas,point(0,0),(mods&GDK_ALT_MASK)!=0);
    if (ui.canvas.drag == TYPING) prompt(false);
    else refresh();
}
static void update(GtkGestureDrag *gesture, double dx, double dy, gpointer data) {
    sg_drag(&ui.canvas,point(dx,dy));
    gtk_widget_queue_draw(ui.view);
}
static void end(GtkGestureDrag *gesture, double dx, double dy, gpointer data) {
    if (ui.canvas.drag == TYPING || ui.saving) return;
    if (!sg_end(&ui.canvas,point(dx,dy))) hint("无法保存标注，请重试");
    refresh();
}
static gboolean key(GtkEventControllerKey *ctrl, guint value, guint code, GdkModifierType mods, gpointer data) {
    if (value == GDK_KEY_Escape) {
        if (ui.saving || ui.canvas.drag == TYPING) dismiss();
        else if (ui.canvas.drag==ADJUST) {
            ui.canvas.area=ui.canvas.before;
            ui.canvas.drag=IDLE;
            refresh();
        } else sg_action(ACT_CANCEL);
        return TRUE;
    }
    if (ui.saving || ui.canvas.drag == TYPING) return FALSE;
    guint k = gdk_keyval_to_lower(value);
    if (k == GDK_KEY_Return || k == GDK_KEY_KP_Enter) sg_action(ACT_COPY);
    else if (!(mods&GDK_CONTROL_MASK)) return FALSE;
    else if (k == GDK_KEY_s) sg_action(ACT_SAVE);
    else if (k == GDK_KEY_z) sg_action(mods&GDK_SHIFT_MASK ? ACT_REDO : ACT_UNDO);
    else if (k == GDK_KEY_y) sg_action(ACT_REDO);
    else return FALSE;
    return TRUE;
}

static void resize(GtkDrawingArea *area, int w, int h, gpointer data) { layout(); }

// Follow the resolved foreground, including themes that do not set GTK's
// prefer-dark flag. Pair text and surface explicitly on the prompt.
static void sg_panel_style(GtkWidget *window) {
    GdkRGBA fg;
    gtk_widget_get_color(window,&fg);
    ui.panel.palette = ui_normal_palette(fg.red+fg.green+fg.blue > 1.5);
    const UiPalette *p = &ui.panel.palette;
    g_autofree char *rules = g_strdup_printf(
        ".sg-controls {border-radius:10px; box-shadow:0 3px 12px #0004;}"
        ".sg-controls button {min-width:0;min-height:0;padding:0;margin:0;border:none;"
        " outline:none;background:transparent;box-shadow:none;}"
        ".sg-controls button label {font-size:1px;opacity:0;}"
        ".sg-panel {background:#%06x; color:#%06x; border-radius:8px; box-shadow:0 3px 12px #0005;}"
        ".sg-panel button,.sg-panel entry {background:#%06x; color:#%06x; border:1px solid #%06x;"
        " border-radius:6px;box-shadow:none;text-shadow:none;}"
        ".sg-panel button label {color:inherit; text-shadow:none;}"
        ".sg-panel button:hover {background:#%06x;}"
        ".sg-panel button:active {background:#%06x;}"
        ".sg-panel button:focus-visible,.sg-panel entry:focus-within {outline:2px solid #%06x;outline-offset:-3px;}"
        ".sg-panel entry text {color:#%06x;caret-color:#%06x;background:transparent;}"
        ".sg-panel entry placeholder {color:#%06x;opacity:1;}"
        ".sg-panel entry selection {background:#%06x;color:#%06x;}"
        ".sg-hint {background:#%06x;color:#%06x;padding:6px 12px;border-radius:6px;}",
        sg_swap_rb(p->surface),sg_swap_rb(p->ink),sg_swap_rb(p->surface),sg_swap_rb(p->ink),
        sg_swap_rb(p->edge),sg_swap_rb(p->hover),sg_swap_rb(p->pressed),sg_swap_rb(p->focus),
        sg_swap_rb(p->ink),sg_swap_rb(p->ink),sg_swap_rb(p->muted),sg_swap_rb(p->accent),
        sg_swap_rb(p->accent_ink),sg_swap_rb(p->hint),sg_swap_rb(p->hint_ink));
    g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,rules);
    gtk_style_context_add_provider_for_display(gtk_widget_get_display(window),GTK_STYLE_PROVIDER(css),
                                                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION+1);
}

// Wrap the actual Leaf scrolled root without changing its children, event
// bindings or runtime. Do this before map, so only the frozen scene is shown.
static void mount(GtkWindow *window, GParamSpec *pspec, gpointer data) {
    GtkWidget *bar = gtk_window_get_child(window);
    if (!GTK_IS_SCROLLED_WINDOW(bar) || ui.window) return;
    ui.window = window;
    g_object_ref(bar);
    gtk_window_set_child(window,NULL);
    sg_panel_style(GTK_WIDGET(window));

    GtkWidget *overlay = gtk_overlay_new();
    gtk_window_set_child(window,overlay);
    ui.view = gtk_drawing_area_new();
    gtk_widget_set_focusable(ui.view,TRUE);
    gtk_widget_set_cursor_from_name(ui.view,"crosshair");
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(ui.view),draw,NULL,NULL);
    gtk_overlay_set_child(GTK_OVERLAY(overlay),ui.view);
    GtkGesture *gesture = gtk_gesture_drag_new();
    g_signal_connect(gesture,"drag-begin",G_CALLBACK(begin),NULL);
    g_signal_connect(gesture,"drag-update",G_CALLBACK(update),NULL);
    g_signal_connect(gesture,"drag-end",G_CALLBACK(end),NULL);
    gtk_widget_add_controller(ui.view,GTK_EVENT_CONTROLLER(gesture));
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys,GTK_PHASE_CAPTURE);
    g_signal_connect(keys,"key-pressed",G_CALLBACK(key),NULL);
    gtk_widget_add_controller(GTK_WIDGET(window),keys);

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(bar),GTK_POLICY_EXTERNAL,GTK_POLICY_EXTERNAL);
    panel_view(overlay,&ui.bar,bar,ACT_SHAPES,BAR_BUTTONS);
    g_object_unref(bar);
    panel_view(overlay,&ui.shapes,gtk_fixed_new(),ACT_RECTANGLE,SHAPES);
    panel_view(overlay,&ui.colors,gtk_fixed_new(),ACT_RED,COLORS);
    ui.prompt = gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
    ui.entry = gtk_entry_new();
    gtk_widget_set_hexpand(ui.entry,TRUE);
    gtk_entry_set_max_length(GTK_ENTRY(ui.entry),4096);
    g_signal_connect(ui.entry,"activate",G_CALLBACK(accept),NULL);
    gtk_box_append(GTK_BOX(ui.prompt),ui.entry);
    GtkWidget *ok = gtk_button_new_with_label("确认"), *back = gtk_button_new_with_label("返回");
    g_signal_connect(ok,"clicked",G_CALLBACK(accept),NULL);
    g_signal_connect(back,"clicked",G_CALLBACK(dismiss),NULL);
    gtk_box_append(GTK_BOX(ui.prompt),ok);
    gtk_box_append(GTK_BOX(ui.prompt),back);
    gtk_widget_set_halign(ui.prompt,GTK_ALIGN_START);
    gtk_widget_set_valign(ui.prompt,GTK_ALIGN_START);
    gtk_widget_add_css_class(ui.prompt,"sg-panel");
    gtk_widget_set_visible(ui.prompt,FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay),ui.prompt);
    ui.hint = gtk_label_new("拖动框选 · 边缘调大小 · Alt 拖动移动 · Esc 取消");
    gtk_widget_add_css_class(ui.hint,"sg-hint");
    gtk_widget_set_can_target(ui.hint,FALSE);
    gtk_widget_set_halign(ui.hint,GTK_ALIGN_CENTER);
    gtk_widget_set_valign(ui.hint,GTK_ALIGN_START);
    gtk_widget_set_margin_top(ui.hint,18);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay),ui.hint);
    g_signal_connect(ui.view,"resize",G_CALLBACK(resize),NULL);
    gtk_window_set_focus(window,ui.view);
}

// Leaf intercepts close-request and destroys the window after its event loop.
// Unmap synchronously so layer-shell's invalidate-after hook cannot move the
// frozen frame to another output while Leaf is still unwinding.
static gboolean hide_overlay(GtkWindow *window, gpointer data) {
    gtk_widget_set_visible(GTK_WIDGET(window),FALSE);
    return FALSE;
}

static void toplevel(GListModel *model, guint position, guint removed, guint added, gpointer data) {
    if (!added || ui.window) return;
    g_autoptr(GtkWindow) window = g_list_model_get_item(model,position);
    // Set the surface role before Leaf can realize or present a tiled window.
    gtk_layer_init_for_window(window);
    if (!gtk_layer_is_layer_window(window) || !gdk_monitor_is_valid(ui.monitor)) {
        g_printerr("拾光：无法初始化 Wayland 截图覆盖层。\n");
        exit(EXIT_FAILURE);
    }
    gtk_layer_set_namespace(window,"shiguang-screenshot");
    gtk_layer_set_respect_close(window,TRUE);
    g_signal_connect(window,"close-request",G_CALLBACK(hide_overlay),NULL);
    g_signal_connect_object(ui.monitor,"invalidate",G_CALLBACK(gtk_window_close),window,G_CONNECT_SWAPPED);
    gtk_layer_set_monitor(window,ui.monitor);
    gtk_layer_set_layer(window,GTK_LAYER_SHELL_LAYER_OVERLAY);
    for (int edge=0; edge<GTK_LAYER_SHELL_EDGE_ENTRY_NUMBER; ++edge)
        gtk_layer_set_anchor(window,edge,TRUE);
    // -1 ignores existing panel reservations without reserving any space.
    gtk_layer_set_exclusive_zone(window,-1);
    gtk_layer_set_keyboard_mode(window,GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    g_signal_connect(window,"notify::child",G_CALLBACK(mount),NULL);
}

int sg_start(const char *output, char **labels, int *cols) {
    if (!g_getenv("WAYLAND_DISPLAY") || !gtk_init_check()) return 0;
    GdkDisplay *display = gdk_display_get_default();
    if (!GDK_IS_WAYLAND_DISPLAY(display) || !gtk_layer_is_supported()) return -1;
    GListModel *monitors = gdk_display_get_monitors(display);
    for (guint i=0; i<g_list_model_get_n_items(monitors); ++i) {
        g_autoptr(GdkMonitor) m = g_list_model_get_item(monitors,i);
        const char *name = gdk_monitor_get_connector(m);
        if (!name || (*output && strcmp(output,name))) continue;
        if (!sg_freeze(name,&ui.canvas.image)) return 0;
        ui.monitor = g_object_ref(m);
        break;
    }
    if (!ui.monitor) return 0;
    Image *image = &ui.canvas.image;
    ui.frozen = cairo_image_surface_create_for_data(image->bgra,CAIRO_FORMAT_RGB24,
                                                   image->width,image->height,image->width*4);
    ui.canvas.color = sg_colors[0];
    ui.labels = labels;
    GdkRectangle geometry;
    gdk_monitor_get_geometry(ui.monitor,&geometry);
    sg_layout(&ui.panel,(Rect){0},(Rect){0,0,geometry.width,geometry.height});
    *cols=ui.panel.bar.cols;
    ui.hook = g_signal_connect(gtk_window_get_toplevels(),"items-changed",G_CALLBACK(toplevel),NULL);
    return ui.panel.bar.cell;
}

void sg_finish(void) {
    g_signal_handler_disconnect(gtk_window_get_toplevels(),ui.hook);
    cairo_surface_destroy(ui.frozen);
    sg_clear(&ui.canvas);
    g_clear_object(&ui.monitor);
    if (ui.clipboard) {
        // On Wayland the client serves its own selection. Release the frozen
        // desktop first, then keep just the exported PNG until ownership ends.
        GdkClipboard *clip = gdk_display_get_clipboard(gdk_display_get_default());
        while (gdk_clipboard_get_content(clip) == ui.clipboard)
            g_main_context_iteration(NULL,TRUE);
        g_clear_object(&ui.clipboard);
    }
}
