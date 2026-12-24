#pragma once

/* Voice barge-in: a person interrupts the reply by speaking.
 *
 * The box knows exactly what it plays. echo_filter.h takes that out of the
 * microphone; this header judges what is left (the rest), frame by frame, as
 * RMS levels. A person speaking over the reply adds energy the played samples
 * cannot explain.
 *
 * What the filter leaves of the reply still rises and falls with it, so the
 * detector learns how far the rest stands over what was played (leak_db): high
 * for a filter that has just started, low once it knows the speaker's path.
 * Evidence is the sum, over frames, of how far the rest stands above that. One
 * loud syllable of the reply hides a voice for a moment and costs little; a
 * pause of the reply shows it and counts much.
 *
 * Once the filter has proven that it takes the reply out (KBX_BARGE_LEAK_PROVEN_DB)
 * there is no quieter reply, only a short silence: at volume 100 loud vowels and hard
 * changes of sound still stand out every few seconds, and each time the reply would
 * dip for up to 1.3 s. Evidence goes straight to the silence (kbx_barge_rule_t). In it
 * nothing of the reply is left: a voice that is still there interrupts, and without
 * one the reply goes on after about 0.2 s. On the round box the detector then expects
 * more of the reply for a moment (kbx_barge_was_reply), so one hard passage does not
 * silence it twice, and a box that was moved falls back to the stages below. There one
 * word is not enough; on the RLCD 4.2 it is ("Stop").
 *
 * Before that the filter leaves too much, and it takes three stages, because a level
 * alone cannot tell the rest of a loud reply from a voice when the speaker is closer
 * to the microphone than the person is. (The RLCD 4.2 only learns then: prove, below.)
 *
 *  1. DUCK - KBX_BARGE_DUCK_EVIDENCE. The reply drops 12 dB for 1300 ms
 *     (audio_duck). A real voice in the room keeps its level; everything the
 *     reply causes falls.
 *  2. HUSH - KBX_BARGE_HUSH_EVIDENCE over the ducked reply, from a rest that did
 *     NOT fall with the duck: its distance to the played level must have grown by
 *     KBX_BARGE_CONFIRM_DB. The box's own echo keeps that distance, whatever it
 *     is. The reply runs on in silence until the decision: a loud vowel hides a
 *     voice even 12 dB lower and would take back what the voice has shown.
 *  3. COMMIT - KBX_BARGE_COMMIT_EVIDENCE in all, not before KBX_BARGE_HOLD_US
 *     after the duck and KBX_BARGE_HUSH_HOLD_US after the silence,
 *     and a voice that is still heard while the reply is silent, which no echo
 *     can be. From KBX_BARGE_SURE_US on, KBX_BARGE_SURE_EVIDENCE decides too: a
 *     voice may draw breath just then. A person who keeps talking interrupts the
 *     reply (barge_in.c cancels it and starts their turn), and the frames already
 *     spoken travel with the new turn as its pre-roll, so nothing said is lost.
 *
 * Guardrails: nothing counts during KBX_BARGE_SETTLE_US after the reply starts,
 * nothing below KBX_BARGE_FLOOR_DBFS or within KBX_BARGE_ROOM_MARGIN_DB of the
 * room, nothing while the microphone is overdriven, a mute epoch ends the input
 * (audio_observer), and barge_in.c holds the reply while the detector is
 * refractory.
 *
 * Pure (no ESP-IDF includes) so the native test pins the decision.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* All microphone levels here are RMS dBFS at the normal preamplifier setting
 * and 1x observer gain; barge_in.c adds what audio_mic_near_speaker() took. */

/* How far the unfiltered echo stands over the played level (round box: 25 dB).
 * The detector starts here and learns the real distance from the reply. */
#define KBX_BARGE_LEAK_DB       27.0f
#define KBX_BARGE_LEAK_MIN_DB   (-25.0f)
/* Learned per loud frame, a little above the middle of what the filter leaves. */
#define KBX_BARGE_LEAK_STEP_DB  0.3f
#define KBX_BARGE_LEAK_RISE_DB  0.45f
/* A rest this far over the expected one is not the reply: nothing to learn. */
#define KBX_BARGE_LEAK_JUMP_DB  12.0f
/* From here on the filter knows the path and learns slowly (barge_in.c). */
#define KBX_BARGE_LEAK_GOOD_DB  0.0f
/* Up to here the filter has proven that it takes the reply out: what is left
 * can be told from a voice (kbx_barge_unproven). */
