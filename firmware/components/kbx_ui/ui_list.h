/*
 * kombify box - settings list: rows on one surface, a hairline between them,
 * the name on the left and its value or switch on the right.
 *
 * One list exists at a time. kbx_list_begin() empties the sheet and starts a
 * page, kbx_list_row() adds rows, kbx_list_end() places them; the rows live
 * only while the sheet is open, so a closed sheet costs no memory. A value
 * that does not fit beside its name moves under it. On a round panel the rows
 * fade before the edge of the face cuts them.
 *
 * Needs only LVGL, the display profile and the colour tokens: the S3 boxes,
 * the C6 box and the host preview share it. LVGL context only.
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

typedef enum {
    KBX_ROW_VALUE,      /* name and value; a tap opens the choices       */
    KBX_ROW_SWITCH,     /* name and switch; the whole row toggles        */
    KBX_ROW_SLIDER,     /* name and percent over a slider, 0 ... 100     */
    KBX_ROW_OPTION,     /* one of several choices, a check on the active */
    KBX_ROW_INFO,       /* name and value, no control                    */
    KBX_ROW_NOTE,       /* one small sentence                            */
    KBX_ROW_ALERT,      /* an action in the alert colour                 */
} kbx_row_kind_t;

#define KBX_LIST_BACK (-1)

/* A tapped row, a moved slider (done = false while the finger is down) or
 * KBX_LIST_BACK: the head line was tapped or the page swiped back. */
typedef void (*kbx_list_cb_t)(int id, int value, bool done);

/* Starts a page on `sheet`. `title` names a page below the first one; NULL =
 * the first page, whose head only shows how to close it. */
void kbx_list_begin(lv_obj_t *sheet, const char *title, const lv_font_t *font, bool rtl, kbx_list_cb_t cb);
lv_obj_t *kbx_list_row(kbx_row_kind_t kind, int id, const char *name);
/* Places the rows and scrolls to `y`, a value of kbx_list_scroll_y(). */
void kbx_list_end(int y);

/* Shows the state of a row; nothing is redrawn when it is the shown one.
 * `value` drives switch, slider and check, `text` the value on the right. */
void kbx_list_set(lv_obj_t *row, int value, const char *text);
/* Hides a row that has no meaning right now. */
void kbx_list_show(lv_obj_t *row, bool shown);
/* The lowest percent a slider row can be set to; 0 otherwise. */
void kbx_list_min(lv_obj_t *row, int min);
/* A name in another script than the rest of the list. */
void kbx_list_name_font(lv_obj_t *row, const lv_font_t *font);

/* The rows of the open page, for refreshing them. */
uint32_t kbx_list_count(void);
lv_obj_t *kbx_list_at(uint32_t i);
int kbx_list_id(lv_obj_t *row);

int kbx_list_scroll_y(void);
/* More rows than fit: a vertical stroke scrolls them. */
bool kbx_list_scrolls(void);
/* Deletes the rows. */
void kbx_list_close(void);
