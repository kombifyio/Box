#pragma once

/* Takes the box's own reply out of the microphone, for the detector that hears
 * a voice over it (barge_in.c). It needs no hardware loopback.
 *
 * The samples the speaker played are known exactly (audio.c copies each I2S
 * buffer as it leaves), and playback and capture run on one clock, so the echo
 * is those samples through a short, constant path. A normalised LMS filter
 * learns that path from the reply itself: 96 taps at 16 kHz are 6 ms, enough
 * for a speaker a few centimetres from the microphone (measured on the round
 * box at full volume: 13/24/34 dB removed, p10/p50/p90; more taps add nothing).
 * What is left is the room, a person and the part of the echo that is not
 * linear; barge_in.h judges that rest.
 *
 * It needs a microphone that is not overdriven: audio.c lowers the preamplifier
 * while a reply plays (mic_near_speaker).
 *
 * Pure (no ESP-IDF includes) so the native test runs the same code.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define KBX_ECHO_FRAME 320U   /* 20 ms at 16 kHz */
#define KBX_ECHO_TAPS  96U
/* Learns fast until it knows the path, then slowly: a voice it has not been
 * told about yet must not bend the path. */
#define KBX_ECHO_STEP_FAST 0.3f
#define KBX_ECHO_STEP_SLOW 0.05f
/* Energy added to the reference, per tap (30 LSB RMS): keeps the filter still
 * in the pauses of a reply, where there is nothing to learn. */
#define KBX_ECHO_QUIET 900.0f
/* An overdriven sample says nothing about the path. */
#define KBX_ECHO_CLIP  32000

typedef struct {
    float path[KBX_ECHO_TAPS];   /* [0] = the newest played sample */
    float kept[KBX_ECHO_TAPS];   /* the path before the last frame */
    float played[KBX_ECHO_TAPS - 1U + KBX_ECHO_FRAME];   /* oldest first */
} kbx_echo_filter_t;

/* A new path (another speaker level never needs this: the reference carries it). */
static inline void kbx_echo_filter_reset(kbx_echo_filter_t *f)
{
    memset(f, 0, sizeof(*f));
}

/* The played samples no longer continue the last frame; the path still holds. */
static inline void kbx_echo_filter_gap(kbx_echo_filter_t *f)
{
    memset(f->played, 0, sizeof(f->played));
}

/* A microphone at its limit: the frame is not the sum of echo and voice. */
static inline bool kbx_echo_filter_clipped(const int16_t *mic)
{
    for (unsigned i = 0; i < KBX_ECHO_FRAME; ++i) {
        if (mic[i] >= KBX_ECHO_CLIP || mic[i] <= -KBX_ECHO_CLIP) return true;
    }
    return false;
}

/* One frame: rest = mic without the echo of played. Learns the path while it
 * runs, by step; kbx_echo_filter_undo() takes this frame's learning back. */
static inline void kbx_echo_filter_run(kbx_echo_filter_t *f, const int16_t *mic,
    const int16_t *played, float step, int16_t *rest)
{
    memmove(f->played, f->played + KBX_ECHO_FRAME, (KBX_ECHO_TAPS - 1U) * sizeof(float));
    float *now = f->played + KBX_ECHO_TAPS - 1U;
    for (unsigned i = 0; i < KBX_ECHO_FRAME; ++i) now[i] = (float)played[i];
    memcpy(f->kept, f->path, sizeof(f->kept));
    float energy = 0.0f;
    for (unsigned k = 1; k < KBX_ECHO_TAPS; ++k) energy += now[-(int)k] * now[-(int)k];
    for (unsigned i = 0; i < KBX_ECHO_FRAME; ++i) {
        const float *x = now + i;
        energy += x[0] * x[0];
        float echo = 0.0f;
        for (unsigned k = 0; k < KBX_ECHO_TAPS; ++k) echo += f->path[k] * x[-(int)k];
        const float left = (float)mic[i] - echo;
        if (mic[i] < KBX_ECHO_CLIP && mic[i] > -KBX_ECHO_CLIP) {
            const float g = step * left /
                ((energy > 0.0f ? energy : 0.0f) + KBX_ECHO_QUIET * (float)KBX_ECHO_TAPS);
            for (unsigned k = 0; k < KBX_ECHO_TAPS; ++k) f->path[k] += g * x[-(int)k];
        }
        const float oldest = x[-(int)(KBX_ECHO_TAPS - 1U)];
        energy -= oldest * oldest;
        rest[i] = left > 32767.0f ? INT16_MAX : left < -32768.0f ? INT16_MIN : (int16_t)left;
    }
}

/* A person spoke in the last frame: what it taught is their voice, not the path. */
static inline void kbx_echo_filter_undo(kbx_echo_filter_t *f)
{
    memcpy(f->path, f->kept, sizeof(f->path));
}
