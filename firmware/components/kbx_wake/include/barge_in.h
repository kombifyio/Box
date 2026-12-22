#pragma once

/* Voice barge-in where the board has no echo canceller (round S3 box,
 * KBX_BOARD_WAVESHARE_185C: no speaker loopback, so audio_aec_active() is false
 * and the wake word cannot listen through the reply).
 *
 * The reply itself is the only echo reference available there: the codec
 * output level (audio_speaker_level, a peak VU of what actually played) says
 * how loud the echo at the microphone should be, and the microphone says how
 * loud the room is. A person speaking over the reply adds energy the playback
 * reference cannot explain.
 *
 * Two stages, because a single energy threshold cannot tell self-echo from a
 * voice when the speaker is closer to the microphone than the person is:
 *
 *  1. DUCK - KBX_BARGE_DUCK_FRAMES consecutive frames that exceed the expected
 *     echo by KBX_BARGE_MARGIN_DB. The reply drops 12 dB for 1300 ms
 *     (audio_duck). A real voice elsewhere in the room keeps its level; the
 *     echo falls with the duck.
 *  2. COMMIT - KBX_BARGE_COMMIT_FRAMES more such frames over the ducked reply,
 *     counted once the duck can be heard at the microphone, and (the independent half) a microphone that did NOT fall with the duck:
 *     the box's own echo drops KBX_BARGE_DUCK_DB with the playback it comes
 *     from, a person in the room keeps their level. Self-echo therefore cannot
 *     reach this stage even when the coupling constant is wrong, which is what
 *     makes the first stage safe to be generous with. A person who keeps
 *     talking interrupts the reply (barge_in.c cancels it and starts their
 *     turn), and the frames already spoken travel with the new turn as its
 *     pre-roll, so nothing said is lost.
 *
 * Guardrails: nothing counts during KBX_BARGE_SETTLE_US after the reply starts
 * (the reference lags the first echo), nothing below KBX_BARGE_FLOOR_DBFS (a
 * quiet room is not a voice), a mute epoch ends the input (audio_observer), and
 * barge_in.c holds the reply while the detector is refractory.
 *
 * Pure (no ESP-IDF includes) so the native test pins the decision.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Speaker -> microphone loss of the box in its room, in dB (the echo the
 * reference explains), calibrated for unboosted 1x observer audio (256 Q8).
 * Bench-calibrated per board: `KBX barge?` prints the measured excess,
 * `KBX barge coupling <dB>` sets it until reboot
 * (docs/voice-barge-in.md has the measurement and the acceptance). */
#define KBX_BARGE_COUPLING_DB   24.0f
/* How far the microphone must stand over that echo to count as a voice. */
#define KBX_BARGE_MARGIN_DB     6.0f
/* Nothing quieter than this (at 1x observer gain) is a person in front of the box. */
#define KBX_BARGE_FLOOR_DBFS    (-55.0f)
/* How far a voice must stand over the room itself (a fan, a server, traffic),
 * learned while nothing plays. Between the question and the first word of the
 * reply there is no echo to compare with: without this a room louder than the
 * floor above interrupts every reply before it starts. */
#define KBX_BARGE_ROOM_MARGIN_DB 8.0f
/* From here the microphone is overdriven, by the box's own loud speaker beside
 * it: the level no longer says how loud the sound is, nor whether it fell with
 * the duck, so such a frame is no sign of a person. */
#define KBX_BARGE_CLIP_DBFS     (-1.0f)
/* A frame without any playback reads as this (no echo to explain). */
#define KBX_BARGE_SILENCE_DBFS  (-100.0f)
/* The reference follows the codec with a lag: no decision before this. */
#define KBX_BARGE_SETTLE_US     ((int64_t)300 * 1000)
/* 5 x 20 ms (100 ms) of voice duck the reply, 6 x 20 ms (120 ms) over the
 * ducked reply commit, tolerating brief consonant/plosive dips up to
 * KBX_BARGE_MAX_DIPS frames once speech has started. */
#define KBX_BARGE_DUCK_FRAMES   5U
#define KBX_BARGE_COMMIT_FRAMES 6U
#define KBX_BARGE_MAX_DIPS      2U
/* Duck duration matching audio_duck(1300): once expired, reset ducked state
 * so a later softer utterance can duck and commit cleanly. */
#define KBX_BARGE_DUCK_US       ((int64_t)1300 * 1000)
/* The duck the confirmation listens through (audio_duck's 12 dB) and how far
 * short of it the microphone must stay: the reply's own echo falls the whole
 * 12 dB, a person in the room does not. */
#define KBX_BARGE_DUCK_DB       12.0f
#define KBX_BARGE_CONFIRM_DB    6.0f
/* The duck reaches the microphone late: samples already in the speaker buffer
 * (128 ms) and in the I2S buffers of both directions still play and return at
 * full level. Until then a frame says nothing about who is talking. */
