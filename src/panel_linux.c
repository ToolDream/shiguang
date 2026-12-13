#include "panel_linux.h"
#include <pango/pangocairo.h>

const unsigned sg_colors[COLORS] = {0xe94a44,0x1c71d0,0x209c69,0xffbf26,0x243141,0xffffff};
const char *const sg_shapes[SHAPES] = {"矩形","圆形","椭圆","三角形","菱形"};
const char *const sg_swatches[COLORS] = {"红色","蓝色","绿色","黄色","深色","白色"};

void sg_layout(SgPanel *p, Rect area, Rect screen) {
    // GTK coordinates are logical DIPs, not frozen buffer pixels.
    p->bar = editor_dock(area,screen,96,8,BAR_BUTTONS);
    p->popup = p->menu == SHAPE_MENU ? editor_menu(p->bar,screen,96,8,SHAPES)
                                     : editor_popup(p->bar,screen,8,COLORS);
}

bool sg_selected(const SgPanel *p, int action) {
    return (action==ACT_SHAPES && p->tool<=DIAMOND) ||
           (action==ACT_ARROW && p->tool==ARROW) ||
           (action==ACT_PEN && p->tool==PEN) ||
           (action==ACT_TEXT && p->tool==TEXT) ||
           action==ACT_RECTANGLE+(int)p->shape || action==ACT_RED+p->color;
}

bool sg_enabled(const SgPanel *p, int action) {
    return action==ACT_UNDO ? p->undo : action==ACT_REDO ? p->redo : true;
}

void sg_choose(SgPanel *p, int action) {
    SgMenu menu = action==ACT_SHAPES ? SHAPE_MENU : action==ACT_COLOR ? COLOR_MENU : CLOSED;
    p->menu = p->menu==menu ? CLOSED : menu;
    if (action>=ACT_RECTANGLE && action<ACT_RECTANGLE+SHAPES)
        p->tool = p->shape = action-ACT_RECTANGLE;
    else if (action>=ACT_RED && action<ACT_RED+COLORS) p->color = action-ACT_RED;
    else if (action==ACT_ARROW) p->tool = ARROW;
    else if (action==ACT_PEN) p->tool = PEN;
    else if (action==ACT_TEXT) p->tool = TEXT;
}

Rect sg_button(Dock dock, int first, int index) {
    int cell = dock.cell, inset = dock.inset;
    if (first==ACT_RECTANGLE)
        return (Rect){inset,inset+index*cell,dock.bounds.right-dock.bounds.left-inset,inset+(index+1)*cell};
    int x = index%dock.cols*cell, y = index/dock.cols*cell;
    return (Rect){x,y,x+cell,y+cell};
}

// Consume the same generated PolyDraw paths as toolbar_glyph.h, not icon fonts.
enum { PT_CLOSEFIGURE=1, PT_LINETO=2, PT_BEZIERTO=4, PT_MOVETO=6 };
typedef struct { short x,y; unsigned char op; } GlyphPoint;
#include "toolbar_glyph_data.h"

typedef struct { const GlyphPoint *path; size_t count; } Path;
#define PATH(id) {glyph_##id,G_N_ELEMENTS(glyph_##id)}
static const Path shapes[] = {PATH(rect),PATH(circle),PATH(circle),PATH(triangle),PATH(diamond)};
static const Path actions[] = {
    [ACT_ARROW]=PATH(arrow), [ACT_PEN]=PATH(pen), [ACT_TEXT]=PATH(text),
    [ACT_UNDO]=PATH(undo), [ACT_REDO]=PATH(redo), [ACT_SAVE]=PATH(save),
    [ACT_CANCEL]=PATH(cancel), [ACT_COPY]=PATH(check)
};
static const Path arrow_head=PATH(arrow_fill), down=PATH(caret_fill), up=PATH(caret_up_fill);
#undef PATH

void sg_ink(cairo_t *cr, unsigned color) {
    // Shared UI tokens are COLORREF, unlike RGB annotation colors.
    cairo_set_source_rgb(cr,(color&255)/255.,((color>>8)&255)/255.,(color>>16)/255.);
}

void sg_round(cairo_t *cr, Rect r, double radius) {
    double k = G_PI/2;
    radius = MIN(radius,MIN(r.right-r.left,r.bottom-r.top)/2.);
    cairo_new_sub_path(cr);
    cairo_arc(cr,r.right-radius,r.top+radius,radius,-k,0);
    cairo_arc(cr,r.right-radius,r.bottom-radius,radius,0,k);
    cairo_arc(cr,r.left+radius,r.bottom-radius,radius,k,2*k);
    cairo_arc(cr,r.left+radius,r.top+radius,radius,2*k,3*k);
    cairo_close_path(cr);
}

static void glyph(cairo_t *cr, Rect tile, Path path, double stroke, double sx, double sy, unsigned color) {
    if (rect_empty(tile)) return;
    cairo_save(cr);
    double unit = (tile.right-tile.left)/24.;
    cairo_translate(cr,tile.left+12*unit,tile.top+12*unit);
    cairo_scale(cr,unit* sx/GLYPH_GRID,unit*sy/GLYPH_GRID);
    cairo_translate(cr,-12*GLYPH_GRID,-12*GLYPH_GRID);
    const GlyphPoint *v = path.path;
    for (size_t i=0; i<path.count; ++i) {
        switch (v[i].op & ~PT_CLOSEFIGURE) {
        case PT_MOVETO: cairo_move_to(cr,v[i].x,v[i].y); break;
        case PT_LINETO: cairo_line_to(cr,v[i].x,v[i].y); break;
        case PT_BEZIERTO:
            cairo_curve_to(cr,v[i].x,v[i].y,v[i+1].x,v[i+1].y,v[i+2].x,v[i+2].y);
            i+=2; break;
        }
        if (v[i].op & PT_CLOSEFIGURE) cairo_close_path(cr);
    }
    cairo_restore(cr);
    sg_ink(cr,color);
    if (stroke) {
        cairo_set_line_width(cr,stroke*unit);
        cairo_stroke(cr);
    } else cairo_fill(cr);
}

