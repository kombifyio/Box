// kombify box - single, idempotent NVS init (kbx_nvs.h).
#include "kbx_nvs.h"

#include <stdbool.h>

#include "esp_check.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#if defined(CONFIG_NVS_ENCRYPTION) && !defined(CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC)
#error "CONFIG_NVS_ENCRYPTION requires CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC (docs/at-rest-credentials.md): the Flash-Encryption-only scheme would write plaintext NVS keys to nvs_keys"
#endif

#if defined(CONFIG_NVS_ENCRYPTION)
#include "mbedtls/platform_util.h"
#include "nvs_sec_provider.h"
#endif

static const char *TAG = "kbx_nvs";

static bool s_initialized;
static esp_err_t s_result = ESP_ERR_INVALID_STATE;

#if defined(CONFIG_NVS_ENCRYPTION)
/* Encrypted path: HMAC scheme only, fail closed. Keys are read, never
 * generated: generating here would burn the eFuse HMAC key on the first
 * encrypted boot, before OTA health confirmation (ESP_OTA_IMG_VALID) and
 * before the plaintext->encrypted migration exist. Until that migration
 * lands, an absent HMAC key fails the boot's NVS init instead of stranding
 * credentials in a plaintext nvs_keys partition. */
static esp_err_t nvs_init_encrypted_hmac(void)
{
    nvs_sec_scheme_t *scheme = nvs_flash_get_default_security_scheme();
    if (scheme == NULL || scheme->scheme_id != NVS_SEC_SCHEME_HMAC ||
        scheme->nvs_flash_read_cfg == NULL) {
        /* No default scheme registered yet (with
         * CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y the ESP-IDF system-init
         * already registered one, and re-registering would leak its scheme
         * data): register the HMAC provider explicitly. */
        nvs_sec_config_hmac_t scheme_cfg = NVS_SEC_PROVIDER_CFG_HMAC_DEFAULT();
        esp_err_t err = nvs_sec_provider_register_hmac(&scheme_cfg, &scheme);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "nvs hmac scheme register: %s", esp_err_to_name(err));
            return err;
        }
    }
    nvs_sec_cfg_t sec_cfg;
    esp_err_t err = nvs_flash_read_security_cfg_v2(scheme, &sec_cfg);
    if (err == ESP_OK) {
        err = nvs_flash_secure_init(&sec_cfg);
    }
    /* The key material must not linger on the stack, on any path. */
    mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs secure init (hmac): %s - failing closed, no keys generated, no plaintext fallback",
                 esp_err_to_name(err));
    }
    return err;
}
#else
static esp_err_t nvs_init_plain(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Plain builds only (see header): the repair net_wifi_init owned. */
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    return err;
}
#endif

esp_err_t kbx_nvs_init(void)
{
    if (s_initialized) {
        return s_result;
    }
    s_initialized = true;
#if defined(CONFIG_NVS_ENCRYPTION)
    s_result = nvs_init_encrypted_hmac();
#else
    s_result = nvs_init_plain();
#endif
    if (s_result != ESP_OK && s_result != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "nvs init: %s", esp_err_to_name(s_result));
    }
    return s_result;
}
