/* TLS client transport with TLS 1.3 resumption and one pre-connected socket.
 * See kbx_tls.h for what it is for. Built on esp-tls exactly like the stock
 * SSL transport (transport_ssl.c, ESP-IDF v6.0.3): same certificate bundle,
 * same poll/read/write semantics and error mapping, so esp_http_client and
 * the WebSocket transport see no difference except the handshake time.
 *
 * esp_transport_internal.h is private to tcp_transport. It is needed for the
 * two fields the public API cannot set: _get_socket (the WebSocket transport
 * polls its parent's socket on close) and foundation (the error container
 * esp_http_client reads). Pinned to the ESP-IDF version in Dockerfile.ci. */

#include "kbx_tls.h"

#include "sdkconfig.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_transport_internal.h"
#include "mbedtls/ssl.h"

#if !CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
#error "kbx_tls needs CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS (sdkconfig.defaults)"
#endif

static const char *TAG = "kbx_tls";

#define HOST_MAX 64
#define TICKET_MAX 4096           /* a serialized TLS 1.3 session is ~300 B */
#define CAPTURE_READS 8           /* reads that look for a new ticket */
#define PC_TIMEOUT_MS 10000       /* handshake budget of a pre-connection */
#define PC_PARK_US (8LL * 1000 * 1000) /* unused pre-connection is closed */
#define PC_STACK 16384            /* same as net_ws, which runs full handshakes */
#define PC_PRIO 5

/* One connection per transport handle. */
typedef struct {
    char tag[8];
    char host[HOST_MAX];
    esp_tls_t *tls;
    int sockfd;
    uint8_t capture_left;
    int32_t connect_ms;
} kt_conn_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

/* Newest session ticket, serialized (mbedtls_ssl_session_save), for one host:
 * the voice path talks to one host (api.kombify.io). */
static uint8_t *s_ticket;
static size_t s_ticket_len;
static char s_ticket_host[HOST_MAX];

typedef enum { PC_IDLE, PC_DIALING, PC_READY } pc_state_t;
static struct {
    pc_state_t state;
    bool cancel;      /* DIALING: discard the result */
    bool in_flight;   /* the task is in the handshake */
    char host[HOST_MAX];
    int port;
    char for_tag[8];  /* the only transport that may take it */
    esp_tls_t *tls;   /* READY */
    int64_t ready_us;
    int32_t dial_ms;
    bool offered;
} s_pc;
static TaskHandle_t s_pc_task;

static void *psram_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

/* ---- ticket store ------------------------------------------------------ */

