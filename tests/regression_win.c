#define COBJMACROS
#define UNICODE
#include "../src/desktop_win.h"
#include "../src/crop.h"
#include "../src/editor_win.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static BOOL fail_blit, fail_dib, fail_preview;
static int copies, blits;
static HWND observe_preview;
static BOOL force_present_fallback;
static int present_blits, present_dibs, window_shades;
static COLORREF presented_hint, presented_old_hint, presented_inside, presented_outside;
static POINT hint_sample, old_hint_sample, inside_sample, outside_sample;
static RECT hint_label;
static BOOL presented_text;
static HRESULT save_result;
static BOOL copy_succeeds = TRUE, persist_succeeds = TRUE;
static DWORD persisted;
static const Image *expected_copy;
static HWND close_during_blit, invalidate_in_picker, invalidate_on_flush;
static const WCHAR *picked_path;
static unsigned stage_flushes, moves;

static BOOL test_blit(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, DWORD op) {
    ++blits;
    if (observe_preview && WindowFromDC(dst) == observe_preview) {
        ++present_blits;
        assert(sx == x && sy == y);
        presented_hint = GetPixel(src, hint_sample.x, hint_sample.y);
        presented_inside = GetPixel(src, inside_sample.x, inside_sample.y);
        presented_outside = GetPixel(src, outside_sample.x, outside_sample.y);
        presented_text = FALSE;
        for (LONG row = hint_label.top; row < hint_label.bottom && !presented_text; ++row)
            for (LONG col = hint_label.left; col < hint_label.right && !presented_text; ++col)
                presented_text = GetPixel(src, col, row) == ui_colors.hint_ink;
        if (force_present_fallback) {
            presented_old_hint = GetPixel(src, old_hint_sample.x, old_hint_sample.y);
            return FALSE;
        }
    }
    if (close_during_blit) {
        HWND w = close_during_blit;
        close_during_blit = NULL;
        SendMessageW(w, WM_CLOSE, 0, 0);
        assert(IsWindow(w));  // Reentrant cancellation cannot free a live paint target.
    }
    return !fail_blit && !(fail_preview && WindowFromDC(dst)) &&
        BitBlt(dst, x, y, w, h, src, sx, sy, op);
}

static int test_dib(HDC dst, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                    const void *bits, const BITMAPINFO *info, UINT usage, DWORD op) {
    if (observe_preview && WindowFromDC(dst) == observe_preview) {
        ++present_dibs;
        assert(sw == w && sh == h && sx == x && sy == y);
        const uint32_t *pixels = bits;
        uint32_t pixel = pixels[hint_sample.y * info->bmiHeader.biWidth + hint_sample.x];
        assert(RGB((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255) == ui_colors.hint);
    }
    return fail_dib || (fail_preview && WindowFromDC(dst)) ? GDI_ERROR :
        StretchDIBits(dst, x, y, w, h, sx, sy, sw, sh, bits, info, usage, op);
}

static BOOL test_alpha_blend(HDC dst, int x, int y, int w, int h, HDC src,
                             int sx, int sy, int sw, int sh, BLENDFUNCTION blend) {
    if (observe_preview && WindowFromDC(dst) == observe_preview) ++window_shades;
    return AlphaBlend(dst, x, y, w, h, src, sx, sy, sw, sh, blend);
}

static BOOL create_at_publish;
static const char marker[] = "existing file";

static void create_target(const WCHAR *path) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(file != INVALID_HANDLE_VALUE);
    DWORD count;
    assert(WriteFile(file, marker, sizeof marker, &count, NULL) && count == sizeof marker);
    assert(CloseHandle(file));
}

static BOOL test_move(const WCHAR *from, const WCHAR *to, DWORD flags) {
    ++moves;
    if (create_at_publish) create_target(to);
    return MoveFileExW(from, to, flags);
}

static BOOL test_flush_file(HANDLE file) {
    if (!FlushFileBuffers(file)) return FALSE;
    ++stage_flushes;
    if (invalidate_on_flush) {
        HWND w = invalidate_on_flush;
        invalidate_on_flush = NULL;
        SendMessageW(w, WM_DPICHANGED, 0, 0);
        assert(IsWindow(w));  // The owner must not be released while saving.
    }
    return TRUE;
}

// Include the production units to exercise their private paths without shipping test hooks.
#define FlushFileBuffers test_flush_file
#define MoveFileExW test_move
#include "../src/export_win.c"
#undef MoveFileExW
#undef FlushFileBuffers
static BOOL count_copy(HWND w, const Image *image) {
    (void)w;
    ++copies;
    if (expected_copy) {
        assert(image->width == expected_copy->width && image->height == expected_copy->height);
        assert(!memcmp(image->bgra, expected_copy->bgra, image_bytes(image->width, image->height)));
    }
    return copy_succeeds;  // Never touch the user's clipboard.
}

static SaveAllowed editor_save_guard;
static unsigned guard_calls;
static BOOL last_guard_allowed;

static BOOL record_save_guard(void) {
    ++guard_calls;
    last_guard_allowed = editor_save_guard();
    return last_guard_allowed;
}

static unsigned save_dialog_calls;

static HRESULT test_save_dialog(HWND w, const Image *image, SaveAllowed allowed) {
    ++save_dialog_calls;
    if (!picked_path) return save_result;
    if (invalidate_in_picker) {
        SendMessageW(invalidate_in_picker, WM_DISPLAYCHANGE, 0, 0);
        invalidate_in_picker = NULL;
        assert(IsWindow(w));
    }
    if (!allowed) return finish_png_save(save_result, picked_path, image, NULL);
    editor_save_guard = allowed;
    guard_calls = 0;
    last_guard_allowed = TRUE;
    HRESULT result = finish_png_save(save_result, picked_path, image, record_save_guard);
    editor_save_guard = NULL;
    return result;
}

static LSTATUS test_persist(HKEY root, LPCWSTR path, LPCWSTR name, DWORD type,
                            const void *value, DWORD size) {
    assert(root == HKEY_CURRENT_USER && !wcscmp(path, L"Software\\Shiguang"));
    assert(!wcscmp(name, L"Hotkey") && type == REG_DWORD && size == sizeof persisted);
    if (!persist_succeeds) return ERROR_ACCESS_DENIED;
    memcpy(&persisted, value, size);
    return ERROR_SUCCESS;  // Never alter the user's configured shortcut.
}

static BOOL fail_adjust_canvas;
static HDC failed_canvas_dc;
static int test_canvas_open(Canvas *target, const Image *image) {
    if (!fail_adjust_canvas) return canvas_open(target, image);
    // Fail after acquiring a real resource to verify partial cleanup.
    failed_canvas_dc = target->dc = CreateCompatibleDC(NULL);
    assert(failed_canvas_dc);
    return 0;
}

static BOOL adjust_alt;
static SHORT WINAPI test_key_state(int vk) {
    return adjust_alt && vk == VK_MENU ? (SHORT)0x8000 : GetKeyState(vk);
}

static HWND force_hot_window;
static BOOL WINAPI test_cursor_pos(POINT *p) {
    if (force_hot_window) {
        *p = (POINT){0, 0};
        return TRUE;
    }
    return GetCursorPos(p);
}
static HWND WINAPI test_window_from_point(POINT p) {
    return force_hot_window ? force_hot_window : WindowFromPoint(p);
}

// Count only the application's requests, independently of stock BUTTON painting.
static HWND hover_probe;
static unsigned hover_tracks, hover_invalidates, hover_redraws;
static BOOL test_track_mouse(TRACKMOUSEEVENT *track) {
    if (hover_probe && track->hwndTrack == hover_probe) {
        assert(track->dwFlags == TME_LEAVE);
        ++hover_tracks;
        return TRUE;
    }
    return TrackMouseEvent(track);
}
static BOOL test_invalidate(HWND w, const RECT *r, BOOL erase) {
    if (hover_probe && w == hover_probe) {
        assert(!erase);
        ++hover_invalidates;
    }
    return InvalidateRect(w, r, erase);
}
static BOOL test_redraw(HWND w, const RECT *r, HRGN region, UINT flags) {
    if (hover_probe && w == hover_probe) ++hover_redraws;
    return RedrawWindow(w, r, region, flags);
}

static int glyph_pen_calls, glyph_blits, glyph_paths;
static BOOL fail_glyph_pen, fail_glyph_path;
static int WINAPI test_glyph_dib(HDC dst, int x, int y, DWORD w, DWORD h, int sx, int sy,
                                 UINT start, UINT lines, const void *bits, const BITMAPINFO *info, UINT usage) {
    ++glyph_blits;
    return SetDIBitsToDevice(dst, x, y, w, h, sx, sy, start, lines, bits, info, usage);
}

static BOOL menu_fixture, selection_fade, fail_menu_timer;
static UINT menu_choice, menu_timer_delay;
static ULONGLONG menu_clock;

static BOOL WINAPI test_popup_menu(HMENU menu, UINT flags, int x, int y, int reserved, HWND w, const RECT *rect) {
    if (!menu_fixture) return TrackPopupMenu(menu, flags, x, y, reserved, w, rect);
    assert(flags & TPM_RETURNCMD);
    return (BOOL)menu_choice;
}

static BOOL WINAPI test_system_parameters(UINT action, UINT param, PVOID value, UINT flags) {
    if (menu_fixture && action == SPI_GETSELECTIONFADE) {
        *(BOOL *)value = selection_fade;
        return TRUE;
    }
    return SystemParametersInfoW(action, param, value, flags);
}

static ULONGLONG WINAPI test_tick_count(void) {
    return menu_fixture ? menu_clock : GetTickCount64();
}

static UINT_PTR WINAPI test_set_timer(HWND w, UINT_PTR id, UINT delay, TIMERPROC callback) {
    if (menu_fixture) {
        menu_timer_delay = delay;
        if (fail_menu_timer) return 0;
    }
    return SetTimer(w, id, delay, callback);
}

#define WindowFromPoint test_window_from_point
#define GetCursorPos test_cursor_pos
#define SetDIBitsToDevice test_glyph_dib
#define GetKeyState test_key_state
#define canvas_open test_canvas_open
#define AlphaBlend test_alpha_blend
#define BitBlt test_blit
#define StretchDIBits test_dib
static int shared_snapshots;
static void count_shared_snapshot(const Image *image) {
    assert(image && image->bgra);
    if (expected_copy) {
        assert(image->width == expected_copy->width && image->height == expected_copy->height);
        assert(!memcmp(image->bgra, expected_copy->bgra, image_bytes(image->width, image->height)));
    }
    ++shared_snapshots;
}
#define share_final_png count_shared_snapshot
#define publish_image count_copy
#define save_png_dialog test_save_dialog
#define RegSetKeyValueW test_persist
#define TrackMouseEvent test_track_mouse
#define InvalidateRect test_invalidate
#define RedrawWindow test_redraw
#define TrackPopupMenu test_popup_menu
#define SystemParametersInfoW test_system_parameters
#define GetTickCount64 test_tick_count
#define SetTimer test_set_timer
#include "../src/desktop_win.c"
#undef SetTimer
#undef GetTickCount64
#undef SystemParametersInfoW
#undef TrackPopupMenu
#undef RedrawWindow
#undef InvalidateRect
#undef TrackMouseEvent
#undef RegSetKeyValueW
#undef save_png_dialog
#undef publish_image
#undef StretchDIBits
#undef BitBlt
#undef AlphaBlend
#undef canvas_open
#undef GetKeyState
#undef GetCursorPos
#undef WindowFromPoint

static HPEN WINAPI test_glyph_pen(DWORD style, DWORD width, const LOGBRUSH *brush,
                                 DWORD entries, const DWORD *dashes) {
    if (++glyph_pen_calls == 1 && fail_glyph_pen) return NULL;
    return ExtCreatePen(style, width, brush, entries, dashes);
}
static BOOL WINAPI test_glyph_path(HDC dc, const POINT *points, const BYTE *ops, int count) {
    if (++glyph_paths == 1 && fail_glyph_path) return FALSE;
    return PolyDraw(dc, points, ops, count);
}
#define PolyDraw test_glyph_path
#define ExtCreatePen test_glyph_pen
#include "../src/toolbar_glyph.h"
#undef ExtCreatePen
#undef PolyDraw
#undef SetDIBitsToDevice

static void save_test(void) {
    WCHAR folder[MAX_PATH], path[MAX_PATH];
    assert(GetTempPathW(ARRAYSIZE(folder), folder));
    assert(GetTempFileNameW(folder, L"sgt", 0, path));
    assert(DeleteFileW(path));

    unsigned char pixel[] = {0, 0, 255, 255};
    Image image = {1, 1, pixel};
    IStream *png = NULL;
    assert(encode_png(&image, &png) == S_OK);
    assert(write_png(path, png, NULL) == S_OK);

    assert(DeleteFileW(path));
    for (int late = 0; late < 2; ++late) {
        create_at_publish = late;
        if (!late) create_target(path);
        HRESULT conflict = write_png(path, png, NULL);
        char stored[sizeof marker + 1] = {0};
        DWORD count;
        HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        assert(file != INVALID_HANDLE_VALUE);
        assert(ReadFile(file, stored, sizeof stored, &count, NULL));
        assert(CloseHandle(file));
        assert(DeleteFileW(path));
        assert(FAILED(conflict) && count == sizeof marker && memcmp(stored, marker, sizeof marker) == 0);
    }
    IStream_Release(png);
}

static void tray_capture_test(void) {
    menu_fixture = selection_fade = fail_blit = TRUE;
    menu_clock = 1000;
    menu_choice = 0;
    SendMessageW(owner, TRAY_MSG, 0, WM_CONTEXTMENU);
    assert(phase == IDLE && !menu_timer_delay && !blits);

    menu_choice = CMD_CAPTURE;
    fail_menu_timer = TRUE;
    SendMessageW(owner, TRAY_MSG, 0, WM_CONTEXTMENU);
    assert(phase == IDLE && !blits);
    fail_menu_timer = FALSE;

    SendMessageW(owner, TRAY_MSG, 0, WM_CONTEXTMENU);
    assert(phase == WAITING_FOR_MENU && menu_timer_delay == TRAY_SELECTION_FADE_MS);
    assert(!sg_update_can_restart() && !blits);
    active_hotkey = HOTKEY_A;
    SendMessageW(owner, WM_HOTKEY, HOTKEY_A, 0);
    active_hotkey = 0;
    assert(phase == WAITING_FOR_MENU && !blits);
    menu_clock += TRAY_SELECTION_FADE_MS - 1;
    SendMessageW(owner, WM_TIMER, TRAY_CAPTURE_TIMER, 0);
    assert(phase == WAITING_FOR_MENU && menu_timer_delay == 1 && !blits);
    SendMessageW(owner, WM_DISPLAYCHANGE, 0, 0);
    assert(phase == IDLE && sg_update_can_restart());
    SendMessageW(owner, WM_TIMER, TRAY_CAPTURE_TIMER, 0);
    assert(!blits);

    SendMessageW(owner, TRAY_MSG, 0, WM_CONTEXTMENU);
    menu_clock++;
    SendMessageW(owner, WM_TIMER, TRAY_CAPTURE_TIMER, 0);
    assert(phase == WAITING_FOR_MENU && !blits); // A stale timer cannot complete the new request.
    menu_clock += TRAY_SELECTION_FADE_MS - 1;
    SendMessageW(owner, WM_TIMER, TRAY_CAPTURE_TIMER, 0);
    assert(phase == IDLE && blits == 1);
    SendMessageW(owner, WM_TIMER, TRAY_CAPTURE_TIMER, 0);
    assert(blits == 1); // One capture attempt despite a duplicate notification.

    selection_fade = FALSE;
    menu_timer_delay = 0;
    SendMessageW(owner, TRAY_MSG, 0, WM_CONTEXTMENU);
    MSG command;
    assert(phase == IDLE && !menu_timer_delay);
    assert(PeekMessageW(&command, owner, COMMAND_MSG, COMMAND_MSG, PM_REMOVE) && command.wParam == CMD_CAPTURE);
    DispatchMessageW(&command);
    assert(phase == IDLE && blits == 2);
    menu_fixture = fail_blit = FALSE;
}

