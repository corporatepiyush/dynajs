/*
 * le-model.h -- independent reference model for src/core/lineedit, shared by test_lineedit_core.c and src/fuzz/fuzz_lineedit.c.
 * The model is a flat byte array that is fully re-segmented with uw_next after every operation (no gap buffer, no backward
 * anchor scan), undo is a stack of text snapshots, words and classes are re-derived from the documented rule. It covers the
 * single-line emacs command subset: typing, paste, set, char/word/line motion, deletes, kills with append rules, yank, yank-pop,
 * transpose-chars/words, ASCII case words, undo, redo. Events returned match the C API (LE_EV_*).
 */
#ifndef LE_MODEL_H
#define LE_MODEL_H

#include "dyn-lineedit.h"
#include "dyn-unicode-width.h"

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

static inline void* lm_alloc(size_t n)
{
    void* p = malloc(n ? n : 1);
    if (!p)
        abort();
    return p;
}

static inline void* lm_realloc(void* q, size_t n)
{
    void* p = realloc(q, n ? n : 1);
    if (!p)
        abort();
    return p;
}

static inline void* lm_calloc(size_t a, size_t b)
{
    void* p = calloc(a ? a : 1, b ? b : 1);
    if (!p)
        abort();
    return p;
}

static inline size_t lm_mul(size_t a, size_t b)
{
    if (b && a > SIZE_MAX / b)
        abort();
    return a * b;
}

typedef struct {
    uint8_t *before, *after;
    size_t nb, na, cur0, cur1, pos, ndel, nins;
    int kind;
    uint8_t lastins;
} mgrp_t;

typedef struct {
    uint8_t* t;
    size_t n, cur, max, maxpaste;
    int multiline;
    mgrp_t* g;
    size_t gn, gcur, gcap;
    uint8_t** kr;
    size_t* krn;
    size_t krc, krbytes;
    int last, kprev, knext, cmd;
    size_t ys, yl, yi;
    uw_opts o;
} mdl_t;

enum { M_NONE, M_KILL_F, M_KILL_B, M_YANK, M_POP, M_OTHER };

static void mdl_init(mdl_t* m, size_t max, int multiline)
{
    memset(m, 0, sizeof *m);
    m->t = (uint8_t*)lm_alloc(1);
    m->max = max;
    m->maxpaste = max;
    m->multiline = multiline;
    m->o = uw_opts_default();
    m->o.multiline = 1;
}

static void mdl_free(mdl_t* m)
{
    size_t i;
    for (i = 0; i < m->gn; i++) {
        free(m->g[i].before);
        free(m->g[i].after);
    }
    for (i = 0; i < m->krc; i++)
        free(m->kr[i]);
    free(m->g);
    free(m->kr);
    free(m->krn);
    free(m->t);
}

static size_t mdl_bounds(const mdl_t* m, const uint8_t* t, size_t n, size_t* bs)
{
    size_t k = 0, p = 0;
    uint32_t w;
    bs[k++] = 0;
    while (p < n) {
        p = uw_next(&m->o, t, n, p, &w);
        bs[k++] = p;
    }
    return k;
}

static size_t mdl_round(const mdl_t* m, const uint8_t* t, size_t n, size_t x)
{
    size_t* bs = (size_t*)lm_alloc(lm_mul(n + 2, sizeof *bs));
    size_t k = mdl_bounds(m, t, n, bs), i, r = n;
    for (i = 0; i < k; i++)
        if (bs[i] >= x) {
            r = bs[i];
            break;
        }
    free(bs);
    return r;
}

static size_t mdl_next(const mdl_t* m, size_t p)
{
    size_t* bs = (size_t*)lm_alloc(lm_mul(m->n + 2, sizeof *bs));
    size_t k = mdl_bounds(m, m->t, m->n, bs), i, r = m->n;
    for (i = 0; i < k; i++)
        if (bs[i] > p) {
            r = bs[i];
            break;
        }
    free(bs);
    return r;
}

