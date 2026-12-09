#pragma once

/* TLS client transport for the voice path: the net_ws API client and the
 * voice WebSocket (as the parent of the wss transport). One esp-tls
 * connection per handle; the server certificate is checked against the IDF
 * bundle exactly like the stock SSL transport. Two things the stock
 * transport cannot do on TLS 1.3:
 *
 *  - Session resumption. The newest session ticket any connection received
 *    from a host is kept in RAM and offered by the next connection to the
 *    same host. A resumed handshake skips the certificate chain; on
 *    api.kombify.io that is three ECDSA P-384 verifications in software,
 *    most of the 1.9-3.1 s a full handshake costs the S3. (The stock
 *    esp_http_client saves the ticket right after connect, before TLS 1.3
 *    delivers it, so it never resumes.)
 *  - One pre-connected socket. kbx_tls_preconnect() opens a connection in
 *    the background, for the voice WebSocket while its session is being
 *    minted; the next connect() of the named transport to the same host:port
 *    takes it (or waits for it while it is still dialing) instead of a second
 *    handshake. Other transports to the same host dial their own: the API
 *    client, which mints the session on the same host, must not take it.
 *
 * Tickets never leave RAM and authenticate nothing but the TLS channel; the
 * account token and the voice session ticket still travel inside it. */

#include <stdint.h>
#include "esp_transport.h"

/* A transport for https/wss. tag names it in the log ("api", "ws"). */
esp_transport_handle_t kbx_tls_transport_init(const char *tag);

/* Starts a background TLS connection to host:port for the transport tagged
 * for_tag and parks it for a few seconds. No-op while one is already dialing
 * or parked for the same host:port and tag. */
void kbx_tls_preconnect(const char *host, int port, const char *for_tag);

/* Closes a parked or dialing pre-connection (the turn ended without it). */
void kbx_tls_preconnect_cancel(void);

/* Duration of the transport's last connect() in ms: its own handshake, or
 * the wait for the pre-connected socket. -1 before any connect. */
int32_t kbx_tls_connect_ms(esp_transport_handle_t t);
