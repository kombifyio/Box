/*
 * kombify box - transcript text for the display. Shared by the S3 boxes, the
 * C6 box and the host preview; needs only LVGL.
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* Keep only the last sentence of an accumulated transcript: the front text
 * shows the current sentence, never the log. A sentence ends at a terminator
 * followed by a space or newline, a Chinese one at the terminator itself and
 * the quotes and brackets that close after it. In place. */
void kbx_caption_last_sentence(char *text);

/* True when nothing readable is left of a sentence for this face, or letters of it
 * are missing: a sentence with holes says something else, so the scene keeps the
 * orb in front instead of showing it. Sanitizes the text in place. */
bool kbx_caption_unreadable(char *text, const lv_font_t *font);

/* LVGL breaks a line between any two Chinese characters, also before a mark that
 * must not start one (a comma, a full stop, a closing quote) or after one that must
 * not end it. Moves such a break back with a newline. `size` is the buffer's. */
void kbx_caption_wrap(char *text, size_t size, const lv_font_t *font, int width);

/* Draw nothing for a character the face cannot show (LVGL would draw an
 * empty box): spaces of odd widths become a plain space, zero-width marks and
 * glyphs missing from the face and its fallback are dropped. In place.
 * Returns how many of the dropped ones were letters of a script other than
 * Latin; signs and emoji do not count. */
int kbx_caption_sanitize(char *text, const lv_font_t *font);

/* Fit a sentence at a word boundary. Leave four spare bytes for the ellipsis. */
void kbx_caption_fit_h(char *text, const lv_font_t *font, int width, int avail_h, int max_lines);