static size_t mdl_prev(const mdl_t* m, size_t p)
{
    size_t* bs = (size_t*)lm_alloc(lm_mul(m->n + 2, sizeof *bs));
    size_t k = mdl_bounds(m, m->t, m->n, bs), i, r = 0;
    for (i = 0; i < k; i++)
        if (bs[i] < p)
            r = bs[i];
    free(bs);
    return r;
}

static int mdl_space(uint32_t c)
{
    switch (c) {
    case 0x20: case 0x09: case 0x0a: case 0xa0: case 0x1680: case 0x2028: case 0x2029: case 0x202f: case 0x205f: case 0x3000:
        return 1;
    default:
        return c >= 0x2000 && c <= 0x200a;
    }
}

static int mdl_inr(uint32_t c, uint32_t a, uint32_t b)
{
    return c >= a && c <= b;
}

static int mdl_cls(const uint8_t* s, size_t n, int mode)
{
    size_t l;
    uint32_t c = uw_decode(s, n, &l);
    if (mdl_space(c))
        return 0;
    if (mode == 1)
        return 2;
    if (c < 0x80) {
        if (mdl_inr(c, '0', '9') || mdl_inr(c, 'a', 'z') || mdl_inr(c, 'A', 'Z') || (c == '_' && mode == 2))
            return 2;
        return 1;
    }
    if ((mdl_inr(c, 0xa1, 0xbf) && c != 0xaa && c != 0xb5 && c != 0xba) || c == 0xd7 || c == 0xf7 || mdl_inr(c, 0x2000, 0x206f) || mdl_inr(c, 0x20a0, 0x20cf) || mdl_inr(c, 0x2190, 0x2bff))
        return 1;
    if (mdl_inr(c, 0x3001, 0x3003) || mdl_inr(c, 0x3008, 0x3020) || c == 0x3030 || mdl_inr(c, 0x303d, 0x303f) || c == 0x30fb || mdl_inr(c, 0xfe10, 0xfe1f) || mdl_inr(c, 0xfe30, 0xfe6f))
        return 1;
    if (mdl_inr(c, 0xff01, 0xff0f) || mdl_inr(c, 0xff1a, 0xff20) || mdl_inr(c, 0xff3b, 0xff40) || mdl_inr(c, 0xff5b, 0xff65))
        return 1;
    if (UW_P_EXTPICT(uw_prop(c)) || mdl_inr(c, 0x1f300, 0x1faff))
        return 1;
    return 2;
}

static int mdl_clsat(const mdl_t* m, size_t p, size_t* nx, int mode)
{
    *nx = mdl_next(m, p);
    return mdl_cls(m->t + p, m->n - p, mode);
}

static size_t mdl_fwdword(const mdl_t* m, size_t p)
{
    size_t nx;
    while (p < m->n && mdl_clsat(m, p, &nx, 0) != 2)
        p = nx;
    while (p < m->n && mdl_clsat(m, p, &nx, 0) == 2)
        p = nx;
    return p;
}

static size_t mdl_backword(const mdl_t* m, size_t p, int mode)
{
    size_t q, nx;
    if (mode == 0) {
        while (p > 0 && mdl_clsat(m, q = mdl_prev(m, p), &nx, 0) != 2)
            p = q;
        while (p > 0 && mdl_clsat(m, q = mdl_prev(m, p), &nx, 0) == 2)
            p = q;
        return p;
    }
    while (p > 0 && mdl_clsat(m, q = mdl_prev(m, p), &nx, 1) == 0)
        p = q;
    while (p > 0 && mdl_clsat(m, q = mdl_prev(m, p), &nx, 1) != 0)
        p = q;
    return p;
}

static size_t mdl_lstart(const mdl_t* m, size_t p)
{
    while (p > 0 && m->t[p - 1] != '\n')
        p--;
    return p;
}

static size_t mdl_lend(const mdl_t* m, size_t p)
{
    while (p < m->n && m->t[p] != '\n')
        p++;
    return p;
}

