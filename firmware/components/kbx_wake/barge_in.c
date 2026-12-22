/*
 * kombify box - voice barge-in on a board without an echo canceller.
 *
 * The round S3 box has no speaker loopback, so audio_aec_active() is false and
 * the wake word cannot hear through the reply (wakeword.c may_observe) and the
 * spoken "Stop" (stop_word.c) stays off. Until now the only way to interrupt a
 * reply there was a tap. This task listens to the reply with the same passive
 * observer the wake word uses, compares the microphone against the playback
 * reference and ducks before it commits (barge_in.h has the two stages and
 * every number; docs/voice-barge-in.md has the bench calibration).
 *
 * Nothing here refuses or ends a turn by itself: the detector only hands the
 * person's speech to the ordinary barge-in path (cancel the reply, then the
 * usual start with the pre-roll), and a barge-in the lifecycle task cannot take
 * is logged and dropped - the reply keeps playing and the tap still stops it
 * (D-2026-12-09-02 rule 1: user speech has priority; rule 2: nothing on the edge
 * refuses a spoken turn).
 */
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "audio.h"
#include "barge_in.h"
#include "net_ws.h"
#include "pcm_dsp.h"

static const char *TAG = "kbx_barge";

#define FRAME_SAMPLES AUDIO_CAPTURE_16K_FRAME_SAMPLES
#define FRAME_BYTES   AUDIO_CAPTURE_16K_FRAME_BYTES
#define PREROLL_FRAMES KBX_BARGE_PREROLL_FRAMES

/* Duck length: matches KBX_BARGE_DUCK_US (1300 ms) in barge_in.h. */
#define DUCK_MS 1300U
/* Pre-roll boost for stage-1/STT uplink: observer runs at 1x (256 Q8) for
 * unclipped barge-in energy measurement, while live uplink uses 14x gain. */
#define BARGE_PREROLL_GAIN_Q8 (6U * 256U)

static kbx_barge_t s_state;
static volatile bool s_ready;
static volatile float s_coupling_db = KBX_BARGE_COUPLING_DB;
static uint32_t s_frames, s_ducks, s_commits, s_refused;
/* The last PREROLL_FRAMES of the reply, in time order once linearised. Both
 * live in PSRAM; without them the detector still barges in, just without the
 * spoken words as pre-roll. */
static int16_t *s_ring;
static int16_t *s_linear;
static uint16_t s_ring_head;   /* next write */
static uint16_t s_ring_count;

static bool speaker_playing(void)
{
    return audio_is_speaking() || !audio_play_agent_idle();
}

static bool reply_playing(void)
{
    if (audio_is_muted()) return false;
    return speaker_playing() || (net_ws_request_active() && !net_ws_talk_active());
}

/* Only where the echo canceller does not already give full duplex: with AEC
 * net_ws.c streams full-duplex mic uplink directly to the server during
 * THINKING/SPEAKING, and stop_word.c + standalone wakeword.c cover local cuts. */
static bool detector_applies(void)
{
    return !audio_aec_active();
}

static void preroll_reset(void)
{
    s_ring_head = 0;
    s_ring_count = 0;
}

static void preroll_push(const int16_t *samples)
{
    if (!s_ring || !samples) return;
    int16_t *dst = s_ring + (size_t)s_ring_head * FRAME_SAMPLES;
    for (size_t i = 0; i < FRAME_SAMPLES; ++i) {
        int32_t v = ((int32_t)samples[i] * (int32_t)BARGE_PREROLL_GAIN_Q8) >> 8;
        if (v > INT16_MAX) v = INT16_MAX;
        else if (v < INT16_MIN) v = INT16_MIN;
        dst[i] = (int16_t)v;
    }
    s_ring_head = (uint16_t)((s_ring_head + 1U) % PREROLL_FRAMES);
    if (s_ring_count < PREROLL_FRAMES) ++s_ring_count;
}