#define KBX_BARGE_LEAK_PROVEN_DB 8.0f
/* With a proven filter the evidence silences the reply without a duck before it.
 * The evidence that then interrupts it, and how much a frame of that silence says
 * against a voice. */
#define KBX_BARGE_PROVEN_COMMIT   40.0f
#define KBX_BARGE_PROVEN_AGAINST_DB 6.0f
/* How far a voice must stand over what the filter leaves, the least that is
 * counted as left (over what was played), how much a frame says against a voice
 * while the reply is heard, the evidence that silences it, and how long the voice
 * must go on then. */
typedef struct {
    float margin_db;
    float least_leak_db;
    float against_db;
    float evidence;
    int64_t hold_us;
    bool learns;          /* takes a loud onset and a silence without a voice for the reply's own */
} kbx_barge_rule_t;
/* The RLCD 4.2: other ways to stop the reply stay open, one word ("Stop") must do. */
#define KBX_BARGE_RULE_PROVE ((kbx_barge_rule_t){6.0f, 0.0f, 6.0f, 24.0f, (int64_t)100 * 1000, false})
/* The round box: a voice is the only way, so a quiet one must do as well, but not a
 * cough or a door. Its filter leaves about 8 dB less than was played. */
#define KBX_BARGE_RULE_VOICE ((kbx_barge_rule_t){3.0f, -8.0f, 2.0f, 36.0f, (int64_t)240 * 1000, true})
/* A reply that gets this much louder from one frame to the next is distorted for a
 * moment: that frame says nothing for a voice. */
#define KBX_BARGE_ONSET_DB        8.0f
/* Below this the reply is too quiet to teach anything. */
#define KBX_BARGE_LOUD_DBFS     (-45.0f)
/* What the room still returns of the reply after it has fallen silent, per
 * frame. */
#define KBX_BARGE_DECAY_DB      3.0f
/* How far the rest must stand over the expected one before a frame speaks for a
 * voice, and how much one frame can say for and against it (dB). */
#define KBX_BARGE_MARGIN_DB     4.0f
#define KBX_BARGE_FRAME_FOR_DB  12.0f
#define KBX_BARGE_FRAME_AGAINST_DB 3.0f
/* Evidence (dB summed over frames) that ducks the reply: at least two frames
 * (40 ms) of a clear voice; and that interrupts the ducked one. */
#define KBX_BARGE_DUCK_EVIDENCE   13.0f
#define KBX_BARGE_COMMIT_EVIDENCE 28.0f
/* Evidence over the ducked reply that silences it until the decision. */
#define KBX_BARGE_HUSH_EVIDENCE   8.0f
/* ... and evidence that decides even while the voice draws breath. */
#define KBX_BARGE_SURE_EVIDENCE   44.0f
/* No more than this is remembered: a voice that stopped 220 ms ago has. */
#define KBX_BARGE_MOST_EVIDENCE   60.0f
/* Nothing quieter than this is a person in front of the box. */
#define KBX_BARGE_FLOOR_DBFS    (-55.0f)
/* How far a voice must stand over the room itself (a fan, a server, traffic),
 * learned while nothing plays: without this a room louder than the floor above
 * interrupts every reply before it starts. */
#define KBX_BARGE_ROOM_MARGIN_DB 12.0f
/* A frame without any playback reads as this (no echo to explain), and one with
 * the microphone off (the gate of a cue): that is not the room. */
#define KBX_BARGE_SILENCE_DBFS  (-100.0f)
#define KBX_BARGE_MUTED_DBFS    (-90.0f)
/* Between two words the reply still carries its last digit or a faint hiss: no
 * echo of that is ever heard over a room, so it counts as silence. */
#define KBX_BARGE_PLAYED_MIN_DBFS (-70.0f)
/* The first echo is still on its way: no decision before this. */
#define KBX_BARGE_SETTLE_US     ((int64_t)300 * 1000)
/* Duck duration matching audio_duck(1300): once expired, reset ducked state
 * so a later softer utterance can duck and commit cleanly. */