static void mdl_clean(const mdl_t* m, const uint8_t* s, size_t n, uint8_t** out, size_t* on)
{
    uint8_t* o = (uint8_t*)lm_alloc(lm_mul(n, 3) + 8);
    size_t i = 0, k = 0, l;
    while (i < n) {
        uint32_t c = uw_decode(s + i, n - i, &l);
        uint8_t enc[4];
        size_t el;
        if (c == '\r') {
            if (i + 1 < n && s[i + 1] == '\n')
                l = 2;
            c = '\n';
        }
        if (c == '\n' && !m->multiline)
            c = ' ';
        if ((c < 0x20 && c != '\n' && c != '\t') || c == 0x7f || (c >= 0x80 && c <= 0x9f))
            c = ' ';
        if (c < 0x80) {
            enc[0] = (uint8_t)c;
            el = 1;
        } else if (c < 0x800) {
            enc[0] = (uint8_t)(0xc0 | c >> 6);
            enc[1] = (uint8_t)(0x80 | (c & 63));
            el = 2;
        } else if (c < 0x10000) {
            enc[0] = (uint8_t)(0xe0 | c >> 12);
            enc[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
            enc[2] = (uint8_t)(0x80 | (c & 63));
            el = 3;
        } else {
            enc[0] = (uint8_t)(0xf0 | c >> 18);
            enc[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
            enc[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
            enc[3] = (uint8_t)(0x80 | (c & 63));
            el = 4;
        }
        memcpy(o + k, enc, el);
        k += el;
        i += l;
    }
    *out = o;
    *on = k;
}

static uint8_t* mdl_dup(const uint8_t* s, size_t n)
{
    uint8_t* p = (uint8_t*)lm_alloc(n ? n : 1);
    if (n)
        memcpy(p, s, n);
    return p;
}

static void mdl_record(mdl_t* m, size_t pos, size_t ndel, const uint8_t* ins, size_t nins, int kind, const uint8_t* oldt, size_t oldn, size_t cur0)
{
    size_t i;
    mgrp_t* r;
    for (i = m->gcur; i < m->gn; i++) {
        free(m->g[i].before);
        free(m->g[i].after);
    }
    m->gn = m->gcur;
    if (kind && kind == m->kprev && m->gn) {
        r = &m->g[m->gn - 1];
        if (r->kind == kind && r->ndel + r->nins + ndel + nins <= 4096) {
            int ok = 0;
            if (kind == 1 && !r->ndel && !ndel && r->pos + r->nins == pos && !(r->nins && r->lastins == ' ' && ins[0] != ' ' && ins[0] != '\t')) {
                r->nins += nins;
                r->lastins = ins[nins - 1];
                ok = 1;
            } else if (kind == 3 && !r->nins && !nins && r->pos == pos) {
                r->ndel += ndel;
                ok = 1;
            } else if (kind == 2 && !r->nins && !nins && pos + ndel == r->pos) {
                r->ndel += ndel;
                r->pos = pos;
                ok = 1;
            }
            if (ok)
                return;
        }
    }
    m->g = (mgrp_t*)lm_realloc(m->g, lm_mul(m->gn + 1, sizeof *m->g));
    r = &m->g[m->gn++];
    r->before = mdl_dup(oldt, oldn);
    r->nb = oldn;
    r->after = NULL;
    r->na = 0;
    r->cur0 = cur0;
    r->pos = pos;
    r->ndel = ndel;
    r->nins = nins;
    r->kind = kind;
    r->lastins = nins ? ins[nins - 1] : 0;
    m->gcur = m->gn;
}

static void mdl_edit(mdl_t* m, size_t pos, size_t ndel, const uint8_t* ins, size_t nins, int kind, int rec)
{
    uint8_t* nt = (uint8_t*)lm_alloc(m->n - ndel + nins + 1);
    uint8_t* old = mdl_dup(m->t, m->n);
    size_t oldn = m->n, cur0 = m->cur, nn = m->n - ndel + nins;
    if (pos)
        memcpy(nt, m->t, pos);
    if (nins)
        memcpy(nt + pos, ins, nins);
    if (m->n - pos - ndel)
        memcpy(nt + pos + nins, m->t + pos + ndel, m->n - pos - ndel);
    free(m->t);
    m->t = nt;
    m->n = nn;
    m->cur = mdl_round(m, nt, nn, pos + nins);
    if (rec) {
        mdl_record(m, pos, ndel, ins, nins, kind, old, oldn, cur0);
        free(m->g[m->gn - 1].after);
        m->g[m->gn - 1].after = mdl_dup(m->t, m->n);
        m->g[m->gn - 1].na = m->n;
        m->g[m->gn - 1].cur1 = m->cur;
    }
    free(old);
    m->knext = kind;
}

static void mdl_begin(mdl_t* m)
{
    m->last = m->cmd;
    m->cmd = M_NONE;
    m->kprev = m->knext;
    m->knext = 0;
}

static size_t mdl_cut(const mdl_t* m, const uint8_t* s, size_t n, size_t allowed)
{
    size_t p = 0;
    uint32_t w;
    if (n <= allowed)
        return n;
    while (p < n) {
        size_t e = uw_next(&m->o, s, n, p, &w);
        if (e > allowed)
            break;
        p = e;
    }
    return p;
}

static int mdl_ins_clean(mdl_t* m, const uint8_t* s, size_t n, size_t limit, int kind)
{
    size_t room = m->max - m->n, allowed = room < limit ? room : limit, p;
    if (!n)
        return 0;
    p = mdl_cut(m, s, n, allowed);
    if (!p)
        return LE_EV_BELL;
    mdl_edit(m, m->cur, 0, s, p, kind, 1);
    return LE_EV_CHANGED | (p < n ? LE_EV_BELL : 0);
}

static int mdl_ins(mdl_t* m, const uint8_t* s, size_t n, int paste)
{
    uint8_t* c;
    size_t cn;
    int ev;
    mdl_begin(m);
    m->cmd = M_OTHER;
    mdl_clean(m, s, n, &c, &cn);
    ev = mdl_ins_clean(m, c, cn, paste ? m->maxpaste : m->max, paste ? 0 : 1);
    free(c);
    return ev;
}

static void mdl_kill_push(mdl_t* m, const uint8_t* s, size_t n, int fwd, int app)
{
    size_t i;
    uint8_t* old;
    if (!n || n > ((size_t)1 << 20))
        return;
    if (app && m->krc && m->krn[m->krc - 1] + n <= ((size_t)1 << 20)) {
        size_t o = m->krn[m->krc - 1];
        uint8_t* p = (uint8_t*)lm_realloc(m->kr[m->krc - 1], o + n);
        if (fwd)
            memcpy(p + o, s, n);
        else {
            memmove(p + n, p, o);
            memcpy(p, s, n);
        }
        m->kr[m->krc - 1] = p;
        m->krn[m->krc - 1] = o + n;
        m->krbytes += n;
        return;
    }
    while (m->krc && (m->krc >= 60 || m->krbytes + n > ((size_t)1 << 20))) {
        m->krbytes -= m->krn[0];
        old = m->kr[0];
        for (i = 1; i < m->krc; i++) {
            m->kr[i - 1] = m->kr[i];
            m->krn[i - 1] = m->krn[i];
        }
        m->krc--;
        free(old);
    }
    m->kr = (uint8_t**)lm_realloc(m->kr, lm_mul(m->krc + 1, sizeof *m->kr));
    m->krn = (size_t*)lm_realloc(m->krn, lm_mul(m->krc + 1, sizeof *m->krn));
    m->kr[m->krc] = mdl_dup(s, n);
    m->krn[m->krc] = n;
    m->krc++;
    m->krbytes += n;
}

static int mdl_kill(mdl_t* m, size_t from, size_t to, int fwd)
{
    int app = m->last == M_KILL_F || m->last == M_KILL_B;
    if (to <= from)
        return LE_EV_BELL;
    mdl_kill_push(m, m->t + from, to - from, fwd, app);
    mdl_edit(m, from, to - from, NULL, 0, 0, 1);
    return LE_EV_CHANGED;
}

static int mdl_setkind(mdl_t* m, int k, int ev)
{
    m->cmd = k;
    return ev;
}

static int mdl_undo(mdl_t* m, int redo)
{
    mgrp_t* r;
    if (!redo) {
        if (!m->gcur)
            return LE_EV_BELL;
        r = &m->g[m->gcur - 1];
        free(m->t);
        m->t = mdl_dup(r->before, r->nb);
        m->n = r->nb;
        m->cur = mdl_round(m, m->t, m->n, r->cur0);
        m->gcur--;
    } else {
        if (m->gcur >= m->gn)
            return LE_EV_BELL;
        r = &m->g[m->gcur];
        free(m->t);
        m->t = mdl_dup(r->after, r->na);
        m->n = r->na;
        m->cur = mdl_round(m, m->t, m->n, r->cur1);
        m->gcur++;
    }
    m->knext = 0;
    return LE_EV_CHANGED;
}

static int mdl_case(mdl_t* m, int mode)
{
    size_t g = m->cur, to = mdl_fwdword(m, g), i, l, k = to - g;
    uint8_t* u;
    int first = 1;
    if (to == g)
        return LE_EV_BELL;
    u = mdl_dup(m->t + g, k);
    for (i = 0; i < k; i += l) {
        uint32_t c = uw_decode(m->t + g + i, k - i, &l);
        int word = mdl_cls(m->t + g + i, k - i, 0) == 2;
        if (l == 1 && c < 0x80) {
            int up = mode == 0 || (mode == 2 && word && first);
            if (mode == 2 && !word)
                up = -1;
            if (up == 1 && c >= 0x61 && c <= 0x7a)
                u[i] = (uint8_t)(c - 32);
            else if (up == 0 && c >= 0x41 && c <= 0x5a)
                u[i] = (uint8_t)(c + 32);
        }
        if (mode == 2 && word)
            first = 0;
    }
    if (!memcmp(u, m->t + g, k))
        m->cur = to;
    else
        mdl_edit(m, g, k, u, k, 0, 1);
    free(u);
    return LE_EV_CHANGED;
}

static int mdl_transchars(mdl_t* m)
{
    size_t p = m->cur, s1, p2, n1;
    uint8_t* u;
    if (m->n < 2 || !p)
        return LE_EV_BELL;
    if (p == m->n)
        p = mdl_prev(m, p);
    if (!p)
        return LE_EV_BELL;
    s1 = mdl_prev(m, p);
    p2 = mdl_next(m, p);
    if (p2 == p)
        return LE_EV_BELL;
    n1 = p2 - s1;
    u = (uint8_t*)lm_alloc(n1);
    memcpy(u, m->t + p, p2 - p);
    memcpy(u + (p2 - p), m->t + s1, p - s1);
    mdl_edit(m, s1, n1, u, n1, 0, 1);
    free(u);
    return LE_EV_CHANGED;
}

static int mdl_transwords(mdl_t* m)
{
    size_t g = m->cur, e2 = mdl_fwdword(m, g), s2, e1, s1, nx, n;
    uint8_t* u;
    s2 = mdl_backword(m, e2, 0);
    e1 = s2;
    while (e1 > 0 && mdl_clsat(m, mdl_prev(m, e1), &nx, 0) != 2)
        e1 = mdl_prev(m, e1);
    if (!e1 || s2 == e2)
        return LE_EV_BELL;
    s1 = mdl_backword(m, e1, 0);
    n = e2 - s1;
    u = (uint8_t*)lm_alloc(n);
    memcpy(u, m->t + s2, e2 - s2);
    memcpy(u + (e2 - s2), m->t + e1, s2 - e1);
    memcpy(u + (e2 - s2) + (s2 - e1), m->t + s1, e1 - s1);
    mdl_edit(m, s1, n, u, n, 0, 1);
    free(u);
    return LE_EV_CHANGED;
}

static int mdl_key(mdl_t* m, const char* k)
{
    size_t g = m->cur, to;
#define IS(x) (!strcmp(k, x))
    mdl_begin(m);
    if (IS("left") || IS("C-b"))
        return g ? (m->cur = mdl_prev(m, g), 0) : LE_EV_BELL;
    if (IS("right") || IS("C-f"))
        return g < m->n ? (m->cur = mdl_next(m, g), 0) : LE_EV_BELL;
    if (IS("C-a") || IS("home")) {
        m->cur = mdl_lstart(m, g);
        return 0;
    }
    if (IS("C-e") || IS("end")) {
        m->cur = mdl_lend(m, g);
        return 0;
    }
    if (IS("M-f")) {
        m->cur = mdl_fwdword(m, g);
        return g < m->n ? 0 : LE_EV_BELL;
    }
    if (IS("M-b")) {
        m->cur = mdl_backword(m, g, 0);
        return g ? 0 : LE_EV_BELL;
    }
    if (IS("backspace") || IS("C-h")) {
        if (!g)
            return LE_EV_BELL;
        to = mdl_prev(m, g);
        mdl_edit(m, to, g - to, NULL, 0, 2, 1);
        return LE_EV_CHANGED;
    }
    if (IS("delete") || IS("C-d")) {
        if (!m->n && IS("C-d"))
            return LE_EV_EOF;
        if (g >= m->n)
            return LE_EV_BELL;
        mdl_edit(m, g, mdl_next(m, g) - g, NULL, 0, 3, 1);
        return LE_EV_CHANGED;
    }
    if (IS("C-k")) {
        to = mdl_lend(m, g);
        if (to == g && to < m->n)
            to = mdl_next(m, g);
        return mdl_setkind(m, M_KILL_F, mdl_kill(m, g, to, 1));
    }
    if (IS("C-u")) {
        to = mdl_lstart(m, g);
        if (to == g && g > 0)
            to = mdl_prev(m, g);
        return mdl_setkind(m, M_KILL_B, mdl_kill(m, to, g, 0));
    }
    if (IS("C-w"))
        return mdl_setkind(m, M_KILL_B, mdl_kill(m, mdl_backword(m, g, 1), g, 0));
    if (IS("M-d"))
        return mdl_setkind(m, M_KILL_F, mdl_kill(m, g, mdl_fwdword(m, g), 1));
    if (IS("M-backspace"))
        return mdl_setkind(m, M_KILL_B, mdl_kill(m, mdl_backword(m, g, 0), g, 0));
    if (IS("C-y")) {
        size_t at = g;
        int ev;
        if (!m->krc)
            return LE_EV_BELL;
        m->yi = m->krc - 1;
        ev = mdl_ins_clean(m, m->kr[m->yi], m->krn[m->yi], m->max, 0);
        m->ys = at;
        m->yl = m->cur - at;
        return mdl_setkind(m, ev == (int)LE_EV_BELL ? M_NONE : M_YANK, ev);
    }
    if (IS("M-y")) {
        if ((m->last != M_YANK && m->last != M_POP) || !m->krc)
            return LE_EV_BELL;
        m->yi = (m->yi + m->krc - 1) % m->krc;
        if (m->n - m->yl + m->krn[m->yi] > m->max)
            return LE_EV_BELL;
        mdl_edit(m, m->ys, m->yl, m->kr[m->yi], m->krn[m->yi], 0, 1);
        m->yl = m->krn[m->yi];
        return mdl_setkind(m, M_POP, LE_EV_CHANGED);
    }
    if (IS("C-t"))
        return mdl_transchars(m);
    if (IS("M-t"))
        return mdl_transwords(m);
    if (IS("M-u"))
        return mdl_case(m, 0);
    if (IS("M-l"))
        return mdl_case(m, 1);
    if (IS("M-c"))
        return mdl_case(m, 2);
    if (IS("C-_"))
        return mdl_undo(m, 0);
    if (IS("M-_"))
        return mdl_undo(m, 1);
#undef IS
    return -1000;
}

static void mdl_set(mdl_t* m, const uint8_t* s, size_t n, size_t cur)
{
    uint8_t* c;
    size_t cn, i;
    mdl_begin(m);
    mdl_clean(m, s, n, &c, &cn);
    cn = mdl_cut(m, c, cn, m->max);
    free(m->t);
    m->t = c;
    m->n = cn;
    for (i = 0; i < m->gn; i++) {
        free(m->g[i].before);
        free(m->g[i].after);
    }
    m->gn = m->gcur = 0;
    while (cur < cn && (c[cur] & 0xC0) == 0x80)
        cur++;
    m->cur = mdl_round(m, c, cn, cur > cn ? cn : cur);
}

#define FAMILY "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7"
#define JP "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5"

static int utf8_ok(const uint8_t* s, size_t n)
{
    size_t i = 0, l;
    while (i < n) {
        uint32_t cp = uw_decode(s + i, n - i, &l);
        if (cp == 0xFFFD && !(l == 3 && s[i] == 0xEF && s[i + 1] == 0xBF && s[i + 2] == 0xBD))
            return 0;
        i += l;
    }
    return 1;
}

static int is_boundary(const uint8_t* s, size_t n, size_t pos)
{
    size_t p = 0;
    uint32_t w;
    uw_opts o = uw_opts_default();
    o.multiline = 1;
    while (p < n) {
        if (p == pos)
            return 1;
        p = uw_next(&o, s, n, p, &w);
        if (p > pos)
            return 0;
    }
    return pos == n;
}

static uint8_t* flat(const le_t* e, size_t* n)
{
    const uint8_t *a, *b;
    size_t na, nb;
    uint8_t* t;
    le_parts(e, &a, &na, &b, &nb);
    t = (uint8_t*)lm_alloc(na + nb + 1);
    memcpy(t, a, na);
    memcpy(t + na, b, nb);
    *n = na + nb;
    return t;
}

static const char* const pool[] = { "a", "b", "Z", " ", "  ", "hello", "foo_bar", "x-y", "\t", "e\xcc\x81", "e\xcc\x81\xcc\x82", FAMILY, JP, "\xf0\x9f\x87\xaf", "\xe1\x84\x92", "\xe1\x85\xa1", "\xe1\x86\xab", "\xea\xb0\x80", "\xea\xb0\x81",
    "\xe4\xb8\xad", "\xe6\x96\x87", "\xe3\x80\x82", "\xf0\x9f\x98\x80", "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", "\xff", "\xc0\x80", "\xed\xa0\x80", "\r\n", "\n", "\r", "\x01", "\x1b[1m", "\xe0\xa4\x95\xe0\xa5\x8d\xe0\xa4\xb7",
    "\xcd\x8f", "\xe2\x80\x8d", "\xe2\x80\x8b", "\xd8\x80", "\xe0\xb8\x81\xe0\xb8\xb4", "\xc2\x85", "\x7f", "\xe2\x80\x8d\xf0\x9f\x98\x80", "1", "9lives", "ab.cd", "\xc2\xa0", "\xe3\x80\x80" };
#define NPOOL ((int)(sizeof pool / sizeof pool[0]))

static const char* const mkeys[] = { "left", "right", "C-a", "C-e", "M-f", "M-b", "backspace", "delete", "C-d", "C-k", "C-u", "C-w", "M-d", "M-backspace", "C-y", "M-y", "C-t", "M-t", "M-u", "M-l", "M-c", "C-_", "M-_", "C-b", "C-f", "home", "end", "C-h" };
#define NMK ((int)(sizeof mkeys / sizeof mkeys[0]))

#endif