/* A private copy for one handshake (esp-tls copies it into the context). */
static esp_tls_client_session_t *ticket_load(const char *host)
{
    esp_tls_client_session_t *s = NULL;
    pthread_mutex_lock(&s_lock);
    if (s_ticket && strcmp(host, s_ticket_host) == 0) {
        s = calloc(1, sizeof(*s));
        if (s) {
            mbedtls_ssl_session_init(&s->saved_session);
            if (mbedtls_ssl_session_load(&s->saved_session, s_ticket, s_ticket_len) != 0) {
                mbedtls_ssl_session_free(&s->saved_session);
                free(s);
                s = NULL;
                free(s_ticket); /* unreadable: forget it */
                s_ticket = NULL;
                s_ticket_len = 0;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    return s;
}

/* esp-tls keeps the newest NewSessionTicket of a connection once a read has
 * processed it (TLS 1.3 sends tickets after the handshake). */
static void ticket_capture(kt_conn_t *c)
{
    esp_tls_client_session_t *s = esp_tls_get_client_session(c->tls);
    if (!s) return;
    size_t len = 0;
    uint8_t *buf = NULL;
    if (mbedtls_ssl_session_save(&s->saved_session, NULL, 0, &len) == MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL &&
        len > 0 && len <= TICKET_MAX && (buf = psram_alloc(len)) != NULL &&
        mbedtls_ssl_session_save(&s->saved_session, buf, len, &len) == 0) {
        pthread_mutex_lock(&s_lock);
        free(s_ticket);
        s_ticket = buf;
        s_ticket_len = len;
        strlcpy(s_ticket_host, c->host, sizeof(s_ticket_host));
        pthread_mutex_unlock(&s_lock);
        buf = NULL;
        c->capture_left = 0;
        ESP_LOGD(TAG, "%s: session ticket kept (%u B)", c->tag, (unsigned)len);
    }
    free(buf);
    esp_tls_free_client_session(s);
}

/* ---- handshake --------------------------------------------------------- */

/* Full or resumed handshake to host:port. t (may be NULL) receives the error. */
static esp_tls_t *tls_dial(const char *host, int port, int timeout_ms, bool *offered,
                           esp_transport_handle_t t)
{
    *offered = false;
    esp_tls_t *tls = esp_tls_init();
    if (!tls) {
        if (t) capture_tcp_transport_error(t, ERR_TCP_TRANSPORT_NO_MEM);
        return NULL;
    }
    /* Keep-alive holds NAT state and finds a dead peer of an idle connection. */
    tls_keep_alive_cfg_t keep_alive = {
        .keep_alive_enable = true,
        .keep_alive_idle = 20,
        .keep_alive_interval = 5,
        .keep_alive_count = 3,
    };
    esp_tls_client_session_t *session = ticket_load(host);
    esp_tls_cfg_t cfg = {
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_cfg = &keep_alive,
        .client_session = session,
    };
    *offered = session != NULL;
    int ret = esp_tls_conn_new_sync(host, (int)strlen(host), port, &cfg, tls);
    esp_tls_free_client_session(session);
    if (ret <= 0) {
        esp_tls_error_handle_t err = NULL;
        if (t && esp_tls_get_error_handle(tls, &err) == ESP_OK) esp_transport_set_errors(t, err);
        esp_tls_conn_destroy(tls);
        return NULL;
    }
    return tls;
}

/* ---- pre-connection ---------------------------------------------------- */

/* A parked socket the server closed meanwhile must not be handed over. Peeks
 * without consuming: pending bytes are the server's session tickets. */
static bool socket_alive(esp_tls_t *tls)
{
    int fd = -1;
    if (esp_tls_get_conn_sockfd(tls, &fd) != ESP_OK || fd < 0) return false;
    char b;
    int r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) return false;
    return r > 0 || errno == EAGAIN || errno == EWOULDBLOCK;
}

static void pc_task(void *arg)
{
    (void)arg;
    for (;;) {
        TickType_t wait = portMAX_DELAY;
        pthread_mutex_lock(&s_lock);
        if (s_pc.state == PC_READY) {
            int64_t left = s_pc.ready_us + PC_PARK_US - esp_timer_get_time();
            wait = left > 0 ? pdMS_TO_TICKS(left / 1000) + 1 : 0;
        }
        pthread_mutex_unlock(&s_lock);
        ulTaskNotifyTake(pdTRUE, wait);

        esp_tls_t *stale = NULL;
        char host[HOST_MAX] = "";
        int port = 0;
        bool dial = false;
        pthread_mutex_lock(&s_lock);
        if (s_pc.state == PC_READY && esp_timer_get_time() - s_pc.ready_us >= PC_PARK_US) {
            stale = s_pc.tls;
            s_pc.tls = NULL;
            s_pc.state = PC_IDLE;
        } else if (s_pc.state == PC_DIALING && !s_pc.in_flight) {
            strlcpy(host, s_pc.host, sizeof(host));
            port = s_pc.port;
            s_pc.in_flight = true;
            dial = true;
        }
        pthread_mutex_unlock(&s_lock);
        if (stale) {
            esp_tls_conn_destroy(stale);
            ESP_LOGI(TAG, "pre-connection unused, closed");
        }
        if (!dial) continue;

        int64_t t0 = esp_timer_get_time();
        bool offered = false;
        esp_tls_t *tls = tls_dial(host, port, PC_TIMEOUT_MS, &offered, NULL);
        int32_t ms = (int32_t)((esp_timer_get_time() - t0) / 1000);
        pthread_mutex_lock(&s_lock);
        s_pc.in_flight = false;
        bool keep = tls && !s_pc.cancel && s_pc.state == PC_DIALING &&
            s_pc.port == port && strcmp(s_pc.host, host) == 0;
        if (keep) {
            s_pc.tls = tls;
            s_pc.state = PC_READY;
            s_pc.ready_us = esp_timer_get_time();
            s_pc.dial_ms = ms;
            s_pc.offered = offered;
            tls = NULL;
        } else if (s_pc.state == PC_DIALING) {
            s_pc.state = PC_IDLE;
        }
        s_pc.cancel = false;
        pthread_mutex_unlock(&s_lock);
        if (tls) esp_tls_conn_destroy(tls);
        ESP_LOGI(TAG, "pre-connect %s:%d %s in %d ms (ticket %s)", host, port,
                 keep ? "ready" : "dropped", (int)ms, offered ? "offered" : "none");
    }
}

void kbx_tls_preconnect(const char *host, int port, const char *for_tag)
{
    if (!host || !*host || strlen(host) >= HOST_MAX || port <= 0 || !for_tag ||
        strlen(for_tag) >= sizeof(s_pc.for_tag)) {
        return;
    }
    esp_tls_t *old = NULL;
    pthread_mutex_lock(&s_lock);
    bool same = s_pc.port == port && strcmp(s_pc.host, host) == 0 &&
        strcmp(s_pc.for_tag, for_tag) == 0;
    if (s_pc.state == PC_DIALING) {
        if (same) s_pc.cancel = false; /* still wanted */
        pthread_mutex_unlock(&s_lock);
        return;
    }
    if (s_pc.state == PC_READY) {
        if (same) {
            pthread_mutex_unlock(&s_lock);
            return;
        }
        old = s_pc.tls;
        s_pc.tls = NULL;
    }
    strlcpy(s_pc.host, host, sizeof(s_pc.host));
    s_pc.port = port;
    strlcpy(s_pc.for_tag, for_tag, sizeof(s_pc.for_tag));
    s_pc.state = PC_DIALING;
    s_pc.cancel = false;
    pthread_mutex_unlock(&s_lock);
    if (old) esp_tls_conn_destroy(old);
    if (!s_pc_task && xTaskCreateWithCaps(pc_task, "kbx_tls_pc", PC_STACK, NULL, PC_PRIO,
                                          &s_pc_task, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_pc_task = NULL;
        pthread_mutex_lock(&s_lock);
        s_pc.state = PC_IDLE;
        pthread_mutex_unlock(&s_lock);
        ESP_LOGW(TAG, "pre-connect task not created");
        return;
    }
    xTaskNotifyGive(s_pc_task);
}

void kbx_tls_preconnect_cancel(void)
{
    esp_tls_t *tls = NULL;
    pthread_mutex_lock(&s_lock);
    if (s_pc.state == PC_READY) {
        tls = s_pc.tls;
        s_pc.tls = NULL;
        s_pc.state = PC_IDLE;
    } else if (s_pc.state == PC_DIALING) {
        s_pc.cancel = true;
    }
    pthread_mutex_unlock(&s_lock);
    if (tls) {
        esp_tls_conn_destroy(tls);
        ESP_LOGI(TAG, "pre-connection cancelled");
    }
}

/* The pre-connection for host:port and this transport's tag, waiting while
 * it is still dialing. NULL when there is none (or it died): the caller runs
 * its own handshake. */
static esp_tls_t *pc_take(const char *host, int port, int timeout_ms, const char *tag)
{
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + (int64_t)timeout_ms * 1000;
    for (;;) {
        pthread_mutex_lock(&s_lock);
        bool match = s_pc.state != PC_IDLE && !s_pc.cancel && s_pc.port == port &&
            strcmp(s_pc.host, host) == 0 && strcmp(s_pc.for_tag, tag) == 0;
        if (!match) {
            pthread_mutex_unlock(&s_lock);
            return NULL;
        }
        if (s_pc.state == PC_READY) {
            esp_tls_t *tls = s_pc.tls;
            int32_t dial_ms = s_pc.dial_ms;
            bool offered = s_pc.offered;
            s_pc.tls = NULL;
            s_pc.state = PC_IDLE;
            pthread_mutex_unlock(&s_lock);
            if (!socket_alive(tls)) {
                esp_tls_conn_destroy(tls);
                ESP_LOGW(TAG, "%s: pre-connection closed by the server; dialing", tag);
                return NULL;
            }
            ESP_LOGI(TAG, "%s: pre-connected socket taken (handshake %d ms, ticket %s, waited %d ms)",
                     tag, (int)dial_ms, offered ? "offered" : "none",
                     (int)((esp_timer_get_time() - start) / 1000));
            return tls;
        }
        pthread_mutex_unlock(&s_lock);
        if (esp_timer_get_time() >= deadline) return NULL;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---- transport --------------------------------------------------------- */

static kt_conn_t *conn_of(esp_transport_handle_t t)
{
    return (kt_conn_t *)esp_transport_get_context_data(t);
}

static int kt_close(esp_transport_handle_t t)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !c->tls) return 0;
    int ret = esp_tls_conn_destroy(c->tls);
    c->tls = NULL;
    c->sockfd = -1;
    return ret;
}

static int kt_connect(esp_transport_handle_t t, const char *host, int port, int timeout_ms)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !host) return -1;
    kt_close(t);
    int64_t t0 = esp_timer_get_time();
    bool offered = false;
    esp_tls_t *tls = pc_take(host, port, timeout_ms, c->tag);
    bool pre = tls != NULL;
    if (!tls) tls = tls_dial(host, port, timeout_ms, &offered, t);
    c->connect_ms = (int32_t)((esp_timer_get_time() - t0) / 1000);
    if (!tls) {
        ESP_LOGW(TAG, "%s: tls to %s:%d failed after %d ms", c->tag, host, port, (int)c->connect_ms);
        return -1;
    }
    int fd = -1;
    if (esp_tls_get_conn_sockfd(tls, &fd) != ESP_OK || fd < 0) {
        esp_tls_conn_destroy(tls);
        return -1;
    }
    c->tls = tls;
    c->sockfd = fd;
    c->capture_left = CAPTURE_READS;
    strlcpy(c->host, host, sizeof(c->host));
    if (!pre) {
        ESP_LOGI(TAG, "%s: tls %s %d ms (ticket %s)", c->tag, host, (int)c->connect_ms,
                 offered ? "offered" : "none");
    }
    return 0;
}

static int kt_poll_read(esp_transport_handle_t t, int timeout_ms)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !c->tls || c->sockfd < 0) return -1;
    int remain = (int)esp_tls_get_bytes_avail(c->tls);
    if (remain > 0) return remain;
    fd_set readset, errset;
    FD_ZERO(&readset);
    FD_ZERO(&errset);
    FD_SET(c->sockfd, &readset);
    FD_SET(c->sockfd, &errset);
    struct timeval tv;
    int ret = select(c->sockfd + 1, &readset, NULL, &errset,
                     esp_transport_utils_ms_to_timeval(timeout_ms, &tv));
    /* Pending data is read before an error is reported (as transport_ssl). */
    if (ret == 1 && FD_ISSET(c->sockfd, &errset)) {
        int sock_errno = 0;
        uint32_t optlen = sizeof(sock_errno);
        getsockopt(c->sockfd, SOL_SOCKET, SO_ERROR, &sock_errno, &optlen);
        esp_transport_capture_errno(t, sock_errno);
        ESP_LOGE(TAG, "%s: poll_read select error %d, fd = %d", c->tag, sock_errno, c->sockfd);
        ret = -1;
    }
    return ret;
}

