#define COBJMACROS
#include "export_win.h"
#include "../sharing/native/sharing.h"
#include <shobjidl.h>
#include <wincodec.h>
#include <stdlib.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

static HRESULT encode_png(const Image *image, IStream **encoded) {
    IWICImagingFactory *factory = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IStream *stream = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    UINT stride = (UINT)image->width * 4;
    HRESULT hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
    if (SUCCEEDED(hr))
        hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IWICImagingFactory, (void **)&factory);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(encoder, stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetSize(frame, (UINT)image->width, (UINT)image->height);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetPixelFormat(frame, &format);
    if (SUCCEEDED(hr) && !IsEqualGUID(&format, &GUID_WICPixelFormat32bppBGRA)) hr = E_FAIL;
    for (UINT row = 0; SUCCEEDED(hr) && row < (UINT)image->height; row++) {
        hr = IWICBitmapFrameEncode_WritePixels(frame, 1, stride, stride, (BYTE *)image->bgra + (size_t)row * stride);
    }
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(frame);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(encoder);
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(hr)) *encoded = stream;
    else if (stream) IStream_Release(stream);
    return hr;
}

static HRESULT png_bytes(IStream *stream, HGLOBAL *buffer, SIZE_T *length) {
    STATSTG stat;
    HRESULT hr = IStream_Stat(stream, &stat, STATFLAG_NONAME);
    if (FAILED(hr)) return hr;
    if (!stat.cbSize.QuadPart || stat.cbSize.QuadPart > SIZE_MAX) return E_FAIL;
    *length = (SIZE_T)stat.cbSize.QuadPart;
    return GetHGlobalFromStream(stream, buffer);
}

// Called only after a completed copy/save. Never read the system image clipboard.
void share_final_png(const Image *image) {
    if (!SGActive()) return;
    IStream *png = NULL;
    if (FAILED(encode_png(image, &png))) return;
    HGLOBAL buffer;
    SIZE_T length;
    if (SUCCEEDED(png_bytes(png, &buffer, &length))) {
        const void *p = GlobalLock(buffer);
        if (p) { SGPNG(p, length); GlobalUnlock(buffer); }
    }
    IStream_Release(png);
}

static HGLOBAL clipboard_png(const Image *image) {
    IStream *stream = NULL;
    if (FAILED(encode_png(image, &stream))) return NULL;

    HGLOBAL src, copy = NULL;
    SIZE_T length;
    if (SUCCEEDED(png_bytes(stream, &src, &length))) {
        copy = GlobalAlloc(GMEM_MOVEABLE, length);
        const void *from = GlobalLock(src);
        void *to = copy ? GlobalLock(copy) : NULL;
        if (from && to) memcpy(to, from, length);
        if (from) GlobalUnlock(src);
        if (to) GlobalUnlock(copy);
        if (!(from && to) && copy) {
            GlobalFree(copy);
            copy = NULL;
        }
    }
    IStream_Release(stream);
    return copy;
}

static HGLOBAL clipboard_dib(const Image *image) {
    size_t stride = (size_t)image->width * 4;
    size_t bytes = stride * (size_t)image->height;
    HGLOBAL buffer = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPV5HEADER) + bytes);
    if (!buffer) return NULL;
    BITMAPV5HEADER *header = GlobalLock(buffer);
    if (!header) {
        GlobalFree(buffer);
        return NULL;
    }
    *header = (BITMAPV5HEADER){
        .bV5Size = sizeof *header, .bV5Width = image->width, .bV5Height = image->height,
        .bV5Planes = 1, .bV5BitCount = 32, .bV5Compression = BI_BITFIELDS,
        .bV5SizeImage = (DWORD)bytes, .bV5RedMask = 0x00ff0000, .bV5GreenMask = 0x0000ff00,
        .bV5BlueMask = 0x000000ff, .bV5AlphaMask = 0xff000000,
        .bV5CSType = LCS_sRGB, .bV5Intent = LCS_GM_IMAGES
    };
    unsigned char *dst = (unsigned char *)(header + 1);
    for (int y = 0; y < image->height; ++y)
        memcpy(dst + (size_t)(image->height - 1 - y) * stride, image->bgra + (size_t)y * stride, stride);
    GlobalUnlock(buffer);
    return buffer;
}

