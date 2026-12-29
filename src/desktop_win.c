#define UNICODE
#include "desktop_win.h"
#include "export_win.h"
#include "clipboard_sequence.h"
#include "../sharing/native/sharing.h"
#include "editor_win.h"
#include "ui_draw_win.h"
#include "shiguang_icon.h"
#include <commctrl.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <oleidl.h>
#include <wincrypt.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define APP_TITLE L"拾光截图"
#define REG_KEY L"Software\\Shiguang"
#define OWNER_CLASS L"Shiguang.Controller"
#define CAPTURE_CLASS L"Shiguang.FrozenMonitor"
enum { TRAY_MSG = WM_APP + 1, COMMAND_MSG, PREVIEW_WAKE, HOTKEY_A = 1, HOTKEY_B = 2, HOTKEY_CANCEL = 3 };
enum { CMD_CAPTURE = 1, CMD_COPY, CMD_SAVE, CMD_SETTINGS, CMD_EXIT, CMD_UPDATE, CMD_SHARE, CMD_ASK_EXIT };
enum { UPDATE_TIMER = 1, SHARE_RETRY_TIMER, TRAY_CAPTURE_TIMER };
enum { TRAY_SELECTION_FADE_MS = 300 };
enum Phase { IDLE, WAITING_FOR_MENU, PREPARING, SELECTING, EDITING, OUTPUT, DRAINING };
enum { MAX_DISPLAYS = 64 };

typedef struct {
    HMONITOR monitor;
    Rect bounds;
} Monitor;

typedef struct {
    Monitor items[MAX_DISPLAYS];
    size_t count;
} Layout;

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    HWND window;
    HFONT hint_font;
} Surface;

static HINSTANCE instance;
static HANDLE single_instance;
static HWND owner, settings;
static BOOL com, tray_ready, menu_open, update_available;
static UINT taskbar_created;
static BOOL share_listener, sharing_shown;
static ClipSequence clip;
static uint32_t shortcut = HOTKEY_DEFAULT;
static int active_hotkey;
static BOOL recording_hotkey;
static HHOOK recording_hook;
static enum Phase phase;
static ULONGLONG tray_capture_deadline;
static BOOL layout_invalid, dragging, escape_registered, preview_failed;
static unsigned paint_depth;
static BOOL wide_desktop;
static POINT anchor;
static Rect selection, desktop_bounds, adjust_area;
static POINT adjust_anchor;
static int adjust_mode;
static EditPoint mark_origin; // Fixed when the editor opens, independent of later cuts.
static Layout layout;
static Surface surfaces[MAX_DISPLAYS];
static Frame frames[MAX_DISPLAYS];
static Image recent, base;
static Canvas canvas, shade, preview;
static History history;
static Mark draft;
static BOOL drawing, composition_dirty, ime_composing;
static HWND text_input;
static HFONT text_font;
static Panel toolbar, popup;
static Dock bar_dock;
static Rect bar_screen, escape_hint;
static size_t bar_monitor;
static int editor_gap, edit_color;
static Tool tool, shape;
static HICON small_icon, large_icon;

static BOOL capture_active(void) { return phase == SELECTING || phase == EDITING; }
static void editor_action(int action);
static void begin_editor(HWND focus);
static BOOL start_adjustment(HWND w, int mode, POINT p);
static void capture_escape(void);

static void drain_hotkeys(void) {
    MSG message;
    for (unsigned n = 0; n < 64; ++n) {
        if (!PeekMessageW(&message, owner, WM_HOTKEY, WM_HOTKEY, PM_REMOVE | PM_QS_POSTMESSAGE)) {
            phase = IDLE;
            return;
        }
        if (message.message == WM_QUIT) {
            PostQuitMessage((int)message.wParam);
            return;
        }
    }
    // At exactly the budget the queue may already be empty. Do not sacrifice
    // the first new hotkey just to wake an otherwise idle message loop.
    if (!PeekMessageW(&message, owner, WM_HOTKEY, WM_HOTKEY, PM_NOREMOVE | PM_QS_POSTMESSAGE))
        phase = IDLE;
}

static void idle(void) {
    phase = DRAINING;
    drain_hotkeys();
}

static void cancel_capture(void);

void sg_after_dispatch(void) {
    if (paint_depth) return;
    if (capture_active() && (preview_failed || layout_invalid)) cancel_capture();
    if (phase == DRAINING) drain_hotkeys();
}

static NOTIFYICONDATAW tray_data(void) {
    NOTIFYICONDATAW data = {.cbSize = sizeof data, .hWnd = owner, .uID = 1};
    return data;
}

static void notice(const wchar_t *message) {
    if (!tray_ready) return;
    NOTIFYICONDATAW data = tray_data();
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_WARNING;
    wcscpy(data.szInfoTitle, APP_TITLE);
    wcsncpy(data.szInfo, message, ARRAYSIZE(data.szInfo) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

static BOOL add_tray(void) {
    NOTIFYICONDATAW data = tray_data();
    data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    data.uCallbackMessage = TRAY_MSG;
    data.hIcon = small_icon;
    wcscpy(data.szTip, sharing_shown ? L"拾光截图 · 跨设备共享中" : APP_TITLE);
    if (!Shell_NotifyIconW(NIM_ADD, &data)) return FALSE;
    data.uVersion = NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION, &data)) return TRUE;
    Shell_NotifyIconW(NIM_DELETE, &data);
    return FALSE;
}

static void invalidate_theme_windows(void) {
    if (settings) RedrawWindow(settings, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    if (toolbar.window) RedrawWindow(toolbar.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
    if (popup.window) RedrawWindow(popup.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
    if (text_input) InvalidateRect(text_input, NULL, TRUE);
    for (size_t i = 0; i < layout.count; ++i)
        if (surfaces[i].window) InvalidateRect(surfaces[i].window, NULL, FALSE);
}

static HICON app_icon_at_size(int side) {
    // LoadImageW can fail when the module path has an extended-length prefix.
    HRSRC group = FindResourceW(instance, MAKEINTRESOURCEW(IDI_SHIGUANG), RT_GROUP_ICON);
    PBYTE icons = group ? LockResource(LoadResource(instance, group)) : NULL;
    if (!icons) return NULL;
    int id = LookupIconIdFromDirectoryEx(icons, TRUE, side, side, LR_DEFAULTCOLOR);
    HRSRC icon = id ? FindResourceW(instance, MAKEINTRESOURCEW(id), RT_ICON) : NULL;
    PBYTE bytes = icon ? LockResource(LoadResource(instance, icon)) : NULL;
    if (!bytes) return NULL;
    return CreateIconFromResourceEx(bytes, SizeofResource(instance, icon), TRUE,
                                    0x00030000, side, side, LR_DEFAULTCOLOR);
}

static HICON load_app_icon(int metric) {
    return app_icon_at_size(GetSystemMetrics(metric));
}

static BOOL refresh_settings_palette(void);
static void invalidate_select_popups(void);

static void sync_ui_theme(void) {
    BOOL toolbar_changed = refresh_ui_palette();
    BOOL settings_changed = refresh_settings_palette();
    if (toolbar_changed || settings_changed) {
        invalidate_theme_windows();
        invalidate_select_popups();
        if (settings) PostMessageW(settings, SG_TRAY_MESSAGE, (WPARAM)tray_ready, 0);
    }
}

static BOOL register_hotkey(int id, uint32_t chord) {
    return RegisterHotKey(owner, id, (chord >> 8) | MOD_NOREPEAT, chord & 255);
}

uint32_t sg_hotkey(void) { return active_hotkey ? shortcut : 0; }

static uint32_t key_chord(unsigned key, BOOL asynchronous) {
    if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU || key == VK_LWIN || key == VK_RWIN ||
        (key >= VK_LSHIFT && key <= VK_RMENU)) return 0;
    SHORT (WINAPI *pressed)(int) = asynchronous ? GetAsyncKeyState : GetKeyState;
    UINT mods = (pressed(VK_SHIFT) < 0 ? MOD_SHIFT : 0) |
                (pressed(VK_CONTROL) < 0 ? MOD_CONTROL : 0) |
                (pressed(VK_MENU) < 0 ? MOD_ALT : 0) |
                (pressed(VK_LWIN) < 0 || pressed(VK_RWIN) < 0 ? MOD_WIN : 0);
    return (mods << 8) | key;
}

static LRESULT CALLBACK record_key(int code, WPARAM msg, LPARAM data) {
    // Windows routes an occupied chord to its WM_HOTKEY owner before normal
    // key messages. Intercept only the explicit, foreground recording gesture.
    if (code == HC_ACTION && recording_hotkey && settings &&
        GetForegroundWindow() == settings && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        DWORD key = ((const KBDLLHOOKSTRUCT *)data)->vkCode;
        uint32_t chord = key_chord(key, TRUE);
        if ((key == VK_ESCAPE || chord) &&
            PostMessageW(settings, SG_RECORD_MESSAGE, key == VK_ESCAPE ? 0 : chord, 0)) {
            recording_hotkey = FALSE;
            return 1;
        }
    }
    return CallNextHookEx(NULL, code, msg, data);
}

int sg_record_hotkey(int recording) {
    if (!recording) {
        recording_hotkey = FALSE;
        if (recording_hook) UnhookWindowsHookEx(recording_hook);
        recording_hook = NULL;
        return 1;
    }
    if (!settings || GetForegroundWindow() != settings) return 0;
    if (!recording_hook)
        recording_hook = SetWindowsHookExW(WH_KEYBOARD_LL, record_key, instance, 0);
    recording_hotkey = recording_hook != NULL;
    return recording_hotkey;
}

int sg_set_hotkey(uint32_t chord) {
    if (!valid_hotkey(chord)) return 3;
    if (phase != IDLE) return 4;
    if (sg_hotkey() == chord) return 0;
    int next_id = active_hotkey == HOTKEY_A ? HOTKEY_B : HOTKEY_A;
    if (!register_hotkey(next_id, chord))
        return GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED ? 1 : 4;
    DWORD value = HOTKEY_TAG | chord;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, REG_KEY, L"Hotkey", REG_DWORD,
                       &value, sizeof value) != ERROR_SUCCESS) {
        UnregisterHotKey(owner, next_id);
        return 2;
    }
    if (active_hotkey) UnregisterHotKey(owner, active_hotkey);
    active_hotkey = next_id;
    shortcut = chord;
    return 0;
}

// The app owns only an exact command for this executable, never Windows'
// StartupApproved state or another installation's Run entry.
#define STARTUP_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define STARTUP_NAME L"Shiguang.Screenshot"
enum StartupState { STARTUP_OFF, STARTUP_ON, STARTUP_FOREIGN, STARTUP_UNKNOWN };
enum { STARTUP_COMMAND_CAP = 260 };

static BOOL startup_command(const WCHAR *exe, WCHAR out[STARTUP_COMMAND_CAP]) {
    if (!*exe || wcschr(exe, L'"') || wcslen(exe) + ARRAYSIZE(L"\"\" --startup") > STARTUP_COMMAND_CAP)
        return FALSE;
    return swprintf(out, STARTUP_COMMAND_CAP, L"\"%ls\" --startup", exe) > 0;
}

static BOOL current_startup_command(WCHAR out[STARTUP_COMMAND_CAP]) {
    WCHAR exe[STARTUP_COMMAND_CAP];
    DWORD size = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    return size && size < ARRAYSIZE(exe) && startup_command(exe, out);
}

static enum StartupState startup_state(HKEY key, const WCHAR *command) {
    WCHAR stored[STARTUP_COMMAND_CAP];
    DWORD type = 0, bytes = sizeof stored;
    LSTATUS status = RegQueryValueExW(key, STARTUP_NAME, NULL, &type, (BYTE *)stored, &bytes);
    if (status == ERROR_FILE_NOT_FOUND) return STARTUP_OFF;
    if (status == ERROR_MORE_DATA) return STARTUP_FOREIGN;
    if (status != ERROR_SUCCESS) return STARTUP_UNKNOWN;
    size_t expected = (wcslen(command) + 1) * sizeof(WCHAR);
    return type == REG_SZ && bytes == expected && !memcmp(stored, command, expected)
        ? STARTUP_ON : STARTUP_FOREIGN;
}

static LSTATUS startup_apply(HKEY key, const WCHAR *command, BOOL enable) {
    enum StartupState state = startup_state(key, command);
    if (state == STARTUP_UNKNOWN) return ERROR_READ_FAULT;
    if (state == STARTUP_FOREIGN) return ERROR_ALREADY_EXISTS;
    if ((state == STARTUP_ON) == enable) return ERROR_SUCCESS;
    if (!enable) return RegDeleteValueW(key, STARTUP_NAME);
    return RegSetValueExW(key, STARTUP_NAME, 0, REG_SZ, (const BYTE *)command,
                         (DWORD)((wcslen(command) + 1) * sizeof(WCHAR)));
}

int sg_startup_state(void) {
    WCHAR command[STARTUP_COMMAND_CAP];
    if (!current_startup_command(command)) return STARTUP_UNKNOWN;
    HKEY key;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, STARTUP_KEY, 0, KEY_QUERY_VALUE, &key);
    if (status == ERROR_FILE_NOT_FOUND) return STARTUP_OFF;
    if (status != ERROR_SUCCESS) return STARTUP_UNKNOWN;
    int state = startup_state(key, command);
    RegCloseKey(key);
    return state;
}

int sg_set_startup(int enable) {
    WCHAR command[STARTUP_COMMAND_CAP];
    if (!current_startup_command(command)) return 0;
    HKEY key;
    REGSAM access = KEY_QUERY_VALUE | KEY_SET_VALUE;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, STARTUP_KEY, 0, access, &key);
    if (status == ERROR_FILE_NOT_FOUND) {
        if (!enable) return 1;
        status = RegCreateKeyExW(HKEY_CURRENT_USER, STARTUP_KEY, 0, NULL, REG_OPTION_NON_VOLATILE,
                                 access, NULL, &key, NULL);
    }
    if (status != ERROR_SUCCESS) return 0;
    status = startup_apply(key, command, enable != 0);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

static BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC ignored, LPRECT r, LPARAM arg) {
    (void)ignored;
    Layout *out = (Layout *)arg;
    if (!out || !r || out->count == MAX_DISPLAYS) return FALSE;
    if (r->right <= r->left || r->bottom <= r->top) return TRUE;
    out->items[out->count++] = (Monitor){monitor, {r->left, r->top, r->right, r->bottom}};
    return TRUE;
}

static BOOL read_layout(Layout *out) {
    out->count = 0;
    return EnumDisplayMonitors(NULL, NULL, collect_monitor, (LPARAM)out) && out->count != 0;
}

