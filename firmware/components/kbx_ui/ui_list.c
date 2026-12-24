/*
 * kombify box - settings list. See ui_list.h.
 *
 * Shared styles instead of per-object ones: a row is three or four small
 * objects and none of them carries its own copy of the look.
 */
#include "ui_list.h"

#include <stdint.h>
#include <string.h>

#include "display_profile.h"
#include "ui_theme.h"

#define P          kbx_display_profile()
#define FADE_PX    8            /* a row fades out while its corners cross the edge of the face */
#define POS_ARC    36           /* degrees of the scroll position on a round face */
#define HEAD_ID    KBX_LIST_BACK

typedef struct { int16_t id; uint8_t kind; } row_t;

static lv_obj_t *s_sheet, *s_list, *s_pos;
static const lv_font_t *s_font;
static kbx_list_cb_t s_cb;
static bool s_rtl;

static lv_style_t s_row_style, s_pressed_style, s_name_style, s_value_style;
static lv_style_t s_track_style, s_track_on_style, s_knob_style, s_knob_on_style;
static lv_style_t s_bar_style, s_bar_on_style, s_bar_knob_style;

static lv_color_t c(uint32_t hex) { return lv_color_hex(hex); }
/* Above and below a line, so that a one-line row is a full touch target. */
static int row_pad(void) { return LV_MAX((P->btn_h + 6 - lv_font_get_line_height(s_font)) / 2, 2); }
static int switch_h(void) { return P->btn_h * 11 / 20 & ~1; }

static void styles_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    lv_style_t *s = &s_row_style;
    lv_style_init(s);
    lv_style_set_width(s, P->list_w);
    lv_style_set_height(s, LV_SIZE_CONTENT);
    lv_style_set_pad_column(s, P->gap);
    lv_style_set_pad_row(s, 2);
    lv_style_set_layout(s, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(s, LV_FLEX_FLOW_ROW_WRAP);
    lv_style_set_flex_main_place(s, LV_FLEX_ALIGN_SPACE_BETWEEN);
    lv_style_set_flex_cross_place(s, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_track_place(s, LV_FLEX_ALIGN_CENTER);
    lv_style_set_border_side(s, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_border_color(s, c(KBX_COL_LINE));
    lv_style_set_border_width(s, 1);

    s = &s_pressed_style;
    lv_style_init(s);
    lv_style_set_opa(s, LV_OPA_60);

    s = &s_name_style;
    lv_style_init(s);
    lv_style_set_text_color(s, c(KBX_COL_TEXT_HI));
    lv_style_set_max_width(s, P->list_w);
    s = &s_value_style;
    lv_style_init(s);
    lv_style_set_text_color(s, c(KBX_COL_BRAND));
    lv_style_set_max_width(s, P->list_w);

    s = &s_track_style;
    lv_style_init(s);
    lv_style_set_size(s, switch_h() * 7 / 4, switch_h());
    lv_style_set_radius(s, LV_RADIUS_CIRCLE);
    lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_bg_color(s, c(KBX_COL_LINE));
    s = &s_track_on_style;
    lv_style_init(s);
    lv_style_set_bg_color(s, c(KBX_COL_BRAND));
    s = &s_knob_style;
    lv_style_init(s);
    lv_style_set_size(s, switch_h() - 6, switch_h() - 6);
    lv_style_set_radius(s, LV_RADIUS_CIRCLE);
    lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_bg_color(s, c(KBX_COL_TEXT_MID));
    s = &s_knob_on_style;
    lv_style_init(s);
    lv_style_set_bg_color(s, c(KBX_COL_BG));

    /* Thin slider: 6 px track, brand fill, a knob the size of the switch's. */
    s = &s_bar_style;
    lv_style_init(s);
    lv_style_set_size(s, P->list_w, 6);
    lv_style_set_radius(s, 3);
    lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_bg_color(s, c(KBX_COL_LINE));
    lv_style_set_margin_top(s, switch_h() / 2 - 2);
    s = &s_bar_on_style;
    lv_style_init(s);
    lv_style_set_radius(s, 3);
    lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_bg_color(s, c(KBX_COL_BRAND));
    s = &s_bar_knob_style;
    lv_style_init(s);
    lv_style_set_radius(s, LV_RADIUS_CIRCLE);
    lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_bg_color(s, c(KBX_COL_TEXT_HI));
    lv_style_set_pad_all(s, switch_h() / 2 - 4);
}

static lv_obj_t *bare(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE |
                          LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, lv_style_t *style, const char *t)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_add_style(l, style, 0);
    lv_obj_set_style_text_font(l, s_font, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_height(l, lv_font_get_line_height(s_font) + 2, 0);
    lv_label_set_text(l, t);
    return l;
}

static row_t row_of(lv_obj_t *row)
{
    const uintptr_t v = (uintptr_t)lv_obj_get_user_data(row);
    return (row_t){ .id = (int16_t)(v >> 8), .kind = (uint8_t)(v & 0xFF) };
}

/* ---------------------------------------------------------------- events */

static void row_clicked(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_current_target(e);
    /* A row that has faded at the edge of a round face is not a target. */
    if (s_cb && lv_obj_get_style_opa(row, 0) >= LV_OPA_50) s_cb(row_of(row).id, 0, true);
}

static void head_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb) s_cb(HEAD_ID, 0, true);
}