BOOL publish_image(HWND owner, const Image *image) {
    HGLOBAL dib = clipboard_dib(image);
    if (!dib) return FALSE;
    UINT png_format = RegisterClipboardFormatW(L"PNG");
    HGLOBAL png = png_format ? clipboard_png(image) : NULL;
    BOOL published = FALSE;
    if (OpenClipboard(owner)) {
        if (EmptyClipboard()) {
            // Eager GMEM_MOVEABLE transfers ownership to the OS, with no delayed renderer.
            if (SetClipboardData(CF_DIBV5, dib)) {
                dib = NULL;
                published = TRUE;
            }
            if (png && SetClipboardData(png_format, png)) {
                png = NULL;
                published = TRUE;
            }
        }
        CloseClipboard();
    }
    if (dib) GlobalFree(dib);
    if (png) GlobalFree(png);
    return published;
}

static HRESULT write_png(const wchar_t *path, IStream *stream, SaveAllowed allowed) {
    HGLOBAL buffer;
    SIZE_T length;
    HRESULT hr = png_bytes(stream, &buffer, &length);
    if (FAILED(hr)) return hr;
    void *bytes = GlobalLock(buffer);
    if (!bytes) return E_FAIL;
    GUID id;
    wchar_t suffix[40];
    hr = CoCreateGuid(&id);
    if (FAILED(hr) || !StringFromGUID2(&id, suffix, ARRAYSIZE(suffix))) {
        GlobalUnlock(buffer);
        return E_FAIL;
    }

    // Stage beside the destination so a failed encode/write never truncates an existing PNG.
    const wchar_t *name = wcsrchr(path, L'\\');
    size_t folder = name ? (size_t)(name + 1 - path) : 0;
    wchar_t *tmp = malloc((folder + ARRAYSIZE(suffix) + 4) * sizeof *tmp);
    if (!tmp) {
        GlobalUnlock(buffer);
        return E_OUTOFMEMORY;
    }
    wmemcpy(tmp, path, folder);
    wcscpy(tmp + folder, suffix);
    wcscat(tmp, L".tmp");
    HANDLE file = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        hr = HRESULT_FROM_WIN32(GetLastError());
    } else {
        hr = S_OK;
        for (SIZE_T off = 0; off < length;) {
            DWORD written, chunk = (DWORD)((length - off) > (1u << 20) ? (1u << 20) : length - off);
            if (!WriteFile(file, (const BYTE *)bytes + off, chunk, &written, NULL)) { hr = HRESULT_FROM_WIN32(GetLastError()); break; }
            if (written != chunk) { hr = E_FAIL; break; }
            off += written;
        }
        if (SUCCEEDED(hr) && !FlushFileBuffers(file)) hr = HRESULT_FROM_WIN32(GetLastError());
        if (!CloseHandle(file) && hr == S_OK) hr = HRESULT_FROM_WIN32(GetLastError());
        // The session may have been invalidated after the picker or while staging.
        if (hr == S_OK && allowed && !allowed()) hr = S_FALSE;
        // Atomically publish only a new name. Cancellation must not reach the move.
        if (hr == S_OK && !MoveFileExW(tmp, path, MOVEFILE_WRITE_THROUGH))
            hr = HRESULT_FROM_WIN32(GetLastError());
        if (hr != S_OK) DeleteFileW(tmp);
    }
    free(tmp);
    GlobalUnlock(buffer);
    return hr;
}

static HRESULT pick_png_path(HWND owner, wchar_t **path) {
    IFileSaveDialog *dialog = NULL;
    IShellItem *item = NULL;
    const COMDLG_FILTERSPEC types[] = {{L"PNG 图片", L"*.png"}};
    HRESULT hr = CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileSaveDialog, (void **)&dialog);
    // On redirected drives the shell's write probe can leave an empty target.
    // Only write_png may create the target, via its no-replace publish.
    if (hr == S_OK) hr = IFileSaveDialog_SetOptions(dialog,
        FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOTESTFILECREATE);
    if (hr == S_OK) hr = IFileSaveDialog_SetTitle(dialog, L"另存 PNG（请选择未使用的文件名）");
    if (hr == S_OK) hr = IFileSaveDialog_SetFileTypes(dialog, ARRAYSIZE(types), types);
    if (hr == S_OK) hr = IFileSaveDialog_SetDefaultExtension(dialog, L"png");
    if (hr == S_OK) hr = IFileSaveDialog_SetFileName(dialog, L"拾光截图.png");
    if (hr == S_OK) hr = IFileSaveDialog_Show(dialog, owner);
    if (hr == S_OK) hr = IFileSaveDialog_GetResult(dialog, &item);
    if (hr == S_OK) hr = IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, path);
    if (item) IShellItem_Release(item);
    if (dialog) IFileSaveDialog_Release(dialog);
    return hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? S_FALSE : hr;
}

