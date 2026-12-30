/*
 * kombify box - microWakeWord engine (TensorFlow Lite Micro streaming models
 * on a shared microWakeWord audio frontend), as ESPHome's micro_wake_word
 * runs it on the ESP32-S3. One instance hosts up to MWW_MAX_MODELS concurrent
 * models sharing one 40-channel mel-spectrogram frontend; wakeword.c owns the
 * start gates, heap floors and crash guard and treats this as a second engine
 * kind next to ESP-SR WakeNet9.
 *
 * Memory: the instance, the tensor arenas, the resource-variable arenas and
 * the frontend state are allocated in PSRAM. The models stay in the app image.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MWW_MAX_MODELS 2

typedef struct mww mww_t;

typedef struct {
    const uint8_t *model;     /* .tflite flatbuffer, 16-byte aligned */
    size_t model_size;
    size_t arena_size;        /* manifest tensor_arena_size; probed upward if short */
    int window;               /* manifest sliding_window_size */
} mww_model_t;

/* Builds the frontend and slot 0 interpreter; *out is NULL on failure.
 * ESP_ERR_NO_MEM: allocation failed (retry later); others: model problem. */
esp_err_t mww_create(const mww_model_t *model, float cutoff, mww_t **out);
/* Attaches an additional streaming model to an existing instance, sharing its
 * audio frontend and op resolver. On failure (e.g. ESP_ERR_NO_MEM), slot 0
 * stays intact. *slot_out receives the assigned slot index when non-NULL. */
esp_err_t mww_add_model(mww_t *m, const mww_model_t *desc, float cutoff, int *slot_out);
int mww_model_count(const mww_t *m);
void mww_destroy(mww_t *m);
/* Clears the frontend, every active model's streaming state and sliding
 * window; no detection for the next 1 s of audio (100 feature slices). */
void mww_reset(mww_t *m);
/* 0.5 ... 0.999; quantized to the model's uint8 output like ESPHome. */
void mww_set_cutoff(mww_t *m, float cutoff);
void mww_set_cutoff_slot(mww_t *m, int slot, float cutoff);
/* Feeds 16 kHz mono PCM through the shared frontend and every active model.
 * Returns the total number of model invocations, or <0 on an invoke error.
 * When one or more slots cross their cutoff, selects the highest window mean
 * (ties favor slot 0), writes *hit_slot and *hit_mean_out, and clears/cools
 * off all active slots so one utterance triggers at most one wake word. */
int mww_feed_multi(mww_t *m, const int16_t *pcm, int samples, int *hit_slot, float *hit_mean_out);
/* Single-model convenience wrapper around mww_feed_multi(). */
int mww_feed(mww_t *m, const int16_t *pcm, int samples, bool *hit);
/* Last invocation's probability (slot 0) and the window mean at the last hit, 0..1. */
float mww_last_probability(const mww_t *m);
float mww_hit_mean(const mww_t *m);
/* The highest sliding-window mean seen since the last call (0 when none was
 * computed, e.g. during the 1 s cool-off after a reset or a hit), then cleared.
 * The detector reads it once per frame to see a near miss that did not fire. */
float mww_take_peak_mean(mww_t *m);
float mww_take_peak_mean_slot(mww_t *m, int slot);
/* Sum of arena sizes / used bytes across all active slots. */
size_t mww_arena_size(const mww_t *m);
size_t mww_arena_used(const mww_t *m);

#ifdef __cplusplus
}
#endif