#define KBX_BARGE_DUCK_LAG_US   ((int64_t)240 * 1000)
/* Speech handed to the new turn: KBX_BARGE_PREROLL_FRAMES x 20 ms. */
#define KBX_BARGE_PREROLL_FRAMES 60U
/* One barge-in per utterance: no second one inside this window. */
#define KBX_BARGE_REFRACTORY_US ((int64_t)2000 * 1000)

/* Adaptive ambient noise-floor tracker for SNR-relative wake arbitration and
 * noise-floor-aware barge-in gating across quiet bedrooms and noisy kitchens. */
typedef struct {
    bool initialized;
    float floor_dbfs;
} kbx_noise_floor_t;

static inline void kbx_noise_floor_reset(kbx_noise_floor_t *nf)
{
    if (!nf) return;
    nf->initialized = false;
    nf->floor_dbfs = -65.0f;
}

/* Computes frame RMS in dBFS (-96..0) for S16 LE mono PCM. */
static inline float kbx_barge_rms_dbfs(const int16_t *pcm, int samples)
{
    if (!pcm || samples <= 0) return -96.0f;
    double sum = 0.0;
    for (int i = 0; i < samples; ++i) {
        const double s = (double)pcm[i] / 32768.0;
        sum += s * s;
    }
    const double rms = sqrt(sum / (double)samples);
    if (rms <= 1e-5) return -96.0f;
    const float db = (float)(20.0 * log10(rms));
    return db < -96.0f ? -96.0f : db;
}

/* Updates ambient noise floor (fast downward decay, slow upward adaptation when
 * idle; frozen during active speech) and returns SNR in dB above the floor.
 * Rejects non-finite observations and initializes only from idle audio. */
static inline float kbx_noise_floor_observe(kbx_noise_floor_t *nf, float rms_dbfs, bool speech_active)
{
    if (!nf || !isfinite(rms_dbfs)) return 0.0f;
    if (rms_dbfs < -96.0f) rms_dbfs = -96.0f;
    if (rms_dbfs > 0.0f) rms_dbfs = 0.0f;
    if (!nf->initialized) {
        if (speech_active) {
            return rms_dbfs - nf->floor_dbfs;
        }
        float init = rms_dbfs;
        if (init < -78.0f) init = -78.0f;
        if (init > -24.0f) init = -24.0f;
        nf->floor_dbfs = init;
        nf->initialized = true;
    } else if (!speech_active) {
        const float alpha = (rms_dbfs < nf->floor_dbfs) ? 0.12f : 0.04f;
        nf->floor_dbfs = nf->floor_dbfs * (1.0f - alpha) + rms_dbfs * alpha;
        if (nf->floor_dbfs < -78.0f) nf->floor_dbfs = -78.0f;
        if (nf->floor_dbfs > -22.0f) nf->floor_dbfs = -22.0f;
    }
    return rms_dbfs - nf->floor_dbfs;
}

typedef enum {
    KBX_BARGE_NONE = 0,
    KBX_BARGE_DUCK,     /* a voice is over the reply: duck it and keep measuring */
    KBX_BARGE_COMMIT,   /* the person kept talking: interrupt the reply */
} kbx_barge_action_t;

typedef struct {
    bool armed;           /* the reply plays and the detector may act */
    int64_t armed_us;     /* when it started playing (settle window) */
    uint16_t run;         /* voice frames of the current stage */
    uint8_t dips;         /* consecutive dip frames tolerated mid-speech */
    bool ducked;          /* the reply is currently ducked */
    float duck_mic_db;    /* microphone level that tripped the duck */
    int64_t duck_until_us;/* when the duck expires and stage 1 re-arms */
    kbx_noise_floor_t room; /* the room without a voice; outlives reset and arm */
} kbx_barge_t;

/* S16 mono frame -> dBFS. Peak, exactly the measure the playback VU below
 * reports, so the coupling constant compares like with like. */
static inline float kbx_barge_dbfs(const int16_t *pcm, int samples)
{
    if (!pcm || samples <= 0) return KBX_BARGE_SILENCE_DBFS;
    int32_t peak = 0;
    for (int i = 0; i < samples; ++i) {
        const int32_t v = pcm[i] < 0 ? -(int32_t)pcm[i] : (int32_t)pcm[i];
        if (v > peak) peak = v;
    }
    if (peak == 0) return KBX_BARGE_SILENCE_DBFS;
    const float db = 20.0f * log10f((float)peak / 32768.0f);
    return db < KBX_BARGE_SILENCE_DBFS ? KBX_BARGE_SILENCE_DBFS : db;
}

/* The codec's peak VU (0..100, audio_speaker_level) -> dBFS. The VU is
 * peak/32768 * 100 on every board of this tree, so this is the played peak. */
static inline float kbx_barge_playback_dbfs(uint32_t vu)
{
    if (vu > 100U) vu = 100U;
    if (vu == 0U) return KBX_BARGE_SILENCE_DBFS;
    return 20.0f * log10f((float)vu / 100.0f);
}