static HRESULT finish_png_save(HRESULT picked, const wchar_t *path, const Image *image,
                               SaveAllowed allowed) {
    if (picked != S_OK) return picked;
    if (allowed && !allowed()) return S_FALSE;
    IStream *png = NULL;
    HRESULT hr = encode_png(image, &png);
    if (hr == S_OK) hr = write_png(path, png, allowed);
    if (png) IStream_Release(png);
    // Only the editor supplies a guard; saving tray history is deliberately local.
    if (hr == S_OK && allowed && SGActive()) {
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, NULL, 0, NULL, NULL);
        char *utf = n > 0 ? malloc((size_t)n) : NULL;
        if (utf && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf, n, NULL, NULL)) SGFile(utf);
        else SGClipboardWarning();
        free(utf);
    }
    return hr;
}

HRESULT save_png_dialog(HWND owner, const Image *image, SaveAllowed allowed) {
    wchar_t *path = NULL;
    HRESULT picked = pick_png_path(owner, &path);
    HRESULT result = finish_png_save(picked, path, image, allowed);
    CoTaskMemFree(path);
    return result;
}

static HRESULT copy_file_no_replace(const wchar_t *src_path, const wchar_t *dest_path) {
    HANDLE src = CreateFileW(src_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (src == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());

    GUID id;
    wchar_t suffix[40];
    HRESULT hr = CoCreateGuid(&id);
    if (FAILED(hr) || !StringFromGUID2(&id, suffix, ARRAYSIZE(suffix))) {
        CloseHandle(src);
        return E_FAIL;
    }
    const wchar_t *name = wcsrchr(dest_path, L'\\');
    size_t folder = name ? (size_t)(name + 1 - dest_path) : 0;
    wchar_t *tmp = malloc((folder + ARRAYSIZE(suffix) + 4) * sizeof *tmp);
    BYTE *buf = malloc(1u << 20);
    if (!tmp || !buf) {
        free(tmp);
        free(buf);
        CloseHandle(src);
        return E_OUTOFMEMORY;
    }
    wmemcpy(tmp, dest_path, folder);
    wcscpy(tmp + folder, suffix);
    wcscat(tmp, L".tmp");
    HANDLE dst = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (dst == INVALID_HANDLE_VALUE) {
        hr = HRESULT_FROM_WIN32(GetLastError());
    } else {
        hr = S_OK;
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(src, buf, 1u << 20, &got, NULL)) {
                hr = HRESULT_FROM_WIN32(GetLastError());
                break;
            }
            if (got == 0) break;
            DWORD off = 0;
            while (off < got) {
                DWORD put = 0;
                if (!WriteFile(dst, buf + off, got - off, &put, NULL)) {
                    hr = HRESULT_FROM_WIN32(GetLastError());
                    break;
                }
                if (put == 0) { hr = E_FAIL; break; }
                off += put;
            }
            if (FAILED(hr)) break;
        }
        if (SUCCEEDED(hr) && !FlushFileBuffers(dst)) hr = HRESULT_FROM_WIN32(GetLastError());
        if (!CloseHandle(dst) && hr == S_OK) hr = HRESULT_FROM_WIN32(GetLastError());
        if (hr == S_OK && !MoveFileExW(tmp, dest_path, MOVEFILE_WRITE_THROUGH))
            hr = HRESULT_FROM_WIN32(GetLastError());
        if (hr != S_OK) DeleteFileW(tmp);
    }
    free(buf);
    free(tmp);
    CloseHandle(src);
    return hr;
}

