/* kombify box - transcript text for the display. See caption.h. */
#include "caption.h"

#include <stdint.h>
#include <string.h>

#include "src/misc/lv_text_private.h"

#define SENTENCE_END ".!?؟…。？！"
#define CLOSING      "”’」』）》】〉〕\")"             /* closes what a Chinese sentence opened */
#define NO_LINE_START CLOSING ",.!?:;%，。、！？：；…％℃"
#define NO_LINE_END  "“‘「『（《【〈〔"

static int char_len(const char *p)
{
    int n = 1;
    while (n < 4 && ((unsigned char)p[n] & 0xC0) == 0x80) n++;
    return n;
}

static const char *prev_char(const char *text, const char *p)
{
    do p--; while (p > text && ((unsigned char)*p & 0xC0) == 0x80);
    return p;
}

/* Length of the character at p when it is one of the marks, else 0. */
static int mark_len(const char *p, const char *marks)
{
    char c[5] = "";
    if (!*p) return 0;
    memcpy(c, p, (size_t)char_len(p));
    return strstr(marks, c) ? (int)strlen(c) : 0;
}

/* Chinese characters and their punctuation: no spaces, a line may break at each,
 * but not inside a full-width number. */
static bool chinese(const char *p)
{
    return (unsigned char)*p >= 0xE3 && !(strncmp(p, "０", 3) >= 0 && strncmp(p, "９", 3) <= 0);
}

void kbx_caption_last_sentence(char *text)
{
    size_t n = strlen(text);
    /* a full buffer ends inside a character: that rest is no new sentence */
    if (n && (unsigned char)text[n - 1] >= 0x80) {
        const char *last = prev_char(text, text + n);
        const unsigned char c = (unsigned char)*last;
        if (char_len(last) < (c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2)) text[n = (size_t)(last - text)] = '\0';
    }
    while (n && (text[n - 1] == ' ' || text[n - 1] == '\n')) text[--n] = '\0';
    const char *start = text;
    for (const char *p = text; *p; ) {
        const char *q = p;
        while (mark_len(q, SENTENCE_END)) q += mark_len(q, SENTENCE_END);      /* also "?!", "..." */
        if (q == p) { p += char_len(p); continue; }
        while (chinese(p) && mark_len(q, CLOSING)) q += mark_len(q, CLOSING);
        if (*q == '\0') break;                                       /* trailing terminator */
        if (*q == ' ' || *q == '\n' || chinese(p)) {
            while (*q == ' ' || *q == '\n') q++;
            if (*q) start = q;
        }
        p = q;
    }
    if (start != text) memmove(text, start, strlen(start) + 1);
}

/* A letter of a script other than Latin: without it the sentence is another
 * one, while a name that loses an accented letter is still read. */
static bool script_letter(uint32_t cp)
{
    return (cp >= 0x370 && cp < 0x2000) || (cp >= 0x2E80 && cp < 0x3000) || (cp >= 0x3040 && cp < 0xFE00) ||
           (cp >= 0x20000 && cp < 0x40000);   /* rare Han, in names */
}

int kbx_caption_sanitize(char *text, const lv_font_t *font)
{
    int letters = 0;
    char *w = text;
    const char *r = text;
    while (*r) {
        const unsigned char c = (unsigned char)*r;
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        uint32_t cp = c;
        if (len == 1 && c >= 0x80) cp = 0xFFFD;   /* stray continuation or invalid lead byte */
        if (len > 1) {
            cp = c & (0xFF >> (len + 1));
            for (int i = 1; i < len; i++) {
                if (((unsigned char)r[i] & 0xC0) != 0x80) { len = i; cp = 0xFFFD; break; }
                cp = (cp << 6) | ((unsigned char)r[i] & 0x3F);
            }
        }
        if (cp == 0xA0 || cp == 0x202F || cp == 0x2009 || cp == 0x200A || cp == 0x2002 || cp == 0x2003) {
            *w++ = ' ';
        } else if (cp == '\n' || cp == '\t') {
            *w++ = ' ';
        } else if (cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0x200E || cp == 0x200F ||
                   cp == 0xFEFF || cp == 0xFFFD) {
            /* dropped */
        } else {
            lv_font_glyph_dsc_t dsc;
            if (cp < 0x20 || !lv_font_get_glyph_dsc(font, &dsc, cp, 0)) {
                /* dropped: no box for a glyph the display lacks */
                letters += script_letter(cp);
            } else {
                memmove(w, r, (size_t)len);
                w += len;
            }
        }
        r += len;
    }
    *w = '\0';
    /* a dropped glyph between two spaces must not leave a double space */
    char *o = text;
    for (const char *i = text; *i; i++) {
        if (*i == ' ' && o > text && o[-1] == ' ') continue;
        *o++ = *i;
    }
    *o = '\0';
    return letters;
}

void kbx_caption_wrap(char *text, size_t size, const lv_font_t *font, int width)
{
    size_t len = strlen(text);
    for (char *line = text; *line && len + 1 < size; ) {
        char *next = line + lv_text_get_next_line(line, LV_TEXT_LEN_MAX, font, 0, width, NULL, LV_TEXT_FLAG_NONE);
        char *at = next;
        if (*at && (mark_len(at, NO_LINE_START) || mark_len(prev_char(text, at), NO_LINE_END))) {
            /* back to where a line may break; a number or a Latin word stays whole */
            while (at > line) {
                const char *before = prev_char(text, at);
                if (!mark_len(at, NO_LINE_START) && !mark_len(before, NO_LINE_END) &&
                    (chinese(at) || chinese(before) || *before == ' ')) break;
                at = text + (before - text);
            }
        }
        if (at == next || at <= line) { line = next; continue; }
        memmove(at + 1, at, len - (size_t)(at - text) + 1);
        *at = '\n';
        len++;
        line = at + 1;
    }
}

bool kbx_caption_unreadable(char *text, const lv_font_t *font)
{
    return kbx_caption_sanitize(text, font) > 0 || !text[strspn(text, " ")];
}
