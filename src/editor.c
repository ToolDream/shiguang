#include "editor.h"
#include <stdlib.h>

int mark_point(Mark *mark, int x, int y) {
    if (mark->count && mark->points[mark->count - 1].x == x && mark->points[mark->count - 1].y == y)
        return 1;
    if (mark->count == mark->capacity) {
        if (mark->capacity > SIZE_MAX / sizeof(EditPoint) / 2) return 0;
        size_t next = mark->capacity ? mark->capacity * 2 : 32;
        EditPoint *p = realloc(mark->points, next * sizeof *p);
        if (!p) return 0;
        mark->points = p;
        mark->capacity = next;
    }
    mark->points[mark->count++] = (EditPoint){x, y};
    return 1;
}

void mark_clear(Mark *mark) {
    free(mark->points);
    free(mark->text);
    *mark = (Mark){0};
}

int history_add(History *h, Mark *mark) {
    if (h->used == h->capacity) {
        if (h->capacity > SIZE_MAX / sizeof(Mark) / 2) return 0;
        size_t next = h->capacity ? h->capacity * 2 : 16;
        Mark *p = realloc(h->marks, next * sizeof *p);
        if (!p) return 0;
        h->marks = p;
        h->capacity = next;
    }
    for (size_t i = h->used; i < h->total; ++i) mark_clear(&h->marks[i]);
    h->marks[h->used++] = *mark;
    h->total = h->used;
    *mark = (Mark){0};
    return 1;
}

int history_undo(History *h) {
    if (!h->used) return 0;
    --h->used;
    return 1;
}

int history_redo(History *h) {
    if (h->used == h->total) return 0;
    ++h->used;
    return 1;
}

void history_clear(History *h) {
    for (size_t i = 0; i < h->total; ++i) mark_clear(&h->marks[i]);
    free(h->marks);
    *h = (History){0};
}

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static int clamp(int val, int low, int high) { return max(low, min(val, high)); }

size_t editor_screen(Rect area, const Rect *screens, size_t count) {
    size_t best = count;
    int64_t distance = INT64_MAX;
    for (size_t i = 0; i < count; ++i) {
        Rect part = intersect_rect(area, screens[i]);
        if (rect_empty(part)) continue;
        int64_t gap = (int64_t)area.right - part.right + (int64_t)area.bottom - part.bottom;
        if (gap < distance) {
            distance = gap;
            best = i;
        }
    }
    return best;
}

static Dock dock_grid(Rect screen, int preferred, int buttons) {
    int w = screen.right - screen.left, h = screen.bottom - screen.top;
    for (int cell = min(preferred, min(w, h)); cell > 0; --cell) {
        int cols = min(buttons, w / cell);
        int rows = (buttons + cols - 1) / cols;
        if (rows <= h / cell) return (Dock){{0, 0, cell * cols, cell * rows}, cols, cell, 0, {0}};
    }
    return (Dock){0};
}

static Dock place(Dock d, Rect screen, int x, int y) {
    int w = d.bounds.right, h = d.bounds.bottom;
    x = clamp(x, screen.left, screen.right - w);
    y = clamp(y, screen.top, screen.bottom - h);
    d.bounds = (Rect){x, y, x + w, y + h};
    return d;
}

static int scale96(int px, int dpi) { return (px * dpi + 48) / 96; }

static Dock dock_bar(Rect area, Rect screen, int cell, int gap, int buttons) {
    Dock d = dock_grid(screen, cell, buttons);
    int h = d.bounds.bottom;
    int y = area.bottom + gap;
    if (y > screen.bottom - h) y = area.top - gap - h;
    if (y < screen.top) y = area.bottom - gap - h;
    d.selection = area;
    return place(d, screen, area.right - d.bounds.right, y);
}

static int64_t overlap(Rect a, Rect b) {
    Rect r = intersect_rect(a, b);
    return rect_empty(r) ? 0 : (int64_t)(r.right - r.left) * (r.bottom - r.top);
}

