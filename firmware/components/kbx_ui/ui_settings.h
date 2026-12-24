/*
 * kombify box - the settings: which rows there are, what they show and what a
 * tap changes. The rows themselves are drawn by ui_list.c, the sheet they sit
 * on is moved by ui_overlays.c. LVGL context only.
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* Builds the first page on the sheet that is about to open. */
void ui_settings_open(lv_obj_t *sheet);
/* Shows changed values (another key, the account, the console). */
void ui_settings_tick(void);
/* Frees the rows; called when the sheet has left the screen. */
void ui_settings_close(void);

/* What a row asks of the sheets (ui_overlays.c). */
typedef enum { UI_SETTINGS_CLOSE, UI_SETTINGS_ACCOUNT, UI_SETTINGS_UPDATES, UI_SETTINGS_LOCK } ui_settings_request_t;
void ui_settings_request(ui_settings_request_t what);
/* The sheet stands still and the stroke that opened it has ended. */
bool ui_settings_settled(void);
