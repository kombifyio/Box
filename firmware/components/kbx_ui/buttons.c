/*
 * kombify box - button input for boards without touch (Waveshare RLCD 4.2).
 *
 * Implements the touch.h contract so the rest of the firmware is unchanged:
 *   KEY  short press -> talk (same action as an orb tap)
 *   KEY  hold 800 ms -> local mute latch
 *   BOOT short press -> volume +8, from 100 back to 20
 *   BOOT double-tap  -> next wake phrase, after the last one the first again;
 *                       a wake word switched off turns on with its phrase.
 *                       The pill names the new phrase for 2 s and the idle
 *                       screen keeps naming the active one (ui_scene.c).
 *                       Persisted and synced to the account like the wake
 *                       word row of the touch boards.
 *   BOOT hold 800 ms -> account pairing sheet with the QR code (starts
 *                       pairing when unpaired); held again it closes
 * A lone BOOT tap steps the volume once no second press followed within
 * 350 ms. While the volume pill shows (1.6 s after a step) every further tap
 * steps at once and nothing counts as a double-tap, so a volume ramp stays a
 * ramp. A tap followed by a hold is the hold alone.
 * Both keys are active low with 10K pull-ups on the board; polled every
 * 20 ms, which is also the debounce. The child lock is kept for the
 * settings panel but has no unlock gesture without touch, so the board
 * ignores it.
 */
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "board.h"
#include "audio.h"
#include "cloud_auth.h"
#include "device_config.h"
#include "net_ws.h"
#include "talk_action.h"
#include "touch.h"
#include "ui.h"
#include "wakeword.h"
#include "wake_pair.h"

static const char *TAG = "kbx_buttons";

#define BTN_POLL_MS        20
#define BTN_LONG_US        800000
#define BTN_DOUBLE_US      350000   /* release to the second press of a double-tap */
#define BTN_VOLUME_RAMP_US 1600000  /* the volume pill's time (ui_overlays.c VOLHINT_US) */
#define BTN_VOLUME_STEP    8
#define BTN_VOLUME_WRAP    20

static esp_err_t s_init_err = ESP_ERR_INVALID_STATE;
static volatile uint32_t s_key_taps, s_key_holds, s_boot_taps, s_boot_doubles, s_boot_holds;

i2c_master_bus_handle_t touch_i2c_bus(void) { return NULL; }
bool touch_is_locked(void) { return false; }
void touch_set_locked(bool locked) { (void)locked; }
bool touch_point_on_orb(int x, int y) { (void)x; (void)y; return false; }

void touch_get_point(int *x, int *y, bool *pressed)
{
    if (x) *x = 0;
    if (y) *y = 0;
    if (pressed) *pressed = false;
}

void touch_log_status(void)
{
    ESP_LOGI(TAG, "buttons: init=%s key=%d boot=%d taps=%u holds=%u boot_taps=%u boot_doubles=%u "
             "boot_holds=%u",
             esp_err_to_name(s_init_err), gpio_get_level(KEY_BUTTON_GPIO),
             gpio_get_level(BOOT_BUTTON_GPIO), (unsigned)s_key_taps,
             (unsigned)s_key_holds, (unsigned)s_boot_taps, (unsigned)s_boot_doubles,
             (unsigned)s_boot_holds);
}

static void boot_volume_step(void)
{
    const uint32_t vol = audio_volume() >= 100 ? audio_set_volume(BTN_VOLUME_WRAP)
                                               : audio_adjust_volume(BTN_VOLUME_STEP);
    ui_notify_swipe(+1);
    ESP_LOGI(TAG, "boot -> volume=%u", (unsigned)vol);
}

/* Same path as "KBX cloud pair" (usb_log.c): a paired box shows its
 * account sheet, an unpaired one starts the device grant and shows the QR. */
static void boot_pairing(void)
{
    if (ui_pairing_is_open()) {
        ui_notify_pairing_close();
        ESP_LOGI(TAG, "boot hold -> pairing sheet closed");
        return;
    }
    cloud_auth_status_t status;
    cloud_auth_get_status(&status);
    if (!status.paired && !status.pairing) {
        if (net_ws_use_cloud() != ESP_OK || cloud_auth_start_pairing() != ESP_OK) {
            ESP_LOGW(TAG, "boot hold -> pairing could not start");
            ui_notify_talk_denied(I18N_ERR_OFFLINE);
            return;
        }
        device_config_reset();   /* another account's revisions start fresh */
    }
    ui_notify_cloud_pairing();
    ESP_LOGI(TAG, "boot hold -> pairing sheet (paired=%d)", (int)status.paired);
}

