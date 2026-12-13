#include "../src/editor.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void history_test(void) {
    History h = {0};
    assert(!history_undo(&h) && !history_redo(&h));
    Mark first = {.tool = RECTANGLE, .x = 2, .y = 3};
    Mark stroke = {.tool = PEN, .points = malloc(sizeof(EditPoint)), .count = 1};
    assert(stroke.points);
    stroke.points[0] = (EditPoint){9, 12};
    assert(history_add(&h, &first) && history_add(&h, &stroke));
    assert(!stroke.points && h.used == 2 && h.marks[1].points[0].y == 12);
    assert(history_undo(&h) && h.used == 1 && h.marks[0].x == 2);
    assert(history_redo(&h) && h.used == 2 && !history_redo(&h));
    assert(history_undo(&h));
    Mark replaced = {.tool = DIAMOND, .x = 17};
    assert(history_add(&h, &replaced) && !history_redo(&h));
    assert(h.marks[1].tool == DIAMOND && h.marks[1].x == 17);
    history_clear(&h);
    assert(!history_undo(&h) && !history_redo(&h));
}

static void popup_placement_test(void) {
    Rect screen = {0, 0, 1280, 800};
    // VM203: opening downward from this upturned bar hid the top middle grip.
    Rect area = {210, 356, 870, 770};
    Dock bar = editor_dock(area, screen, 96, 8, BAR_BUTTONS);
    assert(bar.bounds.top == 308 && bar.bounds.bottom == 348);
    Dock shapes = editor_menu(bar, screen, 96, 8, SHAPES);
    Dock colors = editor_popup(bar, screen, 8, COLORS);
    assert(shapes.bounds.bottom == 300 && shapes.bounds.left == bar.bounds.left);
    assert(colors.bounds.bottom == 300 && colors.bounds.left == bar.bounds.left);

    // Both directions fit: keep the normal downward anchor below the selection.
    area = (Rect){210, 30, 870, 444};
    bar = editor_dock(area, screen, 96, 8, BAR_BUTTONS);
    assert(editor_menu(bar, screen, 96, 8, SHAPES).bounds.top == bar.bounds.bottom + 8);
    assert(editor_popup(bar, screen, 8, COLORS).bounds.top == bar.bounds.bottom + 8);

    // Too little space above. Use either free side rather than opening into a grip.
    Rect tall[] = {{0, 64, 870, 799}, {400, 64, 1280, 799}};
    for (int i = 0; i < 2; ++i) {
        bar = editor_dock(tall[i], screen, 96, 8, BAR_BUTTONS);
        Dock panels[] = {editor_menu(bar, screen, 96, 8, SHAPES), editor_popup(bar, screen, 8, COLORS)};
        for (int j = 0; j < 2; ++j) {
            Rect p = panels[j].bounds;
            assert(p.left >= 0 && p.top >= 0 && p.right <= screen.right && p.bottom <= screen.bottom);
            assert(rect_empty(intersect_rect(p, bar.bounds)));
            assert(i ? p.right <= tall[i].left - GRIP_RADIUS : p.left >= tall[i].right + GRIP_RADIUS);
        }
    }

    // No completely clear side. A partial right margin beats covering the entire
    // panel width on the selection. Never trade the toolbar for this improvement.
    area = (Rect){0, 64, 1190, 799};
    bar = editor_dock(area, screen, 96, 8, BAR_BUTTONS);
    shapes = editor_menu(bar, screen, 96, 8, SHAPES);
    colors = editor_popup(bar, screen, 8, COLORS);
    assert(shapes.bounds.right == screen.right && shapes.bounds.top >= bar.bounds.bottom);
    // The shorter palette still fits next to the toolbar, entirely outside the selection.
    assert(colors.bounds.right == bar.bounds.left - 8 && colors.bounds.top == bar.bounds.top);

    // Across a full-width selection there is no clear side. Keep the list
    // between two top grips instead of hiding the middle one at x=239.
    screen = (Rect){0, 0, 480, 800};
    area = (Rect){0, 64, 480, 799};
    bar = editor_dock(area, screen, 96, 8, BAR_BUTTONS);
    shapes = editor_menu(bar, screen, 96, 8, SHAPES);
    assert(shapes.bounds.top >= bar.bounds.bottom && shapes.bounds.left > GRIP_RADIUS);
    assert(shapes.bounds.right <= 239 - GRIP_RADIUS || shapes.bounds.left > 239 + GRIP_RADIUS);
    assert(shapes.bounds.right <= 479 - GRIP_RADIUS);

    // A wrapped bar leaves exactly one palette row. Drop the gap instead of
    // covering buttons, even though the shape list cannot fit here.
    screen = (Rect){0, 0, 320, 120};
    bar = editor_dock((Rect){0, 0, 300, 4}, screen, 96, 8, BAR_BUTTONS);
    colors = editor_popup(bar, screen, 8, COLORS);
    assert(bar.cols == 8 && bar.cell == 36);
    assert(colors.bounds.top == bar.bounds.bottom && colors.bounds.bottom == screen.bottom);

    screen = (Rect){-2560, -1600, 0, 0};
    area = (Rect){-2140, -888, -820, -60};
    bar = editor_dock(area, screen, 192, 16, BAR_BUTTONS);
    shapes = editor_menu(bar, screen, 192, 16, SHAPES);
    colors = editor_popup(bar, screen, 16, COLORS);
    assert(shapes.cell == 68 && shapes.bounds.bottom == bar.bounds.top - 16);
    assert(colors.cell == 80 && colors.bounds.bottom == bar.bounds.top - 16);
    assert(shapes.bounds.top >= screen.top && colors.bounds.left == bar.bounds.left);
}