static void hotkey_test(void) {
    MSG msg;
    while (PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {}
    phase = OUTPUT;
    assert(PostMessageW(owner, WM_HOTKEY, HOTKEY_A, 1));
    assert(PostMessageW(owner, WM_HOTKEY, HOTKEY_A, 2));
    assert(PostMessageW(owner, WM_APP + 99, 0, 0));
    idle();
    assert(phase == IDLE);
    // Enqueued without a sleep; wall-clock equality is irrelevant to this boundary.
    assert(PostMessageW(owner, WM_HOTKEY, HOTKEY_A, 3));
    assert(PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE));
    assert(msg.message == WM_HOTKEY && msg.lParam == 3);
    active_hotkey = HOTKEY_A;
    fail_blit = TRUE;  // Observe the attempt without activating visible overlays.
    DispatchMessageW(&msg);
    assert(blits > 0 && phase == IDLE);
    active_hotkey = 0;
    assert(!PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE));
    assert(PeekMessageW(&msg, owner, WM_APP + 99, WM_APP + 99, PM_REMOVE));
    blits = 0;
    tray_capture_test();

    phase = OUTPUT;
    for (int i = 0; i < 64; ++i) assert(PostMessageW(owner, WM_HOTKEY, HOTKEY_A, 0));
    idle();
    assert(phase == IDLE && !PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE));

    phase = OUTPUT;
    for (int i = 0; i < 70; ++i) assert(PostMessageW(owner, WM_HOTKEY, HOTKEY_A, 0));
    idle();
    assert(phase == DRAINING);
    assert(PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE));
    active_hotkey = HOTKEY_A;
    blits = 0;
    DispatchMessageW(&msg);
    assert(!blits);
    sg_after_dispatch();
    assert(phase == IDLE && !PeekMessageW(&msg, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE));
    active_hotkey = 0;
}

static HWND small_overlay(void) {
    phase = PREPARING;
    layout_invalid = preview_failed = FALSE;
    selection = (Rect){0};
    assert(freeze_desktop());
    Rect b = frames[0].bounds;
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CAPTURE_CLASS, L"", WS_POPUP,
                             b.left, b.top, 32, 32, NULL, NULL, instance, NULL);
    assert(w);
    surfaces[0].window = w;
    ShowWindow(w, SW_SHOWNOACTIVATE);
    assert(UpdateWindow(w) && !preview_failed && !layout_invalid);
    phase = SELECTING;
    dragging = TRUE;
    selection = (Rect){b.left + 1, b.top + 1, b.left + 8, b.top + 8};
    return w;
}

static void assert_shaded(uint32_t color, uint32_t original) {
    for (int shift = 0; shift < 24; shift += 8) {
        int expected = (int)((original >> shift) & 255u) * 158 / 255;
        int actual = (int)((color >> shift) & 255u);
        assert(abs(expected - actual) <= 1);
    }
}

// Exercise the real preview painter with deterministic frozen colors and
// monitor origins, without reading live desktop pixels.
static void selection_preview_test(void) {
    UiPalette saved_colors = ui_colors;
    ui_colors = ui_palette(FALSE, FALSE);
    assert(open_shade());
    enum { W = 13, H = 14 };
    for (size_t i = 0; i < 2; ++i) {
        HDC source = CreateCompatibleDC(NULL), target = CreateCompatibleDC(NULL);
        BITMAPINFO info = bitmap_info(W, H);
        uint32_t *original, *pixels;
        HBITMAP src = CreateDIBSection(source, &info, DIB_RGB_COLORS, (void **)&original, NULL, 0);
        HBITMAP dst = CreateDIBSection(target, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
        assert(src && dst && source && target);
        HGDIOBJ old_src = SelectObject(source, src), old_dst = SelectObject(target, dst);
        assert(old_src && old_dst);
        uint32_t frozen = i ? 0xfff4f4f4u : 0xff171717u;
        for (int j = 0; j < W * H; ++j) original[j] = frozen;
        Rect b = {i ? 0 : -W, -H, i ? W : 0, 0};
        frames[i] = (Frame){b, (unsigned char *)original};
        surfaces[i].dc = source;
        const RECT full = {0, 0, W, H};

        assert(!dragging && !base.bgra && draw_preview(target, &full, i) && GdiFlush());
        assert_shaded(pixels[0], frozen);
        // Reverse drag spans the seam and touches both monitor edges.
        selection = drag_rect(W, -2, -W, -H);
        dragging = TRUE;
        assert(draw_preview(target, &full, i) && GdiFlush());
        assert(GetPixel(target, 0, 0) == ui_colors.accent);
        assert(GetPixel(target, 6, 0) == ui_colors.accent);
        assert_shaded(pixels[W * (H - 1)], frozen);
        // A second row/column under the outline is unchanged, not another dash.
        assert((pixels[W + 6] & 0xffffffu) == (frozen & 0xffffffu));
        assert((pixels[5 * W + (i ? W - 2 : 1)] & 0xffffffu) == (frozen & 0xffffffu));
        assert((pixels[5 * W + (i ? 0 : W - 1)] & 0xffffffu) == (frozen & 0xffffffu));
        assert(GetPixel(target, i ? W - 1 : 0, 5) == ui_colors.accent);

        // Repaint only a dirty subrectangle as the active ROI moves. A pixel
        // leaving the selection is shaded once; a pixel entering it is restored.
        const RECT dirty = {1, 1, W - 1, H};
        selection = (Rect){b.left + 2, b.top + 3, b.left + 9, b.top + 9};
        assert(draw_preview(target, &dirty, i) && GdiFlush());
        assert_shaded(pixels[2 * W + 5], frozen);
        assert((pixels[5 * W + 5] & 0xffffffu) == (frozen & 0xffffffu));
        base = (Image){W, H, (unsigned char *)original};
        dragging = FALSE;
        adjust_mode = SEL_MOVE;
        adjust_area = (Rect){b.left + 2, b.top + 7, b.left + 9, b.bottom};
        assert(draw_preview(target, &dirty, i) && GdiFlush());
        assert_shaded(pixels[2 * W + 5], frozen);
        assert_shaded(pixels[5 * W + 5], frozen);
        assert((pixels[(H - 2) * W + 5] & 0xffffffu) == (frozen & 0xffffffu));
        adjust_mode = 0;
        base = (Image){0};
        dragging = TRUE;

        for (int side = 2; side <= 4; ++side) {
            selection = (Rect){b.left + 2, b.top + 2, b.left + 2 + side, b.top + 2 + side};
            assert(draw_preview(target, &full, i) && GdiFlush());
            assert((pixels[2 * W + 2] & 0xffffffu) == 0xffffffu);
            assert(!(pixels[2 * W + 3] & 0xffffffu));
        }
        for (int horizontal = 0; horizontal <= 1; ++horizontal) {
            selection = (Rect){b.left + 2, b.top + 2, b.left + 3 + horizontal, b.top + 4 - horizontal};
            assert(draw_preview(target, &full, i) && GdiFlush());
            assert((pixels[2 * W + 2] & 0xffffffu) == 0xffffffu);
            assert(!(pixels[2 * W + 2 + (horizontal ? 1 : W)] & 0xffffffu));
        }
        selection = (Rect){b.left + 2, b.top + 2, b.left + 3, b.top + 3};
        assert(draw_preview(target, &full, i) && GdiFlush());
        assert((pixels[2 * W + 2] & 0xffffffu) == (i ? 0u : 0xffffffu));
        for (int j = 0; j < W * H; ++j) assert(original[j] == frozen);
        dragging = FALSE;
        selection = (Rect){0};
        frames[i] = (Frame){0};
        surfaces[i].dc = NULL;
        SelectObject(target, old_dst);
        SelectObject(source, old_src);
        DeleteObject(dst);
        DeleteObject(src);
        DeleteDC(target);
        DeleteDC(source);
    }
    canvas_close(&shade);
    ui_colors = saved_colors;
}

static void sample_hint(Rect screen) {
    RECT box = {escape_hint.left - screen.left, escape_hint.top - screen.top,
                escape_hint.right - screen.left, escape_hint.bottom - screen.top};
    assert(box.right > box.left && box.bottom > box.top);
    hint_sample = (POINT){box.left + 6, (box.top + box.bottom) / 2};
    // Ignore rounded edges and the contrasting border in high-contrast mode.
    hint_label = box;
    InflateRect(&hint_label, -12, -4);
}

static void preview_frame_test(void) {
    // Exercise real WM_PAINT with a known frozen monitor, not a live capture.
    enum { W = 640, H = 400 };
    const uint32_t frozen = 0xffd0e0f0u;
    assert(open_shade() && open_preview(W, H));
    HDC source = CreateCompatibleDC(NULL);
    BITMAPINFO info = bitmap_info(W, H);
    void *bits;
    HBITMAP dib = CreateDIBSection(source, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    assert(source && dib);
    HGDIOBJ previous = SelectObject(source, dib);
    assert(previous);
    uint32_t *pixels = bits;
    for (int j = 0; j < W * H; ++j) pixels[j] = frozen;
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CAPTURE_CLASS, L"", WS_POPUP,
                             0, 0, W, H, NULL, NULL, instance, NULL);
    assert(w);
    POINT origin = {0};
    assert(ClientToScreen(w, &origin));
    Rect screen = {origin.x, origin.y, origin.x + W, origin.y + H};
    layout.count = 1;
    desktop_bounds = screen;
    wide_desktop = layout_invalid = preview_failed = FALSE;
    frames[0] = (Frame){screen, bits};
    surfaces[0] = (Surface){.dc = source, .bitmap = dib, .previous = previous, .window = w};
    phase = SELECTING;
    dragging = TRUE;
    anchor = (POINT){screen.left + 350, screen.top + 160};
    ShowWindow(w, SW_SHOWNOACTIVATE);
    assert(update_selection(w, MAKELPARAM(530, 260)));
    assert(!rect_empty(escape_hint));

    observe_preview = w;
    sample_hint(screen);
    inside_sample = (POINT){450, 200};
    outside_sample = (POINT){250, 200};
    assert(UpdateWindow(w) && !preview_failed);
    assert(present_blits == 1 && !present_dibs && !window_shades);
    assert(presented_hint == ui_colors.hint && presented_text);
    const COLORREF original = RGB(0xd0, 0xe0, 0xf0);
    assert(presented_inside == original);
    assert_shaded(presented_outside, original);

    // Reverse the drag across the anchor. Both old/new selection and hint must
    // be invalidated, even though the old hint no longer belongs to the ROI.
    old_hint_sample = hint_sample;
    assert(update_selection(w, MAKELPARAM(60, 260)));
    sample_hint(screen);
    inside_sample = (POINT){250, 200};
    outside_sample = (POINT){450, 200};
    HRGN dirty = CreateRectRgn(0, 0, 0, 0);
    assert(dirty && GetUpdateRgn(w, dirty, FALSE) != ERROR);
    assert(PtInRegion(dirty, old_hint_sample.x, old_hint_sample.y) && PtInRegion(dirty, hint_sample.x, hint_sample.y));
    assert(PtInRegion(dirty, 450, 200) && PtInRegion(dirty, 250, 200));
    DeleteObject(dirty);

    // The fallback must present that same composed frame without an unshaded
    // window paint in between.
    force_present_fallback = TRUE;
    assert(UpdateWindow(w) && !preview_failed);
    assert(present_blits == 2 && present_dibs == 1 && !window_shades);
    assert(presented_hint == ui_colors.hint && presented_text && presented_inside == original);
    assert_shaded(presented_old_hint, original);
    assert_shaded(presented_outside, original);
    force_present_fallback = FALSE;
    observe_preview = NULL;

    Image cut = {0};
    assert(crop_frozen(selection, frames, layout.count, &cut) == CROP_OK);
    assert(cut.width == 290 && cut.height == 100);
    for (size_t j = 0; j < image_bytes(cut.width, cut.height) / 4; ++j)
        assert(((uint32_t *)cut.bgra)[j] == frozen);
    free(cut.bgra);
    cancel_capture();
    assert(phase == IDLE && !IsWindow(w) && layout.count == 0 && rect_empty(escape_hint) && !preview.dc);
}

static void preview_test(void) {
    recent = (Image){1, 1, malloc(4)};
    assert(recent.bgra);
    unsigned char *previous = recent.bgra;

    // A failed first paint must not arm selection.
    fail_preview = TRUE;
    start_capture();
    assert(phase == IDLE && layout.count == 0 && recent.bgra == previous && !copies && !shade.dc && !preview.dc);
    fail_preview = FALSE;

    HWND overlay = small_overlay();
    RECT dirty = {0, 0, 10, 10};
    fail_blit = fail_dib = TRUE;
    assert(InvalidateRect(overlay, &dirty, FALSE));
    UpdateWindow(overlay);
    assert(preview_failed && IsWindow(overlay));
    finish_capture();  // Simulate release before the posted wake is delivered.
    assert(phase == IDLE && !IsWindow(overlay) && recent.bgra == previous && !copies);
    fail_blit = fail_dib = FALSE;

    overlay = small_overlay();
    close_during_blit = overlay;
    assert(InvalidateRect(overlay, &dirty, FALSE));
    UpdateWindow(overlay);
    assert(!close_during_blit && layout_invalid && !preview_failed && IsWindow(overlay));
    sg_after_dispatch();
    assert(phase == IDLE && !IsWindow(overlay) && recent.bgra == previous && !copies);
}

static void replace_test(void) {
    const uint32_t mod = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
    const uint32_t first = (mod << 8) | VK_F21, second = (mod << 8) | VK_F22;
    const int blocker = 21;
    assert(sg_set_hotkey(first) == 0 && sg_hotkey() == first && decode_hotkey(persisted) == first);
    int old_id = active_hotkey;
    assert(sg_set_hotkey(VK_F6) == 3 && sg_hotkey() == first && active_hotkey == old_id);
    assert(RegisterHotKey(owner, blocker, mod | MOD_NOREPEAT, VK_F22));
    assert(sg_set_hotkey(second) == 1 && sg_hotkey() == first && active_hotkey == old_id);
    assert(decode_hotkey(persisted) == first && UnregisterHotKey(owner, blocker));
    persist_succeeds = FALSE;
    assert(sg_set_hotkey(second) == 2 && sg_hotkey() == first && active_hotkey == old_id);
    assert(decode_hotkey(persisted) == first);
    persist_succeeds = TRUE;
    assert(sg_set_hotkey(second) == 0 && sg_hotkey() == second && active_hotkey != old_id);
    assert(decode_hotkey(persisted) == second);
    // The previous combination is genuinely available again.
    assert(RegisterHotKey(owner, blocker, mod | MOD_NOREPEAT, VK_F21));
    assert(UnregisterHotKey(owner, blocker));
}

static void verify_export_pixels(const Image *image) {
    IStream *png = NULL;
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    size_t bytes = image_bytes(image->width, image->height);
    BYTE *pixels = malloc(bytes);
    assert(pixels && encode_png(image, &png) == S_OK);
    assert(SUCCEEDED(IStream_Seek(png, (LARGE_INTEGER){.QuadPart = 0}, STREAM_SEEK_SET, NULL)));
    assert(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory) == S_OK);
    assert(IWICImagingFactory_CreateDecoderFromStream(factory, png, NULL,
        WICDecodeMetadataCacheOnLoad, &decoder) == S_OK);
    assert(IWICBitmapDecoder_GetFrame(decoder, 0, &frame) == S_OK);
    UINT w, h;
    assert(IWICBitmapFrameDecode_GetSize(frame, &w, &h) == S_OK &&
           w == (UINT)image->width && h == (UINT)image->height);
    assert(IWICImagingFactory_CreateFormatConverter(factory, &converter) == S_OK);
    assert(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom) == S_OK);
    assert(IWICFormatConverter_CopyPixels(converter, NULL, w * 4, (UINT)bytes, pixels) == S_OK);
    assert(!memcmp(pixels, image->bgra, bytes));
    IWICFormatConverter_Release(converter);
    IWICBitmapFrameDecode_Release(frame);
    IWICBitmapDecoder_Release(decoder);
    IWICImagingFactory_Release(factory);
    IStream_Release(png);
    free(pixels);

    HGLOBAL dib = clipboard_dib(image);
    assert(dib);
    const BITMAPV5HEADER *header = GlobalLock(dib);
    assert(header && header->bV5Width == (LONG)w && header->bV5Height == (LONG)h &&
        header->bV5AlphaMask == 0xff000000u);
    const BYTE *dib_pixels = (const BYTE *)(header + 1);
    for (UINT y = 0; y < h; ++y)
        assert(!memcmp(dib_pixels + (h - 1 - y) * w * 4, image->bgra + y * w * 4, w * 4));
    GlobalUnlock(dib);
    GlobalFree(dib);
}

