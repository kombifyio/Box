/*
 * kombify box - the settings list. See ui_settings.h.
 *
 * One flat list, the daily controls first. A setting with more than two
 * values opens a page with its choices; a chosen one leads back to the list.
 * Every row reads its value from the module that owns it, so the list also
 * follows the account, the console and the keys.
 */
#include "ui_settings.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "nvs.h"

#include "assist_confirmation.h"
#include "audio.h"
#include "cloud_auth.h"
#include "device_config.h"
#include "display_design.h"
#include "fw_ota.h"
#include "i18n.h"
#include "net_wifi.h"
#include "net_ws.h"
#include "ui.h"
#include "ui_list.h"
#include "wakeword.h"
#include "wake_pair.h"

#define NVS_NS       "kbx_ui"
#define NVS_BRIGHT   "bright_v1"
#define BRIGHT_MIN   10          /* percent: still readable in a dark room */
#define BRIGHT_START 85

/* Rows of the list. One with choices names its page too. */
enum {
    ROW_VOLUME, ROW_BRIGHT, ROW_MIC, ROW_LOCK,
    ROW_WAKE_ENABLED, ROW_WAKE, ROW_AGENT_WAKE, ROW_SENS, ROW_VOICE, ROW_LISTEN, ROW_FOLLOW, ROW_CONFIRM, ROW_SOUND,
    ROW_LANG, ROW_DESIGN,
    ROW_WIFI, ROW_ACCOUNT, ROW_UPDATE,
    ROW_COUNT,
    ROW_WIFI_ON = ROW_COUNT, ROW_NET, ROW_IP,
    ROW_CHOICE = 32,             /* + index of the choice */
};
#define PAGE_MAIN ROW_COUNT

static const struct { uint8_t row, kind; uint8_t name; } MAIN[] = {
    { ROW_VOLUME,  KBX_ROW_SLIDER, I18N_VOLUME },
    { ROW_BRIGHT,  KBX_ROW_SLIDER, I18N_SET_BRIGHTNESS },
    { ROW_MIC,     KBX_ROW_SWITCH, I18N_SET_MICROPHONE },
    { ROW_LOCK,    KBX_ROW_SWITCH, I18N_SET_CHILD_LOCK },
    { ROW_WAKE_ENABLED, KBX_ROW_SWITCH, I18N_SET_WAKE_ENABLED },
    { ROW_WAKE,    KBX_ROW_VALUE,  I18N_UI2_WAKEWORD },
    { ROW_AGENT_WAKE, KBX_ROW_VALUE, I18N_SET_AGENT_WAKE },
    { ROW_CONFIRM, KBX_ROW_VALUE,  I18N_SET_CONFIRM },
    { ROW_SENS,    KBX_ROW_VALUE,  I18N_SET_SENSITIVITY },
    { ROW_VOICE,   KBX_ROW_VALUE,  I18N_SET_VOICE },
    { ROW_LISTEN,  KBX_ROW_SWITCH, I18N_SET_KEEP_LISTENING },
    { ROW_FOLLOW,  KBX_ROW_VALUE,  I18N_SET_FOLLOWUPS },
    { ROW_SOUND,   KBX_ROW_VALUE,  I18N_SET_SOUNDS },
    { ROW_LANG,    KBX_ROW_VALUE,  I18N_SET_LANGUAGE },
    { ROW_DESIGN,  KBX_ROW_VALUE,  I18N_SET_DESIGN },
    { ROW_WIFI,    KBX_ROW_VALUE,  I18N_SET_WIFI },
    { ROW_ACCOUNT, KBX_ROW_VALUE,  I18N_SET_ACCOUNT },
    { ROW_UPDATE,  KBX_ROW_VALUE,  I18N_UPDATE_TITLE },
};
_Static_assert(I18N__COUNT <= 256, "MAIN keeps names in a byte");

