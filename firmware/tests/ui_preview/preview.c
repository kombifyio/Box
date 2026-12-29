/*
 * Host preview of the Box UI 2 (parity check against the device rendering).
 *
 * Compiles the real UI sources (the whole of components/kbx_ui, i18n, fonts,
 * rosette) against LVGL with the device's render settings and drives them
 * through the mockup frames with stubbed device state.
 *
 *   preview <out-dir|-> <locale|all> <panel>     (see build.sh)
 *
 * <panel> is any size plus letters for what the panel is: r round, t touch,
 * m 1-bit reflective, h room display, w watch design; "360x360rt" is the
 * 1.85C, "400x300mh" the RLCD 4.2. Built with KBX_PREVIEW_C6 it is the C6
 * AMOLED instead ("368x448tw"), which has its own scene and device state
 * (preview_c6.h) and shares everything else. One PPM per frame goes to <out-dir>
 * (RGB565 -> RGB888 with the round mask, or the 1-bit panel's own dither);
 * "-" writes none.
 *
 * Every frame is also checked: a text or a bordered control outside the
 * visible area, wider than its control, or on top of another text is printed
 * as a "layout" line and makes the run fail. A text that ends in "..." is
 * printed as "cut" and does not.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/misc/lv_text_private.h"

#include "cloud_auth.h"
#include "display_design.h"
#include "display_profile.h"
#include "i18n.h"
#include "net_wifi.h"
#include "../../components/kbx_ui/ui_list.h"
#ifndef KBX_PREVIEW_C6
#include "audio.h"
#include "battery.h"
#include "box_status.h"
#include "env_sensor.h"
#include "fw_ota.h"
#include "lan_pair.h"
#include "net_ws.h"
#include "touch.h"
#include "ui.h"
#include "device_config.h"
#include "feed_popup.h"
#include "wakeword.h"
#endif

/* ------------------------------------------------------------ fake state */

static int64_t g_now_us = 1000000;
static kbx_panel_t g_panel;
static bool g_watch;

int64_t esp_timer_get_time(void) { return g_now_us; }

/* 2026-12-23 09:41 in Berlin (compat.h): the frames of two runs compare equal. */
time_t kbx_preview_time(time_t *t) { const time_t now = 1798015260; if (t) *t = now; return now; }

void kbx_design_init(kbx_design_t board_default) { (void)board_default; }
kbx_design_t kbx_design(void) { return g_watch ? KBX_DESIGN_WATCH : KBX_DESIGN_CLASSIC; }
kbx_design_t kbx_design_stored(void) { return kbx_design(); }
esp_err_t kbx_design_set(kbx_design_t d) { (void)d; return ESP_OK; }
bool kbx_design_restart_needed(void) { return false; }
const char *kbx_design_id(kbx_design_t design) { return design == KBX_DESIGN_WATCH ? "watch" : "classic"; }

#ifndef KBX_PREVIEW_C6
static uint32_t g_mic, g_spk, g_volume = 64;
static bool g_muted, g_speaking, g_ready = true, g_wifi = true, g_conversation;
static kbx_host_state_t g_host = KBX_HOST_IDLE;
static int64_t g_host_since;
static cloud_auth_status_t g_cloud;
static fw_ota_update_status_t g_ota;
static bool g_has_error;
static kbx_voice_error_t g_error;
static int64_t g_error_at;
static char g_caption[256];
static net_ws_caption_kind_t g_caption_kind;
static bool g_caption_final;
static uint32_t g_caption_seq;
static lan_pair_status_t g_lan;
static feed_popup_t g_feed;
static bool g_feed_new;

/* The room display boards have a battery and a climate sensor. No route switch in progress, no agent audio pending. */
int battery_percent(void) { return g_panel.home ? 82 : -1; }
bool env_sensor_get(float *t, float *rh) { *t = 21.4f; *rh = 46; return g_panel.home; }
kbx_panel_t kbx_panel(void) { return g_panel; }
bool audio_play_agent_idle(void) { return true; }
bool net_ws_route_switch_active(void) { return false; }

