/*
 * kombify box - UI 2 full-screen sheets + transient notify state. See ui.h.
 *
 * Sheets (opaque, so LVGL skips the scene underneath):
 *   - Settings       : finger-following sheet (pull down from the top edge to
 *                      open; the head, a stroke up from the bottom edge or a
 *                      swipe to the right closes it). Its rows: ui_settings.c.
 *   - Pairing (R-8)  : QR of verification_uri_complete, user code, URL, ring
 *                      counting down expires_in; connected / manage states.
 *   - Update (R-10)  : ring progress, large percentage, status, version.
 *   - Feed popup     : a new Feed item of the paired account (feed_popup.h):
 *                      kind icon, subject, "+N" when several arrived. Shown
 *                      FEED_POPUP_SHOW_MS or until a tap / key / Close; never
 *                      over another sheet or a conversation (it waits).
 * Transient hints (volume, talk refused, child-lock taps, a wake phrase a
 * key changed) are only state here; ui_scene.c renders them in the scene's
 * own zones.
 *
 * Motion: overlay timer 80 ms idle, 30 ms during drag/animation. During a
 * drag the sheet follows the finger 1:1 (s_drag_progress from touch.c);
 * without drag s_progress eases toward the target.
 *
 * Threading: touch.c calls notify_* on the touch task and only sets volatile
 * flags/progress. EVERY LVGL mutation happens in the overlay timer (LVGL
 * context); button/backdrop events run in the indev context.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "audio.h"
#include "cloud_auth.h"
#include "display_profile.h"
#include "fw_ota.h"
#include "i18n.h"
#include "net_wifi.h"
#include "net_ws.h"
#include "touch.h"
#include "ui.h"
#include "ui_list.h"
#include "ui_settings.h"
#include "ui_style.h"
#include "ui_theme.h"
#include "device_config.h"
#include "feed_popup.h"

/* --- timing (us) --- */
#define VOLHINT_US   1600000
#define INFO_US      1600000
#define LOCKHINT_US  1600000
#define WAKEHINT_US  2000000   /* a key changed the wake phrase (buttons.c) */

/* --- sheet motion: the sheet spans the screen and slides in from above --- */
#define OPEN_YOFF    0
#define CLOSED_YOFF  (-(int)kbx_display_profile()->h - 10)

/* Taps right after the opening stroke belong to it (ui_settings_settled). */
#define SETTLE_US 600000

/* notify state (touch task writes, timer reads) */
static volatile int64_t s_volhint_until;
static volatile int64_t s_info_until;
static volatile int64_t s_lockhint_until;
static volatile int64_t s_wakehint_until;
static volatile int     s_lock_remaining;
static volatile bool    s_panel_open;        /* target state */
static volatile bool    s_drag_active;       /* finger is dragging */
static volatile int     s_drag_progress;     /* 0..1000 live from the finger */
static volatile i18n_id_t s_denied_id = I18N_NOT_READY;

/* Settings */
#define SETTINGS_IDLE_MS 60000      /* untouched this long: back to the voice screen */
static lv_obj_t *s_backdrop;
static lv_obj_t *s_panel;
static volatile int64_t s_drag_end_us;       /* last panel drag release */
static volatile int s_progress;              /* current panel position 0..1000 */
static int       s_prev_progress = -1;
static volatile bool s_list_scrolls;         /* for the touch task */

/* Pairing (R-8) */
static volatile bool s_pair_open;
static lv_obj_t *s_pair_card;
static lv_obj_t *s_pair_ring;
static lv_obj_t *s_pair_title;
static lv_obj_t *s_pair_qr;
static lv_obj_t *s_pair_code;
static lv_obj_t *s_pair_url;
static lv_obj_t *s_pair_hint;
static lv_obj_t *s_pair_col;        /* everything but a QR beside it */
static lv_obj_t *s_pair_badge;      /* tinted circle with a check (connected) */
static lv_obj_t *s_pair_forget;     /* main action: Connect / Done */
static lv_obj_t *s_pair_forget_label;
static lv_obj_t *s_pair_success;    /* kept name: the badge's check glyph */
static lv_obj_t *s_pair_disconnect;
static lv_obj_t *s_pair_disconnect_label;
static lv_obj_t *s_pair_close;
static lv_obj_t *s_pair_close_label;
static bool s_pair_manage;
static int64_t s_pair_success_until;
static EXT_RAM_BSS_ATTR char s_pair_url_drawn[256];
static int64_t s_pair_code_since;   /* when the current user code appeared */
static EXT_RAM_BSS_ATTR char s_pair_code_for[32];
static EXT_RAM_BSS_ATTR cloud_auth_status_t s_pair_status;
static bool s_pair_was_open;
static bool s_pair_drawn_paired;
static bool s_pair_drawn_pairing;
static bool s_pair_drawn_manage;
static EXT_RAM_BSS_ATTR char s_pair_drawn_code[32];
static EXT_RAM_BSS_ATTR char s_pair_drawn_error[64];
static uint32_t s_pair_locale_epoch = UINT32_MAX;
static volatile bool s_pair_action_busy;