/* The ring in time order; returns the number of frames it holds. */
static uint16_t preroll_linearise(void)
{
    if (!s_ring || !s_linear || !s_ring_count) return 0;
    const uint16_t count = s_ring_count;
    const uint16_t start = (uint16_t)((s_ring_head + PREROLL_FRAMES - count) % PREROLL_FRAMES);
    for (uint16_t i = 0; i < count; ++i) {
        const uint16_t src = (uint16_t)((start + i) % PREROLL_FRAMES);
        memcpy(s_linear + (size_t)i * FRAME_SAMPLES, s_ring + (size_t)src * FRAME_SAMPLES, FRAME_BYTES);
    }
    return count;
}

/* Everything read since the interrupt commit, drained into the ring: one
 * unread frame is 20 ms of the person's speech. */
static void preroll_drain(audio_observer_t *obs, audio_observer_frame_t *frame)
{
    while (audio_observer_read_16k(obs, frame) == ESP_OK) {
        if (audio_observer_epoch_current(frame->mute_epoch)) preroll_push(frame->samples);
    }
}

/* Stop local playback immediately and hand the person's speech to the open
 * session via in-session {"type":"cancel"} so the reply cuts off in <20 ms
 * without a 2+ s WebSocket/HTTPS teardown. Falls back to full session cancel
 * and reopen only if the WebSocket is not open. */
