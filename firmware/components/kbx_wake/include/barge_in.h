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
 *     and (the independent half) a microphone that did NOT fall with the duck:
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
 * reference explains). Bench-calibrated per board: `KBX barge?` prints the
 * measured excess, `KBX barge coupling <dB>` sets it until reboot
 * (docs/voice-barge-in.md has the measurement and the acceptance). */
#define KBX_BARGE_COUPLING_DB   15.0f
/* How far the microphone must stand over that echo to count as a voice. */
#define KBX_BARGE_MARGIN_DB     8.0f
/* Nothing quieter than this is a person in front of the box. */
#define KBX_BARGE_FLOOR_DBFS    (-45.0f)
/* A frame without any playback reads as this (no echo to explain). */
#define KBX_BARGE_SILENCE_DBFS  (-100.0f)
/* The reference follows the codec with a lag: no decision before this. */
#define KBX_BARGE_SETTLE_US     ((int64_t)300 * 1000)
/* 8 x 20 ms of voice duck the reply, 12 x 20 ms over the ducked reply commit. */
#define KBX_BARGE_DUCK_FRAMES   8U
#define KBX_BARGE_COMMIT_FRAMES 12U
/* The duck the confirmation listens through (audio_duck's 12 dB) and how far
 * short of it the microphone must stay: the reply's own echo falls the whole
 * 12 dB, a person in the room does not. */
#define KBX_BARGE_DUCK_DB       12.0f
#define KBX_BARGE_CONFIRM_DB    6.0f
/* Speech handed to the new turn: KBX_BARGE_PREROLL_FRAMES x 20 ms. */
#define KBX_BARGE_PREROLL_FRAMES 60U
/* One barge-in per utterance: no second one inside this window. */
#define KBX_BARGE_REFRACTORY_US ((int64_t)2000 * 1000)

typedef enum {
    KBX_BARGE_NONE = 0,
    KBX_BARGE_DUCK,     /* a voice is over the reply: duck it and keep measuring */
    KBX_BARGE_COMMIT,   /* the person kept talking: interrupt the reply */
} kbx_barge_action_t;

typedef struct {
    bool armed;         /* the reply plays and the detector may act */
    int64_t armed_us;   /* when it started playing (settle window) */
    uint16_t run;       /* consecutive voice frames of the current stage */
    bool ducked;        /* the reply was ducked for this reply */
    float duck_mic_db;  /* microphone level that tripped the duck */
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
    s->ducked = false;
    s->duck_mic_db = KBX_BARGE_SILENCE_DBFS;
}

static inline void kbx_barge_arm(kbx_barge_t *s, int64_t now_us)
{
    s->armed = true;
    s->armed_us = now_us;
    s->run = 0;
    s->ducked = false;
    s->duck_mic_db = KBX_BARGE_SILENCE_DBFS;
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
    if (now_us - s->armed_us < KBX_BARGE_SETTLE_US) {
        s->run = 0;
        return KBX_BARGE_NONE;
    }
    const float expected = playback_dbfs - coupling_db;
    const bool voice = mic_dbfs >= KBX_BARGE_FLOOR_DBFS &&
        mic_dbfs >= expected + KBX_BARGE_MARGIN_DB;
    if (!voice) {
        s->run = 0;
        return KBX_BARGE_NONE;
    }
    if (s->run < UINT16_MAX) ++s->run;
    if (!s->ducked) {
        if (s->run < KBX_BARGE_DUCK_FRAMES) return KBX_BARGE_NONE;
        s->ducked = true;
        s->duck_mic_db = mic_dbfs;
        s->run = 0;   /* the confirmation counts over the ducked reply */
        return KBX_BARGE_DUCK;
    }
    /* The confirmation asks for evidence the first stage cannot produce: the
     * reply's own echo has just fallen KBX_BARGE_DUCK_DB with the playback it
     * came from, so a microphone that fell with it was echo - the coupling
     * constant alone never has to be right for that. A person in the room keeps
     * their level and passes. */
    if (mic_dbfs < s->duck_mic_db - KBX_BARGE_DUCK_DB + KBX_BARGE_CONFIRM_DB) {
        s->run = 0;
        return KBX_BARGE_NONE;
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