static BOOL same_rect(Rect a, Rect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static BOOL unchanged_layout(void) {
    Layout now;
    if (!read_layout(&now) || now.count != layout.count) return FALSE;
    for (size_t i = 0; i < layout.count; ++i) {
        BOOL found = FALSE;
        for (size_t j = 0; j < now.count; ++j)
            if (layout.items[i].monitor == now.items[j].monitor &&
                same_rect(layout.items[i].bounds, now.items[j].bounds)) found = TRUE;
        if (!found) return FALSE;
    }
    return TRUE;
}

static BITMAPINFO bitmap_info(int width, int height) {
    return (BITMAPINFO){.bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER), .biWidth = width, .biHeight = -height,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
}

static BOOL create_surface(HDC screen, size_t i) {
    Rect b = layout.items[i].bounds;
    int64_t w = (int64_t)b.right - b.left, h = (int64_t)b.bottom - b.top;
    if (!image_bytes(w, h)) return FALSE;
    Surface *s = &surfaces[i];
    s->dc = CreateCompatibleDC(screen);
    if (!s->dc) return FALSE;
    BITMAPINFO info = bitmap_info((int)w, (int)h);
    void *pixels;
    s->bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (!s->bitmap) return FALSE;
    s->previous = SelectObject(s->dc, s->bitmap);
    if (!s->previous) return FALSE;
    if (!BitBlt(s->dc, 0, 0, (int)w, (int)h, screen, b.left, b.top, SRCCOPY | CAPTUREBLT))
        return FALSE;
    frames[i] = (Frame){b, pixels};
    return TRUE;
}

static BOOL open_shade(void) {
    if (!canvas_open(&shade, &(Image){.width = 1, .height = 1})) {
        canvas_close(&shade);
        return FALSE;
    }
    memset(shade.image.bgra, 0, 4);
    return TRUE;
}

static BOOL open_preview(int width, int height) {
    return image_bytes(width, height) &&
        canvas_open(&preview, &(Image){.width = width, .height = height});
}

static BOOL freeze_desktop(void) {
    if (!read_layout(&layout)) return FALSE;
    Rect extent = layout.items[0].bounds;
    for (size_t i = 1; i < layout.count; ++i) {
        Rect b = layout.items[i].bounds;
        if (b.left < extent.left) extent.left = b.left;
        if (b.top < extent.top) extent.top = b.top;
        if (b.right > extent.right) extent.right = b.right;
        if (b.bottom > extent.bottom) extent.bottom = b.bottom;
    }
    int64_t w = (int64_t)extent.right - extent.left, h = (int64_t)extent.bottom - extent.top;
    if (w > INT_MAX || h > INT_MAX) return FALSE;
    desktop_bounds = extent;
    wide_desktop = w > INT16_MAX || h > INT16_MAX;
    HDC screen = GetDC(NULL);
    if (!screen) return FALSE;
    BOOL ok = TRUE;
    int max_width = 0, max_height = 0;
    for (size_t i = 0; ok && i < layout.count; ++i) {
        Rect b = layout.items[i].bounds;
        int width = b.right - b.left, height = b.bottom - b.top;
        if (width > max_width) max_width = width;
        if (height > max_height) max_height = height;
        ok = create_surface(screen, i);
    }
    ok = GdiFlush() && ok && open_shade() && open_preview(max_width, max_height);
    ReleaseDC(NULL, screen);
    return ok;
}

static void close_text(void) {
    HWND w = text_input;
    text_input = NULL;
    ime_composing = FALSE;
    if (w) DestroyWindow(w);
    if (text_font) DeleteObject(text_font);
    text_font = NULL;
}

static void close_overlays(void) {
    dragging = drawing = FALSE;
    adjust_mode = 0;
    close_text();
    close_panel(&popup);
    close_panel(&toolbar);
    escape_hint = (Rect){0};
    canvas_close(&canvas);
    canvas_close(&shade);
    canvas_close(&preview);
    history_clear(&history);
    mark_clear(&draft);
    free(base.bgra);
    base = (Image){0};
    if (escape_registered) {
        UnregisterHotKey(owner, HOTKEY_CANCEL);
        escape_registered = FALSE;
    }
    HWND captured = GetCapture();
    for (size_t i = 0; captured && i < layout.count; ++i) {
        if (surfaces[i].window == captured) {
            ReleaseCapture();
            break;
        }
    }
    for (size_t i = 0; i < layout.count; ++i) {
        Surface *s = &surfaces[i];
        if (s->window) DestroyWindow(s->window);
        if (s->hint_font) DeleteObject(s->hint_font);
        if (s->previous) SelectObject(s->dc, s->previous);
        if (s->bitmap) DeleteObject(s->bitmap);
        if (s->dc) DeleteDC(s->dc);
        *s = (Surface){0};
        frames[i] = (Frame){0};
    }
    layout.count = 0;
}

static void preview_failure(void) {
    if (!preview_failed) {
        preview_failed = TRUE;
        PostMessageW(owner, PREVIEW_WAKE, 0, 0);
    }
}

static void cancel_capture(void) {
    if (phase == WAITING_FOR_MENU) {
        KillTimer(owner, TRAY_CAPTURE_TIMER);
        idle();
        return;
    }
    if (phase == PREPARING || paint_depth || (phase == OUTPUT && base.bgra)) {
        layout_invalid = TRUE;
        PostMessageW(owner, PREVIEW_WAKE, 0, 0);
        return;
    }
    if (!capture_active()) return;
    phase = OUTPUT; // ReleaseCapture/DestroyWindow can dispatch synchronous notifications.
    close_overlays();
    if (preview_failed) notice(L"无法绘制截图预览，已取消截图。");
    idle();
}

static BOOL flush_overlays(void) {
    // UpdateWindow sends WM_PAINT synchronously. Keep its surfaces alive through
    // the whole pass and re-check the latch before arming or committing.
    ++paint_depth;
    for (size_t i = 0; !preview_failed && !layout_invalid && i < layout.count; ++i)
        if (!UpdateWindow(surfaces[i].window)) preview_failure();
    --paint_depth;
    return !preview_failed && !layout_invalid;
}

static void copy_recent(void) {
    if (!publish_image(owner, &recent))
        notice(L"无法写入剪贴板。截图已保留，可从托盘重试复制或另存 PNG。");

}

static void invalidate_selection(Rect r) {
    for (size_t i = 0; i < layout.count; ++i) {
        Rect b = frames[i].bounds, clip = intersect_rect(r, b);
        if (rect_empty(clip)) continue;
        RECT local = {clip.left - b.left, clip.top - b.top, clip.right - b.left, clip.bottom - b.top};
        if (!InvalidateRect(surfaces[i].window, &local, FALSE)) preview_failure();
    }
}

static Rect visible_selection(void) {
    return adjust_mode ? adjust_area : selection;
}

static Rect grip_rect(EditPoint p) {
    return (Rect){p.x - GRIP_RADIUS, p.y - GRIP_RADIUS,
                  p.x + GRIP_RADIUS + 1, p.y + GRIP_RADIUS + 1};
}

static void invalidate_grips(Rect area) {
    EditPoint grips[SELECTION_GRIPS];
    selection_grips(area, desktop_bounds, grips);
    for (int i = 0; i < SELECTION_GRIPS; ++i) invalidate_selection(grip_rect(grips[i]));
}

static void position_hint(BOOL editing) {
    invalidate_selection(escape_hint);
    escape_hint = (Rect){0};
    Rect area = visible_selection();
    if (rect_empty(area)) return;
    for (size_t i = 0; i < layout.count; ++i) {
        Rect b = frames[i].bounds;
        if (area.left < b.left || area.left >= b.right || area.top > b.bottom) continue;
        int dpi = (int)GetDpiForWindow(surfaces[i].window);
        if (!dpi) dpi = 96;
        int w = MulDiv(108, dpi, 96), h = MulDiv(24, dpi, 96);
        int gap = MulDiv(5, dpi, 96);
        int x = area.left, y = area.top - h - gap;
        if (b.right - b.left < w || b.bottom - b.top < h) continue;
        if (x > b.right - w) x = b.right - w;
        if (y < b.top) y = b.top + gap;
        if (y > b.bottom - h) continue;
        Rect hint = {x, y, x + w, y + h};
        if (editing && !rect_empty(intersect_rect(hint, bar_dock.bounds))) continue;
        escape_hint = hint;
        invalidate_selection(hint);
        break;
    }
}

static BOOL pointer_position(HWND window, LPARAM lp, POINT *p) {
    // Normally use the queued event point, not the cursor position after mouse release.
    // shortcut: for >32767 px extents Windows packs/truncates WM_MOUSE coordinates;
    // use the full-width live position there until raw pointer input is needed.
    if (wide_desktop) return GetCursorPos(p);
    *p = (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    return ClientToScreen(window, p);
}

static BOOL update_selection(HWND window, LPARAM lp) {
    POINT p;
    if (!pointer_position(window, lp, &p)) return FALSE;
    Rect next = drag_rect(anchor.x, anchor.y, p.x, p.y);
    if (!same_rect(next, selection)) {
        invalidate_selection(selection);
        selection = next;
        invalidate_selection(selection);
        position_hint(FALSE);
    }
    return TRUE;
}

static BOOL draw_selection_edges(HDC dc, Rect screen, Rect area, Rect dirty) {
    Rect edges[4];
    selection_edges(area, dirty, edges);
    int64_t width = (int64_t)area.right - area.left, height = (int64_t)area.bottom - area.top;
    // Preserve the contrasting pattern for tiny selections and high-contrast themes.
    if (!ui_colors.high_contrast && width >= 8 && height >= 8) {
        HBRUSH brush = GetStockObject(DC_BRUSH);
        COLORREF old = SetDCBrushColor(dc, ui_colors.accent);
        BOOL ok = TRUE;
        for (int i = 0; i < 4 && ok; ++i) {
            Rect e = edges[i];
            RECT r = {e.left - screen.left, e.top - screen.top, e.right - screen.left, e.bottom - screen.top};
            if (!rect_empty(e)) ok = FillRect(dc, &r, brush) != 0;
        }
        SetDCBrushColor(dc, old);
        return ok;
    }
    if (width == 1 && height == 1) {
        int x = area.left - screen.left, y = area.top - screen.top;
        if (!PtVisible(dc, x, y)) return TRUE;
        COLORREF under = GetPixel(dc, x, y);
        // A single pixel cannot contain both colors. Contrast it with the preview.
        return under != CLR_INVALID && SetPixelV(dc, x, y,
            GetRValue(under) + GetGValue(under) + GetBValue(under) >= 384 ? RGB(0, 0, 0) : RGB(255, 255, 255));
    }
    // Anchor both brushes to the same desktop coordinates, not to each
    // monitor's clip rect or repaint origin. Draw only the actual perimeter.
    POINT previous;
    if (!SetBrushOrgEx(dc, (int)(((int64_t)area.left - screen.left) & 7),
                           (int)(((int64_t)area.top - screen.top) & 7), &previous)) return FALSE;
    BOOL ok = TRUE;
    for (int i = 0; i < 4 && ok; i += 2) {
        if (rect_empty(edges[i]) && rect_empty(edges[i + 1])) continue;
        struct { BITMAPINFOHEADER header; DWORD pixels[64]; } tile = {
            .header = bitmap_info(8, 8).bmiHeader
        };
        tile.header.biHeight = 8; // Bottom-up DIB for pattern brush realization.
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                tile.pixels[(7 - y) * 8 + x] =
                    selection_dash_white(i == 0 ? width : height, i == 0 ? x : y, i == 0 ? y : x)
                    ? 0xffffffu : 0;
        HBRUSH brush = CreateDIBPatternBrushPt(&tile, DIB_RGB_COLORS);
        if (!brush) {
            ok = FALSE;
            break;
        }
        for (int j = i; j < i + 2 && ok; ++j) {
            Rect edge = edges[j];
            if (!rect_empty(edge)) {
                RECT r = {edge.left - screen.left, edge.top - screen.top,
                          edge.right - screen.left, edge.bottom - screen.top};
                ok = FillRect(dc, &r, brush) != 0;
            }
        }
        DeleteObject(brush);
    }
    return SetBrushOrgEx(dc, previous.x, previous.y, NULL) && ok;
}

static BOOL shade_preview(HDC dc, const RECT *dirty, Rect screen, Rect selected) {
    const BLENDFUNCTION dim = {AC_SRC_OVER, 0, 97, 0}; // 38% black
    int w = dirty->right - dirty->left, h = dirty->bottom - dirty->top;
    if (rect_empty(selected))
        return AlphaBlend(dc, dirty->left, dirty->top, w, h, shade.dc, 0, 0, 1, 1, dim);
    RECT inside = {selected.left - screen.left, selected.top - screen.top,
                   selected.right - screen.left, selected.bottom - screen.top};
    if (EqualRect(&inside, dirty)) return TRUE;
    int saved = SaveDC(dc);
    if (!saved) return FALSE;
    int clip = ExcludeClipRect(dc, inside.left, inside.top, inside.right, inside.bottom);
    BOOL ok = clip != ERROR && (clip == NULLREGION ||
        AlphaBlend(dc, dirty->left, dirty->top, w, h, shade.dc, 0, 0, 1, 1, dim));
    return RestoreDC(dc, saved) && ok;
}

static BOOL draw_preview(HDC dc, const RECT *dirty, size_t i) {
    int x = dirty->left, y = dirty->top;
    int w = dirty->right - x, h = dirty->bottom - y;
    if (!w || !h) return TRUE;
    Rect b = frames[i].bounds;
    if (!BitBlt(dc, x, y, w, h, surfaces[i].dc, x, y, SRCCOPY)) {
        // A memory DC may not be compatible with a window on another adapter.
        BITMAPINFO info = bitmap_info(b.right - b.left, b.bottom - b.top);
        if (StretchDIBits(dc, x, y, w, h, x, y, w, h, frames[i].bgra,
                         &info, DIB_RGB_COLORS, SRCCOPY) <= 0) return FALSE;
    }

    Rect update = {b.left + dirty->left, b.top + dirty->top, b.left + dirty->right, b.top + dirty->bottom};
    Rect area = dragging || base.bgra ? visible_selection() : (Rect){0};
    Rect selected = intersect_rect(area, update);
    // Recompose from frozen pixels on every invalidation, then darken only
    // the dirty pixels outside the latest selection. Never touch base/canvas.
    if (!shade_preview(dc, dirty, b, selected)) return FALSE;
    if (rect_empty(selected)) return TRUE;

    if (base.bgra) {
        // Live bounds paint on the overlay only. Allocate/re-crop once on release.
        if (!adjust_mode && composition_dirty) {
            if (!canvas_render(&canvas, &base, &history, drawing ? &draft : NULL,
                (EditPoint){mark_origin.x - selection.left, mark_origin.y - selection.top})) return FALSE;
            composition_dirty = FALSE;
        }
        int l = selected.left - b.left, t = selected.top - b.top;
        int r = selected.right - b.left, bot = selected.bottom - b.top;
        int saved_clip = SaveDC(dc);
        if (!saved_clip) return FALSE;
        int clip = IntersectClipRect(dc, l, t, r, bot);
        BOOL ok = clip != ERROR;
        if (ok && clip != NULLREGION) {
            if (adjust_mode) {
                ok = paint_marks(dc, &history, NULL, (EditPoint){mark_origin.x - b.left, mark_origin.y - b.top});
            } else if (!BitBlt(dc, l, t, r - l, bot - t, canvas.dc,
                               selected.left - selection.left, selected.top - selection.top, SRCCOPY)) {
                BITMAPINFO info = bitmap_info(base.width, base.height);
                int drawn = StretchDIBits(dc, selection.left - b.left, selection.top - b.top,
                    base.width, base.height, 0, 0, base.width, base.height,
                    canvas.image.bgra, &info, DIB_RGB_COLORS, SRCCOPY);
                ok = drawn != (int)GDI_ERROR && drawn > 0;
            }
        }
        if (!RestoreDC(dc, saved_clip) || !ok) return FALSE;
    }
    // Composite/export pixels are finalized above; the outline only touches
    // the preview frame, including after the selection has been locked.
    return draw_selection_edges(dc, b, area, selected);
}

static void paint_grips(HDC dc, Rect screen) {
    if (phase != EDITING || adjust_mode || !base.bgra) return;
    EditPoint grips[SELECTION_GRIPS];
    selection_grips(selection, desktop_bounds, grips);
    HBRUSH brush = GetStockObject(DC_BRUSH);
    COLORREF old = GetDCBrushColor(dc);
    for (int i = 0; i < SELECTION_GRIPS; ++i) {
        Rect a = grip_rect(grips[i]);
        if (rect_empty(intersect_rect(a, screen))) continue;
        RECT r = {a.left - screen.left, a.top - screen.top, a.right - screen.left, a.bottom - screen.top};
        SetDCBrushColor(dc, ui_colors.high_contrast ? ui_colors.ink : ui_colors.accent);
        FillRect(dc, &r, brush);
        InflateRect(&r, -2, -2);
        SetDCBrushColor(dc, ui_colors.high_contrast ? ui_colors.surface : RGB(255, 255, 255));
        FillRect(dc, &r, brush);
    }
    SetDCBrushColor(dc, old);
}

static HFONT hint_ui_font(int height) {
    return CreateFontW(-height, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
}

static BOOL paint_escape_hint(HDC dc, size_t i) {
    Rect b = frames[i].bounds;
    if (rect_empty(intersect_rect(b, escape_hint))) return TRUE;
    RECT box = {escape_hint.left - b.left, escape_hint.top - b.top,
                escape_hint.right - b.left, escape_hint.bottom - b.top};
    if (!RectVisible(dc, &box)) return TRUE;
    int saved = SaveDC(dc);
    if (!saved) return FALSE;
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, ui_colors.hint);
    // Dark keeps a hairline so the plate separates from the captured screen; light is unchanged.
    BOOL hint_dark = GetRValue(ui_colors.surface) < 128;
    SetDCPenColor(dc, ui_colors.high_contrast ? ui_colors.ink
                                                : (hint_dark ? ui_colors.edge : ui_colors.hint));
    int radius = (box.bottom - box.top) / 2;
    BOOL ok = RoundRect(dc, box.left, box.top, box.right, box.bottom, radius, radius);
    HFONT *font = &surfaces[i].hint_font;
    // Overlay DPI changes cancel the capture; the hint height is fixed per surface.
    if (!*font) *font = hint_ui_font((box.bottom - box.top) * 13 / 24);
    if (*font) SelectObject(dc, *font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ui_colors.hint_ink);
    wchar_t label[64];
    Rect area = visible_selection();
    ok = ok && swprintf(label, ARRAYSIZE(label), L"%d × %d",
        area.right - area.left, area.bottom - area.top) > 0 &&
        DrawTextW(dc, label, -1, &box, DT_VCENTER | DT_CENTER | DT_SINGLELINE | DT_NOPREFIX) != 0;
    return RestoreDC(dc, saved) && ok;
}

static BOOL present_preview(HDC dc, const RECT *dirty, size_t i) {
    const int x = dirty->left, y = dirty->top;
    const int w = dirty->right - x, h = dirty->bottom - y;
    if (w <= 0 || h <= 0) return TRUE;
    if (!preview.dc || x < 0 || y < 0 || dirty->right > preview.image.width ||
        dirty->bottom > preview.image.height) return FALSE;

    // One reusable monitor-sized scratch frame. All GDI layers, including the
    // hint and its text, are clipped and composed before touching the window.
    int saved = SaveDC(preview.dc);
    if (!saved) return FALSE;
    BOOL ok = IntersectClipRect(preview.dc, x, y, dirty->right, dirty->bottom) > NULLREGION &&
        draw_preview(preview.dc, dirty, i) && paint_escape_hint(preview.dc, i);
    if (ok) paint_grips(preview.dc, frames[i].bounds);
    if (!RestoreDC(preview.dc, saved) || !ok || !GdiFlush()) return FALSE;
    if (layout_invalid || preview_failed) return TRUE; // Cancelled during synchronous GDI work.

    // BeginPaint still owns the real (possibly disjoint) update region.
    if (!BitBlt(dc, x, y, w, h, preview.dc, x, y, SRCCOPY)) {
        // Across display adapters, use the very same composed DIB, not frozen pixels.
        BITMAPINFO info = bitmap_info(preview.image.width, preview.image.height);
        int rows = StretchDIBits(dc, x, y, w, h, x, y, w, h, preview.image.bgra,
                                 &info, DIB_RGB_COLORS, SRCCOPY);
        if (rows <= 0) return FALSE;
    }
    return GdiFlush();
}

static void paint_overlay(HWND window, size_t i) {
    ++paint_depth;
    PAINTSTRUCT ps = {0};
    HDC dc = BeginPaint(window, &ps);
    BOOL showing = phase == PREPARING || capture_active() || (phase == OUTPUT && base.bgra);
    if (showing && !preview_failed && !layout_invalid) {
        if (!dc || i >= layout.count || !present_preview(dc, &ps.rcPaint, i)) preview_failure();
    }
    if (dc && !EndPaint(window, &ps) && showing) preview_failure();
    --paint_depth;
}

static void edit_changed(void) {
    composition_dirty = TRUE;
    invalidate_selection(selection);
}

static void sync_tools(void) {
    update_panel(&toolbar, tool, shape, edit_color, history.used != 0, history.used < history.total);
}

static int clamp_to(int n, int lo, int hi) {
    return n < lo ? lo : n > hi ? hi : n;
}

static void discard_draft(void) {
    drawing = FALSE;
    mark_clear(&draft);
    edit_changed();
}

static void commit_draft(void) {
    drawing = FALSE;
    if (!history_add(&history, &draft)) {
        mark_clear(&draft);
        notice(L"内存不足，未加入本次标注。");
    }
    edit_changed();
    sync_tools();
}

static BOOL commit_text(void) {
    if (!text_input) return TRUE;
    if (ime_composing) return FALSE;
    int n = GetWindowTextLengthW(text_input);
    if (!n) {
        HWND parent = GetParent(text_input);
        close_text();
        SetFocus(parent);
        mark_clear(&draft);
        return TRUE;
    }
    wchar_t *value = malloc(((size_t)n + 1) * sizeof *value);
    if (!value || GetWindowTextW(text_input, value, n + 1) != n) {
        free(value);
        notice(L"无法读取本次文字，请重试。");
        return FALSE;
    }
    draft.text = value;
    if (!history_add(&history, &draft)) {
        free(draft.text);
        draft.text = NULL;
        notice(L"内存不足，文字尚未加入，请重试。");
        return FALSE;
    }
    HWND parent = GetParent(text_input);
    close_text();
    SetFocus(parent);
    edit_changed();
    sync_tools();
    return TRUE;
}

static LRESULT CALLBACK text_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                 UINT_PTR id, DWORD_PTR ref) {
    (void)ref;
    if (msg == WM_IME_STARTCOMPOSITION) ime_composing = TRUE;
    if (msg == WM_IME_ENDCOMPOSITION) ime_composing = FALSE;
    if (msg == WM_LBUTTONDOWN && GetKeyState(VK_MENU) < 0) {
        POINT p;
        if (pointer_position(w, lp, &p) &&
            selection_hit(selection, desktop_bounds, (EditPoint){p.x, p.y}, TRUE) == SEL_MOVE) {
            start_adjustment(GetParent(w), SEL_MOVE, p);
            return 0;
        }
    }
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == VK_ESCAPE) {
        BOOL repeat = (lp & (1L << 30)) != 0;
        if (adjust_mode || (!ime_composing && (msg == WM_KEYDOWN || repeat))) {
            if (!repeat) capture_escape();
            return 0;
        }
    }
    if (msg == WM_KEYDOWN && !ime_composing && wp == VK_RETURN) {
        if (!adjust_mode) commit_text();
        return 0;
    }
    if (((msg == WM_CHAR || msg == WM_SYSCHAR) && wp == 27) ||
        (msg == WM_CHAR && (wp == L'\r' || wp == 19))) return 0;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, text_proc, id);
    return DefSubclassProc(w, msg, wp, lp);
}