bool audio_is_speaking(void) { return g_speaking; }
bool audio_is_muted(void) { return g_muted; }
uint32_t audio_mic_level(void) { return g_mic; }
uint32_t audio_speaker_level(void) { return g_spk; }
uint32_t audio_volume(void) { return g_volume; }
bool audio_speaker_ready(void) { return true; }
uint32_t audio_set_volume(uint32_t v) { g_volume = v; return v; }
void audio_set_local_mute(bool m) { g_muted = m; }
bool audio_local_mute(void) { return g_muted; }
static int g_cue = AUDIO_CUE_STYLE_BELL + 1;
bool audio_cues_enabled(void) { return g_cue != 0; }
void audio_cues_set_enabled(bool on) { g_cue = on ? 1 : 0; }
audio_cue_style_t audio_cue_style(void) { return (audio_cue_style_t)(g_cue ? g_cue - 1 : 0); }
const char *audio_cue_style_id(audio_cue_style_t s) { static const char *const id[] = { "0", "1", "2", "3" }; return id[s]; }
esp_err_t audio_cue_set_style_id(const char *id) { g_cue = id[0] - '0' + 1; return ESP_OK; }
static void backlight(uint8_t percent) { (void)percent; }

kbx_host_state_t box_status_get(uint32_t *age_ms)
{
    if (age_ms) *age_ms = (uint32_t)((g_now_us - g_host_since) / 1000);
    return g_host;
}

void cloud_auth_get_status(cloud_auth_status_t *out) { *out = g_cloud; }
esp_err_t cloud_auth_start_pairing(void) { return ESP_OK; }
esp_err_t cloud_auth_forget(void) { return ESP_OK; }

void lan_pair_get_status(lan_pair_status_t *out) { *out = g_lan; }

void fw_ota_get_update_status(fw_ota_update_status_t *out) { *out = g_ota; }
bool fw_ota_is_busy(void) { return false; }
esp_err_t fw_ota_check_update(void) { return ESP_OK; }
esp_err_t fw_ota_install_update(void) { return ESP_OK; }

bool net_wifi_is_connected(char *ip, size_t n) { if (ip) snprintf(ip, n, "%s", g_wifi ? "192.168.178.42" : ""); return g_wifi; }
const char *net_wifi_ssid(void) { return "FRITZ!Box 7590 Wohnzimmer"; }
bool net_wifi_is_enabled(void) { return g_wifi; }
esp_err_t net_wifi_set_enabled(bool e) { g_wifi = e; return ESP_OK; }

bool net_ws_is_connected(void) { return g_ready; }
bool net_ws_ready_for_talk(void) { return g_ready; }
bool net_ws_talk_active(void) { return g_host == KBX_HOST_LISTENING; }
static net_ws_voice_t g_voice;
const char *net_ws_voice_id(net_ws_voice_t v) { static const char *const id[] = { "0", "1", "2" }; return id[v]; }
net_ws_voice_t net_ws_voice(void) { return g_voice; }
esp_err_t net_ws_set_voice_id(const char *id) { g_voice = (net_ws_voice_t)(id[0] - '0'); return ESP_OK; }
static unsigned g_followups = 3;
static bool g_keep = true;
esp_err_t net_ws_set_max_followups(unsigned n) { g_followups = n; return ESP_OK; }
unsigned net_ws_max_followups(void) { return g_followups; }
esp_err_t net_ws_set_conversation_default(bool on) { g_keep = on; return ESP_OK; }
bool net_ws_conversation_default(void) { return g_keep; }
bool net_ws_talk_connecting(void) { return false; }
bool net_ws_tool_activity(char *name, size_t capacity)
{
    if (name && capacity) name[0] = '\0';
    return false;
}
bool net_ws_conversation_active(void) { return g_conversation; }
bool net_ws_wake_checking(void) { return false; }
bool net_ws_request_active(void) { return false; }
void audio_cue_play(audio_cue_t cue) { (void)cue; }
bool feed_popup_take(uint32_t *seen, feed_popup_t *out)
{
    (void)seen;
    if (!g_feed_new) return false;
    g_feed_new = false;
    *out = g_feed;
    return true;
}
void net_ws_talk_cancel(void) {}
bool net_ws_tls_busy(void) { return false; }
esp_err_t net_ws_use_cloud(void) { return ESP_OK; }
esp_err_t net_ws_set_agent_enabled(bool e) { (void)e; return ESP_OK; }
bool net_ws_last_error(kbx_voice_error_t *out, uint32_t *age_ms)
{
    *out = g_error;
    if (age_ms) *age_ms = (uint32_t)((g_now_us - g_error_at) / 1000);
    return g_has_error;
}
bool net_ws_caption(char *out, size_t cap, net_ws_caption_kind_t *kind, bool *final, uint32_t *seq)
{
    snprintf(out, cap, "%s", g_caption);
    if (kind) *kind = g_caption_kind;
    if (final) *final = g_caption_final;
    if (seq) *seq = g_caption_seq;
    return g_caption[0] != '\0';
}

