/*
 * The C6 AMOLED's part of the host preview (see preview.c, which includes this
 * file when it is built with KBX_PREVIEW_C6): the device state its scene
 * (firmware-c6-amoled/main/c6_ui.c) reads, and the frames it is driven through.
 * A frame that shows what an S3 board shows too has the same name.
 */
#pragma once

#include "bsp/esp-bsp.h"
#include "c6_audio.h"
#include "c6_power.h"
#include "c6_ui.h"
#include "c6_voice.h"
#include "c6_wake.h"
#include "i18n.h"

static const char *const LOCALES[] = { "en", "de", "es", "fr", "zh-Hans", "ar" };

static lv_display_t *s_display;
static c6_voice_state_t s_voice;
static kbx_voice_error_kind_t s_error;
static const char *s_error_code = "";
static cloud_auth_status_t s_cloud;
static char s_caption[256];
static bool s_from_agent, s_companion, s_wifi = true;
static uint32_t s_seq;
static int s_volume = 64, s_level;
static unsigned s_followups = 3;
static c6_wake_phrase_t s_phrase = C6_WAKE_HEY_JARVIS;   /* c6_wake.c DEFAULT_PHRASE */

lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg) { (void)cfg; return s_display; }

/* AXP2101: a battery is present, does not charge and is at 82 %. */
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *out, size_t n, uint8_t *in, size_t m, int ms)
{
    (void)d; (void)n; (void)m; (void)ms;
    *in = out[0] == 0x00 ? 0x08 : out[0] == 0xA4 ? 82 : 0;
    return ESP_OK;
}

int c6_audio_volume(void) { return s_volume; }
void c6_audio_set_volume(int volume) { s_volume = volume; }
uint8_t c6_audio_level(void) { return (uint8_t)s_level; }
esp_err_t c6_power_off(void) { return ESP_OK; }

c6_voice_state_t c6_voice_state(void) { return s_voice; }
bool c6_voice_wake_checking(void) { return false; }
bool c6_voice_companion(void) { return s_companion; }
void c6_voice_tap(void) {}
void c6_voice_error(char *out, size_t capacity) { snprintf(out, capacity, "%s", s_error_code); }
kbx_voice_error_kind_t c6_voice_error_kind(void) { return s_error; }
esp_err_t c6_voice_set_max_followups(unsigned n) { s_followups = n; return ESP_OK; }
unsigned c6_voice_max_followups(void) { return s_followups; }
bool c6_voice_caption(char *out, size_t capacity, bool *from_agent, uint32_t *seq)
{
    snprintf(out, capacity, "%s", s_caption);
    *from_agent = s_from_agent;
    *seq = s_seq;
    return s_caption[0] != '\0';
}

void c6_wake_set_phrase(c6_wake_phrase_t phrase) { s_phrase = phrase; }
c6_wake_phrase_t c6_wake_phrase(void) { return s_phrase; }
bool c6_wake_listening(void) { return s_phrase != C6_WAKE_OFF; }
const char *c6_wake_phrase_name(c6_wake_phrase_t phrase)
{
    static const char *const name[] = { "Kombify", "Hey Kombify", "Hey Kubi", "Hey Jarvis" };
    return phrase >= 0 && phrase < C6_WAKE_COUNT ? name[phrase] : NULL;
}

void cloud_auth_get_status(cloud_auth_status_t *out) { *out = s_cloud; }
esp_err_t cloud_auth_start_pairing(void) { s_cloud.pairing = true; s_cloud.error_code[0] = '\0'; return ESP_OK; }
esp_err_t cloud_auth_forget(void) { return ESP_OK; }
bool net_wifi_is_connected(char *ip, size_t n) { if (ip) snprintf(ip, n, "%s", s_wifi ? "192.168.178.42" : ""); return s_wifi; }
const char *net_wifi_ssid(void) { return s_wifi ? "FRITZ!Box 7590 Wohnzimmer" : ""; }

static void board_start(lv_display_t *d)
{
    s_display = d;
    s_cloud.paired = true;
    (void)c6_ui_start();
}

