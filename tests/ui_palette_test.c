#include "../src/ui_palette.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static double linear(unsigned byte) {
    double s = byte / 255.0;
    return s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

static double luminance(uint32_t color) {
    return 0.2126 * linear(color & 255u) + 0.7152 * linear((color >> 8) & 255u) +
        0.0722 * linear((color >> 16) & 255u);
}

static double contrast(UiFace face) {
    double a = luminance(face.fill), b = luminance(face.ink);
    return (fmax(a, b) + 0.05) / (fmin(a, b) + 0.05);
}

// UiPalette stores COLORREF byte order: red in the low byte, blue in the high byte.
static unsigned channel_red(uint32_t color) { return color & 255u; }
static unsigned channel_green(uint32_t color) { return (color >> 8) & 255u; }
static unsigned channel_blue(uint32_t color) { return (color >> 16) & 255u; }

static uint32_t token_colorref(uint32_t rgb) {
    return ((rgb & 0xffu) << 16) | (rgb & 0xff00u) | (rgb >> 16);
}

static void test_official_theme_source(void) {
    // Leaf's official Pine Paper preset is the only theme source: warm paper window
    // surfaces, popover panels, and a pine accent. A private blue-gray palette, or a
    // second brand color in the settings chrome, fails these relations.
    UiPalette light = ui_normal_palette(false);
    UiPalette dark = ui_normal_palette(true);
    SettingsPalette settings_light = ui_settings_palette(false);
    SettingsPalette settings_dark = ui_settings_palette(true);
    assert(settings_light.surface == token_colorref(SG_THEME_LIGHT_BACKGROUND));
    assert(settings_dark.surface == token_colorref(SG_THEME_DARK_BACKGROUND));
    // The light window uses warm paper.
    assert(channel_red(settings_light.surface) >= channel_green(settings_light.surface));
    assert(channel_green(settings_light.surface) >= channel_blue(settings_light.surface));
    assert(channel_blue(settings_light.surface) < channel_red(settings_light.surface));
    // The floating toolbar sits on the official popover layer above that background.
    assert(light.surface != settings_light.surface);
    assert(dark.surface == token_colorref(SG_THEME_DARK_POPOVER));
    assert(luminance(dark.surface) > luminance(settings_dark.surface));
    // Pine accent in both modes, not the former steel blue.
    assert(channel_green(light.accent) > channel_red(light.accent));
    assert(channel_green(light.accent) > channel_blue(light.accent));
    assert(channel_green(dark.accent) > channel_red(dark.accent));
    assert(channel_green(dark.accent) > channel_blue(dark.accent));
    assert(light.surface != dark.surface && light.ink != dark.ink);
    assert(light.sidebar != light.surface && dark.sidebar != dark.surface);
    assert(light.card_edge != light.edge);
    // The size HUD is a dark plate with light text in both modes; dark adds a hairline.
    assert(light.hint_ink != light.hint);
    assert(dark.hint_ink == dark.ink && dark.hint != dark.hint_ink);
    assert(channel_red(dark.hint) < 128u && channel_red(dark.hint_ink) > 128u);
    // The toolbar overlay and the settings chrome read one theme source.
    assert(settings_light.accent == light.accent && settings_dark.accent == dark.accent);
    assert(settings_light.ink == light.ink && settings_dark.ink == dark.ink);
    assert(settings_light.surface != settings_dark.surface);
    assert(settings_light.sidebar != settings_light.surface);
    assert(settings_dark.sidebar != settings_dark.surface);
}

static double ink_contrast(uint32_t fill, uint32_t ink) {
    return contrast((UiFace){fill, ink});
}

static void test_toolbar_finish_icons(bool dark) {
    // The red cancel cross and green confirm check are plain icons on the toolbar surface.
    UiPalette p = ui_normal_palette(dark);
    printf("%s toolbar cancel %.2f:1, confirm %.2f:1\n", dark ? "dark" : "light",
           ink_contrast(p.surface, p.danger), ink_contrast(p.surface, p.confirm));
    fflush(stdout);
    assert(ink_contrast(p.surface, p.danger) >= 4.5 && ink_contrast(p.surface, p.confirm) >= 4.5);
    // Hover and pressed faces keep at least the 3:1 non-text contrast.
    assert(ink_contrast(p.hover, p.danger) >= 3.0 && ink_contrast(p.pressed, p.danger) >= 3.0);
    assert(ink_contrast(p.hover, p.confirm) >= 3.0 && ink_contrast(p.pressed, p.confirm) >= 3.0);
    // Red and green must remain distinct hues: the cross is red-dominant, the check green-dominant.
    assert(channel_red(p.danger) > channel_green(p.danger) && channel_red(p.danger) > channel_blue(p.danger));
    assert(channel_green(p.confirm) > channel_red(p.confirm) && channel_green(p.confirm) > channel_blue(p.confirm));
}