static Dock place_popup(Dock d, Dock bar, Rect screen, int gap) {
    Rect b = bar.bounds, a = bar.selection;
    int h = d.bounds.bottom, w = d.bounds.right;
    int up = b.top - gap - h, down = b.bottom + gap;
    int above = b.bottom <= a.top;
    // Try the outward anchor first. Slide along the selection edges when
    // opening inward, then try the ends of the bar on short screens.
    int ys[] = {above ? up : down, above ? down : up, b.top, b.bottom - h};
    EditPoint grips[SELECTION_GRIPS];
    selection_grips(a, screen, grips);
    int middle = grips[1].x; // Top centre grip.
    int64_t best = INT64_MAX;
    Dock result = place(d, screen, b.left, b.top - h);
    for (size_t i = 0; i < sizeof ys / sizeof *ys; ++i) {
        int side = i >= 2;
        if (!side && (ys[i] < screen.top || ys[i] > screen.bottom - h)) continue;
        int xs[7] = {b.left, b.right + gap, b.left - gap - w};
        int count = 3;
        // Only detach from the bar if that outer margin can fit the panel.
        if (screen.right - a.right >= w + GRIP_RADIUS) xs[count++] = a.right + gap;
        if (a.left - screen.left >= w + GRIP_RADIUS) xs[count++] = a.left - gap - w;
        if (!side) {
            xs[count++] = middle - gap - w;
            xs[count++] = middle + gap;
        }
        for (int j = 0; j < count; ++j) {
            Dock candidate = place(d, screen, xs[j], ys[i]);
            Rect p = candidate.bounds;
            if (side && p.left < b.right + gap && p.right > b.left - gap) continue;
            int64_t cost = overlap(p, a);
            for (int k = 0; k < SELECTION_GRIPS; ++k) {
                int x = grips[k].x, y = grips[k].y;
                cost += overlap(p, (Rect){x - GRIP_RADIUS, y - GRIP_RADIUS,
                                         x + GRIP_RADIUS + 1, y + GRIP_RADIUS + 1});
            }
            if (!cost) return candidate;
            if (cost < best) {
                best = cost;
                result = candidate;
            }
        }
    }
    // A wrapped bar may leave exactly one row. Sacrifice spacing before
    // falling back to the clipped anchor and the menu's shorter rows.
    if (best == INT64_MAX && gap > 0) return place_popup(d, bar, screen, 0);
    return result;
}

Dock editor_popup(Dock bar, Rect screen, int gap, int buttons) {
    Dock d = dock_grid(screen, bar.cell, buttons);
    if (!d.cell) return d;
    return place_popup(d, bar, screen, gap);
}

Dock editor_menu(Dock bar, Rect screen, int dpi, int gap, int rows) {
    int w = screen.right - screen.left, h = screen.bottom - screen.top;
    if (rows <= 0 || w <= 0 || h <= 0) return (Dock){0};
    int inset = min(scale96(6, dpi), (w - 1) / 2), row = scale96(34, dpi);
    if (row * rows + 2 * inset > h) {
        row = (h - 2 * inset) / rows;
        if (row <= 0) {
            inset = 0;
            row = h / rows;
        }
    }
    if (row <= 0) return (Dock){0};
    Dock d = {{0, 0, min(scale96(160, dpi), w), row * rows + 2 * inset}, 1, row, inset, {0}};
    Dock preferred = place_popup(d, bar, screen, gap);
    if (rect_empty(intersect_rect(preferred.bounds, bar.bounds))) return preferred;
    // Use the larger vertical gap before allowing the list to cover its trigger.
    int room = max(bar.bounds.top - screen.top, screen.bottom - bar.bounds.bottom) - gap;
    int minimum = scale96(16, dpi);  // The menu uses a 15 DIP label.
    if (room < rows * minimum) return preferred;
    d.inset = min(inset, (room - rows * minimum) / 2);
    d.cell = min(row, (room - 2 * d.inset) / rows);
    d.bounds.bottom = rows * d.cell + 2 * d.inset;
    return place_popup(d, bar, screen, gap);
}

MenuItemLayout editor_menu_item(Rect row, int dpi) {
    int w = row.right - row.left, h = row.bottom - row.top;
    if (w <= 0 || h <= 0) return (MenuItemLayout){0};
    // Same glyph size as the toolbar icons, shrinking only inside very short rows.
    int side = max(0, min(w, min(scale96(18, dpi), h - 2 * (h / 8))));
    int pad = scale96(10, dpi);
    int x = row.left + min(pad, max(0, w - side)), y = row.top + (h - side) / 2;
    MenuItemLayout l = {.icon = {x, y, x + side, y + side}};
    int check = min(scale96(16, dpi), side);
    int check_left = max(row.right - pad - check, l.icon.right);
    check = max(0, min(check, row.right - check_left));  // Stay square inside the row.
    int cy = row.top + (h - check) / 2;
    l.check = (Rect){check_left, cy, check_left + check, cy + check};
    int text_left = min(row.right, l.icon.right + pad);
    l.text = (Rect){text_left, row.top, max(text_left, check_left - scale96(6, dpi)), row.bottom};
    return l;
}

