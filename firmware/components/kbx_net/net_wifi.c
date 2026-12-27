/*
 * kombify box - Wi-Fi station with two kept networks. Contract: net_wifi.h.
 *
 * Three records: the network that worked last, the other kept one, and a new
 * one that waits until the box has really joined it (it got an address).
 * Only then does it replace a kept network: the one with the same name (its
 * password changed), else the older one.
 *
 * Threads: callers, the event task and the esp_timer task share the state
 * under s_lock. Connecting and the flash write after a switch run on the
 * timer; the event task only decides.
 */
#include <stddef.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "kbx_nvs.h"
#include "nvs.h"

#include "bt_radio.h"
#include "net_wifi.h"

static const char *TAG = "net_wifi";

#define NET_NVS_NAMESPACE "net"
/* The network that worked last, as every image reads it: an image from before
 * the second network, back after a rollback or a pinned version, stays online. */
#define NET_NVS_KEY_SSID "wifi_ssid"
#define NET_NVS_KEY_PASS "wifi_pass"
#define NET_NVS_KEY_NETS "wifi_nets"    /* blob: nets_t, all three records at once */
#define NETS_VERSION     1U
/* The Wi-Fi driver kept its own copy of the last network here. */
#define DRIVER_NVS_NAMESPACE "nvs.net80211"

typedef struct {
    char ssid[33];
    char pass[65];
} net_t;

enum { NET_LAST, NET_OTHER, NET_WAITING, NET_COUNT };

typedef struct {
    uint32_t version;
    net_t net[NET_COUNT];
    char handover[32];          /* id of the waiting network if the account sent it */
    uint32_t handover_joined;   /* the box has joined that one since */
} nets_t;

typedef enum {
    LINK_IDLE,          /* nothing under way, or the timer starts the next try */
    LINK_TRYING,        /* esp_wifi_connect() called, no address yet */
    LINK_JOINED,
} link_t;

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_memory;
static EXT_RAM_BSS_ATTR nets_t s_nets;
static bool s_nets_loaded;
static bool s_nets_dirty;                  /* RAM is ahead of the flash */
static link_t s_link;
static int s_first;                        /* record tried first */
static int s_current;                      /* record of the running try or link */
static bool s_wifi_started = false;
static bool s_driver_inited = false;
static bool s_sta_netif_created = false;
static bool s_handlers_registered = false;
static bool s_enabled = true;              /* UI switch; credentials stay */
static volatile bool s_got_ip = false;
static char s_ip[16] = "";
static char s_ssid[33] = "";
static int s_retry = 0;                    /* failed tries since the last link or new network */
static esp_timer_handle_t s_timer = NULL;
static bool s_sntp_started;

/* Pause before a try in ms; the last step repeats forever. */
static const int k_backoff_ms[] = { 1000, 2000, 5000, 10000, 30000 };
#define TRIES_BEFORE_NEXT  2       /* a short outage does not change the network */
#define NEXT_NETWORK_MS    300
#define TRY_TIMEOUT_MS     25000   /* joined without an address counts as failed */

/* The first caller is net_wifi_init on the main task, before any other. */
static void lock(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutexStatic(&s_lock_memory);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void) { xSemaphoreGive(s_lock); }

/* ------------------------------------------------------- the records */

static bool same_net(const net_t *n, const char *ssid, const char *pass)
{
    return n->ssid[0] && !strcmp(n->ssid, ssid) && !strcmp(n->pass, pass);
}

static bool read_text(nvs_handle_t nvs, const char *key, char *out, size_t cap)
{
    if (nvs_get_str(nvs, key, out, &cap) == ESP_OK) return true;
    out[0] = '\0';
    return false;
}