static bool barge_hand_over(audio_observer_t *obs, audio_observer_frame_t *frame, uint32_t epoch)
{
    audio_play_agent_holdoff();
    preroll_drain(obs, frame);
    const uint16_t handed = preroll_linearise();
    if (net_ws_barge_in_cancel(epoch, handed ? s_linear : NULL, handed)) {
        return true;
    }
    const bool conversation = net_ws_conversation_active();
    net_ws_talk_cancel();
    for (int i = 0; i < 40; ++i) {
        preroll_drain(obs, frame);
        const uint16_t fallback_handed = preroll_linearise();
        net_ws_wake_t wake = {
            /* No phrase: this is not a wake candidate and the server proves
             * nothing. The pre-roll is simply the first audio of the turn, so
             * nothing the person said over the reply is lost. */
            .phrase = NULL,
            .score = 0.0f,
            .preroll = fallback_handed ? s_linear : NULL,
            .preroll_frames = fallback_handed,
            .conversation = conversation,
        };
        if (net_ws_talk_start_for_wakeword(epoch, &wake)) return true;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return false;
}

static void barge_task(void *arg)
{
    (void)arg;
    audio_observer_t *obs = NULL;
    while (!obs) {
        obs = audio_observer_create_16k();
        /* Unboosted 1x gain: avoid 14x uplink clipping so echo-vs-voice level
         * measurements remain linear across room speech and speaker playback. */
        if (obs) audio_observer_set_gain_q8(obs, 256U);
        if (!obs) vTaskDelay(pdMS_TO_TICKS(5000));
    }
    s_ready = true;
    ESP_LOGI(TAG, "voice barge-in ready: coupling %.1f dB, margin %.1f dB, floor %.0f dBFS "
             "(duck %u ms after %u frames, interrupt after %u more, max dips %u)",
             (double)s_coupling_db, (double)KBX_BARGE_MARGIN_DB, (double)KBX_BARGE_FLOOR_DBFS,
             (unsigned)DUCK_MS, (unsigned)KBX_BARGE_DUCK_FRAMES,
             (unsigned)KBX_BARGE_COMMIT_FRAMES, (unsigned)KBX_BARGE_MAX_DIPS);

    static audio_observer_frame_t frame;
    int64_t refractory_until_us = 0;
    bool watching = false;
    bool was_playing = false;
    for (;;) {
        if (!reply_playing() || !detector_applies()) {
            if (watching) {
                watching = false;
                was_playing = false;
                kbx_barge_reset(&s_state);
                preroll_reset();
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const bool playing = speaker_playing();
        if (!watching) {
            /* Fresh thinking/reply window: no audio from before it and no
             * decision until the reference has caught up with the first echo. */
            audio_observer_reset_16k(obs);
            kbx_barge_listen_to_room(&s_state);
            kbx_barge_arm(&s_state, esp_timer_get_time());
            preroll_reset();
            watching = true;
            was_playing = playing;
        } else if (playing && !was_playing) {
            /* Transitioned from THINKING into SPEAKING: re-arm settle window
             * so the initial speaker echo burst cannot false-duck before the
             * playback VU reference catches up. */
            kbx_barge_arm(&s_state, esp_timer_get_time());
            was_playing = true;
        } else if (!playing) {
            was_playing = false;
        }
        const esp_err_t err = audio_observer_read_16k(obs, &frame);
        if (err == ESP_ERR_NOT_FOUND) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (err != ESP_OK) {
            audio_observer_reset_16k(obs);
            kbx_barge_arm(&s_state, esp_timer_get_time());
            continue;
        }
        /* A mute (the owner's action) is not input: drop the run and the
         * pre-roll rather than barge in on it. */
        if (!audio_observer_epoch_current(frame.mute_epoch)) {
            kbx_barge_reset(&s_state);
            preroll_reset();
            continue;
        }
        ++s_frames;
        preroll_push(frame.samples);
        const int64_t now = esp_timer_get_time();
        if (now < refractory_until_us) continue;
        const float mic = kbx_barge_dbfs(frame.samples, (int)FRAME_SAMPLES);
        const float played = kbx_barge_playback_dbfs(audio_speaker_level());
        const kbx_barge_action_t action = kbx_barge_step(&s_state, s_coupling_db, mic, played, now);
        if (action == KBX_BARGE_DUCK) {
            audio_duck(DUCK_MS);
            ++s_ducks;
            ESP_LOGI(TAG, "voice over the reply: mic %.1f dBFS, playback %.1f dBFS, excess %.1f dB "
                     "(coupling %.1f dB) -> reply ducked %u ms",
                     (double)mic, (double)played, (double)(mic - (played - s_coupling_db)),
                     (double)s_coupling_db, (unsigned)DUCK_MS);
        } else if (action == KBX_BARGE_COMMIT) {
            ++s_commits;
            ESP_LOGI(TAG, "voice barge-in: mic %.1f dBFS over %.1f dBFS playback (excess %.1f dB, "
                     "coupling %.1f dB) -> reply interrupted",
                     (double)mic, (double)played, (double)(mic - (played - s_coupling_db)),
                     (double)s_coupling_db);
            watching = false;
            kbx_barge_reset(&s_state);
            refractory_until_us = now + KBX_BARGE_REFRACTORY_US;
            if (!barge_hand_over(obs, &frame, frame.mute_epoch)) {
                ++s_refused;
                ESP_LOGW(TAG, "voice barge-in not taken (the transport is not idle); tap still stops the reply");
            }
        }
    }
}

int barge_in_start(void)
{
    s_ring = heap_caps_malloc((size_t)PREROLL_FRAMES * FRAME_BYTES, MALLOC_CAP_SPIRAM);
    s_linear = heap_caps_malloc((size_t)PREROLL_FRAMES * FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_ring || !s_linear) {
        heap_caps_free(s_ring);
        heap_caps_free(s_linear);
        s_ring = NULL;
        s_linear = NULL;
        ESP_LOGW(TAG, "no PSRAM for the barge-in pre-roll; the detector runs without it");
    }
    if (xTaskCreatePinnedToCoreWithCaps(barge_task, "kbx_barge", 4096, NULL, 4, NULL, 1,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        return -1;
    }
    return 0;
}

void barge_in_log(void)
{
    ESP_LOGI(TAG, "barge-in: ready=%d applies=%d active=%d frames=%u ducks=%u commits=%u refused=%u "
             "coupling=%.1f dB margin=%.1f dB floor=%.0f dBFS room=%.0f dBFS preroll=%u ms",
             (int)s_ready, (int)detector_applies(), (int)reply_playing(),
             (unsigned)s_frames, (unsigned)s_ducks, (unsigned)s_commits, (unsigned)s_refused,
             (double)s_coupling_db, (double)KBX_BARGE_MARGIN_DB, (double)KBX_BARGE_FLOOR_DBFS,
             (double)s_state.room.floor_dbfs, (unsigned)(PREROLL_FRAMES * 20U));
}

void barge_in_set_coupling_db(float db)
{
    if (db < 3.0f) db = 3.0f;
    if (db > 40.0f) db = 40.0f;
    s_coupling_db = db;
    ESP_LOGI(TAG, "barge-in coupling %.1f dB (default %.1f dB; bench calibration, until reboot)",
             (double)s_coupling_db, (double)KBX_BARGE_COUPLING_DB);
}
