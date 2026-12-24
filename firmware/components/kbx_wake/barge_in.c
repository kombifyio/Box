/*
 * kombify box - voice barge-in: a person interrupts the reply by speaking.
 *
 * No microphone sound goes to the server while the reply plays: beside the
 * microphone the speaker is louder than a person, and what an echo filter or
 * canceller leaves of it would be heard there as a question. This task reads the
 * microphone together with what the speaker played at that moment, takes the
 * reply out (echo_filter.h) and judges what is left (barge_in.h has the stages
 * and every number; docs/voice-barge-in.md has the bench check).
 *
 * Nothing here refuses or ends a turn by itself: the detector only hands the
 * person's speech to the ordinary barge-in path (cancel the reply, then the
 * usual start with the pre-roll), and a barge-in the lifecycle task cannot take
 * is logged and dropped - the reply keeps playing and the tap still stops it
 * (D-2026-12-09-02 rule 1: user speech has priority; rule 2: nothing on the edge
 * refuses a spoken turn).
 */
#include <math.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "audio.h"
#include "barge_in.h"
#include "echo_filter.h"
#include "net_ws.h"
#include "pcm_dsp.h"

static const char *TAG = "kbx_barge";

#define FRAME_SAMPLES AUDIO_CAPTURE_16K_FRAME_SAMPLES
#define FRAME_BYTES   AUDIO_CAPTURE_16K_FRAME_BYTES
#define PREROLL_FRAMES KBX_BARGE_PREROLL_FRAMES

/* Duck length: matches KBX_BARGE_DUCK_US (1300 ms) in barge_in.h. */
#define DUCK_MS 1300U
/* Pre-roll boost for stage-1/STT uplink: observer runs at 1x (256 Q8) for
 * unclipped barge-in energy measurement, while live uplink uses 14x gain.
 * On top of what brings the frame to the normal microphone level. */
#define BARGE_PREROLL_GAIN 6U

static kbx_barge_t s_state;
static volatile bool s_ready;
static uint32_t s_frames, s_late, s_ducks, s_hushes, s_commits, s_refused;
static volatile int64_t s_trace_until_us;
/* The frame in hand: microphone, what the speaker played in it, and what is
 * left of the microphone without that. The filter keeps the path it learned
 * from one reply to the next. */
static EXT_RAM_BSS_ATTR audio_observer_frame_t s_frame;
static EXT_RAM_BSS_ATTR audio_observer_echo_t s_echo;
static EXT_RAM_BSS_ATTR int16_t s_rest[FRAME_SAMPLES];
static EXT_RAM_BSS_ATTR kbx_echo_filter_t s_filter;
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

/* Starts over. The reply must not stay quiet for a voice nobody waits for any
 * more. */
static void rearm(int64_t now)
{
    if (s_state.ducked) audio_duck(0);
    kbx_barge_arm(&s_state, now);
}

bool barge_in_hears_voice(void)
{
    return s_ready && !kbx_barge_unproven(&s_state);
}

static void preroll_reset(void)
{
    s_ring_head = 0;
    s_ring_count = 0;
}

