#ifndef SHIGUANG_EDITOR_WIN_H
#define SHIGUANG_EDITOR_WIN_H
#include <windows.h>
#include "editor.h"

#include "ui_palette.h"

extern UiPalette ui_colors;
UiPalette ui_palette(BOOL dark, BOOL high_contrast);
BOOL refresh_ui_palette(void);

typedef struct {
    HDC dc;
    HBITMAP dib;
    HGDIOBJ previous;
    Image image;
} Canvas;
int canvas_open(Canvas *c, const Image *base);
void canvas_close(Canvas *c);
BOOL paint_marks(HDC dc, const History *h, const Mark *draft, EditPoint origin);
int canvas_render(Canvas *c, const Image *base, const History *h, const Mark *draft, EditPoint origin);
HFONT mark_font(int height);

enum Action {
    ACT_SHAPES, ACT_ARROW, ACT_PEN, ACT_TEXT, ACT_COLOR, ACT_UNDO, ACT_REDO, ACT_SAVE, ACT_CANCEL, ACT_COPY,
    ACT_RECTANGLE = 20, ACT_RED = 30
};
extern const COLORREF palette[COLORS];

typedef struct {
    HWND window;
    HFONT menu_font;
    int open_id; // Expanded selector's control ID (action + 1), or 0.
    HWND buttons[BAR_BUTTONS];
    Tool tool, shape;
    int color;
    void (*click)(int);
} Panel;
BOOL register_panel(HINSTANCE instance);
BOOL open_panel(Panel *p, HINSTANCE instance, HWND owner, Dock d, int first, int count, void (*click)(int));
BOOL move_panel(Panel *p, Dock from, Dock to);
void close_panel(Panel *p);
void update_panel(Panel *p, Tool tool, Tool shape, int color, BOOL undo, BOOL redo);
HICON shiguang_icon(int size);
#endif