static int kt_poll_write(esp_transport_handle_t t, int timeout_ms)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !c->tls || c->sockfd < 0) return -1;
    fd_set writeset, errset;
    FD_ZERO(&writeset);
    FD_ZERO(&errset);
    FD_SET(c->sockfd, &writeset);
    FD_SET(c->sockfd, &errset);
    struct timeval tv;
    int ret = select(c->sockfd + 1, NULL, &writeset, &errset,
                     esp_transport_utils_ms_to_timeval(timeout_ms, &tv));
    if (ret > 0 && FD_ISSET(c->sockfd, &errset)) {
        int sock_errno = 0;
        uint32_t optlen = sizeof(sock_errno);
        getsockopt(c->sockfd, SOL_SOCKET, SO_ERROR, &sock_errno, &optlen);
        esp_transport_capture_errno(t, sock_errno);
        ESP_LOGE(TAG, "%s: poll_write select error %d, fd = %d", c->tag, sock_errno, c->sockfd);
        ret = -1;
    }
    return ret;
}

static void take_tls_errors(esp_transport_handle_t t, esp_tls_t *tls)
{
    esp_tls_error_handle_t err = NULL;
    if (esp_tls_get_error_handle(tls, &err) == ESP_OK) esp_transport_set_errors(t, err);
}