static void preroll_push(void)
{
    if (!s_ring) return;
    int16_t *dst = s_ring + (size_t)s_ring_head * FRAME_SAMPLES;
    for (size_t i = 0; i < FRAME_SAMPLES; ++i) {
        int64_t v = ((int64_t)s_rest[i] * (int64_t)(BARGE_PREROLL_GAIN * s_echo.lift_q8)) >> 8;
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

/* The filter only knows the path at the microphone setting of a reply. */
static bool near_speaker(void)
{
    return s_echo.lift_q8 != 256U;
}

/* The next frame, with the reply taken out of it (s_rest). */
static esp_err_t read_rest(audio_observer_t *obs)
{
    const esp_err_t err = audio_observer_read_echo_16k(obs, &s_frame, &s_echo);
    if (err != ESP_OK) return err;
    if (!s_echo.known || !near_speaker()) {
        memcpy(s_rest, s_frame.samples, sizeof(s_rest));
        kbx_echo_filter_gap(&s_filter);
        return ESP_OK;
    }
    if (s_echo.jump) kbx_echo_filter_gap(&s_filter);
    kbx_echo_filter_run(&s_filter, s_frame.samples, s_echo.played,
        s_state.leak_db > KBX_BARGE_LEAK_GOOD_DB ? KBX_ECHO_STEP_FAST : KBX_ECHO_STEP_SLOW, s_rest);
    return ESP_OK;
}

/* Everything read since the interrupt commit, drained into the ring: one
 * unread frame is 20 ms of the person's speech. */
static void preroll_drain(audio_observer_t *obs)
{
    while (read_rest(obs) == ESP_OK) {
        kbx_echo_filter_undo(&s_filter);
        if (audio_observer_epoch_current(s_frame.mute_epoch)) preroll_push();
    }
}

/* Stop local playback immediately and hand the person's speech to the open
 * session via in-session {"type":"cancel"} so the reply cuts off in <20 ms
 * without a 2+ s WebSocket/HTTPS teardown. Falls back to full session cancel
 * and reopen only if the WebSocket is not open. */
static bool barge_hand_over(audio_observer_t *obs, uint32_t epoch)
{
    audio_play_agent_holdoff();
    preroll_drain(obs);
    const uint16_t handed = preroll_linearise();
    if (net_ws_barge_in_cancel(epoch, handed ? s_linear : NULL, handed)) {
        return true;
    }
    const bool conversation = net_ws_conversation_active();
    net_ws_talk_cancel();
    for (int i = 0; i < 40; ++i) {
        preroll_drain(obs);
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
    kbx_echo_filter_reset(&s_filter);
    s_ready = true;
    ESP_LOGI(TAG, "voice barge-in ready: margin %.0f dB, floor %.0f dBFS (reply ducked for %u ms)",
             (double)KBX_BARGE_MARGIN_DB, (double)KBX_BARGE_FLOOR_DBFS, (unsigned)DUCK_MS);

    int64_t refractory_until_us = 0;
    uint32_t lift_q8 = 256U;
    bool watching = false;
    bool was_playing = false;
    for (;;) {
        if (!reply_playing()) {
            if (watching) {
                watching = false;
                was_playing = false;
                if (s_state.ducked) audio_duck(0);
                kbx_barge_reset(&s_state);
                preroll_reset();
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const bool playing = speaker_playing();
        s_state.prove = audio_aec_active();
        if (!watching) {
            /* Fresh thinking/reply window: no audio from before it. */
            audio_observer_reset_16k(obs);
            kbx_barge_listen_to_room(&s_state);
            rearm(esp_timer_get_time());
            preroll_reset();
            watching = true;
            was_playing = playing;
        } else if (playing && !was_playing) {
            /* Transitioned from THINKING into SPEAKING: re-arm the settle
             * window for the first echo. A gap in the stream while a voice is
             * being confirmed keeps what was heard so far. */
            if (!s_state.ducked) kbx_barge_arm(&s_state, esp_timer_get_time());
            was_playing = true;
        } else if (!playing) {
            was_playing = false;
        }
        const esp_err_t err = read_rest(obs);
        if (err == ESP_ERR_NOT_FOUND) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (err != ESP_OK) {
            audio_observer_reset_16k(obs);
            rearm(esp_timer_get_time());
            continue;
        }
        /* A mute (the owner's action) is not input: drop the run and the
         * pre-roll rather than barge in on it. */
        if (!audio_observer_epoch_current(s_frame.mute_epoch)) {
            kbx_echo_filter_undo(&s_filter);
            watching = false;   /* starts over as a new window */
            continue;
        }
        ++s_frames;
        preroll_push();
        if (s_echo.late) {
            /* Too far behind to know what was played: go on with the newest. */
            ++s_late;
            audio_observer_reset_16k(obs);
        }
        const int64_t now = esp_timer_get_time();
        bool changed = false;
        if (s_echo.lift_q8 != lift_q8) {
            /* The microphone's setting changed inside this frame. It does so at the
             * first word of a reply, and also where the reply runs dry between two
             * sentences: a voice that is being confirmed there goes on counting. */
            lift_q8 = s_echo.lift_q8;
            if (near_speaker() && !s_state.ducked) rearm(now);
            changed = true;
        }
        if (now < refractory_until_us) {
            kbx_echo_filter_undo(&s_filter);
            kbx_barge_arm(&s_state, now);
            continue;
        }
        const float lift_db = 20.0f * log10f((float)lift_q8 / 256.0f);
        /* A microphone that is off (the gate of a cue) stays recognisable. */
        const float raw = kbx_barge_rms_dbfs(s_frame.samples, (int)FRAME_SAMPLES);
        const bool off = raw <= KBX_BARGE_SILENCE_DBFS;
        const float mic = off ? raw : raw + lift_db;
        const float rest = off ? raw : kbx_barge_rms_dbfs(s_rest, (int)FRAME_SAMPLES) + lift_db;
        const float played = kbx_barge_played_dbfs(s_echo.played, (int)FRAME_SAMPLES);
        /* Without the reference, or at the setting the speaker overdrives, a
         * frame of the reply says nothing. */
        const bool echo = played > KBX_BARGE_SILENCE_DBFS || s_state.played_db > KBX_BARGE_SILENCE_DBFS;
        const bool clipped = kbx_echo_filter_clipped(s_frame.samples);
        const bool blind = changed || ((playing || near_speaker()) && !s_echo.known) || (echo && (clipped || !near_speaker()));
        const bool ducked = s_state.ducked;
        const kbx_barge_action_t action = kbx_barge_step(&s_state, rest, played, blind, now);
        if (ducked && !s_state.ducked) audio_duck(0);   /* no voice after all */
        if (s_state.voice || clipped) kbx_echo_filter_undo(&s_filter);
        if (now < s_trace_until_us) {
            ESP_LOGI(TAG, "t %u mic %.0f rest %.0f played %.0f leak %.1f ev %.0f %c%c%c", (unsigned)(now / 1000),
                     (double)mic, (double)rest, (double)played, (double)s_state.leak_db,
                     (double)s_state.evidence, s_state.voice ? 'V' : '-', s_state.ducked ? 'd' : '-',
                     blind ? 'b' : '-');
        }
        if (action == KBX_BARGE_DUCK) {
            audio_duck(DUCK_MS);
            ++s_ducks;
            ESP_LOGI(TAG, "voice over the reply: mic %.0f, rest %.0f, playback %.0f dBFS, filter leaves %.1f dB "
                     "-> reply ducked %u ms", (double)mic, (double)rest, (double)s_state.played_db,
                     (double)s_state.leak_db, (unsigned)DUCK_MS);
        } else if (action == KBX_BARGE_HUSH) {
            audio_hush(DUCK_MS - (uint32_t)((now - s_state.ducked_us) / 1000));
            ++s_hushes;
            ESP_LOGI(TAG, "voice holds: rest %.0f dBFS over %.0f dBFS playback, %u ms after it began -> reply silent",
                     (double)rest, (double)s_state.played_db, (unsigned)((now - s_state.ducked_us) / 1000));
        } else if (action == KBX_BARGE_COMMIT) {
            ++s_commits;
            ESP_LOGI(TAG, "voice barge-in: rest %.0f dBFS over %.0f dBFS playback, %u ms after it began "
                     "-> reply interrupted", (double)rest, (double)s_state.played_db,
                     (unsigned)((now - s_state.ducked_us) / 1000));
            watching = false;
            kbx_barge_reset(&s_state);
            refractory_until_us = now + KBX_BARGE_REFRACTORY_US;
            if (!barge_hand_over(obs, s_frame.mute_epoch)) {
                ++s_refused;
                ESP_LOGW(TAG, "voice barge-in not taken (the transport is not idle); tap still stops the reply");
            }
            audio_duck(0);   /* the next reply, or this one, at its own volume */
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
#if CONFIG_KBX_AUDIO_AEC
    /* Beside the echo canceller: the wake word and "Stop" listen at the same time
     * and fill the other core. */
    const UBaseType_t prio = 5;
    const BaseType_t core = 0;
#else
    const UBaseType_t prio = 4;
    const BaseType_t core = 1;
#endif
    if (xTaskCreatePinnedToCoreWithCaps(barge_task, "kbx_barge", 4096, NULL, prio, NULL, core,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        return -1;
    }
    return 0;
}

void barge_in_log(void)
{
    unsigned tap = 0;
    for (unsigned i = 1; i < KBX_ECHO_TAPS; ++i) {
        if (fabsf(s_filter.path[i]) > fabsf(s_filter.path[tap])) tap = i;
    }
    ESP_LOGI(TAG, "barge-in: ready=%d active=%d voice=%s frames=%u late=%u ducks=%u hushes=%u commits=%u refused=%u "
             "leak=%.1f dB echo=%.2f@%u/%u known=%d room=%.0f dBFS preroll=%u ms",
             (int)s_ready, (int)reply_playing(), barge_in_hears_voice() ? "yes" : "no (Stop and wake word only)",
             (unsigned)s_frames, (unsigned)s_late, (unsigned)s_ducks, (unsigned)s_hushes, (unsigned)s_commits, (unsigned)s_refused,
             (double)s_state.leak_db, (double)s_filter.path[tap], tap, KBX_ECHO_TAPS, (int)s_echo.known,
             (double)s_state.room.floor_dbfs, (unsigned)(PREROLL_FRAMES * 20U));
}

void barge_in_trace(uint32_t seconds)
{
    s_trace_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000;
}