static Rect inset(Rect r, int pad) {
    return (Rect){r.left+pad,r.top+pad,r.right-pad,r.bottom-pad};
}

static void button(cairo_t *cr, const SgPanel *p, int id, Rect bounds, unsigned state) {
    const UiPalette *c = &p->palette;
    bool enabled = sg_enabled(p,id), selected = sg_selected(p,id);
    bool selector = id==ACT_SHAPES || id==ACT_COLOR;
    bool expanded = (id==ACT_SHAPES && p->menu==SHAPE_MENU) || (id==ACT_COLOR && p->menu==COLOR_MENU);
    bool active = enabled && (selected || expanded || (state&PRESSED));
    unsigned ink = !enabled ? c->muted : active ? c->active_ink : c->ink;
    if (id==ACT_CANCEL) ink = c->danger;
    if (id==ACT_COPY) ink = c->confirm;
    bool menu = id>=ACT_RECTANGLE && id<ACT_RED;
    Rect hit = menu ? bounds : inset(bounds,1);
    Rect face = inset(hit,editor_state_inset(hit.bottom-hit.top,96,selector));
    if (active || (enabled && (state&HOT))) {
        sg_ink(cr,state&PRESSED ? c->pressed : active ? c->active : c->hover);
        sg_round(cr,face,6);
        cairo_fill(cr);
    }
    if (enabled && (state&FOCUSED)) {
        sg_ink(cr,c->focus);
        sg_round(cr,selector ? inset(hit,1) : inset(face,1),5);
        cairo_set_line_width(cr,1);
        cairo_stroke(cr);
    }
    if (menu) {
        MenuItemLayout row = editor_menu_item(hit,96);
        int shape = id-ACT_RECTANGLE;
        glyph(cr,row.icon,shapes[shape],1.9,1,shape==ELLIPSE ? .68 : 1,ink);
        if (selected) glyph(cr,row.check,actions[ACT_COPY],2.4,1,1,ink);
        g_autoptr(PangoLayout) label = pango_cairo_create_layout(cr);
        PangoFontDescription *font = pango_font_description_from_string("Sans 15px");
        pango_layout_set_font_description(label,font);
        pango_font_description_free(font);
        pango_layout_set_text(label,sg_shapes[shape],-1);
        pango_layout_set_width(label,(row.text.right-row.text.left)*PANGO_SCALE);
        pango_layout_set_ellipsize(label,PANGO_ELLIPSIZE_END);
        int h;
        pango_layout_get_pixel_size(label,NULL,&h);
        sg_ink(cr,ink);
        cairo_move_to(cr,row.text.left,(hit.top+hit.bottom-h)/2);
        pango_cairo_show_layout(cr,label);
        cairo_new_path(cr);
        return;
    }
    GlyphLayout g = editor_glyph_layout(hit,96,selector);
    if (id==ACT_COLOR || id>=ACT_RED) {
        int index = id==ACT_COLOR ? p->color : id-ACT_RED;
        glyph(cr,g.icon,shapes[CIRCLE],1,1.32,1.32,selected ? c->accent : c->edge);
        glyph(cr,g.icon,shapes[CIRCLE],0,.98,.98,sg_swap_rb(sg_colors[index]));
    } else if (id==ACT_SHAPES)
        glyph(cr,g.icon,shapes[p->shape],1.8,1,p->shape==ELLIPSE ? .68 : 1,ink);
    else {
        if (id==ACT_ARROW) { ++g.icon.left; ++g.icon.right; }
        glyph(cr,g.icon,actions[id],id==ACT_CANCEL || id==ACT_COPY ? 2.4 : 1.8,1,1,ink);
        if (id==ACT_ARROW) glyph(cr,g.icon,arrow_head,0,1,1,ink);
    }
    glyph(cr,g.badge,expanded ? up : down,0,1,1,active ? c->active_ink : c->muted);
}

void sg_draw_panel(cairo_t *cr, const SgPanel *p, int first, const unsigned *states) {
    Dock d = first==ACT_SHAPES ? p->bar : p->popup;
    if (!d.cols || !d.cell) return;
    Rect r = {0,0,d.bounds.right-d.bounds.left,d.bounds.bottom-d.bounds.top};
    cairo_set_line_cap(cr,CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr,CAIRO_LINE_JOIN_ROUND);
    sg_round(cr,r,10);
    sg_ink(cr,p->palette.surface);
    cairo_fill_preserve(cr);
    sg_ink(cr,p->palette.edge);
    cairo_set_line_width(cr,2);
    cairo_stroke(cr);
    int count = first==ACT_SHAPES ? BAR_BUTTONS : first==ACT_RECTANGLE ? SHAPES : COLORS;
    for (int i=0; i<count; ++i) {
        Rect b = sg_button(d,first,i);
        if (first==ACT_SHAPES && (i==ACT_UNDO || i==ACT_SAVE) && b.left) {
            sg_ink(cr,p->palette.card_edge);
            cairo_rectangle(cr,b.left,(b.top+b.bottom)/2-8,1,16);
            cairo_fill(cr);
        }
        button(cr,p,first+i,b,states[i]);
    }
}
