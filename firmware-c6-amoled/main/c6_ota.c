/*
 * kombify box C6 - Wi-Fi HTTP-OTA (c6_ota.h).
 */
#include "c6_ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "psa/crypto.h"

#include "c6_edge.h"
#include "c6_voice.h"
#include "c6_wake.h"
#include "fw_update_manifest.h"
#include "net_wifi.h"

static const char *TAG = "c6_ota";

#define C6_OTA_URL_MAX       512
#define C6_OTA_LOCATION_MAX  1536
#define C6_OTA_CHUNK_BYTES   2048
/* The image is fetched in small HTTP ranges on one connection. mbedTLS needs
 * one heap block as large as the TLS record, and the server fills 16 KB records
 * on a long response; the C6 often has no free block of that size. A record is
 * never larger than its response. */
#define C6_OTA_RANGE_BYTES   8192
#define C6_OTA_RETRIES       5
#define C6_OTA_TASK_STACK    8192
#define C6_OTA_PROGRESS_STEP 262144

static StaticSemaphore_t s_lock_mem;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static c6_ota_status_t s_status;
static volatile bool s_busy;
static fw_update_manifest_t s_manifest;
static bool s_manifest_valid;
static char s_want_version[32];
static char s_url[C6_OTA_URL_MAX];

const char *c6_ota_state_name(c6_ota_state_t state)
{
    switch (state) {
    case C6_OTA_CHECKING: return "checking";
    case C6_OTA_CURRENT: return "current";
    case C6_OTA_AVAILABLE: return "available";
    case C6_OTA_INSTALLING: return "installing";
    case C6_OTA_REBOOTING: return "rebooting";
    case C6_OTA_ERROR: return "error";
    case C6_OTA_IDLE:
    default: return "idle";
    }
}

static void set_status(c6_ota_state_t state, const char *detail, unsigned percent)
{
    portENTER_CRITICAL(&s_status_mux);
    s_status.state = state;
    s_status.progress_percent = percent;
    snprintf(s_status.detail, sizeof(s_status.detail), "%s", detail ? detail : "");
    portEXIT_CRITICAL(&s_status_mux);
}

static void set_status_version(const char *version)
{
    portENTER_CRITICAL(&s_status_mux);
    snprintf(s_status.version, sizeof(s_status.version), "%s", version ? version : "");
    portEXIT_CRITICAL(&s_status_mux);
}

void c6_ota_get_status(c6_ota_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_status_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_status_mux);
}

bool c6_ota_is_busy(void)
{
    portENTER_CRITICAL(&s_status_mux);
    bool rebooting = s_status.state == C6_OTA_REBOOTING;
    portEXIT_CRITICAL(&s_status_mux);
    return s_busy || rebooting;
}

static bool claim_busy(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_mem);
    }
    if (!s_lock) return false;
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_busy) {
        s_busy = true;
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

typedef struct {
    char location[C6_OTA_LOCATION_MAX];
    char content_range[48];
} release_http_t;

static esp_err_t release_http_event(esp_http_client_event_t *event)
{
    release_http_t *state = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key &&
        strcasecmp(event->header_key, "Location") == 0) {
        size_t n = strlen(event->header_value);
        if (n >= sizeof(state->location)) return ESP_ERR_INVALID_SIZE;
        memcpy(state->location, event->header_value, n + 1);
    }
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key &&
        strcasecmp(event->header_key, "Content-Range") == 0) {
        /* A cut value never equals the expected one. */
        snprintf(state->content_range, sizeof(state->content_range), "%s", event->header_value);
    }
    return ESP_OK;
}

/* range: value of a Range header, or NULL for the whole file. */
static esp_http_client_handle_t release_open(const char *url, release_http_t *state, const char *range)
{
    if (!fw_update_release_url_allowed(url)) return NULL;
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 30000,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
        .event_handler = release_http_event,
        .user_data = state,
        .user_agent = "kombify-box-c6-ota/1",
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return NULL;
    if (range && esp_http_client_set_header(client, "Range", range) != ESP_OK) {
        esp_http_client_cleanup(client);
        return NULL;
    }
    for (unsigned redirects = 0; redirects <= 3; ++redirects) {
        state->location[0] = state->content_range[0] = '\0';
        if (esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) break;
        int status = esp_http_client_get_status_code(client);
        if (status == (range ? 206 : 200)) return client;
        if ((status != 301 && status != 302 && status != 303 && status != 307 && status != 308) ||
            redirects == 3 || !fw_update_release_url_allowed(state->location)) {
            break;
        }
        esp_http_client_close(client);
        if (esp_http_client_set_url(client, state->location) != ESP_OK) break;
    }
    esp_http_client_cleanup(client);
    return NULL;
}

