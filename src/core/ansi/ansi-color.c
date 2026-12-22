#include "ansi-internal.h"

#include <string.h>

static const uint8_t PAL16[16][3] = {
    { 0, 0, 0 }, { 205, 0, 0 }, { 0, 205, 0 }, { 205, 205, 0 }, { 0, 0, 238 }, { 205, 0, 205 }, { 0, 205, 205 }, { 229, 229, 229 },
    { 127, 127, 127 }, { 255, 0, 0 }, { 0, 255, 0 }, { 255, 255, 0 }, { 92, 92, 255 }, { 255, 0, 255 }, { 0, 255, 255 }, { 255, 255, 255 }
};

static const uint8_t LEVELS[6] = { 0, 95, 135, 175, 215, 255 };

static unsigned dist(int r, int g, int b, int pr, int pg, int pb)
{
    int dr = r - pr, dg = g - pg, db = b - pb;
    return (unsigned)(dr * dr + dg * dg + db * db);
}

static void idx_rgb(unsigned i, int* r, int* g, int* b)
{
    if (i < 16) {
        *r = PAL16[i][0];
        *g = PAL16[i][1];
        *b = PAL16[i][2];
    } else if (i < 232) {
        unsigned k = i - 16;
        *r = LEVELS[k / 36];
        *g = LEVELS[(k / 6) % 6];
        *b = LEVELS[k % 6];
    } else {
        *r = *g = *b = 8 + 10 * (int)(i - 232);
    }
}

static unsigned level_of(int v)
{
    unsigned i, best = 0, bd = 1u << 30;
    for (i = 0; i < 6; i++) {
        int d = v - LEVELS[i];
        unsigned dd = (unsigned)(d * d);
        if (dd < bd) {
            bd = dd;
            best = i;
        }
    }
    return best;
}

static unsigned rgb_to_256(int r, int g, int b)
{
    unsigned lr = level_of(r), lg = level_of(g), lb = level_of(b);
    unsigned cube = 16 + 36 * lr + 6 * lg + lb;
    unsigned dc = dist(r, g, b, LEVELS[lr], LEVELS[lg], LEVELS[lb]);
    int avg = (r + g + b) / 3;
    int gi = (avg - 8 + 5) / 10;
    unsigned grey, dg;
    if (gi < 0)
        gi = 0;
    if (gi > 23)
        gi = 23;
    grey = 232 + (unsigned)gi;
    dg = dist(r, g, b, 8 + 10 * gi, 8 + 10 * gi, 8 + 10 * gi);
    {
        int gj;
        for (gj = gi - 1; gj <= gi + 1; gj += 2) {
            unsigned d2;
            if (gj < 0 || gj > 23)
                continue;
            d2 = dist(r, g, b, 8 + 10 * gj, 8 + 10 * gj, 8 + 10 * gj);
            if (d2 < dg || (d2 == dg && 232 + (unsigned)gj < grey)) {
                dg = d2;
                grey = 232 + (unsigned)gj;
            }
        }
    }
    return dg < dc ? grey : cube;
}

