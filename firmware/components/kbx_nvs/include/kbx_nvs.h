// kombify box - the single NVS entry point (docs/at-rest-credentials.md).
//
// Every component reaches NVS through kbx_nvs_init(), never through a direct
// nvs_flash_init()/nvs_flash_secure_init() call, so encrypted-NVS boot order
// cannot be bypassed by an early caller (board probe, i18n) that runs before
// net_wifi_init(). app_main() calls it first, before kbx_board_identity_probe()
// and i18n_init(); later calls return the first call's result at once.
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the default NVS partition exactly once. Idempotent: later
 * calls return the stored result of the first call.
 *
 * Plain builds (CONFIG_NVS_ENCRYPTION off) run nvs_flash_init(), keeping the
 * erase-repair of a full/new-version partition that net_wifi_init() used to
 * own. Encrypted builds (CONFIG_NVS_ENCRYPTION + CONFIG_NVS_SEC_KEY_PROTECT_
 * USING_HMAC) secure-init through the ESP-IDF HMAC scheme and fail closed:
 * keys are never auto-generated here (that burns the eFuse HMAC key and
 * belongs behind the OTA-health-confirmed plaintext->encrypted migration),
 * the partition is never erased, and there is no plaintext fallback.
 * CONFIG_NVS_ENCRYPTION without the HMAC scheme is a compile-time #error. */
esp_err_t kbx_nvs_init(void);

#ifdef __cplusplus
}
#endif
