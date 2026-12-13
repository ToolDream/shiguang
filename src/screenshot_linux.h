#pragma once
#include "editor.h"
#include <cairo.h>
#include <glib.h>
#include <stdbool.h>

typedef enum { IDLE, SELECT, ADJUST, DRAW, TYPING } SgDrag;
typedef struct {
    Image image;
    Rect area, before;
    EditPoint anchor;
    int adjustment;
    SgDrag drag;
    Tool tool;
    unsigned color;
    double scale;
    History history;
    Mark draft;
} SgCanvas;

bool sg_pixels(Image *image, const void *data, uint32_t w, uint32_t h,
               uint32_t stride, uint32_t format, bool inverted);
EditPoint sg_point(const SgCanvas *s, int width, int height, double x, double y);
void sg_begin(SgCanvas *s, EditPoint p, bool move);
void sg_drag(SgCanvas *s, EditPoint p);
bool sg_end(SgCanvas *s, EditPoint p);
bool sg_text(SgCanvas *s, const char *utf8);
void sg_clear(SgCanvas *s);
void sg_paint(const SgCanvas *s, cairo_t *cr);
GBytes *sg_png(const SgCanvas *s);
bool sg_save(const char *path, GBytes *png);

bool sg_freeze(const char *connector, Image *image);
int sg_start(const char *output, char **labels, int *cols);
void sg_action(int action);
void sg_finish(void);