static void layout_test(void) {
    popup_placement_test();
    Rect screens[] = {{-800, -200, 0, 600}, {0, 0, 1024, 768}};
    Rect area = {-520, 80, -40, 300};
    // Shapes, arrow, pen, text, color | undo, redo | save | cancel, confirm.
    assert(BAR_BUTTONS == 10);
    // A 40 DIP ordinary row keeps the bar compact; the visual state block inside each
    // cell is smaller (see editor_win.c) while the whole cell stays clickable.
    Dock d = editor_dock(area, screens[0], 96, 8, BAR_BUTTONS);
    assert(d.cell == 40 && d.cols == 10 && d.bounds.left == -440 &&
           d.bounds.right == -40 && d.bounds.top == 308 && !d.inset);
    // The shape menu is a vertical list of labelled rows under the shape button.
    Dock list = editor_menu(d, screens[0], 96, 8, SHAPES);
    assert(list.cols == 1 && list.cell == 34 && list.inset == 6);
    assert(list.bounds.left == -440 && list.bounds.top == 356);
    assert(list.bounds.right - list.bounds.left == 160 && list.bounds.bottom - list.bounds.top == 182);
    list = editor_menu(d, screens[0], 144, 12, SHAPES);
    assert(list.cell == 51 && list.inset == 9 && list.bounds.right - list.bounds.left == 240);
    assert(list.bounds.top == 23 && list.bounds.bottom - list.bounds.top == 273); // Opens above when below is short.
    Dock grid = editor_popup(d, screens[0], 8, COLORS);
    assert(grid.bounds.left == -440 && grid.bounds.top == 356 && grid.cols == COLORS && !grid.inset);
    d = editor_dock((Rect){-520, 420, -40, 600}, screens[0], 96, 8, BAR_BUTTONS);
    assert(d.bounds.top == 372 && d.bounds.bottom == 412);
    d = editor_dock((Rect){5, 0, 1024, 768}, screens[1], 96, 8, BAR_BUTTONS);
    assert(d.bounds.top == 720 && d.bounds.bottom == 760);
    grid = editor_popup(d, screens[1], 8, COLORS);
    assert(grid.bounds.bottom == 712 && grid.bounds.top == 672);
    list = editor_menu(d, screens[1], 96, 8, SHAPES);
    assert(list.bounds.bottom == 712 && list.bounds.top == 530 && list.bounds.left == 624);
    d = editor_dock(area, screens[0], 144, 12, BAR_BUTTONS);
    assert(d.cell == 60 && d.cols == 10 && d.bounds.top == 312);
    // A 450 DIP wide viewport cannot keep 40 DIP cells and a readable shape menu,
    // so it falls back to the 36 DIP compact row.
    d = editor_dock((Rect){80, 50, 450, 90}, (Rect){0, 0, 450, 260}, 96, 8, BAR_BUTTONS);
    assert(d.cell == 36 && d.cols == 10 && d.bounds.left == 90);
    d = editor_dock((Rect){80, 10, 410, 40}, (Rect){0, 0, 600, 96}, 96, 8, BAR_BUTTONS);
    assert(d.cell == 36 && d.cols == 10 && d.bounds.top == 48);
    // Narrow or short viewports fall back to the 36 DIP compact row, never below it.
    d = editor_dock((Rect){-90, -30, -5, 8}, (Rect){-100, -40, 0, 152}, 96, 8, BAR_BUTTONS);
    assert(d.cols == 2 && d.cell == 36 && d.bounds.top == -40);
    assert(d.bounds.right <= 0 && d.bounds.bottom <= 152);
    assert((BAR_BUTTONS + d.cols - 1) / d.cols * d.cell == d.bounds.bottom - d.bounds.top);
    // A short or narrow viewport shrinks the list rows instead of leaving the screen.
    list = editor_menu(d, (Rect){-100, -40, 0, 152}, 96, 8, SHAPES);
    assert(list.cell == 34 && list.bounds.bottom - list.bounds.top == 182);
    assert(list.bounds.right - list.bounds.left == 100 && list.bounds.left == -100 && list.bounds.top == -40);
    list = editor_menu(d, (Rect){0, 0, 40, 4}, 96, 8, SHAPES);
    assert(list.cell == 0 && "a viewport shorter than one pixel per row has no menu");
    assert(editor_screen((Rect){-700, -110, 200, -40}, screens, 2) == 0);
    assert(editor_screen((Rect){-700, -110, 200, 620}, screens, 2) == 1);

    // At this anchor the 212 DIP shape list has no vertical room, so it must open beside the bar.
    const struct { int width, right, cell, menu_x; } menu_cases[] = {
        {648, 480, 40, 488},  // The full bar leaves room at the right of itself.
        {640, 620, 40, 52},   // The full bar leaves room at its left.
        {1000, 1000, 40, 432} // The full bar leaves room at its left.
    };
    for (size_t i = 0; i < sizeof menu_cases / sizeof *menu_cases; ++i) {
        Rect screen = {0, 0, menu_cases[i].width, 240};
        d = editor_dock((Rect){0, 0, menu_cases[i].right, 4}, screen, 96, 8, BAR_BUTTONS);
        Dock shapes = editor_menu(d, screen, 96, 8, SHAPES);
        assert(rect_empty(intersect_rect(d.bounds, shapes.bounds)) && "shape menu covers the toolbar");
        assert(d.cell == menu_cases[i].cell && shapes.bounds.left == menu_cases[i].menu_x);
        assert(shapes.bounds.top == d.bounds.top && shapes.cell == 34);
    }
    // At 200% a wrapped toolbar leaves space for five shorter (still readable) rows.
    Rect scaled_screen = {0, 0, 800, 600};
    d = editor_dock((Rect){300, 50, 800, 200}, scaled_screen, 192, 16, BAR_BUTTONS);
    list = editor_menu(d, scaled_screen, 192, 16, SHAPES);
    assert(rect_empty(intersect_rect(d.bounds, list.bounds)) && "200% list must not cover toolbar");
    assert(list.cell == 54 && list.cell >= 32 && list.cell < 80 &&
           list.bounds.top >= 0 && list.bounds.bottom <= 600);
    assert(list.bounds.bottom - list.bounds.top == SHAPES * list.cell + 2 * list.inset);

    // The color grid needs the compact bar to open below on a very short screen.
    Rect short_screen = {0, 0, 480, 112};
    d = editor_dock((Rect){0, 0, 480, 4}, short_screen, 96, 8, BAR_BUTTONS);
    grid = editor_popup(d, short_screen, 8, COLORS);
    assert(rect_empty(intersect_rect(d.bounds, grid.bounds)) && "compact color popup can still open");
    assert(d.cell == 40 && grid.bounds.left == 80 && grid.bounds.top == 60);
    list = editor_menu(d, short_screen, 96, 8, SHAPES);
    assert(list.cell == 20 && list.bounds.top >= 0 && list.bounds.bottom <= 112 && "tiny screens keep the list visible");

    // Row content: icon matches the toolbar glyph size, label in the middle, check mark at the right.
    MenuItemLayout row = editor_menu_item((Rect){0, 0, 148, 40}, 96);
    assert(row.icon.left == 10 && row.icon.top == 11 && row.icon.right == 28 && row.icon.bottom == 29);
    assert(row.check.left == 122 && row.check.top == 12 && row.check.right == 138 && row.check.bottom == 28);
    assert(row.text.left == 38 && row.text.right == 116 && row.text.top == 0 && row.text.bottom == 40);
    GlyphLayout toolbar_icon = editor_glyph_layout((Rect){0, 0, 40, 40}, 96, 0);
    assert(row.icon.right - row.icon.left == toolbar_icon.icon.right - toolbar_icon.icon.left);
    row = editor_menu_item((Rect){9, 69, 231, 129}, 144);
    assert(row.icon.right - row.icon.left == 27 && row.icon.left == 24 && row.icon.top == 85);
    assert(row.check.right == 216 && row.check.right - row.check.left == 24 && row.text.left == 66);
    row = editor_menu_item((Rect){0, 0, 30, 20}, 96);
    assert(row.text.right >= row.text.left && row.icon.bottom <= 20 && row.check.left >= row.icon.right);

    row = editor_menu_item((Rect){0, 0, 3, 40}, 96);
    assert(row.icon.right <= 3 && row.icon.bottom <= 40 && row.check.right <= 3);

    // Full cells, actual inset hit boxes, compact buttons and tiny fallback.
    const struct { int w, h, dpi, icon, badge; } sizes[] = {
        {36,36,96,18,6}, {40,40,96,18,6}, {64,64,144,27,9}, {88,88,192,36,12},
        {34,34,96,18,5}, {38,38,96,18,6}, {50,50,144,27,7}, {56,56,144,27,9},
        {68,68,192,36,10}, {76,76,192,36,12}, {22,24,96,13,3}, {2,2,96,2,0}
    };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        int w = sizes[i].w, h = sizes[i].h, dpi = sizes[i].dpi;
        Rect button = {-11, 23, w - 11, h + 23};
        GlyphLayout plain = editor_glyph_layout(button, dpi, 0);
        GlyphLayout menu = editor_glyph_layout(button, dpi, 1);
        assert(plain.icon.right - plain.icon.left == sizes[i].icon && rect_empty(plain.badge));
        assert(menu.icon.right - menu.icon.left == sizes[i].icon);
        assert(menu.icon.top == plain.icon.top && menu.icon.bottom == plain.icon.bottom);
        assert(menu.icon.left == plain.icon.left && menu.icon.right == plain.icon.right);
        assert(menu.icon.top == button.top + (h - sizes[i].icon) / 2 && menu.icon.bottom <= button.bottom);
        assert(menu.icon.left == button.left + (w - sizes[i].icon) / 2 && menu.icon.right <= button.right);
        if (sizes[i].badge) {
            Rect b = menu.badge;
            assert(b.right-b.left == sizes[i].badge && b.bottom-b.top == sizes[i].badge);
            assert(rect_empty(intersect_rect(b,menu.icon)) && b.left >= menu.icon.right);
            assert(b.top > (menu.icon.top + menu.icon.bottom)/2 && b.bottom > menu.icon.bottom);
            assert(abs(b.top + b.bottom - 2 * menu.icon.bottom) <= 1);
            assert(button.right - b.right >= w/10 && button.bottom - b.bottom >= h/10);
            int pad=(dpi+48)/96; // Selector focus border starts here.
            assert(b.right <= button.right-pad-1 && b.bottom <= button.bottom-pad-1);
            assert(menu.icon.left >= button.left+pad+1 && menu.icon.top >= button.top+pad+1);
        } else assert(rect_empty(menu.badge));
    }
    for (int w=2; w<=80; ++w) for (int h=2; h<=80; ++h) {
        GlyphLayout g = editor_glyph_layout((Rect){0,0,w,h},96,1);
        assert(g.badge.top>=0 && g.badge.bottom<=h && g.badge.right<=w);
        assert(rect_empty(intersect_rect(g.icon,g.badge)));
    }
    GlyphLayout offset = editor_glyph_layout((Rect){10, 20, 50, 60}, 96, 1);
    assert(offset.icon.left == 21 && offset.icon.top == 31);
    assert(offset.badge.left == 39 && offset.badge.top == 46);
}