static void load_nets(void)
{
    memset(&s_nets, 0, sizeof(s_nets));
    s_nets.version = NETS_VERSION;
    nvs_handle_t nvs;
    if (nvs_open(NET_NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;

    net_t single;
    const bool has_ssid = read_text(nvs, NET_NVS_KEY_SSID, single.ssid, sizeof(single.ssid)) && single.ssid[0];
    const bool has_pass = read_text(nvs, NET_NVS_KEY_PASS, single.pass, sizeof(single.pass));
    nets_t stored;
    bool cleared = false;
    size_t len = sizeof(stored);
    if (nvs_get_blob(nvs, NET_NVS_KEY_NETS, &stored, &len) == ESP_OK && len >= offsetof(nets_t, handover) &&
        stored.version == NETS_VERSION) {
        /* The blob without a handover is shorter. */
        if (len < sizeof(stored)) {
            memset(stored.handover, 0, sizeof(stored.handover));
            stored.handover_joined = 0;
        }
        for (int i = 0; i < NET_COUNT; i++) {
            stored.net[i].ssid[sizeof(stored.net[i].ssid) - 1] = '\0';
            stored.net[i].pass[sizeof(stored.net[i].pass) - 1] = '\0';
        }
        stored.handover[sizeof(stored.handover) - 1] = '\0';
        /* An image without the second network cleared the Wi-Fi: it stays cleared. */
        cleared = stored.net[NET_LAST].ssid[0] && !has_ssid && !has_pass;
        if (!cleared) s_nets = stored;
    }
    if (has_ssid && has_pass) {
        if (!s_nets.net[NET_LAST].ssid[0] && !s_nets.net[NET_WAITING].ssid[0]) {
            s_nets.net[NET_LAST] = single;
        } else {
            /* Such an image used another network meanwhile, or the power went
             * between the two writes of save_nets: that one is tried first. */
            s_first = NET_WAITING;
            for (int i = 0; i < NET_COUNT; i++) {
                if (same_net(&s_nets.net[i], single.ssid, single.pass)) s_first = i;
            }
            s_nets.net[s_first] = single;
        }
    }
    nvs_close(nvs);
    if (cleared && nvs_open(NET_NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_erase_key(nvs, NET_NVS_KEY_NETS) == ESP_OK) (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

/* The single record first and its name last, then all three at once: a power
 * cut in between leaves either state readable (load_nets). */
static esp_err_t save_nets(const nets_t *nets)
{
    const net_t *last = &nets->net[NET_LAST];
    nvs_handle_t nvs;
    ESP_RETURN_ON_ERROR(nvs_open(NET_NVS_NAMESPACE, NVS_READWRITE, &nvs), TAG, "nvs open");
    esp_err_t err = ESP_OK;
    net_t single;
    const bool unchanged = read_text(nvs, NET_NVS_KEY_SSID, single.ssid, sizeof(single.ssid)) &&
                           read_text(nvs, NET_NVS_KEY_PASS, single.pass, sizeof(single.pass)) &&
                           same_net(last, single.ssid, single.pass);
    if (last->ssid[0] && !unchanged) {
        err = nvs_erase_key(nvs, NET_NVS_KEY_SSID);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        if (err == ESP_OK) err = nvs_set_str(nvs, NET_NVS_KEY_PASS, last->pass);
        if (err == ESP_OK) err = nvs_set_str(nvs, NET_NVS_KEY_SSID, last->ssid);
    }
    if (err == ESP_OK) err = nvs_set_blob(nvs, NET_NVS_KEY_NETS, nets, sizeof(*nets));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

/* The box has an address on record `joined`: it becomes the one tried first. */
static void keep_joined(int joined)
{
    if (joined == NET_LAST) return;
    net_t *net = s_nets.net;
    const net_t now = net[joined];
    if (joined == NET_WAITING) {
        /* Same name: the password changed, the earlier record is dead. Else the
         * older network goes. */
        if (strcmp(net[NET_LAST].ssid, now.ssid) != 0) net[NET_OTHER] = net[NET_LAST];
        memset(&net[NET_WAITING], 0, sizeof(net[NET_WAITING]));
        s_nets.handover_joined = s_nets.handover[0] != 0;
    } else {
        net[NET_OTHER] = net[NET_LAST];
    }
    net[NET_LAST] = now;
    s_nets_dirty = true;
}

/* ------------------------------------------------------- connecting */

/* The records in the order they are tried. The waiting one comes before the
 * older one: a new password must not lose against a second network in reach. */
static int try_order(int order[NET_COUNT])
{
    static const int k_order[NET_COUNT] = { NET_LAST, NET_WAITING, NET_OTHER };
    int n = 0;
    if (s_nets.net[s_first].ssid[0]) order[n++] = s_first;
    for (int i = 0; i < NET_COUNT; i++) {
        if (k_order[i] != s_first && s_nets.net[k_order[i]].ssid[0]) order[n++] = k_order[i];
    }
    return n;
}

/* Record for try number s_retry, or -1; *pause_ms is the time before it. Each
 * network gets TRIES_BEFORE_NEXT tries, then they take turns with a growing
 * pause between the rounds. */
static int next_try(int *pause_ms)
{
    int order[NET_COUNT];
    const int n = try_order(order);
    const int steps = (int)(sizeof(k_backoff_ms) / sizeof(k_backoff_ms[0]));
    if (!n) return -1;
    if (s_retry < n * TRIES_BEFORE_NEXT) {
        const int again = s_retry % TRIES_BEFORE_NEXT;
        *pause_ms = again || !s_retry ? k_backoff_ms[again] : NEXT_NETWORK_MS;
        return order[s_retry / TRIES_BEFORE_NEXT];
    }
    const int later = s_retry - n * TRIES_BEFORE_NEXT;
    const int step = TRIES_BEFORE_NEXT + later / n;
    *pause_ms = later % n ? NEXT_NETWORK_MS : k_backoff_ms[step < steps ? step : steps - 1];
    return order[later % n];
}

static void run_timer(int ms)
{
    if (!s_timer) return;
    esp_timer_stop(s_timer);
    esp_timer_start_once(s_timer, (uint64_t)ms * 1000);
}

static void plan_try(int reason)
{
    int pause_ms;
    s_link = LINK_IDLE;
    if (next_try(&pause_ms) < 0) return;
    ESP_LOGW(TAG, "disconnected (reason %d), reconnect in %d ms (attempt %d)", reason, pause_ms, s_retry + 1);
    run_timer(pause_ms);
}

static void start_try(void)
{
    int pause_ms;
    const int index = next_try(&pause_ms);
    if (index < 0) return;
    const net_t *net = &s_nets.net[index];
    wifi_config_t cfg = { 0 };
    memcpy(cfg.sta.ssid, net->ssid, strnlen(net->ssid, sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, net->pass, strnlen(net->pass, sizeof(cfg.sta.password)));
    cfg.sta.threshold.authmode = net->pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    s_current = index;
    strlcpy(s_ssid, net->ssid, sizeof(s_ssid));
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err == ESP_OK) err = esp_wifi_connect();
    memset(&cfg, 0, sizeof(cfg));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "connect: %s", esp_err_to_name(err));
        (void)esp_wifi_disconnect();
        s_retry++;
        plan_try(0);
        return;
    }
    s_link = LINK_TRYING;
    run_timer(TRY_TIMEOUT_MS);
}

static void timer_cb(void *arg)
{
    lock();
    if (s_nets_dirty) {
        const esp_err_t err = save_nets(&s_nets);
        s_nets_dirty = false;       /* the next switch writes everything again */
        if (err != ESP_OK) ESP_LOGE(TAG, "networks not saved: %s", esp_err_to_name(err));
        else ESP_LOGI(TAG, "networks saved: kept=%d", s_nets.net[NET_OTHER].ssid[0] ? 2 : 1);
    }
    /* Armed again while this call waited for the lock: that one counts. */
    if (s_enabled && s_wifi_started && !esp_timer_is_active(s_timer)) {
        if (s_link == LINK_TRYING) {
            /* No address in time. The event of this disconnect is ignored. */
            (void)esp_wifi_disconnect();
            s_retry++;
            plan_try(0);
        } else if (s_link == LINK_IDLE) {
            start_try();
        }
    }
    unlock();
}

/* Tries the networks from `first` on, at once. */
static void restart_tries(int first)
{
    s_first = first;
    s_retry = 0;
    s_got_ip = false;
    s_link = LINK_IDLE;
    strlcpy(s_ssid, s_nets.net[first].ssid, sizeof(s_ssid));
}

/* False for a late address of a link the box itself has left. */
static bool linked_to(const char *ssid)
{
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
           !strncmp((const char *)ap.ssid, ssid, sizeof(ap.ssid));
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    lock();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_enabled && s_link == LINK_IDLE) run_timer(1);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
        s_got_ip = false;
        /* LINK_IDLE: the box itself disconnected (radio off, credentials
         * cleared, another network) and the timer knows what comes next. */
        if (s_link != LINK_IDLE) {
            if (s_link == LINK_TRYING) s_retry++;
            else restart_tries(NET_LAST);
            plan_try(ev ? ev->reason : 0);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && s_link != LINK_IDLE &&
               linked_to(s_ssid)) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_got_ip = true;
        s_retry = 0;
        ESP_LOGI(TAG, "connected @ %s", s_ip);
        if (s_link == LINK_TRYING) {
            s_link = LINK_JOINED;
            keep_joined(s_current);
            s_first = s_current = NET_LAST;
            esp_timer_stop(s_timer);
            if (s_nets_dirty) run_timer(1);
        }
        /* Account-token expiry and certificate validation need a real clock.
         * Initialization is nonblocking; Cloud auth waits before using TLS. */
        if (!s_sntp_started) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            config.wait_for_sync = false;
            esp_err_t err = esp_netif_sntp_init(&config);
            s_sntp_started = err == ESP_OK;
            if (err != ESP_OK) ESP_LOGW(TAG, "time sync init: %s", esp_err_to_name(err));
        }
    }
    unlock();
}

static void drop_driver_copy(void)
{
    nvs_handle_t nvs;
    if (nvs_open(DRIVER_NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    size_t used = 0;
    if (nvs_get_used_entry_count(nvs, &used) == ESP_OK && used) {
        const esp_err_t err = nvs_erase_all(nvs);
        if (err == ESP_OK) (void)nvs_commit(nvs);
        ESP_LOGI(TAG, "driver copy of the Wi-Fi erased: %s", esp_err_to_name(err));
    }
    nvs_close(nvs);
}

static esp_err_t ensure_wifi_driver(void)
{
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (s_driver_inited && esp_wifi_get_mode(&mode) == ESP_OK) {
        return ESP_OK;
    }

    /* The one shared NVS init (kbx_nvs.h, docs/at-rest-credentials.md):
     * app_main already ran it before board probe/i18n, so encrypted builds
     * secure-init through the HMAC scheme and plain builds init plainly;
     * this call only returns that stored result. Fail closed on error:
     * never erase here (that would destroy the stored pairing and Wi-Fi
     * credentials) and never fall back to a plaintext init. */
    esp_err_t err = kbx_nvs_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "nvs init: %s", esp_err_to_name(err));
        return err;
    }
    /* Before anything can fail: a later KBX wifi keeps what is stored. */
    if (!s_nets_loaded) {
        load_nets();
        s_nets_loaded = true;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "netif: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s", esp_err_to_name(err));
        return err;
    }
    if (!s_sta_netif_created) {
        if (esp_netif_create_default_wifi_sta() != NULL) {
            s_sta_netif_created = true;
        }
    }
    if (!s_timer) {
        const esp_timer_create_args_t timer_args = {
            .callback = timer_cb,
            .name = "wifi_reconnect",
        };
        ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_timer), TAG, "timer");
    }

    /* The records above are the only copy of a password: the driver neither
     * writes the flash on every change of network nor keeps an old one there. */
    drop_driver_copy();
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    init_cfg.nvs_enable = 0;
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "wifi_init: %s int=%u largest=%u",
                 esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return err;
    }
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    /* Once: registering waits for a running handler, which waits for s_lock. */
    if (!s_handlers_registered) {
        err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "wifi handler: %s", esp_err_to_name(err));
            return err;
        }
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ip handler: %s", esp_err_to_name(err));
            return err;
        }
        s_handlers_registered = true;
    }
    s_driver_inited = true;
    return ESP_OK;
}

