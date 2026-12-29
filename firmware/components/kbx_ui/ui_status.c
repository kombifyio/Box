/*
 * kombify box - status texts. See ui_status.h.
 */
#include "ui_status.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "lvgl.h"

#include "env_sensor.h"
#include "i18n.h"

void ui_status_date(char *out, size_t cap, const struct tm *tm)
{
    const i18n_locale_t l = i18n_locale();
    strftime(out, cap, l == I18N_LOCALE_DE ? "%d.%m.%Y" : l == I18N_LOCALE_ES || l == I18N_LOCALE_FR ? "%d/%m/%Y" : "%Y-%m-%d", tm);
}

const char *ui_status_battery(int percent)
{
    return percent >= 85 ? LV_SYMBOL_BATTERY_FULL : percent >= 60 ? LV_SYMBOL_BATTERY_3
         : percent >= 35 ? LV_SYMBOL_BATTERY_2 : percent >= 12 ? LV_SYMBOL_BATTERY_1
         : LV_SYMBOL_BATTERY_EMPTY;
}

void ui_status_climate(char *temp, size_t temp_cap, char *rh, size_t rh_cap)
{
    float t, h;
    if (!env_sensor_get(&t, &h)) {
        snprintf(temp, temp_cap, "-");
        snprintf(rh, rh_cap, "-");
        return;
    }
    const i18n_locale_t l = i18n_locale();
    const int tenths = (int)lroundf(t * 10.0f);
    snprintf(temp, temp_cap, "%s%d%c%d", tenths < 0 ? "-" : "", abs(tenths) / 10,
             l == I18N_LOCALE_DE || l == I18N_LOCALE_ES || l == I18N_LOCALE_FR ? ',' : '.', abs(tenths) % 10);
    snprintf(rh, rh_cap, "%d", (int)lroundf(h));
}
