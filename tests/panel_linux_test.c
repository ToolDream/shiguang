#include "panel_linux.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <glib.h>

static double channel(unsigned component) {
    double v = (component&255)/255.;
    return v<=.04045 ? v/12.92 : pow((v+.055)/1.055,2.4);
}
static double luma(unsigned color) {
    return .2126*channel(color)+.7152*channel(color>>8)+.0722*channel(color>>16);
}
static void contrast(unsigned text, unsigned bg) {
    double a=luma(text), b=luma(bg);
    assert((MAX(a,b)+.05)/(MIN(a,b)+.05)>=4.5);
}

// Exercise the actual Cairo paths and compare glyph ink against the shared
// color tokens. A blank button or swapped red/blue channel must not pass.
static void check_icon(cairo_surface_t *surface, int index, unsigned color) {
    cairo_surface_flush(surface);
    unsigned *pixels=(unsigned *)cairo_image_surface_get_data(surface);
    int best=765;
    unsigned target=sg_swap_rb(color);
    for(int y=11; y<29; ++y) for(int x=11; x<29; ++x) {
        unsigned actual=pixels[400*y+40*index+x];
        int error=0;
        for(int shift=0; shift<=16; shift+=8)
            error+=abs((int)((actual>>shift)&255)-(int)((target>>shift)&255));
        best=MIN(best,error);
    }
    assert(best<55);
}

static unsigned pixel(cairo_surface_t *s,int x,int y) {
    cairo_surface_flush(s);
    unsigned *row=(unsigned *)(cairo_image_surface_get_data(s)+y*cairo_image_surface_get_stride(s));
    return sg_swap_rb(row[x]&0xffffff);
}

static void selector_test(SgPanel *p,cairo_t *cr,cairo_surface_t *s,int id) {
    unsigned flags[BAR_BUTTONS]={0};
    int x=id*40;
    p->tool=PEN;
    sg_draw_panel(cr,p,ACT_SHAPES,flags);
    assert(pixel(s,x+20,4)==p->palette.surface);
    sg_choose(p,id);
    sg_draw_panel(cr,p,ACT_SHAPES,flags);
    assert(pixel(s,x+12,12)==p->palette.active && "open selectors have the same light fill");
    if (id==ACT_COLOR) assert(pixel(s,x+20,20)==sg_swap_rb(sg_colors[p->color]));
    for(int i=4;i<10;++i) assert(pixel(s,x+i,20)!=p->palette.focus);
    GlyphLayout g=editor_glyph_layout((Rect){1,1,39,39},96,1);
    unsigned expanded[36];
    int ink=0,n=0;
    for(int j=g.badge.top;j<g.badge.bottom;++j)
        for(int i=g.badge.left;i<g.badge.right;++i) {
            assert(n<36);
            expanded[n++]=pixel(s,x+i,j);
            ink+=pixel(s,x+i,j)!=p->palette.active;
        }
    assert(ink>2);
    flags[id]=FOCUSED;
    sg_draw_panel(cr,p,ACT_SHAPES,flags);
    for(int i=12;i<28;++i) {
        assert(pixel(s,x+i,2)!=p->palette.surface && pixel(s,x+i,37)!=p->palette.surface);
        assert(pixel(s,x+2,i)!=p->palette.surface && pixel(s,x+37,i)!=p->palette.surface);
    }
    n=0;
    for(int j=g.badge.top;j<g.badge.bottom;++j)
        for(int i=g.badge.left;i<g.badge.right;++i)
            assert(expanded[n++]==pixel(s,x+i,j));
    flags[id]=0;
    sg_choose(p,id);
    sg_draw_panel(cr,p,ACT_SHAPES,flags);
    assert(p->menu==CLOSED && pixel(s,x+2,20)==p->palette.surface);
    assert(pixel(s,x+12,12)==p->palette.surface);
}

