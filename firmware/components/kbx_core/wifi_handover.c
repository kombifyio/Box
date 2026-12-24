/*
 * kombify box - a changed home Wi-Fi from the account. Contract: wifi_handover.h.
 *
 * The sealed text is a compact JWE: ECDH-ES with P-256 used directly as the
 * AES-256-GCM key (RFC 7518 section 4.6), so its second part is empty.
 */
#include "wifi_handover.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "nvs.h"
#include "psa/crypto.h"

#include "net_wifi.h"
#include "secure_zero.h"

static const char *TAG = "wifi_handover";

#define NVS_NS         "kbx_wifi_key"
#define NVS_KEY_SCALAR "p256"          /* blob: the private key, 32 bytes */
#define NVS_KEY_LAST   "last"          /* id of the last handover this box took or refused */
#define SCALAR_LEN     32
#define POINT_LEN      65              /* 0x04 | x | y */
#define IV_LEN         12
#define TAG_LEN        16
#define COORD_CAP      44              /* base64url of 32 bytes and the end */
#define ID_LEN         28              /* "who_" and 24 hex digits */
#define SEALED_MAX     2048
#define CLOCK_SET      1700000000

static char s_x[COORD_CAP], s_y[COORD_CAP];   /* the public key, "" until it is loaded */
static char s_last[ID_LEN + 1];
static bool s_loaded;
static char *s_sealed;                        /* waits for wifi_handover_apply */
static char s_sealed_id[ID_LEN + 1];

/* ------------------------------------------------------- base64url */

static const char k_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

static void b64_encode(const uint8_t *in, size_t len, char *out)
{
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < len; i++) {
        bits = (bits << 8) | in[i];
        for (have += 8; have >= 6; have -= 6) *out++ = k_b64[(bits >> (have - 6)) & 63];
    }
    if (have) *out++ = k_b64[(bits << (6 - have)) & 63];
    *out = '\0';
}

/* Number of bytes, or -1 for another character or too little room. */
static int b64_decode(const char *in, size_t len, uint8_t *out, size_t cap)
{
    uint32_t bits = 0;
    int have = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const char *at = in[i] ? strchr(k_b64, in[i]) : NULL;
        if (!at) return -1;
        bits = (bits << 6) | (uint32_t)(at - k_b64);
        have += 6;
        if (have >= 8) {
            have -= 8;
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(bits >> have);
        }
    }
    return (int)n;
}

/* -------------------------------------------------------- the key */

static void key_attributes(psa_key_attributes_t *attr)
{
    *attr = psa_key_attributes_init();
    psa_set_key_type(attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(attr, 256);
    psa_set_key_algorithm(attr, PSA_ALG_ECDH);
    psa_set_key_usage_flags(attr, PSA_KEY_USAGE_DERIVE | PSA_KEY_USAGE_EXPORT);
}

static bool read_scalar(uint8_t scalar[SCALAR_LEN])
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) return false;
    size_t len = SCALAR_LEN;
    const bool ok = nvs_get_blob(nvs, NVS_KEY_SCALAR, scalar, &len) == ESP_OK && len == SCALAR_LEN;
    len = sizeof(s_last);
    if (nvs_get_str(nvs, NVS_KEY_LAST, s_last, &len) != ESP_OK) s_last[0] = '\0';
    nvs_close(nvs);
    return ok;
}

static esp_err_t store(const uint8_t *scalar, const char *last)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    if (scalar) err = nvs_set_blob(nvs, NVS_KEY_SCALAR, scalar, SCALAR_LEN);
    if (err == ESP_OK && last) err = nvs_set_str(nvs, NVS_KEY_LAST, last);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

/* The box's key pair; made and stored at the first call. */
static bool open_key(psa_key_id_t *key)
{
    uint8_t scalar[SCALAR_LEN];
    psa_key_attributes_t attr;
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    key_attributes(&attr);
    bool ok = read_scalar(scalar) && psa_import_key(&attr, scalar, sizeof(scalar), key) == PSA_SUCCESS;
    if (!ok && psa_generate_key(&attr, key) == PSA_SUCCESS) {
        size_t len = 0;
        ok = psa_export_key(*key, scalar, sizeof(scalar), &len) == PSA_SUCCESS && len == SCALAR_LEN &&
             store(scalar, NULL) == ESP_OK;
        if (!ok) psa_destroy_key(*key);
    }
    secure_zero(scalar, sizeof(scalar));
    return ok;
}

static bool load(void)
{
    if (s_loaded) return s_x[0] != '\0';
    s_loaded = true;               /* one try: without a key the box reports none */
    psa_key_id_t key;
    if (!open_key(&key)) {
        ESP_LOGW(TAG, "no key for a Wi-Fi from the account");
        return false;
    }
    uint8_t point[POINT_LEN];
    size_t len = 0;
    if (psa_export_public_key(key, point, sizeof(point), &len) == PSA_SUCCESS && len == POINT_LEN) {
        b64_encode(point + 1, 32, s_x);
        b64_encode(point + 33, 32, s_y);
    }
    psa_destroy_key(key);
    return s_x[0] != '\0';
}

