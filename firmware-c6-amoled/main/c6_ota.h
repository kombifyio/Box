/*
 * kombify box C6 - Wi-Fi HTTP-OTA for the ESP32-C6 AMOLED variant.
 *
 * Compact, internal-SRAM-safe manifest check and HTTPS image install for
 * C6_BOARD_ID. Parks the wake word engine before opening TLS and resumes it
 * on completion or error so internal SRAM stays healthy without PSRAM.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C6_OTA_IDLE = 0,
    C6_OTA_CHECKING,
    C6_OTA_CURRENT,
    C6_OTA_AVAILABLE,
    C6_OTA_INSTALLING,
    C6_OTA_REBOOTING,
    C6_OTA_ERROR,
} c6_ota_state_t;

typedef struct {
    c6_ota_state_t state;
    char version[32];
    char detail[96];
    unsigned progress_percent;
} c6_ota_status_t;

/* True while a check or install is running or the device is rebooting. */
bool c6_ota_is_busy(void);
/* Async check against the release manifest for C6_BOARD_ID (NULL = latest). */
esp_err_t c6_ota_check_update(const char *version);
/* Async download, verify (KBXB marker, SHA-256, app desc) and reboot using
 * the manifest accepted by the last successful check. */
esp_err_t c6_ota_install_update(void);
void c6_ota_get_status(c6_ota_status_t *out);
const char *c6_ota_state_name(c6_ota_state_t state);
void c6_ota_log_status(void);

#ifdef __cplusplus
}
#endif