static void start_mark(HWND w, POINT pos) {
    if (pos.x < selection.left || pos.x >= selection.right ||
        pos.y < selection.top || pos.y >= selection.bottom || !commit_text()) return;
    if (escape_registered && GetForegroundWindow() == w &&
        UnregisterHotKey(owner, HOTKEY_CANCEL)) escape_registered = FALSE;
    UINT dpi = GetDpiForWindow(w);
    if (!dpi) dpi = 96;
    int x = pos.x - mark_origin.x, y = pos.y - mark_origin.y;
    int width = MulDiv(tool == TEXT ? 22 : 3, (int)dpi, 96);
    draft = (Mark){.tool = tool, .color = palette[edit_color], .width = width > 0 ? width : 1,
                   .x = x, .y = y, .end_x = x, .end_y = y};
    if (tool == TEXT) {
        RECT r;
        if (!GetClientRect(w, &r) || !ScreenToClient(w, &pos)) return;
        int iw = clamp_to(MulDiv(300, (int)dpi, 96), 1, r.right);
        int ih = clamp_to(MulDiv(35, (int)dpi, 96), 1, r.bottom);
        text_font = mark_font(draft.width);
        text_input = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            clamp_to(pos.x, 0, r.right - iw), clamp_to(pos.y, 0, r.bottom - ih), iw, ih, w,
            NULL, instance, NULL);
        if (!text_font || !text_input || !SetWindowSubclass(text_input, text_proc, 1, 0)) {
            close_text();
            mark_clear(&draft);
            notice(L"无法打开文字输入框，请重试。");
            return;
        }
        SendMessageW(text_input, WM_SETFONT, (WPARAM)text_font, TRUE);
        SendMessageW(text_input, EM_SETLIMITTEXT, 1024, 0);
        SetFocus(text_input);
        return;
    }
    if (tool == PEN && !mark_point(&draft, x, y)) {
        discard_draft();
        notice(L"内存不足，未开始画笔标注。");
        return;
    }
    SetCapture(w);
    if (phase != EDITING) return;
    drawing = GetCapture() == w;
    if (drawing) edit_changed();
    else discard_draft();
}

static BOOL move_mark(POINT pos) {
    int x = clamp_to(pos.x, selection.left, selection.right - 1) - mark_origin.x;
    int y = clamp_to(pos.y, selection.top, selection.bottom - 1) - mark_origin.y;
    if (draft.tool == CIRCLE) {
        int dx = x - draft.x, dy = y - draft.y;
        int d = abs(dx) < abs(dy) ? abs(dx) : abs(dy);
        x = draft.x + (dx < 0 ? -d : d);
        y = draft.y + (dy < 0 ? -d : d);
    }
    if (draft.tool == PEN && !mark_point(&draft, x, y)) return FALSE;
    if (x != draft.end_x || y != draft.end_y) {
        draft.end_x = x;
        draft.end_y = y;
        edit_changed();
    }
    return TRUE;
}

static HWND foreground_overlay(void) {
    HWND w = GetForegroundWindow();
    if (w && (w == toolbar.window || w == popup.window)) return surfaces[bar_monitor].window;
    if (w) for (size_t i = 0; i < layout.count; ++i)
        if (surfaces[i].window == w) return w;
    return NULL;
}

static BOOL editor_save_allowed(void) {
    if (phase != OUTPUT || !base.bgra || layout_invalid || preview_failed) return FALSE;
    if (!unchanged_layout()) layout_invalid = TRUE;
    return !layout_invalid && !preview_failed;
}

static void editor_output(BOOL save) {
    if (drawing || adjust_mode || !commit_text()) return;
    if (paint_depth || !flush_overlays() || !unchanged_layout() || layout_invalid || preview_failed) {
        cancel_capture();
        return;
    }
    size_t bytes = image_bytes(base.width, base.height);
    Image snapshot = {base.width, base.height, malloc(bytes)};
    if (!snapshot.bgra) {
        notice(L"内存不足，编辑仍保留，请重试。");
        return;
    }
    memcpy(snapshot.bgra, canvas.image.bgra, bytes);
    phase = OUTPUT;
    HWND parent = foreground_overlay();
    if (!parent) parent = surfaces[bar_monitor].window;
    if (save) ShowWindow(toolbar.window, SW_HIDE);
    HRESULT result = save ? save_png_dialog(parent, &snapshot, editor_save_allowed) :
        publish_image(owner, &snapshot) ? S_OK : E_FAIL;
    if (result == S_OK) {
        if (!save) share_final_png(&snapshot);
        free(recent.bgra);
        recent = snapshot;
        close_overlays();
        idle();
        return;
    }
    free(snapshot.bgra);
    phase = EDITING;
    if (layout_invalid || preview_failed || !unchanged_layout()) {
        cancel_capture();
        return;
    }
    if (save) {
        ShowWindow(toolbar.window, SW_SHOWNOACTIVATE);
        if (GetForegroundWindow() == parent) SetFocus(parent);
    }
    if (FAILED(result)) {
        if (!save) notice(L"无法写入剪贴板，编辑仍保留，可重试复制或保存。");
        else if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) ||
                 result == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS))
            notice(L"文件名已存在，未覆盖。编辑仍保留，请另选文件名。");
        else notice(L"无法保存 PNG，编辑仍保留，请重试。");
    }
}

