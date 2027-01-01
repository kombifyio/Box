/* Success feedback for completed Assist actions, independent of listening cues. */
#pragma once

#include <string.h>
#include "esp_err.h"
#include "i18n.h"

typedef enum {
    KBX_CONFIRM_BARK, KBX_CONFIRM_TONE, KBX_CONFIRM_SPEECH, KBX_CONFIRM_SILENT, KBX_CONFIRM_COUNT
} kbx_confirmation_t;

static inline const char *kbx_confirmation_id(int i)
{
    static const char *const ids[] = { "bark", "tone", "speech", "silent" };
    return i >= 0 && i < KBX_CONFIRM_COUNT ? ids[i] : NULL;
}

static inline int kbx_confirmation_parse(const char *id)
{
    if (id) for (int i = 0; i < KBX_CONFIRM_COUNT; i++) {
        if (!strcmp(id, kbx_confirmation_id(i))) return i;
    }
    return -1;
}

static inline const char *kbx_confirmation_name(int i)
{
    static const i18n_id_t names[] = { I18N_CONFIRM_BARK, I18N_CONFIRM_TONE, I18N_CONFIRM_SPEECH, I18N_CONFIRM_SILENT };
    return i >= 0 && i < KBX_CONFIRM_COUNT ? i18n_str(names[i]) : "";
}

#ifdef ESP_PLATFORM
void kbx_confirmation_load(void);
kbx_confirmation_t kbx_confirmation_get(void);
esp_err_t kbx_confirmation_set(int value);
#else
/* The desktop display renderer has no flash. */
static kbx_confirmation_t kbx_display_confirmation = KBX_CONFIRM_BARK;
static inline kbx_confirmation_t kbx_confirmation_get(void) { return kbx_display_confirmation; }
static inline esp_err_t kbx_confirmation_set(int value) { kbx_display_confirmation = (kbx_confirmation_t)value; return ESP_OK; }
#endif
