#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "voice_protocol.h"
#include "voice_control.h"
#include "voice_error.h"
#include "barge_in.h"
#include "echo_filter.h"

static kbx_voice_text_t message;

static unsigned phases(const char *json)
{
    cJSON *root = cJSON_ParseWithLengthOpts(json, strlen(json) + 1U, NULL, true);
    assert(cJSON_IsObject(root));
    unsigned flags = kbx_voice_phases(root);
    cJSON_Delete(root);
    return flags;
}

static void control_receipts(void)
{
    /* A transcript or a receipt from another voice session must never grant
     * follow-up capture, even when it contains the requested words. */
    kbx_voice_control_t control;
    cJSON *root = cJSON_Parse("{\"type\":\"event\",\"event_type\":\"conversation_mode\","
        "\"conversation\":{\"version\":1,\"mode\":\"conversation\",\"status\":\"accepted\","
        "\"voice_session_id\":\"voice-1\",\"conversation_session_id\":\"history-2\",\"request_id\":\"tool-3\"}}");
    assert(root);
    assert(kbx_voice_control(root, "voice-1", &control));
    assert(control.accepted && control.mode == KBX_VOICE_MODE_CONVERSATION);
    assert(!strcmp(control.conversation_session_id, "history-2"));
    assert(!strcmp(control.request_id, "tool-3"));
    assert(!kbx_voice_control(root, "other-voice", &control));
    cJSON *receipt = cJSON_GetObjectItemCaseSensitive(root, "conversation");
    cJSON_ReplaceItemInObjectCaseSensitive(receipt, "status", cJSON_CreateString("rejected"));
    cJSON_ReplaceItemInObjectCaseSensitive(receipt, "mode", cJSON_CreateString("oneshot"));
    assert(kbx_voice_control(root, "voice-1", &control));
    assert(!control.accepted && control.mode == KBX_VOICE_MODE_ONESHOT);
    cJSON_ReplaceItemInObjectCaseSensitive(receipt, "version", cJSON_CreateNumber(2));
    assert(!kbx_voice_control(root, "voice-1", &control));
    cJSON_ReplaceItemInObjectCaseSensitive(receipt, "version", cJSON_CreateNumber(1));
    cJSON_ReplaceItemInObjectCaseSensitive(receipt, "conversation_session_id", cJSON_CreateString("../other-owner"));
    assert(!kbx_voice_control(root, "voice-1", &control));
    /* The unreleased generic v1 contract replaces the private wire key;
     * accepting an old-key receipt would disagree with the server schema. */
    cJSON_DeleteItemFromObjectCaseSensitive(receipt, "conversation_session_id");
    cJSON_AddStringToObject(receipt, "workbench_session_id", "history-2");
    assert(!kbx_voice_control(root, "voice-1", &control));
    cJSON_Delete(root);
    root = cJSON_Parse("{\"type\":\"input_transcript\",\"done\":true,\"text\":\"Unterhaltung starten\"}");
    assert(!kbx_voice_control(root, "voice-1", &control));
    cJSON_Delete(root);
}

