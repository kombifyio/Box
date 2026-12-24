/*
 * kombify box - computes the layout of a panel. See display_profile.h.
 *
 * Integer arithmetic only, one call at start. Every ratio below was read off
 * the frames the owner accepted (round 360, reflective 400x300, AMOLED
 * 368x448) and reproduces them; any other panel follows from the same rules.
 */
#include "display_profile.h"

#include <stdio.h>

typedef struct {
    uint8_t margin, gap, pill_h, pill_pad, btn_h;
    int8_t text_step;
} metrics_t;

/* Touch targets and text keep their physical size: small panels have about
 * the same pixel density as large ones, so these steps follow the class and
 * never the panel's pixels. */
static const metrics_t METRICS[] = {
    [KBX_SIZE_XS] = { .margin = 10, .gap = 4,  .pill_h = 28, .pill_pad = 10, .btn_h = 34, .text_step = -1 },
    [KBX_SIZE_S]  = { .margin = 16, .gap = 8,  .pill_h = 34, .pill_pad = 16, .btn_h = 40, .text_step = 0 },
    [KBX_SIZE_M]  = { .margin = 16, .gap = 12, .pill_h = 42, .pill_pad = 20, .btn_h = 56, .text_step = 1 },
    [KBX_SIZE_L]  = { .margin = 24, .gap = 16, .pill_h = 48, .pill_pad = 24, .btn_h = 60, .text_step = 2 },
};

#define PILL_AIR   9            /* between the front text and the pill */

static kbx_display_profile_t s_profile;

static int min_i(int a, int b) { return a < b ? a : b; }
static int max_i(int a, int b) { return a > b ? a : b; }
/* v * permille / 1000, rounded */
static int part(int v, int permille) { return (v * permille + 500) / 1000; }

int kbx_half_chord(int r, int dy)
{
    int v = r * r - dy * dy;
    if (v <= 0) return 0;
    int x = r;
    for (int y = (x + v / x) / 2; y < x; y = (x + v / x) / 2) x = y;
    return x;
}

static kbx_size_class_t size_class(int edge)
{
    if (edge <= 280) return KBX_SIZE_XS;
    if (edge <= 360) return KBX_SIZE_S;
    return edge <= 480 ? KBX_SIZE_M : KBX_SIZE_L;
}

/* The front text fills the space from `top` to `bottom`. */
static void set_front(kbx_display_profile_t *o, int top, int bottom, int w)
{
    o->front_w = (uint16_t)w;
    o->front_h = (uint16_t)(bottom - top);
    o->front_cy = (uint16_t)((top + bottom) / 2);
}

/* Round: the orb's ring is the edge of the face. From aura_orb.c's masks the
 * ring starts at 0.74 of the radius; everything else sits inside that circle,
 * upright: time or chip above the mark, pill below it. */
static void round_scene(kbx_display_profile_t *o)
{
    const int edge = min_i(o->w, o->h), cx = o->w / 2, cy = o->h / 2;
    const int face = part(edge / 2, 740);
    o->face_r = (uint16_t)face;
    o->stage_cx = (uint16_t)cx;
    o->stage_cy = (uint16_t)cy;
    o->stage_d = (uint16_t)(edge & ~1);
    o->mark_d = (uint16_t)(part(face, 780) & ~1);
    o->touch_r = (uint16_t)(face - 1);
    o->edge_h = (uint16_t)part(edge, 133);
    o->chrome_cy = (uint16_t)(cy - part(face, 571));
    const int pill_dy = part(face, 556);
    o->pill_cy = (uint16_t)(cy + pill_dy);
    o->hint_cy = o->pill_cy;
    o->pill_w = (uint16_t)(2 * kbx_half_chord(face, pill_dy) - 4);
    const int fw = part(face, 1564) & ~1;
    const int reach = kbx_half_chord(face, fw / 2);
    set_front(o, cy - reach, min_i(cy + reach, o->pill_cy - o->pill_h / 2 - PILL_AIR), fw);
}

/* Rect with rims: as on a watch bezel, the secondary information sits in two
 * rims and the orb fills the space between them. The 1-bit panel draws its
 * rims in solid ink, so the orb may reach under them. */
static void rim_scene(kbx_display_profile_t *o)
{
    const int rim = max_i(o->pill_h + 14, o->touch ? o->btn_h + 8 : 0);
    const int area = o->h - 2 * rim;
    o->rim_h = (uint16_t)rim;
    o->stage_cx = o->w / 2;
    o->stage_cy = o->h / 2;
    o->stage_d = (uint16_t)(min_i(part(o->w, 870), area + (o->mono ? 12 : 0)) & ~1);
    o->mark_d = (uint16_t)part(o->stage_d, 580);
    o->touch_r = o->stage_d / 2;
    o->edge_h = (uint16_t)rim;
    o->chrome_cy = (uint16_t)(rim / 2);
    o->pill_cy = (uint16_t)(o->h - rim / 2);
    o->pill_w = (uint16_t)(o->w - 2 * o->margin);
    o->hint_cy = (uint16_t)((o->stage_cy + o->mark_d / 2 + o->h - rim) / 2);
    set_front(o, rim + 4, o->h - rim - 4, o->w - 2 * o->margin);
}