static void selection_edges_test(void) {
    Rect area = drag_rect(16, 0, -1, -12), edges[4];
    selection_edges(area, (Rect){0, -12, 16, 0}, edges);
    // The seam is not an edge. Only the true, one-pixel perimeter is painted.
    assert(edges[0].left == 0 && edges[0].right == 16 && edges[0].top == -12 && edges[0].bottom == -11);
    assert(edges[1].top == -1 && edges[1].bottom == 0);
    assert(rect_empty(edges[2]));
    assert(edges[3].left == 15 && edges[3].right == 16 && edges[3].bottom == -1);
    selection_edges(area, (Rect){-2, -12, 0, 0}, edges);
    assert(edges[2].left == -1 && edges[2].right == 0 && edges[2].top == -11);
    selection_edges(area, (Rect){7, -9, 8, -3}, edges);
    for (int i = 0; i < 4; ++i) assert(rect_empty(edges[i]));
    selection_edges(drag_rect(2, 2, 1, 1), (Rect){0, 0, 3, 3}, edges);
    assert(!rect_empty(edges[0]) && edges[0].left == 1 && edges[0].bottom == 2);
    selection_edges(drag_rect(1, 2, 1, 1), (Rect){0, 0, 3, 3}, edges);
    for (int i = 0; i < 4; ++i) assert(rect_empty(edges[i]));
}