/* Update (R-10) */
static volatile bool s_update_open;
static lv_obj_t *s_update_card;
static lv_obj_t *s_update_ring;
static lv_obj_t *s_update_icon;
static lv_obj_t *s_update_pct;
static lv_obj_t *s_update_title;
static lv_obj_t *s_update_status;    /* kept name: the version / keep-plugged sub line */
static lv_obj_t *s_update_version;
static lv_obj_t *s_update_action;
static lv_obj_t *s_update_action_label;
static lv_obj_t *s_update_close;
static lv_obj_t *s_update_close_label;
static EXT_RAM_BSS_ATTR fw_ota_update_status_t s_update_drawn;
static bool s_update_was_open;
static uint32_t s_update_locale_epoch = UINT32_MAX;

/* Feed popup */
static volatile bool s_feed_open;
static bool s_feed_pending;          /* taken from feed_popup.h, not shown yet */
static int64_t s_feed_until;
static uint32_t s_feed_seq;
static EXT_RAM_BSS_ATTR feed_popup_t s_feed;
static lv_obj_t *s_feed_card;
static lv_obj_t *s_feed_icon;
static lv_obj_t *s_feed_subject;
static lv_obj_t *s_feed_count;
static lv_obj_t *s_feed_close;
static lv_obj_t *s_feed_close_label;

/* Flash commits and connection teardown must never run in an LVGL event.
 * Closing the modal remains immediate while this bounded action runs. */
static void pairing_action_task(void *arg)
{
    if ((uintptr_t)arg == 1) {
        /* The approving account may be another one: its revisions start fresh. */
        if (net_ws_use_cloud() == ESP_OK && cloud_auth_start_pairing() == ESP_OK) device_config_reset();
    } else {
        (void)net_ws_set_agent_enabled(false);
        (void)cloud_auth_forget();
        device_config_reset();
    }
    s_pair_action_busy = false;
    vTaskDeleteWithCaps(NULL);
}

