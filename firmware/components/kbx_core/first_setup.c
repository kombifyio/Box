/* First setup from the `kbx_setup` partition; contract in first_setup.h. */
#include "first_setup.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cloud_auth.h"
#include "net_wifi.h"
#include "secure_zero.h"

#define SETUP_PARTITION_SUBTYPE 0x40
#define SETUP_PARTITION_LABEL   "kbx_setup"
#define SETUP_MAGIC             0x5358424BU   /* "KBXS" in flash byte order */
#define SETUP_VERSION           1U
#define SETUP_JSON_MAX          1024U
#define SETUP_TICKET_MAX        64U
/* Every boot that finds the record clears one more bit of this word. */
#define SETUP_BOOTS_OFFSET      0xFFCU
#define SETUP_BOOTS_MAX         6
/* The ticket lives ten minutes; a Box that is not linked by then never will be. */
#define SETUP_GIVE_UP_US        (15LL * 60 * 1000 * 1000)
/* Longer than the wake word engine's 60 s proof (wakeword.c): a Box that is
 * unplugged right after setup finds the record again and stays ready. */
#define SETUP_SETTLE_US         (90LL * 1000 * 1000)
/* Between two tries to link: a network that comes up slowly gets its time. */
#define SETUP_RETRY_FIRST_US    (10LL * 1000 * 1000)
#define SETUP_RETRY_MAX_US      (60LL * 1000 * 1000)

static const char *TAG = "first_setup";

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t length;
    uint32_t crc32;
} setup_header_t;

static const esp_partition_t *s_part;
static char s_ticket[SETUP_TICKET_MAX];

static void finish(const char *result)
{
    secure_zero(s_ticket, sizeof(s_ticket));
    esp_err_t err = esp_partition_erase_range(s_part, 0, s_part->erase_size);
    ESP_LOGI(TAG, "setup: finished result=%s record=%s", result, err == ESP_OK ? "erased" : esp_err_to_name(err));
}

static bool worth_retrying(const char *code)
{
    static const char *const codes[] = {
        "enroll_transport_failed", "enroll_task_failed", "clock_not_ready", "out_of_memory",
        "edge_enrollment_unavailable", "edge_enrollment_exchange_unavailable",
    };
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i) {
        if (!strcmp(code, codes[i])) return true;
    }
    return false;
}

static void setup_task(void *arg)
{
    (void)arg;
    static cloud_auth_status_t st;
    const int64_t began = esp_timer_get_time();
    int64_t linked = 0;
    int64_t wait = 0;       /* 0: no try yet */
    int64_t next_try = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const int64_t now = esp_timer_get_time();
        cloud_auth_get_status(&st);
        if (st.paired) {
            if (!linked) linked = now;
            if (now - linked < SETUP_SETTLE_US) continue;
            finish("linked");
            break;
        }
        linked = 0;
        if (now - began > SETUP_GIVE_UP_US) {
            finish(net_wifi_is_connected(NULL, 0) ? "link_timeout" : "wifi_timeout");
            break;
        }
        if (st.pairing) { next_try = now + wait; continue; }
        if (!net_wifi_is_connected(NULL, 0)) continue;
        if (wait && !worth_retrying(st.error_code)) {
            finish(st.error_code[0] ? st.error_code : "link_failed");
            break;
        }
        if (now < next_try) continue;
        const esp_err_t started = cloud_auth_start_enroll(s_ticket);
        if (started == ESP_ERR_INVALID_ARG) { finish("invalid"); break; }
        if (started != ESP_OK) continue;
        wait = wait ? wait * 2 : SETUP_RETRY_FIRST_US;
        if (wait > SETUP_RETRY_MAX_US) wait = SETUP_RETRY_MAX_US;
        next_try = now + wait;
    }
    memset(&st, 0, sizeof(st));
    vTaskDelete(NULL);
}

/* The record's JSON as a NUL-terminated heap string with its length, or NULL with the reason. */
static char *read_record(size_t *out_len, const char **reason)
{
    setup_header_t head;
    *out_len = 0;
    *reason = NULL;
    if (esp_partition_read(s_part, 0, &head, sizeof(head)) != ESP_OK) { *reason = "unreadable"; return NULL; }
    if (head.magic != SETUP_MAGIC) return NULL;   /* erased: nothing to set up */
    if (head.version != SETUP_VERSION || !head.length || head.length > SETUP_JSON_MAX) {
        *reason = "unsupported";
        return NULL;
    }
    char *json = calloc(1, head.length + 1);
    if (!json) { *reason = "out_of_memory"; return NULL; }
    if (esp_partition_read(s_part, sizeof(head), json, head.length) != ESP_OK) {
        *reason = "unreadable";
    } else if (esp_rom_crc32_le(0, (const uint8_t *)json, head.length) != head.crc32) {
        *reason = "damaged";
    }
    if (*reason) {
        secure_zero(json, head.length);
        free(json);
        return NULL;
    }
    *out_len = head.length;
    return json;
}

/* The record itself is unusable; any other reason may be gone at the next boot. */
static bool permanent_failure(const char *reason)
{
    return !strcmp(reason, "unsupported") || !strcmp(reason, "damaged");
}

/* Counts this boot in the record; false once it had its chances. */
static bool count_boot(void)
{
    uint32_t boots = 0;
    if (esp_partition_read(s_part, SETUP_BOOTS_OFFSET, &boots, sizeof(boots)) != ESP_OK) return false;
    if (__builtin_popcount(~boots) >= SETUP_BOOTS_MAX) return false;
    boots <<= 1;   /* only clears bits, so no erase */
    return esp_partition_write(s_part, SETUP_BOOTS_OFFSET, &boots, sizeof(boots)) == ESP_OK;
}

bool first_setup_begin(void)
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, SETUP_PARTITION_SUBTYPE, SETUP_PARTITION_LABEL);
    if (!s_part) return false;
    const char *reason;
    size_t json_len;
    char *json = read_record(&json_len, &reason);
    if (!json) {
        if (reason && permanent_failure(reason)) finish(reason);
        else if (reason) ESP_LOGW(TAG, "setup: record not read reason=%s, the next boot tries again", reason);
        return false;
    }
    if (!count_boot()) {
        secure_zero(json, json_len);
        free(json);
        finish("too_many_boots");
        return false;
    }
    cJSON *root = cJSON_Parse(json);
    const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ssid"));
    const char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "password"));
    const char *ticket = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ticket"));
    bool ok = ssid && ticket && strlcpy(s_ticket, ticket, sizeof(s_ticket)) < sizeof(s_ticket);
    if (ok) {
        ESP_LOGI(TAG, "setup: record found");
        /* A later boot must not undo a Wi-Fi the person changed meanwhile. */
        if (!net_wifi_ssid()[0]) ok = net_wifi_set_credentials(ssid, password) != ESP_ERR_INVALID_ARG;
    }
    if (ssid) secure_zero((void *)ssid, strlen(ssid));
    if (password) secure_zero((void *)password, strlen(password));
    if (ticket) secure_zero((void *)ticket, strlen(ticket));
    cJSON_Delete(root);
    secure_zero(json, json_len);
    free(json);
    if (!ok) { finish("invalid"); return false; }
    /* Internal stack: the task erases flash. */
    if (xTaskCreate(setup_task, "first_setup", 3584, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "setup: no memory for the setup task, the next boot tries again");
        secure_zero(s_ticket, sizeof(s_ticket));
        return false;
    }
    return true;
}