static inline void kbx_barge_reset(kbx_barge_t *s)
{
    s->armed = false;
    s->armed_us = 0;
    s->run = 0;
    s->dips = 0;
    s->ducked = false;
    s->duck_mic_db = KBX_BARGE_SILENCE_DBFS;
    s->duck_until_us = 0;
}

/* A new reply window: the person has just finished, so the next frame without
 * playback is the room. Until then the level of the last window stands. */
static inline void kbx_barge_listen_to_room(kbx_barge_t *s)
{
    s->room.initialized = false;
}

static inline void kbx_barge_arm(kbx_barge_t *s, int64_t now_us)
{
    s->armed = true;
    s->armed_us = now_us;
    s->run = 0;
    s->dips = 0;
    s->ducked = false;
    s->duck_mic_db = KBX_BARGE_SILENCE_DBFS;
    s->duck_until_us = 0;
}

/* One 20 ms frame while the reply plays. coupling_db is the calibrated
 * speaker-to-microphone loss of this box in its room (barge_in.c holds the
 * setting, `KBX barge coupling`), mic_dbfs the frame's level and playback_dbfs
 * what the codec played for it. Returns what the caller must do; the caller
 * re-arms (or resets) after KBX_BARGE_COMMIT. */
static inline kbx_barge_action_t kbx_barge_step(kbx_barge_t *s, float coupling_db,
    float mic_dbfs, float playback_dbfs, int64_t now_us)
{
    if (!s->armed) return KBX_BARGE_NONE;
    if (playback_dbfs <= KBX_BARGE_SILENCE_DBFS) {
        (void)kbx_noise_floor_observe(&s->room, mic_dbfs, s->ducked || s->run >= 2U);
    }
    if (now_us - s->armed_us < KBX_BARGE_SETTLE_US) {
        s->run = 0;
        s->dips = 0;
        return KBX_BARGE_NONE;
    }
    if (s->ducked && now_us >= s->duck_until_us) {
        /* Duck window expired: reset stage 1 and re-arm the settle window so
         * I2S/speaker recovery back to full volume cannot false-trigger. */
        s->ducked = false;
        s->duck_mic_db = KBX_BARGE_SILENCE_DBFS;
        s->duck_until_us = 0;
        s->run = 0;
        s->dips = 0;
        s->armed_us = now_us;
        return KBX_BARGE_NONE;
    }
    if (s->ducked && now_us < s->duck_until_us - KBX_BARGE_DUCK_US + KBX_BARGE_DUCK_LAG_US) {
        return KBX_BARGE_NONE;
    }
    const float expected = playback_dbfs - coupling_db;
    /* 0 is a room not heard yet: the fixed floor alone decides. */
    const float room = s->room.floor_dbfs < 0.0f
        ? s->room.floor_dbfs + KBX_BARGE_ROOM_MARGIN_DB : KBX_BARGE_FLOOR_DBFS;
    bool voice = mic_dbfs >= KBX_BARGE_FLOOR_DBFS && mic_dbfs >= room &&
        mic_dbfs >= expected + KBX_BARGE_MARGIN_DB && mic_dbfs < KBX_BARGE_CLIP_DBFS;
    /* The confirmation asks for evidence the first stage cannot produce: the
     * reply's own echo has just fallen KBX_BARGE_DUCK_DB with the playback it
     * came from, so a microphone that fell with it was echo - the coupling
     * constant alone never has to be right for that. A person in the room keeps
     * their level and passes. */
    if (voice && s->ducked &&
        mic_dbfs < s->duck_mic_db - KBX_BARGE_DUCK_DB + KBX_BARGE_CONFIRM_DB) {
        voice = false;
    }
    if (!voice) {
        if (s->run >= 2U && s->dips < KBX_BARGE_MAX_DIPS) {
            ++s->dips;
        } else {
            s->run = 0;
            s->dips = 0;
        }
        return KBX_BARGE_NONE;
    }
    s->dips = 0;
    if (s->run < UINT16_MAX) ++s->run;
    if (!s->ducked) {
        if (s->run < KBX_BARGE_DUCK_FRAMES) return KBX_BARGE_NONE;
        s->ducked = true;
        s->duck_mic_db = mic_dbfs;
        s->duck_until_us = now_us + KBX_BARGE_DUCK_US;
        s->run = 0;   /* the confirmation counts over the ducked reply */
        s->dips = 0;
        return KBX_BARGE_DUCK;
    }
    return s->run >= KBX_BARGE_COMMIT_FRAMES ? KBX_BARGE_COMMIT : KBX_BARGE_NONE;
}

/* Runtime (barge_in.c). start returns 0 on success, nonzero when the detector
 * could not be created (the box then keeps tap-to-stop). log backs `KBX barge?`;
 * the coupling setter is the bench calibration of KBX_BARGE_COUPLING_DB. The
 * detector only acts where audio_aec_active() is false: with the echo canceller
 * the wake word already barges in (wakeword.c). */
int barge_in_start(void);
void barge_in_log(void);
void barge_in_set_coupling_db(float db);