void touch_get_point(int *x, int *y, bool *p) { *x = 0; *y = 0; *p = false; }
bool touch_point_on_orb(int x, int y) { (void)x; (void)y; return false; }
void touch_set_locked(bool l) { (void)l; }

static bool g_wake;
void wakeword_get_status(wakeword_status_t *st) { memset(st, 0, sizeof(*st)); st->enabled = g_wake; st->ready = g_wake; }
esp_err_t wakeword_set_enabled(bool e) { g_wake = e; return ESP_OK; }
int wakeword_phrase_count(void) { return 4; }
const char *wakeword_phrase_text(int i) { static const char *t[] = { "Kombify", "Hey Kombify", "Hey Kubi", "Hey Jarvis" }; return t[i & 3]; }
int wakeword_get_phrase(void) { return 3; }
void wakeword_get_sensitivity(wakeword_sensitivity_t *s) { memset(s, 0, sizeof(*s)); }
esp_err_t wakeword_set_sensitivity(int s) { (void)s; return ESP_OK; }
esp_err_t wakeword_set_phrase(int i) { (void)i; return ESP_OK; }
void device_config_note_local_change(void) {}
void device_config_reset(void) {}
#endif

/* ---------------------------------------------------------------- render */

#define W ((int)g_panel.w)
#define H ((int)g_panel.h)
static uint16_t *s_fb, *s_buf1, *s_buf2;
static int s_faults;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *src = (const uint16_t *)px;
    int w = a->x2 - a->x1 + 1;
    for (int y = a->y1; y <= a->y2; y++) {
        memcpy(&s_fb[y * W + a->x1], src, (size_t)w * 2);
        src += w;
    }
    lv_display_flush_ready(d);
}

/* ---------------------------------------------------------------- checks */

typedef struct { int x1, y1, x2, y2; char text[40]; } ink_t;
static ink_t s_ink[64];
static int s_inks;

static void fault(const char *frame, const char *what, const char *text)
{
    char id[40];
    size_t n = 0;
    for (; text[n] && n < sizeof(id) - 1; n++) id[n] = text[n] == '\n' ? ' ' : text[n];
    id[n] = '\0';
    const bool cut = !strcmp(what, "cut");
    printf("%s %s %s: %s \"%s\"\n", cut ? "cut   " : "layout", kbx_display_profile()->id, frame, cut ? "ends in ..." : what, id);
    if (!cut) s_faults++;
}

/* Inside what the eye sees: the circle of a round panel, else the panel. */
static bool visible(int x1, int y1, int x2, int y2)
{
    if (!g_panel.round) return x1 >= 1 && y1 >= 1 && x2 <= W - 1 && y2 <= H - 1;
    const int r = LV_MIN(W, H) / 2 - 2;
    const int xs[2] = { x1 - W / 2, x2 - W / 2 }, ys[2] = { y1 - H / 2, y2 - H / 2 };
    for (int i = 0; i < 4; i++) {
        if (xs[i & 1] * xs[i & 1] + ys[i >> 1] * ys[i >> 1] > r * r) return false;
    }
    return true;
}

/* An opaque layer above the object hides it. */
static bool covered(int layer, const lv_area_t *a)
{
    lv_obj_t *scr = lv_screen_active();
    for (int i = layer + 1; i < (int)lv_obj_get_child_count(scr); i++) {
        lv_obj_t *c = lv_obj_get_child(scr, i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_style_bg_opa(c, 0) != LV_OPA_COVER) continue;
        lv_area_t b;
        lv_obj_get_coords(c, &b);
        if (b.x1 <= a->x1 && b.y1 <= a->y1 && b.x2 >= a->x2 && b.y2 >= a->y2) return true;
    }
    return false;
}

