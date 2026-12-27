/*
 * kombify box - USB voice satellite for SpeechKit
 * Waveshare ESP32-S3-Touch-LCD-1.85C or ESP32-S3-RLCD-4.2 (board.h)
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_core_dump.h"
#include "panic_record.h"
#include "cJSON.h"
#include "board.h"
#include "board_identity.h"
#include "audio.h"
#include "cloud_auth.h"
#include "bt_radio.h"
#include "display.h"
#include "first_setup.h"
#include "fw_ota.h"
#include "battery.h"
#include "barge_in.h"
#include "stop_word.h"
#include "env_sensor.h"
#include "i18n.h"
#include "display_design.h"
#include "lan_console.h"
#include "net_wifi.h"
#include "net_ws.h"
#include "kbx_nvs.h"
#include "lan_pair.h"
#include "touch.h"
#include "usb_log.h"
#include "device_config.h"
#include "edge_sync.h"
#include "wakeword.h"

static const char *TAG = "kombify_box";

static void *json_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* LAN console: off unless the owner stored a key over USB. */
static const lan_console_commands_t s_lan_commands = {
    .capture_begin = usb_log_capture_begin,
    .exec_line = usb_log_exec_line,
    .capture_end = usb_log_capture_end,
};

/* This image is for another board (board_identity.h). No board driver
 * starts: no display, touch, audio pins, sensors, wake word or voice. The
 * box stays reachable to repair itself: USB console, Wi-Fi, LAN console,
 * edge sync check-in (reports board_mismatch) and the update path, which
 * selects and accepts only the probed board's image. */