// Leaf tokens are 0xRRGGBB; UiPalette stores COLORREF. Assert the exact official
// token each surface comes from instead of a hand-written color.
#define TOKEN_RGB(token) RGB((token) >> 16 & 255, (token) >> 8 & 255, (token) & 255)

static void theme_test(void) {
    const UiPalette light = ui_palette(FALSE, FALSE), dark = ui_palette(TRUE, FALSE);
    const UiPalette hc_light = ui_palette(FALSE, TRUE), hc_dark = ui_palette(TRUE, TRUE);
    // One official Pine Paper source: the toolbar paints the popover layer, so each
    // mode's surface is exactly Leaf's popover token; a private palette cannot match.
    assert(light.surface == TOKEN_RGB(SG_THEME_LIGHT_POPOVER));
    assert(dark.surface == TOKEN_RGB(SG_THEME_DARK_POPOVER));
    assert(light.surface != dark.surface && light.ink != dark.ink);
    assert(light.card_edge != light.edge && dark.card_edge != dark.edge);
    assert(light.sidebar != light.surface && dark.sidebar != dark.surface);
    // The settings window uses the official background layer in both modes.
    const SettingsPalette settings_light = ui_settings_palette(FALSE);
    const SettingsPalette settings_dark = ui_settings_palette(TRUE);
    assert(settings_light.surface == TOKEN_RGB(SG_THEME_LIGHT_BACKGROUND));
    assert(settings_dark.surface == TOKEN_RGB(SG_THEME_DARK_BACKGROUND));
    assert(GetRValue(settings_light.surface) >= GetGValue(settings_light.surface) &&
        GetGValue(settings_light.surface) >= GetBValue(settings_light.surface) &&
        GetBValue(settings_light.surface) < GetRValue(settings_light.surface));
    assert(settings_dark.surface != dark.surface);
    assert(settings_light.surface != settings_dark.surface);
    assert(GetGValue(light.accent) > GetRValue(light.accent) &&
        GetGValue(light.accent) > GetBValue(light.accent));
    assert(GetGValue(dark.accent) > GetRValue(dark.accent) &&
        GetGValue(dark.accent) > GetBValue(dark.accent));
    assert(light.accent != dark.accent && light.active != dark.active);
    assert(hc_light.surface == GetSysColor(COLOR_WINDOW) && hc_dark.surface == hc_light.surface);
    assert(hc_dark.ink == GetSysColor(COLOR_WINDOWTEXT) && hc_dark.active == GetSysColor(COLOR_HIGHLIGHT));
    assert(hc_dark.active_ink == GetSysColor(COLOR_HIGHLIGHTTEXT) && hc_dark.accent == hc_light.accent);
    UiFace hc_plain = ui_primary_face(&hc_dark, false), hc_pressed = ui_primary_face(&hc_dark, true);
    assert(hc_plain.fill == GetSysColor(COLOR_WINDOW) && hc_plain.ink == GetSysColor(COLOR_WINDOWTEXT));
    assert(hc_pressed.fill == GetSysColor(COLOR_HIGHLIGHT) && hc_pressed.ink == GetSysColor(COLOR_HIGHLIGHTTEXT));
    UiFace acc = ui_accent_face(&light, false), acc_p = ui_accent_face(&light, true);
    assert(acc.fill == light.accent && acc.ink == light.accent_ink && acc_p.fill == light.accent_pressed);
    assert(palette[0] == RGB(233, 74, 68) && palette[1] == RGB(28, 113, 208));
}

static void render_test(void) {
    unsigned char raw[32 * 24 * 4] = {0};
    raw[3] = 255; // An opaque black source pixel must stay opaque.
    Image frozen = {32, 24, raw};
    Canvas target = {0};
    History marks = {0};
    Mark point = {.tool = PEN, .color = RGB(233, 74, 68), .width = 3};
    assert(canvas_open(&target, &frozen));
    assert(mark_point(&point, 8, 5) && history_add(&marks, &point));
    unsigned char *ink = target.image.bgra + (5 * 32 + 8) * 4;
    assert(canvas_render(&target, &frozen, &marks, NULL, (EditPoint){0}));
    assert(!memcmp(ink, (unsigned char[]){68, 74, 233, 255}, 4));
    assert(target.image.bgra[3] == 255 && target.image.bgra[7] == 0);
    assert(history_undo(&marks) && canvas_render(&target, &frozen, &marks, NULL, (EditPoint){0}));
    assert(!memcmp(ink, (unsigned char[]){0, 0, 0, 0}, 4));
    assert(history_redo(&marks) && canvas_render(&target, &frozen, &marks, NULL, (EditPoint){0}) && ink[3] == 255);
    Mark text = {.tool = TEXT, .color = RGB(28, 113, 208), .width = 12, .x = 3, .y = 8, .text = L"拾光"};
    assert(canvas_render(&target, &frozen, &marks, &text, (EditPoint){0}));
    size_t text_pixels = 0;
    for (size_t i = 0; i < sizeof raw; i += 4)
        if (!memcmp(target.image.bgra + i, (unsigned char[]){208, 113, 28, 255}, 4)) ++text_pixels;
    assert(text_pixels > 0);
    verify_export_pixels(&target.image);
    history_clear(&marks);
    canvas_close(&target);
}

static void release_into_editor(void) {
    start_capture();
    assert(phase == SELECTING && layout.count != 0);
    Rect b = frames[0].bounds;
    selection = (Rect){b.left + 2, b.top + 2, b.left + 72, b.top + 56};
    dragging = TRUE;
    invalidate_selection(selection);
    finish_capture();
    assert(phase == EDITING && !dragging && !GetCapture() && toolbar.window);
    assert(base.width == 70 && base.height == 54 && canvas.image.bgra);
}

static void assert_antialiased_arrow(const uint32_t *pixels, int side, COLORREF face, COLORREF ink) {
    assert(GdiFlush());
    int coverage = 0, partial = 0;
    for (int y = side / 6; y < side - side / 6; ++y)
        for (int x = side / 6; x < side - side / 6; ++x) {
            uint32_t px = pixels[y * side + x];
            COLORREF color = RGB(px >> 16, px >> 8, px);
            if (color != face) {
                ++coverage;
                if (color != ink) ++partial;
            }
        }
    assert(coverage > 30 && partial > 16);
}

static void toolbar_glyph_test(void) {
    const UiPalette saved = ui_colors;
    ui_colors = ui_palette(FALSE, FALSE);
    HRSRC notice = FindResourceW(instance, MAKEINTRESOURCEW(102), RT_RCDATA);
    assert(notice && SizeofResource(instance, notice) > 1000);
    // The whole 40 DIP grid cell is the Win32 hit target and the owner-draw button.
    {
        int bar_dpi = (int)GetDpiForWindow(toolbar.window);
        if (!bar_dpi) bar_dpi = 96;
        RECT bar, arrow;
        assert(GetWindowRect(toolbar.window, &bar));
        assert(GetWindowRect(toolbar.buttons[ACT_ARROW], &arrow));
        assert(bar_dock.cell == MulDiv(40, bar_dpi, 96));
        // One DIP of card edge stays outside each button, so the outline survives while the
        // remaining cell is clickable; the painted block inside is smaller than both.
        int edge = MulDiv(1, bar_dpi, 96);
        assert(bar_dock.cell - 2 * edge >= MulDiv(36, bar_dpi, 96));
        assert(arrow.right - arrow.left == bar_dock.cell - 2 * edge);
        assert(arrow.bottom - arrow.top == bar_dock.cell - 2 * edge);
        assert(bar.right - bar.left == bar_dock.cols * bar_dock.cell);
    }
    // Actual button sizes at 100%, 150%, and 200%: the cell itself, no inner padding.
    const int button_sizes[] = {40, 60, 80};
    for (int size = 0; size < (int)ARRAYSIZE(button_sizes); ++size) {
        int side = button_sizes[size], dpi = 96 + size * 48;
        HDC dc = CreateCompatibleDC(NULL);
        uint32_t *pixels;
        BITMAPINFO info = bitmap_info(side, side);
        HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
        assert(dc && dib);
        HGDIOBJ previous = SelectObject(dc, dib);
        DRAWITEMSTRUCT item = {.CtlType = ODT_BUTTON, .CtlID = ACT_ARROW + 1, .hDC = dc,
                               .rcItem = {0, 0, side, side}};
        // WM_DRAWITEM uses this HWND's real DPI; only the direct path can select a DPI explicitly.
        int window_dpi = (int)GetDpiForWindow(toolbar.window);
        int sample = window_dpi < 120 ? 0 : window_dpi < 168 ? 1 : 2;
        if (size == sample) {
            assert(SendMessageW(toolbar.window, WM_DRAWITEM, ACT_ARROW + 1, (LPARAM)&item));
            assert_antialiased_arrow(pixels, side, ui_colors.surface, ui_colors.ink);
            for (int id = ACT_CANCEL; id <= ACT_COPY; ++id) {
                item.CtlID = id + 1;
                assert(SendMessageW(toolbar.window, WM_DRAWITEM, item.CtlID, (LPARAM)&item));
                COLORREF ink = id == ACT_CANCEL ? ui_colors.danger : ui_colors.confirm;
                int colored = 0;
                for (int y = 0; y < side; ++y)
                    for (int x = 0; x < side; ++x)
                        if (GetPixel(dc, x, y) == ink) ++colored;
                assert(colored > 0 && GetPixel(dc, 3, side / 2) == ui_colors.surface);
            }
            // Focus is a 1 DIP AA ring hugging the state block, not a dotted outer rectangle.
            item.CtlID = ACT_ARROW + 1;
            item.itemState = ODS_FOCUS;
            assert(FillRect(dc, &item.rcItem, GetStockObject(WHITE_BRUSH)));
            assert(SendMessageW(toolbar.window, WM_DRAWITEM, ACT_ARROW + 1, (LPARAM)&item));
            int ring = editor_state_inset(side, window_dpi, FALSE) + 1;
            assert(GetPixel(dc, ring, side / 2) == ui_colors.focus);
            assert(GetPixel(dc, ring + 2, side / 2) == ui_colors.surface);
            item.itemState = 0;
        }
        assert(FillRect(dc, &item.rcItem, GetStockObject(WHITE_BRUSH)));
        glyph_pen_calls = glyph_blits = glyph_paths = 0;
        aa_glyph(dc, item.rcItem, dpi, ACT_ARROW, &toolbar, RGB(0, 0, 0), RGB(255, 255, 255));
        assert(glyph_pen_calls == 1 && glyph_blits == 1);
        assert_antialiased_arrow(pixels, side, RGB(255, 255, 255), RGB(0, 0, 0));

        Rect button = {0, 0, side, side};
        GlyphLayout plain = editor_glyph_layout(button, dpi, 0);
        GlyphLayout with_badge = editor_glyph_layout(button, dpi, 1);
        assert(same_rect(plain.icon, with_badge.icon));
        assert(with_badge.badge.top > side / 2 && with_badge.badge.left >= with_badge.icon.right);
        Panel glyph_panel = toolbar;
        for (int shape = 0; shape < SHAPES; ++shape) {
            int main[88] = {0}, popup[88] = {0}, badge_pixels = 0;
            glyph_panel.shape = (Tool)shape;
            for (int menu = 0; menu <= 1; ++menu) {
                Rect icon = menu ? with_badge.icon : plain.icon;
                assert(FillRect(dc, &item.rcItem, GetStockObject(WHITE_BRUSH)));
                glyph_pen_calls = glyph_blits = glyph_paths = 0;
                aa_glyph(dc, item.rcItem, dpi, menu ? ACT_SHAPES : ACT_RECTANGLE + shape,
                         &glyph_panel, RGB(0, 0, 0), RGB(255, 255, 255));
                assert(glyph_pen_calls == 1 && glyph_blits == 1 + menu &&
                       "compare supersampled shape tiles, not the direct-draw fallback");
                assert(GdiFlush());
                for (int y = 0; y < side; ++y)
                    for (int x = 0; x < side; ++x)
                        if ((pixels[y * side + x] & 0xffffffu) != 0xffffffu) {
                            if (x >= icon.left && x < icon.right && y >= icon.top && y < icon.bottom)
                                ++(menu ? main : popup)[x - icon.left];
                            else if (menu && x >= with_badge.badge.left && x < with_badge.badge.right &&
                                     y >= with_badge.badge.top && y < with_badge.badge.bottom)
                                ++badge_pixels;
                            else assert(!"glyph paints outside its tile");
                        }
            }
            assert(!memcmp(main, popup, sizeof main) && "shape menu and popup must draw the same glyph size");
            assert(badge_pixels > 0 && "menu caret must not overlap the shape");
        }

        glyph_panel.color = 1;
        assert(FillRect(dc, &item.rcItem, GetStockObject(WHITE_BRUSH)));
        aa_glyph(dc, item.rcItem, dpi, ACT_COLOR, &glyph_panel, RGB(0, 0, 0), RGB(255, 255, 255));
        assert(GdiFlush());
        int color_x = (with_badge.icon.left + with_badge.icon.right) / 2;
        assert(GetPixel(dc, color_x, side / 2) == palette[glyph_panel.color]);
        int first_y = side, last_y = -1;
        BOOL halo = FALSE;
        for (int y = 0; y < side; ++y) {
            COLORREF pixel = GetPixel(dc, color_x, y);
            if (pixel != RGB(255, 255, 255)) {
                if (y < first_y) first_y = y;
                if (y > last_y) last_y = y;
                if (pixel != palette[glyph_panel.color] && GetBValue(pixel) > 160 && GetRValue(pixel) > 150)
                    halo = TRUE;
            }
        }
        int diameter = first_y <= last_y ? last_y - first_y + 1 : 0;
        int expected = MulDiv(17, dpi, 96);
        assert(diameter >= expected - 2 && diameter <= expected + 3);
        assert(halo && "swatch must retain a subtle outer halo ring");

        // Neither a failed allocation nor a failed primitive may blit the tile.
        DWORD objects = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        for (int n = 0; n < 8; ++n) {
            assert(FillRect(dc, &item.rcItem, GetStockObject(WHITE_BRUSH)));
            fail_glyph_path = n % 2;
            fail_glyph_pen = !fail_glyph_path;
            glyph_pen_calls = glyph_blits = glyph_paths = 0;
            aa_glyph(dc, item.rcItem, dpi, ACT_ARROW, &toolbar, RGB(0, 0, 0), RGB(255, 255, 255));
            assert(glyph_pen_calls == 2 && glyph_blits == 0);
            assert(GdiFlush());
            int direct = 0;
            for (int y = side / 2 - 1; y <= side / 2 + 1; ++y)
                for (int x = side / 2 - 1; x <= side / 2 + 1; ++x)
                    if (!(pixels[y * side + x] & 0xffffffu)) ++direct;
            assert(direct > 0);
        }
        assert(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == objects);
        fail_glyph_pen = fail_glyph_path = FALSE;
        SelectObject(dc, previous);
        DeleteObject(dib);
        DeleteDC(dc);
    }
    ui_colors = saved;
}

