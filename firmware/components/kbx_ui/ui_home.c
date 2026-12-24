/*
 * kombify box - room display: the idle screen of a wide panel with a climate
 * sensor (the reflective RLCD 4.2).
 *
 * A reflective mono panel reads like paper, so the idle screen is a room
 * display instead of the orb: clock, date, room temperature and humidity, and
 * the kombify wordmark (the colour rosette dithers to noise at this size in
 * one bit). The moment a voice turn starts (listening, thinking, speaking), an
 * error or an info line appears, the home layer hides and the full voice scene
 * takes over; it returns when the turn ends.
 *
 * It fills the space above the scene's bottom status zone (the state pill, or
 * the active wake phrase while idle: ui_scene.c):
 *   top row    date (left), mute + battery + Wi-Fi + wordmark (right)
 *   clock      solid ink card, HH:MM in paper
 *   climate    two outlined cards side by side: label, value, unit on the
 *              value's baseline
 * The two card rows share the height; on 400x300 they are 92 and 100 px.
 * Colours are the dark UI 2 tokens; the RLCD flush inverts them, so
 * KBX_COL_BG is paper and KBX_COL_TEXT_HI is solid ink.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"

#include "aura_orb.h"
#include "battery.h"
#include "display_profile.h"
#include "i18n.h"
#include "net_wifi.h"
#include "ui_home.h"
#include "ui_status.h"
#include "ui_style.h"
#include "ui_theme.h"

#define TOP_H         44                      /* the top row */
#define ROW_GAP       12
#define CARD_RULE     2
#define MARK_D        26                      /* idle kombify mark, px */
#define CLOCK_BIG_H   84                      /* a clock card this high takes the 96 px face */

extern const lv_font_t kbx_home_96;
extern const lv_font_t kbx_home_44;
extern const lv_font_t kbx_num_56;

static int M;                                 /* margins and gutters */
static lv_obj_t *s_home;
static lv_obj_t *s_date, *s_status, *s_word, *s_mark, *s_clock;
static lv_obj_t *s_temp, *s_temp_unit, *s_temp_lbl, *s_rh, *s_rh_unit, *s_rh_lbl;
static uint32_t s_epoch = UINT32_MAX;