Dock editor_dock(Rect area, Rect screen, int dpi, int gap, int buttons) {
    // A 40 DIP ordinary row is the default; narrow screens fall back to 36 DIP,
    // whose 28 DIP state block still leaves the icon readable.
    int cell = scale96(40, dpi);
    Dock compact = dock_bar(area, screen, scale96(36, dpi), gap, buttons);
    if (screen.right - screen.left < buttons * cell || screen.bottom - screen.top < 2 * cell + gap)
        return compact;

    Dock full = dock_bar(area, screen, cell, gap, buttons);
    // Prefer compact if it preserves full-size shape rows or uncovers the color grid.
    Dock shapes = editor_menu(full, screen, dpi, gap, SHAPES);
    if (shapes.cell < scale96(32, dpi) || !rect_empty(intersect_rect(full.bounds, shapes.bounds))) {
        Dock other = editor_menu(compact, screen, dpi, gap, SHAPES);
        if (rect_empty(intersect_rect(compact.bounds, other.bounds)) && other.cell >= shapes.cell)
            return compact;
    }
    Dock colors = editor_popup(full, screen, gap, COLORS);
    if (!rect_empty(intersect_rect(full.bounds, colors.bounds))) {
        colors = editor_popup(compact, screen, gap, COLORS);
        if (rect_empty(intersect_rect(compact.bounds, colors.bounds))) return compact;
    }
    return full;
}

GlyphLayout editor_glyph_layout(Rect button, int dpi, int menu) {
    int w = button.right - button.left, h = button.bottom - button.top;
    int extent = min(w, h);
    if (extent <= 0) return (GlyphLayout){0};
    int room = extent - 2 * (extent / 16);
    // Both kinds use exactly the same centre and 18 DIP tile. Keep the
    // existing compact fallback even when no indicator is requested.
    int reserve = min(scale96(8, dpi), room / 3);
    int side = min(scale96(18, dpi), room - reserve - min(scale96(1, dpi), reserve));
    int x = button.left + (w - side) / 2;
    int y = button.top + (h - side) / 2;
    GlyphLayout layout = {.icon = {x, y, x + side, y + side}};
    // The small chevron straddles the bottom baseline. Its opaque AA tile
    // stays outside the main tile and inside the keyboard focus outline.
    int badge = min(scale96(6, dpi), (extent - side + 1) / 2 - max(2, extent / 10));
    if (menu && badge > 0) {
        int bx = layout.icon.right, by = layout.icon.bottom - (badge + 1) / 2;
        layout.badge = (Rect){bx, by, bx + badge, by + badge};
    }
    return layout;
}

int editor_state_inset(int extent, int dpi, int selector) {
    // Give the corner indicator a continuous background, without changing hit targets.
    if (selector) return min(scale96(3, dpi), max(1, (extent - scale96(30, dpi)) / 2));
    return min(scale96(4, dpi), extent / 8);
}

