/*
 * kombify box - the two rims of a rect panel (rim layout, display_profile.h).
 *
 * The Pixel Watch design language on a rectangle: the Aura Orb is the face and
 * the secondary information sits in a rim above and below it, like the bezel
 * of a watch:
 *
 *   top rim     left the date (or the conversation word), the time in the
 *               middle, right mute, battery and Wi-Fi
 *   bottom rim  room temperature and humidity while the box is idle and has a
 *               sensor; the voice state, lock or volume pill (ui_scene.c)
 *               takes it over
 *
 * The rims stay on screen through every voice turn, so the time never goes
 * away. A colour panel lets the orb's glow run under them; the 1-bit panel
 * fills them with solid ink and carries paper text (its flush inverts the dark
 * tokens: KBX_COL_BG is paper, KBX_COL_TEXT_HI is ink). A narrow panel leaves
 * the date and the battery number out: the time in the middle needs the room.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"

#include "battery.h"
#include "display_profile.h"
#include "i18n.h"
#include "net_wifi.h"
#include "ui_rim.h"
#include "ui_status.h"
#include "ui_style.h"
#include "ui_theme.h"

#define DIGIT_H     31                      /* cap height of the 44 px digit face */
#define NARROW_W    340

extern const lv_font_t kbx_home_44;

static const kbx_display_profile_t *P;
static i18n_font_size_t s_date_size, s_date_shown;
static lv_obj_t *s_date, *s_status, *s_hh, *s_mm, *s_clock, *s_wifi;
static lv_obj_t *s_bottom_fill;
static lv_obj_t *s_climate;                 /* bottom rim content, hidden while a pill is shown */
static lv_obj_t *s_temp, *s_rh;
static uint32_t s_epoch = UINT32_MAX;
static uint32_t s_ink, s_ink_mid;           /* text colours on the rim */

static lv_obj_t *rim_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

/* A rim is a row of the panel's width. The solid one of the 1-bit panel rounds
 * its inner corners; the rest of its box sits off screen. */
