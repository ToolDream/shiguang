#ifndef SHIGUANG_EXPORT_WIN_H
#define SHIGUANG_EXPORT_WIN_H
#include <windows.h>
#include "crop.h"

void share_final_png(const Image *image);
BOOL publish_image(HWND owner, const Image *image);
typedef BOOL (*SaveAllowed)(void);
// S_FALSE means cancelled or no longer allowed; the target was not published.
HRESULT save_png_dialog(HWND owner, const Image *image, SaveAllowed allowed);
// Native Save As for an inbox file by 64-hex ID; never overwrites an existing file.
HBITMAP inbox_thumbnail(const char *item_id);
HRESULT export_inbox_dialog(HWND owner, const char *item_id);
#endif