/* Not meant to be read: faded at the edge of a round face, or scrolled partly
 * out of a list. */
static bool passing(lv_obj_t *o)
{
    if (lv_obj_get_style_opa_recursive(o, LV_PART_MAIN) < LV_OPA_50) return true;
    lv_area_t a, b;
    lv_obj_get_coords(o, &a);
    for (lv_obj_t *up = lv_obj_get_parent(o); up; up = lv_obj_get_parent(up)) {
        if (!lv_obj_has_flag(up, LV_OBJ_FLAG_SCROLLABLE)) continue;
        lv_obj_get_coords(up, &b);
        if (a.y1 < b.y1 || a.y2 > b.y2) return true;
    }
    return false;
}

static void check_label(lv_obj_t *o, const char *frame)
{
    if (passing(o)) return;
    const char *text = lv_label_get_text(o);
    const lv_font_t *font = lv_obj_get_style_text_font(o, 0);
    const int lh = lv_font_get_line_height(font), top = lh / 6, bottom = lh * 5 / 6;
    lv_area_t box, clip = { -9999, -9999, 9999, 9999 };
    lv_obj_get_content_coords(o, &box);
    /* LVGL clips a child to every parent; a cut glyph is a fault. */
    for (lv_obj_t *up = lv_obj_get_parent(o); up; up = lv_obj_get_parent(up)) {
        lv_area_t a;
        lv_obj_get_coords(up, &a);
        clip.x1 = LV_MAX(clip.x1, a.x1); clip.x2 = LV_MIN(clip.x2, a.x2);
        clip.y1 = LV_MAX(clip.y1, a.y1); clip.y2 = LV_MIN(clip.y2, a.y2);
    }
    ink_t all = { 9999, 9999, -9999, -9999, "" };
    bool out = false, over = false;
    uint32_t byte = 0;
    for (uint32_t i = 0; text[byte]; i++) {
        const uint32_t ch = lv_text_encoded_next(text, &byte);
        if (ch <= ' ') continue;
        lv_point_t p;
        lv_label_get_letter_pos(o, i, &p);
        /* Of a letter read from the right LVGL names the right edge. */
        const bool rtl = (ch >= 0x590 && ch <= 0x8FF) || (ch >= 0xFB1D && ch <= 0xFEFC);
        const int w = (int)lv_font_get_glyph_width(font, ch, 0);
        const int x1 = box.x1 + p.x - (rtl ? w : 0), x2 = x1 + w;
        const int y1 = box.y1 + p.y + top, y2 = box.y1 + p.y + bottom;
        if (y1 > box.y2) break;                 /* the label itself ends here */
        out |= !visible(x1, y1, x2, y2);
        over |= x1 < clip.x1 || x2 > clip.x2 + 1 || y1 < clip.y1 || y2 > clip.y2 + 1;
        all.x1 = LV_MIN(all.x1, x1); all.x2 = LV_MAX(all.x2, x2);
        all.y1 = LV_MIN(all.y1, y1); all.y2 = LV_MAX(all.y2, y2);
    }
    if (all.x2 < 0) return;
    if (out) fault(frame, "text outside the panel", text);
    if (over) fault(frame, "text cut off by its container", text);
    const size_t n = strlen(text);
    if (lv_label_get_long_mode(o) == LV_LABEL_LONG_MODE_DOTS && n > 3 && !strcmp(text + n - 3, "...")) fault(frame, "cut", text);
    snprintf(all.text, sizeof(all.text), "%s", text);
    for (int i = 0; i < s_inks; i++) {
        const ink_t *b = &s_ink[i];
        if (all.x1 < b->x2 && b->x1 < all.x2 && all.y1 < b->y2 && b->y1 < all.y2) {
            char both[96];
            snprintf(both, sizeof(both), "%.18s | %.18s", b->text, all.text);
            fault(frame, "texts on top of each other", both);
        }
    }
    if (s_inks < (int)(sizeof(s_ink) / sizeof(s_ink[0]))) s_ink[s_inks++] = all;
}