static int kt_write(esp_transport_handle_t t, const char *buffer, int len, int timeout_ms)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !c->tls) return -1;
    int poll = kt_poll_write(t, timeout_ms);
    if (poll <= 0) {
        ESP_LOGW(TAG, "%s: poll timeout or error, fd=%d, timeout_ms=%d", c->tag, c->sockfd, timeout_ms);
        return poll;
    }
    int ret = (int)esp_tls_conn_write(c->tls, (const unsigned char *)buffer, len);
    if (ret < 0) {
        ESP_LOGE(TAG, "%s: write error %d", c->tag, ret);
        take_tls_errors(t, c->tls);
    }
    return ret;
}

static int kt_read(esp_transport_handle_t t, char *buffer, int len, int timeout_ms)
{
    kt_conn_t *c = conn_of(t);
    if (!c || !c->tls) return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    int poll = kt_poll_read(t, timeout_ms);
    if (poll == -1) return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    if (poll == 0) return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
    int ret = (int)esp_tls_conn_read(c->tls, (unsigned char *)buffer, len);
    if (ret < 0) {
        if (ret == ESP_TLS_ERR_SSL_WANT_READ || ret == ESP_TLS_ERR_SSL_TIMEOUT) {
            ret = ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
        } else {
            ESP_LOGE(TAG, "%s: read error %d", c->tag, ret);
        }
        take_tls_errors(t, c->tls);
    } else if (ret == 0) {
        /* Readable, then 0 bytes: the peer closed the connection cleanly. */
        capture_tcp_transport_error(t, ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN);
        ret = ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN;
    } else if (c->capture_left) {
        --c->capture_left;
        ticket_capture(c);
    }
    return ret;
}