/* Classic portrait or square: the same bars, a smaller orb in the upper part. */
static void stage_scene(kbx_display_profile_t *o)
{
    rim_scene(o);
    const int area = o->h - 2 * o->rim_h;
    const int d = min_i(part(o->w, 652), area * 3 / 4) & ~1;
    o->stage_d = (uint16_t)d;
    o->stage_cy = (uint16_t)(o->rim_h + max_i(d / 2, part(area, 410)));
    o->mark_d = (uint16_t)part(d, 580);
    o->touch_r = (uint16_t)(d / 2);
}

/* Classic wide: the room display owns the idle screen and text owns a turn;
 * the orb shrinks into the top left corner. */
static void text_scene(kbx_display_profile_t *o)
{
    const int d = part(o->h, 270) & ~1;
    const int inset = o->margin * 3 / 4;
    o->rim_h = 0;
    o->edge_h = (uint16_t)part(o->h, 133);
    o->stage_d = (uint16_t)d;
    o->stage_cx = o->stage_cy = (uint16_t)(inset + d / 2);
    o->mark_d = (uint16_t)part(d, 580);
    o->touch_r = (uint16_t)(d / 2);
    o->chrome_cy = (uint16_t)(o->margin + 4);
    o->pill_cy = (uint16_t)(o->h - o->pill_h / 2 - 5);
    o->hint_cy = o->pill_cy;
    o->pill_w = (uint16_t)(o->w - 2 * o->margin);
    set_front(o, o->margin, o->pill_cy - o->pill_h / 2 - PILL_AIR, o->w - 2 * o->margin);
}

static void sheets(kbx_display_profile_t *o)
{
    const int edge = min_i(o->w, o->h);
    if (o->shape == KBX_SHAPE_ROUND) {
        o->ring_d = (uint16_t)(edge - 8);
        o->ring_w = (uint8_t)max_i(4, edge / 60);
        o->sheet_w = (uint16_t)part(edge, 650);
        o->list_w = (uint16_t)(part(edge, 720) & ~1);
        o->btn_w = (uint16_t)part(edge, o->compact ? 650 : 556);
        /* A 240 px face has room for a code a phone can read or for the words
         * around it, not for both. */
        o->qr_d = (uint16_t)part(edge, o->compact ? 480 : 389);
        o->code_w = o->sheet_w;
        return;
    }
    o->list_w = (uint16_t)min_i(o->w - 3 * o->margin, 560);
    o->sheet_w = (uint16_t)min_i(o->w - 2 * o->margin, 560);
    if (o->shape == KBX_SHAPE_WIDE) {
        o->sheet_split = true;
        o->qr_d = (uint16_t)min_i(min_i(o->h - 2 * o->margin, part(o->w, 425)), 320);
        o->code_w = (uint16_t)(o->w - o->qr_d - 3 * o->margin);
        o->btn_w = (uint16_t)min_i(part(o->w, 600), 280);
        return;
    }
    o->qr_d = (uint16_t)min_i(part(o->w, 554), part(o->h, 455));
    o->code_w = o->sheet_w;
    o->btn_w = (uint16_t)min_i(part(o->w, 760), 360);
}

void kbx_display_profile_init(const kbx_panel_t *panel, bool watch)
{
    kbx_display_profile_t *o = &s_profile;
    const int w = panel->w, h = panel->h;
    *o = (kbx_display_profile_t){ .w = panel->w, .h = panel->h, .mono = panel->mono, .touch = panel->touch };
    o->shape = panel->round ? KBX_SHAPE_ROUND : 4 * w > 5 * h ? KBX_SHAPE_WIDE : KBX_SHAPE_TALL;
    o->size = size_class(min_i(w, h));
    const metrics_t *m = &METRICS[o->size];
    o->margin = m->margin;
    o->gap = m->gap;
    o->pill_h = m->pill_h;
    o->pill_pad = m->pill_pad;
    /* On a round face every row is a chord, so its rows grow with the face. */
    o->btn_h = panel->round ? (uint8_t)max_i(m->btn_h * 3 / 4, max_i(34, part(min_i(w, h), 111))) : m->btn_h;
    o->text_step = m->text_step;
    o->compact = o->size == KBX_SIZE_XS && o->shape != KBX_SHAPE_TALL;

    /* The classic wide scene needs the room display behind it: without one
     * the panel takes the rim layout in both designs. */
    o->rims = o->shape != KBX_SHAPE_ROUND && (watch || (o->shape == KBX_SHAPE_WIDE && !panel->home));
    if (o->shape == KBX_SHAPE_ROUND) round_scene(o);
    else if (o->rims) rim_scene(o);
    else if (o->shape == KBX_SHAPE_WIDE) text_scene(o);
    else stage_scene(o);
    sheets(o);

    static const char *const SHAPE[] = { "round", "tall", "wide" };
    snprintf(o->id, sizeof(o->id), "%s-%ux%u%s", SHAPE[o->shape], (unsigned)o->w, (unsigned)o->h,
             watch ? "-watch" : "");
}

const kbx_display_profile_t *kbx_display_profile(void) { return &s_profile; }
