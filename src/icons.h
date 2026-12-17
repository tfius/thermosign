/**
 * @file icons.h
 * @brief Small vector-style icons (weather, person, comfort face) drawn on an LVGL canvas.
 */
#ifndef __ICONS_H__
#define __ICONS_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ICON_SIZE 56

typedef enum {
    ICON_NONE = 0,
    ICON_SUN,
    ICON_MOON,
    ICON_PARTLY,        // sun + cloud
    ICON_PARTLY_NIGHT,  // moon + cloud
    ICON_CLOUD,
    ICON_FOG,
    ICON_RAIN,
    ICON_SNOW,
    ICON_THUNDER,
    ICON_PERSON,
    ICON_FACE_GOOD,
    ICON_FACE_OK,
    ICON_FACE_BAD,
} ICON_E;

/** Draw @icon onto @canvas (ICON_SIZE x ICON_SIZE, ARGB8888); @tint colours the person/face. */
void icon_draw(lv_obj_t *canvas, ICON_E icon, lv_color_t tint);

/** WMO weather code -> icon (night variants when !@is_day). */
ICON_E icon_for_wmo(int code, bool is_day);

#ifdef __cplusplus
}
#endif

#endif /* __ICONS_H__ */