/* ---------------------------------------------------- the check-in */

static const char *outcome(void)
{
    if (!s_last[0]) return NULL;
    switch (net_wifi_handover(s_last)) {
    case NET_WIFI_HANDOVER_JOINED:  return "joined";
    case NET_WIFI_HANDOVER_WAITING: return "waiting";
    default:                        return "failed";
    }
}

void wifi_handover_member(char *out, size_t cap)
{
    out[0] = '\0';
    if (!load()) return;
    const char *state = outcome();
    const int n = snprintf(out, cap,
                           ",\"wifi_handover\":{\"key\":{\"kty\":\"EC\",\"crv\":\"P-256\",\"x\":\"%s\",\"y\":\"%s\"}"
                           "%s%s%s%s%s}",
                           s_x, s_y, state ? ",\"result\":{\"handover_id\":\"" : "", state ? s_last : "",
                           state ? "\",\"state\":\"" : "", state ? state : "", state ? "\"}" : "");
    if (n < 0 || (size_t)n >= cap) out[0] = '\0';
}

uint32_t wifi_handover_mark(void)
{
    uint32_t h = 2166136261u;
    const char *state = outcome();
    if (!state) return 0;
    for (const char *p = s_last; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return h ^ (uint32_t)state[0];
}

static bool valid_id(const char *id)
{
    return strlen(id) == ID_LEN && !strncmp(id, "who_", 4) && strspn(id + 4, "0123456789abcdef") == ID_LEN - 4;
}

static void drop_sealed(void)
{
    free(s_sealed);
    s_sealed = NULL;
}

void wifi_handover_note(const cJSON *answer)
{
    const cJSON *pending = cJSON_GetObjectItemCaseSensitive(answer, "pending_wifi_handover");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(pending, "handover_id");
    const cJSON *sealed = cJSON_GetObjectItemCaseSensitive(pending, "sealed");
    if (!cJSON_IsString(id) || !cJSON_IsString(sealed) || !valid_id(id->valuestring)) return;
    /* The Gateway repeats it until it has the outcome, which this check-in or
     * the next one reports. */
    if (!strcmp(id->valuestring, s_last) || strlen(sealed->valuestring) > SEALED_MAX) return;
    drop_sealed();
    s_sealed = strdup(sealed->valuestring);
    strlcpy(s_sealed_id, id->valuestring, sizeof(s_sealed_id));
}

/* ------------------------------------------------------- opening */

static bool text_is(const cJSON *object, const char *name, const char *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) && !strcmp(item->valuestring, value);
}

static bool coordinate(const cJSON *epk, const char *name, uint8_t out[32])
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(epk, name);
    return cJSON_IsString(item) && b64_decode(item->valuestring, strlen(item->valuestring), out, 32) == 32;
}

/* The sender's one-time public key from the protected header. */
static bool sender_point(const char *header, size_t len, uint8_t point[POINT_LEN])
{
    char text[512];
    const int n = b64_decode(header, len, (uint8_t *)text, sizeof(text) - 1);
    if (n <= 0) return false;
    cJSON *root = cJSON_ParseWithLength(text, (size_t)n);
    const cJSON *epk = cJSON_GetObjectItemCaseSensitive(root, "epk");
    point[0] = 0x04;
    const bool ok = text_is(root, "alg", "ECDH-ES") && text_is(root, "enc", "A256GCM") &&
                    text_is(root, "typ", "kombify.wifi-handover.v1") && text_is(epk, "kty", "EC") &&
                    text_is(epk, "crv", "P-256") && coordinate(epk, "x", point + 1) && coordinate(epk, "y", point + 33);
    cJSON_Delete(root);
    return ok;
}

/* Concat KDF, one round: the AES key for the sender's point. `*later`: the
 * box itself could not do it now. */
static bool content_key(const uint8_t point[POINT_LEN], uint8_t out[32], bool *later)
{
    /* AlgorithmID with its length, two empty party infos, 256 bits. */
    static const uint8_t k_round[4] = { 0, 0, 0, 1 };
    static const uint8_t k_info[] = { 0, 0, 0, 7, 'A', '2', '5', '6', 'G', 'C', 'M',
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0 };
    psa_key_id_t key;
    if (!open_key(&key)) {
        *later = true;
        return false;
    }
    uint8_t shared[32];
    size_t len = 0;
    bool ok = psa_raw_key_agreement(PSA_ALG_ECDH, key, point, POINT_LEN, shared, sizeof(shared), &len) == PSA_SUCCESS &&
              len == sizeof(shared);
    psa_destroy_key(key);
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    ok = ok && psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS &&
         psa_hash_update(&op, k_round, sizeof(k_round)) == PSA_SUCCESS &&
         psa_hash_update(&op, shared, sizeof(shared)) == PSA_SUCCESS &&
         psa_hash_update(&op, k_info, sizeof(k_info)) == PSA_SUCCESS &&
         psa_hash_finish(&op, out, 32, &len) == PSA_SUCCESS && len == 32;
    psa_hash_abort(&op);
    secure_zero(shared, sizeof(shared));
    return ok;
}

