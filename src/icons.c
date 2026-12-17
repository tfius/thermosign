/**
 * @file icons.c
 * @brief Small vector-style icons drawn with LVGL primitives (circles, arcs, round lines) on
 *        a transparent canvas: no image files. Coordinates are for a 56 x 56 canvas.
 */
#include "icons.h"

#define C_SUN    0xFFC24A
#define C_RAY    0xFFA040
#define C_MOON   0xEDE6CF
#define C_CLOUD  0xC9D1DB
#define C_DARK   0x8C96A3
#define C_RAIN   0x7FB8FF
#define C_SNOW   0xFFFFFF
#define C_BOLT   0xFFD25A
#define C_BG     0x000000  // screen background, used to "cut" shapes (moon crescent)

static void __circle(lv_layer_t *l, int32_t cx, int32_t cy, int32_t r, uint32_t color)
{
    lv_draw_rect_dsc_t d;
    lv_area_t a = {cx - r, cy - r, cx + r, cy + r};

    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    lv_draw_rect(l, &d, &a);
}

static void __rrect(lv_layer_t *l, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t r, uint32_t color)
{
    lv_draw_rect_dsc_t d;
    lv_area_t a = {x1, y1, x2, y2};

    lv_draw_rect_dsc_init(&d);
    d.radius = r;
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    lv_draw_rect(l, &d, &a);
}

static void __line(lv_layer_t *l, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t w, uint32_t color)
{
    lv_draw_line_dsc_t d;

    lv_draw_line_dsc_init(&d);
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    d.width = w;
    d.color = lv_color_hex(color);
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(l, &d);
}

static void __arc(lv_layer_t *l, int32_t cx, int32_t cy, int32_t r, int32_t start, int32_t end, int32_t w,
                  lv_color_t color)
{
    lv_draw_arc_dsc_t d;

    lv_draw_arc_dsc_init(&d);
    d.center.x = cx;
    d.center.y = cy;
    d.radius = (uint16_t)r;
    d.start_angle = start;  // 0 = 3 o'clock, clockwise
    d.end_angle = end;
    d.width = w;
    d.color = color;
    d.rounded = 1;
    lv_draw_arc(l, &d);
}

static void __sun(lv_layer_t *l, int32_t cx, int32_t cy, int32_t r)
{
    for (int i = 0; i < 8; i++) {
        int16_t a = (int16_t)(i * 45);
        int32_t c = lv_trigo_cos(a), s = lv_trigo_sin(a);
        __line(l, cx + (r + 5) * c / LV_TRIGO_SIN_MAX, cy + (r + 5) * s / LV_TRIGO_SIN_MAX,
               cx + (r * 2 - 1) * c / LV_TRIGO_SIN_MAX, cy + (r * 2 - 1) * s / LV_TRIGO_SIN_MAX, 3, C_RAY);
    }
    __circle(l, cx, cy, r, C_SUN);
}

static void __moon(lv_layer_t *l, int32_t cx, int32_t cy, int32_t r)
{
    __circle(l, cx, cy, r, C_MOON);
    __circle(l, cx + r * 6 / 10, cy - r * 4 / 10, r * 9 / 10, C_BG);  // crescent
}

/* cloud with its top-left at (x, y), about 48 x 30 */
static void __cloud(lv_layer_t *l, int32_t x, int32_t y, uint32_t color)
{
    __circle(l, x + 14, y + 18, 10, color);
    __circle(l, x + 26, y + 12, 13, color);
    __circle(l, x + 38, y + 18, 10, color);
    __rrect(l, x + 4, y + 17, x + 48, y + 28, 10, color);
}

void icon_draw(lv_obj_t *canvas, ICON_E icon, lv_color_t tint)
{
    lv_layer_t l;
    int i;

    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_TRANSP);
    if (ICON_NONE == icon) {
        return;
    }
    lv_canvas_init_layer(canvas, &l);
    switch (icon) {
    case ICON_SUN:
        __sun(&l, 28, 28, 12);
        break;
    case ICON_MOON:
        __moon(&l, 26, 30, 18);
        break;
    case ICON_PARTLY:
        __sun(&l, 20, 20, 9);
        __cloud(&l, 6, 20, C_CLOUD);
        break;
    case ICON_PARTLY_NIGHT:
        __moon(&l, 20, 20, 12);
        __cloud(&l, 6, 20, C_CLOUD);
        break;
    case ICON_CLOUD:
        __cloud(&l, 2, 10, C_DARK);
        __cloud(&l, 6, 18, C_CLOUD);
        break;
    case ICON_FOG:
        for (i = 0; i < 4; i++) {
            __line(&l, 8 + (i % 2) * 6, 14 + i * 10, 44 + (i % 2) * 4, 14 + i * 10, 4, C_DARK);
        }
        break;
    case ICON_RAIN:
        __cloud(&l, 4, 4, C_CLOUD);
        for (i = 0; i < 3; i++) {
            __line(&l, 18 + i * 11, 40, 14 + i * 11, 50, 3, C_RAIN);
        }
        break;
    case ICON_SNOW:
        __cloud(&l, 4, 4, C_CLOUD);
        __circle(&l, 16, 44, 3, C_SNOW);
        __circle(&l, 28, 50, 3, C_SNOW);
        __circle(&l, 40, 44, 3, C_SNOW);
        break;
    case ICON_THUNDER:
        __cloud(&l, 4, 4, C_DARK);
        __line(&l, 30, 34, 24, 44, 3, C_BOLT);
        __line(&l, 24, 44, 32, 44, 3, C_BOLT);
        __line(&l, 32, 44, 26, 54, 3, C_BOLT);
        break;
    case ICON_PERSON:
        __circle(&l, 28, 17, 10, lv_color_to_u32(tint) & 0xFFFFFF);
        __rrect(&l, 11, 31, 45, 62, 16, lv_color_to_u32(tint) & 0xFFFFFF);  // shoulders (cut at the bottom)
        break;
    case ICON_FACE_GOOD:
    case ICON_FACE_OK:
    case ICON_FACE_BAD:
        __arc(&l, 28, 28, 24, 0, 360, 3, tint);
        __circle(&l, 20, 23, 3, lv_color_to_u32(tint) & 0xFFFFFF);
        __circle(&l, 36, 23, 3, lv_color_to_u32(tint) & 0xFFFFFF);
        if (ICON_FACE_GOOD == icon) {
            __arc(&l, 28, 28, 13, 30, 150, 3, tint);  // smile
        } else if (ICON_FACE_OK == icon) {
            __line(&l, 20, 38, 36, 38, 3, lv_color_to_u32(tint) & 0xFFFFFF);
        } else {
            __arc(&l, 28, 46, 11, 215, 325, 3, tint);  // frown
        }
        break;
    default:
        break;
    }
    lv_canvas_finish_layer(canvas, &l);
}

ICON_E icon_for_wmo(int code, bool is_day)
{
    if (code <= 1) {
        return is_day ? ICON_SUN : ICON_MOON;
    }
    if (2 == code) {
        return is_day ? ICON_PARTLY : ICON_PARTLY_NIGHT;
    }
    if (3 == code) {
        return ICON_CLOUD;
    }
    if (45 == code || 48 == code) {
        return ICON_FOG;
    }
    if ((code >= 71 && code <= 77) || 85 == code || 86 == code) {
        return ICON_SNOW;
    }
    if (code >= 95) {
        return ICON_THUNDER;
    }
    if (code >= 51) {
        return ICON_RAIN;
    }
    return ICON_CLOUD;
}