static void route_switch_receipts(void)
{
    /* Only the server's typed receipt for THIS session switches the route, and
     * the replayed utterance stays valid JSON whatever it contains. */
    kbx_voice_route_switch_t sw;
    const char *good = "{\"type\":\"event\",\"event_type\":\"route_switch\",\"route\":{\"version\":1,"
        "\"to\":\"agent\",\"voice_session_id\":\"voice-1\",\"request_id\":\"route-4\","
        "\"reason\":\"explicit_companion\",\"utterance\":\"frag den Companion nach \\\"Größe\\\"\"}}";
    cJSON *root = cJSON_Parse(good);
    assert(root);
    assert(kbx_voice_route_switch(root, "voice-1", &sw));
    assert(!strcmp(sw.request_id, "route-4") && !strcmp(sw.reason, "explicit_companion"));
    assert(!strcmp(sw.utterance, "frag den Companion nach \"Größe\""));
    char frame[128];
    assert(kbx_voice_text_frame(sw.utterance, frame, sizeof(frame)));
    assert(!strcmp(frame, "{\"type\":\"text\",\"text\":\"frag den Companion nach \\\"Größe\\\"\"}"));
    assert(!kbx_voice_text_frame(sw.utterance, frame, 40));
    /* a receipt of another session fails and never leaves a half-filled result */
    assert(!kbx_voice_route_switch(root, "other-voice", &sw) && !sw.utterance[0]);
    assert(kbx_voice_text_frame("a\n\\", frame, sizeof(frame)));
    assert(!strcmp(frame, "{\"type\":\"text\",\"text\":\"a\\u000a\\\\\"}"));
    cJSON *route = cJSON_GetObjectItemCaseSensitive(root, "route");
    cJSON_ReplaceItemInObjectCaseSensitive(route, "to", cJSON_CreateString("fast"));
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    cJSON_ReplaceItemInObjectCaseSensitive(route, "to", cJSON_CreateString("agent"));
    cJSON_ReplaceItemInObjectCaseSensitive(route, "reason", cJSON_CreateString("because"));
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    cJSON_ReplaceItemInObjectCaseSensitive(route, "reason", cJSON_CreateString("model_handoff"));
    cJSON_ReplaceItemInObjectCaseSensitive(route, "utterance", cJSON_CreateString(""));
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    cJSON_ReplaceItemInObjectCaseSensitive(route, "utterance", cJSON_CreateString("\xC3\x28"));
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    char long_text[KBX_VOICE_UTTERANCE_MAX + 2U];
    memset(long_text, 'x', sizeof(long_text) - 1U);
    long_text[sizeof(long_text) - 1U] = '\0';
    cJSON_ReplaceItemInObjectCaseSensitive(route, "utterance", cJSON_CreateString(long_text));
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    long_text[KBX_VOICE_UTTERANCE_MAX] = '\0';
    cJSON_ReplaceItemInObjectCaseSensitive(route, "utterance", cJSON_CreateString(long_text));
    assert(kbx_voice_route_switch(root, "voice-1", &sw) && !strcmp(sw.reason, "model_handoff"));
    cJSON_Delete(root);
    root = cJSON_Parse("{\"type\":\"output_transcript\",\"done\":true,\"text\":\"route_switch\"}");
    assert(!kbx_voice_route_switch(root, "voice-1", &sw));
    cJSON_Delete(root);
    /* A served class decides: limit, outage, right, consent and expired never
     * read like one another (the voice error class model). */
    kbx_voice_error_t e;
    kbx_voice_error_set_served(&e, "per_device_limit_exceeded", "limit");
    assert(e.kind == KBX_VOICE_ERR_BUSY);
    kbx_voice_error_set_served(&e, "quota_exhausted", "limit");
    assert(e.kind == KBX_VOICE_ERR_LIMIT);
    kbx_voice_error_set_served(&e, "rate_limited", "limit");
    assert(e.kind == KBX_VOICE_ERR_LIMIT);
    kbx_voice_error_set_served(&e, "provider_failed", "outage");
    assert(e.kind == KBX_VOICE_ERR_SERVICE);
    kbx_voice_error_set_served(&e, "permission_denied", "right");
    assert(e.kind == KBX_VOICE_ERR_RIGHT);
    kbx_voice_error_set_served(&e, "voice_consent_required", "consent");
    assert(e.kind == KBX_VOICE_ERR_CONSENT);
    kbx_voice_error_set_served(&e, "auth_expired", "expired");
    assert(e.kind == KBX_VOICE_ERR_EXPIRED);
    /* A credential rejection carries no class: the Box re-pairs. */
    kbx_voice_error_set_served(&e, "unauthenticated", NULL);
    assert(e.kind == KBX_VOICE_ERR_SIGNIN);
    kbx_voice_error_from_http(401, "{\"error\":{\"code\":\"invalid_ticket\",\"message\":\"x\"}}", &e);
    assert(e.kind == KBX_VOICE_ERR_SIGNIN);
    /* A 403 budget is a limit by its class; origin and binding faults no right. */
    kbx_voice_error_from_http(403, "{\"error\":{\"code\":\"voice_budget_required\",\"class\":\"limit\",\"message\":\"x\"}}", &e);
    assert(e.kind == KBX_VOICE_ERR_LIMIT);
    kbx_voice_error_from_http(403, "{\"error\":{\"code\":\"origin_not_allowed\",\"message\":\"x\"}}", &e);
    assert(e.kind == KBX_VOICE_ERR_UNKNOWN);
    assert(kbx_voice_error_classify(403, "voice_session_owner_mismatch", NULL) == KBX_VOICE_ERR_UNKNOWN);
    kbx_voice_error_from_http(409,
        "{\"error\":{\"code\":\"per_device_limit_exceeded\",\"class\":\"limit\",\"message\":\"x\"}}", &e);
    assert(e.kind == KBX_VOICE_ERR_BUSY);
    /* Gateway denials carry no class: 429, 403 and quota are told apart. */
    assert(kbx_voice_error_classify(429, "gateway_throttle", NULL) == KBX_VOICE_ERR_LIMIT);
    assert(kbx_voice_error_classify(402, "speechkit_budget_exhausted", NULL) == KBX_VOICE_ERR_LIMIT);
    assert(kbx_voice_error_classify(403, "speechkit_feature_not_entitled", NULL) == KBX_VOICE_ERR_RIGHT);
    assert(kbx_voice_error_classify(403, "speechkit_cloud_consent_required", NULL) == KBX_VOICE_ERR_CONSENT);
    assert(kbx_voice_error_classify(503, "speechkit_budget_unavailable", NULL) == KBX_VOICE_ERR_SERVICE);
    assert(kbx_voice_error_classify(503, "global_limit_exceeded", NULL) == KBX_VOICE_ERR_SERVICE);
    assert(kbx_voice_error_classify(401, "invalid_grant", NULL) == KBX_VOICE_ERR_SIGNIN);
}

