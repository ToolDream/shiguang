#pragma once
#include "editor.h"
#include "ui_palette.h"
#include <cairo.h>

// Same action IDs and swatch order as editor_win.h / editor_win.c.
enum { ACT_SHAPES, ACT_ARROW, ACT_PEN, ACT_TEXT, ACT_COLOR, ACT_UNDO, ACT_REDO,
       ACT_SAVE, ACT_CANCEL, ACT_COPY, ACT_RECTANGLE=20, ACT_RED=30 };
typedef enum { CLOSED, SHAPE_MENU, COLOR_MENU } SgMenu;
enum { HOT=1, PRESSED=2, FOCUSED=4 };

typedef struct {
    Tool tool, shape;
    int color;
    bool undo, redo;
    SgMenu menu;
    Dock bar, popup;
    UiPalette palette;
} SgPanel;

extern const unsigned sg_colors[COLORS];
extern const char *const sg_shapes[SHAPES], *const sg_swatches[COLORS];
void sg_layout(SgPanel *p, Rect area, Rect screen);
void sg_choose(SgPanel *p, int action);
bool sg_selected(const SgPanel *p, int action);
bool sg_enabled(const SgPanel *p, int action);
Rect sg_button(Dock dock, int first, int index);
void sg_draw_panel(cairo_t *cr, const SgPanel *p, int first, const unsigned *states);
static inline unsigned sg_swap_rb(unsigned rgb) {
    return ((rgb&255)<<16) | (rgb&0xff00) | (rgb>>16);
}
void sg_ink(cairo_t *cr, unsigned color);
void sg_round(cairo_t *cr, Rect r, double radius);