static void pairing_action(bool start)
{
    if (s_pair_action_busy) return;
    s_pair_action_busy = true;
    if (xTaskCreatePinnedToCoreWithCaps(pairing_action_task, "pair_action", 4096,
            (void *)(uintptr_t)(start ? 1 : 2), 3, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_pair_action_busy = false;
    }
}

/* ------------------------------------------------------------ touch indev */

static void touch_indev_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    int x = 0, y = 0;
    bool pressed = false;
    touch_get_point(&x, &y, &pressed);
    /* Orb taps belong to talk, not LVGL. */
    if (pressed && !ui_settings_is_open() && touch_point_on_orb(x, y)) {
        pressed = false;
    }
    data->point.x = (int32_t)x;
    data->point.y = (int32_t)y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* ------------------------------------------------------- control callbacks */

void ui_settings_request(ui_settings_request_t what)
{
    s_panel_open = false;
    switch (what) {
    case UI_SETTINGS_ACCOUNT:
        s_pair_open = true;
        cloud_auth_get_status(&s_pair_status);
        s_pair_manage = s_pair_status.paired;
        s_pair_success_until = 0;
        if (!s_pair_status.paired && !s_pair_status.pairing) pairing_action(true);
        break;
    case UI_SETTINGS_UPDATES:
        ui_notify_updates();
        (void)fw_ota_check_update();
        break;
    case UI_SETTINGS_LOCK:
        touch_set_locked(true);
        ui_notify_lock_tap(TOUCH_UNLOCK_TAPS);   /* says how to unlock */
        break;
    default: break;
    }
}

bool ui_settings_settled(void)
{
    /* The stroke that pulled the sheet down also ends on it, and a touch
     * dropout in its middle looks like a tap. */
    return s_panel_open && !s_drag_active && s_progress >= 1000 &&
        esp_timer_get_time() - s_drag_end_us >= SETTLE_US;
}

static void on_pair_close(lv_event_t *e)
{
    (void)e;
    s_pair_open = false;
    s_panel_open = false;
}

static void on_pair_forget(lv_event_t *e)
{
    (void)e;
    cloud_auth_status_t status;
    cloud_auth_get_status(&status);
    if (status.paired) {
        s_pair_open = false;
        s_panel_open = false;
    } else if (!status.pairing) pairing_action(true);
}

static void on_pair_disconnect(lv_event_t *e)
{
    (void)e;
    s_pair_manage = false;
    pairing_action(false);
}

static void on_update_close(lv_event_t *e)
{
    (void)e;
    fw_ota_update_status_t status;
    fw_ota_get_update_status(&status);
    if (status.state != FW_OTA_UPDATE_INSTALLING && status.state != FW_OTA_UPDATE_REBOOTING) {
        s_update_open = false;
    }
}

static void on_update_action(lv_event_t *e)
{
    (void)e;
    fw_ota_update_status_t status;
    fw_ota_get_update_status(&status);
    if (status.state == FW_OTA_UPDATE_AVAILABLE) (void)fw_ota_install_update();
    else if (status.state == FW_OTA_UPDATE_CURRENT) s_update_open = false;
    else if (status.state == FW_OTA_UPDATE_IDLE || status.state == FW_OTA_UPDATE_ERROR) {
        (void)fw_ota_check_update();
    }
}

static void on_feed_dismiss(lv_event_t *e)
{
    (void)e;
    s_feed_open = false;
}

/* --------------------------------------------------------------- builders */

static void build_panel(lv_obj_t *scr)
{
    s_backdrop = kbx_sheet(scr);
    s_panel = kbx_box(scr);
    lv_obj_set_size(s_panel, LV_PCT(100), LV_PCT(100));
    lv_obj_align(s_panel, LV_ALIGN_TOP_MID, 0, CLOSED_YOFF);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
}

/* Full-screen sheet with its own edge ring (R-8/R-10 progress meters). */
static lv_obj_t *make_ring_sheet(lv_obj_t *scr, lv_obj_t **ring)
{
    const kbx_display_profile_t *p = kbx_display_profile();
    lv_obj_t *s = kbx_sheet(scr);
    *ring = NULL;
    if (p->ring_d) {
        lv_obj_t *r = kbx_ring(s, p->ring_d, p->ring_w);
        lv_arc_set_rotation(r, 270);
        lv_arc_set_bg_angles(r, 0, 360);
        lv_obj_set_style_arc_color(r, lv_color_hex(KBX_COL_BRAND), LV_PART_INDICATOR);
        *ring = r;
    }
    return s;
}

static void ring_progress(lv_obj_t *ring, int permille)
{
    if (!ring) return;
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    if (lv_arc_get_value(ring) == permille) return;
    lv_obj_set_style_arc_opa(ring, permille > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_arc_set_value(ring, permille);
}

/* The user code as large as its column allows. */
static void fit_code(const char *code)
{
    static const struct { const lv_font_t *font; uint8_t space; } FACE[] = {
        { &lv_font_montserrat_28, 2 }, { &lv_font_montserrat_28, 0 }, { &lv_font_montserrat_20, 1 },
    };
    size_t i = 0;
    for (; i < sizeof(FACE) / sizeof(FACE[0]) - 1; i++) {
        lv_point_t sz;
        lv_text_get_size(&sz, code, FACE[i].font, FACE[i].space, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (sz.x <= kbx_display_profile()->code_w) break;
    }
    lv_obj_set_style_text_font(s_pair_code, FACE[i].font, 0);
    lv_obj_set_style_text_letter_space(s_pair_code, FACE[i].space, 0);
    lv_label_set_text(s_pair_code, code);
}

static void build_pairing(lv_obj_t *scr)
{
    const kbx_display_profile_t *p = kbx_display_profile();
    s_pair_card = make_ring_sheet(scr, &s_pair_ring);
    /* Title, QR, code, address and actions under each other; a wide panel puts
     * the QR beside them, and the column takes the whole sheet without one. */
    lv_obj_t *row = kbx_box(s_pair_card);
    lv_obj_set_size(row, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, p->margin, 0);
    if (p->sheet_split) s_pair_qr = lv_qrcode_create(row);
    lv_obj_t *col = kbx_column(row, p->sheet_w);
    s_pair_col = col;

    /* connected badge: tinted circle with a brand check (R-9 language) */
    s_pair_badge = kbx_box(col);
    const int badge = p->btn_h * 9 / 5;
    lv_obj_set_size(s_pair_badge, badge, badge);
    lv_obj_set_style_radius(s_pair_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pair_badge, lv_color_hex(KBX_COL_TINT), 0);
    lv_obj_set_style_bg_opa(s_pair_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pair_badge, lv_color_hex(KBX_COL_TINT_LINE), 0);
    lv_obj_set_style_border_width(s_pair_badge, 1, 0);
    s_pair_success = lv_label_create(s_pair_badge);
    lv_obj_remove_style_all(s_pair_success);
    lv_obj_set_style_text_font(s_pair_success, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_pair_success, lv_color_hex(KBX_COL_BRAND), 0);
    lv_label_set_text(s_pair_success, LV_SYMBOL_OK);
    lv_obj_center(s_pair_success);

    s_pair_title = kbx_text_block(col, I18N_FONT_18, KBX_COL_TEXT_HI, p->sheet_w);

    /* QR with a white quiet zone, radius 12 (mockup R-8). */
    if (!p->sheet_split) s_pair_qr = lv_qrcode_create(col);
    lv_qrcode_set_size(s_pair_qr, p->qr_d - 16);
    /* The 1-bit flush inverts luminance (dark ground = paper). Swap the QR
     * colours so the panel shows dark modules on a light quiet zone, the
     * polarity every phone camera reads. */
    const lv_color_t paper = lv_color_hex(KBX_COL_BG), white = lv_color_white();
    const lv_color_t qr_dark = p->mono ? white : paper, qr_light = p->mono ? paper : white;
    lv_qrcode_set_dark_color(s_pair_qr, qr_dark);
    lv_qrcode_set_light_color(s_pair_qr, qr_light);
    lv_obj_set_style_pad_all(s_pair_qr, 8, 0);
    lv_obj_set_style_radius(s_pair_qr, 12, 0);
    lv_obj_set_style_bg_color(s_pair_qr, qr_light, 0);
    lv_obj_set_style_bg_opa(s_pair_qr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_pair_qr, 0, 0);

    s_pair_code = kbx_label(col, I18N_FONT_16, KBX_COL_TEXT_HI);
    lv_obj_set_style_text_font(s_pair_code, &lv_font_montserrat_28, 0);

    s_pair_url = kbx_label(col, I18N_FONT_16, KBX_COL_TEXT_LO);
    lv_obj_set_style_text_font(s_pair_url, &lv_font_montserrat_16, 0);
    lv_obj_set_width(s_pair_url, p->sheet_w);
    lv_label_set_long_mode(s_pair_url, LV_LABEL_LONG_MODE_DOTS);

    s_pair_hint = kbx_text_block(col, I18N_FONT_16, KBX_COL_TEXT_MID, p->sheet_w);
    lv_obj_set_style_margin_bottom(s_pair_hint, p->gap, 0);

    s_pair_forget = kbx_button(col, KBX_BTN_PRIMARY, p->btn_w, on_pair_forget,
                               &s_pair_forget_label);
    s_pair_disconnect = kbx_button(col, KBX_BTN_TEXT, p->btn_w, on_pair_disconnect,
                                   &s_pair_disconnect_label);
    i18n_style_label(s_pair_disconnect_label, I18N_FONT_14);
    lv_obj_set_style_text_color(s_pair_disconnect_label, lv_color_hex(KBX_COL_TEXT_LO), 0);
    s_pair_close = kbx_button(col, KBX_BTN_TEXT, LV_MIN(p->btn_w * 4 / 5, p->code_w), on_pair_close,
                              &s_pair_close_label);
}

static void build_updates(lv_obj_t *scr)
{
    const kbx_display_profile_t *p = kbx_display_profile();
    s_update_card = make_ring_sheet(scr, &s_update_ring);
    lv_obj_t *col = kbx_column(s_update_card, LV_PCT(100));

    s_update_icon = lv_label_create(col);
    lv_obj_remove_style_all(s_update_icon);
    lv_obj_set_style_text_font(s_update_icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_update_icon, lv_color_hex(KBX_COL_BRAND), 0);
    lv_label_set_text(s_update_icon, LV_SYMBOL_DOWNLOAD);

    extern const lv_font_t kbx_num_56;
    s_update_pct = kbx_label(col, I18N_FONT_16, KBX_COL_TEXT_HI);
    lv_obj_set_style_text_font(s_update_pct, &kbx_num_56, 0);
    lv_obj_set_style_margin_ver(s_update_pct, p->gap, 0);

    s_update_title = kbx_text_block(col, I18N_FONT_18, KBX_COL_TEXT_HI, p->sheet_w);
    s_update_version = kbx_label(col, I18N_FONT_16, KBX_COL_TEXT_LO);
    lv_obj_set_style_text_font(s_update_version, &lv_font_montserrat_16, 0);
    s_update_status = kbx_text_block(col, I18N_FONT_16, KBX_COL_TEXT_LO, p->sheet_w);

    s_update_action = kbx_button(col, KBX_BTN_PRIMARY, p->btn_w, on_update_action,
                                 &s_update_action_label);
    lv_obj_set_style_margin_top(s_update_action, p->gap, 0);
    s_update_close = kbx_button(col, KBX_BTN_TEXT, p->btn_w * 4 / 5, on_update_close,
                                &s_update_close_label);
}

/* Feed popup card: an opaque sheet like the others (no recomposed orb); a tap
 * anywhere on it dismisses it. */
static void build_feed(lv_obj_t *scr)
{
    s_feed_card = kbx_sheet(scr);
    lv_obj_add_event_cb(s_feed_card, on_feed_dismiss, LV_EVENT_CLICKED, NULL);
    const kbx_display_profile_t *p = kbx_display_profile();
    lv_obj_t *col = kbx_column(s_feed_card, LV_PCT(100));

    s_feed_icon = lv_label_create(col);
    lv_obj_remove_style_all(s_feed_icon);
    lv_obj_set_style_text_font(s_feed_icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_feed_icon, lv_color_hex(KBX_COL_BRAND), 0);
    lv_label_set_text(s_feed_icon, LV_SYMBOL_BELL);

    s_feed_subject = kbx_text_block(col, I18N_FONT_18, KBX_COL_TEXT_HI, p->sheet_w);
    lv_label_set_long_mode(s_feed_subject, LV_LABEL_LONG_MODE_DOTS);

    s_feed_count = kbx_label(col, I18N_FONT_16, KBX_COL_TEXT_LO);
    lv_obj_set_style_text_font(s_feed_count, &lv_font_montserrat_16, 0);

    s_feed_close = kbx_button(col, KBX_BTN_TEXT, p->btn_w * 4 / 5, on_feed_dismiss, &s_feed_close_label);
}

static const char *feed_symbol(const char *kind)
{
    if (!strcmp(kind, "household")) return LV_SYMBOL_HOME;
    if (!strcmp(kind, "homelab")) return LV_SYMBOL_DRIVE;
    if (!strcmp(kind, "paperwork")) return LV_SYMBOL_FILE;
    if (!strcmp(kind, "agents")) return LV_SYMBOL_CHARGE;
    if (!strcmp(kind, "system")) return LV_SYMBOL_WARNING;
    return LV_SYMBOL_BELL;
}

/* Takes a new popup, shows it when nothing else holds the screen, closes it
 * after FEED_POPUP_SHOW_MS or when a conversation or another sheet starts. */
static void feed_tick(int64_t now)
{
    if (feed_popup_take(&s_feed_seq, &s_feed)) s_feed_pending = true;
    const bool talking = !net_ws_wake_checking() &&
        (net_ws_conversation_active() || net_ws_talk_active() || net_ws_request_active());
    const bool covered = s_progress > 0 || s_pair_open || s_update_open || ui_lan_pair_is_visible();
    if (s_feed_open && (talking || covered || now >= s_feed_until)) s_feed_open = false;
    /* A newer item replaces the one on screen. */
    if (s_feed_pending && !talking && !covered) {
        s_feed_pending = false;
        lv_label_set_text(s_feed_icon, feed_symbol(s_feed.kind));
        i18n_style_label(s_feed_subject, I18N_FONT_18);
        /* as high as the subject, at most four lines (the rest ends in "...") */
        const lv_font_t *face = i18n_font(I18N_FONT_18);
        lv_point_t sz;
        lv_text_get_size(&sz, s_feed.subject, face, 0, 4, kbx_display_profile()->sheet_w, LV_TEXT_FLAG_NONE);
        lv_obj_set_height(s_feed_subject, LV_MIN(sz.y, 4 * (lv_font_get_line_height(face) + 4)));
        lv_label_set_text(s_feed_subject, s_feed.subject);
        char more[16] = "";
        if (s_feed.count > 1) snprintf(more, sizeof(more), "+%u", s_feed.count - 1);
        lv_label_set_text(s_feed_count, more);
        kbx_set_hidden(s_feed_count, more[0] == '\0');
        i18n_style_label(s_feed_close_label, I18N_FONT_16);
        lv_label_set_text(s_feed_close_label, i18n_str(I18N_UI2_CLOSE));
        lv_obj_move_foreground(s_feed_card);
        s_feed_open = true;
        s_feed_until = now + (int64_t)FEED_POPUP_SHOW_MS * 1000;
        /* A short soft chime at the box volume; muted boxes stay silent. */
        if (!audio_is_muted() && !audio_is_speaking()) audio_cue_play(AUDIO_CUE_LISTEN_END);
    }
    kbx_set_hidden(s_feed_card, !s_feed_open);
}

/* Sheet position from progress (0=closed, 1000=open). The backdrop stays
 * deliberately FULLY OPAQUE (not gradual) once the sheet is visible: a
 * semi-transparent full-screen layer would force LVGL to recompose the orb
 * every frame -> stutter. Opaque uses LVGL's cover check so only the sheet
 * region is redrawn. */
static void panel_apply(int progress)
{
    int yoff = CLOSED_YOFF + progress * (OPEN_YOFF - CLOSED_YOFF) / 1000;
    lv_obj_align(s_panel, LV_ALIGN_TOP_MID, 0, yoff);
    kbx_set_hidden(s_backdrop, progress <= 0);
    kbx_set_hidden(s_panel, progress <= 0);
}

int ui_panel_progress(void)
{
    return s_progress;
}

/* "https://login.kombify.io/activate" -> "login.kombify.io/activate" */
static const char *short_url(const char *url)
{
    const char *p = strstr(url, "://");
    return p ? p + 3 : url;
}

static void update_tick(void)
{
    kbx_set_hidden(s_update_card, !s_update_open);
    if (!s_update_open) {
        s_update_was_open = false;
        return;
    }
    fw_ota_update_status_t update;
    fw_ota_get_update_status(&update);
    bool changed = !s_update_was_open || s_update_locale_epoch != i18n_epoch() ||
        update.state != s_update_drawn.state ||
        update.progress_percent != s_update_drawn.progress_percent ||
        strcmp(update.version, s_update_drawn.version) != 0;
    s_update_was_open = true;
    if (!changed) return;

    lv_obj_move_foreground(s_update_card);
    i18n_style_label(s_update_title, I18N_FONT_18);
    i18n_style_label(s_update_status, I18N_FONT_16);
    i18n_style_label(s_update_action_label, I18N_FONT_16);
    i18n_style_label(s_update_close_label, I18N_FONT_16);
    bool installing = update.state == FW_OTA_UPDATE_INSTALLING || update.state == FW_OTA_UPDATE_REBOOTING;
    bool working = installing || update.state == FW_OTA_UPDATE_CHECKING;
    i18n_id_t message = update.state == FW_OTA_UPDATE_CURRENT ? I18N_UPDATE_CURRENT :
        update.state == FW_OTA_UPDATE_AVAILABLE ? I18N_UPDATE_AVAILABLE :
        update.state == FW_OTA_UPDATE_ERROR ? I18N_UPDATE_ERROR :
        installing ? I18N_UPDATE_INSTALLING : I18N_UPDATE_CHECKING;

    /* R-10 while installing: ring + large percentage + "keep plugged in",
     * no buttons (no cancel after the slot write begins). Otherwise the
     * icon, status, version and the next action. */
    kbx_set_hidden(s_update_pct, !installing);
    ring_progress(s_update_ring, installing ? (int)update.progress_percent * 10 : 0);
    if (installing) {
        char pct[12];
        snprintf(pct, sizeof(pct), "%u %%", (unsigned)update.progress_percent);
        lv_label_set_text(s_update_pct, pct);
        lv_label_set_text(s_update_status, i18n_str(I18N_UI2_KEEP_PLUGGED));
        kbx_set_hidden(s_update_status, false);
    } else {
        kbx_set_hidden(s_update_status, true);
    }
    lv_label_set_text(s_update_title, i18n_str(message));
    lv_obj_set_style_base_dir(s_update_pct, LV_BASE_DIR_LTR, 0);
    lv_obj_set_style_base_dir(s_update_version, LV_BASE_DIR_LTR, 0);
    lv_label_set_text(s_update_version, update.version);
    kbx_set_hidden(s_update_version, update.version[0] == '\0');

    kbx_set_hidden(s_update_action, installing);
    kbx_set_hidden(s_update_close, installing);
    lv_label_set_text(s_update_action_label, i18n_str(
        update.state == FW_OTA_UPDATE_AVAILABLE ? I18N_UPDATE_INSTALL :
        update.state == FW_OTA_UPDATE_CURRENT ? I18N_CLOUD_DONE : I18N_UPDATE_CHECK));
    kbx_button_set_kind(s_update_action, s_update_action_label,
        update.state == FW_OTA_UPDATE_AVAILABLE ? KBX_BTN_PRIMARY : KBX_BTN_TINT);
    lv_label_set_text(s_update_close_label, i18n_str(I18N_UI2_CLOSE));
    if (working) lv_obj_add_state(s_update_action, LV_STATE_DISABLED);
    else lv_obj_remove_state(s_update_action, LV_STATE_DISABLED);
    if (installing) lv_obj_add_state(s_update_close, LV_STATE_DISABLED);
    else lv_obj_remove_state(s_update_close, LV_STATE_DISABLED);
    s_update_drawn = update;
    s_update_locale_epoch = i18n_epoch();
}

static void pairing_tick(int64_t now)
{
    if (s_pair_open && s_pair_success_until && now >= s_pair_success_until) {
        s_pair_open = false;
        s_panel_open = false;
        s_pair_success_until = 0;
    }
    kbx_set_hidden(s_pair_card, !s_pair_open);

    bool have_code = s_pair_status.pairing && s_pair_status.user_code[0];
    /* countdown of expires_in from when this code first appeared */
    if (have_code && strcmp(s_pair_code_for, s_pair_status.user_code)) {
        strlcpy(s_pair_code_for, s_pair_status.user_code, sizeof(s_pair_code_for));
        s_pair_code_since = now;
    }
    if (s_pair_open && have_code && s_pair_status.expires_in > 0) {
        int64_t left = (int64_t)s_pair_status.expires_in * 1000000 - (now - s_pair_code_since);
        ring_progress(s_pair_ring, (int)(left * 1000 / ((int64_t)s_pair_status.expires_in * 1000000)));
    } else {
        ring_progress(s_pair_ring, 0);
    }

    bool pair_changed = !s_pair_was_open || s_pair_drawn_paired != s_pair_status.paired ||
        s_pair_drawn_pairing != s_pair_status.pairing ||
        s_pair_drawn_manage != s_pair_manage ||
        strcmp(s_pair_drawn_code, s_pair_status.user_code) != 0 ||
        strcmp(s_pair_drawn_error, s_pair_status.error_code) != 0 ||
        s_pair_locale_epoch != i18n_epoch();
    if (s_pair_open && pair_changed) {
        /* Reapplying styles/text every 80 ms forced a full QSPI redraw even
         * when a phone approval was merely pending. */
        if (!s_pair_was_open) lv_obj_move_foreground(s_pair_card);
        i18n_style_label(s_pair_title, I18N_FONT_18);
        i18n_style_label(s_pair_hint, I18N_FONT_16);
        i18n_style_label(s_pair_forget_label, I18N_FONT_16);
        i18n_style_label(s_pair_disconnect_label, I18N_FONT_14);
        i18n_style_label(s_pair_close_label, I18N_FONT_16);
        bool paired = s_pair_status.paired;
        bool manage = paired && s_pair_manage;

        lv_label_set_text(s_pair_title, i18n_str(paired ? I18N_CLOUD_CONNECTED : I18N_CLOUD_PAIR));
        lv_label_set_text(s_pair_forget_label, i18n_str(paired ? I18N_CLOUD_DONE : I18N_CLOUD_PAIR));
        lv_label_set_text(s_pair_disconnect_label, i18n_str(I18N_CLOUD_FORGET));
        lv_label_set_text(s_pair_close_label, i18n_str(I18N_UI2_CANCEL));
        lv_obj_set_style_base_dir(s_pair_code, LV_BASE_DIR_LTR, 0);
        lv_obj_set_style_base_dir(s_pair_url, LV_BASE_DIR_LTR, 0);
        i18n_id_t hint = paired ? I18N_CLOUD_READY :
            have_code ? I18N_CLOUD_SCAN : s_pair_status.pairing ? I18N_STATUS_CONNECTING : I18N_CLOUD_RETRY;
        lv_label_set_text(s_pair_hint, i18n_str(hint));

        kbx_set_hidden(s_pair_qr, !have_code);
        kbx_set_hidden(s_pair_code, !have_code);
        const kbx_display_profile_t *p = kbx_display_profile();
        const bool code_only = p->compact && !p->sheet_split;
        const int text_w = have_code ? p->code_w : p->sheet_w;
        lv_obj_set_width(s_pair_col, text_w);
        lv_obj_set_width(s_pair_title, text_w);
        lv_obj_set_width(s_pair_url, text_w);
        kbx_set_hidden(s_pair_title, have_code && code_only);
        kbx_set_hidden(s_pair_url, !have_code || code_only);
        kbx_set_hidden(s_pair_badge, !paired || (manage && p->compact));
        kbx_set_hidden(s_pair_hint, have_code);
        kbx_set_hidden(s_pair_forget, s_pair_status.pairing);
        kbx_set_hidden(s_pair_disconnect, !manage);
        kbx_set_hidden(s_pair_close, paired);

        if (have_code) {
            /* R-8: title, QR, code, URL, Cancel */
            fit_code(s_pair_status.user_code);
            lv_label_set_text(s_pair_url, short_url(s_pair_status.verification_uri[0] ?
                s_pair_status.verification_uri : s_pair_status.verification_uri_complete));
            const char *url = s_pair_status.verification_uri_complete;
            if (strcmp(s_pair_url_drawn, url) != 0) {
                strlcpy(s_pair_url_drawn, url, sizeof(s_pair_url_drawn));
                lv_qrcode_update(s_pair_qr, url, strlen(url));
            }
        } else if (paired) {
            /* badge, "Connected", hint, then Done / Disconnect */
            kbx_button_set_kind(s_pair_forget, s_pair_forget_label, KBX_BTN_PRIMARY);
        } else {
            /* waiting for a code, or failed: title, hint, retry, cancel */
            kbx_button_set_kind(s_pair_forget, s_pair_forget_label, KBX_BTN_PRIMARY);
        }
        if (!have_code) s_pair_url_drawn[0] = '\0';
        if (paired && !s_pair_drawn_paired && !s_pair_manage) {
            s_pair_success_until = now + 3000000;
        }
        s_pair_drawn_paired = s_pair_status.paired;
        s_pair_drawn_pairing = s_pair_status.pairing;
        s_pair_drawn_manage = s_pair_manage;
        strlcpy(s_pair_drawn_code, s_pair_status.user_code, sizeof(s_pair_drawn_code));
        strlcpy(s_pair_drawn_error, s_pair_status.error_code, sizeof(s_pair_drawn_error));
        s_pair_locale_epoch = i18n_epoch();
    }
    s_pair_was_open = s_pair_open;
}

/* Panel drag 30 ms; idle 80 ms. Constant flag toggling invalidates LVGL. */
static void overlays_timer_cb(lv_timer_t *t)
{
    int64_t now = esp_timer_get_time();
    bool busy = s_drag_active || (s_progress != (s_panel_open ? 1000 : 0));
    lv_timer_set_period(t, busy ? 30 : 80);
    cloud_auth_get_status(&s_pair_status);
    update_tick();
    pairing_tick(now);
    feed_tick(now);

    /* Speech needs the voice screen; an untouched sheet makes room for it. */
    static bool s_was_talking;
    const bool talking = net_ws_talk_active() && !net_ws_wake_checking();
    if (s_panel_open && !s_drag_active &&
        ((talking && !s_was_talking) ||
         (s_progress >= 1000 && lv_display_get_inactive_time(NULL) > SETTINGS_IDLE_MS))) {
        s_panel_open = false;
    }
    s_was_talking = talking;

    /* Panel motion: finger-follow or soft easing toward the target. */
    if (s_drag_active) {
        s_progress = s_drag_progress;
    } else {
        int target = s_panel_open ? 1000 : 0;
        if (s_progress != target) {
            int step = (target - s_progress) / 4;
            if (step == 0) step = (target > s_progress) ? 1 : -1;
            s_progress += step;
            if ((step > 0 && s_progress > target) || (step < 0 && s_progress < target)) {
                s_progress = target;
            }
        }
    }
    if (s_progress != s_prev_progress) {
        if (s_prev_progress <= 0 && s_progress > 0) {
            lv_display_trigger_activity(NULL);
            ui_settings_open(s_panel);
        } else if (s_progress <= 0) {
            ui_settings_close();
        }
        panel_apply(s_progress);
        s_prev_progress = s_progress;
    }
    if (s_progress >= 1000) ui_settings_tick();
    s_list_scrolls = kbx_list_scrolls();
}

void ui_overlays_build(lv_display_t *disp)
{
    lv_obj_t *scr = lv_screen_active();
    build_panel(scr);
    build_pairing(scr);
    build_updates(scr);
    build_feed(scr);
    ui_lan_pair_build(scr);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_indev_read);
    lv_indev_set_display(indev, disp);

    lv_timer_create(overlays_timer_cb, 80, NULL);
}

void ui_overlays_transient(ui_transient_t *out)
{
    int64_t now = esp_timer_get_time();
    bool closed = s_progress == 0 && !s_pair_open && !s_update_open;
    memset(out, 0, sizeof(*out));
    out->lock = now < s_lockhint_until;
    out->lock_remaining = s_lock_remaining;
    out->volume = closed && now < s_volhint_until;
    out->wake = closed && now < s_wakehint_until;
    out->info = closed && !out->volume && now < s_info_until;
    out->info_id = s_denied_id;
}

/* ----------------------------------------------------- notify hooks (touch) */

void ui_notify_tap(void) {}

void ui_notify_talk_denied(i18n_id_t reason)
{
    s_denied_id = reason;
    s_info_until = esp_timer_get_time() + INFO_US;
}

void ui_notify_longpress(void)
{
    ui_notify_talk_denied(I18N_NOT_READY);
}

void ui_notify_swipe(int dir)
{
    (void)dir;   /* touch.c already changed volume; just display it */
    s_wakehint_until = 0;   /* the latest hint owns the pill */
    s_volhint_until = esp_timer_get_time() + VOLHINT_US;
}

void ui_notify_wake_phrase(void)
{
    s_volhint_until = 0;    /* the latest hint owns the pill */
    s_wakehint_until = esp_timer_get_time() + WAKEHINT_US;
}

void ui_notify_settings(bool open)
{
    s_panel_open = open;   /* timer eases toward the target */
    if (!open) {
        s_feed_open = false;
        s_pair_open = false;
        fw_ota_update_status_t status;
        fw_ota_get_update_status(&status);
        if (status.state != FW_OTA_UPDATE_INSTALLING && status.state != FW_OTA_UPDATE_REBOOTING) {
            s_update_open = false;
        }
    }
}

void ui_notify_panel_drag(int progress)
{
    s_drag_progress = progress;
    s_drag_active = true;
}

void ui_notify_panel_drag_end(bool open)
{
    s_drag_active = false;
    s_drag_end_us = esp_timer_get_time();  /* backdrop-click grace */
    s_panel_open = open;   /* timer snaps from the current position */
}

void ui_notify_lock_tap(int remaining)
{
    s_lock_remaining = remaining;
    s_lockhint_until = esp_timer_get_time() + LOCKHINT_US;
}

bool ui_settings_is_open(void)
{
    return s_panel_open || s_pair_open || s_update_open || s_feed_open;
}

bool ui_settings_flick_closes(int y0)
{
    if (s_pair_open || s_update_open || s_feed_open || !s_panel_open) return true;
    return !s_list_scrolls || y0 >= kbx_display_profile()->h - kbx_display_profile()->edge_h;
}

bool ui_feed_popup_dismiss(void)
{
    if (!s_feed_open) return false;
    s_feed_open = false;   /* the timer hides the card */
    return true;
}

void ui_overlays_log_status(void)
{
    ESP_LOGI("kbx_display", "overlays: settings=%d pairing=%d updates=%d panel=%d feed=%d",
             s_panel_open, s_pair_open, s_update_open, s_progress, (int)s_feed_open);
}

void ui_notify_updates(void)
{
    s_pair_open = false;
    s_panel_open = false;
    s_update_open = true;
}

bool ui_pairing_is_open(void)
{
    return s_pair_open;
}

void ui_notify_pairing_close(void)
{
    s_pair_open = false;
    s_panel_open = false;
}

void ui_notify_cloud_pairing(void)
{
    s_pair_manage = false;
    s_pair_success_until = 0;
    s_pair_open = true;
    s_panel_open = false;
}