/* Starts the radio, or leaves the running link, and tries the networks from
 * `first` on. */
static esp_err_t start_tries(int first)
{
    ESP_RETURN_ON_ERROR(ensure_wifi_driver(), TAG, "wifi driver");
    restart_tries(first);
    s_enabled = true;
    if (s_wifi_started) {
        (void)esp_wifi_disconnect();
        run_timer(NEXT_NETWORK_MS);
        return ESP_OK;
    }
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_mode: %s int=%u largest=%u",
                 esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return err;
    }
    err = esp_wifi_start();
    if (err == ESP_ERR_WIFI_CONN) {
        /* Driver already running; STA_START will not fire again. */
        run_timer(NEXT_NETWORK_MS);
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start: %s", esp_err_to_name(err));
        return err;
    }
    s_wifi_started = true;
    return ESP_OK;
}

/* Leaves the network and stops the radio; the records stay. */
static void stop_radio(void)
{
    s_link = LINK_IDLE;
    s_got_ip = false;
    s_retry = 0;
    s_first = NET_LAST;
    if (s_timer) {
        esp_timer_stop(s_timer);
        if (s_nets_dirty) run_timer(1);    /* a switch that is not in flash yet */
    }
    if (s_wifi_started) {
        (void)esp_wifi_disconnect();
        (void)esp_wifi_stop();
        s_wifi_started = false;
    }
}