int valid_hotkey(uint32_t chord) {
    if (chord > 0xfff || !(chord & 0xb00)) return 0;  // Ctrl, Alt or Win required.
    unsigned key = chord & 255;
    return (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') ||
        (key >= 0x70 && key <= 0x87 && key != 0x7b) || key == 0x20 ||
        (key >= 0x21 && key <= 0x28) || key == 0x2d || key == 0x2e;
}

uint32_t decode_hotkey(uint32_t saved) {
    static const uint32_t legacy[] = {HOTKEY_DEFAULT, 0x0353, 0x0177};
    if (saved < sizeof legacy / sizeof legacy[0]) return legacy[saved];
    if ((saved & HOTKEY_TAG) && valid_hotkey(saved & ~HOTKEY_TAG)) return saved & ~HOTKEY_TAG;
    return HOTKEY_DEFAULT;
}

void selection_edges(Rect area, Rect clip, Rect edges[4]) {
    if (rect_empty(area)) {
        for (int i = 0; i < 4; ++i) edges[i] = (Rect){0};
        return;
    }
    // The inset 1px outline survives at monitor edges; never double-paint corners.
    int top_end = area.top + 1;
    int bottom_start = max(top_end, area.bottom - 1);
    int left_end = area.left + 1;
    int right_start = max(left_end, area.right - 1);
    edges[0] = intersect_rect(clip, (Rect){area.left, area.top, area.right, top_end});
    edges[1] = intersect_rect(clip, (Rect){area.left, bottom_start, area.right, area.bottom});
    edges[2] = intersect_rect(clip, (Rect){area.left, top_end, left_end, bottom_start});
    edges[3] = intersect_rect(clip, (Rect){right_start, top_end, area.right, bottom_start});
}

static const int grip_modes[SELECTION_GRIPS] = {
    SEL_N | SEL_W, SEL_N, SEL_N | SEL_E, SEL_E, SEL_S | SEL_E, SEL_S, SEL_S | SEL_W, SEL_W
};

static void grip_axis(int lo, int hi, int desk_lo, int desk_hi, int out[3]) {
    int64_t mid = lo + ((int64_t)hi - 1 - lo) / 2;
    int64_t start = lo, end = hi - 1;
    const int gap = 2 * GRIP_RADIUS + 2;
    // Make the three hit targets distinct on short edges, including at the
    // desktop boundary. Do not change the ROI to make room for decorations.
    if (((int64_t)desk_hi - desk_lo) >= 2 * gap + 1 && (mid - start < gap || end - mid < gap)) {
        mid = clamp((int)mid, desk_lo + gap, desk_hi - 1 - gap);
        start = mid - gap;
        end = mid + gap;
    }
    out[0] = (int)start;
    out[1] = (int)mid;
    out[2] = (int)end;
}

void selection_grips(Rect area, Rect desk, EditPoint points[SELECTION_GRIPS]) {
    int x[3], y[3];
    grip_axis(area.left, area.right, desk.left, desk.right, x);
    grip_axis(area.top, area.bottom, desk.top, desk.bottom, y);
    for (int i = 0; i < SELECTION_GRIPS; ++i) {
        int mode = grip_modes[i];
        points[i] = (EditPoint){x[mode & SEL_W ? 0 : mode & SEL_E ? 2 : 1],
                                y[mode & SEL_N ? 0 : mode & SEL_S ? 2 : 1]};
    }
}

int selection_hit(Rect area, Rect desk, EditPoint at, int alt) {
    if (rect_empty(area)) return 0;
    int in_x = at.x >= area.left && at.x < area.right;
    int in_y = at.y >= area.top && at.y < area.bottom;
    const int slop = 2;
    int64_t width = (int64_t)area.right - area.left, height = (int64_t)area.bottom - area.top;
    int narrow_x = width <= 2 * (slop + 1), narrow_y = height <= 2 * (slop + 1);
    if (in_x && in_y) {
        if (alt) return SEL_MOVE;
        // When the edge bands consume an axis, reserve its center pixels
        // even if a grip is pushed inward at the desktop boundary.
        if ((narrow_x || narrow_y) &&
            (!narrow_x || at.x == area.left + width / 2) &&
            (!narrow_y || at.y == area.top + height / 2)) return 0;
    }
    EditPoint grips[SELECTION_GRIPS];
    selection_grips(area, desk, grips);
    for (int i = 0; i < SELECTION_GRIPS; ++i)
        if (llabs((int64_t)at.x - grips[i].x) <= GRIP_RADIUS &&
            llabs((int64_t)at.y - grips[i].y) <= GRIP_RADIUS) return grip_modes[i];
    int64_t left = llabs((int64_t)at.x - area.left);
    int64_t right = llabs((int64_t)at.x - area.right + 1);
    int64_t top = llabs((int64_t)at.y - area.top);
    int64_t bottom = llabs((int64_t)at.y - area.bottom + 1);
    int x = narrow_x && in_x ? 0 : left <= right && left <= slop ? SEL_W : right <= slop ? SEL_E : 0;
    int y = narrow_y && in_y ? 0 : top <= bottom && top <= slop ? SEL_N : bottom <= slop ? SEL_S : 0;
    if (x && y) return x | y;
    return in_y && x ? x : in_x && y ? y : 0;
}

static int bounded_offset(int start, int64_t delta, int lo, int hi) {
    if (delta < (int64_t)lo - start) return lo;
    if (delta > (int64_t)hi - start) return hi;
    return (int)(start + delta);
}

static void adjust_axis(int *lo, int *hi, int low, int high, int lower, int64_t delta) {
    int fixed = lower ? *hi : *lo;
    int end = bounded_offset(lower ? *lo : *hi, delta, low, high);
    if (end == fixed) end += lower ? -1 : 1;
    *lo = min(fixed, end);
    *hi = max(fixed, end);
}

Rect selection_adjust(Rect start, Rect desk, int mode, int64_t dx, int64_t dy) {
    if (mode == SEL_MOVE) {
        int64_t w = (int64_t)start.right - start.left, h = (int64_t)start.bottom - start.top;
        int x = bounded_offset(start.left, dx, desk.left, (int)(desk.right - w));
        int y = bounded_offset(start.top, dy, desk.top, (int)(desk.bottom - h));
        return (Rect){x, y, (int)(x + w), (int)(y + h)};
    }
    if (mode & (SEL_W | SEL_E))
        adjust_axis(&start.left, &start.right, desk.left, desk.right, mode & SEL_W, dx);
    if (mode & (SEL_N | SEL_S))
        adjust_axis(&start.top, &start.bottom, desk.top, desk.bottom, mode & SEL_N, dy);
    return start;
}

int selection_dash_white(int64_t length, int along, int across) {
    return ((along / (length < 8 ? 1 : 4) + across) & 1) == 0;
}