static void slider_moved(lv_event_t *e)
{
    lv_obj_t *bar = lv_event_get_target(e), *row = lv_obj_get_parent(bar);
    const int v = (int)lv_slider_get_value(bar);
    lv_label_set_text_fmt(lv_obj_get_child(row, 1), "%d %%", v);
    if (s_cb) s_cb(row_of(row).id, v, lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED);
}

/* Room beside the row for the slider's knob at 0 and 100 %. */
static void knob_room(lv_event_t *e) { lv_event_set_ext_draw_size(e, switch_h() / 2 + 2); }

static void swiped(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (!indev || lv_indev_get_gesture_dir(indev) != (s_rtl ? LV_DIR_LEFT : LV_DIR_RIGHT)) return;
    lv_indev_wait_release(indev);       /* the stroke is not also a tap */
    if (s_cb) s_cb(HEAD_ID, 0, true);
}

/* Round face: a row is visible as far as the chord at its height carries it. */
static void place(lv_event_t *e)
{
    (void)e;
    if (P->shape != KBX_SHAPE_ROUND) return;
    const int r = P->h / 2 - 2, need = P->list_w / 2;
    lv_area_t sheet;
    lv_obj_get_coords(s_sheet, &sheet);
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_list); i++) {
        lv_obj_t *row = lv_obj_get_child(s_list, i);
        lv_area_t a;
        lv_obj_get_coords(row, &a);
        const int pad = row_pad();
        const int top = LV_ABS(a.y1 + pad - sheet.y1 - P->h / 2), bottom = LV_ABS(a.y2 - pad - sheet.y1 - P->h / 2);
        const int room = kbx_half_chord(r, LV_MAX(top, bottom)) - need;
        const int opa = room >= 0 ? 255 : room <= -FADE_PX ? 0 : (255 * (room + FADE_PX) / FADE_PX) & ~15;
        if (lv_obj_get_style_opa(row, 0) != opa) lv_obj_set_style_opa(row, (lv_opa_t)opa, 0);
    }
    if (!s_pos) return;
    const int all = lv_obj_get_scroll_top(s_list) + lv_obj_get_scroll_bottom(s_list);
    const int view = lv_obj_get_height(s_list);
    const int len = LV_MAX(POS_ARC * view / (view + LV_MAX(all, 0)), 6);
    const int at = all > 0 ? LV_CLAMP(0, lv_obj_get_scroll_top(s_list), all) * (POS_ARC - len) / all : 0;
    lv_arc_set_angles(s_pos, 360 - POS_ARC / 2 + at, (360 - POS_ARC / 2 + at + len) % 360);
}