#define KBX_BARGE_DUCK_US       ((int64_t)1300 * 1000)
/* With nothing that speaks for a voice, the reply comes back this early. */
#define KBX_BARGE_DOUBT_US      ((int64_t)800 * 1000)
/* ... and a silenced one this early after it fell silent. */
#define KBX_BARGE_HUSH_DOUBT_US ((int64_t)300 * 1000)
/* No interruption sooner after the duck: a cough, a door or one loud word ends
 * before it. */
#define KBX_BARGE_HOLD_US       ((int64_t)260 * 1000)
#define KBX_BARGE_SURE_US       ((int64_t)340 * 1000)
/* ... nor sooner after it fell silent: a click in a reply that is ducked already
 * must not end it. */
#define KBX_BARGE_HUSH_HOLD_US  ((int64_t)100 * 1000)
/* While the reply is still on its way nothing has to stop, so nothing is
 * hurried: a short sound in the room must not cost the answer. */
#define KBX_BARGE_WAIT_HOLD_US  ((int64_t)700 * 1000)
/* The duck is 12 dB (audio_duck). The reply's own echo keeps its distance to
 * what was played; a person gains those 12 dB on it, of which this many must
 * show. */
#define KBX_BARGE_CONFIRM_DB    6.0f
/* From one frame to the next the distance of an echo swings by this much. */
#define KBX_BARGE_GAP_SWING_DB  6.0f
/* A distance up to this is never doubted: the filter does leave that much of a
 * loud vowel. */
#define KBX_BARGE_GAP_SURE_DB   6.0f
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

/* Computes frame RMS in dBFS (-100..0) for S16 LE mono PCM. */
static inline float kbx_barge_rms_dbfs(const int16_t *pcm, int samples)
{
    if (!pcm || samples <= 0) return KBX_BARGE_SILENCE_DBFS;
    float sum = 0.0f;
    for (int i = 0; i < samples; ++i) sum += (float)pcm[i] * (float)pcm[i];
    if (sum <= 0.0f) return KBX_BARGE_SILENCE_DBFS;
    const float db = 10.0f * log10f(sum / (float)samples) - 90.31f;   /* 20 log10(32768) */
    return db < KBX_BARGE_SILENCE_DBFS ? KBX_BARGE_SILENCE_DBFS : db;
}

/* What was played, as kbx_barge_step wants it. */
static inline float kbx_barge_played_dbfs(const int16_t *pcm, int samples)
{
    const float db = kbx_barge_rms_dbfs(pcm, samples);
    return db < KBX_BARGE_PLAYED_MIN_DBFS ? KBX_BARGE_SILENCE_DBFS : db;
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
    KBX_BARGE_HUSH,     /* it holds against the ducked reply: silence the reply */
    KBX_BARGE_COMMIT,   /* the person kept talking: interrupt the reply */
} kbx_barge_action_t;

typedef struct {
    bool armed;           /* the reply plays and the detector may act */
    int64_t armed_us;     /* when it started playing (settle window) */
    float evidence;       /* for a voice, in the current stage */
    bool voice;           /* the last frame spoke for a voice */
    bool ducked;          /* the reply is currently ducked */
    int64_t ducked_us;    /* when it was ducked */
    bool hushed;          /* ... and is silent since */
    int64_t hushed_us;
    float played_db;      /* what of the reply can still be heard */
    float rest_sum, played_sum;   /* energy since the evidence of stage 1 began */
    float gap_db;         /* rest over played in that time, when it ducked */
    /* Learned; both outlive reset and arm. */
    bool leak_known;
    float leak_db;        /* the filter's rest over what was played */
    kbx_noise_floor_t room; /* the room without a voice */
    bool room_known;      /* room.floor_dbfs was ever measured */
    bool started;         /* something of the reply was played in this window */
    bool prove;           /* set by the caller: nothing stops a reply the filter
                           * does not take out */
} kbx_barge_t;

/* The reply plays and the filter does not take it out: not yet, or never,
 * because the speaker distorts it. Any loud syllable could pass for a voice, so
 * the detector only learns. For a board that has another way to be stopped by
 * voice, the wake word and "Stop" (the RLCD 4.2, through its echo canceller). */