static void painting(bool dark) {
    SgPanel p={.palette=ui_normal_palette(dark)};
    sg_layout(&p,(Rect){20,20,800,430},(Rect){0,0,1280,800});
    UiPalette c=p.palette;
    contrast(c.ink,c.surface); contrast(c.ink,c.hover); contrast(c.active_ink,c.active);
    contrast(c.active_ink,c.pressed); contrast(c.hint_ink,c.hint);
    unsigned states[BAR_BUTTONS] = {0};
    cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_RGB24,400,200);
    cairo_t *cr=cairo_create(surface);
    sg_draw_panel(cr,&p,ACT_SHAPES,states);
    check_icon(surface,ACT_CANCEL,c.danger);
    check_icon(surface,ACT_COPY,c.confirm);
    check_icon(surface,ACT_UNDO,c.muted);
    check_icon(surface,ACT_ARROW,c.ink);
    check_icon(surface,ACT_COLOR,sg_swap_rb(sg_colors[0]));
    selector_test(&p,cr,surface,ACT_SHAPES);
    selector_test(&p,cr,surface,ACT_COLOR);
    p.undo=true;
    assert(sg_enabled(&p,ACT_UNDO) && !sg_enabled(&p,ACT_REDO));
    states[ACT_PEN]=HOT;
    states[ACT_SAVE]=PRESSED;
    states[ACT_ARROW]=FOCUSED;
    sg_draw_panel(cr,&p,ACT_SHAPES,states);
    check_icon(surface,ACT_UNDO,c.ink);
    for(int i=0;i<2;++i) {
        sg_choose(&p,i ? ACT_COLOR : ACT_SHAPES);
        sg_layout(&p,(Rect){20,20,800,430},(Rect){0,0,1280,800});
        sg_draw_panel(cr,&p,i ? ACT_RED : ACT_RECTANGLE,states);
    }
    assert(cairo_status(cr)==CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
}

int main(void) {
    SgPanel p = {0};
    Rect screen = {0,0,1280,800};
    sg_layout(&p,(Rect){120,80,980,510},screen);
    assert(p.bar.cell==40 && p.bar.cols==10 && p.bar.bounds.left==580 && p.bar.bounds.top==518);
    assert(sg_selected(&p,ACT_SHAPES) && sg_selected(&p,ACT_RECTANGLE));
    assert(!sg_enabled(&p,ACT_UNDO) && !sg_enabled(&p,ACT_REDO));
    sg_choose(&p,ACT_SHAPES);
    sg_layout(&p,(Rect){120,80,980,510},screen);
    assert(p.menu==SHAPE_MENU && p.popup.cols==1 && p.popup.cell==34);
    assert(p.popup.bounds.left==580 && p.popup.bounds.top==566);
    sg_choose(&p,ACT_SHAPES);
    assert(p.menu==CLOSED);
    sg_choose(&p,ACT_COLOR);
    sg_layout(&p,(Rect){120,80,980,510},screen);
    assert(p.menu==COLOR_MENU && p.popup.cols==6);
    sg_choose(&p,ACT_SHAPES);
    sg_choose(&p,ACT_RECTANGLE+TRIANGLE);
    assert(p.menu==CLOSED && p.shape==TRIANGLE && p.tool==TRIANGLE);
    sg_choose(&p,ACT_ARROW);
    assert(p.shape==TRIANGLE && p.tool==ARROW && !sg_selected(&p,ACT_SHAPES));
    const unsigned colors[] = {0xe94a44,0x1c71d0,0x209c69,0xffbf26,0x243141,0xffffff};
    for (int i=0;i<COLORS;++i) {
        sg_choose(&p,ACT_COLOR);
        sg_choose(&p,ACT_RED+i);
        assert(p.menu==CLOSED && p.tool==ARROW && sg_selected(&p,ACT_RED+i));
        assert(sg_colors[p.color]==colors[i]);
    }
    for (int i=0; i<2; ++i) {
        sg_choose(&p,i ? ACT_COLOR : ACT_SHAPES);
        sg_layout(&p,(Rect){0,1,500,799},screen);
        assert(p.bar.bounds.bottom<=800 && p.popup.bounds.left>=0 && p.popup.bounds.top>=0);
        assert(p.popup.bounds.bottom <= p.bar.bounds.top && p.popup.bounds.right<=1280);
        assert(rect_empty(intersect_rect(p.bar.bounds,p.popup.bounds)));
    }
    sg_layout(&p,(Rect){0,1,245,440},(Rect){0,0,320,480});
    assert(p.bar.cols==8 && p.bar.cell==36);
    Rect last=sg_button(p.bar,ACT_SHAPES,ACT_COPY);
    assert(last.left==36 && last.bottom==72);
    painting(false); painting(true);
    puts("Windows dock, menus, shape retention, glyphs and light/dark contrast OK");
}