static void selection_adjust_test(void) {
    Rect desktop = {-150, -90, 250, 180}, start = {-12, -9, 44, 35};
    Rect r = selection_adjust(start, desktop, SEL_MOVE, 300, -100);
    assert(r.left == 194 && r.top == -90 && r.right == 250 && r.bottom == -46);
    r = selection_adjust(start, desktop, SEL_W | SEL_N, 80, 60);
    assert(r.left == 44 && r.top == 35 && r.right == 68 && r.bottom == 51);
    r = selection_adjust(start, desktop, SEL_E, -56, 50);
    assert(r.left == -12 && r.right == -11 && r.top == -9 && r.bottom == 35);
    r = selection_adjust(start, desktop, SEL_S, 0, INT64_MAX);
    assert(r.bottom == desktop.bottom && r.top == start.top);
}

static void selection_hit_test(void) {
    Rect area = {-20, 10, 180, 130}, desktop = {-80, -20, 245, 200};
    EditPoint points[SELECTION_GRIPS];
    selection_grips(area, desktop, points);
    const int directions[] = {SEL_N|SEL_W, SEL_N, SEL_N|SEL_E, SEL_E,
                              SEL_S|SEL_E, SEL_S, SEL_S|SEL_W, SEL_W};
    for (int i = 0; i < SELECTION_GRIPS; ++i)
        assert(selection_hit(area, desktop, points[i], 0) == directions[i]);
    assert(selection_hit(area, desktop, (EditPoint){37, 129}, 0) == SEL_S);
    assert(selection_hit(area, desktop, (EditPoint){60, 50}, 0) == 0);
    assert(selection_hit(area, desktop, (EditPoint){60, 50}, 1) == SEL_MOVE);
    assert(selection_hit(area, desktop, (EditPoint){-20, 10}, 1) == SEL_MOVE);
    area = (Rect){desktop.left, desktop.top, desktop.left + 2, desktop.top + 2};
    selection_grips(area, desktop, points);
    for (int i = 0; i < SELECTION_GRIPS; ++i) {
        assert(points[i].x >= desktop.left && points[i].y >= desktop.top);
        assert(selection_hit(area, desktop, points[i], 0) == directions[i]);
    }
}

