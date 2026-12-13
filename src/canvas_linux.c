#define _GNU_SOURCE
#include "screenshot_linux.h"
#include <fcntl.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <unistd.h>
#include <wayland-client.h>

bool sg_pixels(Image *out, const void *data, uint32_t w, uint32_t h,
               uint32_t stride, uint32_t format, bool inverted) {
    size_t bytes = image_bytes(w,h);
    if (!data || !bytes || stride < w*4 || stride%4 || stride > INT32_MAX/h) return false;
    bool swap = false, ten = false;
    switch (format) {
    case WL_SHM_FORMAT_XBGR2101010: case WL_SHM_FORMAT_ABGR2101010: ten = swap = true; break;
    case WL_SHM_FORMAT_XRGB2101010: case WL_SHM_FORMAT_ARGB2101010: ten = true; break;
    case WL_SHM_FORMAT_XBGR8888: case WL_SHM_FORMAT_ABGR8888: swap = true; break;
    case WL_SHM_FORMAT_ARGB8888: case WL_SHM_FORMAT_XRGB8888: break;
    default: return false;
    }
    uint8_t *pixels = malloc(bytes);
    if (!pixels) return false;
    for (uint32_t y=0; y<h; ++y) {
        const uint8_t *row = (const uint8_t *)data + (inverted ? h-y-1 : y)*stride;
        uint8_t *dest = pixels + y*w*4;
        for (uint32_t x=0; x<w; ++x) {
            uint32_t p;
            memcpy(&p,row+x*4,4);
            if (ten) p = ((p>>2)&255) | ((p>>4)&0xff00) | ((p>>6)&0xff0000);
            dest[0] = swap ? p>>16 : p;
            dest[1] = p>>8;
            dest[2] = swap ? p : p>>16;
            dest[3] = 255;
            dest += 4;
        }
    }
    *out = (Image){w,h,pixels};
    return true;
}

static Rect bounds(const SgCanvas *s) { return (Rect){0,0,s->image.width,s->image.height}; }

EditPoint sg_point(const SgCanvas *s, int width, int height, double x, double y) {
    int w = s->image.width, h = s->image.height;
    return (EditPoint){x >= width-1 ? w : (int)llround(MAX(0,x)*w/MAX(1,width)),
                       y >= height-1 ? h : (int)llround(MAX(0,y)*h/MAX(1,height))};
}

void sg_begin(SgCanvas *s, EditPoint p, bool move) {
    if (s->drag != IDLE) return;
    s->anchor = p;
    s->before = s->area;
    if (rect_empty(s->area)) {
        s->drag = SELECT;
        return;
    }
    s->adjustment = selection_hit(s->area,bounds(s),p,move);
    if (s->adjustment) {
        s->drag = ADJUST;
    } else if (p.x >= s->area.left && p.y >= s->area.top &&
               p.x < s->area.right && p.y < s->area.bottom) {
        s->drag = s->tool == TEXT ? TYPING : DRAW;
        s->draft = (Mark){.tool=s->tool,.color=s->color,.width=MAX(3,(int)round(3*s->scale)),
                          .x=p.x,.y=p.y,.end_x=p.x,.end_y=p.y};
        sg_drag(s,p);
    }
}

void sg_drag(SgCanvas *s, EditPoint p) {
    if (s->drag == SELECT)
        s->area = drag_rect(s->anchor.x,s->anchor.y,p.x,p.y);
    else if (s->drag == ADJUST)
        s->area = selection_adjust(s->before,bounds(s),s->adjustment,p.x-s->anchor.x,p.y-s->anchor.y);
    else if (s->drag == DRAW) {
        s->draft.end_x = CLAMP(p.x,s->area.left,s->area.right-1);
        s->draft.end_y = CLAMP(p.y,s->area.top,s->area.bottom-1);
        if (s->tool == PEN && !mark_point(&s->draft,s->draft.end_x,s->draft.end_y)) {
            mark_clear(&s->draft);
            s->drag = IDLE;
        }
    }
}

bool sg_end(SgCanvas *s, EditPoint p) {
    if (s->drag == TYPING) return false;
    sg_drag(s,p);
    bool ok = true;
    if (s->drag == DRAW) {
        Mark *m = &s->draft;
        if (m->tool == PEN || m->x != m->end_x || m->y != m->end_y)
            ok = history_add(&s->history,m);
        mark_clear(m);
    }
    s->drag = IDLE;
    return ok;
}

bool sg_text(SgCanvas *s, const char *utf8) {
    if (s->drag != TYPING) return false;
    // Linux wchar_t and GLib gunichar both store Unicode scalar values.
    if (*utf8) {
        free(s->draft.text);
        s->draft.text = (wchar_t *)g_utf8_to_ucs4(utf8,-1,NULL,NULL,NULL);
        if (!s->draft.text || !history_add(&s->history,&s->draft)) return false;
    }
    mark_clear(&s->draft);
    s->drag = IDLE;
    return true;
}

void sg_clear(SgCanvas *s) {
    history_clear(&s->history);
    mark_clear(&s->draft);
    free(s->image.bgra);
    *s = (SgCanvas){0};
}