static void focus_panel_button(HWND button) {
    if (!button) return;
    SendMessageW(button, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
    SetFocus(button);
}

static void dismiss_popup(void) {
    if (toolbar.open_id) {
        HWND trigger = toolbar.buttons[toolbar.open_id - 1];
        if (IsChild(popup.window, GetFocus()) && !(SendMessageW(popup.window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
            focus_panel_button(trigger);
        toolbar.open_id = 0;
        InvalidateRect(trigger, NULL, FALSE);
    }
    close_panel(&popup);
}

static void editor_action(int action) {
    if (phase != EDITING) return;
    if (action == ACT_CANCEL) {
        capture_escape();
        return;
    }
    if (drawing || adjust_mode || !commit_text()) return;
    if (action == ACT_SHAPES || action == ACT_COLOR) {
        int prior = toolbar.open_id;
        dismiss_popup();
        if (prior == action + 1) return;
        BOOL shapes = action == ACT_SHAPES;
        int count = shapes ? SHAPES : COLORS;
        UINT dpi = GetDpiForWindow(toolbar.window);
        Dock where = shapes ? editor_menu(bar_dock, bar_screen, dpi ? (int)dpi : 96, editor_gap, count)
                            : editor_popup(bar_dock, bar_screen, editor_gap, count);
        if (open_panel(&popup, instance, toolbar.window, where, shapes ? ACT_RECTANGLE : ACT_RED, count, editor_action)) {
            toolbar.open_id = action + 1;
            InvalidateRect(toolbar.buttons[action], NULL, FALSE);
            update_panel(&popup, tool, shape, edit_color, FALSE, FALSE);
        } else notice(L"无法打开标注菜单，请重试。");
        return;
    }
    dismiss_popup();
    if (action == ACT_COPY || action == ACT_SAVE) {
        editor_output(action == ACT_SAVE);
        return;
    }
    switch (action) {
    case ACT_ARROW: tool = ARROW; break;
    case ACT_PEN: tool = PEN; break;
    case ACT_TEXT: tool = TEXT; break;
    case ACT_UNDO:
        if (!history_undo(&history)) return;
        edit_changed();
        break;
    case ACT_REDO:
        if (!history_redo(&history)) return;
        edit_changed();
        break;
    default:
        if (action >= ACT_RECTANGLE && action < ACT_RECTANGLE + SHAPES)
            tool = shape = (Tool)(action - ACT_RECTANGLE);
        else if (action >= ACT_RED && action < ACT_RED + COLORS) edit_color = action - ACT_RED;
        else return;
        break;
    }
    sync_tools();
}

static BOOL place_toolbar(Rect area) {
    Rect screens[MAX_DISPLAYS];
    for (size_t i = 0; i < layout.count; ++i) screens[i] = frames[i].bounds;
    size_t index = editor_screen(area, screens, layout.count);
    if (index == layout.count) return FALSE;
    UINT dpi = GetDpiForWindow(surfaces[index].window);
    if (!dpi) dpi = 96;
    int gap = MulDiv(8, (int)dpi, 96);
    Dock dock = editor_dock(area, screens[index], (int)dpi, gap, BAR_BUTTONS);
    if (!dock.cell) return FALSE;
    if (toolbar.window && (!same_rect(bar_dock.bounds, dock.bounds) ||
        bar_dock.cell != dock.cell || bar_dock.cols != dock.cols) && !move_panel(&toolbar, bar_dock, dock)) {
        move_panel(&toolbar, dock, bar_dock);
        return FALSE;
    }
    bar_monitor = index;
    bar_screen = screens[index];
    editor_gap = gap;
    bar_dock = dock;
    return TRUE;
}

static int adjustment_at(POINT p) {
    return selection_hit(selection, desktop_bounds, (EditPoint){p.x, p.y}, GetKeyState(VK_MENU) < 0);
}

static HCURSOR adjustment_cursor(int mode) {
    LPCWSTR id = IDC_CROSS;
    switch (mode) {
    case SEL_MOVE: id = IDC_SIZEALL; break;
    case SEL_N | SEL_W:
    case SEL_S | SEL_E: id = IDC_SIZENWSE; break;
    case SEL_N | SEL_E:
    case SEL_S | SEL_W: id = IDC_SIZENESW; break;
    case SEL_N:
    case SEL_S: id = IDC_SIZENS; break;
    case SEL_E:
    case SEL_W: id = IDC_SIZEWE; break;
    }
    return LoadCursorW(NULL, id);
}

static int active_adjustment_direction(void) {
    int mode = adjust_mode;
    if (((mode & SEL_W) && adjust_area.left == selection.right) ||
        ((mode & SEL_E) && adjust_area.right == selection.left)) mode ^= SEL_W | SEL_E;
    if (((mode & SEL_N) && adjust_area.top == selection.bottom) ||
        ((mode & SEL_S) && adjust_area.bottom == selection.top)) mode ^= SEL_N | SEL_S;
    return mode;
}

static BOOL start_adjustment(HWND w, int mode, POINT p) {
    // Do not steal IME focus or commit a pending text edit (which would drop redo).
    if (phase != EDITING || !mode || drawing || adjust_mode || ime_composing) return FALSE;
    SetCapture(w);
    if (phase != EDITING || GetCapture() != w) return FALSE;
    adjust_anchor = p;
    adjust_area = selection;
    adjust_mode = mode;
    invalidate_grips(selection);
    SetCursor(adjustment_cursor(mode));
    return TRUE;
}

static void update_adjustment(POINT p) {
    Rect next = selection_adjust(selection, desktop_bounds, adjust_mode,
        (int64_t)p.x - adjust_anchor.x, (int64_t)p.y - adjust_anchor.y);
    if (!same_rect(next, adjust_area) &&
        image_bytes((int64_t)next.right - next.left, (int64_t)next.bottom - next.top) &&
        place_toolbar(next)) {
        invalidate_selection(adjust_area);
        adjust_area = next;
        invalidate_selection(adjust_area);
        position_hint(TRUE);
    }
    SetCursor(adjustment_cursor(active_adjustment_direction()));
}

static void finish_adjustment(HWND w, BOOL apply) {
    if (!adjust_mode) return;
    Rect next = adjust_area;
    adjust_mode = 0;
    if (apply && !same_rect(next, selection)) {
        Image new_base = {0};
        Canvas new_canvas = {0};
        if (crop_frozen(next, frames, layout.count, &new_base) == CROP_OK &&
            canvas_open(&new_canvas, &new_base) &&
            canvas_render(&new_canvas, &new_base, &history, NULL,
                (EditPoint){mark_origin.x - next.left, mark_origin.y - next.top})) {
            canvas_close(&canvas);
            free(base.bgra);
            canvas = new_canvas;
            base = new_base;
            selection = next;
            composition_dirty = FALSE;
        } else {
            canvas_close(&new_canvas);
            free(new_base.bgra);
            notice(L"无法调整截图区域，原选区与标注仍保留。");
        }
    }
    if (!same_rect(next, selection)) place_toolbar(selection);
    invalidate_selection(next);
    invalidate_selection(selection);
    position_hint(TRUE);
    invalidate_grips(selection);
    if (w && GetCapture() == w) ReleaseCapture();
}

static void capture_escape(void) {
    if (phase == EDITING && adjust_mode) finish_adjustment(GetCapture(), FALSE);
    else cancel_capture();
}

static void begin_editor(HWND focus) {
    CropResult status = crop_frozen(selection, frames, layout.count, &base);
    if (status != CROP_OK) {
        cancel_capture();
        if (status == CROP_ERROR) notice(L"无法裁切该区域，请缩小选区后重试。");
        return;
    }
    if (!canvas_open(&canvas, &base)) {
        preview_failure();
        cancel_capture();
        return;
    }
    mark_origin = (EditPoint){selection.left, selection.top};
    if (!place_toolbar(selection)) {
        cancel_capture();
        return;
    }
    drawing = dragging = FALSE;
    tool = shape = RECTANGLE;
    edit_color = 0;
    phase = EDITING;
    if (GetCapture()) ReleaseCapture();
    if (phase != EDITING) return;
    if (focus && GetForegroundWindow() == focus) {
        SetFocus(focus);
        if (escape_registered && UnregisterHotKey(owner, HOTKEY_CANCEL)) escape_registered = FALSE;
    }
    position_hint(TRUE);
    edit_changed();
    invalidate_grips(selection);
    if (!flush_overlays() ||
        !open_panel(&toolbar, instance, surfaces[bar_monitor].window, bar_dock, ACT_SHAPES, BAR_BUTTONS, editor_action)) {
        preview_failure();
        cancel_capture();
        return;
    }
    sync_tools();
}

static void finish_capture(void) {
    if (paint_depth || !flush_overlays() || !unchanged_layout() || layout_invalid || preview_failed) {
        cancel_capture();
        return;
    }
    begin_editor(GetCapture());
}

static LRESULT CALLBACK overlay_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return TRUE;
    }
    if (msg == WM_PAINT) {
        paint_overlay(w, (size_t)GetWindowLongPtrW(w, GWLP_USERDATA));
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_CTLCOLOREDIT && (HWND)lp == text_input && !ui_colors.high_contrast) {
        HDC dc = (HDC)wp;
        SetTextColor(dc, ui_colors.ink);
        SetBkColor(dc, ui_colors.surface);
        SetDCBrushColor(dc, ui_colors.surface);
        return (LRESULT)GetStockObject(DC_BRUSH);
    }
    if (msg == WM_DPICHANGED || msg == WM_DISPLAYCHANGE || msg == WM_CLOSE) {
        cancel_capture();
        return 0;
    }
    if (phase == EDITING) {
        POINT p;
        switch (msg) {
        case WM_MOUSEACTIVATE:
            if (text_input && HIWORD(lp) == WM_LBUTTONDOWN &&
                GetCursorPos(&p) && adjustment_at(p)) return MA_NOACTIVATE;
            break;
        case WM_SETCURSOR:
            if ((HWND)wp != w || LOWORD(lp) != HTCLIENT) break;
            SetCursor(adjustment_cursor(adjust_mode ? active_adjustment_direction() :
                !drawing && GetCursorPos(&p) ? adjustment_at(p) : 0));
            return TRUE;
        case WM_LBUTTONDOWN:
            dismiss_popup();
            if (!drawing && !adjust_mode && pointer_position(w, lp, &p)) {
                int mode = adjustment_at(p);
                if (mode) start_adjustment(w, mode, p);
                else start_mark(w, p);
            }
            return 0;
        case WM_MOUSEMOVE:
        case WM_LBUTTONUP:
            if (adjust_mode) {
                if (pointer_position(w, lp, &p)) {
                    update_adjustment(p);
                    if (msg == WM_LBUTTONUP) finish_adjustment(w, TRUE);
                } else finish_adjustment(w, FALSE);
            } else if (drawing) {
                if (!pointer_position(w, lp, &p) || !move_mark(p)) {
                    discard_draft();
                    if (GetCapture() == w) ReleaseCapture();
                    notice(L"无法继续本次标注，请重试。");
                } else if (msg == WM_LBUTTONUP) {
                    if (draft.tool == PEN || draft.x != draft.end_x || draft.y != draft.end_y)
                        commit_draft();
                    else discard_draft();
                    if (GetCapture() == w) ReleaseCapture();
                }
            }
            return 0;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            if (adjust_mode) finish_adjustment(w, FALSE);
            else if (drawing) {
                discard_draft();
                if (msg == WM_CANCELMODE && GetCapture() == w) ReleaseCapture();
            }
            return 0;
        case WM_CHAR:
        case WM_SYSCHAR:
            if (wp == 27) return 0;
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (wp == VK_ESCAPE) {
                // A held key must not cancel the editor after it rolled back a drag.
                if (!(lp & (1L << 30))) capture_escape();
            } else if (msg == WM_KEYDOWN && !text_input && !(lp & (1L << 30))) {
                uint32_t chord = key_chord((unsigned)wp, FALSE);
                if ((chord == VK_TAB || chord == (VK_TAB | (MOD_SHIFT << 8))) && !drawing && !adjust_mode) {
                    HWND panel = popup.window ? popup.window : toolbar.window;
                    HWND current = GetFocus();
                    focus_panel_button(GetNextDlgTabItem(panel, IsChild(panel, current) ? current : NULL,
                                                         chord != VK_TAB));
                } else if (chord == VK_RETURN) editor_action(ACT_COPY);
                else if (chord == 0x0253u) editor_action(ACT_SAVE);
                else if (chord == 0x025au) editor_action(ACT_UNDO);
                else break;
            } else break;
            return 0;
        }
    }
    if (phase == SELECTING) {
        switch (msg) {
        case WM_LBUTTONDOWN:
            if (!dragging && pointer_position(w, lp, &anchor)) {
                SetCapture(w);
                if (phase != SELECTING) return 0;
                dragging = GetCapture() == w;
                if (!dragging) cancel_capture();
            }
            return 0;
        case WM_MOUSEMOVE:
            if (dragging && !update_selection(w, lp)) cancel_capture();
            return 0;
        case WM_LBUTTONUP:
            if (dragging) {
                if (!update_selection(w, lp)) cancel_capture();
                else finish_capture();
            }
            return 0;
        case WM_CANCELMODE:
        case WM_RBUTTONDOWN:
            cancel_capture();
            return 0;
        case WM_CAPTURECHANGED:
            if (dragging) cancel_capture();
            return 0;
        case WM_ACTIVATEAPP:
            if (!wp) cancel_capture();
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (wp == VK_ESCAPE) {
                cancel_capture();
                return 0;
            }
            break;
        }
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void start_capture(void) {
    if (phase != IDLE || menu_open) return;
    sync_ui_theme();
    phase = PREPARING;
    layout_invalid = FALSE;
    preview_failed = FALSE;
    selection = (Rect){0};
    // Sync with the compositor before reading pixels. The tray selection fade
    // has its own wait before this point.
    DwmFlush();
    BOOL ok = freeze_desktop();
    HWND focus = NULL;
    POINT cursor;
    BOOL have_cursor = GetCursorPos(&cursor);
    for (size_t i = 0; ok && !layout_invalid && i < layout.count; ++i) {
        Rect b = frames[i].bounds;
        HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, CAPTURE_CLASS, L"",
            WS_POPUP, b.left, b.top, b.right - b.left, b.bottom - b.top,
            NULL, NULL, instance, (void *)(uintptr_t)i);
        surfaces[i].window = w;
        ok = w != NULL;
        if (!focus || (have_cursor && cursor.x >= b.left && cursor.x < b.right &&
                       cursor.y >= b.top && cursor.y < b.bottom)) focus = w;
    }
    for (size_t i = 0; ok && !layout_invalid && !preview_failed && i < layout.count; ++i)
        ok = SetWindowPos(surfaces[i].window, HWND_TOPMOST, 0, 0, 0, 0,
                          SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (ok && flush_overlays() && unchanged_layout() && !layout_invalid && !preview_failed) {
        SetForegroundWindow(focus);
        BOOL focused = GetForegroundWindow() == focus;
        if (focused) SetFocus(focus);
        // A background hotkey need not grant foreground rights; keep Esc available
        // until the user clicks an overlay. Release this binding with the overlays.
        if (!focused && !layout_invalid && !preview_failed)
            escape_registered = RegisterHotKey(owner, HOTKEY_CANCEL, MOD_NOREPEAT, VK_ESCAPE);
        if (!layout_invalid && !preview_failed && (focused || escape_registered)) {
            phase = SELECTING;
            return;
        }
        if (!layout_invalid && !preview_failed) notice(L"无法激活截图遮罩，请通过托盘菜单重试。");
    } else if (!layout_invalid && !preview_failed) {
        notice(L"无法冻结桌面，请检查显示器后重试。");
    }
    phase = OUTPUT;
    close_overlays();
    if (preview_failed) notice(L"无法绘制截图预览，已取消截图。");
    idle();
}

enum SettingsFace {
    SETTINGS_SECONDARY_BTN = 1, SETTINGS_ACCENT_BTN, SETTINGS_SELECT_TRIGGER,
    SETTINGS_MIN, SETTINGS_CLOSE, SETTINGS_NAV_ACTIVE, SETTINGS_NAV_IDLE, SETTINGS_SWITCH,
    SETTINGS_LINK, SETTINGS_DEVICES_BTN, SETTINGS_FEED_BTN, SETTINGS_DOWNLOAD_BTN, SETTINGS_QUIT, SETTINGS_TITLE, SETTINGS_PAGE_TITLE, SETTINGS_LABEL,
    SETTINGS_STATUS_BOLD, SETTINGS_STATUS_READY,
    SETTINGS_MUTED, SETTINGS_MUTED_RIGHT, SETTINGS_PLUS, SETTINGS_TRAY, SETTINGS_INFO_NOTE,
    SETTINGS_FEEDBACK, SETTINGS_KEYCAP, SETTINGS_DIVIDER, SETTINGS_SIDEBAR,
    SETTINGS_WRAPPER, SETTINGS_FILE_TILE, SETTINGS_DEVICES_ART, SETTINGS_CENTER,
    SETTINGS_EMPTY_TITLE, SETTINGS_WRAPPED, SETTINGS_TRANSFER_STATUS
};
// Ordinals from Leaf UiRole (+1 stored in Leaf.Ui.Role window property).
enum LeafUiRoleProp {
    LEAF_ROLE_BADGE = 17,
    LEAF_ROLE_SEPARATOR = 18,
    LEAF_ROLE_KBD = 25,
    LEAF_ROLE_SELECT_TRIGGER = 47
};
static HWND settings_title;
static SettingsPalette settings_colors;
static BOOL settings_colors_ready;
static BOOL settings_is_dark;  // Windows apps light/dark setting read with the palette.
static const WCHAR settings_face_key[] = L"Shiguang.SettingsFace";
static const WCHAR settings_hover_key[] = L"Shiguang.SettingsHover";
static const WCHAR leaf_ui_role_key[] = L"Leaf.Ui.Role";
static const WCHAR leaf_ui_variant_key[] = L"Leaf.Ui.Variant";
enum { LEAF_VARIANT_LINK = 5 };
static WCHAR feed_focus_label[768];
static BOOL settings_showed_detail;

static SettingsPalette settings_palette(BOOL dark, BOOL high_contrast) {
    if (high_contrast) return (SettingsPalette){
        .surface = GetSysColor(COLOR_WINDOW),
        .card_edge = GetSysColor(COLOR_WINDOWTEXT),
        .divider = GetSysColor(COLOR_WINDOWTEXT),
        .keycap = GetSysColor(COLOR_WINDOW),
        .ink = GetSysColor(COLOR_WINDOWTEXT),
        .muted = GetSysColor(COLOR_GRAYTEXT),
        .edge = GetSysColor(COLOR_WINDOWTEXT),
        .hover = GetSysColor(COLOR_HOTLIGHT),
        .active = GetSysColor(COLOR_HIGHLIGHT),
        .active_ink = GetSysColor(COLOR_HIGHLIGHTTEXT),
        .pressed = GetSysColor(COLOR_HIGHLIGHT),
        .accent = GetSysColor(COLOR_HIGHLIGHT),
        .accent_pressed = GetSysColor(COLOR_HIGHLIGHT),
        .accent_ink = GetSysColor(COLOR_HIGHLIGHTTEXT),
        .focus = GetSysColor(COLOR_HIGHLIGHT),
        .warning = GetSysColor(COLOR_WINDOWTEXT),
        .success = GetSysColor(COLOR_HIGHLIGHT),
        .high_contrast = TRUE
    };
    return ui_settings_palette(dark != FALSE);
}

static BOOL refresh_settings_palette(void) {
    HIGHCONTRASTW contrast = {.cbSize = sizeof contrast};
    BOOL hc = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    DWORD light = 1, bytes = sizeof light;
    BOOL dark = RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &bytes) == ERROR_SUCCESS && !light;
    SettingsPalette next = settings_palette(dark, hc);
    BOOL changed = !settings_colors_ready || !ui_settings_palette_equal(&settings_colors, &next);
    settings_colors = next;
    settings_colors_ready = TRUE;
    settings_is_dark = dark;
    return changed;
}

static void ensure_settings_palette(void) {
    if (!settings_colors_ready) refresh_settings_palette();
}

typedef struct {
    int dpi;
    HICON caption_icon;
    HFONT brand, page_title, status_bold, label, body, muted, badge;
} SettingsFonts;
static SettingsFonts settings_fonts;

static void clear_settings_fonts(void) {
    HFONT *list[] = {
        &settings_fonts.brand, &settings_fonts.page_title, &settings_fonts.status_bold,
        &settings_fonts.label, &settings_fonts.body, &settings_fonts.muted, &settings_fonts.badge
    };
    for (size_t i = 0; i < ARRAYSIZE(list); ++i) {
        if (*list[i]) DeleteObject(*list[i]);
        *list[i] = NULL;
    }
    if (settings_fonts.caption_icon) DestroyIcon(settings_fonts.caption_icon);
    settings_fonts.caption_icon = NULL;
    settings_fonts.dpi = 0;
}

static HFONT make_ui_font(int dip, int dpi, int weight) {
    return CreateFontW(-MulDiv(dip, dpi, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
}

static void ensure_settings_fonts(int dpi) {
    if (dpi <= 0) dpi = 96;
    if (settings_fonts.dpi == dpi && settings_fonts.body) return;
    clear_settings_fonts();
    settings_fonts.dpi = dpi;
    int cap_side = MulDiv(20, dpi, 96);
    if (instance && cap_side > 0)
        settings_fonts.caption_icon = app_icon_at_size(cap_side);
    settings_fonts.brand = make_ui_font(14, dpi, FW_SEMIBOLD);
    settings_fonts.page_title = make_ui_font(21, dpi, FW_BOLD);
    settings_fonts.status_bold = make_ui_font(14, dpi, FW_SEMIBOLD);
    settings_fonts.label = make_ui_font(14, dpi, FW_SEMIBOLD);
    settings_fonts.body = make_ui_font(13, dpi, FW_NORMAL);
    settings_fonts.muted = make_ui_font(12, dpi, FW_NORMAL);
    settings_fonts.badge = make_ui_font(10, dpi, FW_SEMIBOLD);
}

static uintptr_t leaf_ui_role(HWND w) {
    return (uintptr_t)GetPropW(w, leaf_ui_role_key);
}

static BOOL settings_is_file_link(HWND w) {
    return (uintptr_t)GetPropW(w, leaf_ui_variant_key) == LEAF_VARIANT_LINK;
}

static BOOL settings_is_button_face(DWORD_PTR face) {
    return face >= SETTINGS_SECONDARY_BTN && face <= SETTINGS_QUIT;
}

static BOOL settings_is_container_face(DWORD_PTR face) {
    return face >= SETTINGS_SIDEBAR && face <= SETTINGS_WRAPPER;
}

typedef struct { WCHAR label[80]; HBITMAP image; BOOL attempted; } ReceiptTile;
typedef struct {
    HWND tile, owner;
    WCHAR label[80];
    char receipt[65];
    HBITMAP image;
    LONG ready;
} ReceiptPreview;
static ReceiptPreview *receipt_preview;
enum { RECEIPT_PREVIEW_READY = WM_APP + 33 };

static void free_tile(HWND w) {
    ReceiptTile *tile = RemovePropW(w, L"Shiguang.ReceiptTile");
    if (tile) {
        if (tile->image) DeleteObject(tile->image);
        free(tile);
    }
}

static void finish_receipt_preview(void) {
    ReceiptPreview *job = receipt_preview;
    if (!job || !InterlockedCompareExchange(&job->ready, 0, 0)) return;
    receipt_preview = NULL;
    ReceiptTile *tile = GetPropW(job->tile, L"Shiguang.ReceiptTile");
    if (tile && !wcscmp(tile->label, job->label)) {
        tile->image = job->image;
    } else if (job->image) {
        DeleteObject(job->image);
    }
    free(job);
}

static VOID CALLBACK decode_receipt(PTP_CALLBACK_INSTANCE callback, PVOID context) {
    (void)callback;
    ReceiptPreview *job = context;
    HWND owner_window = job->owner;
    if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) {
        job->image = inbox_thumbnail(job->receipt);
        CoUninitialize();
    }
    InterlockedExchange(&job->ready, 1);
    PostMessageW(owner_window, RECEIPT_PREVIEW_READY, 0, 0);
}

static void queue_receipt(HWND w, ReceiptTile *tile, const WCHAR *suffix) {
    if (receipt_preview || tile->attempted) return;
    ReceiptPreview *job = calloc(1, sizeof *job);
    if (!job) return;
    job->tile = w;
    job->owner = settings;
    wcscpy(job->label, tile->label);
    for (int i = 0; i < 64; ++i) job->receipt[i] = (char)suffix[i];
    receipt_preview = job;
    tile->attempted = TRUE;
    if (!TrySubmitThreadpoolCallback(decode_receipt, job, NULL)) {
        receipt_preview = NULL;
        free(job);
    }
}

static void file_tile_icon(HDC dc, RECT r, int dpi, const WCHAR *kind, const SettingsPalette *c) {
    int side = MulDiv(34, dpi, 96);
    if (side > r.right || side > r.bottom) return;
    COLORREF fill = RGB(220, 227, 222), edge = RGB(142, 160, 149), ink = RGB(61, 88, 75);
    if (!wcscmp(kind, L"ZIP") || !wcscmp(kind, L"ARC")) {
        fill = RGB(255, 219, 146); edge = RGB(218, 151, 52); ink = RGB(132, 78, 15);
    } else if (!wcscmp(kind, L"PDF") || !wcscmp(kind, L"PPT")) {
        fill = RGB(255, 222, 213); edge = RGB(224, 141, 125); ink = RGB(160, 56, 41);
    } else if (!wcscmp(kind, L"DOC")) {
        fill = RGB(208, 228, 248); edge = RGB(128, 175, 220); ink = RGB(32, 96, 154);
    } else if (!wcscmp(kind, L"IMG") || !wcscmp(kind, L"XLS")) {
        fill = RGB(211, 236, 219); edge = RGB(135, 181, 150); ink = RGB(38, 111, 76);
    } else if (!wcscmp(kind, L"MOV") || !wcscmp(kind, L"AUD")) {
        fill = RGB(233, 222, 250); edge = RGB(173, 152, 213); ink = RGB(92, 63, 151);
    }
    if (c->high_contrast) { fill = c->surface; edge = ink = c->ink; }
    UiSsaaSurface surface;
    if (!ui_ssaa_begin(&surface, dc, side, side, c->surface)) return;
    HDC out = surface.dc;
    int h = side * 4, l = h / 10, x = h - l, fold = h * 3 / 10;
    SelectObject(out, GetStockObject(DC_BRUSH));
    SelectObject(out, GetStockObject(DC_PEN));
    SetDCBrushColor(out, fill);
    SetDCPenColor(out, edge);
    POINT page[] = {{l,4},{x-fold,4},{x,fold},{x,h-8},{x-6,h-3},{l+6,h-3},{l,h-8}};
    Polygon(out, page, ARRAYSIZE(page));
    SetDCBrushColor(out, edge);
    POINT flap[] = {{x-fold,4},{x,fold},{x-fold,fold}};
    Polygon(out, flap, ARRAYSIZE(flap));
    SetDCBrushColor(out, ink);
    SetDCPenColor(out, ink);
    if (!wcscmp(kind, L"ZIP") || !wcscmp(kind, L"ARC")) {
        for (int i = 0; i < 5; ++i) {
            int left = l + h / 5 + (i % 2) * h / 17;
            int top = h / 14 + i * h / 14;
            Rectangle(out, left, top, left + h / 13, top + h / 18);
        }
        RoundRect(out, l+h/5, h*3/8, l+h/3, h*3/5, h/16, h/16);
    } else if (!wcscmp(kind, L"MOV")) {
        POINT play[] = {{h*2/5,h/5},{h*2/5,h*3/5},{h*2/3,h*2/5}};
        Polygon(out, play, ARRAYSIZE(play));
    } else if (!wcscmp(kind, L"IMG")) {
        Ellipse(out, h*3/10, h/5, h*2/5, h*3/10);
        POINT peaks[] = {{h/4,h*3/5},{h*2/5,h*2/5},{h/2,h/2},{h*3/5,h*7/20},{h*3/4,h*3/5}};
        Polygon(out, peaks, ARRAYSIZE(peaks));
    } else {
        for (int i = 0; i < 3; ++i) {
            int top = h / 5 + i * h / 8;
            int right = i == 2 ? h * 3 / 4 : h * (9 + i) / 20;
            RoundRect(out, h/4, top, right, top+h/20, h/20, h/20);
        }
    }
    int ox = (r.right - side) / 2, oy = (r.bottom - side) / 2;
    ui_ssaa_present(&surface, dc, ox, oy);
    RECT label_rect = {ox, oy + side * 3 / 5, ox + side, oy + side - 2};
    SelectObject(dc, settings_fonts.badge);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, kind, -1, &label_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}

static void paint_tile(HWND w, HDC dc, RECT rect, const SettingsPalette *colors, int dpi) {
    WCHAR label[80] = {0};
    GetWindowTextW(w, label, ARRAYSIZE(label));
    SetDCBrushColor(dc, colors->surface);
    FillRect(dc, &rect, GetStockObject(DC_BRUSH));
    ReceiptTile *tile = GetPropW(w, L"Shiguang.ReceiptTile");
    if (tile && wcscmp(tile->label, label)) { free_tile(w); tile = NULL; }
    const WCHAR *prefix = L"收件图片:";
    const WCHAR *suffix = wcsncmp(label, prefix, wcslen(prefix)) ? NULL : label + wcslen(prefix);
    if (suffix && !colors->high_contrast && settings && IsWindowVisible(w) && RectVisible(dc, &rect) &&
        wcslen(suffix) == 64 && wcsspn(suffix, L"0123456789abcdef") == 64) {
        if (!tile) {
            tile = calloc(1, sizeof *tile);
            if (tile && SetPropW(w, L"Shiguang.ReceiptTile", tile)) wcscpy(tile->label, label);
            else { free(tile); tile = NULL; }
        }
        if (tile) queue_receipt(w, tile, suffix);
    }
    if (tile && tile->image && !colors->high_contrast) {
        BITMAP bitmap;
        HDC mem = CreateCompatibleDC(dc);
        if (mem && GetObjectW(tile->image, sizeof bitmap, &bitmap)) {
            HGDIOBJ old = SelectObject(mem, tile->image);
            int side = min(rect.right, rect.bottom);
            int src = min(bitmap.bmWidth, bitmap.bmHeight);
            HRGN clip = CreateRoundRectRgn(0, 0, side+1, side+1, side/3, side/3);
            if (clip) ExtSelectClipRgn(dc, clip, RGN_AND);
            SetStretchBltMode(dc, HALFTONE);
            StretchBlt(dc, 0, 0, side, side, mem, (bitmap.bmWidth-src)/2, (bitmap.bmHeight-src)/2,
                       src, src, SRCCOPY);
            if (clip) DeleteObject(clip);
            SelectObject(mem, old);
            DeleteDC(mem);
            return;
        }
        if (mem) DeleteDC(mem);
    }
    file_tile_icon(dc, rect, dpi, suffix ? L"IMG" : label, colors);
}

// The HWND keeps its layout and click size; the painted control face is tighter so a
// 32-36 DIP row reads as a 26-30 DIP control instead of a heavy block.
static RECT settings_control_face(RECT r, int dpi, int dip) {
    int height = r.bottom - r.top;
    int want = MulDiv(dip, dpi, 96);
    if (want <= 0 || want >= height) return r;
    int inset = (height - want) / 2;
    return (RECT){r.left, r.top + inset, r.right, r.bottom - inset};
}

enum TransferGlyph { TRANSFER_DEVICES_GLYPH, TRANSFER_DOWNLOAD_GLYPH, TRANSFER_NEXT_GLYPH };

static void transfer_glyph(HDC dc, RECT r, int dpi, enum TransferGlyph kind,
                           COLORREF bg, COLORREF ink) {
    int side = MulDiv(17, dpi, 96);
    UiSsaaSurface icon;
    if (side > r.right - r.left || side > r.bottom - r.top ||
        !ui_ssaa_begin(&icon, dc, side, side, bg)) return;
    HDC out = icon.dc;
    int u = side * 4;
    LOGBRUSH brush = {BS_SOLID, ink, 0};
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                           MulDiv(6, dpi, 96), &brush, 0, NULL);
    HGDIOBJ prior = pen ? SelectObject(out, pen) : NULL;
    SelectObject(out, GetStockObject(NULL_BRUSH));
    if (kind == TRANSFER_DEVICES_GLYPH) {
        RoundRect(out, u/16, u/8, u*4/5, u*3/4, u/6, u/6);
        MoveToEx(out, u*2/5, u*3/4, NULL); LineTo(out, u*2/5, u*9/10);
        MoveToEx(out, u/4, u*9/10, NULL); LineTo(out, u/2, u*9/10);
        SelectObject(out, GetStockObject(DC_BRUSH));
        SetDCBrushColor(out, bg);
        RoundRect(out, u*3/5, u*3/8, u*15/16, u*15/16, u/7, u/7);
        MoveToEx(out, u*3/4, u*4/5, NULL); LineTo(out, u*4/5, u*4/5);
    } else if (kind == TRANSFER_DOWNLOAD_GLYPH) {
        MoveToEx(out, u/2, u/8, NULL); LineTo(out, u/2, u*5/8);
        MoveToEx(out, u*3/10, u*9/20, NULL); LineTo(out, u/2, u*5/8);
        LineTo(out, u*7/10, u*9/20);
        MoveToEx(out, u/6, u*5/8, NULL); LineTo(out, u/6, u*7/8);
        LineTo(out, u*5/6, u*7/8); LineTo(out, u*5/6, u*5/8);
    } else {
        MoveToEx(out, u*2/5, u*3/10, NULL); LineTo(out, u*3/5, u/2);
        LineTo(out, u*2/5, u*7/10);
    }
    if (prior) SelectObject(out, prior);
    if (pen) DeleteObject(pen);
    ui_ssaa_present(&icon, dc, (r.left + r.right - side) / 2, (r.top + r.bottom - side) / 2);
}

static void draw_feed_name(HDC dc, const WCHAR *name, RECT name_rect) {
    const UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
    SIZE size;
    const WCHAR *ext = wcsrchr(name, L'.');
    if (ext && ext > name && GetTextExtentPoint32W(dc, name, (int)wcslen(name), &size) &&
        size.cx > name_rect.right - name_rect.left &&
        GetTextExtentPoint32W(dc, ext, (int)wcslen(ext), &size) &&
        size.cx < (name_rect.right - name_rect.left) / 2) {
        RECT suffix = name_rect;
        name_rect.right -= size.cx;
        suffix.left = name_rect.right;
        DrawTextW(dc, name, (int)(ext - name), &name_rect, flags | DT_END_ELLIPSIS);
        DrawTextW(dc, ext, -1, &suffix, flags);
    } else {
        DrawTextW(dc, name, -1, &name_rect, flags | DT_END_ELLIPSIS);
    }
}

static void paint_feed_button(HWND w, HDC dc, RECT r, int dpi, const SettingsPalette *c,
                              BOOL hot, BOOL pressed) {
    WCHAR label[768];
    GetWindowTextW(w, label, ARRAYSIZE(label));
    WCHAR *device = wcschr(label, L'\t');
    if (!device) return;
    *device++ = 0;
    WCHAR *status = wcschr(device, L'\t');
    if (!status) return;
    *status++ = 0;
    BOOL quick = !wcscmp(status, L"已接收");
    BOOL highlight = hot || pressed;
    COLORREF fill = !highlight ? c->surface : c->high_contrast ? c->active : pressed ? c->pressed : c->hover;
    COLORREF ink = highlight && c->high_contrast ? c->active_ink : c->ink;
    if (highlight) ui_aa_round_rect(dc, r, MulDiv(7, dpi, 96), c->surface, fill, fill, FALSE);
    COLORREF muted = c->high_contrast ? ink : c->muted;
    int inset = MulDiv(6, dpi, 96);
    int end = r.right - (quick ? 0 : MulDiv(40, dpi, 96));
    int meta = max(MulDiv(112, dpi, 96), end - MulDiv(180, dpi, 96));
    int percent = -1;
    if (!wcsncmp(status, L"发送中 ", 4) && swscanf(status + 4, L"%d", &percent) != 1)
        percent = -1;
    RECT name_rect = {inset / 2, 0, meta - inset, r.bottom};
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, settings_fonts.label);
    SetTextColor(dc, ink);
    draw_feed_name(dc, label, name_rect);

    const UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
    SIZE extent = {0};
    SelectObject(dc, settings_fonts.muted);
    GetTextExtentPoint32W(dc, status, (int)wcslen(status), &extent);
    RECT state_rect = {meta, r.top, end, r.bottom};
    RECT dev_rect = {meta, r.top, end - extent.cx - inset, r.bottom};
    SetTextColor(dc, muted);
    if (dev_rect.right > dev_rect.left) DrawTextW(dc, device, -1, &dev_rect, flags | DT_END_ELLIPSIS);
    COLORREF signal = c->high_contrast ? ink : c->accent;
    SetTextColor(dc, percent >= 0 ? signal : muted);
    DrawTextW(dc, status, -1, &state_rect, flags | DT_RIGHT | DT_END_ELLIPSIS);
    if (percent >= 0 && percent <= 100 && end > meta) {
        int top = r.bottom / 2 + MulDiv(13, dpi, 96);
        int height = MulDiv(3, dpi, 96);
        RECT track = {meta, top, end, top + height};
        COLORREF base = c->high_contrast ? ink : c->edge;
        ui_aa_round_rect(dc, track, height/2, fill, base, base, FALSE);
        track.right = meta + MulDiv(end - meta, percent, 100);
        if (track.right > meta)
            ui_aa_round_rect(dc, track, height/2, base, c->high_contrast ? fill : signal, signal, c->high_contrast);
    }
    if (!quick) {
        RECT arrow = {r.right - MulDiv(24, dpi, 96), 0, r.right, r.bottom};
        transfer_glyph(dc, arrow, dpi, TRANSFER_NEXT_GLYPH, fill, muted);
    }
}

static BOOL paint_settings_face(HWND w, HDC dc, DWORD_PTR id) {
    RECT r;
    if (!GetClientRect(w, &r)) return FALSE;
    int saved = SaveDC(dc);
    if (!saved) return FALSE;
    ensure_settings_palette();
    const SettingsPalette *c = &settings_colors;
    BOOL hc = c->high_contrast;
    int dpi = (int)GetDpiForWindow(w);
    if (!dpi) dpi = 96;
    ensure_settings_fonts(dpi);

    if (id == SETTINGS_FILE_TILE) { paint_tile(w,dc,r,c,dpi); RestoreDC(dc,saved); return TRUE; }
    if (id == SETTINGS_SIDEBAR || id == SETTINGS_WRAPPER) {
        SetDCBrushColor(dc, c->surface);
        FillRect(dc, &r, GetStockObject(DC_BRUSH));
        if (id == SETTINGS_SIDEBAR) {
            RECT edge = {r.right - 1, r.top, r.right, r.bottom};
            SetDCBrushColor(dc, c->card_edge);
            FillRect(dc, &edge, GetStockObject(DC_BRUSH));
        }
        RestoreDC(dc, saved);
        return TRUE;
    }

    COLORREF bg = c->surface;
    POINT p;
    BOOL hot = GetCursorPos(&p) && WindowFromPoint(p) == w;
    BOOL pressed = settings_is_button_face(id) &&
        (SendMessageW(w, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
    BOOL disabled = !IsWindowEnabled(w);
    COLORREF ink = disabled ? c->muted : c->ink;

    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, bg);
    if (!FillRect(dc, &r, GetStockObject(DC_BRUSH))) {
        RestoreDC(dc, saved);
        return FALSE;
    }

    if (id == SETTINGS_DIVIDER) {
        COLORREF line = hc ? c->edge : c->divider;
        SetDCBrushColor(dc, line);
        FillRect(dc, &r, GetStockObject(DC_BRUSH));
        RestoreDC(dc, saved);
        return TRUE;
    }

    if (id == SETTINGS_DEVICES_ART) {
        ui_aa_transfer_empty(dc, r, bg, hc ? c->ink : c->accent, hc ? bg : c->active, dpi);
    } else if (id == SETTINGS_MIN || id == SETTINGS_CLOSE) {
        COLORREF btn_bg = bg;
        int pad_x = MulDiv(4, dpi, 96), pad_y = MulDiv(5, dpi, 96);
        RECT pill = {r.left + pad_x, r.top + pad_y, r.right - pad_x, r.bottom - pad_y};
        if (pill.right <= pill.left || pill.bottom <= pill.top) pill = r;
        if (hot || pressed) {
            if (hc) {
                btn_bg = c->active;
                ink = c->active_ink;
            } else if (id == SETTINGS_CLOSE) {
                btn_bg = pressed ? RGB(190, 28, 28) : RGB(220, 38, 38);
                ink = RGB(255, 255, 255);
            } else {
                btn_bg = pressed ? c->pressed : c->hover;
                ink = c->ink;
            }
            ui_aa_round_rect(dc, pill, MulDiv(6, dpi, 96), bg, btn_bg,
                             hc ? c->ink : btn_bg, hc);
        } else if (!hc) {
            ink = c->muted;
        }
        int gw = MulDiv(16, dpi, 96), gh = gw;
        int max_w = (pill.right - pill.left) - (hc ? 2 : 0);
        int max_h = (pill.bottom - pill.top) - (hc ? 2 : 0);
        if (gw > max_w) gw = max_w;
        if (gh > max_h) gh = max_h;
        int gcx = (pill.left + pill.right) / 2, gcy = (pill.top + pill.bottom) / 2;
        RECT glyph = {gcx - gw / 2, gcy - gh / 2, gcx - gw / 2 + gw, gcy - gh / 2 + gh};
        ui_aa_caption_glyph(dc, glyph, id == SETTINGS_CLOSE, btn_bg, ink, dpi);
    } else if (id == SETTINGS_SWITCH) {
        BOOL on = SendMessageW(w, BM_GETCHECK, 0, 0) == BST_CHECKED;
        SettingsPalette track = *c;
        if (!hc && !disabled && (hot || pressed))
            track.accent = c->accent_pressed;
        WCHAR caption[8] = {0};
        GetWindowTextW(w, caption, ARRAYSIZE(caption));
        BOOL compact = !wcscmp(caption, L"共享");
        ui_aa_switch(dc, r, bg, on, disabled, hot || pressed, &track, dpi, compact);
        if (compact) {
            RECT label = r;
            label.right -= MulDiv(34, dpi, 96);
            SelectObject(dc, settings_fonts.label);
            SetTextColor(dc, ink);
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, caption, -1, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
    } else if (id == SETTINGS_FEED_BTN) {
        paint_feed_button(w, dc, r, dpi, c, hot, pressed);
    } else if (id == SETTINGS_DEVICES_BTN || id == SETTINGS_DOWNLOAD_BTN) {
        BOOL quick = id == SETTINGS_DOWNLOAD_BTN;
        COLORREF fill = c->surface;
        if (quick || hot || pressed) fill = c->high_contrast ? (hot || pressed ? c->active : bg)
            : (pressed ? c->pressed : quick ? c->active : c->hover);
        COLORREF mark = c->high_contrast ? (fill == c->active ? c->active_ink : ink) : c->accent;
        RECT glyph = r;
        if (quick) {
            glyph = settings_control_face(r, dpi, 30);
            ui_aa_round_rect(dc, glyph, MulDiv(15, dpi, 96), bg, fill, mark, c->high_contrast);
        } else {
            if (fill != bg) ui_aa_round_rect(dc, r, MulDiv(6, dpi, 96), bg, fill, fill, FALSE);
            glyph.right = MulDiv(24, dpi, 96);
            RECT title = r;
            title.left = glyph.right + MulDiv(3, dpi, 96);
            SelectObject(dc, settings_fonts.label);
            SetTextColor(dc, c->high_contrast ? mark : ink);
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, L"我的设备", -1, &title, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        transfer_glyph(dc, glyph, dpi, quick ? TRANSFER_DOWNLOAD_GLYPH : TRANSFER_DEVICES_GLYPH, fill, mark);
    } else if (id == SETTINGS_SELECT_TRIGGER) {
        UiFace face;
        COLORREF border = c->edge;
        if (disabled) {
            face = (UiFace){c->hover, c->muted};
            border = c->card_edge;
        } else {
            BOOL sys_hl = hc && (hot || pressed);
            face = (UiFace){
                sys_hl ? c->active : (pressed ? c->pressed : (hot && !hc ? c->hover : c->surface)),
                sys_hl ? c->active_ink : c->ink
            };
            border = (!hc && (hot || pressed)) ? c->focus : c->edge;
        }
        RECT face_r = settings_control_face(r, dpi, 34);
        ui_aa_round_rect(dc, face_r, MulDiv(5, dpi, 96), bg, face.fill, border, TRUE);
        if (settings_fonts.body) SelectObject(dc, settings_fonts.body);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, face.ink);
        wchar_t caption[128] = {0};
        int n = GetWindowTextW(w, caption, ARRAYSIZE(caption));
        RECT tr = face_r;
        tr.left += MulDiv(12, dpi, 96);
        tr.right -= MulDiv(28, dpi, 96);
        if (n > 0 && tr.right > tr.left)
            DrawTextW(dc, caption, n, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        int chev = MulDiv(16, dpi, 96);
        RECT cr = {face_r.right - MulDiv(8, dpi, 96) - chev, (face_r.bottom - chev) / 2,
                   face_r.right - MulDiv(8, dpi, 96), (face_r.bottom + chev) / 2};
        COLORREF chev_ink = hc ? face.ink : c->muted;
        ui_aa_chevron_down(dc, cr, face.fill, chev_ink, dpi);
    } else if (id == SETTINGS_NAV_ACTIVE || id == SETTINGS_NAV_IDLE || id == SETTINGS_QUIT) {
        BOOL active = id == SETTINGS_NAV_ACTIVE;
        COLORREF fill = active ? (pressed ? c->pressed : c->active)
            : (pressed ? c->pressed : hot && !hc ? c->hover : bg);
        if (hc && (active || hot || pressed)) {
            fill = c->active;
            ink = c->active_ink;
        } else {
            ink = active ? c->active_ink : (hot ? c->ink : c->muted);
        }
        RECT nav_face = r;
        if (fill != bg || (hc && active))
            ui_aa_round_rect(dc, nav_face, MulDiv(8, dpi, 96), bg, fill,
                             hc ? c->ink : fill, hc && active);
        wchar_t caption[128] = {0};
        GetWindowTextW(w, caption, ARRAYSIZE(caption));
        BOOL is_updates = !wcsncmp(caption, L"软件更新", 4);
        BOOL is_transfer = !wcsncmp(caption, L"传输", 2);
        BOOL has_badge = is_updates && wcsstr(caption, L"新版本") != NULL;
        int icon_side = MulDiv(15, dpi, 96);
        int icon_x = MulDiv(13, dpi, 96);
        int icon_y = (nav_face.top + nav_face.bottom - icon_side) / 2;
        ui_aa_nav_icon(dc, icon_x, icon_y, icon_side,
                       id == SETTINGS_QUIT ? 3 : is_transfer ? 2 : is_updates ? 1 : 0, fill, ink, dpi);
        HFONT font = active ? settings_fonts.status_bold : settings_fonts.body;
        if (font) SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        RECT tr = r;
        tr.left = icon_x + icon_side + MulDiv(8, dpi, 96);
        tr.right -= MulDiv(8, dpi, 96);
        if (has_badge) {
            int bw = MulDiv(40, dpi, 96), bh = MulDiv(18, dpi, 96);
            RECT br = {r.right - bw - MulDiv(8, dpi, 96), (nav_face.top + nav_face.bottom - bh) / 2,
                       r.right - MulDiv(8, dpi, 96), (nav_face.top + nav_face.bottom + bh) / 2};
            COLORREF bfill = hc ? c->surface : (active ? c->accent : c->active);
            COLORREF bink = hc ? c->ink : (active ? c->accent_ink : c->active_ink);
            ui_aa_round_rect(dc, br, bh / 2, fill, bfill, hc ? c->ink : bfill, hc);
            if (settings_fonts.badge) SelectObject(dc, settings_fonts.badge);
            SetTextColor(dc, bink);
            DrawTextW(dc, L"新版本", -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (font) SelectObject(dc, font);
            SetTextColor(dc, ink);
            tr.right = br.left - MulDiv(4, dpi, 96);
        }
        const WCHAR *short_label = is_updates ? L"软件更新" : caption;
        DrawTextW(dc, short_label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    } else if (id == SETTINGS_TITLE) {
        int side = MulDiv(20, dpi, 96);
        int ix = MulDiv(16, dpi, 96), iy = (r.bottom - side) / 2;
        HICON cap_icon = settings_fonts.caption_icon ? settings_fonts.caption_icon
            : (large_icon ? large_icon : small_icon);
        if (cap_icon) DrawIconEx(dc, ix, iy, cap_icon, side, side, 0, NULL, DI_NORMAL);
        RECT tr = {ix + side + MulDiv(10, dpi, 96), r.top, r.right, r.bottom};
        if (settings_fonts.brand) SelectObject(dc, settings_fonts.brand);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, c->ink);
        DrawTextW(dc, L"拾光截图", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else if (id == SETTINGS_LINK) {
        COLORREF fill = bg;
        ink = disabled ? c->muted : (hc ? c->ink : c->accent);
        if (!disabled && (hot || pressed)) {
            fill = hc ? c->active : (pressed ? c->pressed : c->hover);
            if (hc) ink = c->active_ink;
            ui_aa_round_rect(dc, r, MulDiv(7, dpi, 96), bg, fill, fill, FALSE);
        }
        wchar_t caption[128] = {0};
        GetWindowTextW(w, caption, ARRAYSIZE(caption));
        if (settings_fonts.body) SelectObject(dc, settings_fonts.body);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        BOOL inline_link = settings_is_file_link(w);
        UINT align = inline_link ? DT_LEFT : DT_CENTER;
        DrawTextW(dc, caption, -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SIZE text_size;
        if (inline_link && GetTextExtentPoint32W(dc, caption, (int)wcslen(caption), &text_size)) {
            int y = (r.top + r.bottom + text_size.cy) / 2 - 1;
            SetDCPenColor(dc, ink);
            MoveToEx(dc, r.left, y, NULL);
            LineTo(dc, min(r.right, r.left + text_size.cx), y);
        }
    } else if (id == SETTINGS_SECONDARY_BTN || id == SETTINGS_ACCENT_BTN || id == SETTINGS_KEYCAP) {
        BOOL accent = id == SETTINGS_ACCENT_BTN;
        BOOL keycap = id == SETTINGS_KEYCAP;
        UiFace face;
        COLORREF border = c->edge;
        if (disabled) {
            face = (UiFace){c->hover, c->muted};
            border = c->card_edge;
        } else if (accent) {
            face = ui_settings_accent_face(c, pressed || hot);
            border = hc ? c->ink : face.fill;
        } else if (keycap) {
            // A filled, slightly squarer chip: distinct from the outline secondary button.
            face = (UiFace){c->keycap, c->ink};
            border = c->edge;
        } else {
            BOOL sys_hl = hc && (hot || pressed);
            face = (UiFace){
                sys_hl ? c->active : (pressed ? c->pressed : (hot && !hc ? c->hover : c->surface)),
                sys_hl ? c->active_ink : c->ink
            };
            // A single light outline at rest; hover/press still show the focus ring color.
            border = (!hc && (hot || pressed)) ? c->focus : c->edge;
        }
        RECT face_r = settings_control_face(r, dpi, keycap ? 26 : 34);
        int rad = MulDiv(keycap ? 5 : 7, dpi, 96);
        ui_aa_round_rect(dc, face_r, rad, bg, face.fill, border, !accent || hc);
        HFONT font = accent ? settings_fonts.status_bold : settings_fonts.body;
        if (font) SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, face.ink);
        wchar_t caption[128] = {0};
        int n = GetWindowTextW(w, caption, ARRAYSIZE(caption));
        if (n) DrawTextW(dc, caption, n, &face_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    } else {
        wchar_t buffer[192] = {0};
        int length = GetWindowTextLengthW(w) + 1;
        wchar_t *long_label = length > (int)ARRAYSIZE(buffer) ? calloc(length, sizeof *long_label) : NULL;
        wchar_t *caption = long_label ? long_label : buffer;
        int n = GetWindowTextW(w, caption, long_label ? length : (int)ARRAYSIZE(buffer));
        const WCHAR *draw_text = caption;
        int draw_len = n;
        RECT tr = r;
        UINT align = DT_LEFT;
        HFONT font = settings_fonts.body;

        if (id == SETTINGS_PAGE_TITLE) {
            font = settings_fonts.page_title;
            ink = c->ink;
        } else if (id == SETTINGS_STATUS_BOLD || id == SETTINGS_STATUS_READY) {
            font = settings_fonts.status_bold;
            ink = c->ink;
            if (id == SETTINGS_STATUS_READY) {
                int dot = MulDiv(8, dpi, 96);
                RECT dr = {r.left + MulDiv(1, dpi, 96), (r.bottom - dot) / 2,
                           r.left + MulDiv(1, dpi, 96) + dot, (r.bottom + dot) / 2};
                ui_aa_circle(dc, dr, bg, c->success, c->success, 0);
                tr.left = dr.right + MulDiv(7, dpi, 96);
            }
        } else if (id == SETTINGS_LABEL) {
            font = settings_fonts.label;
            ink = c->ink;
        } else if (id == SETTINGS_TRAY || id == SETTINGS_TRANSFER_STATUS) {
            BOOL tray = id == SETTINGS_TRAY;
            font = tray ? settings_fonts.muted : settings_fonts.body;
            ink = tray && !hc ? c->muted : c->ink;
            BOOL online = wcsstr(caption, tray ? L"运行中" : L"共享已开启") != NULL;
            int dot = MulDiv(tray ? 6 : 7, dpi, 96);
            int x = r.left + MulDiv(tray ? 17 : 0, dpi, 96);
            RECT dr = {x, (r.bottom - dot) / 2, x + dot, (r.bottom + dot) / 2};
            COLORREF dcolor = online ? c->success : (tray ? c->warning : c->muted);
            ui_aa_circle(dc, dr, bg, dcolor, dcolor, 0);
            tr.left = dr.right + MulDiv(tray ? 15 : 9, dpi, 96);
            if (draw_len > 0 && draw_text[0] == L'●') {
                ++draw_text; --draw_len;
                while (draw_len > 0 && draw_text[0] == L' ') { ++draw_text; --draw_len; }
            }
        } else if (id == SETTINGS_INFO_NOTE) {
            font = settings_fonts.muted;
            ink = hc ? c->ink : c->muted;
            int icon_side = MulDiv(14, dpi, 96);
            int icon_x = r.left;
            int icon_y = (r.bottom - icon_side) / 2;
            ui_aa_info_icon(dc, icon_x, icon_y, icon_side, bg, ink, dpi);
            tr.left = icon_x + icon_side + MulDiv(7, dpi, 96);
        } else if (id == SETTINGS_CENTER || id == SETTINGS_EMPTY_TITLE) {
            align = DT_CENTER;
            font = id == SETTINGS_CENTER ? settings_fonts.muted : settings_fonts.status_bold;
            ink = id == SETTINGS_CENTER && !hc ? c->muted : c->ink;
        } else if (id == SETTINGS_WRAPPED) {
            font = settings_fonts.muted;
            ink = hc ? c->ink : c->muted;
        } else if (id == SETTINGS_FEEDBACK) {
            font = settings_fonts.muted;
            ink = c->warning;
        } else if (id == SETTINGS_MUTED || id == SETTINGS_MUTED_RIGHT) {
            font = settings_fonts.muted;
            ink = hc ? c->ink : c->muted;
            if (id == SETTINGS_MUTED_RIGHT) align = DT_RIGHT;
        } else if (id == SETTINGS_PLUS) {
            font = settings_fonts.body;
            ink = hc ? c->ink : c->muted;
            align = DT_CENTER;
        }

        if (font) SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        if (draw_len > 0) {
            BOOL wraps = id == SETTINGS_FEEDBACK || id == SETTINGS_WRAPPED;
            UINT flags = DT_NOPREFIX | (wraps ? DT_WORDBREAK | DT_EDITCONTROL
                : (DT_SINGLELINE | DT_VCENTER | align | DT_END_ELLIPSIS));
            DrawTextW(dc, draw_text, draw_len, &tr, flags);
        }
        free(long_label);
    }

    if (settings_is_button_face(id) && GetFocus() == w &&
        !(SendMessageW(w, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        RECT fr;
        GetClientRect(w, &fr);
        if (id == SETTINGS_SECONDARY_BTN || id == SETTINGS_ACCENT_BTN || id == SETTINGS_SELECT_TRIGGER)
            fr = settings_control_face(fr, dpi, 34);
        int rad = MulDiv(7, dpi, 96) * 2;
        if (id == SETTINGS_SWITCH) {
            WCHAR label[8] = {0};
            GetWindowTextW(w, label, ARRAYSIZE(label));
            BOOL compact = !wcscmp(label, L"共享");
            int track_h = MulDiv(compact ? 19 : 22, dpi, 96), track_w = MulDiv(compact ? 32 : 38, dpi, 96);
            if (track_w > fr.right) track_w = fr.right;
            if (track_h > fr.bottom) track_h = fr.bottom;
            fr.left = fr.right - track_w;
            fr.top = (fr.bottom - track_h) / 2;
            fr.bottom = fr.top + track_h;
            InflateRect(&fr, 0, 1);
            if (fr.top < 0) fr.top = 0;
            if (fr.bottom > r.bottom) fr.bottom = r.bottom;
            rad = fr.bottom - fr.top;
        } else if (id == SETTINGS_MIN || id == SETTINGS_CLOSE) {
            int pad_x = MulDiv(4, dpi, 96), pad_y = MulDiv(5, dpi, 96);
            if (fr.right - fr.left > pad_x * 2 + 4 && fr.bottom - fr.top > pad_y * 2 + 4) {
                fr.left += pad_x;
                fr.top += pad_y;
                fr.right -= pad_x;
                fr.bottom -= pad_y;
            } else {
                InflateRect(&fr, -1, -1);
            }
        } else {
            InflateRect(&fr, -1, -1);
        }
        if (hc) DrawFocusRect(dc, &fr);
        else {
            SelectObject(dc, GetStockObject(NULL_BRUSH));
            SetDCPenColor(dc, c->focus);
            RoundRect(dc, fr.left, fr.top, fr.right, fr.bottom, rad, rad);
        }
    }
    RestoreDC(dc, saved);
    return TRUE;
}

// Compose the background, rounded face, text and focus cue before showing any
// pixels. Both WM_PAINT and the stock BUTTON's direct custom draws use this path.
static void present_settings_face(HWND w, HDC dc, DWORD_PTR face) {
    RECT r;
    if (settings_is_button_face(face) && GetClientRect(w, &r) && r.right > 0 && r.bottom > 0) {
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bitmap = mem ? CreateCompatibleBitmap(dc, r.right, r.bottom) : NULL;
        HGDIOBJ old = bitmap ? SelectObject(mem, bitmap) : NULL;
        BOOL painted = old && paint_settings_face(w, mem, face) &&
            BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        if (old) SelectObject(mem, old);
        if (bitmap) DeleteObject(bitmap);
        if (mem) DeleteDC(mem);
        if (painted) return;
    }
    paint_settings_face(w, dc, face);
}

static void track_settings_hover(HWND w, UINT msg) {
    if (msg == WM_MOUSEMOVE) {
        if (GetPropW(w, settings_hover_key)) return;
        // Captured moves can still arrive after the pointer leaves the button.
        POINT p;
        if (GetCapture() == w && (!GetCursorPos(&p) || WindowFromPoint(p) != w)) return;
        TRACKMOUSEEVENT track = {.cbSize = sizeof track, .dwFlags = TME_LEAVE, .hwndTrack = w};
        if (!TrackMouseEvent(&track) || !SetPropW(w, settings_hover_key, (HANDLE)1)) return;
    } else if (!RemovePropW(w, settings_hover_key)) {
        return;
    }
    InvalidateRect(w, NULL, FALSE);
}

static LRESULT CALLBACK settings_face_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                          UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_NCDESTROY) {
        free_tile(w);
        if (ref == SETTINGS_TITLE) settings_title = NULL;
        RemovePropW(w, settings_face_key);
        RemovePropW(w, settings_hover_key);
        RemoveWindowSubclass(w, settings_face_proc, id);
    }
    if (ref == SETTINGS_FILE_TILE &&
        (msg == WM_NCHITTEST || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP)) {
        HWND row = GetParent(w);
        for (HWND button = GetWindow(row, GW_CHILD); button; button = GetWindow(button, GW_HWNDNEXT)) {
            if ((DWORD_PTR)GetPropW(button, settings_face_key) != SETTINGS_FEED_BTN) continue;
            if (msg == WM_NCHITTEST) return HTCLIENT;
            if (msg == WM_LBUTTONDOWN) { SetCapture(w); return 0; }
            if (GetCapture() == w) {
                ReleaseCapture();
                RECT bounds;
                POINT point = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (GetClientRect(w, &bounds) && PtInRect(&bounds, point)) {
                    SetFocus(button);
                    SendMessageW(button, BM_CLICK, 0, 0);
                }
            }
            return 0;
        }
    }
    if (ref == SETTINGS_TITLE && msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_ERASEBKGND) return 1;
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) &&
        settings_is_container_face(ref) && !settings_colors.high_contrast) {
        ensure_settings_palette();
        HDC dc = (HDC)wp;
        COLORREF bg = settings_colors.surface;
        SetTextColor(dc, settings_colors.ink);
        SetBkColor(dc, bg);
        SetBkMode(dc, TRANSPARENT);
        SetDCBrushColor(dc, bg);
        return (LRESULT)GetStockObject(DC_BRUSH);
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps = {0};
        HDC dc = BeginPaint(w, &ps);
        if (dc) present_settings_face(w, dc, ref);
        EndPaint(w, &ps);
        return 0;
    }
    if (msg == WM_PRINTCLIENT) {
        paint_settings_face(w, (HDC)wp, ref);
        return 0;
    }
    BOOL button = settings_is_button_face(ref);
    if (ref == SETTINGS_FEED_BTN && msg == WM_SETFOCUS) {
        GetWindowTextW(w, feed_focus_label, ARRAYSIZE(feed_focus_label));
        // Progress may change while the details page is open.
        WCHAR *device = wcschr(feed_focus_label, L'\t');
        WCHAR *status = device ? wcschr(device + 1, L'\t') : NULL;
        if (status) *status = 0;
    }
    if (button && (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE))
        track_settings_hover(w, msg);
    LRESULT result = DefSubclassProc(w, msg, wp, lp);
    // The stock Button class can repaint directly during state/text changes. Keep
    // its auto-check/accessibility semantics, but restore our face immediately.
    if (button && (msg == BM_SETCHECK || msg == BM_SETSTATE || msg == BM_CLICK || msg == WM_ENABLE ||
        msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_UPDATEUISTATE || msg == WM_SETTEXT ||
        msg == WM_STYLECHANGED || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
        msg == WM_LBUTTONDBLCLK || msg == WM_CANCELMODE || msg == WM_KEYDOWN || msg == WM_KEYUP ||
        msg == WM_CAPTURECHANGED))
        RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
    return result;
}

static LRESULT CALLBACK settings_draw_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                            UINT_PTR id, DWORD_PTR ref) {
    (void)ref;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, settings_draw_proc, id);
    if (msg == WM_NOTIFY && lp) {
        const NMHDR *note = (const NMHDR *)lp;
        if (note->code == NM_CUSTOMDRAW) {
            const NMCUSTOMDRAW *draw = (const NMCUSTOMDRAW *)lp;
            DWORD_PTR face = (DWORD_PTR)GetPropW(note->hwndFrom, settings_face_key);
            if (face && draw->dwDrawStage == CDDS_PREPAINT) {
                present_settings_face(note->hwndFrom, draw->hdc, face);
                return CDRF_SKIPDEFAULT;
            }
        }
    }
    return DefSubclassProc(w, msg, wp, lp);
}

typedef struct {
    HWND sidebar;
    HWND detail_back, feed_focus;
    BOOL detail;
    int active_tab;
} SettingsLayoutScan;

static BOOL CALLBACK scan_settings_layout(HWND w, LPARAM lp) {
    SettingsLayoutScan *scan = (SettingsLayoutScan *)lp;
    wchar_t klass[32], label[128] = {0};
    if (!GetClassNameW(w, klass, ARRAYSIZE(klass))) return TRUE;
    GetWindowTextW(w, label, ARRAYSIZE(label));
    if (!wcscmp(klass, L"Static")) {
        if (!wcscmp(label, L"软件更新")) scan->active_tab = 2;
        else if (!wcscmp(label, L"传输详情")) { scan->active_tab = 1; scan->detail = TRUE; }
        else if (!wcscmp(label, L"传输记录") || !wcscmp(label, L"我的设备") ||
                 !wcscmp(label, L"添加设备")) scan->active_tab = 1;
    } else if (!wcscmp(klass, L"Button") && !settings_is_file_link(w) && !wcscmp(label, L"退出拾光")) {
        scan->sidebar = GetParent(w);
    }
    return TRUE;
}

static BOOL CALLBACK style_settings_controls(HWND w, LPARAM lp) {
    SettingsLayoutScan *scan = (SettingsLayoutScan *)lp;
    wchar_t klass[32], label[768] = {0};
    if (!GetClassNameW(w, klass, ARRAYSIZE(klass))) return TRUE;
    int n = GetWindowTextW(w, label, ARRAYSIZE(label));
    uintptr_t role = leaf_ui_role(w);
    UINT_PTR face = 0;

    if (!wcscmp(klass, L"Button")) {
        if (scan->active_tab == 1 && wcschr(label, L'\t')) {
            face = SETTINGS_FEED_BTN;
            size_t length = wcslen(feed_focus_label);
            if (length && length < ARRAYSIZE(label) && label[length] == L'\t' &&
                !wcsncmp(label, feed_focus_label, length) && !scan->feed_focus) scan->feed_focus = w;
        }
        else if (scan->detail && !wcscmp(label, L"‹ 传输记录")) {
            face = SETTINGS_LINK;
            scan->detail_back = w;
        }
        else if (!wcscmp(label, L"我的设备")) face = SETTINGS_DEVICES_BTN;
        else if (!wcscmp(label, L"保存文件")) face = SETTINGS_DOWNLOAD_BTN;
        else if (settings_is_file_link(w)) face = SETTINGS_LINK;
        else if (!wcscmp(label, L"登录 Windows 时启动拾光") ||
            !wcscmp(label, L"自动下载更新") || !wcscmp(label, L"共享"))
            face = SETTINGS_SWITCH;
        else if (role == LEAF_ROLE_SELECT_TRIGGER)
            face = SETTINGS_SELECT_TRIGGER;
        else if (!wcscmp(label, L"常规"))
            face = scan->active_tab == 0 ? SETTINGS_NAV_ACTIVE : SETTINGS_NAV_IDLE;
        else if (!wcscmp(label, L"传输"))
            face = scan->active_tab == 1 ? SETTINGS_NAV_ACTIVE : SETTINGS_NAV_IDLE;
        else if (!wcsncmp(label, L"软件更新", 4))
            face = scan->active_tab == 2 ? SETTINGS_NAV_ACTIVE : SETTINGS_NAV_IDLE;
        else if (!wcscmp(label, L"重启更新") || !wcscmp(label, L"下载更新") ||
                 !wcscmp(label, L"重试下载") || !wcscmp(label, L"检查并安装更新") ||
                 !wcscmp(label, L"开启共享") || !wcscmp(label, L"批准此设备") ||
                 !wcscmp(label, L"添加设备") || !wcscmp(label, L"手工添加") ||
                 !wcscmp(label, L"确认停止") || !wcscmp(label, L"确认撤销"))
            face = SETTINGS_ACCENT_BTN;
        else if (!wcscmp(label, L"退出拾光")) face = SETTINGS_QUIT;
        else if (!wcscmp(label, L"我的设备 ›") || !wcscmp(label, L"复制指纹") ||
                 !wcsncmp(label, L"‹ ", 2)) face = SETTINGS_LINK;
        else if (!wcscmp(label, L"更改") || !wcscmp(label, L"重新录入") ||
                 !wcscmp(label, L"取消录入") || !wcscmp(label, L"重试保存关闭") ||
                 !wcscmp(label, L"取消自动安装") || !wcscmp(label, L"关闭共享") ||
                 !wcscmp(label, L"同一局域网") || !wcscmp(label, L"公网直连") ||
                 !wcscmp(label, L"自建中继") || !wcsncmp(label, L"✓  ", 3) ||
                 !wcscmp(label, L"复制密钥") || wcsstr(label, L"共享密钥…") ||
                 !wcscmp(label, L"查看去向 ›") || !wcscmp(label, L"收起去向") ||
                 !wcscmp(label, L"保存…") || !wcscmp(label, L"另存…") || !wcscmp(label, L"停止") ||
                 !wcscmp(label, L"暂停") || !wcscmp(label, L"继续") || !wcscmp(label, L"重试") ||
                 !wcscmp(label, L"暂不停止") || !wcscmp(label, L"撤销") ||
                 !wcscmp(label, L"暂不撤销") ||
                 !wcscmp(label, L"填入") || !wcscmp(label, L"生成 256 位密钥") ||
                 !wcscmp(label, L"派生中继准入值") || !wcscmp(label, L"复制准入值"))
            face = SETTINGS_SECONDARY_BTN;
        else if (!wcscmp(label, L"最小化")) face = SETTINGS_MIN;
        else if (!wcscmp(label, L"关闭")) face = SETTINGS_CLOSE;
    } else if (!wcscmp(klass, L"Static")) {
        if (w == scan->sidebar) {
            face = SETTINGS_SIDEBAR;
        } else if (role == LEAF_ROLE_SEPARATOR) {
            face = SETTINGS_DIVIDER;
        } else if (GetWindow(w, GW_CHILD) != NULL) {
            face = SETTINGS_WRAPPER;
        } else if (n == 0) {
            RECT r;
            int dpi = (int)GetDpiForWindow(w);
            if (!dpi) dpi = 96;
            if (GetClientRect(w, &r) && r.bottom - r.top >= 1 && r.bottom - r.top <= MulDiv(2, dpi, 96))
                face = SETTINGS_DIVIDER;
            else
                face = SETTINGS_WRAPPER;
        } else if (role == LEAF_ROLE_BADGE) {
            face = SETTINGS_FILE_TILE;
        } else if (role == LEAF_ROLE_KBD) {
            face = SETTINGS_KEYCAP;
        } else if (!wcscmp(label, L"拾光截图")) {
            face = SETTINGS_TITLE;
            settings_title = w;
        } else if (!wcscmp(label, L"常规") || !wcscmp(label, L"传输记录") || !wcscmp(label, L"传输详情") ||
                   !wcscmp(label, L"我的设备") || !wcscmp(label, L"软件更新") ||
                   !wcscmp(label, L"添加设备")) {
            face = SETTINGS_PAGE_TITLE;
        } else if (!wcscmp(label, L"设备互传")) {
            face = SETTINGS_DEVICES_ART;
        } else if (!wcscmp(label, L"暂时无法读取传输记录")) {
            face = SETTINGS_EMPTY_TITLE;
        } else if (!wcscmp(label, L"开启共享后，截图或复制的文件") ||
                   !wcscmp(label, L"截图或复制的文件") ||
                   !wcscmp(label, L"会自动发送给已就绪的设备。")) {
            face = SETTINGS_CENTER;
        } else if (label[0] == L'●') {
            face = wcsstr(label, L"托盘") || wcsstr(label, L"通知区域") ?
                SETTINGS_TRAY : SETTINGS_TRANSFER_STATUS;
        } else if (!wcsncmp(label, L"关闭设置窗口后", 7) || !wcsncmp(label, L"通知区域图标不可用，", 10)) {
            face = SETTINGS_INFO_NOTE;
        } else if (label[0] == L'ⓘ' || !wcsncmp(label, L"无法", 2) || !wcsncmp(label, L"已有", 2)) {
            face = SETTINGS_FEEDBACK;
        } else if ((n == 1 && ((label[0] >= L'A' && label[0] <= L'Z') ||
                  (label[0] >= L'0' && label[0] <= L'9') || wcschr(L"←↑→↓", label[0]))) ||
                 (n >= 2 && n <= 3 && label[0] == L'F' && label[1] >= L'1' && label[1] <= L'9') ||
                 !wcscmp(label, L"Ctrl") || !wcscmp(label, L"Alt") || !wcscmp(label, L"Shift") ||
                 !wcscmp(label, L"Win") || !wcscmp(label, L"Space") || !wcscmp(label, L"PgUp") ||
                 !wcscmp(label, L"PgDn") || !wcscmp(label, L"End") || !wcscmp(label, L"Home") ||
                 !wcscmp(label, L"Ins") || !wcscmp(label, L"Del")) {
            face = SETTINGS_KEYCAP;
        } else if (!wcscmp(label, L"新版本已就绪")) {
            face = SETTINGS_STATUS_READY;
        } else if (!wcscmp(label, L"发现新版本")) {
            face = SETTINGS_STATUS_BOLD;
        } else if (!wcscmp(label, L"区域截图快捷键") || !wcscmp(label, L"更新通道") ||
                   !wcscmp(label, L"自动下载更新") || !wcscmp(label, L"登录 Windows 时启动拾光") ||
                   !wcscmp(label, L"手动更新") || !wcscmp(label, L"本机设备指纹") ||
                   !wcsncmp(label, L"已批准设备", 5) ||
                   !wcscmp(label, L"暂无可用更新") || !wcscmp(label, L"已是最新版本") ||
                   !wcscmp(label, L"等待自动检查") ||
                   !wcscmp(label, L"正在检查更新") || !wcscmp(label, L"暂时无法检查更新") ||
                   !wcscmp(label, L"正在下载更新") || !wcscmp(label, L"正在下载并验证") ||
                   !wcscmp(label, L"下载未成功") ||
                   !wcscmp(label, L"正在准备重启") || !wcsncmp(label, L"请按", 2)) {
            face = SETTINGS_LABEL;
        } else if (!wcsncmp(label, L"当前版本", 4)) {
            face = SETTINGS_MUTED_RIGHT;
        } else if (!wcscmp(label, L"+")) {
            face = SETTINGS_PLUS;
        } else {
            RECT r;
            int dpi = (int)GetDpiForWindow(w);
            face = GetClientRect(w, &r) && r.bottom >= MulDiv(38, dpi ? dpi : 96, 96)
                ? SETTINGS_WRAPPED : SETTINGS_MUTED;
        }
    }
    if (face && SetWindowSubclass(w, settings_face_proc, 1, face) &&
        settings_is_button_face(face) && SetPropW(w, settings_face_key, (HANDLE)face))
        SetWindowSubclass(GetParent(w), settings_draw_proc, 1, 0);
    return TRUE;
}

static BOOL is_select_popup_window(HWND w) {
    if (!w) return FALSE;
    if (settings && GetWindow(w, GW_OWNER) != settings) return FALSE;
    wchar_t klass[32] = {0};
    return GetClassNameW(w, klass, ARRAYSIZE(klass)) && !wcsncmp(klass, L"LeafSelectPopup-", 16);
}

static BOOL CALLBACK style_select_popup_window(HWND w, LPARAM lp) {
    (void)lp;
    if (is_select_popup_window(w)) {
        DWORD corner = settings_colors.high_contrast ? 0u : 3u; // DWMWCP_DEFAULT vs DWMWCP_ROUNDSMALL
        DwmSetWindowAttribute(w, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner);
        InvalidateRect(w, NULL, TRUE);
    }
    return TRUE;
}

static void invalidate_select_popups(void) {
    if (settings) EnumThreadWindows(GetCurrentThreadId(), style_select_popup_window, 0);
}

int sg_is_select_popup_dc(HDC dc) {
    return dc != NULL && is_select_popup_window(WindowFromDC(dc));
}

uint32_t sg_settings_popup_color(int slot) {
    ensure_settings_palette();
    switch (slot) {
    case 0: return settings_colors.surface;
    case 1: return settings_colors.active;
    case 2: return settings_colors.edge;
    case 3: return settings_colors.ink;
    case 4: return settings_colors.active_ink;
    case 5: return settings_colors.muted;
    default: return settings_colors.surface;
    }
}

void sg_style_settings(void) {
    if (settings) {
        ensure_settings_palette();
        settings_title = NULL;
        SettingsLayoutScan scan = {0};
        EnumChildWindows(settings, scan_settings_layout, (LPARAM)&scan);
        EnumChildWindows(settings, style_settings_controls, (LPARAM)&scan);
        if (settings_showed_detail != scan.detail && GetForegroundWindow() == settings) {
            HWND next = scan.detail ? scan.detail_back : scan.feed_focus;
            if (next) SetFocus(next);
        }
        settings_showed_detail = scan.detail;
        invalidate_select_popups();
        RedrawWindow(settings, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
}

void sg_settings_caption(int close) {
    if (settings) PostMessageW(settings, close ? WM_CLOSE : WM_SYSCOMMAND, close ? 0 : SC_MINIMIZE, 0);
}

static LRESULT CALLBACK settings_subclass(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                           UINT_PTR id, DWORD_PTR ref) {
    (void)ref;
    if (recording_hook && (msg == WM_CLOSE || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE))) {
        BOOL cancel = recording_hotkey;
        sg_record_hotkey(0);
        if (cancel) PostMessageW(w, SG_RECORD_MESSAGE, 0, 0);
    }
    if (msg == WM_ERASEBKGND) {
        ensure_settings_palette();
        RECT r;
        GetClientRect(w, &r);
        HDC dc = (HDC)wp;
        COLORREF old = SetDCBrushColor(dc, settings_colors.surface);
        FillRect(dc, &r, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, old);
        return 1;
    }
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) && !settings_colors.high_contrast) {
        ensure_settings_palette();
        HDC dc = (HDC)wp;
        SetTextColor(dc, settings_colors.ink);
        SetBkColor(dc, settings_colors.surface);
        SetBkMode(dc, TRANSPARENT);
        SetDCBrushColor(dc, settings_colors.surface);
        return (LRESULT)GetStockObject(DC_BRUSH);
    }
    if (msg == RECEIPT_PREVIEW_READY) {
        finish_receipt_preview();
        RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
        return 0;
    }
    if (msg == WM_DPICHANGED || msg == WM_THEMECHANGED || msg == WM_SETTINGCHANGE ||
        msg == WM_SYSCOLORCHANGE) {
        LRESULT result = DefSubclassProc(w, msg, wp, lp);
        if (msg == WM_DPICHANGED) clear_settings_fonts();
        refresh_ui_palette();
        refresh_settings_palette();
        sg_style_settings();
        return result;
    }
    if (msg == WM_NCHITTEST && settings_title && !IsIconic(w)) {
        LRESULT hit = DefSubclassProc(w, msg, wp, lp);
        RECT caption;
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (hit == HTCLIENT && settings_title && GetWindowRect(settings_title, &caption) &&
            PtInRect(&caption, pt)) return HTCAPTION;
        return hit;
    }
    if (msg == WM_NCLBUTTONDBLCLK && wp == HTCAPTION) return 0;
    if (msg == WM_CLOSE) {
        if (tray_ready) ShowWindow(w, SW_HIDE);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        sg_record_hotkey(0);
        finish_receipt_preview();
        clear_settings_fonts();
        settings_title = NULL;
        feed_focus_label[0] = 0;
        settings_showed_detail = FALSE;
        settings = NULL;
        RemoveWindowSubclass(w, settings_subclass, id);
    }
    return DefSubclassProc(w, msg, wp, lp);
}

int sg_bind_settings(HWND w) {
    if (!SetWindowSubclass(w, settings_subclass, 1, 0)) return 0;
    settings = w;
    refresh_settings_palette();
    // Win32 shows a disabled maximize button beside an enabled minimize button.
    // Use two native Button children in the caption instead, retaining system commands.
    LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    DWORD border_style = (DWORD)(style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX));
    RECT frame;
    if (!GetClientRect(w, &frame) || !AdjustWindowRectExForDpi(&frame, border_style, FALSE,
        (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE), GetDpiForWindow(w))) return 0;
    SetLastError(0);
    if (!SetWindowLongPtrW(w, GWL_STYLE, border_style) && GetLastError()) return 0;
    if (!SetWindowPos(w, NULL, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                      SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) return 0;

    // Center the final frame before the first show; later shows retain placement.
    MONITORINFO monitor = {.cbSize = sizeof monitor};
    RECT outer;
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !GetWindowRect(w, &outer)) return 0;
    RECT work = monitor.rcWork;
    int x = work.left + (work.right - work.left - (outer.right - outer.left)) / 2;
    int y = work.top + (work.bottom - work.top - (outer.bottom - outer.top)) / 2;
    if (!SetWindowPos(w, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)) return 0;

    DWORD rounded = 2; // DWMWCP_ROUND; on older Windows this preference is ignored.
    DwmSetWindowAttribute(w, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &rounded, sizeof rounded);
    DWORD no_border = 0xfffffffeu; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(w, 34 /* DWMWA_BORDER_COLOR */, &no_border, sizeof no_border);
    SendMessageW(w, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
    SendMessageW(w, WM_SETICON, ICON_BIG, (LPARAM)large_icon);
    return 1;
}

static void show_settings(void) {
    if (!settings) return;
    sync_ui_theme();
    sg_style_settings();
    ShowWindow(settings, IsIconic(settings) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(settings);
    PostMessageW(settings, SG_TRAY_MESSAGE, (WPARAM)tray_ready, 0);
}

int sg_sharing_ensure(void) {
    if (!owner) return 0;
    if (!share_listener && !(share_listener = AddClipboardFormatListener(owner))) {
        notice(L"无法监听文件复制，未开启共享。");
        return 0;
    }
    return SGNative("") != 0;
}

char *sg_sharing_state(void) {
    if (!sg_sharing_ensure()) return NULL;
    return SGState();
}

char *sg_sharing_control(const char *request_json) {
    if (!sg_sharing_ensure()) return NULL;
    return SGControl(request_json);
}

void sg_sharing_free(void *ptr) {
    SGFree(ptr);
}

int sg_sharing_export(const char *item_id) {
    HRESULT hr = export_inbox_dialog(settings ? settings : owner, item_id);
    if (hr == S_OK) return 0;
    if (hr == S_FALSE) return 1;
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) || hr == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS))
        return 2;
    return -1;
}

int sg_sharing_copy_text(const char *utf8) {
    if (!utf8 || !*utf8) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (wlen <= 0) return 0;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)wlen * sizeof(wchar_t));
    if (!mem) return 0;
    wchar_t *dst = GlobalLock(mem);
    if (!dst || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, dst, wlen)) {
        if (dst) GlobalUnlock(mem);
        GlobalFree(mem);
        return 0;
    }
    GlobalUnlock(mem);
    BOOL ok = FALSE;
    if (OpenClipboard(settings ? settings : owner)) {
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem)) {
            mem = NULL;
            ok = TRUE;
        }
        CloseClipboard();
    }
    if (mem) GlobalFree(mem);
    return ok ? 1 : 0;
}