static void check_tree(lv_obj_t *o, int layer, const char *frame)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    if (covered(layer, &a)) return;
    if (lv_obj_check_type(o, &lv_label_class)) {
        check_label(o, frame);
    } else if (lv_obj_get_style_border_width(o, 0) > 0 && lv_obj_get_style_border_side(o, 0) == LV_BORDER_SIDE_FULL) {
        const int r = LV_MIN(lv_obj_get_style_radius(o, 0), lv_area_get_height(&a) / 2) * 3 / 10;
        if (!visible(a.x1 + r, a.y1 + r, a.x2 + 1 - r, a.y2 + 1 - r)) fault(frame, "control outside the panel", "");
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) check_tree(lv_obj_get_child(o, i), layer, frame);
}

static void check(const char *frame)
{
    lv_obj_t *scr = lv_screen_active();
    s_inks = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(scr); i++) check_tree(lv_obj_get_child(scr, i), (int)i, frame);
}

static uint32_t tick_cb(void) { return (uint32_t)(g_now_us / 1000); }

static void run_ms(int ms)
{
    for (int t = 0; t < ms; t += 5) {
        g_now_us += 5000;
        lv_timer_handler();
    }
}

static void dump(const char *dir, const char *name)
{
    lv_obj_invalidate(lv_screen_active());
    lv_anim_refr_now();
    lv_display_refr_timer(NULL);
    check(name);
    if (!strcmp(dir, "-")) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    unsigned char *line = malloc((size_t)W * 3);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint16_t c = s_fb[y * W + x];
            unsigned char rgb[3] = {
                (unsigned char)(((c >> 11) & 31) * 255 / 31),
                (unsigned char)(((c >> 5) & 63) * 255 / 63),
                (unsigned char)((c & 31) * 255 / 31),
            };
            if (g_panel.mono) {
                /* display_rlcd.c rlcd_flush: luma against the ordered dither */
                static const unsigned char order[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
                const unsigned luma = ((c >> 8 & 0xF8) * 77 + (c >> 3 & 0xFC) * 150 + (c << 3 & 0xF8) * 29) >> 8;
                const bool ink = luma > order[y & 3][x & 3] * 16u + 8u;
                rgb[0] = ink ? 0x22 : 0xC9; rgb[1] = ink ? 0x24 : 0xCD; rgb[2] = ink ? 0x26 : 0xC4;
            }
            float dx = x + 0.5f - W / 2.0f, dy = y + 0.5f - H / 2.0f;
            if (g_panel.round && dx * dx + dy * dy > (W / 2.0f) * (W / 2.0f)) {
                rgb[0] = 0x07; rgb[1] = 0x09; rgb[2] = 0x0D;
            }
            memcpy(line + x * 3, rgb, 3);
        }
        fwrite(line, 3, (size_t)W, f);
    }
    free(line);
    fclose(f);
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    fprintf(stderr, "frame %-22s lvgl pool used %u%% (max %u B, free %u B)\n", name,
            (unsigned)mon.used_pct, (unsigned)mon.max_used, (unsigned)mon.free_size);
}

static void tap(lv_obj_t *row)
{
    lv_obj_set_style_opa(row, LV_OPA_COVER, 0);   /* also one that is not scrolled into view */
    lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
    run_ms(200);
}

/* A tap on the head of the open settings page. */
static void page_back(void)
{
    lv_obj_send_event(lv_obj_get_child(lv_obj_get_parent(lv_obj_get_parent(kbx_list_at(0))), 0), LV_EVENT_CLICKED, NULL);
    run_ms(200);
}

static void scroll_to(int permille)
{
    lv_obj_t *list = lv_obj_get_parent(kbx_list_at(0));
    lv_obj_scroll_to_y(list, (lv_obj_get_scroll_top(list) + lv_obj_get_scroll_bottom(list)) * permille / 1000, LV_ANIM_OFF);
    run_ms(100);
}