static void send_edit_mouse(HWND w, UINT msg, POINT at) {
    assert(!wide_desktop && ScreenToClient(w, &at));
    SendMessageW(w, msg, msg == WM_LBUTTONUP ? 0 : MK_LBUTTON, MAKELPARAM(at.x, at.y));
}

static void adjustment_test(void) {
    release_into_editor();
    Rect original = selection;
    HWND w = surfaces[0].window, bar = toolbar.window;
    unsigned char *previous_recent = recent.bgra;
    int previous_copies = copies;
    POINT edge = {original.right - 1, original.bottom - 1};
    POINT smaller = {edge.x - 40, edge.y - 12};
    RECT first_bar;
    assert(GetWindowRect(bar, &first_bar));
    Mark point = {.tool = PEN, .color = palette[0], .width = 3};
    assert(mark_point(&point, 60, 20) && history_add(&history, &point));
    Mark redo = {.tool = RECTANGLE, .color = palette[1], .width = 3, .end_x = 10, .end_y = 10};
    assert(history_add(&history, &redo) && history_undo(&history));
    edit_changed();
    assert(flush_overlays());
    tool = TEXT;
    start_mark(w, (POINT){original.left + 12, original.top + 16});
    HWND field = text_input;
    assert(field && SetWindowTextW(field, L"保留输入"));

    // A failed allocation leaves the original crop, edit, and redo states intact.
    unsigned char *original_pixels = base.bgra;
    HDC original_canvas = canvas.dc;
    if (wide_desktop) assert(start_adjustment(w, SEL_E | SEL_S, edge));
    else send_edit_mouse(w, WM_LBUTTONDOWN, edge);
    assert(adjust_mode == (SEL_E | SEL_S) && !drawing);
    if (wide_desktop) update_adjustment(smaller);
    else send_edit_mouse(w, WM_MOUSEMOVE, smaller);
    assert(bar_dock.bounds.top != first_bar.top && toolbar.window == bar);
    fail_adjust_canvas = TRUE;
    if (wide_desktop) finish_adjustment(w, TRUE);
    else send_edit_mouse(w, WM_LBUTTONUP, smaller);
    fail_adjust_canvas = FALSE;
    assert(failed_canvas_dc && GetObjectType(failed_canvas_dc) == 0);
    assert(same_rect(selection, original) && base.bgra == original_pixels && canvas.dc == original_canvas);
    assert(bar_dock.bounds.top == first_bar.top && recent.bgra == previous_recent && copies == previous_copies);
    assert(text_input == field && !adjust_mode && !drawing && history.used == 1 && history.total == 2);

    assert(start_adjustment(w, SEL_E | SEL_S, edge));
    update_adjustment((POINT){edge.x - 40, edge.y - 12});
    finish_adjustment(w, TRUE);
    assert(base.width == 30 && history.used == 1 && history.total == 2);
    assert(history.marks[0].points[0].x == 60 && text_input == field);
    WCHAR text[16];
    assert(GetWindowTextW(field, text, ARRAYSIZE(text)) == 4 && !wcscmp(text, L"保留输入"));

    POINT inside = {selection.left + 16, selection.top + 21};
    adjust_alt = TRUE;
    ime_composing = TRUE;
    if (wide_desktop) assert(!start_adjustment(w, SEL_MOVE, inside));
    else send_edit_mouse(field, WM_LBUTTONDOWN, inside);
    assert(!adjust_mode && text_input == field);
    ime_composing = FALSE;
    if (wide_desktop) assert(start_adjustment(w, SEL_MOVE, inside));
    else send_edit_mouse(field, WM_LBUTTONDOWN, inside);
    adjust_alt = FALSE; // Drag mode is latched even if Alt is released early.
    assert(adjust_mode == SEL_MOVE && !drawing && text_input == field);
    POINT moved = {inside.x + 50, inside.y};
    if (wide_desktop) {
        update_adjustment(moved);
        finish_adjustment(w, TRUE);
    } else send_edit_mouse(w, WM_LBUTTONUP, moved);
    assert(base.width == 30 && selection.left == original.left + 50);
    unsigned char *ink = canvas.image.bgra + (20 * base.width + 10) * 4;
    assert(!memcmp(ink, (unsigned char[]){68, 74, 233, 255}, 4));
    assert(history_redo(&history) && history_undo(&history) && history.total == 2);

    assert(start_adjustment(w, SEL_MOVE, (POINT){selection.left + 10, selection.top + 20}));
    Rect before_cancel = selection;
    update_adjustment((POINT){original.left + 20, original.top + 20});
    SendMessageW(w, WM_CANCELMODE, 0, 0);
    assert(!adjust_mode && same_rect(selection, before_cancel) && text_input == field);

    struct { HWND target; UINT msg; WPARAM key; } escapes[] = {
        {owner, WM_HOTKEY, HOTKEY_CANCEL}, {w, WM_KEYDOWN, VK_ESCAPE},
        {field, WM_KEYDOWN, VK_ESCAPE}, {field, WM_SYSKEYDOWN, VK_ESCAPE},
        {toolbar.buttons[ACT_PEN], WM_KEYDOWN, VK_ESCAPE}
    };
    // Exercise WM_HOTKEY dispatch without acquiring the machine's Escape key.
    BOOL originally_registered = escape_registered;
    escape_registered = TRUE;
    for (size_t i = 0; i < ARRAYSIZE(escapes); ++i) {
        assert(start_adjustment(w, SEL_MOVE, (POINT){selection.left + 10, selection.top + 20}));
        update_adjustment((POINT){original.left + 20, original.top + 20});
        assert(!same_rect(adjust_area, before_cancel));
        SendMessageW(escapes[i].target, escapes[i].msg, escapes[i].key, 0);
        assert(phase == EDITING && !adjust_mode && !GetCapture());
        assert(same_rect(selection, before_cancel) && text_input == field);
        assert(history.used == 1 && history.total == 2);
        if (escapes[i].msg != WM_HOTKEY) {
            SendMessageW(escapes[i].target, escapes[i].msg, VK_ESCAPE, 1L << 30);
            SendMessageW(escapes[i].target, escapes[i].msg == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR, 27, 0);
            assert(phase == EDITING && text_input == field);
        }
    }
    escape_registered = originally_registered;
    SendMessageW(field, WM_KEYDOWN, VK_ESCAPE, 0);
    assert(phase == IDLE && recent.bgra == previous_recent && copies == previous_copies);
}

// Modifiers are written to this thread's key state only: no synthetic input, no
// system or global-hotkey change, and the original state is restored once.
static unsigned char keyboard_state_backup[256];
static BOOL keyboard_state_saved;

static void set_modifiers(BOOL ctrl, BOOL shift) {
    unsigned char keys[256] = {0}; // A bare key must be exactly bare.
    if (!keyboard_state_saved) {
        assert(GetKeyboardState(keyboard_state_backup));
        keyboard_state_saved = TRUE;
    }
    keys[VK_CONTROL] = keys[VK_LCONTROL] = ctrl ? 0x80 : 0;
    keys[VK_SHIFT] = keys[VK_LSHIFT] = shift ? 0x80 : 0;
    assert(SetKeyboardState(keys));
}