static const i18n_locale_t LOCALES[] = {
    I18N_LOCALE_EN, I18N_LOCALE_DE, I18N_LOCALE_ES, I18N_LOCALE_FR, I18N_LOCALE_ZH_HANS, I18N_LOCALE_AR,
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static lv_obj_t *s_sheet;
static int s_page = PAGE_MAIN;
static int s_main_y;                 /* where the list was left for a page */
static uint32_t s_epoch;
static ui_backlight_fn s_backlight;
static uint8_t s_bright = BRIGHT_START;

/* ------------------------------------------------------- slow setters
 *
 * These setters commit to flash, which must not happen in an LVGL event. A
 * short task stores them; until it is done the list shows the wanted value.
 * Several quick taps on one row end in its last value. */
static atomic_uchar s_want[ROW_COUNT];
static atomic_uint s_open;           /* rows whose wanted value is not stored yet */
static atomic_int s_row_now = -1;     /* the row being stored */
static atomic_bool s_storing;

static void store_one(int row, int v)
{
    switch (row) {
    case ROW_BRIGHT: {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, NVS_BRIGHT, (uint8_t)v);
            nvs_commit(h);
            nvs_close(h);
        }
        return;                      /* this device's own, not in the account */
    }
    case ROW_VOICE: (void)net_ws_set_voice_id(net_ws_voice_id((net_ws_voice_t)v)); break;
    case ROW_LISTEN: (void)net_ws_set_conversation_default(v != 0); break;
    case ROW_FOLLOW: (void)net_ws_set_max_followups((unsigned)v); break;
    case ROW_AGENT_WAKE: (void)pair_set_secondary(v - 1); return;  /* sync is part of the setter */
    case ROW_CONFIRM: if (kbx_confirmation_set(v) != ESP_OK) return; break;
    case ROW_SOUND:
        audio_cues_set_enabled(v != 0);
        if (v) (void)audio_cue_set_style_id(audio_cue_style_id((audio_cue_style_t)(v - 1)));
        break;
    case ROW_LANG: (void)i18n_set_locale_tag(i18n_locale_tag(LOCALES[v])); break;
    case ROW_DESIGN: (void)kbx_design_set((kbx_design_t)v); break;
    default: return;
    }
    device_config_note_local_change();
}

static void store_task(void *arg)
{
    (void)arg;
    for (;;) {
        const unsigned open = atomic_load(&s_open);
        if (!open) {
            atomic_store(&s_storing, false);
            /* A tap between the two lines started no task of its own. */
            if (!atomic_load(&s_open) || atomic_exchange(&s_storing, true)) break;
            continue;
        }
        const int row = __builtin_ctz(open);
        atomic_store(&s_row_now, row);
        atomic_fetch_and(&s_open, ~(1U << row));   /* a newer value sets it again */
        store_one(row, atomic_load(&s_want[row]));
        atomic_store(&s_row_now, -1);
    }
    vTaskDeleteWithCaps(NULL);
}