static void say(c6_voice_state_t state, bool from_agent, const char *text)
{
    s_voice = state;
    s_from_agent = from_agent;
    snprintf(s_caption, sizeof(s_caption), "%s", text);
    s_seq++;
}

static void fail(kbx_voice_error_kind_t kind, const char *code)
{
    s_error = kind;
    s_error_code = code;
    s_voice = C6_VOICE_ERROR;
}

/* The visible label with this text on the uppermost sheet that has one. */
static lv_obj_t *find_label(lv_obj_t *o, const char *text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return o;
    for (uint32_t i = lv_obj_get_child_count(o); i-- > 0;) {
        lv_obj_t *l = find_label(lv_obj_get_child(o, i), text);
        if (l) return l;
    }
    return NULL;
}

/* A label keeps Arabic in its joined forms, so this compares labels. */
static lv_obj_t *label_of(const char *frame, i18n_id_t name)
{
    lv_obj_t *want = lv_label_create(lv_layer_top());
    lv_label_set_text(want, i18n_str(name));
    lv_obj_t *l = find_label(lv_screen_active(), lv_label_get_text(want));
    lv_obj_delete(want);
    if (!l) fault(frame, "no such text", i18n_str(name));
    return l;
}

static void press_button(const char *frame, i18n_id_t name)
{
    lv_obj_t *l = label_of(frame, name);
    if (l) lv_obj_send_event(lv_obj_get_parent(l), LV_EVENT_CLICKED, NULL);
}

/* Back to the start screen; a turn that begins closes the settings. */
static void reset_state(void)
{
    lv_display_trigger_activity(NULL);
    s_wifi = true;
    s_companion = false;
    s_level = 0;
    s_volume = 64;
    s_followups = 3;
    s_phrase = C6_WAKE_HEY_JARVIS;
    s_error = KBX_VOICE_ERR_NONE;
    s_error_code = "";
    memset(&s_cloud, 0, sizeof(s_cloud));
    s_cloud.paired = true;
    say(C6_VOICE_LISTENING, false, "");
    run_ms(200);
    s_voice = C6_VOICE_IDLE;
    run_ms(3000);                /* also the paired sheet closes by then */
}