/* An answer in the language of the screen. */
static const char *answer(void)
{
    switch (i18n_locale()) {
    case I18N_LOCALE_DE: return "Erledigt. Im Wohnzimmer sind es jetzt 21 °C, die Rollläden in der Küche sind zu.";
    case I18N_LOCALE_ES: return "Listo. ¿Quieres que también apague la luz del baño?";
    case I18N_LOCALE_FR: return "C’est fait. Voulez-vous que j’éteigne aussi la lumière de l’entrée ?";
    case I18N_LOCALE_ZH_HANS: return "客厅的灯已经调到百分之三十。";
    case I18N_LOCALE_AR: return "تم. هل تريد أن أطفئ ضوء المطبخ أيضًا؟";
    default: return "Done. It’s 21 °C in the living room – the blinds are closed.";
    }
}

/* An answer with a character no face has (U+20BB7): the orb stays in front of it. */
#define RARE_ANSWER "离这里最近的是𠮷野家。"

#ifdef KBX_PREVIEW_C6
#include "preview_c6.h"
#else
static const char *const LOCALES[] = { "en", "de", "es", "fr", "zh-Hans", "ar" };

static void board_start(lv_display_t *d)
{
    if (g_panel.touch) (void)ui_backlight_init(backlight);
    ui_scene_build(d);
}

static void reset_state(void)
{
    ui_notify_settings(false);
    g_mic = g_spk = 0;
    g_muted = g_speaking = g_conversation = false;
    g_ready = g_wifi = true;
    g_host = KBX_HOST_IDLE;
    g_host_since = g_now_us - 60000000;
    g_has_error = false;
    memset(&g_cloud, 0, sizeof(g_cloud));
    g_cloud.paired = true;
    memset(&g_ota, 0, sizeof(g_ota));
    memset(&g_lan, 0, sizeof(g_lan));
    g_wake = !g_panel.touch;
    g_caption[0] = '\0';
    run_ms(1200);
}

static void host(kbx_host_state_t s) { g_host = s; g_host_since = g_now_us; }

static void caption(net_ws_caption_kind_t k, bool final, const char *t)
{
    snprintf(g_caption, sizeof(g_caption), "%s", t);
    g_caption_kind = k;
    g_caption_final = final;
    g_caption_seq++;
}

static void error(kbx_voice_error_kind_t kind, int http, const char *code)
{
    memset(&g_error, 0, sizeof(g_error));
    g_error.kind = kind;
    g_error.http_status = http;
    snprintf(g_error.code, sizeof(g_error.code), "%s", code);
    g_error_at = g_now_us;
    g_has_error = true;
    host(KBX_HOST_ERROR);
}

/* The row of the open settings page with this name. */
static void tap_row(i18n_id_t name)
{
    /* A label keeps Arabic in its joined forms, so labels are compared. */
    lv_obj_t *want = lv_label_create(lv_layer_top());
    lv_label_set_text(want, i18n_str(name));
    for (uint32_t i = 0; i < kbx_list_count(); i++) {
        lv_obj_t *row = kbx_list_at(i);
        if (strcmp(lv_label_get_text(lv_obj_get_child(row, 0)), lv_label_get_text(want))) continue;
        lv_obj_delete(want);
        tap(row);
        return;
    }
    lv_obj_delete(want);
    fault(i18n_str(name), "no such row", "");
}