static unsigned rgb_to_16(int r, int g, int b)
{
    unsigned i, best = 0, bd = 1u << 30;
    for (i = 0; i < 16; i++) {
        unsigned d = dist(r, g, b, PAL16[i][0], PAL16[i][1], PAL16[i][2]);
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

ansi_color_t ansi_color_down(ansi_color_t c, int depth)
{
    ansi_color_t o = { 0, 0, 0, 0 };
    int r, g, b;
    if (c.kind == 0 || depth <= ANSI_DEPTH_NONE)
        return o;
    if (c.kind == 2) {
        r = c.a;
        g = c.b;
        b = c.c;
        if (depth >= ANSI_DEPTH_TRUE)
            return c;
    } else {
        if (depth >= ANSI_DEPTH_256 || c.a < 16)
            return c;
        r = g = b = 0;
        idx_rgb(c.a, &r, &g, &b);
    }
    o.kind = 1;
    o.a = (uint8_t)(depth >= ANSI_DEPTH_256 ? rgb_to_256(r, g, b) : rgb_to_16(r, g, b));
    return o;
}

static void put_color(aw_t* w, ansi_color_t c, int base, unsigned caps)
{
    int colon = (caps & ANSI_CAP_COLON) != 0;
    if (c.kind == 0)
        return;
    aw_c(w, ';');
    if (c.kind == 1 && c.a < 16 && base != 58) {
        aw_u(w, (unsigned)(base == 38 ? (c.a < 8 ? 30 + c.a : 90 + c.a - 8) : (c.a < 8 ? 40 + c.a : 100 + c.a - 8)));
    } else if (c.kind == 1) {
        aw_u(w, (unsigned)base);
        aw_c(w, colon ? ':' : ';');
        aw_c(w, '5');
        aw_c(w, colon ? ':' : ';');
        aw_u(w, c.a);
    } else {
        aw_u(w, (unsigned)base);
        aw_c(w, colon ? ':' : ';');
        aw_c(w, '2');
        aw_c(w, colon ? ':' : ';');
        if (colon)
            aw_c(w, ':');
        aw_u(w, c.a);
        aw_c(w, colon ? ':' : ';');
        aw_u(w, c.b);
        aw_c(w, colon ? ':' : ';');
        aw_u(w, c.c);
    }
}

ptrdiff_t ansi_sgr_reset(char* out, size_t cap)
{
    aw_t w;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[0m");
    return aw_done(&w);
}

ptrdiff_t ansi_sgr(char* out, size_t cap, const ansi_style_t* st, ansi_profile_t pr)
{
    aw_t w;
    unsigned a = st->attrs, ul = (a & ANSI_UL_MASK) >> ANSI_UL_SHIFT;
    ansi_color_t fg, bg, uc;
    if ((a & ~(0xffu | ANSI_UL_MASK)) || ul > ANSI_UL_DASHED || st->fg.kind > 2 || st->bg.kind > 2 || st->ul.kind > 2)
        return ANSI_E_RANGE;
    if (pr.depth != ANSI_DEPTH_NONE && pr.depth != ANSI_DEPTH_16 && pr.depth != ANSI_DEPTH_256 && pr.depth != ANSI_DEPTH_TRUE)
        return ANSI_E_RANGE;
    if (pr.caps & ~(ANSI_CAP_MODERN | ANSI_CAP_COLON))
        return ANSI_E_RANGE;
    fg = ansi_color_down(st->fg, pr.depth);
    bg = ansi_color_down(st->bg, pr.depth);
    uc = (pr.caps & ANSI_CAP_UL_COLOR) ? ansi_color_down(st->ul, pr.depth) : (ansi_color_t) { 0, 0, 0, 0 };
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[0");
    if (a & ANSI_BOLD)
        aw_str(&w, ";1");
    if (a & ANSI_DIM)
        aw_str(&w, ";2");
    if (a & ANSI_ITALIC)
        aw_str(&w, ";3");
    if (ul == ANSI_UL_SINGLE || (ul > ANSI_UL_SINGLE && !(pr.caps & ANSI_CAP_UL_STYLES)))
        aw_str(&w, ";4");
    else if (ul > ANSI_UL_SINGLE) {
        aw_str(&w, ";4:");
        aw_u(&w, ul);
    }
    if (a & ANSI_BLINK)
        aw_str(&w, ";5");
    if (a & ANSI_INVERSE)
        aw_str(&w, ";7");
    if (a & ANSI_HIDDEN)
        aw_str(&w, ";8");
    if (a & ANSI_STRIKE)
        aw_str(&w, ";9");
    if ((a & ANSI_OVERLINE) && (pr.caps & ANSI_CAP_OVERLINE))
        aw_str(&w, ";53");
    put_color(&w, fg, 38, pr.caps);
    put_color(&w, bg, 48, pr.caps);
    put_color(&w, uc, 58, pr.caps);
    aw_c(&w, 'm');
    return aw_done(&w);
}

int ansi_depth_detect(const char* force, const char* no_color, const char* colorterm, const char* term, int tty)
{
    if (force && *force) {
        if (!strcmp(force, "0") || !strcmp(force, "false"))
            return ANSI_DEPTH_NONE;
        if (!strcmp(force, "2"))
            return ANSI_DEPTH_256;
        if (!strcmp(force, "3"))
            return ANSI_DEPTH_TRUE;
        return ANSI_DEPTH_16;
    }
    if ((no_color && *no_color) || !tty || (term && !strcmp(term, "dumb")))
        return ANSI_DEPTH_NONE;
    if (colorterm && (strstr(colorterm, "truecolor") || strstr(colorterm, "24bit")))
        return ANSI_DEPTH_TRUE;
    if (term && strstr(term, "256color"))
        return ANSI_DEPTH_256;
    return ANSI_DEPTH_16;
}