/* Requests image bytes [from, to) on the open connection, or on a new one when
 * there is none or the server ended it. The answer must be exactly these bytes
 * of a file of the size the manifest names. */
static bool image_range_open(esp_http_client_handle_t *client, release_http_t *state, size_t from, size_t to)
{
    char range[40];
    char expected[48];
    snprintf(range, sizeof(range), "bytes=%u-%u", (unsigned)from, (unsigned)(to - 1));
    snprintf(expected, sizeof(expected), "bytes %u-%u/%u", (unsigned)from, (unsigned)(to - 1), (unsigned)s_manifest.size);
    if (*client) {
        state->content_range[0] = '\0';
        if (esp_http_client_set_header(*client, "Range", range) == ESP_OK &&
            esp_http_client_open(*client, 0) == ESP_OK &&
            esp_http_client_fetch_headers(*client) == (int64_t)(to - from) &&
            esp_http_client_get_status_code(*client) == 206 && strcmp(state->content_range, expected) == 0) {
            return true;
        }
        esp_http_client_cleanup(*client);
    }
    *client = release_open(s_url, state, range);
    return *client && esp_http_client_get_content_length(*client) == (int64_t)(to - from) &&
           strcmp(state->content_range, expected) == 0;
}

static void check_task(void *arg)
{
    (void)arg;
    char *json = calloc(1, 2050);
    release_http_t *redirect = calloc(1, sizeof(*redirect));
    esp_http_client_handle_t client = NULL;
    const char *failure = "no-mem";
    if (!json || !redirect) goto done;

    char manifest_url[192];
    failure = "invalid-version";
    if (!fw_update_manifest_version_url_board(C6_BOARD_ID, s_want_version, manifest_url, sizeof(manifest_url))) {
        goto done;
    }
    ESP_LOGI(TAG, "update check for board %s (heap=%u largest=%u)", C6_BOARD_ID,
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    client = release_open(manifest_url, redirect, NULL);
    failure = "manifest-unavailable";
    if (!client) goto done;

    int n = esp_http_client_read_response(client, json, 2049);
    failure = "invalid-manifest";
    if (n <= 0 || n > 2048 || !esp_http_client_is_complete_data_received(client) ||
        memchr(json, 0, (size_t)n) || !fw_update_manifest_parse_board(json, C6_BOARD_ID, &s_manifest)) {
        goto done;
    }
    failure = "version-mismatch";
    if (s_want_version[0] && strcmp(s_want_version, s_manifest.version) != 0) goto done;

    s_manifest_valid = true;
    set_status_version(s_manifest.version);
    const esp_app_desc_t *running = esp_app_get_description();
    bool current = !memcmp(running->app_elf_sha256, s_manifest.elf_sha256, 32);
    if (!current && fw_update_is_downgrade(running->version, s_manifest.version, s_want_version[0] != 0)) {
        ESP_LOGW(TAG, "update refused: %s is lower than running %s and was not pinned",
                 s_manifest.version, running->version);
        failure = "downgrade";
        goto done;
    }
    set_status(current ? C6_OTA_CURRENT : C6_OTA_AVAILABLE, current ? "current" : "available", 0);
    ESP_LOGI(TAG, "update check result: %s version=%s", current ? "current" : "available", s_manifest.version);
    failure = NULL;

done:
    if (client) esp_http_client_cleanup(client);
    free(json);
    free(redirect);
    if (failure) {
        set_status(C6_OTA_ERROR, failure, 0);
        ESP_LOGE(TAG, "update check failed: %s", failure);
    }
    c6_wake_resume();
    s_busy = false;
    vTaskDelete(NULL);
}

static void install_task(void *arg)
{
    (void)arg;
    esp_http_client_handle_t client = NULL;
    esp_ota_handle_t ota = 0;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    uint8_t *chunk = malloc(C6_OTA_CHUNK_BYTES);
    release_http_t *redirect = calloc(1, sizeof(*redirect));
    const char *failure = "no-mem";
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);

    if (!part || s_manifest.size < 1024 || s_manifest.size > part->size) {
        failure = "image-size";
        goto fail;
    }
    if (strcmp(s_manifest.board, C6_BOARD_ID) != 0) {
        failure = "board-mismatch";
        goto fail;
    }
    if (!chunk || !redirect) goto fail;

    ESP_LOGI(TAG, "install %s (%u bytes) -> %s (heap=%u largest=%u)", s_manifest.version,
             (unsigned)s_manifest.size, part->label, (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        failure = "sha256-init";
        goto fail;
    }

    uint8_t head[FW_IMAGE_HEAD_SIZE];
    size_t head_len = 0;
    size_t got = 0;
    size_t last_log = 0;
    size_t range_end = 0;
    unsigned retries = 0;
    while (got < s_manifest.size) {
        int n = 0;
        bool open = true;
        if (got == range_end) {
            range_end = s_manifest.size - got > C6_OTA_RANGE_BYTES ? got + C6_OTA_RANGE_BYTES : s_manifest.size;
            open = image_range_open(&client, redirect, got, range_end);
        }
        if (open) {
            size_t want = range_end - got;
            if (want > C6_OTA_CHUNK_BYTES) want = C6_OTA_CHUNK_BYTES;
            n = esp_http_client_read(client, (char *)chunk, (int)want);
        }
        if (n <= 0) {
            /* Closing the connection returns its memory; continue at the same byte. */
            if (client) esp_http_client_cleanup(client);
            client = NULL;
            range_end = got;
            if (++retries > C6_OTA_RETRIES) {
                failure = got ? "incomplete-image" : "download-unavailable";
                goto fail;
            }
            ESP_LOGW(TAG, "download interrupted at %u/%u, retry %u (heap=%u largest=%u)", (unsigned)got,
                     (unsigned)s_manifest.size, retries, (unsigned)esp_get_free_heap_size(),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            vTaskDelay(pdMS_TO_TICKS(1000 * retries));
            continue;
        }
        if (psa_hash_update(&hash, chunk, (size_t)n) != PSA_SUCCESS) {
            failure = "sha256-update";
            goto fail;
        }
        const uint8_t *p = chunk;
        size_t rem = (size_t)n;
        if (!ota) {
            size_t take = sizeof(head) - head_len;
            if (take > rem) take = rem;
            memcpy(head + head_len, p, take);
            head_len += take;
            p += take;
            rem -= take;
            if (head_len == sizeof(head)) {
                char img_board[FW_UPDATE_BOARD_MAX];
                if (!fw_update_image_board(head, head_len, img_board, sizeof(img_board)) ||
                    strcmp(img_board, C6_BOARD_ID) != 0) {
                    ESP_LOGE(TAG, "refused image board=%s expected=%s",
                             img_board[0] ? img_board : "unknown", C6_BOARD_ID);
                    failure = "board-mismatch";
                    goto fail;
                }
                if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
                    ota = 0;
                    failure = "ota-begin";
                    goto fail;
                }
                if (esp_ota_write(ota, head, head_len) != ESP_OK) {
                    failure = "flash-write";
                    goto fail;
                }
            }
        }
        if (ota && rem > 0) {
            if (esp_ota_write(ota, p, rem) != ESP_OK) {
                failure = "flash-write";
                goto fail;
            }
        }
        got += (size_t)n;
        if (got == range_end) retries = 0;
        unsigned pct = (unsigned)((got * 100ULL) / s_manifest.size);
        set_status(C6_OTA_INSTALLING, "download", pct);
        if (got - last_log >= C6_OTA_PROGRESS_STEP || got == s_manifest.size) {
            ESP_LOGI(TAG, "progress %u%% %u/%u", pct, (unsigned)got, (unsigned)s_manifest.size);
            last_log = got;
        }
    }

    if (!ota || esp_http_client_read(client, (char *)chunk, 1) != 0 ||
        !esp_http_client_is_complete_data_received(client)) {
        failure = "image-size";
        goto fail;
    }

    uint8_t digest[32];
    size_t digest_len = 0;
    if (psa_hash_finish(&hash, digest, sizeof(digest), &digest_len) != PSA_SUCCESS ||
        digest_len != sizeof(digest) || memcmp(digest, s_manifest.sha256, sizeof(digest)) != 0) {
        failure = "sha256-mismatch";
        goto fail;
    }

    esp_err_t end = esp_ota_end(ota);
    ota = 0;
    if (end != ESP_OK) {
        failure = "invalid-image";
        goto fail;
    }

    esp_app_desc_t incoming;
    if (esp_ota_get_partition_description(part, &incoming) != ESP_OK ||
        strcmp(incoming.project_name, "kombify_box_c6") != 0 ||
        strcmp(incoming.version, s_manifest.version) != 0 ||
        memcmp(incoming.app_elf_sha256, s_manifest.elf_sha256, 32) != 0) {
        failure = "image-identity";
        goto fail;
    }

    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        failure = "boot-selection";
        goto fail;
    }

    esp_http_client_cleanup(client);
    psa_hash_abort(&hash);
    free(chunk);
    free(redirect);
    set_status(C6_OTA_REBOOTING, "reboot", 100);
    ESP_LOGI(TAG, "complete - rebooting into %s (%s)", part->label, s_manifest.version);
    vTaskDelay(pdMS_TO_TICKS(250));
    esp_restart();
    vTaskDelete(NULL);
    return;

fail:
    if (ota) (void)esp_ota_abort(ota);
    if (client) esp_http_client_cleanup(client);
    psa_hash_abort(&hash);
    free(chunk);
    free(redirect);
    set_status(C6_OTA_ERROR, failure, 0);
    ESP_LOGE(TAG, "install failed: %s", failure);
    c6_wake_resume();
    s_busy = false;
    vTaskDelete(NULL);
}