static void frames(const char *dir, const char *loc)
{
    char n[64];
    i18n_set_locale_tag(loc);
#define SHOT(id) do { snprintf(n, sizeof(n), "%s-%s", loc, id); dump(dir, n); } while (0)

    reset_state(); run_ms(400); SHOT("R-01-idle");

    reset_state(); host(KBX_HOST_LISTENING); g_mic = 60;
    caption(NET_WS_CAPTION_INPUT, false, "Dim the living room to thirty");
    run_ms(700); SHOT("R-03-listening");

    reset_state(); host(KBX_HOST_THINKING);
    caption(NET_WS_CAPTION_INPUT, true, "Dim the living room to thirty percent");
    run_ms(700); SHOT("R-04-thinking");

    reset_state(); host(KBX_HOST_SPEAKING); g_spk = 35; g_speaking = true;
    caption(NET_WS_CAPTION_OUTPUT, false,
            "Done. The living room is at 30 %. I also closed the blinds in the kitchen "
            "and the hallway because the sun is setting.");
    run_ms(700); SHOT("R-05-speaking");

    reset_state(); host(KBX_HOST_SPEAKING); g_spk = 35; g_speaking = true;
    caption(NET_WS_CAPTION_OUTPUT, false, answer());
    run_ms(700); SHOT("R-05b-speaking-own-language");

    reset_state(); host(KBX_HOST_SPEAKING); g_spk = 35; g_speaking = true;
    caption(NET_WS_CAPTION_OUTPUT, false, RARE_ANSWER);
    run_ms(700); SHOT("R-05c-speaking-rare-character");

    reset_state(); g_conversation = true; host(KBX_HOST_LISTENING); g_mic = 20;
    run_ms(700); SHOT("R-06-conversation");

    reset_state(); g_muted = true; run_ms(500); SHOT("R-07-muted");

    reset_state(); g_cloud.paired = false; g_cloud.pairing = true;
    snprintf(g_cloud.user_code, sizeof(g_cloud.user_code), "WDJB-MJHT");
    snprintf(g_cloud.verification_uri, sizeof(g_cloud.verification_uri), "https://login.kombify.io/activate");
    snprintf(g_cloud.verification_uri_complete, sizeof(g_cloud.verification_uri_complete),
             "https://login.kombify.io/activate?user_code=WDJB-MJHT");
    g_cloud.expires_in = 900;
    ui_notify_cloud_pairing(); run_ms(400); g_now_us += 200 * 1000000LL; run_ms(200);
    SHOT("R-08-pairing");

    reset_state(); g_cloud.paired = true; ui_notify_cloud_pairing(); run_ms(400);
    SHOT("R-08b-paired");

    reset_state(); g_cloud.paired = false; g_cloud.pairing = false;
    ui_notify_cloud_pairing(); run_ms(400); SHOT("R-08c-pair-retry");

    reset_state(); g_ota.state = FW_OTA_UPDATE_INSTALLING; g_ota.progress_percent = 64;
    snprintf(g_ota.version, sizeof(g_ota.version), "0.78.0");
    ui_notify_updates(); run_ms(400); SHOT("R-10-update");

    reset_state(); g_ota.state = FW_OTA_UPDATE_AVAILABLE;
    snprintf(g_ota.version, sizeof(g_ota.version), "0.78.0");
    ui_notify_updates(); run_ms(400); SHOT("R-10b-update-available");

    reset_state(); error(KBX_VOICE_ERR_SERVICE, 503, "speechkit_unavailable");
    run_ms(500); SHOT("R-11-error");

    reset_state(); error(KBX_VOICE_ERR_CONSENT, 0, "voice_consent_required");
    run_ms(500); SHOT("R-11b-error-consent");

    /* One frame per class of the voice error model that still has a card; the
     * limit class has none (R-11c). */
    /* A limit is never a card (D-2026-12-09-02 rule 2): the frame keeps the
     * listening stage and the turn, with no error line at all. */
    reset_state(); error(KBX_VOICE_ERR_LIMIT, 0, "quota_exhausted");
    run_ms(500); SHOT("R-11c-limit-held-no-card");

    reset_state(); error(KBX_VOICE_ERR_RIGHT, 403, "permission_denied");
    run_ms(500); SHOT("R-11d-error-right");

    reset_state(); error(KBX_VOICE_ERR_EXPIRED, 0, "auth_expired");
    run_ms(500); SHOT("R-11e-error-expired");

    reset_state(); error(KBX_VOICE_ERR_SERVICE, 503, "speechkit_budget_unavailable");
    run_ms(500); SHOT("R-11f-error-budget");

    reset_state(); error(KBX_VOICE_ERR_REPLY, 0, "audio_downstream_failed");
    run_ms(500); SHOT("R-11g-error-reply");

    reset_state(); g_lan.phase = LAN_PAIR_SHOW_CODE; g_lan.seq = 1;
    snprintf(g_lan.code, sizeof(g_lan.code), "482913");
    snprintf(g_lan.server, sizeof(g_lan.server), "homelab.local:8080");
    snprintf(g_lan.instance, sizeof(g_lan.instance), "Homelab");
    run_ms(600); SHOT("R-12-lan-pairing");
    g_lan.phase = LAN_PAIR_FAILED; g_lan.seq = 2; snprintf(g_lan.error, sizeof(g_lan.error), "busy");
    run_ms(600); SHOT("R-12b-lan-failed");
    memset(&g_lan, 0, sizeof(g_lan)); run_ms(400);

    reset_state(); memset(&g_feed, 0, sizeof(g_feed)); g_feed.count = 3; g_feed_new = true;
    snprintf(g_feed.kind, sizeof(g_feed.kind), "household");
    snprintf(g_feed.subject, sizeof(g_feed.subject), "The washing machine is done and the dryer is free again");
    run_ms(400); SHOT("R-13-feed");
    ui_feed_popup_dismiss(); run_ms(400);

    reset_state(); ui_notify_swipe(1); run_ms(300); SHOT("X-volume");

    if (!g_panel.touch) return;                 /* no settings sheet without touch */
    /* The list from its first to its last row, then every page behind a row. */
    reset_state(); g_wake = true; g_wifi = true; ui_notify_settings(true); run_ms(1500); SHOT("S-01-settings");
    scroll_to(500); SHOT("S-02-settings-middle");
    scroll_to(1000); SHOT("S-03-settings-end");
    static const struct { i18n_id_t row; const char *frame; } PAGE[] = {
        { I18N_UI2_WAKEWORD, "S-04-wake-word" }, { I18N_SET_SENSITIVITY, "S-05-sensitivity" },
        { I18N_SET_VOICE, "S-06-voice" }, { I18N_SET_FOLLOWUPS, "S-07-followups" },
        { I18N_SET_SOUNDS, "S-08-sounds" }, { I18N_SET_LANGUAGE, "S-09-language" },
        { I18N_SET_DESIGN, "S-10-design" }, { I18N_SET_WIFI, "S-11-wifi" },
    };
    for (size_t i = 0; i < sizeof(PAGE) / sizeof(PAGE[0]); i++) {
        tap_row(PAGE[i].row); SHOT(PAGE[i].frame);
        page_back();
    }
    ui_notify_settings(false); run_ms(1500);
    /* Everything off: fewer rows, the switches in their other position. */
    g_wake = false; g_muted = true; g_wifi = false; g_cloud.paired = false; g_keep = false; g_followups = 0;
    g_volume = 100;                             /* the knob at the very end */
    ui_notify_settings(true); run_ms(1500); SHOT("S-12-all-off");
    scroll_to(1000); SHOT("S-13-all-off-end");
    g_wifi = true; g_muted = false; g_keep = true; g_followups = 3; g_volume = 64;
    ui_notify_settings(false); run_ms(1500);
#undef SHOT
}
#endif

