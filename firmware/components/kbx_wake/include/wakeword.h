/*
 * kombify box - local wake words. With PSRAM the factory pair is Hey Kubi
 * for Assist and kombify for conversation. Two microWakeWord models share
 * one audio frontend. An ESP-SR WakeNet9 phrase runs alone.
 *
 * The detector is a passive reader of the existing microphone broker
 * (audio_observer_*). Audio never leaves the device until the phrase fires;
 * a hit then enters exactly the start-only path of a tap
 * (net_ws_talk_start_for_wakeword), including the pre-dialed socket. Before
 * a hit nothing is buffered for the cloud; after one, the last 1.5 s are
 * kept so the server can hear the phrase it must verify.
 *
 * Two-stage wake word: where the session's server verifies a candidate
 * before it connects a provider (net_ws_wake_verifies, the kombify Cloud),
 * the detector runs the phrase's low candidate cutoff from its model
 * manifest and hands the candidate and its pre-roll to the voice client. The
 * server transcribes the phrase, accepts or rejects it, and only an accepted
 * candidate becomes a turn (voiceagent wake_verify.go). A self-hosted server
 * without that stage keeps the manifest cutoff alone. At most 60 low-cutoff
 * candidates per hour; beyond that the manifest cutoff decides until the hour
 * has passed.
 *
 * Listening pauses while muted, while a turn or playback runs and while the
 * box cannot talk.
 *
 * Qualification (KBX wake ...):
 *   test mode counts and logs hits without starting a turn, so false
 *   accepts per hour (ambient, TV, conversation) and the hit rate at a
 *   distance can be measured; every hit logs its score-independent input
 *   level (peak dBFS of the last 1.5 s) and the counters live in KBX wake?.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Get the selected phrase with wakeword_phrase_text(wakeword_get_phrase()). */
#if CONFIG_SPIRAM
#define WAKEWORD_PHRASE "Hey Kubi"
#else
#define WAKEWORD_PHRASE "Hi ESP"
#endif

typedef struct {
    bool enabled;        /* owner setting (NVS), default off */
    bool ready;          /* model loaded, detector running */
    bool shortcut_ready; /* second model loaded beside the primary */
    bool listening;      /* currently observing the microphone */
    bool test_mode;      /* hits are counted only (qualification) */
    esp_err_t error;     /* last load/run error, ESP_OK when fine */
    uint32_t hits;       /* detections since boot */
} wakeword_status_t;

/* Adaptive sensitivity (speechkit.box_settings.v1 wake.sensitivity / wake.adaptive).
 * The standalone cutoff is sigmoid(logit(base) - 0.6 * (sensitivity + learned)),
 * clamped to [0.50, 0.999]; base is the model's trained cutoff, learned the box's
 * own offset in steps (positive = reacts more easily). A hand-set KBX wake thr
 * overrides both. */
typedef struct {
    int sensitivity;        /* -2 ... 2, 0 = the trained cutoff */
    bool adaptive;          /* apply the learned offset */
    float cutoff;           /* the standalone cutoff now (0 = the engine's own, not built yet) */
    float learned;          /* learned offset in sensitivity steps, one decimal, -1.5 ... 1.5 */
    uint32_t hits, near_misses, verified, rejected;  /* since boot, refreshed every 10 min */
} wakeword_sensitivity_t;

esp_err_t wakeword_init(void);
/* Persisted; applies to the running engine within a frame. */
esp_err_t wakeword_set_sensitivity(int sensitivity);
void wakeword_set_adaptive(bool adaptive);
/* Check-in values; the counters are a copy refreshed at most every 10 minutes
 * so the reported body does not change at every hit. */
void wakeword_get_sensitivity(wakeword_sensitivity_t *out);
typedef enum {
    WAKE_VERDICT_MATCHED = 0,       /* server verified the phrase acoustically */
    WAKE_VERDICT_REJECTED_ACOUSTIC, /* server transcribed audio and rejected the phrase */
    WAKE_VERDICT_IGNORED,           /* verifier unavailable (fail-open) or lost arbitration; do not learn */
} wake_verdict_t;

/* The server's verdict on the last candidate (wake_verified / wake_rejected). */
void wakeword_note_verdict(wake_verdict_t verdict);
/* Nonblocking; persistence and model load run on the detector task. */
esp_err_t wakeword_set_enabled(bool enabled);
/* Temporarily pause the wake engine (e.g. during firmware update) and free its
 * memory without changing the persisted on/off setting. Waits up to timeout_ms
 * until any active engine has stopped; wakeword_resume() lets it rebuild. */
void wakeword_suspend(uint32_t timeout_ms);
void wakeword_resume(void);
void wakeword_set_test_mode(bool on);
/* 0 = no hand-set cutoff (clears the stored one; the sensitivity rules); otherwise
 * 0.50 ... 0.999 (higher = fewer false accepts). Per phrase and model; microWakeWord quantizes it to the model's uint8 output. */
esp_err_t wakeword_set_threshold(float threshold);
void wakeword_get_status(wakeword_status_t *status);
void wakeword_reset_counters(void);
void wakeword_log_status(void);
/* Phrase selection (settings, KBX wake phrase <id>), persisted. A
 * switch applies without a reboot: the running engine is rebuilt with the
 * new model through the normal start gates. */
int wakeword_phrase_count(void);
const char *wakeword_phrase_id(int index);
const char *wakeword_phrase_text(int index);
int wakeword_get_phrase(void);
esp_err_t wakeword_set_phrase(int index);
esp_err_t wakeword_set_phrase_id(const char *id);
/* Secondary microWakeWord phrase (e.g. bound via wake.shortcuts or
 * KBX wake phrase2 <id|off>), persisted. -1 when off. Runs concurrently on the
 * shared frontend whenever the primary phrase is also microWakeWord. */
bool wakeword_can_pair(int index);
int wakeword_get_secondary_phrase(void);
esp_err_t wakeword_set_secondary_phrase(int index);
esp_err_t wakeword_set_secondary_phrase_id(const char *id);
void wakeword_log_phrases(void);
/* assist.voice "auto": true when the phrase answers with a male voice
 * (jarvis, hey_jarvis, mycroft, computer). */
bool wakeword_phrase_male_voice(int index);
/* KBX wake gain <1-16|0>: microWakeWord input gain (x1 default, persisted);
 * ESP-SR keeps the uplink's 14x. Applies at the next engine start. */
esp_err_t wakeword_set_mww_gain(unsigned gain);
unsigned wakeword_mww_gain(void);
/* Crash-isolation variants (dev11), persisted: istack, noext, noarm,
 * mode90, copy, nofloor, core0; "clear" resets all. */
esp_err_t wakeword_set_opt(const char *name, bool on);
void wakeword_log_opts(void);

#ifdef __cplusplus
}
#endif