/* The four tool frames of a tool turn. The bridge frame must be a tool state
 * of its own: the box ends the working state with it instead of keeping a
 * stale "working on it" on the display. */
static void tool_states(void)
{
    kbx_voice_tool_t tool;

    cJSON *call = cJSON_Parse("{\"type\":\"tool_call\",\"event_type\":\"tool_call\","
        "\"id\":\"call-1\",\"name\":\"homelab_status\"}");
    assert(call);
    assert(kbx_voice_tool_state(call, &tool) == KBX_VOICE_TOOL_CALL);
    assert(!strcmp(tool.name, "homelab_status"));
    cJSON_Delete(call);

    /* The ack closes the tool; it carries no name. */
    cJSON *ack = cJSON_Parse("{\"type\":\"event\",\"event_type\":\"tool_result_ack\","
        "\"id\":\"call-1\",\"status\":\"ok\"}");
    assert(ack);
    assert(kbx_voice_tool_state(ack, &tool) == KBX_VOICE_TOOL_ACK);
    assert(tool.name[0] == '\0');
    cJSON_Delete(ack);

    /* A step of a multi-step tool: the id and the status are kept. */
    cJSON *step = cJSON_Parse("{\"type\":\"sequence_step\",\"sequence_id\":\"seq-1\","
        "\"step_id\":\"step-2\",\"status\":\"running\"}");
    assert(step);
    assert(kbx_voice_tool_state(step, &tool) == KBX_VOICE_TOOL_STEP);
    assert(!strcmp(tool.step_id, "step-2"));
    assert(!strcmp(tool.status, "running"));
    cJSON_Delete(step);

    /* The bridge is not there: the tool does not run. */
    cJSON *bridge = cJSON_Parse("{\"type\":\"tool_bridge_unavailable\","
        "\"event_type\":\"tool_bridge_unavailable\",\"id\":\"call-1\",\"name\":\"homelab_status\"}");
    assert(bridge);
    assert(kbx_voice_tool_state(bridge, &tool) == KBX_VOICE_TOOL_UNAVAILABLE);
    cJSON_Delete(bridge);

    /* A frame that is none of the four is not a tool state. */
    cJSON *other = cJSON_Parse("{\"type\":\"output_transcript\",\"text\":\"reply\"}");
    assert(other);
    assert(kbx_voice_tool_state(other, &tool) == KBX_VOICE_TOOL_NONE);
    cJSON_Delete(other);

    /* A name is printable text only: it can never carry a control sequence
     * into the display or the log. */
    cJSON *dirty = cJSON_Parse("{\"type\":\"tool_call\",\"name\":\"a\\u0007b\"}");
    assert(dirty);
    assert(kbx_voice_tool_state(dirty, &tool) == KBX_VOICE_TOOL_CALL);
    assert(!strcmp(tool.name, "a?b"));
    cJSON_Delete(dirty);

    /* A tool without a name still has a display name to show. */
    cJSON *nameless = cJSON_Parse("{\"type\":\"tool_call\"}");
    assert(nameless);
    assert(kbx_voice_tool_state(nameless, &tool) == KBX_VOICE_TOOL_CALL);
    assert(tool.name[0] == '\0');
    cJSON_Delete(nameless);
}

/* The route of a tap: a name, never a number, so a future route can be added
 * without moving the old values. An unknown name is refused. */
static void voice_routes(void)
{
    kbx_voice_route_t route;

    assert(kbx_voice_route_parse("agent", &route) && route == KBX_VOICE_ROUTE_AGENT);
    assert(kbx_voice_route_parse("fast", &route) && route == KBX_VOICE_ROUTE_FAST);
    /* The account owns the routing: the Companion is the default. */
    assert(kbx_voice_route_parse("fast", &route) && kbx_voice_route_name(route)[0] == 'f');
    assert(kbx_voice_route_name(KBX_VOICE_ROUTE_AGENT)[0] == 'a');

    /* An unknown, empty or missing name is not a route. */
    assert(!kbx_voice_route_parse("plain", &route));
    assert(!kbx_voice_route_parse("", &route));
    assert(!kbx_voice_route_parse(NULL, &route));
}

/* The close reason that renews the session. Every other reason ends the turn. */
static void session_renewal(void)
{
    assert(kbx_voice_close_renews("authorization_expired"));
    assert(!kbx_voice_close_renews("authorization_denied"));
    assert(!kbx_voice_close_renews(""));
    assert(!kbx_voice_close_renews(NULL));
}