static void undo_shortcut_test(void) {
    release_into_editor();
    HWND w = surfaces[0].window;
    HWND undo = toolbar.buttons[ACT_UNDO], redo = toolbar.buttons[ACT_REDO];
    size_t bytes = image_bytes(base.width, base.height);
    assert(phase == EDITING && !history.used && !IsWindowEnabled(undo) && !IsWindowEnabled(redo));
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(phase == EDITING && !history.used && !IsWindowEnabled(undo) && !IsWindowEnabled(redo));

    // Two committed marks make both dispatch paths provable.
    Mark pen = {.tool = PEN, .color = palette[0], .width = 3};
    Mark box = {.tool = RECTANGLE, .color = palette[1], .width = 3,
                .x = 40, .y = 12, .end_x = 62, .end_y = 30};
    assert(mark_point(&pen, 10, 10) && history_add(&history, &pen) && history_add(&history, &box));
    edit_changed();
    sync_tools();
    assert(history.used == 2 && IsWindowEnabled(undo) && !IsWindowEnabled(redo));
    assert(flush_overlays() && memcmp(canvas.image.bgra, base.bgra, bytes));

    // Bare Z, auto-repeat and a second modifier stay inert on a live history.
    set_modifiers(FALSE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 1L << 30);
    set_modifiers(TRUE, TRUE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(history.used == 2 && IsWindowEnabled(undo) && !IsWindowEnabled(redo));

    // The canvas chord undoes exactly the last mark.
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(phase == EDITING && history.used == 1 && history.total == 2);
    assert(IsWindowEnabled(undo) && IsWindowEnabled(redo));

    // A focused toolbar button forwards the same chord; SendMessage proves the
    // routing, not a real focus. Now both marks are undone and the render is back
    // to the frozen crop.
    set_modifiers(TRUE, FALSE);
    SendMessageW(toolbar.buttons[ACT_PEN], WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(phase == EDITING && !history.used && history.total == 2);
    assert(!IsWindowEnabled(undo) && IsWindowEnabled(redo));
    assert(flush_overlays() && !memcmp(canvas.image.bgra, base.bgra, bytes));

    // The protection checks need a mark that the shortcut could really undo.
    Mark again = {.tool = RECTANGLE, .color = palette[0], .width = 3,
                  .x = 8, .y = 8, .end_x = 30, .end_y = 26};
    assert(history_add(&history, &again));
    edit_changed();
    sync_tools();
    assert(history.used == 1 && IsWindowEnabled(undo));

    // Text entry keeps the canvas history and the field, IME composition included.
    tool = TEXT;
    start_mark(w, (POINT){selection.left + 12, selection.top + 16});
    HWND field = text_input;
    WCHAR kept[16];
    assert(field && SetWindowTextW(field, L"保留输入"));

    // Plain text plus a non-empty history, before any composition: the canvas chord
    // must leave the field, its content and the history alone.
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(text_input == field && history.used == 1 && IsWindowEnabled(undo));
    assert(GetWindowTextW(field, kept, ARRAYSIZE(kept)) == 4);

    SendMessageW(field, WM_IME_STARTCOMPOSITION, 0, 0);
    assert(ime_composing);
    set_modifiers(TRUE, FALSE);
    SendMessageW(field, WM_KEYDOWN, 'Z', 0);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    SendMessageW(field, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(!ime_composing && phase == EDITING && text_input == field);
    assert(history.used == 1 && IsWindowEnabled(undo));
    assert(GetWindowTextW(field, kept, ARRAYSIZE(kept)) == 4 && !wcscmp(kept, L"保留输入"));
    assert(SetWindowTextW(field, L"") && !GetWindowTextLengthW(field));
    assert(commit_text() && !text_input && history.used == 1);

    // A live drag keeps both the draft and the history.
    tool = PEN;
    start_mark(w, (POINT){selection.left + 20, selection.top + 20});
    Mark staged = draft;
    assert(drawing && GetCapture() == w);
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(drawing && history.used == 1 && !memcmp(&draft, &staged, sizeof staged));
    discard_draft();
    assert(ReleaseCapture() && !drawing && !GetCapture());

    // Resizing the selection keeps its latched rectangle and the history.
    assert(start_adjustment(w, SEL_MOVE, (POINT){selection.left + 30, selection.top + 24}));
    Rect staged_area = adjust_area, staged_selection = selection;
    set_modifiers(TRUE, FALSE);
    SendMessageW(w, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(adjust_mode == SEL_MOVE && same_rect(adjust_area, staged_area));
    assert(same_rect(selection, staged_selection) && history.used == 1);
    SendMessageW(w, WM_CANCELMODE, 0, 0);
    assert(!adjust_mode && !GetCapture() && history.used == 1);

    // Ctrl+S on a focused button still reaches the save dialog exactly once, and a
    // cancelled save keeps the edit, the history and the buttons.
    unsigned saves = save_dialog_calls;
    save_result = S_FALSE;
    set_modifiers(TRUE, FALSE);
    SendMessageW(toolbar.buttons[ACT_SAVE], WM_KEYDOWN, 'S', 0);
    set_modifiers(FALSE, FALSE);
    save_result = S_OK;
    assert(save_dialog_calls == saves + 1);
    assert(phase == EDITING && IsWindowVisible(toolbar.window) && history.used == 1 && IsWindowEnabled(undo));

    assert(SetKeyboardState(keyboard_state_backup));
    keyboard_state_saved = FALSE;
    SendMessageW(w, WM_KEYDOWN, VK_ESCAPE, 0);
    assert(phase == IDLE && !history.used);
}

static void narrow_edit_test(void) {
    release_into_editor();
    HWND w = surfaces[0].window;
    POINT edge = {selection.right - 1, selection.top + 18};
    assert(start_adjustment(w, SEL_E, edge));
    update_adjustment((POINT){edge.x - 65, edge.y});
    finish_adjustment(w, TRUE);
    assert(base.width == 5 && phase == EDITING);
    if (!wide_desktop) {
        POINT mark = {selection.left + 2, selection.top + 15};
        tool = PEN;
        send_edit_mouse(w, WM_LBUTTONDOWN, mark);
        assert(drawing && !adjust_mode);
        send_edit_mouse(w, WM_LBUTTONUP, mark);
        assert(!drawing && history.used == 1);
    }
    escape_registered = TRUE;
    SendMessageW(owner, WM_HOTKEY, HOTKEY_CANCEL, 0);
    assert(phase == IDLE && !escape_registered && !history.used);
}

// Exercise the real owner-draw dispatch without depending on the current mouse position.
static Canvas render_panel_button(Panel *panel, HWND button) {
    RECT r;
    assert(GetClientRect(button, &r));
    Canvas canvas = {0};
    assert(canvas_open(&canvas, &(Image){r.right, r.bottom, NULL}));
    DRAWITEMSTRUCT item = {.CtlType = ODT_BUTTON, .CtlID = (UINT)GetDlgCtrlID(button),
                           .rcItem = r, .hDC = canvas.dc};
    assert(SendMessageW(panel->window, WM_DRAWITEM, item.CtlID, (LPARAM)&item) && GdiFlush());
    return canvas;
}

static int has_menu_ink(Canvas *image, Rect region) {
    for (int y = region.top; y < region.bottom; ++y)
        for (int x = region.left; x < region.right; ++x)
            if (GetRValue(GetPixel(image->dc, x, y)) < 128) return 1;
    return 0;
}

static void selector_focus_test(int action) {
    HWND w = toolbar.buttons[action];
    RECT r;
    assert(GetClientRect(w,&r));
    Canvas c = {0};
    assert(canvas_open(&c,&(Image){r.right,r.bottom,NULL}));
    DRAWITEMSTRUCT item = {.CtlType=ODT_BUTTON,.CtlID=action+1,.hwndItem=w,
                           .rcItem=r,.hDC=c.dc,.itemState=ODS_FOCUS};
    SendMessageW(w,WM_CHANGEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEFOCUS),0);
    Canvas closed=render_panel_button(&toolbar,w);
    SendMessageW(w,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(2,2));
    SendMessageW(w,WM_LBUTTONUP,0,MAKELPARAM(2,2));
    assert(toolbar.open_id==action+1 && popup.window);
    assert(SendMessageW(w,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS);
    Canvas open=render_panel_button(&toolbar,w);
    Rect badge=editor_glyph_layout((Rect){0,0,r.right,r.bottom},GetDpiForWindow(w),1).badge;
    BOOL changed=FALSE;
    for (int y=badge.top;y<badge.bottom;++y)
        for (int x=badge.left;x<badge.right;++x)
            if (GetPixel(open.dc,x,y)!=GetPixel(closed.dc,x,y)) changed=TRUE;
    assert(changed);
    canvas_close(&closed);
    int mid=r.right/2, edge=MulDiv(1,GetDpiForWindow(w),96);
    for (int mode=0;mode<3;++mode) {
        if (mode==1) {
            SendMessageW(w,WM_KEYDOWN,VK_SHIFT,0);
            assert(!(SendMessageW(w,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS));
            item.itemState |= ODS_NOFOCUSRECT;
        }
        if (mode==2) item.itemState = ODS_FOCUS;
        assert(SendMessageW(toolbar.window,WM_DRAWITEM,item.CtlID,(LPARAM)&item) && GdiFlush());
        if (mode<2) {
            assert(!memcmp(c.image.bgra,open.image.bgra,image_bytes(r.right,r.bottom)));
        } else {
            // The AA border may only partially cover the right/bottom pixel.
            assert(GetPixel(c.dc,edge,mid)==ui_colors.focus);
            for(int i=mid-3;i<=mid+3;++i) {
                assert(GetPixel(c.dc,edge,i)!=GetPixel(open.dc,edge,i));
                assert(GetPixel(c.dc,r.right-edge-1,i)!=GetPixel(open.dc,r.right-edge-1,i));
                assert(GetPixel(c.dc,i,edge)!=GetPixel(open.dc,i,edge));
                assert(GetPixel(c.dc,i,r.bottom-edge-1)!=GetPixel(open.dc,i,r.bottom-edge-1));
            }
            for (int y=badge.top;y<badge.bottom;++y)
                for (int x=badge.left;x<badge.right;++x)
                    assert(GetPixel(c.dc,x,y)==GetPixel(open.dc,x,y));
        }
        if(action==ACT_COLOR) assert(GetPixel(c.dc,mid,mid)==palette[toolbar.color]);
    }
    canvas_close(&open);
    UiPalette prior=ui_colors;
    ui_colors=ui_palette(FALSE,TRUE);
    assert(SendMessageW(toolbar.window,WM_DRAWITEM,item.CtlID,(LPARAM)&item));
    Canvas hidden={0};
    assert(canvas_open(&hidden,&(Image){r.right,r.bottom,NULL}));
    item.hDC=hidden.dc;
    item.itemState|=ODS_NOFOCUSRECT;
    assert(SendMessageW(toolbar.window,WM_DRAWITEM,item.CtlID,(LPARAM)&item) && GdiFlush());
    assert(memcmp(hidden.image.bgra,c.image.bgra,image_bytes(r.right,r.bottom)));
    canvas_close(&hidden);
    canvas_close(&c);
    ui_colors=prior;
    if (action==ACT_COLOR) SendMessageW(popup.buttons[edit_color],BM_CLICK,0,0);
    else SendMessageW(w,BM_CLICK,0,0);
    assert(!popup.window && !toolbar.open_id);
}

static void shape_menu_test(void) {
    UiPalette saved = ui_colors;
    ui_colors = ui_palette(FALSE, FALSE);
    // The capture overlay and toolbar are not part of the settings dialog.
    SendMessageW(surfaces[bar_monitor].window,WM_KEYDOWN,VK_TAB,0);
    assert(GetFocus()==toolbar.buttons[ACT_SHAPES]);
    for (int id=ACT_ARROW;id<=ACT_COLOR;++id) {
        SendMessageW(GetFocus(),WM_KEYDOWN,VK_TAB,0);
        assert(GetFocus()==toolbar.buttons[id]);
    }
    SendMessageW(GetFocus(),WM_KEYDOWN,VK_TAB,0);
    assert(GetFocus()==toolbar.buttons[ACT_SAVE]); // Empty undo and redo are not tab stops.
    selector_focus_test(ACT_SHAPES);
    selector_focus_test(ACT_COLOR);
    HWND trigger = toolbar.buttons[ACT_SHAPES];
    Canvas closed = render_panel_button(&toolbar, trigger);
    SendMessageW(trigger, BM_CLICK, 0, 0);
    assert(popup.window && IsWindowVisible(popup.window) && toolbar.open_id==ACT_SHAPES+1);
    SendMessageW(trigger,WM_KEYDOWN,VK_TAB,0);
    assert(GetFocus()==popup.buttons[0]);
    Canvas open = render_panel_button(&toolbar, trigger);
    Rect button = {0, 0, open.image.width, open.image.height};
    Rect badge = editor_glyph_layout(button, GetDpiForWindow(toolbar.window), TRUE).badge;
    BOOL changed = FALSE;
    for (int y = badge.top; y < badge.bottom; ++y)
        for (int x = badge.left; x < badge.right; ++x)
            if (GetPixel(open.dc, x, y) != GetPixel(closed.dc, x, y)) changed = TRUE;
    assert(changed);
    canvas_close(&closed);
    canvas_close(&open);

    const WCHAR *names[] = {L"矩形", L"圆形", L"椭圆", L"三角形", L"菱形"};
    RECT previous = {0};
    for (int i = 0; i < SHAPES; ++i) {
        HWND child = popup.buttons[i];
        WCHAR name[16];
        RECT bounds;
        assert(GetWindowTextW(child, name, ARRAYSIZE(name)) && !wcscmp(name, names[i]));
        assert(GetWindowRect(child, &bounds));
        if (i) assert(previous.left == bounds.left && previous.bottom <= bounds.top);
        previous = bounds;
        Canvas row = render_panel_button(&popup, child);
        MenuItemLayout regions = editor_menu_item((Rect){0, 0, row.image.width, row.image.height},
                                                  GetDpiForWindow(popup.window));
        assert(has_menu_ink(&row, regions.icon) && has_menu_ink(&row, regions.text));
        assert(has_menu_ink(&row, regions.check) == (i == (int)shape));
        canvas_close(&row);
    }
    SendMessageW(popup.buttons[ELLIPSE], BM_CLICK, 0, 0);
    assert(!popup.window && !toolbar.open_id && tool == ELLIPSE && shape == ELLIPSE);
    ui_colors = saved;
}

static void redo_panel_key_test(void) {
    release_into_editor();
    HWND overlay = surfaces[bar_monitor].window, panel = toolbar.window;
    HWND redo = toolbar.buttons[ACT_REDO];
    draft = (Mark){.tool = RECTANGLE, .color = palette[0], .width = 3,
                   .x = 4, .y = 4, .end_x = 24, .end_y = 20};
    commit_draft();
    assert(flush_overlays() && history.used == 1);
    size_t bytes = image_bytes(canvas.image.width, canvas.image.height);
    Image restored = {.width = canvas.image.width, .height = canvas.image.height, .bgra = malloc(bytes)};
    assert(restored.bgra);
    memcpy(restored.bgra, canvas.image.bgra, bytes);

    set_modifiers(TRUE, FALSE);
    SendMessageW(overlay, WM_KEYDOWN, 'Z', 0);
    set_modifiers(FALSE, FALSE);
    assert(!history.used && IsWindowEnabled(redo));
    SendMessageW(redo, BM_CLICK, 0, 0);
    assert(history.used == 1 && !IsWindowEnabled(redo));
    assert(flush_overlays() && !memcmp(canvas.image.bgra, restored.bgra, bytes));

    // Deliver the key to the active panel as Win32 does when the last redo loses focus.
    SetActiveWindow(panel);
    SetFocus(NULL);
    assert(GetActiveWindow() == panel && !GetFocus());
    int before = copies;
    expected_copy = &restored;
    SendMessageW(panel, WM_SYSKEYDOWN, VK_RETURN, 1L << 29); // Alt context.
    SendMessageW(panel, WM_SYSKEYDOWN, VK_RETURN, 1L << 30); // Repeated key.
    assert(phase == EDITING && copies == before);
    SendMessageW(panel, WM_SYSKEYDOWN, VK_RETURN, 0);
    assert(phase == IDLE && copies == before + 1 && !toolbar.window);
    expected_copy = NULL;
    free(restored.bgra);
}

static void edit_test(void) {
    theme_test();
    render_test();
    adjustment_test();
    narrow_edit_test();
    recent = (Image){1, 1, malloc(4)};
    assert(recent.bgra);
    unsigned char *old = recent.bgra;
    uintptr_t old_address = (uintptr_t)old;
    release_into_editor();
    assert(recent.bgra == old && !copies);
    toolbar_glyph_test();
    shape_menu_test();
    SendMessageW(toolbar.buttons[ACT_CANCEL], BM_CLICK, 0, 0);
    assert(phase == IDLE && !copies && recent.bgra == old);
    release_into_editor();
    Rect screen = frames[0].bounds;
    HDC probe = CreateCompatibleDC(NULL);
    void *bits;
    BITMAPINFO info = bitmap_info(12, 12);
    HBITMAP dib = CreateDIBSection(probe, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    assert(probe && dib);
    HGDIOBJ prev = SelectObject(probe, dib);
    RECT dirty = {0, 0, 12, 12};
    int x = selection.left - screen.left, y = selection.top - screen.top;
    assert(IntersectClipRect(probe, 0, 0, 12, 12) != ERROR && draw_preview(probe, &dirty, 0));
    if (!ui_colors.high_contrast)
        assert(GetPixel(probe, x, y) == ui_colors.accent && GetPixel(probe, x + 6, y) == ui_colors.accent);
    assert(GetPixel(probe, x + 6, y + 1) == GetPixel(surfaces[0].dc, x + 6, y + 1));
    COLORREF outside = GetPixel(probe, x - 1, y + 1);
    COLORREF original = GetPixel(surfaces[0].dc, x - 1, y + 1);
    assert_shaded(outside, original);
    paint_grips(probe, screen);
    assert(GetPixel(probe, x, y) == (ui_colors.high_contrast ? ui_colors.surface : RGB(255, 255, 255)));
    COLORREF ring = ui_colors.high_contrast ? ui_colors.ink : ui_colors.accent;
    assert(GetPixel(probe, x + 3, y) == ring && GetPixel(probe, x + 4, y + 4) == ring);
    assert(!memcmp(canvas.image.bgra, base.bgra, image_bytes(base.width, base.height)));
    SelectObject(probe, prev);
    DeleteObject(dib);
    DeleteDC(probe);
    assert(!IsWindowEnabled(toolbar.buttons[ACT_UNDO]) && !IsWindowEnabled(toolbar.buttons[ACT_REDO]));
    draft = (Mark){.tool = RECTANGLE, .color = palette[0], .width = 3,
                   .x = 1, .y = 1, .end_x = 14, .end_y = 14};
    commit_draft();
    assert(IsWindowEnabled(toolbar.buttons[ACT_UNDO]));
    editor_action(ACT_UNDO);
    assert(!IsWindowEnabled(toolbar.buttons[ACT_UNDO]) && IsWindowEnabled(toolbar.buttons[ACT_REDO]));
    editor_action(ACT_REDO);
    assert(IsWindowEnabled(toolbar.buttons[ACT_UNDO]) && !IsWindowEnabled(toolbar.buttons[ACT_REDO]));

    // Force real panel/overlay paints in all modes without changing system preferences.
    assert(flush_overlays());
    size_t bytes = image_bytes(canvas.image.width, canvas.image.height);
    unsigned char *before = malloc(bytes);
    assert(before);
    memcpy(before, canvas.image.bgra, bytes);
    for (unsigned mode = 0; mode < 3; ++mode) {
        ui_colors = ui_palette(mode == 1, mode == 2);
        invalidate_theme_windows();
        assert(flush_overlays());
        assert(RedrawWindow(toolbar.window, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN));
        assert(!memcmp(before, canvas.image.bgra, bytes));
    }
    Image frozen_render = {canvas.image.width, canvas.image.height, before};
    verify_export_pixels(&frozen_render);

    save_result = S_FALSE;
    editor_action(ACT_SAVE);
    assert(phase == EDITING && history.used == 1 && recent.bgra == old);
    save_result = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    editor_action(ACT_SAVE);
    assert(phase == EDITING && history.used == 1 && recent.bgra == old);
    copy_succeeds = FALSE;
    expected_copy = &frozen_render;
    SendMessageW(toolbar.buttons[ACT_COPY], BM_CLICK, 0, 0);
    assert(phase == EDITING && history.used == 1 && copies == 1 && recent.bgra == old);
    assert(shared_snapshots == 0);
    copy_succeeds = TRUE;
    SendMessageW(toolbar.buttons[ACT_COPY], WM_KEYDOWN, VK_RETURN, 0);
    assert(phase == IDLE && recent.bgra && (uintptr_t)recent.bgra != old_address && copies == 2 && recent.width == 70);
    assert(shared_snapshots == 1);
    expected_copy = NULL;
    free(before);

    unsigned char *copied = recent.bgra;
    release_into_editor();
    SendMessageW(toolbar.buttons[ACT_PEN], WM_KEYDOWN, VK_ESCAPE, 0);
    assert(phase == IDLE && recent.bgra == copied && copies == 2 && !history.used);

    release_into_editor();
    save_result = E_FAIL;
    editor_action(ACT_SAVE);
    assert(phase == EDITING && recent.bgra == copied && copies == 2);
    save_result = S_OK;
    editor_action(ACT_SAVE);
    assert(phase == IDLE && recent.bgra && recent.width == 70 && copies == 2);
    assert(shared_snapshots == 1);
    owner_proc(owner, COMMAND_MSG, CMD_COPY, 0);
    owner_proc(owner, COMMAND_MSG, CMD_SAVE, 0);
    assert(shared_snapshots == 1); // Reusing history is local, even when both exports succeed.
    undo_shortcut_test();
    redo_panel_key_test();
}

static void assert_no_target(void) {
    assert(GetFileAttributesW(picked_path) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
}

static void save_editor_test(void) {
    WCHAR temp[MAX_PATH], folder[MAX_PATH], path[MAX_PATH];
    DWORD len = GetTempPathW(ARRAYSIZE(temp), temp);
    assert(len && len < ARRAYSIZE(temp));
    assert(GetTempFileNameW(temp, L"sgt", 0, folder) && DeleteFileW(folder));
    assert(CreateDirectoryW(folder, NULL));
    assert(swprintf(path, ARRAYSIZE(path), L"%ls\\target.png", folder) > 0);
    picked_path = path;

    recent = (Image){1, 1, malloc(4)};
    assert(recent.bgra);
    memcpy(recent.bgra, "\x11\x22\x33\xff", 4);
    unsigned char *old = recent.bgra;
    for (int late = 0; late < 2; ++late) {
        release_into_editor();
        save_result = S_OK;
        if (late) invalidate_on_flush = surfaces[0].window;
        else invalidate_in_picker = owner;
        editor_action(ACT_SAVE);
        assert(!invalidate_in_picker && !invalidate_on_flush);
        // Late invalidation must reach the post-staging guard, not an I/O error path.
        assert(guard_calls == 1u + (unsigned)late && !last_guard_allowed);
        assert_no_target();
        assert(phase == IDLE && !base.bgra && !canvas.image.bgra && layout.count == 0 && !toolbar.window);
        assert(recent.bgra == old && !memcmp(recent.bgra, "\x11\x22\x33\xff", 4) && !copies);
        assert(moves == 0 && stage_flushes == (unsigned)late);
        // Removing the otherwise empty workspace proves no staged temp survived.
        assert(RemoveDirectoryW(folder) && CreateDirectoryW(folder, NULL));
    }

    // The tray saves a previously completed image, independent of editor layout.
    assert(layout_invalid);
    SendMessageW(owner, COMMAND_MSG, CMD_SAVE, 0);
    assert(phase == IDLE && recent.bgra == old && !copies && moves == 1);
    assert(DeleteFileW(path));

    release_into_editor();
    unsigned before = stage_flushes;
    save_result = S_FALSE; // A success-class HRESULT, but not permission to write.
    editor_action(ACT_SAVE);
    assert_no_target();
    assert(phase == EDITING && recent.bgra == old && stage_flushes == before && moves == 1 && !copies);
    save_result = S_OK;
    create_target(path);
    editor_action(ACT_SAVE);
    assert(phase == EDITING && recent.bgra == old && moves == 2 && !copies);
    HANDLE target = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char bytes[sizeof marker + 1] = {0};
    DWORD count;
    assert(target != INVALID_HANDLE_VALUE && ReadFile(target, bytes, sizeof bytes, &count, NULL));
    assert(CloseHandle(target) && count == sizeof marker && !memcmp(bytes, marker, sizeof marker));
    assert(DeleteFileW(path));
    editor_action(ACT_SAVE);
    assert(phase == IDLE && recent.width == 70 && recent.height == 54 && moves == 3 && !copies);
    assert(DeleteFileW(path) && RemoveDirectoryW(folder));
    picked_path = NULL;
}

static COLORREF sample_rendered_pixel(HWND control, int x, int y) {
    HDC probe = CreateCompatibleDC(NULL);
    RECT bounds;
    assert(probe && GetClientRect(control, &bounds) && bounds.right > x && bounds.bottom > y);
    BITMAPINFO info = bitmap_info(bounds.right, bounds.bottom);
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(probe, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    assert(dib);
    HGDIOBJ previous = SelectObject(probe, dib);
    SendMessageW(control, WM_PRINTCLIENT, (WPARAM)probe, PRF_CLIENT);
    COLORREF actual = GetPixel(probe, x, y);
    SelectObject(probe, previous);
    DeleteObject(dib);
    DeleteDC(probe);
    return actual;
}

#define SG_STR2(x) #x
#define SG_STR(x) SG_STR2(x)

// Keep failures diagnosable: log the call site, control identity, coordinates and both colours.
static void assert_rendered_pixel_logged(const char *site, HWND control, int x, int y,
                                         COLORREF expected) {
    COLORREF actual = sample_rendered_pixel(control, x, y);
    if (actual == expected) return;
    wchar_t cls[64] = {0};
    GetClassNameW(control, cls, ARRAYSIZE(cls));
    fprintf(stderr,
            "%s: hwnd=%p class=%ls id=%d at (%d,%d) expected #%02X%02X%02X actual #%02X%02X%02X\n",
            site, (void *)control, cls, (int)GetDlgCtrlID(control), x, y,
            GetRValue(expected), GetGValue(expected), GetBValue(expected),
            GetRValue(actual), GetGValue(actual), GetBValue(actual));
    fflush(stderr);
    assert(!"rendered pixel mismatch");
}

#define assert_rendered_pixel(control, x, y, expected)     assert_rendered_pixel_logged(__FILE__ ":" SG_STR(__LINE__), (control), (x), (y), (expected))

static void settings_hover_test(HWND button, unsigned changes) {
    hover_tracks = hover_invalidates = hover_redraws = 0;
    force_hot_window = hover_probe = button;
    for (int pass = 1; pass <= 2; ++pass) {
        for (int x = 0; x < 100; ++x)
            SendMessageW(button, WM_MOUSEMOVE, 0, MAKELPARAM(1 + x % 10, 4));
        assert(hover_tracks == (unsigned)pass);
        assert(hover_invalidates == (2 * pass - 1) * changes);
        SendMessageW(button, WM_MOUSELEAVE, 0, 0);
        assert(hover_invalidates == 2 * pass * changes);
        assert(hover_redraws == 0);
    }
    force_hot_window = hover_probe = NULL;
}

static void settings_button_draw_test(HWND button, int dpi) {
    HDC probe = CreateCompatibleDC(NULL);
    RECT bounds;
    assert(probe && GetClientRect(button, &bounds));
    BITMAPINFO info = bitmap_info(bounds.right, bounds.bottom);
    void *bits;
    HBITMAP dib = CreateDIBSection(probe, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    assert(dib);
    HGDIOBJ old = SelectObject(probe, dib);
    NMCUSTOMDRAW draw = {.hdr = {.hwndFrom = button, .code = NM_CUSTOMDRAW},
        .dwDrawStage = CDDS_PREPAINT, .hdc = probe, .rc = bounds};
    for (int fail = 0; fail <= 1; ++fail) {
        assert(PatBlt(probe, 0, 0, bounds.right, bounds.bottom, BLACKNESS));
        int before = blits;
        fail_blit = fail;
        assert(SendMessageW(GetParent(button), WM_NOTIFY, 0, (LPARAM)&draw) == CDRF_SKIPDEFAULT);
        fail_blit = FALSE;
        assert(blits == before + 1);
        int at = MulDiv(10, dpi, 96);
        assert(GetPixel(probe, at, at) == settings_colors.accent);
    }
    SelectObject(probe, old);
    DeleteObject(dib);
    DeleteDC(probe);
}

static void settings_nested_style_test(void) {
    const WNDCLASSW cls = {.lpfnWndProc = DefWindowProcW, .hInstance = instance,
                           .lpszClassName = L"Shiguang.Test.SettingsNested"};
    assert(RegisterClassW(&cls));
    HWND window = CreateWindowExW(0, cls.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW,
        0, 0, 0, 0, NULL, NULL, instance, NULL);
    assert(window);
    int dpi = (int)GetDpiForWindow(window);
    assert(dpi > 0);
    // Leaf sizes the client in DIPs; sg_bind_settings preserves it when replacing the frame.
    int win_w = MulDiv(680, dpi, 96);
    int win_h = MulDiv(436, dpi, 96);
    RECT frame = {0, 0, win_w, win_h}, client;
    assert(AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongPtrW(window, GWL_STYLE), FALSE,
                                    (DWORD)GetWindowLongPtrW(window, GWL_EXSTYLE), dpi));
    assert(SetWindowPos(window, NULL, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    assert(GetClientRect(window, &client) && client.right == win_w && client.bottom == win_h);
    assert(sg_bind_settings(window));
    assert(GetClientRect(window, &client) && client.right == win_w && client.bottom == win_h);

    // Mirror Leaf's unified full-width title bar tree:
    // theme -> settings -> caption-row (caption + min + close) + caption-divider + workspace (sidebar + body).
    int cap_h = MulDiv(44, dpi, 96);
    int btn_w = MulDiv(44, dpi, 96);
    int side_w = MulDiv(180, dpi, 96);
    int body_y = cap_h + MulDiv(1, dpi, 96);
    int body_h = win_h - body_y;
    HWND theme = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, win_w, win_h, window, NULL, instance, NULL);
    HWND root = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, win_w, win_h, theme, NULL, instance, NULL);
    HWND caption_row = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, win_w, cap_h, root, NULL, instance, NULL);
    HWND title = CreateWindowExW(0, L"STATIC", L"拾光截图 · 设置", WS_CHILD | WS_VISIBLE,
        0, 0, win_w - btn_w * 2, cap_h, caption_row, NULL, instance, NULL);
    HWND cap_min = CreateWindowExW(0, L"BUTTON", L"最小化", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        win_w - btn_w * 2, 0, btn_w, cap_h, caption_row, NULL, instance, NULL);
    HWND cap_close = CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        win_w - btn_w, 0, btn_w, cap_h, caption_row, NULL, instance, NULL);
    HWND cap_divider = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
        0, cap_h, win_w, MulDiv(1, dpi, 96), root, NULL, instance, NULL);
    assert(SetPropW(cap_divider, leaf_ui_role_key, (HANDLE)(uintptr_t)LEAF_ROLE_SEPARATOR));
    HWND workspace = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, body_y, win_w, body_h, root, NULL, instance, NULL);
    HWND sidebar = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, side_w, body_h, workspace, NULL, instance, NULL);
    HWND nav_box = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        MulDiv(14, dpi, 96), MulDiv(14, dpi, 96), MulDiv(152, dpi, 96), MulDiv(76, dpi, 96),
        sidebar, NULL, instance, NULL);
    HWND nav_general = CreateWindowExW(0, L"BUTTON", L"常规", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        0, 0, MulDiv(152, dpi, 96), MulDiv(36, dpi, 96), nav_box, NULL, instance, NULL);
    HWND nav_update = CreateWindowExW(0, L"BUTTON", L"软件更新", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        0, MulDiv(40, dpi, 96), MulDiv(152, dpi, 96), MulDiv(36, dpi, 96), nav_box, NULL, instance, NULL);
    HWND quit = CreateWindowExW(0, L"BUTTON", L"退出拾光", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        MulDiv(14, dpi, 96), body_h - MulDiv(48, dpi, 96), MulDiv(152, dpi, 96), MulDiv(34, dpi, 96),
        sidebar, NULL, instance, NULL);
    HWND body = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        side_w, 0, win_w - side_w, body_h, workspace, NULL, instance, NULL);

    HWND general_card = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        MulDiv(16, dpi, 96), MulDiv(76, dpi, 96), MulDiv(468, dpi, 96), MulDiv(178, dpi, 96),
        body, NULL, instance, NULL);
    assert(SetPropW(general_card, leaf_ui_role_key, (HANDLE)(uintptr_t)LEAF_ROLE_CARD));
    HWND shortcut_row = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        MulDiv(16, dpi, 96), MulDiv(56, dpi, 96), MulDiv(436, dpi, 96), MulDiv(34, dpi, 96),
        general_card, NULL, instance, NULL);
    HWND change = CreateWindowExW(0, L"BUTTON", L"更改", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        MulDiv(348, dpi, 96), 0, MulDiv(88, dpi, 96), MulDiv(34, dpi, 96), shortcut_row, NULL, instance, NULL);
    HWND startup_row = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        MulDiv(16, dpi, 96), MulDiv(112, dpi, 96), MulDiv(436, dpi, 96), MulDiv(40, dpi, 96),
        general_card, NULL, instance, NULL);
    HWND startup = CreateWindowExW(0, L"BUTTON", L"登录 Windows 时启动拾光",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        MulDiv(392, dpi, 96), MulDiv(6, dpi, 96), MulDiv(44, dpi, 96), MulDiv(28, dpi, 96),
        startup_row, NULL, instance, NULL);
    HWND tray_note = CreateWindowExW(0, L"STATIC", L"关闭设置窗口后，拾光仍在托盘待命。", WS_CHILD | WS_VISIBLE,
        MulDiv(16, dpi, 96), body_h - MulDiv(42, dpi, 96), MulDiv(468, dpi, 96), MulDiv(26, dpi, 96),
        body, NULL, instance, NULL);
    assert(title && cap_min && cap_close && cap_divider && nav_general && nav_update &&
           quit && change && startup && tray_note);

    const SettingsPalette saved_palette = settings_colors;
    const BOOL saved_ready = settings_colors_ready;
    settings_colors = settings_palette(FALSE, FALSE);
    settings_colors_ready = TRUE;
    sg_style_settings();
    assert(settings_title == title && settings_brand == NULL);
    assert((DWORD_PTR)GetPropW(cap_min, settings_face_key) == SETTINGS_MIN);
    assert((DWORD_PTR)GetPropW(cap_close, settings_face_key) == SETTINGS_CLOSE);
    assert((DWORD_PTR)GetPropW(nav_general, settings_face_key) == SETTINGS_NAV_ACTIVE);
    assert((DWORD_PTR)GetPropW(nav_update, settings_face_key) == SETTINGS_NAV_IDLE);
    assert((DWORD_PTR)GetPropW(change, settings_face_key) == SETTINGS_SECONDARY_BTN);
    assert((DWORD_PTR)GetPropW(startup, settings_face_key) == SETTINGS_SWITCH);
    assert((uintptr_t)GetPropW(sidebar, settings_bg_key) == BG_SIDEBAR);
    assert((uintptr_t)GetPropW(general_card, settings_bg_key) == BG_CARD);
    // Paint probe: the window erase path and the card/sidebar faces only ever produce palette
    // colours, so a screenshot band with a foreign colour cannot come from this drawing.
    {
        HDC probe = CreateCompatibleDC(NULL);
        RECT whole;
        assert(probe && GetClientRect(window, &whole));
        BITMAPINFO pinfo = bitmap_info(whole.right, whole.bottom);
        void *pbits = NULL;
        HBITMAP pdib = CreateDIBSection(probe, &pinfo, DIB_RGB_COLORS, &pbits, NULL, 0);
        assert(pdib);
        HGDIOBJ pp = SelectObject(probe, pdib);
        assert(SendMessageW(window, WM_ERASEBKGND, (WPARAM)probe, 0));
        const int pts[][2] = {{MulDiv(84, dpi, 96), MulDiv(22, dpi, 96)},
                              {MulDiv(300, dpi, 96), MulDiv(250, dpi, 96)},
                              {MulDiv(60, dpi, 96), MulDiv(350, dpi, 96)},
                              {MulDiv(300, dpi, 96), MulDiv(99, dpi, 96)}};
        for (size_t i = 0; i < ARRAYSIZE(pts); ++i) {
            COLORREF erased = GetPixel(probe, min(pts[i][0], whole.right - 1),
                                       min(pts[i][1], whole.bottom - 1));
            assert(erased == settings_colors.surface);
        }
        SelectObject(probe, pp);
        DeleteObject(pdib);
        DeleteDC(probe);
    }
    assert_rendered_pixel(sidebar, MulDiv(60, dpi, 96), MulDiv(200, dpi, 96), settings_colors.sidebar);
    assert_rendered_pixel(general_card, MulDiv(100, dpi, 96), MulDiv(60, dpi, 96), settings_colors.card);
    assert(SetWindowTextW(change, L"取消录入"));
    assert_rendered_pixel(change, MulDiv(6, dpi, 96), MulDiv(6, dpi, 96), settings_colors.surface);
    // A 34 DIP hit row paints a tighter face: the top band stays the card surface while
    // the middle keeps the button surface, so the row reads lighter without losing clicks.
    {
        RECT cb;
        assert(GetClientRect(change, &cb));
        assert_rendered_pixel(change, (cb.left + cb.right) / 2, 1, settings_colors.card);
        assert_rendered_pixel(change, MulDiv(6, dpi, 96), (cb.top + cb.bottom) / 2,
                              settings_colors.surface);
    }

    // Unified title bar hit-testing: brand & blank areas drag (HTCAPTION), buttons & body controls do not.
    RECT title_r, min_r, close_r, nav_r;
    assert(GetWindowRect(title, &title_r) && GetWindowRect(cap_min, &min_r) &&
           GetWindowRect(cap_close, &close_r) && GetWindowRect(nav_general, &nav_r));
    assert(min_r.right - min_r.left >= MulDiv(42, dpi, 96) && min_r.bottom - min_r.top >= MulDiv(36, dpi, 96));
    assert(close_r.right - close_r.left >= MulDiv(42, dpi, 96) && close_r.bottom - close_r.top >= MulDiv(36, dpi, 96));
    assert(SendMessageW(window, WM_NCHITTEST, 0,
        MAKELPARAM(title_r.left + MulDiv(24, dpi, 96), (title_r.top + title_r.bottom) / 2)) == HTCAPTION);
    assert(SendMessageW(window, WM_NCHITTEST, 0,
        MAKELPARAM(title_r.left + MulDiv(96, dpi, 96), (title_r.top + title_r.bottom) / 2)) == HTCAPTION);
    POINT blank = {title_r.right - MulDiv(40, dpi, 96), (title_r.top + title_r.bottom) / 2};
    POINT local = blank;
    assert(PtInRect(&title_r, blank) && ScreenToClient(window, &local) && PtInRect(&client, local));
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(blank.x, blank.y)) == HTCAPTION);
    assert(SendMessageW(window, WM_NCHITTEST, 0,
        MAKELPARAM((min_r.left + min_r.right) / 2, (min_r.top + min_r.bottom) / 2)) == HTCLIENT);
    assert(SendMessageW(window, WM_NCHITTEST, 0,
        MAKELPARAM((close_r.left + close_r.right) / 2, (close_r.top + close_r.bottom) / 2)) == HTCLIENT);
    assert(SendMessageW(window, WM_NCHITTEST, 0,
        MAKELPARAM((nav_r.left + nav_r.right) / 2, (nav_r.top + nav_r.bottom) / 2)) == HTCLIENT);

    // The selected band fills the row from its left edge; the accent bar itself is inset 3 DIP
    // (x = 3..6) so it clears the focus ring, and the 3 DIP band above stays the sidebar colour.
    assert_rendered_pixel(nav_general, 1, MulDiv(18, dpi, 96), settings_colors.active);
    assert_rendered_pixel(nav_general, MulDiv(4, dpi, 96), MulDiv(18, dpi, 96), settings_colors.accent);
    // The 36 DIP nav row keeps its hit area but paints a 30 DIP band, narrower indicator.
    {
        RECT nb;
        assert(GetClientRect(nav_general, &nb));
        assert(nb.bottom - nb.top == MulDiv(36, dpi, 96));
        assert_rendered_pixel(nav_general, (nb.left + nb.right) / 2, 1, settings_colors.sidebar);
    }
    // Caption buttons: transparent at rest; hover and pressed preserve rounded pill corners
    // (glyph SSAA blit must stay centered and never overwrite corners or HC border).
    {
        int pad_x = MulDiv(4, dpi, 96), pad_y = MulDiv(5, dpi, 96), rad = MulDiv(6, dpi, 96);
        int fill_x = pad_x + rad + 1, fill_y = pad_y + MulDiv(2, dpi, 96);
        int mid_x = btn_w / 2, mid_y = cap_h / 2;
        assert_rendered_pixel(cap_min, 1, 1, settings_colors.surface);
        assert_rendered_pixel(cap_min, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_min, fill_x, fill_y, settings_colors.surface);
        assert_rendered_pixel(cap_close, 1, 1, settings_colors.surface);
        assert_rendered_pixel(cap_close, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_close, fill_x, fill_y, settings_colors.surface);

        // Hover state (simulated without moving the real mouse cursor).
        assert(settings_colors.hover != settings_colors.pressed);
        force_hot_window = cap_min;
        assert_rendered_pixel(cap_min, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_min, fill_x, fill_y, settings_colors.hover);
        assert(sample_rendered_pixel(cap_min, mid_x, mid_y) != settings_colors.hover);
        force_hot_window = cap_close;
        assert_rendered_pixel(cap_close, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_close, fill_x, fill_y, RGB(220, 38, 38));
        assert_rendered_pixel(cap_close, mid_x, mid_y, RGB(255, 255, 255));
        force_hot_window = NULL;

        // Pressed state via synchronous BM_SETSTATE (distinct from hover, rounded corners intact).
        SendMessageW(cap_min, BM_SETSTATE, TRUE, 0);
        assert_rendered_pixel(cap_min, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_min, fill_x, fill_y, settings_colors.pressed);
        assert(sample_rendered_pixel(cap_min, mid_x, mid_y) != settings_colors.pressed);
        SendMessageW(cap_min, BM_SETSTATE, FALSE, 0);

        SendMessageW(cap_close, BM_SETSTATE, TRUE, 0);
        assert_rendered_pixel(cap_close, pad_x, pad_y, settings_colors.surface);
        assert_rendered_pixel(cap_close, fill_x, fill_y, RGB(190, 28, 28));
        assert_rendered_pixel(cap_close, mid_x, mid_y, RGB(255, 255, 255));
        SendMessageW(cap_close, BM_SETSTATE, FALSE, 0);

        // High Contrast: rounded corner and top border must survive glyph blit in hover & pressed.
        SettingsPalette hc = settings_palette(FALSE, TRUE);
        hc.surface = RGB(0, 0, 0);
        hc.active = RGB(0, 255, 255);
        hc.ink = RGB(255, 255, 255);
        hc.active_ink = RGB(0, 0, 0);
        settings_colors = hc;
        force_hot_window = cap_min;
        assert_rendered_pixel(cap_min, pad_x, pad_y, hc.surface);
        assert(sample_rendered_pixel(cap_min, mid_x, pad_y) != hc.active);
        assert_rendered_pixel(cap_min, fill_x, fill_y, hc.active);
        assert(sample_rendered_pixel(cap_min, mid_x, mid_y) != hc.active);
        force_hot_window = NULL;
        SendMessageW(cap_close, BM_SETSTATE, TRUE, 0);
        assert_rendered_pixel(cap_close, pad_x, pad_y, hc.surface);
        assert(sample_rendered_pixel(cap_close, mid_x, pad_y) != hc.active);
        assert_rendered_pixel(cap_close, fill_x, fill_y, hc.active);
        assert_rendered_pixel(cap_close, mid_x, mid_y, hc.active_ink);
        SendMessageW(cap_close, BM_SETSTATE, FALSE, 0);
        settings_colors = settings_palette(FALSE, FALSE);
    }

    // Title bar paints the small sparkle brand icon in the left title slot.
    {
        int icon_ink = 0;
        int x0 = MulDiv(16, dpi, 96), x1 = MulDiv(36, dpi, 96);
        int y0 = (cap_h - MulDiv(20, dpi, 96)) / 2, y1 = y0 + MulDiv(20, dpi, 96);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (sample_rendered_pixel(title, x, y) != settings_colors.surface) ++icon_ink;
        assert(icon_ink > 0 && "unified title bar must paint the brand icon");
    }

    // Bottom tray note renders its leading info icon for both tray-ready and tray-unavailable copy.
    {
        int s = MulDiv(14, dpi, 96);
        for (int variant = 0; variant < 2; ++variant) {
            if (variant == 1) {
                assert(SetWindowTextW(tray_note, L"通知区域图标不可用，暂时无法关闭设置窗口。"));
                sg_style_settings();
            }
            int info_ink = 0;
            for (int y = 0; y < MulDiv(26, dpi, 96); ++y)
                for (int x = 0; x < s + MulDiv(4, dpi, 96); ++x)
                    if (sample_rendered_pixel(tray_note, x, y) != settings_colors.surface) ++info_ink;
            assert(info_ink > 0 && "bottom tray note must paint its info icon");
        }
    }

    // Simulate switching to the Software Update tab: destroy General card, mount Update controls.
    assert(DestroyWindow(general_card));
    assert(DestroyWindow(tray_note));
    HWND upd_title = CreateWindowExW(0, L"STATIC", L"软件更新", WS_CHILD | WS_VISIBLE,
        20, 20, MulDiv(104, dpi, 96), MulDiv(26, dpi, 96), body, NULL, instance, NULL);
    HWND upd_ver = CreateWindowExW(0, L"STATIC", L"当前版本 dev-7fd455b1a2b3 测试版", WS_CHILD | WS_VISIBLE,
        MulDiv(136, dpi, 96), 24, MulDiv(344, dpi, 96), MulDiv(20, dpi, 96), body, NULL, instance, NULL);
    HWND upd_card = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        20, 60, MulDiv(460, dpi, 96), MulDiv(132, dpi, 96), body, NULL, instance, NULL);
    assert(SetPropW(upd_card, leaf_ui_role_key, (HANDLE)(uintptr_t)LEAF_ROLE_CARD));
    HWND ch_row = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        16, 16, MulDiv(428, dpi, 96), MulDiv(36, dpi, 96), upd_card, NULL, instance, NULL);
    HWND ch_wrap = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        MulDiv(280, dpi, 96), 0, MulDiv(148, dpi, 96), MulDiv(36, dpi, 96), ch_row, NULL, instance, NULL);
    HWND channel = CreateWindowExW(0, L"BUTTON", L"测试版", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        0, 0, MulDiv(148, dpi, 96), MulDiv(36, dpi, 96), ch_wrap, NULL, instance, NULL);
    assert(SetPropW(channel, leaf_ui_role_key, (HANDLE)(uintptr_t)LEAF_ROLE_SELECT_TRIGGER));
    HWND auto_dl = CreateWindowExW(0, L"BUTTON", L"自动下载更新",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        MulDiv(384, dpi, 96), MulDiv(80, dpi, 96), MulDiv(44, dpi, 96), MulDiv(28, dpi, 96),
        upd_card, NULL, instance, NULL);
    HWND banner = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        20, 204, MulDiv(460, dpi, 96), MulDiv(74, dpi, 96), body, NULL, instance, NULL);
    assert(SetPropW(banner, leaf_ui_role_key, (HANDLE)(uintptr_t)LEAF_ROLE_CARD));
    HWND ready_lbl = CreateWindowExW(0, L"STATIC", L"新版本已就绪", WS_CHILD | WS_VISIBLE,
        16, 16, MulDiv(240, dpi, 96), MulDiv(22, dpi, 96), banner, NULL, instance, NULL);
    HWND restart = CreateWindowExW(0, L"BUTTON", L"重启更新", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        MulDiv(340, dpi, 96), 16, MulDiv(104, dpi, 96), MulDiv(36, dpi, 96), banner, NULL, instance, NULL);
    assert(upd_title && upd_ver && channel && auto_dl && ready_lbl && restart);

    SendMessageW(auto_dl, BM_SETCHECK, BST_CHECKED, 0);
    sg_style_settings();
    assert((DWORD_PTR)GetPropW(nav_general, settings_face_key) == SETTINGS_NAV_IDLE);
    assert((DWORD_PTR)GetPropW(nav_update, settings_face_key) == SETTINGS_NAV_ACTIVE);
    assert((DWORD_PTR)GetPropW(channel, settings_face_key) == SETTINGS_SELECT_TRIGGER);
    assert((DWORD_PTR)GetPropW(auto_dl, settings_face_key) == SETTINGS_SWITCH);
    assert((DWORD_PTR)GetPropW(restart, settings_face_key) == SETTINGS_ACCENT_BTN);
    assert((uintptr_t)GetPropW(banner, settings_bg_key) == BG_BANNER);

    // Styled select trigger (including dropdown chevron), switch pill, ready banner, accent CTA, and focus ring.
    assert_rendered_pixel(channel, MulDiv(6, dpi, 96), MulDiv(6, dpi, 96), settings_colors.surface);
    {
        HDC probe = CreateCompatibleDC(NULL);
        RECT cb;
        assert(probe && GetClientRect(channel, &cb));
        BITMAPINFO cinfo = bitmap_info(cb.right, cb.bottom);
        void *cbits = NULL;
        HBITMAP cdib = CreateDIBSection(probe, &cinfo, DIB_RGB_COLORS, &cbits, NULL, 0);
        assert(cdib);
        HGDIOBJ cprev = SelectObject(probe, cdib);
        SendMessageW(channel, WM_PRINTCLIENT, (WPARAM)probe, PRF_CLIENT);
        int chevron_ink = 0;
        int x0 = cb.right - MulDiv(24, dpi, 96), x1 = cb.right - MulDiv(8, dpi, 96);
        int y0 = cb.bottom / 2 - MulDiv(6, dpi, 96), y1 = cb.bottom / 2 + MulDiv(6, dpi, 96);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (GetPixel(probe, x, y) != settings_colors.surface) ++chevron_ink;
        assert(chevron_ink > 0 && "select trigger must paint its dropdown chevron");
        SelectObject(probe, cprev);
        DeleteObject(cdib);
        DeleteDC(probe);
    }
    assert_rendered_pixel(auto_dl, MulDiv(44, dpi, 96) - MulDiv(28, dpi, 96), MulDiv(14, dpi, 96), settings_colors.accent);
    // OFF in dark mode: the rail keeps its hairline fill and the knob is softened. Geometry at
    // 96 DPI: 44 DIP control, 34x17 track right-aligned (ox=10), 3 DIP pad, 11 DIP knob at x=13..24.
    // Sample the knob centre (19) and an interior rail pixel with no thumb (36).
    {
        const SettingsPalette saved_switch = settings_colors;
        settings_colors = settings_palette(TRUE, FALSE);
        SendMessageW(auto_dl, BM_SETCHECK, BST_UNCHECKED, 0);
        RECT sb;
        assert(GetClientRect(auto_dl, &sb));
        int mid_y = (sb.top + sb.bottom) / 2;
        assert_rendered_pixel(auto_dl, MulDiv(8, dpi, 96), mid_y, settings_colors.card);
        assert_rendered_pixel(auto_dl, MulDiv(36, dpi, 96), mid_y, settings_colors.card_edge);
        assert_rendered_pixel(auto_dl, MulDiv(19, dpi, 96), mid_y, settings_colors.ink);
        settings_colors = saved_switch;
    }
    SendMessageW(auto_dl, BM_SETCHECK, BST_CHECKED, 0);
    // The switch keeps its 44x28 click target but paints a slimmer 34x17 track.
    {
        RECT sb;
        assert(GetClientRect(auto_dl, &sb));
        assert(sb.right - sb.left == MulDiv(44, dpi, 96) && sb.bottom - sb.top == MulDiv(28, dpi, 96));
        assert_rendered_pixel(auto_dl, MulDiv(8, dpi, 96), (sb.top + sb.bottom) / 2, settings_colors.card);
        assert_rendered_pixel(auto_dl, MulDiv(12, dpi, 96), (sb.top + sb.bottom) / 2, settings_colors.accent);
    }
    assert_rendered_pixel(banner, MulDiv(10, dpi, 96), MulDiv(10, dpi, 96), settings_colors.banner);
    assert_rendered_pixel(restart, MulDiv(10, dpi, 96), MulDiv(10, dpi, 96), settings_colors.accent);
    settings_button_draw_test(restart, dpi);
    settings_hover_test(restart, 0);
    settings_hover_test(channel, 1);
    settings_hover_test(auto_dl, 0);
    settings_colors = settings_palette(FALSE, TRUE);
    settings_hover_test(restart, 1);
    settings_colors = settings_palette(FALSE, FALSE);

    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetActiveWindow(window);
    SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
    SetFocus(nav_general);
    assert(GetFocus() == nav_general);
    assert(!(SendMessageW(nav_general, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS));
    // Focus ring hugs the painted 30 DIP nav band (1 px inside it), not the 36 DIP click row,
    // and never fills the idle tab as selected.
    // Do not move the user's cursor: unselected nav paints hover if the live cursor happens to
    // rest over it (desktop_win.c: hot && !hc ? c->hover : bg), never the selected active fill.
    // Selected nav in non-HC ignores hover and only leaves active when BST_PUSHED is set.
    RECT nav_rect;
    assert(GetClientRect(nav_general, &nav_rect));
    int nav_band_top = (nav_rect.bottom - nav_rect.top - MulDiv(30, dpi, 96)) / 2;
    assert(nav_band_top > 0);
    assert_rendered_pixel(nav_general, (nav_rect.left + nav_rect.right) / 2, nav_band_top + 1,
                          settings_colors.focus);
    assert(settings_colors.sidebar != settings_colors.active &&
           settings_colors.hover != settings_colors.active);
    COLORREF general_fill = sample_rendered_pixel(nav_general, MulDiv(6, dpi, 96), MulDiv(6, dpi, 96));
    assert(general_fill != settings_colors.active);
    assert(general_fill == settings_colors.sidebar || general_fill == settings_colors.hover);
    assert(!(SendMessageW(nav_update, BM_GETSTATE, 0, 0) & BST_PUSHED));
    COLORREF update_fill = sample_rendered_pixel(nav_update, MulDiv(6, dpi, 96), MulDiv(6, dpi, 96));
    assert(update_fill == settings_colors.active && update_fill != general_fill);

    // High Contrast popup colors must come from Windows system colors.
    settings_colors = settings_palette(FALSE, TRUE);
    assert(sg_settings_popup_color(0) == GetSysColor(COLOR_WINDOW));
    assert(sg_settings_popup_color(1) == GetSysColor(COLOR_HIGHLIGHT));
    assert(sg_settings_popup_color(2) == GetSysColor(COLOR_WINDOWTEXT));
    assert(sg_settings_popup_color(3) == GetSysColor(COLOR_WINDOWTEXT));
    assert(sg_settings_popup_color(4) == GetSysColor(COLOR_HIGHLIGHTTEXT));
    assert(sg_settings_popup_color(5) == GetSysColor(COLOR_GRAYTEXT));

    settings_colors = saved_palette;
    settings_colors_ready = saved_ready;
    assert(DestroyWindow(window));
}