static void narrow_selection_hit_test(void) {
    const Rect desk = {0, 0, 200, 200};
    const struct { Rect area; EditPoint inside, edge; int direction; } cases[] = {
        {{20, 20, 25, 120}, {22, 52}, {19, 52}, SEL_W},
        {{20, 20, 120, 25}, {52, 22}, {52, 19}, SEL_N},
        {{0, 20, 5, 120}, {2, 69}, {5, 53}, SEL_E},
        {{20, 195, 120, 200}, {69, 197}, {53, 194}, SEL_N},
        {{0, 0, 1, 1}, {0, 0}, {1, 1}, SEL_N | SEL_W},
        {{198, 198, 200, 200}, {199, 199}, {198, 197}, SEL_S | SEL_E},
    };
    const int directions[] = {SEL_N|SEL_W, SEL_N, SEL_N|SEL_E, SEL_E,
                              SEL_S|SEL_E, SEL_S, SEL_S|SEL_W, SEL_W};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        Rect area = cases[i].area;
        assert(selection_hit(area, desk, cases[i].inside, 0) == 0 &&
               "a narrow crop must leave interior pixels for ordinary marking");
        assert(selection_hit(area, desk, cases[i].inside, 1) == SEL_MOVE);
        assert(selection_hit(area, desk, cases[i].edge, 0) == cases[i].direction);
        EditPoint points[SELECTION_GRIPS];
        selection_grips(area, desk, points);
        for (int j = 0; j < SELECTION_GRIPS; ++j) {
            int accessible = 0;
            for (int y = points[j].y - GRIP_RADIUS; y <= points[j].y + GRIP_RADIUS; ++y)
                for (int x = points[j].x - GRIP_RADIUS; x <= points[j].x + GRIP_RADIUS; ++x)
                    if (x >= desk.left && x < desk.right && y >= desk.top && y < desk.bottom &&
                        selection_hit(area, desk, (EditPoint){x, y}, 0) == directions[j]) accessible = 1;
            assert(accessible && "each grip retains a hit on visible desktop pixels");
        }
    }
}