esp_err_t net_wifi_init(void)
{
    lock();
    esp_err_t err = ensure_wifi_driver();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi driver at boot failed (%s) - CDC wifi can retry",
                 esp_err_to_name(err));
        err = ESP_OK;
    } else {
        int order[NET_COUNT];
        const int count = try_order(order);
        if (count) {
            ESP_LOGI(TAG, "credentials found in NVS, connecting");
            err = start_tries(order[0]);
        } else {
            ESP_LOGI(TAG, "no Wi-Fi credentials - USB-only (provision with KBX wifi <ssid>|<pass>)");
        }
    }
    unlock();
    return err;
}

/* A waiting network that goes unjoined takes its handover with it. */
static void drop_waiting(nets_t *nets)
{
    memset(&nets->net[NET_WAITING], 0, sizeof(nets->net[NET_WAITING]));
    if (!nets->handover_joined) memset(nets->handover, 0, sizeof(nets->handover));
}

/* `handover`: the id of a network the account sent, NULL for the console. */
static esp_err_t take_network(const char *ssid, const char *password, const char *handover)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || (password && strlen(password) > 64)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!password) {
        password = "";
    }

    lock();
    nets_t next = s_nets;
    next.version = NETS_VERSION;
    int first = NET_WAITING;
    for (int i = 0; i < NET_WAITING; i++) {
        if (same_net(&next.net[i], ssid, password)) first = i;
    }
    const bool linked = s_link == LINK_JOINED && s_current == first;
    /* A handover counts once the box is on that network: a kept one it is not
     * on now has to be joined again. */
    if (handover && !linked) first = NET_WAITING;
    if (first == NET_WAITING) {
        drop_waiting(&next);
        strlcpy(next.net[NET_WAITING].ssid, ssid, sizeof(next.net[NET_WAITING].ssid));
        strlcpy(next.net[NET_WAITING].pass, password, sizeof(next.net[NET_WAITING].pass));
    } else if (!strcmp(next.net[NET_WAITING].ssid, ssid)) {
        /* Back to the password the box already knows: the new one was wrong. */
        drop_waiting(&next);
    }
    if (handover) {
        strlcpy(next.handover, handover, sizeof(next.handover));
        next.handover_joined = linked;
    }
    esp_err_t err = save_nets(&next);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs write: %s", esp_err_to_name(err));
    } else {
        s_nets = next;
        s_nets_dirty = false;
        if (linked) {
            ESP_LOGI(TAG, "already connected to it");
        } else {
            ESP_LOGI(TAG, "credentials saved, connecting");
            err = start_tries(first);
        }
    }
    memset(&next, 0, sizeof(next));
    unlock();
    return err;
}