static void settings_caption_test(void) {
    // The same icon group must be usable by Explorer and by the window/tray loader,
    // and the embedded manifest must enable ComCtl32 v6 custom draw.
    assert(FindResourceW(instance, MAKEINTRESOURCEW(IDI_SHIGUANG), RT_GROUP_ICON));
    assert(FindResourceW(instance, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24)));
    small_icon = load_app_icon(SM_CXSMICON);
    large_icon = load_app_icon(SM_CXICON);
    assert(small_icon && large_icon);
    const WNDCLASSW cls = {.lpfnWndProc = DefWindowProcW, .hInstance = instance,
                           .lpszClassName = L"Shiguang.Test.Settings"};
    assert(RegisterClassW(&cls));
    MONITORINFO monitor = {.cbSize = sizeof monitor};
    assert(GetMonitorInfoW(MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor));
    RECT work = monitor.rcWork;
    HWND window = CreateWindowExW(0, cls.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW,
        work.left, work.top, 570, 350, NULL, NULL, instance, NULL);
    RECT content, after, frame;
    assert(window && GetClientRect(window, &content) && sg_bind_settings(window));
    assert(!IsWindowVisible(window));
    assert((HICON)SendMessageW(window, WM_GETICON, ICON_SMALL, 0) == small_icon);
    assert((HICON)SendMessageW(window, WM_GETICON, ICON_BIG, 0) == large_icon);
    assert(GetClientRect(window, &after) && EqualRect(&content, &after));
    LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    assert(!(style & (WS_MAXIMIZEBOX | WS_THICKFRAME | WS_DLGFRAME)));
    assert((style & (WS_SYSMENU | WS_MINIMIZEBOX)) == (WS_SYSMENU | WS_MINIMIZEBOX));
    HWND title = CreateWindowExW(0, L"STATIC", L"拾光截图 · 设置", WS_CHILD | WS_VISIBLE,
        0, 0, 482, 44, window, NULL, instance, NULL);
    HWND min = CreateWindowExW(0, L"BUTTON", L"最小化", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        482, 0, 44, 44, window, NULL, instance, NULL);
    HWND close = CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        526, 0, 44, 44, window, NULL, instance, NULL);
    int dpi = (int)GetDpiForWindow(window);
    if (!dpi) dpi = 96;
    HWND toggle = CreateWindowExW(0, L"BUTTON", L"登录 Windows 时启动拾光",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        20, MulDiv(60, dpi, 96), MulDiv(320, dpi, 96), MulDiv(32, dpi, 96),
        window, NULL, instance, NULL);
    assert(title && min && close && toggle);
    show_settings();
    assert(settings_title == title && IsWindowVisible(window));
    assert(GetWindowRect(window, &frame));
    assert(abs((frame.left - work.left) - (work.right - frame.right)) <= 1 &&
           abs((frame.top - work.top) - (work.bottom - frame.bottom)) <= 1 &&
           "settings frame must open centered in the monitor work area");
    RECT header, min_rect;
    assert(GetWindowRect(title, &header) && GetWindowRect(min, &min_rect));
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(header.left + 20, header.top + 20)) == HTCAPTION);
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(header.left + 90, header.top + 20)) == HTCAPTION);
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(header.right - 20, header.top + 20)) == HTCAPTION);
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(min_rect.left + 20, min_rect.top + 20)) == HTCLIENT);
    RECT close_rect;
    assert(GetWindowRect(close, &close_rect));
    assert(min_rect.right - min_rect.left == close_rect.right - close_rect.left);
    assert(min_rect.bottom - min_rect.top == close_rect.bottom - close_rect.top);
    assert(min_rect.right - min_rect.left >= 42 && min_rect.bottom - min_rect.top >= 36);
    assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(close_rect.left + 20, close_rect.top + 20)) == HTCLIENT);

    assert((GetWindowLongPtrW(toggle, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX);
    assert(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    SetActiveWindow(window);
    SetFocus(toggle);
    SendMessageW(toggle, BM_CLICK, 0, 0);
    assert(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED);
    HDC probe = CreateCompatibleDC(NULL);
    RECT bounds;
    assert(probe && GetClientRect(toggle, &bounds));
    BITMAPINFO info = bitmap_info(bounds.right, bounds.bottom);
    void *bits;
    HBITMAP dib = CreateDIBSection(probe, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    assert(dib);
    HGDIOBJ previous = SelectObject(probe, dib);
    SendMessageW(toggle, WM_PRINTCLIENT, (WPARAM)probe, PRF_CLIENT);
    COLORREF track = GetPixel(probe, bounds.right - MulDiv(28, dpi, 96), bounds.bottom / 2);
    assert(track == settings_colors.accent);
    SelectObject(probe, previous);
    DeleteObject(dib);
    DeleteDC(probe);
    EnableWindow(toggle, FALSE);
    assert(!IsWindowEnabled(toggle) && SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED);

    MSG message;
    sg_update_set_available(0);
    SendMessageW(owner, COMMAND_MSG, CMD_UPDATE, 0);
    assert(!PeekMessageW(&message, window, SG_UPDATE_MESSAGE, SG_UPDATE_MESSAGE, PM_REMOVE));
    sg_update_set_available(1);
    SendMessageW(owner, COMMAND_MSG, CMD_UPDATE, 0);
    assert(PeekMessageW(&message, window, SG_UPDATE_MESSAGE, SG_UPDATE_MESSAGE, PM_REMOVE));
    assert(message.wParam == 1);
    sg_update_set_available(0);

    // Move the shown window as a user could, then exercise both ways of reopening it.
    assert(SetWindowPos(window, NULL, frame.left - 24, frame.top - 24, 0, 0,
                        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE));
    RECT moved;
    assert(GetWindowRect(window, &moved) && !EqualRect(&frame, &moved));
    sg_settings_caption(0);
    assert(PeekMessageW(&message, window, WM_SYSCOMMAND, WM_SYSCOMMAND, PM_REMOVE));
    DispatchMessageW(&message);
    assert(IsIconic(window));
    show_settings();
    assert(!IsIconic(window) && IsWindowVisible(window));
    assert(GetWindowRect(window, &after) && EqualRect(&moved, &after));

    tray_ready = TRUE;  // Use the real close handler without installing a tray icon.
    sg_settings_caption(1);
    assert(PeekMessageW(&message, window, WM_CLOSE, WM_CLOSE, PM_REMOVE));
    DispatchMessageW(&message);
    assert(IsWindow(window) && !IsWindowVisible(window));
    show_settings();
    assert(IsWindowVisible(window) && GetWindowRect(window, &after) && EqualRect(&moved, &after));
    tray_ready = FALSE;
    assert(DestroyWindow(window));
    settings_nested_style_test();
}

static void startup_test(void) {
    GUID id;
    WCHAR guid[40], path[96];
    assert(CoCreateGuid(&id) == S_OK && StringFromGUID2(&id, guid, ARRAYSIZE(guid)));
    assert(swprintf(path, ARRAYSIZE(path), L"Software\\Shiguang.Test.Startup-%ls", guid) > 0);
    HKEY key, readonly;
    DWORD created;
    assert(RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, REG_OPTION_VOLATILE,
        KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &key, &created) == ERROR_SUCCESS);
    assert(created == REG_CREATED_NEW_KEY);
    assert(RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &readonly) == ERROR_SUCCESS);

    const WCHAR exe[] = L"C:\\应用 程序\\拾光.exe", expected[] = L"\"C:\\应用 程序\\拾光.exe\" --startup";
    WCHAR command[260], stored[260];
    assert(startup_command(exe, command) && !wcscmp(expected, command));
    assert(!startup_command(L"C:\\bad\"name.exe", stored));
    assert(startup_state(key, command) == STARTUP_OFF);
    assert(startup_apply(readonly, command, TRUE) == ERROR_ACCESS_DENIED);
    assert(startup_state(key, command) == STARTUP_OFF);
    assert(startup_apply(key, command, TRUE) == ERROR_SUCCESS);
    assert(startup_apply(readonly, command, TRUE) == ERROR_SUCCESS); // no second write
    assert(startup_state(key, command) == STARTUP_ON);
    DWORD bytes = sizeof stored, type;
    assert(RegQueryValueExW(key, STARTUP_NAME, NULL, &type, (BYTE *)stored, &bytes) == ERROR_SUCCESS);
    assert(type == REG_SZ && bytes == sizeof expected && !memcmp(stored, expected, bytes));
    assert(startup_apply(readonly, command, FALSE) == ERROR_ACCESS_DENIED);
    assert(startup_state(key, command) == STARTUP_ON);

    // A different path or a non-string entry is not ours to replace or delete.
    const WCHAR moved[] = L"\"D:\\moved\\拾光.exe\" --startup";
    assert(startup_state(key, moved) == STARTUP_FOREIGN);
    assert(startup_apply(key, moved, TRUE) == ERROR_ALREADY_EXISTS);
    assert(startup_apply(key, moved, FALSE) == ERROR_ALREADY_EXISTS);
    assert(startup_state(key, command) == STARTUP_ON);
    assert(startup_apply(key, command, FALSE) == ERROR_SUCCESS);
    assert(startup_apply(readonly, command, FALSE) == ERROR_SUCCESS);
    DWORD marker = 42;
    assert(RegSetValueExW(key, STARTUP_NAME, 0, REG_DWORD, (BYTE *)&marker, sizeof marker) == ERROR_SUCCESS);
    assert(startup_state(key, command) == STARTUP_FOREIGN);
    assert(startup_apply(key, command, FALSE) == ERROR_ALREADY_EXISTS);
    DWORD read_marker = 0;
    bytes = sizeof read_marker;
    assert(RegQueryValueExW(key, STARTUP_NAME, NULL, &type, (BYTE *)&read_marker, &bytes) == ERROR_SUCCESS);
    assert(type == REG_DWORD && read_marker == marker);
    assert(RegCloseKey(readonly) == ERROR_SUCCESS && RegCloseKey(key) == ERROR_SUCCESS);
    assert(RegDeleteKeyW(HKEY_CURRENT_USER, path) == ERROR_SUCCESS);
}

static void update_busy_test(void) {
    assert(phase == IDLE && sg_update_can_restart());
    for (enum Phase candidate = PREPARING; candidate <= DRAINING; ++candidate) {
        phase = candidate;
        assert(!sg_update_can_restart());
    }
    phase = IDLE;
    menu_open = TRUE;
    assert(!sg_update_can_restart());
    menu_open = FALSE;
    // Nonzero hook alone reserves the recorder, before/after actual key input.
    recording_hook = (HHOOK)(UINT_PTR)1;
    assert(!sg_update_can_restart());
    recording_hook = NULL;
    assert(sg_update_can_restart());
}

int main(int argc, char **argv) {
    assert(argc == 2);
    assert(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) ||
        AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    // Do not register the app's capture shortcut, show a tray icon, or use its mutex.
    instance = GetModuleHandleW(NULL);
    const WNDCLASSW controller = {.lpfnWndProc = owner_proc, .hInstance = instance,
                                  .lpszClassName = OWNER_CLASS};
    const WNDCLASSW overlay = {.lpfnWndProc = overlay_proc, .hInstance = instance,
                               .lpszClassName = CAPTURE_CLASS};
    assert(SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)));
    INITCOMMONCONTROLSEX controls = {.dwSize = sizeof controls, .dwICC = ICC_WIN95_CLASSES};
    assert(InitCommonControlsEx(&controls) && register_panel(instance));
    assert(RegisterClassW(&controller) && RegisterClassW(&overlay));
    owner = CreateWindowExW(0, OWNER_CLASS, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    assert(owner);
    if (!strcmp(argv[1], "save")) save_test();
    else if (!strcmp(argv[1], "hotkey")) hotkey_test();
    else if (!strcmp(argv[1], "preview")) { preview_test(); selection_preview_test(); preview_frame_test(); }
    else if (!strcmp(argv[1], "replace")) replace_test();
    else if (!strcmp(argv[1], "edit")) edit_test();
    else if (!strcmp(argv[1], "save-edit")) save_editor_test();
    else if (!strcmp(argv[1], "settings-caption")) settings_caption_test();
    else if (!strcmp(argv[1], "startup")) startup_test();
    else if (!strcmp(argv[1], "update-busy")) update_busy_test();
    else assert(!"unknown Windows regression case");
    sg_stop();
    CoUninitialize();
    printf("%s regression passed\n", argv[1]);
}