int sg_sharing_random_key(char out[65]) {
    if (!out) return 0;
    HCRYPTPROV prov = 0;
    unsigned char raw[32];
    if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT | CRYPT_SILENT))
        return 0;
    BOOL ok = CryptGenRandom(prov, sizeof raw, raw);
    CryptReleaseContext(prov, 0);
    if (!ok) return 0;
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = hex[(raw[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[raw[i] & 0xf];
    }
    out[64] = '\0';
    return 1;
}

static INT_PTR CALLBACK edit_key(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        SendDlgItemMessageW(dlg, 121, EM_SETLIMITTEXT, 65, 0);
        SetDlgItemTextA(dlg, 121, (const char *)lp);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        WCHAR value[66];
        int n = GetDlgItemTextW(dlg, 121, value, 66);
        if (n && (n != 64 || wcsspn(value, L"0123456789abcdef") != 64)) {
            SecureZeroMemory(value, sizeof value);
            MessageBoxW(dlg, L"请填写完整的 64 位小写十六进制密钥。", L"共享密钥", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        char *out = (char *)GetWindowLongPtrW(dlg, DWLP_USER);
        for (int i=0; i<=n; ++i) out[i]=(char)value[i];
        SecureZeroMemory(value, sizeof value);
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) {
        EndDialog(dlg, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

int sg_sharing_edit_key(char key[65]) {
    return DialogBoxParamW(instance, MAKEINTRESOURCEW(120), settings, edit_key, (LPARAM)key) == IDOK;
}

static void open_sharing(HWND w) {
    (void)w;
    if (!sg_sharing_ensure()) {
        notice(L"无法打开本机共享存储。");
        return;
    }
    show_settings();
    if (settings) PostMessageW(settings, SG_TRANSFER_MESSAGE, 0, 0);
}

static void copied_files(HWND w, BOOL retry) {
    DWORD seq = GetClipboardSequenceNumber();
    if (!SGActive()) {clip_baseline(&clip,seq);KillTimer(w,SHARE_RETRY_TIMER);return;}
    if (retry) {
        KillTimer(w,SHARE_RETRY_TIMER);
        if (!clip_retry(&clip,seq)) {SGClipboardWarning();return;}
    } else {
        if (clip.pending && seq!=clip.seen) SGClipboardWarning();
        if (!clip_event(&clip,seq)) return;
        KillTimer(w,SHARE_RETRY_TIMER);
    }
    if (!OpenClipboard(w)) {
        if (!clip_busy(&clip) || !SetTimer(w,SHARE_RETRY_TIMER,50,NULL)) SGClipboardWarning();
        return;
    }
    if (GetClipboardSequenceNumber()!=seq || !IsClipboardFormatAvailable(CF_HDROP)) {CloseClipboard();return;}
    char *paths[32]={0};
    // Explorer uses the same drop list for Cut; only process Copy, never text.
    HANDLE preferred = GetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"));
    DWORD *effect = preferred && GlobalSize(preferred) >= sizeof(DWORD) ? GlobalLock(preferred) : NULL;
    BOOL copying = !effect || (*effect & DROPEFFECT_COPY);
    if (effect) GlobalUnlock(preferred);
    HDROP files = copying ? (HDROP)GetClipboardData(CF_HDROP) : NULL;
    UINT count = files ? DragQueryFileW(files, 0xffffffff, NULL, 0) : 0;
    for (UINT i = 0; i < count && i < 32; ++i) {
        wchar_t path[32768];
        UINT n = DragQueryFileW(files, i, NULL, 0);
        if (n < 3 || n >= ARRAYSIZE(path) || DragQueryFileW(files,i,path,ARRAYSIZE(path)) != n ||
            path[1] != L':' || path[2] != L'\\') continue;
        wchar_t drive[] = {path[0], L':', L'\\', 0};
        UINT type = GetDriveTypeW(drive);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        char *utf = malloc((size_t)n * 4 + 1);
        if (utf && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf, (int)n*4+1,NULL,NULL))
            paths[i]=utf;
        else free(utf);
    }
    CloseClipboard();
    for (UINT i=0;i<32;++i) if(paths[i]){SGFile(paths[i]);free(paths[i]);}
}

static void arm_tray_capture(UINT delay) {
    if (SetTimer(owner, TRAY_CAPTURE_TIMER, delay, NULL)) return;
    cancel_capture();
    notice(L"无法安排托盘截图，请重试。");
}

static void tray_menu(void) {
    if (phase != IDLE || menu_open) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    UINT has_image = recent.bgra ? MF_ENABLED : MF_GRAYED;
    AppendMenuW(menu, MF_STRING, CMD_CAPTURE, L"区域截图");
    AppendMenuW(menu, MF_STRING | has_image, CMD_COPY, L"复制上次截图");
    AppendMenuW(menu, MF_STRING | has_image, CMD_SAVE, L"另存上次截图为 PNG…");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, CMD_SHARE, SGActive() ? L"传输（共享中）…" : L"传输…");
    AppendMenuW(menu, MF_STRING, CMD_SETTINGS, L"设置…");
    if (update_available) AppendMenuW(menu, MF_STRING, CMD_UPDATE, L"重启更新");
    AppendMenuW(menu, MF_STRING, CMD_ASK_EXIT, L"退出");
    POINT p;
    int chosen = 0;
    menu_open = TRUE;
    if (GetCursorPos(&p)) {
        SetForegroundWindow(owner);
        chosen = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                     p.x, p.y, 0, owner, NULL);
    }
    DestroyMenu(menu);
    menu_open = FALSE;
    PostMessageW(owner, WM_NULL, 0, 0);
    if (chosen == CMD_CAPTURE) {
        BOOL selection_fade = TRUE;
        // Windows can keep the chosen row visible after TrackPopupMenu returns.
        // There is no completion notification for that separate animation.
        if (!SystemParametersInfoW(SPI_GETSELECTIONFADE, 0, &selection_fade, 0) || selection_fade) {
            phase = WAITING_FOR_MENU;
            tray_capture_deadline = GetTickCount64() + TRAY_SELECTION_FADE_MS;
            arm_tray_capture(TRAY_SELECTION_FADE_MS);
            return;
        }
    }
    if (chosen) PostMessageW(owner, COMMAND_MSG, (WPARAM)chosen, 0);
}

static LRESULT CALLBACK owner_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (taskbar_created && msg == taskbar_created) {
        if (settings) {
            tray_ready = add_tray();
            if (share_listener) {
                if (!tray_ready) SGSuspend(); else SGResume();
            }
            PostMessageW(settings, SG_TRAY_MESSAGE, (WPARAM)tray_ready, 0);
            if (!tray_ready && phase == IDLE) show_settings();
        }
        return 0;
    }
    switch (msg) {
    case WM_CLIPBOARDUPDATE: copied_files(w,FALSE); return 0;
    case WM_TIMER:
        if (wp == TRAY_CAPTURE_TIMER) {
            if (phase != WAITING_FOR_MENU) return 0;
            ULONGLONG now = GetTickCount64();
            // KillTimer leaves any already queued notifications in the queue.
            if (now < tray_capture_deadline) arm_tray_capture((UINT)(tray_capture_deadline - now));
            else {
                KillTimer(w, TRAY_CAPTURE_TIMER);
                phase = IDLE;
                start_capture();
            }
            return 0;
        }
        if (wp==SHARE_RETRY_TIMER){copied_files(w,TRUE);return 0;}
        if (wp==UPDATE_TIMER && share_listener && SGNeedsBaseline()){
            clip_baseline(&clip,GetClipboardSequenceNumber());KillTimer(w,SHARE_RETRY_TIMER);SGActivateAfterBaseline();
        }
        if (wp == UPDATE_TIMER && share_listener && sharing_shown != !!SGActive()) {
            sharing_shown = !sharing_shown;
            NOTIFYICONDATAW data = tray_data();
            data.uFlags = NIF_TIP | NIF_SHOWTIP;
            wcscpy(data.szTip, sharing_shown ? L"拾光截图 · 跨设备共享中" : APP_TITLE);
            Shell_NotifyIconW(NIM_MODIFY, &data);
            notice(sharing_shown ? L"跨设备共享已开启。可从托盘查看或关闭。" : L"跨设备共享已关闭。");
        }
        if (wp == UPDATE_TIMER && settings) PostMessageW(settings, SG_UPDATE_MESSAGE, 0, 0);
        return 0;
    case WM_POWERBROADCAST:
        if ((wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) && settings)
            PostMessageW(settings, SG_UPDATE_MESSAGE, 0, 0);
        return TRUE;
    case PREVIEW_WAKE:
        return 0; // Leaf's post-dispatch hook handles the latched failure.
    case WM_HOTKEY:
        if (escape_registered && wp == HOTKEY_CANCEL) {
            capture_escape();
        } else if (active_hotkey && wp == (WPARAM)active_hotkey) {
            if (recording_hook && settings && GetForegroundWindow() == settings) return 0;
            if (phase == EDITING && shortcut == 0x0253u) {
                // The global registration can intercept the editor's Ctrl+S.
                if (!text_input && foreground_overlay()) editor_action(ACT_SAVE);
            } else start_capture();
        }
        return 0;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        sync_ui_theme();
        break;
    case WM_DISPLAYCHANGE:
        cancel_capture();
        return 0;
    case TRAY_MSG:
        switch (LOWORD(lp)) {
        case WM_CONTEXTMENU: tray_menu(); break;
        case NIN_SELECT:
        case NIN_KEYSELECT:
            if (phase == IDLE && !menu_open) show_settings();
            break;
        }
        return 0;
    case COMMAND_MSG:
        if (wp != CMD_UPDATE && (phase != IDLE || menu_open)) return 0;
        switch (wp) {
        case CMD_CAPTURE: start_capture(); break;
        case CMD_SETTINGS: show_settings(); break;
        case CMD_SHARE: open_sharing(w); break;
        case CMD_COPY:
            if (recent.bgra) {
                phase = OUTPUT;
                copy_recent();
                idle();
            }
            break;
        case CMD_SAVE:
            if (recent.bgra) {
                phase = OUTPUT;
                HRESULT saved = save_png_dialog(w, &recent, NULL);
                if (saved == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) || saved == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS))
                    notice(L"文件名已存在，未覆盖。请另选文件名。");
                else if (FAILED(saved)) notice(L"无法保存 PNG，截图仍保留在内存中。");
                idle();
            }
            break;
        case CMD_UPDATE:
            if (update_available && settings && !PostMessageW(settings, SG_UPDATE_MESSAGE, 1, 0))
                notice(L"暂时无法开始重启更新，请稍后再试。");
            break;
        case CMD_EXIT: PostQuitMessage(0); break;
        case CMD_ASK_EXIT: {
            HWND parent = settings && IsWindowVisible(settings) ? settings : w;
            menu_open = TRUE;
            int answer = MessageBoxW(parent, L"退出后将停止截图快捷键和跨设备传输。\n确定退出拾光？",
                L"退出拾光", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION);
            menu_open = FALSE;
            if (answer == IDYES) PostQuitMessage(0);
            break;
        }
        }
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int sg_start(void) {
    // The Local namespace scopes the instance to the interactive Windows session.
    single_instance = CreateMutexW(NULL, FALSE, L"Local\\Shiguang.Screenshot.v1");
    if (!single_instance) return -1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 1;
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        return -1;
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return -1;
    com = TRUE;
    instance = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX controls = {.dwSize = sizeof controls, .dwICC = ICC_WIN95_CLASSES};
    if (!InitCommonControlsEx(&controls)) return -1;
    if (!register_panel(instance)) return -1;
    small_icon = load_app_icon(SM_CXSMICON);
    large_icon = load_app_icon(SM_CXICON);
    if (!small_icon || !large_icon) return -1;
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW controller = {.lpfnWndProc = owner_proc, .hInstance = instance, .lpszClassName = OWNER_CLASS};
    WNDCLASSW overlay = {.lpfnWndProc = overlay_proc, .hInstance = instance, .lpszClassName = CAPTURE_CLASS,
                        .hCursor = LoadCursorW(NULL, IDC_CROSS)};
    if (!taskbar_created || !RegisterClassW(&controller) || !RegisterClassW(&overlay)) return -1;
    // A hidden top-level window (not HWND_MESSAGE) receives display and Explorer broadcasts.
    owner = CreateWindowExW(WS_EX_TOOLWINDOW, OWNER_CLASS, APP_TITLE, WS_POPUP,
                            0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!owner) return -1;
    DWORD saved = 0, size = sizeof saved;
    if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"Hotkey", RRF_RT_REG_DWORD,
                     NULL, &saved, &size) == ERROR_SUCCESS) shortcut = decode_hotkey(saved);
    if (register_hotkey(HOTKEY_A, shortcut)) active_hotkey = HOTKEY_A;
    return 0;
}