static lv_obj_t *home_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *home_card(int x, int y, int w, int h, bool solid)
{
    lv_obj_t *card = lv_obj_create(s_home);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, w, h);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_style_radius(card, M + 4, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(solid ? KBX_COL_TEXT_HI : KBX_COL_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    if (!solid) {
        lv_obj_set_style_border_color(card, lv_color_hex(KBX_COL_TEXT_HI), 0);
        lv_obj_set_style_border_width(card, CARD_RULE, 0);
    }
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return card;
}

/* Outlined card: label top-left, large value under it, small unit on its
 * baseline. */
static void climate_card(int x, int y, int w, int h, lv_obj_t **value, lv_obj_t **unit, lv_obj_t **label)
{
    lv_obj_t *card = home_card(x, y, w, h, false);
    *label = kbx_label(card, I18N_FONT_16, KBX_COL_TEXT_HI);
    lv_obj_align(*label, LV_ALIGN_TOP_LEFT, M - CARD_RULE, h / 8 - CARD_RULE);
    *value = home_label(card, &kbx_home_44, KBX_COL_TEXT_HI);
    lv_obj_align(*value, LV_ALIGN_BOTTOM_LEFT, M - CARD_RULE, -(h * 3 / 20 - CARD_RULE));
    *unit = home_label(card, &lv_font_montserrat_20, KBX_COL_TEXT_HI);
}

/* The unit sits on the value's baseline (kbx_home_44 keeps 7 px below it,
 * Montserrat 20 about 4). */
static void place_unit(lv_obj_t *value, lv_obj_t *unit)
{
    lv_obj_align_to(unit, value, LV_ALIGN_OUT_RIGHT_BOTTOM, 4, -3);
}

void ui_home_build(lv_obj_t *scr)
{
    const kbx_display_profile_t *p = kbx_display_profile();
    M = p->margin;
    const int home_h = p->pill_cy - p->pill_h / 2 - 5;
    const int cards_h = home_h - TOP_H - ROW_GAP - 8;
    const int clock_h = cards_h * 12 / 25;
    const int inset = 2 * M - CARD_RULE;                /* text starts where the cards' text does */
    s_home = lv_obj_create(scr);
    lv_obj_remove_style_all(s_home);
    lv_obj_set_size(s_home, LV_PCT(100), home_h);
    lv_obj_set_pos(s_home, 0, 0);
    lv_obj_set_style_bg_color(s_home, lv_color_hex(KBX_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_home, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_home, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* top row, text inset to the cards' content edge */
    s_date = kbx_label(s_home, I18N_FONT_18, KBX_COL_TEXT_HI);
    lv_obj_set_pos(s_date, inset, 13);

    s_word = home_label(s_home, &lv_font_montserrat_18, KBX_COL_TEXT_HI);
    lv_label_set_text(s_word, "kombify");
    kbx_set_hidden(s_word, p->size == KBX_SIZE_XS);     /* the mark alone says it */
    lv_obj_set_style_text_letter_space(s_word, 1, 0);
    lv_obj_align(s_word, LV_ALIGN_TOP_RIGHT, -(inset + MARK_D + 6), 13);

    /* The kombify mark rests greyed and dimmed (dithered on this panel) while
     * the box is idle; the voice scene shows it solid once a turn starts. */
    s_mark = aura_orb_idle_mark_create(s_home, MARK_D);
    lv_obj_align(s_mark, LV_ALIGN_TOP_RIGHT, -inset, 10);

    s_status = home_label(s_home, &lv_font_montserrat_18, KBX_COL_TEXT_HI);

    lv_obj_t *clock_card = home_card(M, TOP_H, p->w - 2 * M, clock_h, true);
    s_clock = home_label(clock_card, clock_h >= CLOCK_BIG_H ? &kbx_home_96 : &kbx_num_56, KBX_COL_BG);
    lv_obj_set_width(s_clock, LV_PCT(100));
    lv_obj_set_style_text_align(s_clock, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_clock, LV_ALIGN_CENTER, 0, 0);

    const int y = TOP_H + clock_h + ROW_GAP, w = (p->w - 3 * M) / 2, ch = cards_h - clock_h;
    climate_card(M, y, w, ch, &s_temp, &s_temp_unit, &s_temp_lbl);
    climate_card(2 * M + w, y, w, ch, &s_rh, &s_rh_unit, &s_rh_lbl);
    lv_label_set_text(s_temp_unit, "\xC2\xB0" "C");
    lv_label_set_text(s_rh_unit, "%");
}

void ui_home_tick(bool show, bool muted)
{
    if (!s_home) return;
    kbx_set_hidden(s_home, !show);
    aura_orb_set_hidden(show);
    if (!show) return;

    if (s_epoch != i18n_epoch()) {
        s_epoch = i18n_epoch();
        i18n_style_label(s_date, I18N_FONT_18);
        i18n_style_label(s_temp_lbl, I18N_FONT_16);
        i18n_style_label(s_rh_lbl, I18N_FONT_16);
        lv_label_set_text(s_temp_lbl, i18n_str(I18N_HOME_TEMP));
        lv_label_set_text(s_rh_lbl, i18n_str(I18N_HOME_HUMIDITY));
    }

    char buf[48];
    time_t now = time(NULL);
    if (now >= 1700000000) {
        struct tm tm;
        localtime_r(&now, &tm);
        snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        kbx_set_text(s_clock, buf);
        ui_status_date(buf, sizeof(buf), &tm);
        kbx_set_text(s_date, buf);
    } else {
        kbx_set_text(s_clock, "");
        kbx_set_text(s_date, "");
    }

    char temp[12], rh[8];
    ui_status_climate(temp, sizeof(temp), rh, sizeof(rh));
    kbx_set_text(s_temp, temp);
    kbx_set_text(s_rh, rh);
    place_unit(s_temp, s_temp_unit);
    place_unit(s_rh, s_rh_unit);

    const bool wifi = net_wifi_is_connected(NULL, 0);
    /* battery level: symbol + percent, left of Wi-Fi */
    char bat[24] = "";
    const int pct = battery_percent();
    if (pct >= 0) snprintf(bat, sizeof(bat), "%d%% %s  ", pct, ui_status_battery(pct));
    snprintf(buf, sizeof(buf), "%s%s%s%s", muted ? LV_SYMBOL_MUTE : "", muted ? "  " : "", bat,
             wifi ? LV_SYMBOL_WIFI : "");
    kbx_set_text(s_status, buf);
    lv_obj_align_to(s_status, s_word, LV_ALIGN_OUT_LEFT_MID, -10, 0);
}