static void selection_contrast_test(void) {
    for (int side = 2; side <= 4; ++side) {
        assert(selection_dash_white(side, 0, 0) && !selection_dash_white(side, 1, 0));
        assert(!selection_dash_white(side, 0, 1));
    }
    assert(selection_dash_white(50, 0, 0) && selection_dash_white(50, 3, 0));
    assert(!selection_dash_white(50, 4, 0) && !selection_dash_white(50, 0, 1));
}

static void hotkey_test(void) {
    assert(decode_hotkey(0) == 0x0653 && decode_hotkey(1) == 0x0353 && decode_hotkey(2) == 0x0177);
    assert(decode_hotkey(0x10941) == 0x0941);
    assert(decode_hotkey(0x10041) == 0x0653 && decode_hotkey(0xffffffff) == 0x0653);
    assert(!valid_hotkey(0x001b) && !valid_hotkey(0x0210) && !valid_hotkey(0x027b));
    assert(valid_hotkey(0x0253) && valid_hotkey(0x0377) && valid_hotkey(0x0c39));
}

int main(void) {
    history_test();
    layout_test();
    hotkey_test();
    selection_edges_test();
    selection_adjust_test();
    selection_hit_test();
    selection_contrast_test();
    narrow_selection_hit_test();
    puts("8 editor logic tests passed");
}