/* What the wake word page of the touch boards (ui_settings.c) offers, by key:
 * the next phrase, after the last one the first
 * again. A wake word switched off (Studio or Cloud) turns on with the phrase
 * it had, so a double-tap always ends on a listening wake word. Both setters
 * return at once; persistence and the model switch run on the detector task.
 * The note hands the change to the account write-back, so the Cloud settings
 * document follows. */
static void boot_wake_cycle(void)
{
    wakeword_status_t st;
    wakeword_get_status(&st);
    const int n = wakeword_phrase_count();
    const int cur = wakeword_get_phrase();
    bool changed = false;
    if (!st.enabled) {
        changed = wakeword_set_enabled(true) == ESP_OK;
    } else if (n > 1) {
        for (int step = 1; step < n; step++) {
            const int next = (cur + step) % n;
            if (!pair_primary_allowed(next)) continue;
            changed = wakeword_set_phrase(next) == ESP_OK;
            break;
        }
    }
    if (changed) device_config_note_local_change();
    ui_notify_wake_phrase();
    wakeword_get_status(&st);
    ESP_LOGI(TAG, "boot double-tap -> wake %s, phrase \"%s\"%s", st.enabled ? "on" : "off",
             wakeword_phrase_text(wakeword_get_phrase()), changed ? "" : " (unchanged)");
}

static void buttons_task(void *arg)
{
    (void)arg;
    int64_t key_down_us = 0, boot_down_us = 0, boot_tap_us = 0;
    int64_t volume_us = -BTN_VOLUME_RAMP_US;   /* last volume step */
    bool key_held = false, key_hold_fired = false, boot_held = false, boot_hold_fired = false;
    bool boot_tap_pending = false;   /* a released tap waits for a second press */
    bool boot_second = false;        /* this press began inside the double-tap window */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_MS));
        const int64_t now = esp_timer_get_time();
        const bool key = gpio_get_level(KEY_BUTTON_GPIO) == 0;
        const bool boot = gpio_get_level(BOOT_BUTTON_GPIO) == 0;

        if (key && !key_held) {
            key_down_us = now;
            key_hold_fired = false;
        } else if (key && !key_hold_fired && now - key_down_us >= BTN_LONG_US) {
            key_hold_fired = true;
            s_key_holds++;
            talk_action_hold_mute();
        } else if (!key && key_held && !key_hold_fired) {
            s_key_taps++;
            if (ui_feed_popup_dismiss()) {
                ESP_LOGI(TAG, "key -> feed popup dismissed");
            } else {
                ui_notify_tap();
                talk_action_tap();
            }
        }
        key_held = key;

        /* No second press within the window: the lone tap steps the volume. */
        if (boot_tap_pending && now - boot_tap_us >= BTN_DOUBLE_US) {
            boot_tap_pending = false;
            boot_volume_step();
            volume_us = now;
        }
        if (boot && !boot_held) {
            boot_down_us = now;
            boot_hold_fired = false;
            boot_second = boot_tap_pending;   /* the waiting tap joins this press */
            boot_tap_pending = false;
        } else if (boot && !boot_hold_fired && now - boot_down_us >= BTN_LONG_US) {
            boot_hold_fired = true;           /* after a tap too: the hold alone */
            s_boot_holds++;
            boot_pairing();
        } else if (!boot && boot_held && !boot_hold_fired) {
            s_boot_taps++;
            if (boot_second) {
                s_boot_doubles++;
                boot_wake_cycle();
            } else if (now - volume_us < BTN_VOLUME_RAMP_US) {
                boot_volume_step();           /* volume ramp: steps at once */
                volume_us = now;
            } else {
                boot_tap_pending = true;
                boot_tap_us = now;
            }
        }
        boot_held = boot;
    }
}

esp_err_t touch_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << KEY_BUTTON_GPIO) | (1ULL << BOOT_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    s_init_err = gpio_config(&cfg);
    if (s_init_err != ESP_OK) return s_init_err;
    if (xTaskCreate(buttons_task, "kbx_buttons", 4096, NULL, 5, NULL) != pdPASS) {
        s_init_err = ESP_ERR_NO_MEM;
        return s_init_err;
    }
    ESP_LOGI(TAG, "buttons up: KEY GPIO%d tap=talk hold=mute, BOOT GPIO%d tap=volume double=wake "
             "hold=pairing", KEY_BUTTON_GPIO, BOOT_BUTTON_GPIO);
    return ESP_OK;
}