static inline bool kbx_barge_unproven(const kbx_barge_t *s)
{
    return s->prove && s->started && s->leak_db > KBX_BARGE_LEAK_PROVEN_DB;
}

static inline void kbx_barge_clear(kbx_barge_t *s)
{
    s->evidence = 0.0f;
    s->rest_sum = 0.0f;
    s->played_sum = 0.0f;
}

static inline void kbx_barge_reset(kbx_barge_t *s)
{
    s->armed = false;
    s->armed_us = 0;
    s->voice = false;
    s->ducked = false;
    s->ducked_us = 0;
    s->hushed = false;
    s->played_db = KBX_BARGE_SILENCE_DBFS;
    s->gap_db = 0.0f;
    kbx_barge_clear(s);
    if (!s->leak_known) {
        s->leak_known = true;
        s->leak_db = KBX_BARGE_LEAK_DB;
    }
}

/* A new reply window: the person has just finished, so the next frame without
 * playback is the room. Until then the level of the last window stands. */
static inline void kbx_barge_listen_to_room(kbx_barge_t *s)
{
    s->room.initialized = false;
    s->started = false;
}

static inline void kbx_barge_arm(kbx_barge_t *s, int64_t now_us)
{
    kbx_barge_reset(s);
    s->armed = true;
    s->armed_us = now_us;
}

/* One frame of evidence: how far the rest stands over what it had to reach. */
static inline void kbx_barge_weigh(kbx_barge_t *s, float over_db, float against_db)
{
    if (over_db > KBX_BARGE_FRAME_FOR_DB) over_db = KBX_BARGE_FRAME_FOR_DB;
    if (over_db < -against_db) over_db = -against_db;
    s->evidence += over_db;
    if (s->evidence < 0.0f) s->evidence = 0.0f;
    if (s->evidence > KBX_BARGE_MOST_EVIDENCE) s->evidence = KBX_BARGE_MOST_EVIDENCE;
}

/* How far the rest stood over the reply while the evidence was collected. */
static inline void kbx_barge_sum(kbx_barge_t *s, float rest_dbfs)
{
    s->rest_sum += powf(10.0f, rest_dbfs / 10.0f);
    s->played_sum += powf(10.0f, s->played_db / 10.0f);
}

static inline float kbx_barge_gap(const kbx_barge_t *s)
{
    return 10.0f * log10f(s->rest_sum / s->played_sum);
}

/* Nobody went on speaking, so what looked like a voice was the reply: the filter
 * leaves more of it than learned. */
static inline void kbx_barge_was_reply(kbx_barge_t *s)
{
    if (s->gap_db > s->leak_db && s->gap_db < KBX_BARGE_LEAK_DB) s->leak_db = s->gap_db;
}

/* One 20 ms frame while the reply plays or is on its way: rest_dbfs is what the
 * echo filter left of the microphone, played_dbfs the reply inside the same
 * 20 ms (KBX_BARGE_SILENCE_DBFS without one), overdriven a microphone at its
 * limit, which says nothing. Returns what the caller must do; the caller
 * re-arms (or resets) after KBX_BARGE_COMMIT. */
