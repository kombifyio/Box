/* Kubi on colour panels, a small ink outline above the words on the RLCD.
 * Both are static flash assets with no animation task or decoded buffer. */
#pragma once
#include "display_profile.h"
#if !defined(ESP_PLATFORM) || CONFIG_KBX_DISPLAY_MONO
#include "assets/kubi_mono.h"
#endif
#if !defined(ESP_PLATFORM) || !CONFIG_KBX_DISPLAY_MONO
#include "assets/kubi.h"
#endif

typedef struct {
    lv_obj_t *image;
    bool visible;
    bool caption;
} kbx_kubi_view_t;

static inline void kbx_kubi_create(kbx_kubi_view_t *view, lv_obj_t *screen)
{
    view->image = lv_image_create(screen);
#if !defined(ESP_PLATFORM) || CONFIG_KBX_DISPLAY_MONO
    if (kbx_display_profile()->mono) {
        lv_image_set_src(view->image, &kubi_mono);
        lv_obj_set_style_image_recolor(view->image, lv_color_white(), 0);
        lv_obj_set_style_image_recolor_opa(view->image, LV_OPA_COVER, 0);
    }
#endif
#if !defined(ESP_PLATFORM) || !CONFIG_KBX_DISPLAY_MONO
    if (!kbx_display_profile()->mono) {
        lv_image_set_src(view->image, &kubi_head);
        lv_image_set_antialias(view->image, true);
    }
#endif
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(view->image, LV_OBJ_FLAG_HIDDEN);
}

/* Keep Kubi in the centre of the face even when a transcript arrives.
 * On round panels the two lines below the ears use the status pill's space.
 * Rectangular panels have room for a sentence and the status bar. */
typedef struct {
    int width, cy;
    int text_w, text_h, text_cy;
} kbx_kubi_layout_t;

static inline kbx_kubi_layout_t kbx_kubi_layout(const kbx_display_profile_t *p)
{
    if (p->shape == KBX_SHAPE_ROUND) {
        const int r = p->face_r;
        return (kbx_kubi_layout_t) {
            .width = r * 134 / 100, .cy = p->stage_cy - r * 17 / 100,
            .text_w = r * 130 / 100, .text_h = r * 36 / 100, .text_cy = p->stage_cy + r * 61 / 100,
        };
    }
    const int top = p->front_cy - p->front_h / 2;
    const int bottom = p->front_cy + p->front_h / 2;
#if !defined(ESP_PLATFORM) || CONFIG_KBX_DISPLAY_MONO
    if (p->mono) {
        const int h = kubi_mono.header.h;
        const int text_top = top + h + 12;
        return (kbx_kubi_layout_t) {
            .width = kubi_mono.header.w, .cy = top + h / 2 + 4,
            .text_w = p->front_w, .text_h = bottom - text_top, .text_cy = (text_top + bottom) / 2,
        };
    }
#endif
    const int text_h = p->front_h * 30 / 100;
    const int width = LV_MIN(p->w * (p->rims ? 60 : 54) / 100, (p->front_h - text_h - 10) * 108 / 100);
    return (kbx_kubi_layout_t) {
        .width = width, .cy = (top + bottom - text_h) / 2,
        .text_w = p->front_w, .text_h = text_h, .text_cy = bottom - text_h / 2,
    };
}

static inline bool kbx_kubi_show(kbx_kubi_view_t *view, const kbx_display_profile_t *p, bool show, bool caption)
{
    if (!view->image || (view->visible == show && (!show || caption == view->caption))) return false;
    view->visible = show;
    view->caption = caption;
    if (!show) {
        lv_obj_add_flag(view->image, LV_OBJ_FLAG_HIDDEN);
        return true;
    }
    const kbx_kubi_layout_t layout = kbx_kubi_layout(p);
    const int cy = caption || p->shape == KBX_SHAPE_ROUND ? layout.cy :
                   p->shape == KBX_SHAPE_WIDE ? p->front_cy : p->stage_cy;
#if !defined(ESP_PLATFORM) || !CONFIG_KBX_DISPLAY_MONO
    if (!p->mono) lv_image_set_scale(view->image, (uint32_t)(layout.width * 256 / kubi_head.header.w));
#endif
    lv_obj_align(view->image, LV_ALIGN_CENTER, 0, cy - p->h / 2);
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_HIDDEN);
    return true;
}
