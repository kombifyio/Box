#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pcm_dsp.h"

/* The turn's microphone FIFO in PSRAM: 32 s of 16 kHz PCM, far beyond any
 * reconnect, account renewal, session start or wake check (seconds), so the
 * words spoken from the wake word on wait here until a socket takes them.
 *
 * Capture is the primitive: a push never fails and never cancels a turn.
 * Should the FIFO ever fill, it drops the oldest wake pre-roll first; once
 * only speech is left it keeps the start of the utterance and counts the
 * newest frame as dropped.
 *
 * Until the input ends, sent frames stay retained (the replay region before
 * head): a session start the server refuses or that breaks before any answer
 * is opened again and hears the whole turn from its first frame
 * (kbx_voice_buffer_rewind). The end of the input (input final, turn end,
 * session end, cancel) resets the FIFO, which scrubs them.
 *
 * Caller serializes access; invalidation scrubs all retained microphone PCM. */
#define KBX_VOICE_BUFFER_FRAMES 1600U
typedef struct {
    int16_t frames[KBX_VOICE_BUFFER_FRAMES][PCM_DSP_OUTPUT_SAMPLES_20MS];
    size_t head;
    size_t count;     /* queued, not sent */
    size_t replay;    /* sent but retained before head, oldest first */
    size_t preroll;   /* wake pre-roll frames at the front (replay, then queue) */
    uint32_t dropped; /* newest frames dropped by a FIFO full of speech */
    bool hold;        /* retain sent frames for a replay */
    bool valid;
} kbx_voice_buffer_t;

static inline void kbx_voice_buffer_reset(kbx_voice_buffer_t *b, bool valid)
{
    memset(b, 0, sizeof(*b));
    b->valid = valid;
    b->hold = valid;
}

static inline size_t kbx_voice_buffer_oldest(const kbx_voice_buffer_t *b)
{
    return (b->head + KBX_VOICE_BUFFER_FRAMES - b->replay) % KBX_VOICE_BUFFER_FRAMES;
}

/* Drops the oldest retained or queued frame (a pre-roll one, or one already
 * sent): never speech the server has not heard. */
static inline bool kbx_voice_buffer_make_room(kbx_voice_buffer_t *b)
{
    if (b->replay) {
        memset(b->frames[kbx_voice_buffer_oldest(b)], 0, PCM_DSP_OUTPUT_BYTES_20MS);
        --b->replay;
        if (b->preroll) --b->preroll;
        return true;
    }
    if (b->preroll && b->count) {
        memset(b->frames[b->head], 0, PCM_DSP_OUTPUT_BYTES_20MS);
        b->head = (b->head + 1U) % KBX_VOICE_BUFFER_FRAMES;
        --b->count;
        --b->preroll;
        return true;
    }
    return false;
}

static inline bool kbx_voice_buffer_push(kbx_voice_buffer_t *b, const int16_t *frame)
{
    if (!b->valid) return false;
    if (b->count + b->replay >= KBX_VOICE_BUFFER_FRAMES && !kbx_voice_buffer_make_room(b)) {
        ++b->dropped;
        return true;
    }
    size_t tail = (b->head + b->count) % KBX_VOICE_BUFFER_FRAMES;
    memcpy(b->frames[tail], frame, PCM_DSP_OUTPUT_BYTES_20MS);
    ++b->count;
    return true;
}

/* The wake pre-roll goes in first, before any captured frame. */
static inline void kbx_voice_buffer_push_preroll(kbx_voice_buffer_t *b, const int16_t *frame)
{
    if (b->valid && b->count + b->replay < KBX_VOICE_BUFFER_FRAMES &&
        kbx_voice_buffer_push(b, frame))
        ++b->preroll;
}

static inline bool kbx_voice_buffer_pop(kbx_voice_buffer_t *b, int16_t *frame)
{
    if (!b->valid || b->count == 0) return false;
    memcpy(frame, b->frames[b->head], PCM_DSP_OUTPUT_BYTES_20MS);
    if (b->hold) {
        ++b->replay;
    } else {
        memset(b->frames[b->head], 0, PCM_DSP_OUTPUT_BYTES_20MS);
        if (b->preroll) --b->preroll;
    }
    b->head = (b->head + 1U) % KBX_VOICE_BUFFER_FRAMES;
    --b->count;
    return true;
}

/* Queue every retained frame again, oldest first: the next session hears the
 * turn from its start. Returns the frames requeued. */
static inline size_t kbx_voice_buffer_rewind(kbx_voice_buffer_t *b)
{
    if (!b->valid) return 0;
    size_t n = b->replay;
    b->head = kbx_voice_buffer_oldest(b);
    b->count += n;
    b->replay = 0;
    return n;
}