static void store(int row, int v)
{
    atomic_store(&s_want[row], (uint8_t)v);
    atomic_fetch_or(&s_open, 1U << row);
    if (atomic_exchange(&s_storing, true)) return;
    if (xTaskCreatePinnedToCoreWithCaps(store_task, "kbx_set", 4096, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        atomic_store(&s_open, 0U);   /* the rows fall back to the stored values */
        atomic_store(&s_storing, false);
        ESP_LOGW("kbx_ui", "setting not stored: no memory for the task");
    }
}

/* ---------------------------------------------------------------- values */

/* Switch position, percent or index of the active choice. */
static int value_of(int row)
{
    if ((atomic_load(&s_open) & (1U << row)) || atomic_load(&s_row_now) == row) return atomic_load(&s_want[row]);
    switch (row) {
    case ROW_VOLUME: return (int)audio_volume();
    case ROW_BRIGHT: return s_bright;
    case ROW_MIC: return !audio_local_mute();
    case ROW_WAKE_ENABLED: {
        wakeword_status_t st;
        wakeword_get_status(&st);
        return st.enabled;
    }
    case ROW_WAKE: return pair_primary() + 1;
    case ROW_AGENT_WAKE: return pair_secondary() + 1;
    case ROW_SENS: {
        wakeword_sensitivity_t s;
        wakeword_get_sensitivity(&s);
        return s.sensitivity + 2;
    }
    case ROW_VOICE: return net_ws_voice();
    case ROW_LISTEN: return net_ws_conversation_default();
    case ROW_FOLLOW: return (int)net_ws_max_followups();
    case ROW_CONFIRM: return kbx_confirmation_get();
    case ROW_SOUND: return audio_cues_enabled() ? (int)audio_cue_style() + 1 : 0;
    case ROW_LANG:
        for (int i = 0; i < COUNT(LOCALES); i++) if (LOCALES[i] == i18n_locale()) return i;
        return 0;
    case ROW_DESIGN: return kbx_design_stored();
    default: return 0;
    }
}

static int choices(int row)
{
    switch (row) {
    case ROW_AGENT_WAKE:
    case ROW_WAKE: return wakeword_phrase_count() + 1;
    case ROW_SENS: return 5;
    case ROW_VOICE: return NET_WS_VOICE_COUNT;
    case ROW_FOLLOW: return 4;
    case ROW_CONFIRM: return KBX_CONFIRM_COUNT;
    case ROW_SOUND: return AUDIO_CUE_STYLE_COUNT + 1;
    case ROW_LANG: return COUNT(LOCALES);
    case ROW_DESIGN: return 2;
    default: return 0;
    }
}

static const char *choice_name(int row, int i, char *buf, size_t cap)
{
    static const uint8_t SENS[] = { I18N_SENS_LOWEST, I18N_SENS_LOW, I18N_SENS_NORMAL, I18N_SENS_HIGH, I18N_SENS_HIGHEST };
    static const uint8_t VOICE[] = { I18N_VOICE_AUTO, I18N_VOICE_FEMALE, I18N_VOICE_MALE };
    static const uint8_t SOUND[] = { I18N_SET_OFF, I18N_SOUND_CHIME, I18N_SOUND_POP, I18N_SOUND_GLASS, I18N_SOUND_BELL };
    _Static_assert(COUNT(SOUND) == AUDIO_CUE_STYLE_COUNT + 1, "a name for every sound");
    _Static_assert(COUNT(VOICE) == NET_WS_VOICE_COUNT, "a name for every voice");
    switch (row) {
    case ROW_CONFIRM: return kbx_confirmation_name(i);
    case ROW_AGENT_WAKE:
    case ROW_WAKE: return i ? wakeword_phrase_text(i - 1) : i18n_str(I18N_SET_OFF);
    case ROW_SENS: return i18n_str((i18n_id_t)SENS[i]);
    case ROW_VOICE: return i18n_str((i18n_id_t)VOICE[i]);
    case ROW_SOUND: return i18n_str((i18n_id_t)SOUND[i]);
    case ROW_LANG: return i18n_language_name(LOCALES[i]);
    case ROW_DESIGN: return i18n_str(i ? I18N_DESIGN_WATCH : I18N_DESIGN_CLASSIC);
    default:
        if (!i) return i18n_str(I18N_SET_OFF);
        snprintf(buf, cap, "%d", i);
        return buf;
    }
}

static const char *text_of(int row, char *buf, size_t cap)
{
    switch (row) {
    case ROW_WIFI:
        if (!net_wifi_is_enabled()) return i18n_str(I18N_SET_OFF);
        return net_wifi_is_connected(NULL, 0) ? net_wifi_ssid() : i18n_str(I18N_STATUS_CONNECTING);
    case ROW_NET: return net_wifi_is_connected(NULL, 0) ? net_wifi_ssid() : "-";
    case ROW_IP: return net_wifi_is_connected(buf, cap) ? buf : "-";
    case ROW_ACCOUNT: {
        static cloud_auth_status_t st;
        cloud_auth_get_status(&st);
        return i18n_str(st.paired ? I18N_CLOUD_CONNECTED : I18N_ACCOUNT_CONNECT);
    }
    case ROW_UPDATE: {
        fw_ota_update_status_t st;
        fw_ota_get_update_status(&st);
        if (st.state == FW_OTA_UPDATE_AVAILABLE) snprintf(buf, cap, LV_SYMBOL_DOWNLOAD " %s", st.version);
        else snprintf(buf, cap, "%s", esp_app_get_description()->version);
        return buf;
    }
    default: return choice_name(row, value_of(row), buf, cap);
    }
}

static void refresh(void)
{
    const int active = s_page == PAGE_MAIN ? 0 : value_of(s_page);
    for (uint32_t i = 0; i < kbx_list_count(); i++) {
        lv_obj_t *row = kbx_list_at(i);
        const int id = kbx_list_id(row);
        char buf[48];
        if (id >= ROW_CHOICE) kbx_list_set(row, id - ROW_CHOICE == active, NULL);
        else if (id == ROW_WIFI_ON) kbx_list_set(row, net_wifi_is_enabled(), NULL);
        else if (id == ROW_WIFI || id == ROW_ACCOUNT || id == ROW_UPDATE || id == ROW_NET || id == ROW_IP ||
                 choices(id)) kbx_list_set(row, 0, text_of(id, buf, sizeof(buf)));
        else if (id >= 0) kbx_list_set(row, value_of(id), NULL);
        if (id == ROW_SENS) kbx_list_show(row, value_of(ROW_WAKE_ENABLED) != 0);
        if (id == ROW_AGENT_WAKE) kbx_list_show(row, pair_available());
    }
}

/* ----------------------------------------------------------------- pages */

static void on_row(int id, int value, bool done);

static void show(int page, int y)
{
    char buf[48];
    s_page = page;
    s_epoch = i18n_epoch();
    const char *title = NULL;
    for (int i = 0; i < COUNT(MAIN); i++) if (MAIN[i].row == page) title = i18n_str((i18n_id_t)MAIN[i].name);
    kbx_list_begin(s_sheet, title, i18n_font(I18N_FONT_16), i18n_locale() == I18N_LOCALE_AR, on_row);
    if (page == PAGE_MAIN) {
        for (int i = 0; i < COUNT(MAIN); i++) {
            if (MAIN[i].row == ROW_BRIGHT && !s_backlight) continue;
            lv_obj_t *row = kbx_list_row((kbx_row_kind_t)MAIN[i].kind, MAIN[i].row, i18n_str((i18n_id_t)MAIN[i].name));
            if (MAIN[i].row == ROW_BRIGHT) kbx_list_min(row, BRIGHT_MIN);
        }
    } else if (page == ROW_WIFI) {
        kbx_list_row(KBX_ROW_SWITCH, ROW_WIFI_ON, i18n_str(I18N_SET_ACTIVE));
        kbx_list_row(KBX_ROW_INFO, ROW_NET, i18n_str(I18N_SET_NETWORK));
        kbx_list_row(KBX_ROW_INFO, ROW_IP, i18n_str(I18N_SET_IP));
    } else {
        for (int i = 0; i < choices(page); i++) {
            if (page == ROW_WAKE && (!i || !pair_primary_allowed(i - 1))) continue;
            if (page == ROW_AGENT_WAKE && i && (!pair_supported(i - 1) || i - 1 == pair_primary())) continue;
            lv_obj_t *row = kbx_list_row(KBX_ROW_OPTION, ROW_CHOICE + i, choice_name(page, i, buf, sizeof(buf)));
            if (page == ROW_LANG) kbx_list_name_font(row, i18n_locale_font(LOCALES[i], I18N_FONT_16));
        }
        if (page == ROW_DESIGN) kbx_list_row(KBX_ROW_NOTE, -2, i18n_str(I18N_DESIGN_NOTE));
    }
    refresh();
    kbx_list_end(y);
}

static void choose(int row, int i)
{
    if (row == ROW_WAKE) {
        if (i && i != value_of(row) && pair_primary_allowed(i - 1) && wakeword_set_phrase(i - 1) == ESP_OK)
            device_config_note_local_change();
    } else if (row == ROW_SENS) {
        if (wakeword_set_sensitivity(i - 2) == ESP_OK) device_config_note_local_change();
    } else if (i != value_of(row)) {
        store(row, i);
    } else if (row == ROW_SOUND) {
        audio_cue_play(AUDIO_CUE_LISTEN_START);   /* the active one: hear it again */
    }
}

static void on_row(int id, int value, bool done)
{
    if (!ui_settings_settled()) return;
    if (id >= ROW_CHOICE) {
        choose(s_page, id - ROW_CHOICE);
        /* Sounds are compared by ear; every other choice leads back. */
        if (s_page == ROW_SOUND) refresh();
        else show(PAGE_MAIN, s_main_y);
        return;
    }
    switch (id) {
    case KBX_LIST_BACK:
        if (s_page == PAGE_MAIN) ui_settings_request(UI_SETTINGS_CLOSE);
        else show(PAGE_MAIN, s_main_y);
        return;
    case ROW_VOLUME: audio_set_volume((uint32_t)value); return;
    case ROW_BRIGHT:
        s_bright = (uint8_t)value;
        s_backlight(s_bright);
        if (done) store(ROW_BRIGHT, s_bright);
        return;
    case ROW_MIC: audio_set_local_mute(!audio_local_mute()); break;
    case ROW_LOCK: ui_settings_request(UI_SETTINGS_LOCK); return;
    case ROW_WAKE_ENABLED:
        if (wakeword_set_enabled(!value_of(ROW_WAKE_ENABLED)) == ESP_OK) device_config_note_local_change();
        break;
    case ROW_LISTEN: store(ROW_LISTEN, !value_of(ROW_LISTEN)); break;
    case ROW_WIFI_ON: (void)net_wifi_set_enabled(!net_wifi_is_enabled()); break;
    case ROW_ACCOUNT: ui_settings_request(UI_SETTINGS_ACCOUNT); return;
    case ROW_UPDATE: ui_settings_request(UI_SETTINGS_UPDATES); return;
    default:
        s_main_y = kbx_list_scroll_y();
        show(id, 0);
        return;
    }
    refresh();
}

void ui_settings_open(lv_obj_t *sheet)
{
    s_sheet = sheet;
    s_main_y = 0;
    show(PAGE_MAIN, 0);
}

void ui_settings_tick(void)
{
    if (!s_sheet) return;
    if (s_epoch != i18n_epoch()) show(s_page, kbx_list_scroll_y());
    else refresh();
}

void ui_settings_close(void)
{
    kbx_list_close();
    s_sheet = NULL;
}

uint8_t ui_backlight_init(ui_backlight_fn set)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_BRIGHT, &v) == ESP_OK && v >= BRIGHT_MIN && v <= 100) s_bright = v;
        nvs_close(h);
    }
    s_backlight = set;
    return s_bright;
}