void sg_ready(int background) {
    SetTimer(owner, UPDATE_TIMER, 1000, NULL);
    PostMessageW(settings, SG_UPDATE_MESSAGE, 0, 0);
    tray_ready = add_tray();
    PostMessageW(settings, SG_TRAY_MESSAGE, (WPARAM)tray_ready, 0);
    if (background) {
        if (!tray_ready) sg_exit();
        return;
    }
    if (!tray_ready) show_settings();
    else if (!active_hotkey) notice(L"截图快捷键已被占用。请在托盘设置里换一个，或从托盘截图。");
}

void sg_update_set_available(int available) { update_available = available != 0; }
void sg_update_notice(const wchar_t *message) { notice(message); }
int sg_settings_dark(void) {
    ensure_settings_palette();
    return settings_is_dark && !settings_colors.high_contrast;
}

int sg_high_contrast(void) {
    ensure_settings_palette();
    return settings_colors.high_contrast;
}
int sg_update_can_restart(void) { return phase == IDLE && !menu_open && !recording_hook; }
int sg_update_ui_ready(void) { return owner && settings && tray_ready; }
void sg_update_exit(void) { PostQuitMessage(0); }

void sg_stop(void) {
    if (share_listener) RemoveClipboardFormatListener(owner);
    SGClose();
    sg_record_hotkey(0);
    cancel_capture();
    clear_settings_fonts();
    if (active_hotkey) UnregisterHotKey(owner, active_hotkey);
    if (tray_ready) {
        NOTIFYICONDATAW data = tray_data();
        Shell_NotifyIconW(NIM_DELETE, &data);
    }
    free(recent.bgra);
    if (owner) DestroyWindow(owner);
    if (small_icon) DestroyIcon(small_icon);
    if (large_icon) DestroyIcon(large_icon);
    if (com) CoUninitialize();
    if (single_instance) CloseHandle(single_instance);
}

void sg_exit(void) { PostMessageW(owner, COMMAND_MSG, CMD_EXIT, 0); }
void sg_confirm_exit(void) { PostMessageW(owner, COMMAND_MSG, CMD_ASK_EXIT, 0); }

void sg_fatal(const char *message) {
    wchar_t detail[512];
    if (!MultiByteToWideChar(CP_UTF8, 0, message, -1, detail, ARRAYSIZE(detail)))
        wcscpy(detail, L"无法启动拾光截图。");
    MessageBoxW(NULL, detail, APP_TITLE, MB_OK | MB_ICONERROR);
}
