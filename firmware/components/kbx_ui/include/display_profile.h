/*
 * kombify box - display profile: the layout of the running panel.
 *
 * A board only describes its panel (kbx_panel_t: size, round or not, 1-bit,
 * touch). Everything a screen needs to place itself is computed from that
 * once at start (display_profile.c) and read from here; no screen code holds
 * a pixel position of a concrete board. Two looks cover every panel:
 *
 *   round   the orb's ring is the edge of the face, all content sits inside
 *           it and every row is as wide as the face at its height
 *   rect    the orb sits between a top and a bottom rim; TALL (portrait and
 *           square) and WIDE differ only in how sheets and the room display
 *           use the width
 *
 * Sizes that a finger or an eye needs (pill, button, text step, gaps) follow
 * the size class of the short edge instead of scaling with the panel, so a
 * small panel shows less and never shows it smaller than readable.
 *
 * Plain C without LVGL or ESP-IDF: the S3 boxes, the C6 box and the host
 * preview (tests/ui_preview) share this one computation.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { KBX_SHAPE_ROUND, KBX_SHAPE_TALL, KBX_SHAPE_WIDE } kbx_shape_t;
/* by short edge: XS <= 280, S <= 360, M <= 480, L above */
typedef enum { KBX_SIZE_XS, KBX_SIZE_S, KBX_SIZE_M, KBX_SIZE_L } kbx_size_class_t;

typedef struct {
    uint16_t w, h;              /* pixels after rotation, short edge >= 240 */
    bool round;
    bool mono;                  /* 1-bit reflective: ink on paper, no fades */
    bool touch;
    bool home;                  /* shows the room display while idle        */
} kbx_panel_t;

typedef struct {
    char id[24];                /* "round-360x360-watch", for the log       */
    uint16_t w, h;
    kbx_shape_t shape;
    kbx_size_class_t size;
    bool mono, touch;
    bool rims;                  /* rect panel in the rim layout             */

    /* Controls, by size class. */
    uint8_t margin;             /* side margin and gutter                   */
    uint8_t gap;                /* between the rows of a sheet              */
    uint8_t pill_h, pill_pad;
    uint8_t btn_h;              /* also the smallest touch target           */
    int8_t text_step;           /* shift on the 14/16/18/20 px text ramp    */

    /* Voice scene, screen px. */
    uint16_t face_r;            /* free circle inside the orb's ring; 0 = rect */
    uint16_t rim_h;             /* top and bottom rim; 0 = none             */
    uint16_t stage_cx, stage_cy;/* orb centre                               */
    uint16_t stage_d;           /* orb diameter (layers are baked for it)   */
    uint16_t mark_d;            /* kombify mark inside the orb              */
    uint16_t touch_r;           /* orb hit radius                           */
    uint16_t edge_h;            /* a pull from this top strip opens settings */
    uint16_t chrome_cy;         /* centre line of the time and the top chip */
    uint16_t pill_cy, pill_w;   /* status pill: centre line, widest outer   */
    uint16_t hint_cy;           /* idle wake phrase of boards without touch */
    /* The one text in front of the orb: reply, info line or error. */
    uint16_t front_cy, front_w, front_h;

    /* Sheets (settings, pairing, update, feed). */
    uint16_t ring_d;            /* progress ring at the edge; 0 = none      */
    uint8_t ring_w;
    uint16_t sheet_w;           /* widest text row                          */
    uint16_t list_w;            /* rows of the settings                     */
    uint16_t btn_w;
    uint16_t qr_d;              /* QR code with its quiet zone              */
    uint16_t code_w;            /* text column of the QR sheet              */
    bool sheet_split;           /* QR beside the text instead of above it   */
    bool compact;               /* too low for the badge above a sheet's words;
                                 * a QR above its text leaves only the code */
} kbx_display_profile_t;

/* Computes the profile of `panel` for the running design. Called once, before
 * the first widget. */
void kbx_display_profile_init(const kbx_panel_t *panel, bool watch);

/* The running profile (all zero before the init call). */
const kbx_display_profile_t *kbx_display_profile(void);

/* Half the width of a circle of radius r at distance dy from its centre; 0
 * outside. A row on a round face may be twice this wide. */
int kbx_half_chord(int r, int dy);

/* The panel of this image; w and h come from the display driver. */
kbx_panel_t kbx_panel(void);

#ifdef __cplusplus
}
#endif