static lv_obj_t *rim_create(lv_obj_t *scr, bool top)
{
    const int r = P->rim_h / 2;
    if (P->mono) {
        lv_obj_t *fill = kbx_box(scr);
        if (!top) s_bottom_fill = fill;
        lv_obj_set_size(fill, P->w, P->rim_h + r);
        lv_obj_set_pos(fill, 0, top ? -r : P->h - P->rim_h);
        lv_obj_set_style_radius(fill, r, 0);
        lv_obj_set_style_bg_color(fill, lv_color_hex(KBX_COL_TEXT_HI), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    }
    lv_obj_t *rim = kbx_box(scr);
    lv_obj_set_size(rim, P->w, P->rim_h);
    lv_obj_set_pos(rim, 0, top ? 0 : P->h - P->rim_h);
    lv_obj_set_style_pad_hor(rim, P->margin, 0);
    return rim;
}

static lv_obj_t *row(lv_obj_t *parent, int gap, lv_flex_align_t cross)
{
    lv_obj_t *g = kbx_box(parent);
    lv_obj_set_size(g, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(g, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g, LV_FLEX_ALIGN_CENTER, cross, cross);
    lv_obj_set_style_pad_column(g, gap, 0);
    return g;
}

/* A value in the digit face with its unit on the value's baseline. */
static lv_obj_t *climate_group(lv_obj_t *rim, const char *unit, bool left)
{
    lv_obj_t *g = row(rim, 4, LV_FLEX_ALIGN_END);
    lv_obj_t *value = rim_label(g, &kbx_home_44, s_ink);
    lv_label_set_text(rim_label(g, &lv_font_montserrat_20, s_ink), unit);
    lv_obj_align(g, left ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, left ? P->margin / 2 : -P->margin / 2, 0);
    return value;
}

/* The 1-bit panel reads from across the room: two digit pairs in the 44 px
 * face and a colon of two squares (the face has no colon glyph). */
static void clock_digits(lv_obj_t *rim)
{
    lv_obj_t *clock = row(rim, 6, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_height(clock, DIGIT_H + 8);
    lv_obj_center(clock);
    s_hh = rim_label(clock, &kbx_home_44, s_ink);
    lv_obj_t *colon = kbx_box(clock);
    lv_obj_set_size(colon, 6, DIGIT_H);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = kbx_box(colon);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_set_pos(dot, 0, i ? 20 : 5);
        lv_obj_set_style_bg_color(dot, lv_color_hex(s_ink), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
    s_mm = rim_label(clock, &kbx_home_44, s_ink);
}

/* From the edge up to the clock. */
static int date_w(void) { return P->w / 2 - P->margin - (P->mono ? 68 : 48); }

/* The date, or the conversation word in the largest size that fits its place. */
static void date_set(const char *text, bool chip)
{
    i18n_font_size_t size = s_date_size;
    lv_point_t sz;
    for (; chip && size > I18N_FONT_14; size--) {
        lv_text_get_size(&sz, text, i18n_font(size), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (sz.x <= date_w()) break;
    }
    if (size != s_date_shown || s_epoch != i18n_epoch()) i18n_style_label(s_date, s_date_shown = size);
    s_epoch = i18n_epoch();
    kbx_set_text(s_date, text);
}

void ui_rim_build(lv_obj_t *scr)
{
    P = kbx_display_profile();
    s_ink = P->mono ? KBX_COL_BG : KBX_COL_TEXT_HI;
    s_ink_mid = P->mono ? KBX_COL_BG : KBX_COL_TEXT_MID;
    lv_obj_t *top = rim_create(scr, true);
    lv_obj_t *bottom = rim_create(scr, false);

    if (P->w >= NARROW_W) {
        /* The text step already enlarges the larger panels. */
        s_date_size = P->text_step > 0 ? I18N_FONT_16 : I18N_FONT_18;
        s_date = kbx_label(top, s_date_shown = s_date_size, s_ink_mid);
        lv_obj_set_style_max_width(s_date, date_w(), 0);
        lv_obj_set_style_max_height(s_date, P->rim_h * 2 / 3, 0);
        lv_label_set_long_mode(s_date, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(s_date, LV_ALIGN_LEFT_MID, 0, 0);
    }
    const bool digits = P->mono && P->w >= NARROW_W;
    if (digits) {
        clock_digits(top);
    } else {
        s_clock = rim_label(top, P->size > KBX_SIZE_XS ? &lv_font_montserrat_28 : &lv_font_montserrat_20, s_ink);
        lv_obj_center(s_clock);
    }

    lv_obj_t *icons = row(top, 8, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(icons, LV_ALIGN_RIGHT_MID, 0, 0);
    const lv_font_t *face = P->size > KBX_SIZE_XS ? &lv_font_montserrat_18 : &lv_font_montserrat_16;
    s_status = rim_label(icons, face, s_ink_mid);
    s_wifi = rim_label(icons, face, s_ink_mid);
    lv_label_set_text(s_wifi, LV_SYMBOL_WIFI);

    if (kbx_panel().home) {
        s_climate = bottom;
        s_temp = climate_group(bottom, "\xC2\xB0" "C", true);
        s_rh = climate_group(bottom, "%", false);
    }
}

void ui_rim_tick(bool idle, bool muted, const char *chip, bool assist)
{
    if (!s_status) return;
    if (s_bottom_fill) kbx_set_hidden(s_bottom_fill, assist);
    kbx_set_hidden(s_climate, !idle);

    char date[16] = "", hh[8] = "", mm[8] = "", buf[48];
    const time_t now = time(NULL);
    if (now >= 1700000000) {
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(hh, sizeof(hh), "%H", &tm);
        strftime(mm, sizeof(mm), "%M", &tm);
        ui_status_date(date, sizeof(date), &tm);
    }
    if (s_clock) {
        snprintf(buf, sizeof(buf), "%s%s%s", hh, hh[0] ? ":" : "", mm);
        kbx_set_text(s_clock, buf);
    } else {
        kbx_set_text(s_hh, hh);
        kbx_set_text(s_mm, mm);
    }
    if (s_date) date_set(chip ? chip : date, chip != NULL);

    if (s_climate && idle) {
        char t[12], rh[8];
        ui_status_climate(t, sizeof(t), rh, sizeof(rh));
        kbx_set_text(s_temp, t);
        kbx_set_text(s_rh, rh);
    }

    const bool wifi = net_wifi_is_connected(NULL, 0);
    static int s_wifi_drawn = -1;
    if (s_wifi_drawn != (int)wifi) {
        lv_obj_set_style_opa(s_wifi, wifi ? LV_OPA_COVER : LV_OPA_40, 0);
        s_wifi_drawn = wifi;
    }
    const int pct = battery_percent();
    char bat[24] = "";
    if (pct >= 0 && P->w >= NARROW_W) snprintf(bat, sizeof(bat), "%d%% %s", pct, ui_status_battery(pct));
    else if (pct >= 0) snprintf(bat, sizeof(bat), "%s", ui_status_battery(pct));
    snprintf(buf, sizeof(buf), "%s%s%s", muted ? LV_SYMBOL_MUTE : "", muted && bat[0] ? "  " : "", bat);
    kbx_set_text(s_status, buf);
    kbx_set_hidden(s_status, buf[0] == '\0');
}