/* ------------------------------------------------------------------ page */

void kbx_list_close(void)
{
    if (s_sheet) lv_obj_clean(s_sheet);
    s_sheet = s_list = s_pos = NULL;
    s_cb = NULL;
}

void kbx_list_begin(lv_obj_t *sheet, const char *title, const lv_font_t *font, bool rtl, kbx_list_cb_t cb)
{
    kbx_list_close();
    styles_init();
    s_sheet = sheet;
    s_font = font;
    lv_style_set_pad_ver(&s_row_style, row_pad());
    s_rtl = rtl;
    s_cb = cb;
    lv_obj_set_style_base_dir(sheet, rtl ? LV_BASE_DIR_RTL : LV_BASE_DIR_LTR, 0);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_event_cb(sheet, swiped);
    lv_obj_add_event_cb(sheet, swiped, LV_EVENT_GESTURE, NULL);

    /* The head is the strip the sheet was pulled from: one touch target. */
    const bool round = P->shape == KBX_SHAPE_ROUND;
    /* On a round face a title needs the wider chord further down. */
    const int head_h = LV_MAX(round && title ? P->edge_h * 4 / 3 : P->edge_h, P->btn_h);
    lv_obj_t *head = bare(sheet);
    lv_obj_set_size(head, LV_PCT(100), head_h);
    lv_obj_add_flag(head, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(head, head_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_style(head, &s_pressed_style, LV_STATE_PRESSED);
    if (title) {
        lv_obj_t *l = text(head, &s_name_style, "");
        const int top = head_h - 2 - lv_font_get_line_height(font) * 5 / 6;
        const int w = round ? 2 * kbx_half_chord(P->h / 2 - 4, P->h / 2 - top) : P->list_w;
        lv_obj_set_style_max_width(l, w, 0);
        /* The arrow stands where the reading starts, also before a Latin name. */
        if (rtl && (uint8_t)title[0] < 0x80) lv_label_set_text_fmt(l, "%s  " LV_SYMBOL_RIGHT, title);
        else lv_label_set_text_fmt(l, "%s  %s", rtl ? LV_SYMBOL_RIGHT : LV_SYMBOL_LEFT, title);
        lv_obj_set_style_text_color(l, c(KBX_COL_TEXT_MID), 0);
        if (round) lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -2);
        else lv_obj_align(l, rtl ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, rtl ? -(P->w - P->list_w) / 2 : (P->w - P->list_w) / 2, 0);
    } else {
        lv_obj_t *grip = bare(head);
        lv_obj_set_size(grip, 36, 4);
        lv_obj_set_style_radius(grip, 2, 0);
        lv_obj_set_style_bg_color(grip, c(0x3A4558), 0);
        lv_obj_set_style_bg_opa(grip, LV_OPA_COVER, 0);
        lv_obj_center(grip);
    }

    s_list = bare(sheet);
    lv_obj_set_size(s_list, LV_PCT(100), P->h - head_h);
    lv_obj_align(s_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_add_event_cb(s_list, place, LV_EVENT_SCROLL, NULL);
    if (round) {
        /* The first and the last row can both reach the full chord. */
        const int band = kbx_half_chord(P->h / 2 - 2, P->list_w / 2);
        lv_obj_set_style_pad_top(s_list, LV_MAX(P->h / 2 - band - head_h, 0), 0);
        lv_obj_set_style_pad_bottom(s_list, P->h / 2 - band, 0);
        lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    } else {
        lv_obj_set_style_pad_bottom(s_list, P->margin, 0);
        lv_obj_set_style_width(s_list, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(s_list, 2, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_right(s_list, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_left(s_list, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_bottom(s_list, P->margin, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(s_list, c(0x3A4558), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(s_list, LV_OPA_COVER, LV_PART_SCROLLBAR);
    }
}

lv_obj_t *kbx_list_row(kbx_row_kind_t kind, int id, const char *name)
{
    lv_obj_t *row = bare(s_list);
    lv_obj_add_style(row, &s_row_style, 0);
    lv_obj_set_user_data(row, (void *)(((uintptr_t)(uint16_t)id << 8) | kind));
    if (kind == KBX_ROW_VALUE || kind == KBX_ROW_SWITCH || kind == KBX_ROW_OPTION || kind == KBX_ROW_ALERT) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(row, &s_pressed_style, LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, row_clicked, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_t *l = text(row, &s_name_style, name);
    switch (kind) {
    case KBX_ROW_SWITCH: {
        lv_obj_set_style_max_width(l, P->list_w - switch_h() * 7 / 4 - P->gap, 0);
        /* The switch is taller than the line beside it. */
        lv_obj_set_style_pad_ver(row, LV_MAX((P->btn_h + 6 - switch_h()) / 2, 2), 0);
        lv_obj_t *track = bare(row);
        lv_obj_add_style(track, &s_track_style, 0);
        lv_obj_add_style(track, &s_track_on_style, LV_STATE_CHECKED);
        lv_obj_t *knob = bare(track);
        lv_obj_add_style(knob, &s_knob_style, 0);
        lv_obj_add_style(knob, &s_knob_on_style, LV_STATE_CHECKED);
        lv_obj_align(knob, s_rtl ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, s_rtl ? -3 : 3, 0);
        break;
    }
    case KBX_ROW_SLIDER: {
        lv_obj_t *v = text(row, &s_value_style, "");
        lv_obj_set_style_text_color(v, c(KBX_COL_TEXT_LO), 0);
        lv_obj_t *bar = lv_slider_create(row);
        lv_obj_remove_style_all(bar);
        lv_obj_set_style_pad_bottom(row, switch_h() / 2 + 2, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        lv_obj_add_event_cb(row, knob_room, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
        lv_obj_refresh_ext_draw_size(row);
        lv_obj_add_style(bar, &s_bar_style, LV_PART_MAIN);
        lv_obj_add_style(bar, &s_bar_on_style, LV_PART_INDICATOR);
        lv_obj_add_style(bar, &s_bar_knob_style, LV_PART_KNOB);
        lv_obj_set_ext_click_area(bar, switch_h() / 2);
        lv_slider_set_range(bar, 0, 100);
        /* Dragging the knob is not the gesture for "back". */
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_event_cb(bar, slider_moved, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(bar, slider_moved, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(bar, slider_moved, LV_EVENT_PRESS_LOST, NULL);   /* a stroke cut short ends too */
        break;
    }
    case KBX_ROW_OPTION: {
        lv_obj_t *v = text(row, &s_value_style, LV_SYMBOL_OK);
        lv_obj_set_style_max_width(l, P->list_w - 2 * lv_font_get_line_height(s_font), 0);
        lv_obj_add_flag(v, LV_OBJ_FLAG_HIDDEN);
        break;
    }
    case KBX_ROW_NOTE:
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(l, P->list_w);
        lv_obj_set_style_max_height(l, LV_COORD_MAX, 0);
        lv_obj_set_style_text_color(l, c(KBX_COL_TEXT_LO), 0);
        break;
    case KBX_ROW_ALERT:
        lv_obj_set_style_text_color(l, c(KBX_COL_ALERT), 0);
        break;
    default: {
        lv_obj_t *v = text(row, &s_value_style, "");
        if (kind == KBX_ROW_INFO) lv_obj_set_style_text_color(v, c(KBX_COL_TEXT_LO), 0);
        break;
    }
    }
    return row;
}

void kbx_list_end(int y)
{
    uint32_t n = lv_obj_get_child_count(s_list);
    if (n) lv_obj_set_style_border_width(lv_obj_get_child(s_list, n - 1), 0, 0);
    lv_obj_update_layout(s_sheet);
    /* A short page sits in the middle of a round face, not at its top. */
    const int free = -lv_obj_get_scroll_bottom(s_list);
    if (P->shape == KBX_SHAPE_ROUND && free > 0) {
        lv_obj_set_style_pad_top(s_list, lv_obj_get_style_pad_top(s_list, 0) + free / 2, 0);
        lv_obj_update_layout(s_sheet);
    }
    lv_obj_scroll_to_y(s_list, LV_MIN(y, lv_obj_get_scroll_top(s_list) + LV_MAX(lv_obj_get_scroll_bottom(s_list), 0)), LV_ANIM_OFF);
    if (P->shape == KBX_SHAPE_ROUND && kbx_list_scrolls()) {
        s_pos = lv_arc_create(s_sheet);
        lv_obj_remove_style_all(s_pos);
        lv_obj_remove_flag(s_pos, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(s_pos, P->ring_d, P->ring_d);
        lv_obj_center(s_pos);
        lv_obj_set_style_arc_width(s_pos, P->ring_w, LV_PART_MAIN);
        lv_obj_set_style_arc_width(s_pos, P->ring_w, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(s_pos, true, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(s_pos, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_pos, c(KBX_COL_RING_TRACK), LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_pos, c(KBX_COL_TEXT_LO), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(s_pos, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_arc_opa(s_pos, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_arc_set_bg_angles(s_pos, 360 - POS_ARC / 2, POS_ARC / 2);
    }
    place(NULL);
}

void kbx_list_min(lv_obj_t *row, int min) { lv_slider_set_range(lv_obj_get_child(row, 2), min, 100); }

void kbx_list_name_font(lv_obj_t *row, const lv_font_t *font)
{
    lv_obj_t *l = lv_obj_get_child(row, 0);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_max_height(l, lv_font_get_line_height(font) + 2, 0);
}

void kbx_list_set(lv_obj_t *row, int value, const char *t)
{
    lv_obj_t *second = lv_obj_get_child(row, 1);
    switch (row_of(row).kind) {
    case KBX_ROW_SWITCH: {
        if (lv_obj_has_state(second, LV_STATE_CHECKED) == (value != 0)) return;
        lv_obj_t *knob = lv_obj_get_child(second, 0);
        lv_obj_set_state(second, LV_STATE_CHECKED, value != 0);
        lv_obj_set_state(knob, LV_STATE_CHECKED, value != 0);
        const bool right = (value != 0) != s_rtl;
        lv_obj_align(knob, right ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, right ? -3 : 3, 0);
        break;
    }
    case KBX_ROW_SLIDER: {
        lv_obj_t *bar = lv_obj_get_child(row, 2);
        if (lv_slider_is_dragged(bar)) return;
        const char *shown = lv_label_get_text(second);
        if (shown[0] && lv_slider_get_value(bar) == value) return;
        lv_slider_set_value(bar, value, LV_ANIM_OFF);
        lv_label_set_text_fmt(second, "%d %%", value);
        break;
    }
    case KBX_ROW_OPTION:
        if (lv_obj_has_flag(second, LV_OBJ_FLAG_HIDDEN) == (value == 0)) return;
        lv_obj_set_flag(second, LV_OBJ_FLAG_HIDDEN, value == 0);
        break;
    default:
        if (second && t && strcmp(lv_label_get_text(second), t) != 0) lv_label_set_text(second, t);
        break;
    }
}

void kbx_list_show(lv_obj_t *row, bool shown)
{
    if (lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN) != shown) return;
    lv_obj_set_flag(row, LV_OBJ_FLAG_HIDDEN, !shown);
    lv_obj_update_layout(s_list);
    place(NULL);
}

uint32_t kbx_list_count(void) { return s_list ? lv_obj_get_child_count(s_list) : 0; }
lv_obj_t *kbx_list_at(uint32_t i) { return lv_obj_get_child(s_list, i); }
int kbx_list_id(lv_obj_t *row) { return row_of(row).id; }
int kbx_list_scroll_y(void) { return s_list ? lv_obj_get_scroll_y(s_list) : 0; }

bool kbx_list_scrolls(void)
{
    return s_list && lv_obj_get_scroll_top(s_list) + lv_obj_get_scroll_bottom(s_list) > 0;
}
