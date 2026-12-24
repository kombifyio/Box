/*
 * kombify box - the status texts every rect layout shows its own way: date,
 * battery symbol and room climate. LVGL context, no widgets.
 */
#pragma once

#include <stddef.h>
#include <time.h>

/* Local date in the order of the device language; needs 11 bytes. */
void ui_status_date(char *out, size_t cap, const struct tm *tm);
/* The LVGL battery symbol for a level of 0..100. */
const char *ui_status_battery(int percent);
/* "21.4" (decimal comma where the language uses one) and "46"; "-" without a
 * reading. */
void ui_status_climate(char *temp, size_t temp_cap, char *rh, size_t rh_cap);