/* The owner rules' never-refusals: the two limit classes are held (no card, the
 * turn stays and is retried), every other class stays an error the display may
 * show (D-2026-12-09-02 rule 2). */
static void limit_classes_are_held(void)
{
    assert(kbx_voice_error_holds_turn(KBX_VOICE_ERR_LIMIT));
    assert(kbx_voice_error_holds_turn(KBX_VOICE_ERR_BUSY));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_NONE));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_OFFLINE));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_SIGNIN));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_SERVICE));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_RIGHT));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_CONSENT));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_EXPIRED));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_REPLY));
    assert(!kbx_voice_error_holds_turn(KBX_VOICE_ERR_UNKNOWN));

    /* Every server shape that means a soft limit is held: a 429 throttle, a
     * 402 budget, a served limit class and the device's own concurrent-
     * conversation limit. */
    kbx_voice_error_t e;
    kbx_voice_error_from_http(429,
        "{\"error\":\"speechkit_preflight_denied\",\"reason_code\":\"gateway_throttle\"}", &e);
    assert(kbx_voice_error_holds_turn(e.kind));
    kbx_voice_error_from_http(402, "{\"error\":{\"code\":\"speechkit_budget_exhausted\"}}", &e);
    assert(kbx_voice_error_holds_turn(e.kind));
    kbx_voice_error_from_http(403,
        "{\"error\":{\"code\":\"voice_budget_required\",\"class\":\"limit\"}}", &e);
    assert(kbx_voice_error_holds_turn(e.kind));
    kbx_voice_error_from_http(409,
        "{\"error\":{\"code\":\"per_device_limit_exceeded\",\"class\":\"limit\"}}", &e);
    assert(kbx_voice_error_holds_turn(e.kind));
    /* HTTP 429 / 402 during a WebSocket upgrade are also held limits (never
     * dropped after 3 restarts or turned into a refusal card). */
    assert(kbx_voice_error_holds_turn(kbx_voice_error_classify(429, "ws_upgrade", NULL)));
    assert(kbx_voice_error_holds_turn(kbx_voice_error_classify(402, "ws_upgrade", NULL)));
    /* A refusal the person must act on keeps its card. */
    kbx_voice_error_set_served(&e, "permission_denied", "right");
    assert(!kbx_voice_error_holds_turn(e.kind));
    kbx_voice_error_set_served(&e, "budget_unavailable", NULL);
    assert(e.kind == KBX_VOICE_ERR_SERVICE && !kbx_voice_error_holds_turn(e.kind));
}

/* Arm a reply and move past its settle window: the blocks below test the
 * decision, the settle guard has its own block. */
static void barge_rearm(kbx_barge_t *s, int64_t *now)
{
    *now += KBX_BARGE_SETTLE_US;
    kbx_barge_arm(s, *now - KBX_BARGE_SETTLE_US);
}

/* Plays frames 20 ms apart until the detector acts; returns what it did and in
 * *took the time. Duck and silence reach rest and played after lag_us: the I2S
 * buffers play out first. */
static unsigned barge_silences;
static kbx_barge_action_t barge_play(kbx_barge_t *s, int64_t *now, unsigned frames,
    float echo_gap, float played, float voice, int64_t *took)
{
    const int64_t lag_us = 60000, from = *now;
    for (unsigned i = 0; i < frames; ++i, *now += 20000) {
        const int64_t since = *now - s->ducked_us;
        const float level = s->ducked && since >= lag_us ? played - 12.0f : played;
        /* The reply rises and falls like speech: 0, -4, -8, -12 dB in turn. */
        const float now_played = s->hushed && *now - s->hushed_us >= lag_us ? KBX_BARGE_SILENCE_DBFS : level - 4.0f * (float)(i % 4U);
        const float echo = now_played + echo_gap + (float)(i % 3U) - 1.0f;
        const kbx_barge_action_t action = kbx_barge_step(s, voice > echo ? voice : echo,
            now_played, false, *now);
        if (action == KBX_BARGE_HUSH) {
            ++barge_silences;
        } else if (action != KBX_BARGE_NONE) {
            if (took) *took = *now - from;
            *now += 20000;
            return action;
        }
    }
    return KBX_BARGE_NONE;
}

/* Voice barge-in without an echo canceller (round S3): the reply is taken out of
 * the microphone, silenced for a moment when something is left over (ducked first
 * while the filter has not proven itself), and only a person who keeps talking
 * into that silence interrupts it, so the box's own echo can never cut its own
 * answer (echo_filter.h, barge_in.h). */
