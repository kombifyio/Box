/*
 * kombify box - microWakeWord engine. See wakeword_mww.h.
 *
 * Follows ESPHome's micro_wake_word (streaming_model.cpp, micro_wake_word.cpp,
 * preprocessor_settings.h): the same frontend settings the models were trained
 * with, the same int8 feature scaling, the same 20 streaming ops, the same
 * sliding-window mean against a uint8 cutoff and the same 100-slice cool-off.
 */
#include "wakeword_mww.h"

#include <new>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "frontend.h"
#include "frontend_util.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"
#include "tensorflow/lite/schema/schema_generated.h"

static const char *TAG = "kbx_wake";

/* preprocessor_settings.h: every microWakeWord model is trained with these. */
#define FEATURE_SIZE       40
#define FEATURE_MS         30
#define FEATURE_STEP_MS    10
#define SAMPLE_RATE        16000
#define MIN_SLICES         100   /* 1 s cool-off after a reset or a hit */
#define VAR_ARENA_SIZE     1024
#define MAX_RESOURCE_VARS  20
#define MAX_WINDOW         16
/* Boards without PSRAM (the ESP32-C6 variant) keep the engine in internal RAM. */
#if CONFIG_SPIRAM
#define CAPS_PSRAM         (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define CAPS_PSRAM         (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#endif

typedef struct {
    uint8_t *arena;
    size_t arena_size;
    uint8_t *var_arena;
    tflite::MicroAllocator *ma;
    tflite::MicroResourceVariables *mrv;
    alignas(16) unsigned char interp_mem[sizeof(tflite::MicroInterpreter)];
    tflite::MicroInterpreter *interp;
    int stride;
    int stride_step;
    int window;
    int win_i;
    uint8_t probs[MAX_WINDOW];
    uint8_t cutoff_u8;
    int ignore;
    uint8_t last_p;
    uint8_t hit_mean;
    uint8_t peak_mean;   /* highest window mean since mww_take_peak_mean_slot */
} mww_slot_t;

struct mww {
    struct FrontendConfig fe_cfg;
    struct FrontendState fe;
    bool fe_ready;
    tflite::MicroMutableOpResolver<20> ops;
    mww_slot_t slots[MWW_MAX_MODELS];
    int count;           /* active models (1..MWW_MAX_MODELS) */
    int last_hit_slot;   /* slot that produced the last hit */
};

static bool register_ops(tflite::MicroMutableOpResolver<20> &r)
{
    return r.AddCallOnce() == kTfLiteOk && r.AddVarHandle() == kTfLiteOk &&
           r.AddReshape() == kTfLiteOk && r.AddReadVariable() == kTfLiteOk &&
           r.AddStridedSlice() == kTfLiteOk && r.AddConcatenation() == kTfLiteOk &&
           r.AddAssignVariable() == kTfLiteOk && r.AddConv2D() == kTfLiteOk &&
           r.AddMul() == kTfLiteOk && r.AddAdd() == kTfLiteOk && r.AddMean() == kTfLiteOk &&
           r.AddFullyConnected() == kTfLiteOk && r.AddLogistic() == kTfLiteOk &&
           r.AddQuantize() == kTfLiteOk && r.AddDepthwiseConv2D() == kTfLiteOk &&
           r.AddAveragePool2D() == kTfLiteOk && r.AddMaxPool2D() == kTfLiteOk &&
           r.AddPad() == kTfLiteOk && r.AddPack() == kTfLiteOk && r.AddSplitV() == kTfLiteOk;
}

static bool frontend_setup(mww_t *m)
{
    struct FrontendConfig *c = &m->fe_cfg;
    FrontendFillConfigWithDefaults(c);
    c->window.size_ms = FEATURE_MS;
    c->window.step_size_ms = FEATURE_STEP_MS;
    c->filterbank.num_channels = FEATURE_SIZE;
    c->filterbank.lower_band_limit = 125.0f;
    c->filterbank.upper_band_limit = 7500.0f;
    c->noise_reduction.smoothing_bits = 10;
    c->noise_reduction.even_smoothing = 0.025f;
    c->noise_reduction.odd_smoothing = 0.06f;
    c->noise_reduction.min_signal_remaining = 0.05f;
    c->pcan_gain_control.enable_pcan = 1;
    c->pcan_gain_control.strength = 0.95f;
    c->pcan_gain_control.offset = 80.0f;
    c->pcan_gain_control.gain_bits = 21;
    c->log_scale.enable_log = 1;
    c->log_scale.scale_shift = 6;
    m->fe_ready = FrontendPopulateState(c, &m->fe, SAMPLE_RATE) != 0;
    return m->fe_ready;
}

