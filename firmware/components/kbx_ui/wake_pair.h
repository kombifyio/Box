/* The two device menus share one convention: -1 disables only the
 * conversation slot. The master switch always preserves both choices. */
#pragma once

#if defined(CONFIG_IDF_TARGET_ESP32C6)
#include "c6_wake.h"
static inline int pair_primary(void) { return c6_wake_selected(); }
static inline int pair_secondary(void) { return c6_wake_secondary(); }
static inline bool pair_ready(void) { return c6_wake_ready_slots() == 2; }
static inline esp_err_t pair_set_secondary(int i)
{
    return c6_wake_configure(c6_wake_phrase() != C6_WAKE_OFF, pair_primary(), i);
}
static inline void pair_set_primary(int i)
{
    (void)c6_wake_configure(c6_wake_phrase() != C6_WAKE_OFF, i, pair_secondary());
}
#elif defined(ESP_PLATFORM)
#include "device_config.h"
#include "wakeword.h"
static inline int pair_primary(void) { return wakeword_get_phrase(); }
static inline int pair_secondary(void) { return wakeword_get_secondary_phrase(); }
static inline bool pair_ready(void)
{
    wakeword_status_t st;
    wakeword_get_status(&st);
    return st.enabled && st.ready && st.shortcut_ready;
}
static inline bool pair_available(void)
{
    return wakeword_can_pair(pair_primary()) && device_config_simple_wake_pair();
}
static inline bool pair_supported(int i) { return wakeword_can_pair(i); }
static inline esp_err_t pair_set_secondary(int i) { return device_config_set_conversation_phrase(i); }
#else
/* The desktop renderer has four models, no detector and no flash. */
static int s_display_secondary;
static inline int pair_secondary(void) { return s_display_secondary; }
static inline bool pair_ready(void) { return s_display_secondary >= 0; }
static inline esp_err_t pair_set_secondary(int i) { s_display_secondary = i; return ESP_OK; }
#ifdef KBX_PREVIEW_C6
static inline int pair_primary(void) { return c6_wake_phrase() < 0 ? C6_WAKE_HEY_KUBI : c6_wake_phrase(); }
static inline void pair_set_primary(int i) { c6_wake_set_phrase((c6_wake_phrase_t)i); }
#else
static inline int pair_primary(void) { return wakeword_get_phrase(); }
static inline bool pair_available(void) { return true; }
static inline bool pair_supported(int i) { return i >= 0; }
#endif
#endif

#if !defined(CONFIG_IDF_TARGET_ESP32C6) && !defined(KBX_PREVIEW_C6)
/* The touch menu and the BOOT key cycle through the same alternatives.
 * Never move the primary onto the active shortcut or disable its model. */
static inline bool pair_primary_allowed(int index)
{
    const int second = pair_secondary();
    return second < 0 || (index != second && pair_supported(index));
}
#endif
