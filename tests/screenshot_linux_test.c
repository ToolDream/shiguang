#include "screenshot_linux.h"
#include <assert.h>
#include <stdio.h>
#include <glib.h>
#include <unistd.h>
#include <wayland-client.h>

static void test_pixels(void) {
    uint8_t padded[] = {1,2,3,0, 4,5,6,0, 99,99,99,99,
                        7,8,9,0, 10,11,12,0, 99,99,99,99};
    Image im = {0};
    assert(!sg_pixels(&im, padded, 2, 2, 7, WL_SHM_FORMAT_XRGB8888, 0));
    assert(!sg_pixels(&im, padded, 2, 2, 12, WL_SHM_FORMAT_RGB565, 0));
    assert(!sg_pixels(&im, padded, UINT32_MAX, 2, 12, WL_SHM_FORMAT_ARGB8888, 0));
    assert(sg_pixels(&im, padded, 2, 2, 12, WL_SHM_FORMAT_XBGR8888, 1));
    assert(!memcmp(im.bgra,(uint8_t[]){9,8,7,255,12,11,10,255,3,2,1,255,6,5,4,255},16));
    free(im.bgra);
    assert(sg_pixels(&im, padded, 2, 2, 12, WL_SHM_FORMAT_ARGB8888, 0));
    assert(!memcmp(im.bgra,(uint8_t[]){1,2,3,255,4,5,6,255,7,8,9,255,10,11,12,255},16));
    free(im.bgra);
    uint32_t rgb10 = (1023u << 20) | (512u << 10) | 4;
    assert(sg_pixels(&im, &rgb10, 1, 1, 4, WL_SHM_FORMAT_XRGB2101010, 0));
    assert(!memcmp(im.bgra,(uint8_t[]){1,128,255,255},4));
    free(im.bgra);
}

static void test_canvas(void) {
    SgCanvas s = {.image = {300, 180, calloc(300*180,4)}, .color = 0xee2244};
    EditPoint p = sg_point(&s, 200, 120, 100, 48);
    assert(p.x == 150 && p.y == 72);
    p = sg_point(&s, 200, 120, -5, 190);
    assert(p.x == 0 && p.y == 180);
    assert(!sg_png(&s));
    sg_begin(&s, (EditPoint){280,160}, false);
    sg_end(&s, (EditPoint){20,20});
    assert(s.area.left == 20 && s.area.right == 280 && s.area.bottom == 160);
    sg_begin(&s, (EditPoint){20,20}, false);
    sg_end(&s, (EditPoint){10,10});
    assert(s.area.left == 10 && s.area.top == 10);
    sg_begin(&s, (EditPoint){100,100}, true);
    sg_end(&s, (EditPoint){190,170});
    assert(s.area.right == 300 && s.area.bottom == 180);
    for (int tool = RECTANGLE; tool <= TEXT; ++tool) {
        s.tool = tool;
        sg_begin(&s, (EditPoint){70,70}, false);
        if (tool == TEXT) assert(sg_text(&s, "拾光 A"));
        else {
            sg_drag(&s, (EditPoint){95,105});
            sg_end(&s, (EditPoint){160,130});
        }
        assert(s.history.used == (size_t)tool+1);
        assert(s.history.marks[tool].color == 0xee2244);
    }
    GBytes *marked = sg_png(&s);
    assert(marked);
    for (int i=0; i<=TEXT; ++i) assert(history_undo(&s.history));
    GBytes *bare = sg_png(&s);
    assert(bare && !g_bytes_equal(marked, bare));
    for (int i=0; i<=TEXT; ++i) assert(history_redo(&s.history));
    GBytes *redo = sg_png(&s);
    assert(g_bytes_equal(marked, redo));
    assert(!memcmp(s.image.bgra,(uint8_t[4]){0},4));
    char *dir = g_dir_make_tmp("shiguang-XXXXXX",NULL);
    char *path = g_build_filename(dir, "路径 $().png", NULL);
    assert(!sg_save("relative.png",marked));
    assert(sg_save(path,marked));
    assert(!sg_save(path,bare));
    cairo_surface_t *loaded = cairo_image_surface_create_from_png(path);
    assert(cairo_image_surface_get_width(loaded)==270 && cairo_image_surface_get_height(loaded)==150);
    uint8_t *px = cairo_image_surface_get_data(loaded);
    assert(px[2]==0 && px[(40*270+100)*4+2]>180);
    cairo_surface_destroy(loaded);
    unlink(path);
    assert(!symlink("missing",path) && !sg_save(path,marked));
    unlink(path); rmdir(dir); g_free(dir); g_free(path);
    g_bytes_unref(bare); g_bytes_unref(redo); g_bytes_unref(marked);
    sg_clear(&s);
}

void test_wayland(void);

int main(void) {
    test_wayland();
    test_pixels();
    test_canvas();
    puts("native capture conversion, selection, history, PNG and no-clobber: OK");
}