static void test_primary_face(bool dark) {
    UiPalette palette = ui_normal_palette(dark);
    UiFace normal = ui_primary_face(&palette, false);
    UiFace pressed = ui_primary_face(&palette, true);
    UiFace accent = ui_accent_face(&palette, false);
    UiFace accent_pressed = ui_accent_face(&palette, true);
    printf("%s toolbar primary %.2f:1 / %.2f:1, accent %.2f:1 / %.2f:1\n",
           dark ? "dark" : "light", contrast(normal), contrast(pressed),
           contrast(accent), contrast(accent_pressed));
    fflush(stdout);
    assert(contrast(normal) >= 4.5 && contrast(pressed) >= 4.5);
    assert(contrast(accent) >= 4.5 && contrast(accent_pressed) >= 4.5);
    assert(normal.fill != pressed.fill && accent.fill != accent_pressed.fill);
}

static void test_settings_palette(bool dark) {
    SettingsPalette palette = ui_settings_palette(dark);
    UiFace normal = ui_settings_primary_face(&palette, false);
    UiFace pressed = ui_settings_primary_face(&palette, true);
    UiFace accent = ui_settings_accent_face(&palette, false);
    UiFace accent_pressed = ui_settings_accent_face(&palette, true);
    UiFace body = {palette.surface, palette.ink};
    UiFace card = {palette.card, palette.ink};
    UiFace banner = {palette.banner, palette.ink};
    UiFace keycap = {palette.keycap, palette.ink};
    printf("%s settings primary %.2f:1 / %.2f:1, accent %.2f:1 / %.2f:1, ink %.2f:1\n",
           dark ? "dark" : "light", contrast(normal), contrast(pressed),
           contrast(accent), contrast(accent_pressed), contrast(body));
    fflush(stdout);
    assert(contrast(normal) >= 4.5 && contrast(pressed) >= 4.5);
    assert(contrast(accent) >= 4.5 && contrast(accent_pressed) >= 4.5);
    assert(contrast(body) >= 4.5 && contrast(card) >= 4.5);
    assert(contrast(banner) >= 4.5 && contrast(keycap) >= 4.5);
    assert(normal.fill != pressed.fill && accent.fill != accent_pressed.fill);
}

static void test_invalidation(void) {
    UiPalette palette = ui_normal_palette(false), next = palette;
    assert(ui_palette_equal(&palette, &next));
#define CHANGE(field) do { next = palette; next.field ^= 1; assert(!ui_palette_equal(&palette, &next)); } while (0)
    CHANGE(surface); CHANGE(sidebar); CHANGE(card); CHANGE(card_edge);
    CHANGE(banner); CHANGE(banner_edge);
    CHANGE(ink); CHANGE(muted); CHANGE(edge); CHANGE(hover);
    CHANGE(active); CHANGE(active_ink); CHANGE(pressed);
    CHANGE(accent); CHANGE(accent_pressed); CHANGE(accent_ink); CHANGE(focus);
    CHANGE(hint); CHANGE(hint_ink); CHANGE(warning); CHANGE(success);
    CHANGE(danger); CHANGE(confirm); CHANGE(high_contrast);
#undef CHANGE

    SettingsPalette sp = ui_settings_palette(false), snext = sp;
    assert(ui_settings_palette_equal(&sp, &snext));
#define SCHANGE(field) do { snext = sp; snext.field ^= 1; assert(!ui_settings_palette_equal(&sp, &snext)); } while (0)
    SCHANGE(surface); SCHANGE(sidebar); SCHANGE(card); SCHANGE(card_edge);
    SCHANGE(divider); SCHANGE(keycap); SCHANGE(banner); SCHANGE(banner_edge);
    SCHANGE(ink); SCHANGE(muted); SCHANGE(edge); SCHANGE(hover);
    SCHANGE(active); SCHANGE(active_ink); SCHANGE(pressed);
    SCHANGE(accent); SCHANGE(accent_pressed); SCHANGE(accent_ink); SCHANGE(focus);
    SCHANGE(warning); SCHANGE(success); SCHANGE(high_contrast);
#undef SCHANGE
}

int main(void) {
    test_official_theme_source();
    test_primary_face(false);
    test_primary_face(true);
    test_settings_palette(false);
    test_settings_palette(true);
    test_toolbar_finish_icons(false);
    test_toolbar_finish_icons(true);
    test_invalidation();
    puts("8 UI palette tests passed");
}