esp_err_t net_wifi_set_credentials(const char *ssid, const char *password)
{
    return take_network(ssid, password, NULL);
}

esp_err_t net_wifi_hand_over(const char *id, const char *ssid, const char *password)
{
    if (!id || !id[0] || strlen(id) >= sizeof(s_nets.handover)) return ESP_ERR_INVALID_ARG;
    return take_network(ssid, password, id);
}

net_wifi_handover_t net_wifi_handover(const char *id)
{
    lock();
    const net_wifi_handover_t state = strcmp(s_nets.handover, id) != 0 || !id[0] ? NET_WIFI_HANDOVER_NONE
                                      : s_nets.handover_joined ? NET_WIFI_HANDOVER_JOINED
                                                               : NET_WIFI_HANDOVER_WAITING;
    unlock();
    return state;
}

esp_err_t net_wifi_clear_credentials(void)
{
    lock();
    memset(&s_nets, 0, sizeof(s_nets));
    s_nets_dirty = false;
    stop_radio();
    s_ssid[0] = '\0';
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NET_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_erase_key(nvs, NET_NVS_KEY_NETS);
        nvs_erase_key(nvs, NET_NVS_KEY_SSID);
        nvs_erase_key(nvs, NET_NVS_KEY_PASS);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    unlock();
    if (err != ESP_OK) ESP_LOGE(TAG, "credentials not cleared: %s", esp_err_to_name(err));
    else ESP_LOGI(TAG, "credentials cleared, Wi-Fi stopped");
    return err;
}

