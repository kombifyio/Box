#include "assist_confirmation.h"
#include <stdatomic.h>
#include "nvs.h"

static _Atomic uint8_t s_confirmation = KBX_CONFIRM_BARK;

void kbx_confirmation_load(void)
{
    nvs_handle_t h;
    uint8_t stored;
    if (nvs_open("kbx_assist", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "confirm_v1", &stored) == ESP_OK && stored < KBX_CONFIRM_COUNT)
        s_confirmation = stored;
    nvs_close(h);
}

kbx_confirmation_t kbx_confirmation_get(void)
{
    return (kbx_confirmation_t)atomic_load(&s_confirmation);
}

esp_err_t kbx_confirmation_set(int value)
{
    if (value < 0 || value >= KBX_CONFIRM_COUNT) return ESP_ERR_INVALID_ARG;
    if (value == (int)kbx_confirmation_get()) return ESP_OK;
    nvs_handle_t h;
    esp_err_t err = nvs_open("kbx_assist", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "confirm_v1", (uint8_t)value);
    if (err == ESP_OK) err = nvs_commit(h);
    if (err == ESP_OK) s_confirmation = (uint8_t)value;
    nvs_close(h);
    return err;
}