// Decode only an indexed receipt. The path queue is never a thumbnail source.
HBITMAP inbox_thumbnail(const char *id) {
    size_t size = 0;
    BYTE *data = SGInboxPreview(id, &size);
    if (!data) return NULL;
    const CLSID *codec = NULL;
    if (size >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) codec = &CLSID_WICPngDecoder;
    else if (size >= 3 && !memcmp(data, "\xff\xd8\xff", 3)) codec = &CLSID_WICJpegDecoder;
    else if (size >= 6 && (!memcmp(data, "GIF87a", 6) || !memcmp(data, "GIF89a", 6)))
        codec = &CLSID_WICGifDecoder;
    else if (size >= 2 && !memcmp(data, "BM", 2)) codec = &CLSID_WICBmpDecoder;
    IWICImagingFactory *factory = NULL;
    IWICStream *source = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scale = NULL;
    IWICFormatConverter *conv = NULL;
    HBITMAP bitmap = NULL;
    UINT w, h;
    if (!codec || size > 8u*1024*1024 ||
        FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory)) ||
        FAILED(IWICImagingFactory_CreateStream(factory, &source)) ||
        FAILED(IWICStream_InitializeFromMemory(source, data, (DWORD)size)) ||
        FAILED(CoCreateInstance(codec, NULL, CLSCTX_INPROC_SERVER, &IID_IWICBitmapDecoder, (void **)&decoder)) ||
        FAILED(IWICBitmapDecoder_Initialize(decoder, (IStream *)source, WICDecodeMetadataCacheOnDemand)) ||
        FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) ||
        FAILED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) ||
        !w || !h || w > 8192 || h > 8192 || (uint64_t)w*h > 16000000) goto done;
    UINT longest = w > h ? w : h;
    if (longest > 96) {
        w = (w*96 + longest-1)/longest;
        h = (h*96 + longest-1)/longest;
    }
    if (FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scale)) ||
        FAILED(IWICBitmapScaler_Initialize(scale, (IWICBitmapSource *)frame, w, h,
                                           WICBitmapInterpolationModeLinear)) ||
        FAILED(IWICImagingFactory_CreateFormatConverter(factory, &conv)) ||
        FAILED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)scale,
               &GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) goto done;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -(LONG)h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *pixels = NULL;
    bitmap = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (bitmap && FAILED(IWICFormatConverter_CopyPixels(conv, NULL, 4*w, 4*w*h, pixels))) {
        DeleteObject(bitmap);
        bitmap = NULL;
    }
done:
    if (conv) IWICFormatConverter_Release(conv);
    if (scale) IWICBitmapScaler_Release(scale);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    if (source) IWICStream_Release(source);
    SGFree(data);
    return bitmap;
}

HRESULT export_inbox_dialog(HWND owner, const char *item_id) {
    if (!item_id || !*item_id) return E_INVALIDARG;
    char *utf_src = SGExport(item_id);
    if (!utf_src) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf_src, -1, NULL, 0);
    wchar_t *wsrc = wlen > 0 ? malloc((size_t)wlen * sizeof(wchar_t)) : NULL;
    if (!wsrc || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf_src, -1, wsrc, wlen)) {
        free(wsrc);
        SGFree(utf_src);
        return E_FAIL;
    }
    SGFree(utf_src);

    const wchar_t *base = wcsrchr(wsrc, L'\\');
    if (!base) base = wcsrchr(wsrc, L'/');
    const wchar_t *suggested = base ? base + 1 : wsrc;

    IFileSaveDialog *dialog = NULL;
    IShellItem *item = NULL;
    wchar_t *dest = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileSaveDialog, (void **)&dialog);
    if (hr == S_OK) hr = IFileSaveDialog_SetOptions(dialog,
        FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOTESTFILECREATE);
    if (hr == S_OK) hr = IFileSaveDialog_SetTitle(dialog, L"保存收到的文件（请选择未使用的文件名）");
    if (hr == S_OK) hr = IFileSaveDialog_SetFileName(dialog, suggested);
    if (hr == S_OK) hr = IFileSaveDialog_Show(dialog, owner);
    if (hr == S_OK) hr = IFileSaveDialog_GetResult(dialog, &item);
    if (hr == S_OK) hr = IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &dest);
    if (item) IShellItem_Release(item);
    if (dialog) IFileSaveDialog_Release(dialog);

    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) hr = S_FALSE;
    else if (hr == S_OK && dest) hr = copy_file_no_replace(wsrc, dest);
    CoTaskMemFree(dest);
    free(wsrc);
    return hr;
}