bool net_wifi_is_connected(char *ip_out, size_t ip_out_len)
{
    if (ip_out && ip_out_len > 0) {
        strlcpy(ip_out, s_got_ip ? s_ip : "", ip_out_len);
    }
    return s_got_ip;
}

void net_wifi_set_low_latency(bool on)
{
    static int s_mode = -1;
    if (!s_got_ip || bt_radio_is_enabled()) return;
    int want = on ? 1 : 0;
    if (want == s_mode) return;
    esp_err_t err = esp_wifi_set_ps(on ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
    s_mode = want;                       /* one attempt per change, also when it fails */
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "power save %s", on ? "off for the voice turn" : "on (modem sleep)");
    } else {
        ESP_LOGW(TAG, "power save change failed: %s", esp_err_to_name(err));
    }
}

const char *net_wifi_ssid(void)
{
    return s_ssid;
}

esp_err_t net_wifi_set_enabled(bool enabled)
{
    lock();
    esp_err_t err = ESP_OK;
    if (enabled == s_enabled) {
        unlock();
        return err;
    }
    s_enabled = enabled;
    int order[NET_COUNT];
    if (!enabled) {
        stop_radio();
        ESP_LOGI(TAG, "Wi-Fi radio off (credentials kept)");
    } else if (!try_order(order)) {
        ESP_LOGI(TAG, "Wi-Fi radio on, but no credentials (KBX wifi <ssid>|<pass>)");
    } else {
        err = start_tries(order[0]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi radio on: start failed: %s", esp_err_to_name(err));
            s_enabled = false;
        } else {
            ESP_LOGI(TAG, "Wi-Fi radio on, connecting");
        }
    }
    unlock();
    return err;
}

bool net_wifi_is_enabled(void)
{
    return s_enabled;
}

void net_wifi_release_ram(void)
{
    lock();
    stop_radio();
    if (s_driver_inited) {
        (void)esp_wifi_deinit();
        s_driver_inited = false;
    }
    unlock();
    ESP_LOGI(TAG, "wifi driver released (OTA RAM)");
}

/* The answer to `KBX wifi?` and the only line with the name of a network. */
void net_wifi_log_status(void)
{
    lock();
    const net_t *waiting = &s_nets.net[NET_WAITING];
    const int kept = (s_nets.net[NET_LAST].ssid[0] != 0) + (s_nets.net[NET_OTHER].ssid[0] != 0);
    ESP_LOGI(TAG, "networks: kept=%d waiting=%d", kept, waiting->ssid[0] != 0);
    if (!s_ssid[0]) {
        ESP_LOGI(TAG, "status: no credentials (KBX wifi <ssid>|<pass>)");
    } else if (s_got_ip && !strcmp(waiting->ssid, s_ssid)) {
        /* Never "connected to": the caller of KBX wifi would take the new
         * password for a working one. */
        ESP_LOGI(TAG, "status: still on the earlier password of %s, IP %s; the new one waits", s_ssid, s_ip);
    } else if (s_got_ip) {
        ESP_LOGI(TAG, "status: connected to %s, IP %s", s_ssid, s_ip);
    } else {
        ESP_LOGI(TAG, "status: configured for %s, not connected (attempt %d)", s_ssid, s_retry);
    }
    unlock();
}