static uint8_t cutoff_to_u8(float cutoff)
{
    if (cutoff < 0.0f) cutoff = 0.0f;
    if (cutoff > 1.0f) cutoff = 1.0f;
    return (uint8_t)(cutoff * 255.0f);   /* ESPHome: int(cutoff * 255) */
}

static void slot_interp_drop(mww_slot_t *s)
{
    if (s->interp) {
        s->interp->~MicroInterpreter();
        s->interp = nullptr;
    }
}

static void slot_destroy(mww_slot_t *s)
{
    slot_interp_drop(s);
    heap_caps_free(s->arena);
    s->arena = nullptr;
    s->arena_size = 0;
    heap_caps_free(s->var_arena);
    s->var_arena = nullptr;
    s->ma = nullptr;
    s->mrv = nullptr;
}

static void slot_reset(mww_slot_t *s)
{
    if (s->mrv) s->mrv->ResetAll();
    TfLiteTensor *in = s->interp ? s->interp->input(0) : nullptr;
    if (in) memset(in->data.int8, 0, in->bytes);
    s->stride_step = 0;
    memset(s->probs, 0, sizeof(s->probs));
    s->win_i = 0;
    s->ignore = -MIN_SLICES;
}

/* The resource-variable allocator lives in its own small arena; a failed
 * AllocateTensors may have used it, so every attempt starts it afresh. */
static bool vars_fresh(mww_slot_t *s)
{
    s->ma = tflite::MicroAllocator::Create(s->var_arena, VAR_ARENA_SIZE);
    s->mrv = s->ma ? tflite::MicroResourceVariables::Create(s->ma, MAX_RESOURCE_VARS) : nullptr;
    return s->mrv != nullptr;
}

/* Manifest arena first, then 1.5x and 2x: esp-nn versions need different
 * scratch sizes (ESPHome probes the same way). */
static esp_err_t interp_build(mww_t *m, mww_slot_t *s, const tflite::Model *model, size_t manifest)
{
    const size_t tries[] = { (manifest + 15) & ~(size_t)15, (manifest * 3 / 2 + 15) & ~(size_t)15,
                             (manifest * 2 + 15) & ~(size_t)15 };
    bool any_alloc = false;
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        heap_caps_free(s->arena);
        s->arena = (uint8_t *)heap_caps_aligned_alloc(16, tries[i], CAPS_PSRAM);
        s->arena_size = s->arena ? tries[i] : 0;
        if (!s->arena) continue;
        any_alloc = true;
        if (!vars_fresh(s)) return ESP_ERR_NO_MEM;
        s->interp = new (s->interp_mem)
            tflite::MicroInterpreter(model, m->ops, s->arena, s->arena_size, s->mrv);
        if (s->interp->AllocateTensors() == kTfLiteOk) return ESP_OK;
        ESP_LOGW(TAG, "mww: tensor arena %u B too small, trying larger", (unsigned)s->arena_size);
        slot_interp_drop(s);
    }
    return any_alloc ? ESP_ERR_INVALID_SIZE : ESP_ERR_NO_MEM;
}

