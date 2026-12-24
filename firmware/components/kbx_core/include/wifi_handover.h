/*
 * kombify box - a changed home Wi-Fi from the account.
 *
 * The box makes one P-256 key and reports the public half at its check-in. The
 * owner's browser seals the new Wi-Fi to that key; the Gateway keeps only the
 * sealed text and puts it into the check-in answer until the box reports what
 * became of it. The box opens it, checks that it is meant for this device and
 * still valid, and hands it to net_wifi as the waiting network: the home can
 * change its router afterwards.
 *
 * Neither the name nor the password nor the sealed text is ever logged. All
 * functions are for the task that runs the check-in.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

/* Response header of the settings poll: one waits, check in now. */
#define WIFI_HANDOVER_CHECK_IN_HEADER "x-kombify-check-in"

/* Room for wifi_handover_member(). */
#define WIFI_HANDOVER_MEMBER_CAP 256

/* Writes the check-in member with its leading comma, or "" while the box has
 * no key: `,"wifi_handover":{"key":{...},"result":{...}}`. */
void wifi_handover_member(char *out, size_t cap);

/* Changes when the outcome does, so the next check-in reports it. */
uint32_t wifi_handover_mark(void);

/* Keeps the sealed text of a check-in answer for wifi_handover_apply(). */
void wifi_handover_note(const cJSON *answer);

/* Opens a kept text and tries the network. Call when no connection is in use:
 * the box leaves its Wi-Fi for the try. */
void wifi_handover_apply(const char *device_id);