static void barge_in_decision(void)
{
    int16_t frame[320];
    memset(frame, 0, sizeof(frame));
    assert(kbx_barge_rms_dbfs(frame, 320) == KBX_BARGE_SILENCE_DBFS);
    assert(kbx_barge_rms_dbfs(NULL, 320) == KBX_BARGE_SILENCE_DBFS);
    for (unsigned i = 0; i < 320U; ++i) frame[i] = 16384;
    assert(kbx_barge_rms_dbfs(frame, 320) > -6.1f && kbx_barge_rms_dbfs(frame, 320) < -5.9f);

    kbx_barge_t s = {0};
    int64_t now = 0, took = 0;
    unsigned i;
    const float played = -20.0f, rest_gap = -2.0f;   /* the filter leaves 2 dB less than played */

    /* A detector that was never armed decides nothing. */
    kbx_barge_reset(&s);
    assert(kbx_barge_step(&s, 0.0f, played, false, now) == KBX_BARGE_NONE);

    /* Nothing is decided right after a reply starts. */
    kbx_barge_arm(&s, 0);
    for (; now < KBX_BARGE_SETTLE_US; now += 20000) {
        assert(kbx_barge_step(&s, 20.0f, played, false, now) == KBX_BARGE_NONE);
    }
    assert(s.evidence <= 0.0f);

    /* The very first reply: the filter knows nothing, so the whole echo is left
     * (25 dB over what was played). Nobody speaks, nothing happens. */
    barge_rearm(&s, &now);
    assert(barge_play(&s, &now, 200, 25.0f, played, -100.0f, NULL) == KBX_BARGE_NONE);
    /* The filter learns the path; the detector follows. A whole reply later
     * still nothing happened, and it expects what the filter leaves. */
    const float early_gap = 10.0f;
    kbx_barge_t early = s;
    for (i = 0; i <= 27U; ++i) {
        assert(barge_play(&s, &now, 40, 25.0f - (float)i, played, -100.0f, NULL) == KBX_BARGE_NONE);
        if (i == 15U) early = s;    /* the filter has not proven itself yet */
    }
    assert(barge_play(&s, &now, 500, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(s.leak_db < rest_gap + 4.0f && s.leak_db > rest_gap - 4.0f);
    assert(early.leak_db > KBX_BARGE_LEAK_PROVEN_DB && s.leak_db < KBX_BARGE_LEAK_PROVEN_DB);
    assert(barge_silences == 0U);   /* nobody spoke: the reply was never silent */
    const kbx_barge_t learned = s;

    /* Before the filter has proven itself, a person 12 dB over what it leaves ducks
     * the reply and, still talking, interrupts it within 600 ms. */
    s = early;
    barge_rearm(&s, &now);
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 12.0f, &took) == KBX_BARGE_DUCK);
    const int64_t ducked = took;
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 12.0f, &took) == KBX_BARGE_COMMIT);
    assert(ducked + took <= 600000);
    /* With a proven filter the reply is silent at once, never ducked, and the person
     * interrupts it sooner. */
    s = learned;
    barge_rearm(&s, &now);
    barge_silences = 0;
    assert(barge_play(&s, &now, 100, rest_gap, played, played + rest_gap + 12.0f, &took) == KBX_BARGE_COMMIT);
    assert(barge_silences == 1U && took <= 400000);

    /* A person who says one word and stops only dips the reply (with a proven filter:
     * silences it for a moment), and that does not make the detector deaf: the next
     * person still gets in. */
    s = early;
    barge_rearm(&s, &now);
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 12.0f, NULL) == KBX_BARGE_DUCK);
    assert(barge_play(&s, &now, 200, early_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(!s.ducked);
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 16.0f, NULL) == KBX_BARGE_DUCK);
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 16.0f, NULL) == KBX_BARGE_COMMIT);
    s = learned;
    barge_rearm(&s, &now);
    barge_silences = 0;
    assert(barge_play(&s, &now, 10, rest_gap, played, played + rest_gap + 12.0f, NULL) == KBX_BARGE_NONE);
    assert(barge_silences == 1U && s.hushed);
    assert(barge_play(&s, &now, 15, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(!s.ducked && !s.hushed);
    assert(barge_play(&s, &now, 200, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(barge_silences == 1U);
    assert(barge_play(&s, &now, 100, rest_gap, played, played + rest_gap + 16.0f, NULL) == KBX_BARGE_COMMIT);

    /* A voice that is heard in that silence was not the reply, even if it stops too
     * soon to interrupt: the detector expects no more of the reply afterwards. */
    s = learned;
    barge_rearm(&s, &now);
    assert(barge_play(&s, &now, 14, rest_gap, played, played + rest_gap + 12.0f, NULL) == KBX_BARGE_NONE);
    assert(s.hushed);
    assert(barge_play(&s, &now, 15, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(!s.hushed && s.leak_db < learned.leak_db + 1.0f);

    /* The dangerous case: the path changed (the box was moved, a hand lies on
     * it) and the filter leaves 15 dB more than learned. That looks like a voice
     * and ducks or silences the reply, but it falls with the reply, so it never
     * interrupts; the detector takes the new distance and stays quiet. */
    for (unsigned k = 0; k < 2U; ++k) {
        s = k ? learned : early;
        barge_rearm(&s, &now);
        barge_silences = 0;
        unsigned ducks = 0;
        for (i = 0; i < 20U; ++i) {
            const kbx_barge_action_t action = barge_play(&s, &now, 100, (k ? rest_gap : early_gap) + 15.0f,
                played, -100.0f, NULL);
            assert(action != KBX_BARGE_COMMIT);
            if (action == KBX_BARGE_DUCK) ++ducks;
        }
        assert(ducks + barge_silences >= 1U && ducks + barge_silences <= 3U);
    }

    /* A microphone at its limit says nothing, however long it lasts. */
    s = learned;
    barge_rearm(&s, &now);
    for (i = 0; i < 200; ++i, now += 20000) {
        assert(kbx_barge_step(&s, 0.0f, played, true, now) == KBX_BARGE_NONE);
    }

    /* One loud frame (a door, a cough) never even ducks. */
    barge_rearm(&s, &now);
    assert(kbx_barge_step(&s, 0.0f, played, false, now) == KBX_BARGE_NONE);
    now += 20000;
    assert(barge_play(&s, &now, 100, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);

    /* Nor does a click of 60 ms end a reply that is ducked already. */
    s = early;
    barge_rearm(&s, &now);
    assert(barge_play(&s, &now, 100, early_gap, played, played + early_gap + 12.0f, NULL) == KBX_BARGE_DUCK);
    assert(barge_play(&s, &now, 20, early_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(s.ducked);
    assert(barge_play(&s, &now, 3, early_gap, played, played + 20.0f, NULL) == KBX_BARGE_NONE);
    assert(barge_play(&s, &now, 100, early_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    assert(!s.ducked);
    s = learned;

    /* A person who already speaks when the detector starts over is not the room. */
    kbx_barge_listen_to_room(&s);
    kbx_barge_arm(&s, now);
    for (i = 0; i < 50; ++i, now += 20000) {
        assert(kbx_barge_step(&s, -65.0f, KBX_BARGE_SILENCE_DBFS, false, now) == KBX_BARGE_NONE);
    }
    kbx_barge_arm(&s, now);
    for (i = 0; i < 14; ++i, now += 20000) {
        assert(kbx_barge_step(&s, -30.0f, KBX_BARGE_SILENCE_DBFS, false, now) == KBX_BARGE_NONE);
    }
    assert(s.room.floor_dbfs < -64.0f);

    /* A quiet room in a pause of the reply is not a voice either. */
    barge_rearm(&s, &now);
    for (i = 0; i < 500; ++i, now += 20000) {
        assert(kbx_barge_step(&s, KBX_BARGE_FLOOR_DBFS - 6.0f,
            KBX_BARGE_SILENCE_DBFS, false, now) == KBX_BARGE_NONE);
    }

    /* A loud room (a fan beside the box) while the reply is on its way: nothing
     * plays yet, so only the room itself tells it from a voice. */
    const float fan = KBX_BARGE_FLOOR_DBFS + 14.0f;
    kbx_barge_listen_to_room(&s);
    kbx_barge_arm(&s, now);
    for (i = 0; i < 500; ++i, now += 20000) {
        assert(kbx_barge_step(&s, fan + (float)(i % 5U) - 2.0f,
            KBX_BARGE_SILENCE_DBFS, false, now) == KBX_BARGE_NONE);
    }
    /* A sound of 400 ms does not cost the answer that is on its way ... */
    kbx_barge_action_t action = KBX_BARGE_NONE;
    for (i = 0; i < 70U; ++i, now += 20000) {
        action = kbx_barge_step(&s, i < 20U ? fan + 20.0f : fan, KBX_BARGE_SILENCE_DBFS, false, now);
        assert(action != KBX_BARGE_COMMIT);
    }
    /* ... and neither does the microphone coming back from the gate of a cue. */
    kbx_barge_listen_to_room(&s);
    kbx_barge_arm(&s, now);
    for (i = 0; i < 100U; ++i, now += 20000) {
        assert(kbx_barge_step(&s, i < 18U ? KBX_BARGE_SILENCE_DBFS : fan, KBX_BARGE_SILENCE_DBFS,
            false, now) == KBX_BARGE_NONE);
    }
    /* A person who goes on talking in that room still gets in. */
    for (i = 0; i < 50U && action != KBX_BARGE_COMMIT; ++i, now += 20000) {
        action = kbx_barge_step(&s, fan + 20.0f, KBX_BARGE_SILENCE_DBFS, false, now);
    }
    assert(action == KBX_BARGE_COMMIT);

    /* The same room, first heard in a pause of a reply that played from the
     * start: its first frame is the room, not a voice. */
    s = learned;
    s.room_known = false;
    kbx_barge_listen_to_room(&s);
    kbx_barge_arm(&s, now);
    assert(barge_play(&s, &now, 100, rest_gap, played, -100.0f, NULL) == KBX_BARGE_NONE);
    for (i = 0; i < 100; ++i, now += 20000) {
        assert(kbx_barge_step(&s, fan + (float)(i % 5U) - 2.0f,
            KBX_BARGE_SILENCE_DBFS, false, now) == KBX_BARGE_NONE);
    }

    /* The filter itself: noise through a short path, 20 dB louder than it was
     * played, is taken out once learned; a second sound on top is left. */
    static kbx_echo_filter_t filter;
    static int16_t heard[320], sent[320], rest[320];
    static float line[48];
    uint32_t noise = 1U;
    kbx_echo_filter_reset(&filter);
    for (unsigned f = 0; f < 200U; ++f) {
        const bool voice = f >= 190U;
        for (i = 0; i < 320U; ++i) {
            noise = noise * 1664525U + 1013904223U;
            sent[i] = (int16_t)((int32_t)(noise >> 22) - 512);
            memmove(line + 1, line, 47U * sizeof(line[0]));
            line[0] = (float)sent[i];
            const float echo = 9.0f * line[24] - 4.0f * line[27] + 2.0f * line[40];
            heard[i] = (int16_t)(echo + (voice ? ((i / 20U) % 2U ? 1500.0f : -1500.0f) : 0.0f));
        }
        kbx_echo_filter_run(&filter, heard, sent, voice ? KBX_ECHO_STEP_SLOW : KBX_ECHO_STEP_FAST, rest);
        if (voice) kbx_echo_filter_undo(&filter);
        const float removed = kbx_barge_rms_dbfs(heard, 320) - kbx_barge_rms_dbfs(rest, 320);
        if (f == 189U) assert(removed > 30.0f);
        if (voice) assert(kbx_barge_rms_dbfs(rest, 320) > -28.0f && kbx_barge_rms_dbfs(rest, 320) < -25.0f);
    }
    assert(!kbx_echo_filter_clipped(sent));
    heard[5] = INT16_MIN;
    assert(kbx_echo_filter_clipped(heard));
}

int main(void)
{
    control_receipts();
    route_switch_receipts();
    /* Regression: a panel request sent just after reply EOF can need longer
     * than the two-second one-shot tail. It must wait for its scoped ACK. */
    assert(kbx_voice_after_reply(false, true, false, INT64_C(3000000)) == KBX_VOICE_REPLY_WAIT);
    assert(kbx_voice_after_reply(false, false, false, INT64_C(3000000)) == KBX_VOICE_REPLY_CLOSE);
    assert(kbx_voice_after_reply(true, false, true, INT64_C(3000000)) == KBX_VOICE_REPLY_WAIT);
    assert(kbx_voice_after_reply(true, false, false, INT64_C(349999)) == KBX_VOICE_REPLY_WAIT);
    assert(kbx_voice_after_reply(true, false, false, INT64_C(350000)) == KBX_VOICE_REPLY_LISTEN);
    /* SpeechKit suppresses standalone events when a transcript carries them. */
    assert(phases("{\"type\":\"input_transcript\",\"text\":\"test phrase\",\"done\":true,"
                  "\"event_type\":\"input_final\",\"event_types\":[\"input_final\"]}") ==
           (KBX_VOICE_INPUT_HEARD | KBX_VOICE_INPUT_FINAL));
    assert(phases("{\"type\":\"output_transcript\",\"text\":\"test reply\",\"done\":true,"
                  "\"event_type\":\"output_text\",\"event_types\":[\"output_text\",\"turn_end\"]}") ==
           (KBX_VOICE_OUTPUT_SEEN | KBX_VOICE_TURN_END));
    assert(phases("{\"type\":\"input_transcript\",\"text\":\"partial\",\"done\":false}") == KBX_VOICE_INPUT_HEARD);
    assert(phases("{\"type\":\"output_transcript\",\"text\":\"reply\",\"done\":true}") == KBX_VOICE_OUTPUT_SEEN);
    assert(phases("{\"type\":\"state\",\"event_types\":[\"input_final\",\"turn_end\"]}") ==
           (KBX_VOICE_INPUT_HEARD | KBX_VOICE_INPUT_FINAL | KBX_VOICE_TURN_END));
    assert(phases("{\"type\":\"interrupted\",\"event_types\":[\"session_end\"]}") ==
           (KBX_VOICE_INTERRUPTED | KBX_VOICE_SESSION_END));

    /* The observed Flux input end precedes the first assistant PCM. It
     * must never arm reply closure, even when old output has been seen. */
    unsigned eager = phases("{\"type\":\"event\",\"event_type\":\"turn_end\","
        "\"event_types\":[\"turn_end\"],\"provider_metadata\":{\"provider_event\":\"EagerEndOfTurn\"}}");
    unsigned input_end = phases("{\"type\":\"event\",\"event_type\":\"turn_end\","
        "\"provider_metadata\":{\"provider_event\":\"EndOfTurn\"}}");
    assert(eager == KBX_VOICE_INPUT_HEARD);
    assert(input_end == (KBX_VOICE_INPUT_HEARD | KBX_VOICE_INPUT_FINAL));
    assert(phases("{\"type\":\"interrupted\",\"provider_metadata\":{"
        "\"provider_event\":\"UserStartedSpeaking\"}}") ==
        (KBX_VOICE_INTERRUPTED | KBX_VOICE_INPUT_HEARD));
    assert(!kbx_voice_turn_ended(eager, true));
    assert(!kbx_voice_turn_ended(input_end, true));
    unsigned output_end = phases("{\"type\":\"event\",\"event_type\":\"turn_end\","
        "\"provider_metadata\":{\"provider_event\":\"AgentAudioDone\"}}");
    assert(kbx_voice_turn_ended(output_end, false));
    unsigned generic_end = phases("{\"type\":\"event\",\"event_types\":[\"turn_end\"],"
        "\"provider_metadata\":{\"provider_event\":\"live.server_message\"}}");
    assert(!kbx_voice_turn_ended(generic_end, false));
    assert(kbx_voice_turn_ended(generic_end, true));
    assert(kbx_voice_turn_ended(phases("{\"type\":\"output_transcript\",\"text\":\"reply\","
        "\"event_types\":[\"output_text\",\"turn_end\"]}"), false));

    /* Control metadata beyond the old 512-byte scratch buffer must survive
     * both SDK chunks and genuine websocket continuation frames. */
    const char prefix[] = "{\"type\":\"output_transcript\",\"text\":\"";
    const char suffix[] = "\",\"done\":true,\"event_types\":[\"output_text\",\"turn_end\"]}";
    char *wire = malloc(KBX_VOICE_TEXT_LIMIT + 1U);
    assert(wire);
    memset(wire, 'x', KBX_VOICE_TEXT_LIMIT);
    memcpy(wire, prefix, sizeof(prefix) - 1U);
    memcpy(wire + KBX_VOICE_TEXT_LIMIT - (sizeof(suffix) - 1U), suffix, sizeof(suffix));
    assert(kbx_voice_text_feed(&message, 1, false, 10000, 0, wire, 4096) == KBX_VOICE_TEXT_PENDING);
    assert(kbx_voice_text_feed(&message, 1, false, 10000, 4096, wire + 4096, 5904) == KBX_VOICE_TEXT_PENDING);
    const size_t rest = KBX_VOICE_TEXT_LIMIT - 10000U;
    size_t offset = 0;
    while (offset < rest) {
        size_t length = rest - offset;
        if (length > 4096U) length = 4096U;
        kbx_voice_text_result_t result = kbx_voice_text_feed(&message, 0, true,
            rest, offset, wire + 10000U + offset, length);
        offset += length;
        assert(result == (offset == rest ? KBX_VOICE_TEXT_COMPLETE : KBX_VOICE_TEXT_PENDING));
    }
    assert(message.used == KBX_VOICE_TEXT_LIMIT);
    assert(phases(message.bytes) == (KBX_VOICE_OUTPUT_SEEN | KBX_VOICE_TURN_END));
    kbx_voice_text_reset(&message);
    assert(kbx_voice_text_feed(&message, 1, true, KBX_VOICE_TEXT_LIMIT + 1U,
        0, wire, 1) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 0, true, 1, 0, wire, 1) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 1, true, 10, 0, wire, 4) == KBX_VOICE_TEXT_PENDING);
    assert(kbx_voice_text_feed(&message, 1, true, 10, 5, wire + 5, 5) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 1, true, 10, 0, wire, 4) == KBX_VOICE_TEXT_PENDING);
    assert(kbx_voice_text_feed(&message, 1, true, 10, 0, wire, 4) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 1, true, 3, 0, "a\0b", 3) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 1, false, 1, 0, "x", 1) == KBX_VOICE_TEXT_PENDING);
    assert(kbx_voice_text_feed(&message, 0, true, KBX_VOICE_TEXT_LIMIT,
        0, wire, 1) == KBX_VOICE_TEXT_INVALID);
    assert(kbx_voice_text_feed(&message, 1, true, 10, 0, wire, 4) == KBX_VOICE_TEXT_PENDING);
    kbx_voice_text_reset(&message);
    assert(!message.active && !message.frame_open && message.used == 0);
    for (size_t i = 0; i < sizeof(message.bytes); ++i) assert(message.bytes[i] == 0);
    free(wire);

    tool_states();
    voice_routes();
    session_renewal();
    limit_classes_are_held();
    barge_in_decision();

    puts("voice protocol phases, authenticated mode receipts, continuation bounds, route-switch receipts, "
         "held limit classes, voice barge-in decision and cancellation: ok");
    return 0;
}