static void board_mismatch_main(void)
{
    usb_log_install();
    i18n_init();
    if (net_wifi_init() != ESP_OK) {
        ESP_LOGW(TAG, "wifi init failed - USB console only");
    }
    if (audio_init_usb_only() != ESP_OK) {
        ESP_LOGW(TAG, "USB console unavailable");
    }
    if (lan_console_init(&s_lan_commands) != ESP_OK) {
        ESP_LOGW(TAG, "LAN console unavailable");
    }
    if (cloud_auth_init() != ESP_OK) {
        ESP_LOGE(TAG, "cloud pairing initialization failed");
    }
    if (device_config_init() != ESP_OK || edge_sync_init() != ESP_OK) {
        ESP_LOGW(TAG, "edge device sync unavailable - board_mismatch is reported over USB and LAN only");
    }
    (void)fw_ota_init();   /* never confirms this image */
    for (;;) {
        ESP_LOGE(TAG, "board_mismatch: image for %s on %s hardware; display, audio and voice stay off. "
                 "KBX update install puts the %s image on", kbx_board_compiled_id(), kbx_board_effective_id(),
                 kbx_board_effective_id());
        kbx_board_hw_log();
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}

void app_main(void)
{
    /* NVS first, once (kbx_nvs.h): board probe and i18n read NVS before
     * net_wifi_init(), and encrypted builds must secure-init before any of
     * them can open a namespace. board_mismatch_main()'s i18n_init() is
     * covered because this runs before that branch too. */
    if (kbx_nvs_init() != ESP_OK) {
        ESP_LOGE(TAG, "nvs init failed - continuing without stored settings");
    }
    /* Which board the hardware is, before any driver touches a pin. Holds
     * the battery power latch of a board that has one (1.85C). */
    kbx_board_identity_probe();
    /* Another board's unconfirmed OTA image rolls back to the previous slot. */
    fw_ota_board_guard();

    /* Release BT-controller RAM immediately (before large allocations) so
     * internal RAM is enough for net_ws + the second TLS handshake (wss).
     * Disables the BLE tile — deliberate M1 trade (voice > BLE). */
    bt_radio_release();

    ESP_LOGI(TAG, "kombify box starting (reset %s)", fw_ota_reset_reason_name());
    /* All JSON users share one allocator, installed before any task parses
     * a response. OAuth payloads must not consume the scarce DMA/Wi-Fi heap. */
    cJSON_Hooks json_hooks = { .malloc_fn = json_alloc, .free_fn = heap_caps_free };
    cJSON_InitHooks(&json_hooks);
    if (kbx_board_mismatch()) {
        board_mismatch_main();
        return;
    }
    i18n_init();   /* locale before the first label is built */
    kbx_design_init(KBX_DESIGN_CLASSIC);   /* the display design before the first widget; account setting display.design */
    if (display_init() != ESP_OK) {
        ESP_LOGW(TAG, "display init failed - continuing, USB audio stays available");
    }
    if (touch_init() != ESP_OK) {
        ESP_LOGW(TAG, "touch init failed - continuing without mute button");
    }
    /* Wi-Fi before audio: I2S DMA lives in internal RAM and otherwise leaves
     * esp_wifi_init() with no 30 KB block (ESP_ERR_NO_MEM). */
    usb_log_install();
    /* Repeated once the CDC log exists: the cause of the previous reset is
     * the first thing to read after a crash (also in KBX version?). */
    ESP_LOGI(TAG, "boot: reset=%s%s", fw_ota_reset_reason_name(),
             fw_ota_reset_was_crash() ? " (crash)" : "");
    if (panic_record_valid()) {
        panic_record_log();   /* stays until KBX coredump clear */
    }
    if (esp_core_dump_image_check() == ESP_OK) {
        ESP_LOGW(TAG, "boot: a core dump is stored - KBX coredump? shows it, KBX coredump clear erases it");
    }
    if (net_wifi_init() != ESP_OK) {
        ESP_LOGW(TAG, "wifi init failed - continuing as USB-only device");
    }
    ESP_ERROR_CHECK(audio_init());
#if CONFIG_KBX_STOP_WORD
    /* "Stop" while a reply plays; needs the echo canceller (audio_init). */
    if (stop_word_init() != ESP_OK) {
        ESP_LOGW(TAG, "stop word unavailable");
    }
#endif
#if CONFIG_KBX_VOICE_BARGE_IN
    /* Voice barge-in: the reply is ducked first, only a person who keeps speaking over it
     * interrupts it (docs/voice-barge-in.md). */
    if (barge_in_start() != 0) {
        ESP_LOGW(TAG, "voice barge-in unavailable - tap still stops the reply");
    }
#endif
#if CONFIG_KBX_BATTERY
    if (battery_init() != ESP_OK) {
        ESP_LOGW(TAG, "battery gauge unavailable");
    }
#endif
#if CONFIG_KBX_ENV_SENSOR
    /* Room climate for the home screen (SHTC3 on the system I2C bus). */
    if (env_sensor_init() != ESP_OK) {
        ESP_LOGW(TAG, "room climate sensor unavailable");
    }
#endif
    if (lan_console_init(&s_lan_commands) != ESP_OK) {
        ESP_LOGW(TAG, "LAN console unavailable - USB control remains");
    }
    if (cloud_auth_init() != ESP_OK) {
        ESP_LOGE(TAG, "cloud pairing initialization failed");
    }
    /* net_ws: standalone voice-agent client. Lazy — dials only after
     * provisioning (KBX server/token) + "KBX agent on" + Wi-Fi. */
    if (net_ws_init() != ESP_OK) {
        ESP_LOGW(TAG, "net_ws init failed - standalone voice unavailable");
    }
    /* Freshly flashed from the browser: Wi-Fi and the account link wait in
     * the kbx_setup partition. Before lan_pair_init, which looks for a
     * Homelab server only while none is set. */
    const bool first_setup = first_setup_begin();
    if (first_setup && net_ws_use_cloud() != ESP_OK) {
        ESP_LOGW(TAG, "first setup: the voice service could not be selected");
    }
    /* Homelab: no server stored -> find one over DNS-SD and pair with a
     * device token (code on the display, operator approves). Own task. */
    if (lan_pair_init() != ESP_OK) {
        ESP_LOGW(TAG, "LAN pairing unavailable - KBX server <url> still works");
    }
    /* Local wake word: tap-only when the model cannot load. */
    if (wakeword_init() != ESP_OK) {
        ESP_LOGW(TAG, "local wake word unavailable - tap to talk remains available");
    }
    if (first_setup && wakeword_set_enabled(true) != ESP_OK) {
        ESP_LOGW(TAG, "first setup: the wake word could not be turned on");
    }
    /* Account device settings (wake word from Companion Studio): sync state. */
    if (device_config_init() != ESP_OK) {
        ESP_LOGW(TAG, "device settings sync unavailable - local settings keep working");
    }
    /* Edge device sync: appears in the homelab device list and applies the
     * account's settings and firmware policy; pull-only, own task. */
    if (edge_sync_init() != ESP_OK) {
        ESP_LOGW(TAG, "edge device sync unavailable - local settings keep working");
    }
    bt_radio_init();   /* no-op; BT RAM released above, tile stays off */
    audio_play_ready_chime();

    /* Mark PENDING_VERIFY valid here: app_main only reaches this point
     * after display+audio. Waiting for USB or a Wi-Fi IP restarted a
     * healthy speaker every 60 s whenever no PC was plugged in. */
    (void)fw_ota_init();

    ESP_LOGI(TAG, "ready - visible to host as USB audio device 'kombify box'");
}
