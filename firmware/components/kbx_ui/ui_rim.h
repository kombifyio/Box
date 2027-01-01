#pragma once
#include <stdbool.h>
#include "lvgl.h"

/* The two rims of a rect panel (ui_rim.c). Built right after the orb, so they
 * cover the orb's edge and sit under every other widget. LVGL context. */
void ui_rim_build(lv_obj_t *scr);
/* idle = no voice turn, error, info line or pill is on screen: the bottom rim
 * may show the room climate; otherwise a pill takes it over. chip = a word that
 * replaces the date in the top rim (the conversation), or NULL. The
 * monochrome Assist page keeps the bottom of the display paper-white. */
void ui_rim_tick(bool idle, bool muted, const char *chip, bool assist);