esp_err_t c6_ota_check_update(const char *version)
{
    if (version && version[0] && !fw_update_version_valid(version)) {
        set_status(C6_OTA_ERROR, "invalid-version", 0);
        return ESP_ERR_INVALID_ARG;
    }
    if (!net_wifi_is_connected(NULL, 0)) {
        set_status(C6_OTA_ERROR, "wifi-required", 0);
        return ESP_ERR_INVALID_STATE;
    }
    if (c6_voice_state() != C6_VOICE_IDLE) {
        set_status(C6_OTA_ERROR, "voice-busy", 0);
        return ESP_ERR_INVALID_STATE;
    }
    if (!claim_busy()) return ESP_ERR_INVALID_STATE;
    s_manifest_valid = false;
    snprintf(s_want_version, sizeof(s_want_version), "%s", version ? version : "");
    set_status(C6_OTA_CHECKING, "checking", 0);
    /* Park the wake word engine before allocating the TLS task stack. */
    c6_wake_pause();
    if (xTaskCreate(check_task, "c6_ota_chk", C6_OTA_TASK_STACK, NULL, 4, NULL) != pdPASS) {
        c6_wake_resume();
        set_status(C6_OTA_ERROR, "task-memory", 0);
        s_busy = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t c6_ota_install_update(void)
{
    if (!net_wifi_is_connected(NULL, 0) || c6_voice_state() != C6_VOICE_IDLE || !claim_busy()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_manifest_valid || !fw_update_manifest_url(&s_manifest, s_url, sizeof(s_url)) ||
        !memcmp(esp_app_get_description()->app_elf_sha256, s_manifest.elf_sha256, 32)) {
        s_busy = false;
        return ESP_ERR_INVALID_STATE;
    }
    set_status(C6_OTA_INSTALLING, "preparing", 0);
    c6_wake_pause();
    if (xTaskCreate(install_task, "c6_ota_inst", C6_OTA_TASK_STACK, NULL, 4, NULL) != pdPASS) {
        c6_wake_resume();
        set_status(C6_OTA_ERROR, "task-memory", 0);
        s_busy = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void c6_ota_log_status(void)
{
    c6_ota_status_t st;
    c6_ota_get_status(&st);
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    ESP_LOGI(TAG, "update: state=%s version=%s progress=%u detail=%s",
             c6_ota_state_name(st.state), st.version[0] ? st.version : "-",
             st.progress_percent, st.detail[0] ? st.detail : "-");
    ESP_LOGI(TAG, "slot: running=%s boot=%s next=%s app=%s (%s)",
             running ? running->label : "?", boot ? boot->label : "?",
             next ? next->label : "?", app->version, app->project_name);
}