/* The plaintext as a string (caller wipes and frees), or NULL. */
static char *open_sealed(const char *jwe, size_t *size, bool *later)
{
    const char *part[5] = { jwe };
    size_t len[5];
    for (int i = 1; i < 5; i++) {
        const char *dot = strchr(part[i - 1], '.');
        if (!dot) return NULL;
        len[i - 1] = (size_t)(dot - part[i - 1]);
        part[i] = dot + 1;
    }
    len[4] = strlen(part[4]);
    uint8_t point[POINT_LEN], iv[IV_LEN], cek[32];
    if (len[1] || b64_decode(part[2], len[2], iv, sizeof(iv)) != IV_LEN || !sender_point(part[0], len[0], point)) {
        return NULL;
    }
    /* PSA takes the ciphertext with the tag behind it. */
    const size_t cap = len[3] + TAG_LEN;
    uint8_t *cipher = malloc(cap);
    char *plain = calloc(1, cap);
    if (!cipher || !plain) *later = true;
    int n = cipher && plain ? b64_decode(part[3], len[3], cipher, cap - TAG_LEN) : -1;
    bool ok = n > 0 && b64_decode(part[4], len[4], cipher + n, TAG_LEN) == TAG_LEN && content_key(point, cek, later);
    if (ok) {
        psa_key_attributes_t attr = psa_key_attributes_init();
        psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attr, 256);
        psa_set_key_algorithm(&attr, PSA_ALG_GCM);
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
        psa_key_id_t key;
        ok = psa_import_key(&attr, cek, sizeof(cek), &key) == PSA_SUCCESS;
        if (ok) {
            ok = psa_aead_decrypt(key, PSA_ALG_GCM, iv, sizeof(iv), (const uint8_t *)part[0], len[0], cipher,
                                  (size_t)n + TAG_LEN, (uint8_t *)plain, cap - 1, size) == PSA_SUCCESS;
            psa_destroy_key(key);
        }
        secure_zero(cek, sizeof(cek));
    }
    free(cipher);
    if (!ok) {
        free(plain);
        return NULL;
    }
    return plain;
}

/* NULL when the network waits or has joined, else why not. `*later`: worth
 * another try, the text itself is not at fault. */
static const char *take(const char *device_id, bool *later)
{
    size_t size = 0;
    char *plain = open_sealed(s_sealed, &size, later);
    if (!plain) return "not readable";
    cJSON *root = cJSON_ParseWithLength(plain, size);
    secure_zero(plain, size);
    free(plain);
    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    cJSON *password = cJSON_GetObjectItemCaseSensitive(root, "password");
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(root, "exp");
    const time_t now = time(NULL);
    const char *why = NULL;
    if (!text_is(root, "device_id", device_id)) why = "for another device";
    else if (!cJSON_IsNumber(exp) || (now > CLOCK_SET && exp->valuedouble <= (double)now)) why = "expired";
    else if (!cJSON_IsString(ssid) || !cJSON_IsString(password)) why = "not accepted";
    else {
        const esp_err_t err = net_wifi_hand_over(s_sealed_id, ssid->valuestring, password->valuestring);
        /* Kept, even when the radio did not start the try: it waits. */
        if (err != ESP_OK && net_wifi_handover(s_sealed_id) == NET_WIFI_HANDOVER_NONE) {
            why = "not accepted";
            *later = err != ESP_ERR_INVALID_ARG;
        }
    }
    if (cJSON_IsString(ssid)) secure_zero(ssid->valuestring, strlen(ssid->valuestring));
    if (cJSON_IsString(password)) secure_zero(password->valuestring, strlen(password->valuestring));
    cJSON_Delete(root);
    return why;
}

void wifi_handover_apply(const char *device_id)
{
    if (!s_sealed) return;
    /* Taken before a power cut and only the id is missing: nothing to do again. */
    bool later = false;
    const char *why = net_wifi_handover(s_sealed_id) == NET_WIFI_HANDOVER_NONE ? take(device_id, &later) : NULL;
    if (why && later) {
        /* No outcome: the Gateway sends it again with the next check-in. */
        drop_sealed();
        ESP_LOGW(TAG, "Wi-Fi from the account not taken yet");
        return;
    }
    strlcpy(s_last, s_sealed_id, sizeof(s_last));
    drop_sealed();
    if (why) ESP_LOGW(TAG, "Wi-Fi from the account refused: %s", why);
    else ESP_LOGI(TAG, "Wi-Fi from the account taken");
    const esp_err_t err = store(NULL, s_last);
    if (err != ESP_OK) ESP_LOGW(TAG, "handover id not saved: %s", esp_err_to_name(err));
}