static void draw_mark(cairo_t *cr, const Mark *m) {
    double x = m->x, y = m->y, a = m->end_x, b = m->end_y;
    double cx = (x+a)/2, cy = (y+b)/2, rx = fabs(x-a)/2, ry = fabs(y-b)/2;
    cairo_set_source_rgb(cr, (m->color>>16)/255., ((m->color>>8)&255)/255., (m->color&255)/255.);
    cairo_set_line_width(cr,m->width);
    cairo_set_line_cap(cr,CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr,CAIRO_LINE_JOIN_ROUND);
    switch (m->tool) {
    case RECTANGLE: cairo_rectangle(cr,x,y,a-x,b-y); break;
    case CIRCLE:
    case ELLIPSE:
        if (m->tool == CIRCLE) rx = ry = MIN(rx,ry);
        if (rx <= 0 || ry <= 0) return;
        cairo_save(cr);
        cairo_translate(cr,cx,cy);
        cairo_scale(cr,rx,ry);
        cairo_arc(cr,0,0,1,0,2*G_PI);
        cairo_restore(cr);
        break;
    case TRIANGLE:
        cairo_move_to(cr,cx,cy-ry); cairo_line_to(cr,cx+rx,cy+ry);
        cairo_line_to(cr,cx-rx,cy+ry); cairo_close_path(cr); break;
    case DIAMOND:
        cairo_move_to(cr,cx,y); cairo_line_to(cr,a,cy);
        cairo_line_to(cr,cx,b); cairo_line_to(cr,x,cy); cairo_close_path(cr); break;
    case ARROW: {
        double angle = atan2(b-y,a-x), len = MIN(hypot(a-x,b-y)*.6,m->width*5.);
        cairo_move_to(cr,x,y); cairo_line_to(cr,a,b);
        for (int sign=-1; sign<=1; sign+=2) {
            double r = angle+sign*.48;
            cairo_move_to(cr,a,b); cairo_line_to(cr,a-len*cos(r),b-len*sin(r));
        }
        break;
    }
    case PEN:
        cairo_move_to(cr,x,y);
        for (size_t i=0; i<m->count; ++i) cairo_line_to(cr,m->points[i].x,m->points[i].y);
        break;
    case TEXT: {
        g_autofree char *text = g_ucs4_to_utf8((gunichar *)m->text,-1,NULL,NULL,NULL);
        g_autoptr(PangoLayout) layout = pango_cairo_create_layout(cr);
        PangoFontDescription *font = pango_font_description_from_string("Sans Bold");
        pango_font_description_set_absolute_size(font,7*m->width*PANGO_SCALE);
        pango_layout_set_font_description(layout,font);
        pango_font_description_free(font);
        pango_layout_set_text(layout,text,-1);
        cairo_move_to(cr,x,y);
        pango_cairo_show_layout(cr,layout);
        cairo_new_path(cr);
        return;
    }
    }
    cairo_stroke(cr);
}

void sg_paint(const SgCanvas *s, cairo_t *cr) {
    cairo_save(cr);
    Rect r = s->area;
    cairo_rectangle(cr,r.left,r.top,r.right-r.left,r.bottom-r.top);
    cairo_clip(cr);
    for (size_t i=0; i<s->history.used; ++i) draw_mark(cr,&s->history.marks[i]);
    if (s->drag == DRAW) draw_mark(cr,&s->draft);
    cairo_restore(cr);
}

static cairo_status_t append_png(void *buffer, const unsigned char *data, unsigned int length) {
    g_byte_array_append(buffer,data,length);
    return CAIRO_STATUS_SUCCESS;
}

GBytes *sg_png(const SgCanvas *s) {
    Frame frame = {bounds(s),s->image.bgra};
    Image image;
    if (s->drag != IDLE || crop_frozen(s->area,&frame,1,&image) != CROP_OK) return NULL;
    cairo_surface_t *surface = cairo_image_surface_create_for_data(image.bgra,CAIRO_FORMAT_RGB24,
                                                                  image.width,image.height,image.width*4);
    cairo_t *cr = cairo_create(surface);
    cairo_translate(cr,-s->area.left,-s->area.top);
    sg_paint(s,cr);
    GByteArray *data = g_byte_array_new();
    bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS &&
              cairo_surface_write_to_png_stream(surface,append_png,data) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    free(image.bgra);
    if (ok) return g_byte_array_free_to_bytes(data);
    g_byte_array_unref(data);
    return NULL;
}

bool sg_save(const char *path, GBytes *png) {
    if (!g_path_is_absolute(path) || !g_str_has_suffix(path,".png")) return false;
    g_autofree char *temp = g_strconcat(path,".XXXXXX",NULL);
    int fd = g_mkstemp_full(temp,O_WRONLY|O_CLOEXEC,0600);
    if (fd < 0) return false;
    size_t left;
    const uint8_t *p = g_bytes_get_data(png,&left);
    while (left) {
        ssize_t n = write(fd,p,left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        p += n;
        left -= n;
    }
    bool ok = !left && !fsync(fd);
    if (close(fd) || !ok || renameat2(AT_FDCWD,temp,AT_FDCWD,path,RENAME_NOREPLACE)) {
        unlink(temp);
        return false;
    }
    return true;
}