static inline kbx_barge_action_t kbx_barge_step(kbx_barge_t *s, float rest_dbfs,
    float played_dbfs, bool overdriven, int64_t now_us)
{
    if (!s->armed) return KBX_BARGE_NONE;
    const float before_db = s->played_db > KBX_BARGE_PLAYED_MIN_DBFS ? s->played_db : KBX_BARGE_PLAYED_MIN_DBFS;
    s->played_db -= KBX_BARGE_DECAY_DB;
    if (played_dbfs > s->played_db) s->played_db = played_dbfs;
    /* A cue plays too, but with the microphone off or at its normal setting,
     * where the speaker overdrives it. */
    if (played_dbfs > KBX_BARGE_SILENCE_DBFS && rest_dbfs > KBX_BARGE_MUTED_DBFS && !overdriven) s->started = true;
    if (s->played_db < KBX_BARGE_PLAYED_MIN_DBFS) s->played_db = KBX_BARGE_SILENCE_DBFS;

    const float expected = s->played_db + s->leak_db;
    const bool proven = s->started && s->leak_db <= KBX_BARGE_LEAK_PROVEN_DB;
    const kbx_barge_rule_t rule = s->prove ? KBX_BARGE_RULE_PROVE : KBX_BARGE_RULE_VOICE;
    float needed = expected + KBX_BARGE_MARGIN_DB;
    if (proven) {
        needed = s->played_db + rule.margin_db + (s->leak_db > rule.least_leak_db ? s->leak_db : rule.least_leak_db);
    }
    const float room = s->room_known
        ? s->room.floor_dbfs + KBX_BARGE_ROOM_MARGIN_DB : KBX_BARGE_FLOOR_DBFS;
    if (needed < room) needed = room;
    if (needed < KBX_BARGE_FLOOR_DBFS) needed = KBX_BARGE_FLOOR_DBFS;
    const bool settling = now_us - s->armed_us < KBX_BARGE_SETTLE_US;
    const bool silent = s->played_db <= KBX_BARGE_SILENCE_DBFS;
    /* What is heard without playback is first of all the room, whatever its
     * level; before any room was measured not even a pause tells a voice. */
    const bool room_first = !s->ducked && !s->room.initialized &&
        (silent || (!s->room_known && played_dbfs <= KBX_BARGE_SILENCE_DBFS));
    const bool heard = !overdriven && !room_first && rest_dbfs > needed;
    const bool unproven = kbx_barge_unproven(s);
    s->voice = heard && !settling && !unproven;

    if (silent && rest_dbfs > KBX_BARGE_MUTED_DBFS) {
        /* A person who already speaks while the detector settles is not the room. */
        (void)kbx_noise_floor_observe(&s->room, rest_dbfs, heard || s->ducked);
        s->room_known = s->room_known || s->room.initialized;
    } else if (!silent && played_dbfs >= KBX_BARGE_LOUD_DBFS && !overdriven && !s->voice && !s->ducked &&
               rest_dbfs < expected + KBX_BARGE_LEAK_JUMP_DB) {
        s->leak_db += rest_dbfs > expected ? KBX_BARGE_LEAK_RISE_DB : -KBX_BARGE_LEAK_STEP_DB;
        if (s->leak_db < KBX_BARGE_LEAK_MIN_DB) s->leak_db = KBX_BARGE_LEAK_MIN_DB;
        if (s->leak_db > KBX_BARGE_LEAK_DB) s->leak_db = KBX_BARGE_LEAK_DB;
    }
    if (settling) return KBX_BARGE_NONE;
    if (unproven) {
        s->ducked = false;
        s->hushed = false;
        kbx_barge_clear(s);
        return KBX_BARGE_NONE;
    }

    if (proven) {
        if (overdriven || room_first) return KBX_BARGE_NONE;
        float over = rest_dbfs - needed;
        if (rule.learns && over > 0.0f && s->played_db - before_db > KBX_BARGE_ONSET_DB) over = 0.0f;
        kbx_barge_weigh(s, over, s->hushed ? KBX_BARGE_PROVEN_AGAINST_DB : rule.against_db);
        if (!s->hushed) {
            if (s->evidence <= 0.0f) kbx_barge_clear(s);
            else kbx_barge_sum(s, rest_dbfs);
        }
        if (!s->hushed && s->evidence >= rule.evidence) {
            s->gap_db = kbx_barge_gap(s);
            s->ducked = true;
            s->hushed = true;
            s->ducked_us = now_us;
            s->hushed_us = now_us;
            return KBX_BARGE_HUSH;
        }
        /* The reply is silent now: a voice that is still there is not the reply, and
         * even if it is too quiet to interrupt, there is nothing to learn from it. */
        if (s->hushed && s->voice && played_dbfs <= KBX_BARGE_SILENCE_DBFS) {
            if (s->evidence >= KBX_BARGE_PROVEN_COMMIT && now_us - s->hushed_us >= rule.hold_us) return KBX_BARGE_COMMIT;
            s->gap_db = s->leak_db;
        }
        if (s->ducked && (s->evidence <= 0.0f || now_us - s->ducked_us >= KBX_BARGE_DUCK_US)) {
            if (rule.learns) kbx_barge_was_reply(s);
            s->ducked = false;
            s->hushed = false;
            kbx_barge_clear(s);
        }
        return KBX_BARGE_NONE;
    }

    if (s->ducked && (now_us - s->ducked_us >= (s->evidence > 0.0f ? KBX_BARGE_DUCK_US : KBX_BARGE_DOUBT_US) ||
            (s->hushed && s->evidence <= 0.0f && now_us - s->hushed_us >= KBX_BARGE_HUSH_DOUBT_US))) {
        kbx_barge_was_reply(s);
        s->ducked = false;
        s->hushed = false;
        kbx_barge_clear(s);
        return KBX_BARGE_NONE;
    }
    if (overdriven || room_first) return KBX_BARGE_NONE;
    if (!s->ducked) {
        kbx_barge_weigh(s, rest_dbfs - needed, KBX_BARGE_FRAME_AGAINST_DB);
        if (s->evidence <= 0.0f) {
            kbx_barge_clear(s);
            return KBX_BARGE_NONE;
        }
        kbx_barge_sum(s, rest_dbfs);
        if (s->evidence < KBX_BARGE_DUCK_EVIDENCE) return KBX_BARGE_NONE;
        s->gap_db = kbx_barge_gap(s);
        s->ducked = true;
        s->ducked_us = now_us;
        s->evidence = 0.0f;   /* the confirmation counts over the ducked reply */
        return KBX_BARGE_DUCK;
    }
    /* A distance measured in a quiet moment of the reply can be the voice's own.
     * One loud ducked frame that falls well below it shows that. */
    float gap = rest_dbfs - played_dbfs + KBX_BARGE_GAP_SWING_DB;
    if (gap < KBX_BARGE_GAP_SURE_DB) gap = KBX_BARGE_GAP_SURE_DB;
    if (!overdriven && played_dbfs >= KBX_BARGE_LOUD_DBFS && gap < s->gap_db) s->gap_db = gap;
    if (s->gap_db < KBX_BARGE_LEAK_DB) {
        const float same = s->played_db + s->gap_db + KBX_BARGE_CONFIRM_DB;
        kbx_barge_weigh(s, rest_dbfs - (needed > same ? needed : same), KBX_BARGE_FRAME_AGAINST_DB);
    } else if (rest_dbfs <= needed || rest_dbfs > s->played_db + KBX_BARGE_LEAK_DB) {
        kbx_barge_weigh(s, rest_dbfs - needed, KBX_BARGE_FRAME_AGAINST_DB);
    } else {
        /* Stage 1 was tripped in a pause of the reply, so there is no distance to
         * compare with, and an unfiltered echo could be this loud. */
        return KBX_BARGE_NONE;
    }
    /* Never before its first word: that would be lost to any noise in the room. */
    if (!s->hushed && s->started) {
        if (s->evidence < KBX_BARGE_HUSH_EVIDENCE) return KBX_BARGE_NONE;
        s->hushed = true;
        s->hushed_us = now_us;
        return KBX_BARGE_HUSH;
    }
    const int64_t held = now_us - s->ducked_us;
    if (s->evidence < KBX_BARGE_COMMIT_EVIDENCE || held < (s->started ? KBX_BARGE_HOLD_US : KBX_BARGE_WAIT_HOLD_US) ||
        (s->hushed && now_us - s->hushed_us < KBX_BARGE_HUSH_HOLD_US)) {
        return KBX_BARGE_NONE;
    }
    /* The reply is silent now: a voice that is still there is not the reply. */
    if (played_dbfs <= KBX_BARGE_SILENCE_DBFS && s->voice) return KBX_BARGE_COMMIT;
    return s->evidence >= KBX_BARGE_SURE_EVIDENCE && held >= KBX_BARGE_SURE_US ? KBX_BARGE_COMMIT : KBX_BARGE_NONE;
}

/* Runtime (barge_in.c). start returns 0 on success, nonzero when the detector
 * could not be created (the box then keeps tap-to-stop). log backs `KBX barge?`,
 * trace `KBX barge trace` (levels only, never audio). */
int barge_in_start(void);
/* A voice over the reply that plays now interrupts it. false: only the wake
 * word, "Stop" or a tap does. */
bool barge_in_hears_voice(void);
void barge_in_log(void);
void barge_in_trace(uint32_t seconds);