static int kt_get_socket(esp_transport_handle_t t)
{
    kt_conn_t *c = conn_of(t);
    return c && c->tls ? c->sockfd : -1;
}

static int kt_destroy(esp_transport_handle_t t)
{
    kt_close(t);
    esp_transport_destroy_foundation_transport(t->foundation);
    t->foundation = NULL;
    free(esp_transport_get_context_data(t));
    esp_transport_set_context_data(t, NULL);
    return 0;
}

esp_transport_handle_t kbx_tls_transport_init(const char *tag)
{
    esp_transport_handle_t t = esp_transport_init();
    if (!t) return NULL;
    kt_conn_t *c = calloc(1, sizeof(*c));
    t->foundation = esp_transport_init_foundation_transport();
    if (!c || !t->foundation) {
        free(c);
        if (t->foundation) esp_transport_destroy_foundation_transport(t->foundation);
        t->foundation = NULL;
        esp_transport_destroy(t);
        return NULL;
    }
    strlcpy(c->tag, tag ? tag : "tls", sizeof(c->tag));
    c->sockfd = -1;
    c->connect_ms = -1;
    esp_transport_set_context_data(t, c);
    esp_transport_set_func(t, kt_connect, kt_read, kt_write, kt_close, kt_poll_read, kt_poll_write,
                           kt_destroy);
    esp_transport_set_default_port(t, 443);
    t->_get_socket = kt_get_socket;
    return t;
}

int32_t kbx_tls_connect_ms(esp_transport_handle_t t)
{
    kt_conn_t *c = t ? conn_of(t) : NULL;
    return c ? c->connect_ms : -1;
}