static void frames(const char *dir, const char *loc)
{
    char n[64];
    i18n_set_locale_tag(loc);
#define SHOT(id) do { snprintf(n, sizeof(n), "%s-%s", loc, id); dump(dir, n); } while (0)

    reset_state(); SHOT("R-01-idle");

    reset_state(); s_level = 60; say(C6_VOICE_LISTENING, false, "Dim the living room to thirty");
    run_ms(700); SHOT("R-03-listening");

    reset_state(); say(C6_VOICE_THINKING, false, "Dim the living room to thirty percent");
    run_ms(700); SHOT("R-04-thinking");

    reset_state(); s_level = 35;
    say(C6_VOICE_SPEAKING, true, "Done. The living room is at 30 %. I also closed the blinds in the kitchen "
                                 "and the hallway because the sun is setting.");
    run_ms(700); SHOT("R-05-speaking");

    reset_state(); s_level = 35; say(C6_VOICE_SPEAKING, true, answer());
    run_ms(700); SHOT("R-05b-speaking-own-language");

    reset_state(); s_level = 35; say(C6_VOICE_SPEAKING, true, RARE_ANSWER);
    run_ms(700); SHOT("R-05c-speaking-rare-character");

    /* What the pill says besides the wake phrase and the frames above. */
    reset_state(); s_phrase = C6_WAKE_OFF; run_ms(100); SHOT("R-01b-idle-tap");
    s_cloud.paired = false; run_ms(100); SHOT("R-01c-idle-no-account");
    s_wifi = false; run_ms(100); SHOT("R-01d-idle-no-wifi");
    reset_state(); s_phrase = C6_WAKE_HEY_KOMBIFY; run_ms(100); SHOT("R-01e-idle-longest-phrase");
    reset_state(); s_voice = C6_VOICE_CONNECTING; run_ms(500); SHOT("R-02-connecting");
    reset_state(); s_companion = true; s_voice = C6_VOICE_THINKING; run_ms(500); SHOT("R-04b-companion");

    reset_state(); s_cloud.paired = false; s_cloud.pairing = true;
    snprintf(s_cloud.user_code, sizeof(s_cloud.user_code), "WDJB-MJHT");
    snprintf(s_cloud.verification_uri_complete, sizeof(s_cloud.verification_uri_complete),
             "https://login.kombify.io/activate?user_code=WDJB-MJHT");
    c6_ui_show_pairing(); run_ms(400); SHOT("R-08-pairing");
    s_cloud.pairing = false; s_cloud.paired = true; run_ms(400); SHOT("R-08b-paired");

    /* A code that ran out, and the sign-in started again from that screen. */
    reset_state(); s_cloud.paired = false; c6_ui_show_pairing(); run_ms(400);
    s_cloud.pairing = false; snprintf(s_cloud.error_code, sizeof(s_cloud.error_code), "expired_token");
    run_ms(400); SHOT("R-08c-pair-retry");
    press_button("R-08c-pair-retry", I18N_UI2_RETRY);
    run_ms(400); SHOT("R-08d-pair-again");

    reset_state(); fail(KBX_VOICE_ERR_SERVICE, "speechkit_unavailable"); run_ms(500); SHOT("R-11-error");
    reset_state(); fail(KBX_VOICE_ERR_CONSENT, "voice_consent_required"); run_ms(500); SHOT("R-11b-error-consent");
    reset_state(); fail(KBX_VOICE_ERR_RIGHT, "permission_denied"); run_ms(500); SHOT("R-11d-error-right");
    reset_state(); fail(KBX_VOICE_ERR_EXPIRED, "auth_expired"); run_ms(500); SHOT("R-11e-error-expired");
    reset_state(); fail(KBX_VOICE_ERR_OFFLINE, "wifi_down"); run_ms(500); SHOT("R-11i-error-offline");
    reset_state(); fail(KBX_VOICE_ERR_SIGNIN, "signed_out"); run_ms(500); SHOT("R-11j-error-signin");
    reset_state(); fail(KBX_VOICE_ERR_UNKNOWN, "no_speech"); run_ms(500); SHOT("R-11k-error-no-speech");
    reset_state(); say(C6_VOICE_SPEAKING, true, "The living room is at 30 %."); run_ms(300);
    fail(KBX_VOICE_ERR_REPLY, "audio_downstream_failed"); run_ms(500); SHOT("R-11g-error-reply");
    reset_state(); fail(KBX_VOICE_ERR_UNKNOWN, "bad_frame"); run_ms(500); SHOT("R-11h-error-unknown");

    /* The list from its first to its last row, then every page behind a row. */
    reset_state(); c6_ui_show_settings(); run_ms(300); SHOT("S-01-settings");
    scroll_to(500); SHOT("S-02-settings-middle");
    scroll_to(1000); SHOT("S-03-settings-end");
    static const struct { uint32_t row; const char *frame; } PAGE[] = {
        { 2, "S-04-wake-word" }, { 3, "S-07-followups" }, { 4, "S-09-language" },
        { 5, "S-10-design" }, { 6, "S-11-wifi" }, { 7, "S-14-account" },
    };
    c6_ui_show_settings();
    for (size_t i = 0; i < sizeof(PAGE) / sizeof(PAGE[0]); i++) {
        tap(kbx_list_at(PAGE[i].row)); SHOT(PAGE[i].frame);
        page_back();
    }
    c6_ui_show_settings_at("confirm"); run_ms(300); SHOT("S-15-power-off");
    press_button("S-15-power-off", I18N_POWER_OFF); run_ms(300); SHOT("S-16-powering-off");
    /* A Box is off after this text; the preview goes on without it. */
    lv_obj_t *off = label_of("S-16-powering-off", I18N_POWERING_OFF);
    if (off) lv_obj_delete(off);

    /* Everything off: the values in their other state. */
    reset_state(); s_phrase = C6_WAKE_OFF; s_wifi = false; s_cloud.paired = false; s_followups = 0; s_volume = 100;
    c6_ui_show_settings(); run_ms(300); SHOT("S-12-all-off");
    scroll_to(1000); SHOT("S-13-all-off-end");
    reset_state();
#undef SHOT
}