static esp_err_t slot_init(mww_t *m, mww_slot_t *s, const mww_model_t *desc, float cutoff)
{
    if (!desc || !desc->model || desc->window < 1 || desc->window > MAX_WINDOW) {
        return ESP_ERR_INVALID_ARG;
    }
    const tflite::Model *model = tflite::GetModel(desc->model);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "mww: model schema %u, expected %d", (unsigned)model->version(),
                 TFLITE_SCHEMA_VERSION);
        return ESP_ERR_NOT_SUPPORTED;
    }
    memset(s, 0, sizeof(*s));
    s->window = desc->window;
    s->var_arena = (uint8_t *)heap_caps_aligned_alloc(16, VAR_ARENA_SIZE, CAPS_PSRAM);
    if (!s->var_arena) {
        slot_destroy(s);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = interp_build(m, s, model, desc->arena_size);
    if (err == ESP_ERR_INVALID_SIZE) {
        ESP_LOGE(TAG, "mww: AllocateTensors failed up to %u B", (unsigned)s->arena_size);
        err = ESP_ERR_NOT_SUPPORTED;
    }
    if (err == ESP_OK) {
        /* micro_wake_word's checks: int8 [1, stride, 40] in, uint8 [1, 1] out. */
        TfLiteTensor *in = s->interp->input(0);
        TfLiteTensor *o = s->interp->output(0);
        if (!in || in->dims->size != 3 || in->dims->data[0] != 1 ||
            in->dims->data[2] != FEATURE_SIZE || in->type != kTfLiteInt8 || !o ||
            o->dims->size != 2 || o->dims->data[0] != 1 || o->dims->data[1] != 1 ||
            o->type != kTfLiteUInt8 || in->dims->data[1] < 1) {
            ESP_LOGE(TAG, "mww: unexpected model tensors");
            err = ESP_ERR_NOT_SUPPORTED;
        } else {
            s->stride = in->dims->data[1];
        }
    }
    if (err != ESP_OK) {
        slot_destroy(s);
        return err;
    }
    s->cutoff_u8 = cutoff_to_u8(cutoff);
    slot_reset(s);
    return ESP_OK;
}

void mww_destroy(mww_t *m)
{
    if (!m) return;
    for (int k = 0; k < MWW_MAX_MODELS; k++) slot_destroy(&m->slots[k]);
    if (m->fe_ready) FrontendFreeStateContents(&m->fe);
    m->~mww();
    heap_caps_free(m);
}

esp_err_t mww_create(const mww_model_t *desc, float cutoff, mww_t **out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = nullptr;
    if (!desc || !desc->model || desc->window < 1 || desc->window > MAX_WINDOW) {
        return ESP_ERR_INVALID_ARG;
    }
    void *mem = heap_caps_aligned_calloc(16, 1, sizeof(mww), CAPS_PSRAM);
    if (!mem) return ESP_ERR_NO_MEM;
    mww_t *m = new (mem) mww();
    esp_err_t err = ESP_OK;
    if (!register_ops(m->ops)) {
        ESP_LOGE(TAG, "mww: op resolver");
        err = ESP_ERR_NOT_SUPPORTED;
    } else if (!frontend_setup(m)) {
        ESP_LOGE(TAG, "mww: frontend state");
        err = ESP_ERR_NO_MEM;
    } else {
        err = slot_init(m, &m->slots[0], desc, cutoff);
    }
    if (err != ESP_OK) {
        mww_destroy(m);
        return err;
    }
    m->count = 1;
    m->last_hit_slot = 0;
    mww_reset(m);
    *out = m;
    return ESP_OK;
}

esp_err_t mww_add_model(mww_t *m, const mww_model_t *desc, float cutoff, int *slot_out)
{
    if (slot_out) *slot_out = -1;
    if (!m || !desc) return ESP_ERR_INVALID_ARG;
    if (m->count >= MWW_MAX_MODELS) return ESP_ERR_NO_MEM;
    const int idx = m->count;
    esp_err_t err = slot_init(m, &m->slots[idx], desc, cutoff);
    if (err != ESP_OK) return err;
    m->count = idx + 1;
    if (slot_out) *slot_out = idx;
    return ESP_OK;
}

int mww_model_count(const mww_t *m)
{
    return m ? m->count : 0;
}

void mww_reset(mww_t *m)
{
    if (!m) return;
    FrontendReset(&m->fe);
    for (int k = 0; k < m->count; k++) slot_reset(&m->slots[k]);
}

void mww_set_cutoff_slot(mww_t *m, int slot, float cutoff)
{
    if (!m || slot < 0 || slot >= m->count) return;
    m->slots[slot].cutoff_u8 = cutoff_to_u8(cutoff);
}

void mww_set_cutoff(mww_t *m, float cutoff)
{
    mww_set_cutoff_slot(m, 0, cutoff);
}

/* int8 input = feature * 256 / (25.6 * 26.0) - 128 (micro_wake_word.cpp). */
static void scale_features(const struct FrontendOutput *fo, int8_t *dst)
{
    for (size_t i = 0; i < fo->size && i < FEATURE_SIZE; i++) {
        int32_t v = ((int32_t)fo->values[i] * 256 + 333) / 666 - 128;
        dst[i] = (int8_t)(v < -128 ? -128 : v > 127 ? 127 : v);
    }
}