static bool parse_panel(const char *spec)
{
    int w = 0, h = 0, n = 0;
    if (sscanf(spec, "%dx%d%n", &w, &h, &n) != 2 || w < 200 || h < 200 || w > 1280 || h > 1280) return false;
    g_panel = (kbx_panel_t){ .w = (uint16_t)w, .h = (uint16_t)h };
    for (const char *f = spec + n; *f; f++) {
        if (*f == 'r') g_panel.round = true;
        else if (*f == 't') g_panel.touch = true;
        else if (*f == 'm') g_panel.mono = true;
        else if (*f == 'h') g_panel.home = true;
        else if (*f == 'w') g_watch = true;
        else return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    if (argc < 4 || !parse_panel(argv[3])) {
        fprintf(stderr, "usage: preview <out-dir|-> <locale|all> <WxH[rtmhw]>\n");
        return 2;
    }
    const size_t buf = (size_t)W * 40 * 2;
    s_fb = calloc((size_t)W * H, 2);
    s_buf1 = malloc(buf);
    s_buf2 = malloc(buf);
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, s_buf1, s_buf2, buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush_cb);
    lv_display_delete_refr_timer(d);   /* only dump() draws: the time between two frames is not rendered */

    board_start(d);
    run_ms(500);

    for (size_t i = 0; i < sizeof(LOCALES) / sizeof(LOCALES[0]); i++) {
        if (strcmp(argv[2], "all") && strcmp(argv[2], LOCALES[i])) continue;
        frames(argv[1], LOCALES[i]);
    }
    fprintf(stderr, "panel %-20s %s\n", kbx_display_profile()->id, s_faults ? "layout faults" : "ok");
    return s_faults ? 1 : 0;
}