int mww_feed_multi(mww_t *m, const int16_t *pcm, int samples, int *hit_slot, float *hit_mean_out)
{
    if (hit_slot) *hit_slot = -1;
    if (hit_mean_out) *hit_mean_out = 0.0f;
    if (!m || m->count <= 0) return -1;
    if (!pcm || samples <= 0) return 0;
    int invokes = 0;
    bool has_hit = false;
    while (samples > 0) {
        size_t used = 0;
        struct FrontendOutput fo = FrontendProcessSamples(&m->fe, pcm, (size_t)samples, &used);
        if (used == 0 && fo.size == 0) break;
        pcm += used;
        samples -= (int)used;
        if (fo.size == 0) continue;

        int8_t scaled[FEATURE_SIZE];
        memset(scaled, 0, sizeof(scaled));
        scale_features(&fo, scaled);

        int best_slot = -1;
        uint8_t best_mean = 0;
        for (int k = 0; k < m->count; k++) {
            mww_slot_t *s = &m->slots[k];
            TfLiteTensor *in = s->interp->input(0);
            memcpy(in->data.int8 + FEATURE_SIZE * s->stride_step, scaled, FEATURE_SIZE);
            bool fresh = false;
            if (++s->stride_step >= s->stride) {
                s->stride_step = 0;
                if (s->interp->Invoke() != kTfLiteOk) return -1;
                ++invokes;
                s->last_p = s->interp->output(0)->data.uint8[0];
                s->win_i = (s->win_i + 1) % s->window;
                s->probs[s->win_i] = s->last_p;
                fresh = true;
            }
            if (s->probs[s->win_i] < s->cutoff_u8 && s->ignore < 0) ++s->ignore;
            if (!fresh || s->ignore < 0 || has_hit) continue;
            uint32_t sum = 0;
            for (int i = 0; i < s->window; i++) sum += s->probs[i];
            const uint8_t mean = (uint8_t)(sum / (uint32_t)s->window);
            if (mean > s->peak_mean) s->peak_mean = mean;
            if (sum > (uint32_t)s->cutoff_u8 * (uint32_t)s->window) {
                if (best_slot < 0 || mean > best_mean) {
                    best_slot = k;
                    best_mean = mean;
                }
            }
        }
        if (best_slot >= 0) {
            has_hit = true;
            m->last_hit_slot = best_slot;
            m->slots[best_slot].hit_mean = best_mean;
            if (hit_slot) *hit_slot = best_slot;
            if (hit_mean_out) *hit_mean_out = best_mean / 255.0f;
            for (int k = 0; k < m->count; k++) {
                memset(m->slots[k].probs, 0, sizeof(m->slots[k].probs));
                m->slots[k].ignore = -MIN_SLICES;
            }
        }
    }
    return invokes;
}

int mww_feed(mww_t *m, const int16_t *pcm, int samples, bool *hit)
{
    int slot = -1;
    int invokes = mww_feed_multi(m, pcm, samples, &slot, nullptr);
    if (hit) *hit = slot >= 0;
    return invokes;
}

float mww_last_probability(const mww_t *m)
{
    return (m && m->count > 0) ? m->slots[0].last_p / 255.0f : 0.0f;
}

float mww_hit_mean(const mww_t *m)
{
    if (!m || m->count <= 0) return 0.0f;
    int slot = (m->last_hit_slot >= 0 && m->last_hit_slot < m->count) ? m->last_hit_slot : 0;
    return m->slots[slot].hit_mean / 255.0f;
}

float mww_take_peak_mean_slot(mww_t *m, int slot)
{
    if (!m || slot < 0 || slot >= m->count) return 0.0f;
    const uint8_t peak = m->slots[slot].peak_mean;
    m->slots[slot].peak_mean = 0;
    return peak / 255.0f;
}

float mww_take_peak_mean(mww_t *m)
{
    return mww_take_peak_mean_slot(m, 0);
}

size_t mww_arena_size(const mww_t *m)
{
    if (!m) return 0;
    size_t total = 0;
    for (int k = 0; k < m->count; k++) total += m->slots[k].arena_size;
    return total;
}

size_t mww_arena_used(const mww_t *m)
{
    if (!m) return 0;
    size_t total = 0;
    for (int k = 0; k < m->count; k++) {
        if (m->slots[k].interp) total += m->slots[k].interp->arena_used_bytes();
    }
    return total;
}
