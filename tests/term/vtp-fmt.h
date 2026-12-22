/*
 * vtp-fmt.h -- test helper: formats vtparse events as one canonical text line so two event streams (parser, model, encoder
 * intent) compare as strings. T"..." text, X<hex> control, E<inter>/<final> ESC, C<priv>[params]<inter>/<final> CSI (; and : as
 * parsed, empty = omitted), O"..." B|S|C OSC, A P S likewise, D... DCS start, d"..." DCS data, e<term> DCS end, !<kind> overflow.
 * Adjacent TEXT events and adjacent DCS_DATA events are coalesced (the only chunking-dependent part of the stream).
 */
#ifndef VTP_FMT_H
#define VTP_FMT_H

#include "dyn-vtparse.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char* b;
    size_t n, cap;
    uint8_t* tx;
    size_t tn, tcap;
    int mode;
    int inv_fail;
    int in_dcs;
    int ovf_in_seq;
} col_t;

static __attribute__((unused)) void cat(col_t* c, const char* s, size_t n)
{
    if (c->n + n + 1 > c->cap) {
        c->cap = (c->n + n + 1) * 2;
        c->b = (char*)realloc(c->b, c->cap);
        if (!c->b)
            abort();
    }
    memcpy(c->b + c->n, s, n);
    c->n += n;
    c->b[c->n] = 0;
}

static __attribute__((unused)) void catf(col_t* c, const char* f, ...)
{
    char t[256];
    va_list ap;
    int k;
    va_start(ap, f);
    k = vsnprintf(t, sizeof t, f, ap);
    va_end(ap);
    cat(c, t, (size_t)k);
}

static __attribute__((unused)) void esc_bytes(col_t* c, const uint8_t* p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] >= 0x20 && p[i] < 0x7f && p[i] != '"' && p[i] != '\\')
            cat(c, (const char*)p + i, 1);
        else
            catf(c, "\\x%02x", p[i]);
    }
}

static __attribute__((unused)) void flush(col_t* c)
{
    if (c->mode) {
        cat(c, c->mode == 1 ? "T\"" : "d\"", 2);
        esc_bytes(c, c->tx, c->tn);
        cat(c, "\" ", 2);
    }
    c->mode = 0;
    c->tn = 0;
}

static __attribute__((unused)) void acc(col_t* c, int mode, const uint8_t* p, size_t n)
{
    if (c->mode != mode)
        flush(c);
    c->mode = mode;
    if (c->tn + n > c->tcap) {
        c->tcap = (c->tn + n) * 2 + 16;
        c->tx = (uint8_t*)realloc(c->tx, c->tcap);
    }
    memcpy(c->tx + c->tn, p, n);
    c->tn += n;
}

static __attribute__((unused)) void put_params(col_t* c, const int32_t* p, int np, uint32_t colon)
{
    int i;
    cat(c, "[", 1);
    for (i = 0; i < np; i++) {
        if (i)
            cat(c, (colon >> i) & 1 ? ":" : ";", 1);
        if (p[i] >= 0)
            catf(c, "%d", (int)p[i]);
    }
    cat(c, "]", 1);
}

static __attribute__((unused)) char termch(int t)
{
    return t == VTP_TERM_BEL ? 'B' : t == VTP_TERM_ST ? 'S' : t == VTP_TERM_C1 ? 'C' : t == VTP_TERM_ABORT ? 'A' : 'L';
}

static __attribute__((unused)) char whatch(int w)
{
    switch (w) {
    case VTP_CSI: return 'C';
    case VTP_ESC: return 'E';
    case VTP_OSC: return 'O';
    case VTP_DCS_START: return 'D';
    case VTP_APC: return 'A';
    case VTP_PM: return 'P';
    case VTP_SOS: return 'S';
    default: return '?';
    }
}

static __attribute__((unused)) void m_text(col_t* c, const uint8_t* p, size_t n)
{
    acc(c, 1, p, n);
}
static __attribute__((unused)) void m_dcsdata(col_t* c, const uint8_t* p, size_t n)
{
    acc(c, 2, p, n);
}
static __attribute__((unused)) void m_exec(col_t* c, uint8_t b)
{
    flush(c);
    catf(c, "X%02x ", b);
}
static __attribute__((unused)) void m_esc(col_t* c, uint8_t fin, const uint8_t* in, int ni)
{
    flush(c);
    cat(c, "E", 1);
    esc_bytes(c, in, (size_t)ni);
    cat(c, "/", 1);
    esc_bytes(c, &fin, 1);
    cat(c, " ", 1);
}
static __attribute__((unused)) void m_csi(col_t* c, char kind, uint8_t fin, uint8_t priv, const int32_t* p, int np, uint32_t colon, const uint8_t* in, int ni)
{
    flush(c);
    catf(c, "%c%c", kind, priv ? priv : '-');
    put_params(c, p, np, colon);
    esc_bytes(c, in, (size_t)ni);
    cat(c, "/", 1);
    esc_bytes(c, &fin, 1);
    cat(c, " ", 1);
}
static __attribute__((unused)) void m_str(col_t* c, char kind, const uint8_t* d, size_t n, int term)
{
    flush(c);
    catf(c, "%c\"", kind);
    esc_bytes(c, d, n);
    catf(c, "\" %c ", termch(term));
}
static __attribute__((unused)) void m_dcsend(col_t* c, int term)
{
    flush(c);
    catf(c, "e%c ", termch(term));
}
static __attribute__((unused)) void m_ovf(col_t* c, int what)
{
    flush(c);
    catf(c, "!%c ", whatch(what));
}

static __attribute__((unused)) int utf8_valid(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];
        size_t need;
        uint8_t lo = 0x80, hi = 0xbf, k;
        if (b < 0x80) {
            i++;
            continue;
        }
        if (b >= 0xc2 && b <= 0xdf)
            need = 1;
        else if (b >= 0xe0 && b <= 0xef) {
            need = 2;
            if (b == 0xe0)
                lo = 0xa0;
            if (b == 0xed)
                hi = 0x9f;
        } else if (b >= 0xf0 && b <= 0xf4) {
            need = 3;
            if (b == 0xf0)
                lo = 0x90;
            if (b == 0xf4)
                hi = 0x8f;
        } else
            return 0;
        i++;
        for (k = 0; k < need; k++, i++) {
            if (i >= n || p[i] < lo || p[i] > hi)
                return 0;
            lo = 0x80;
            hi = 0xbf;
        }
    }
    return 1;
}

static __attribute__((unused)) void on_event(void* ud, const vtp_event_t* e)
{
    col_t* c = (col_t*)ud;
    int i;
    switch (e->kind) {
    case VTP_TEXT:
        if (!e->len || !utf8_valid(e->data, e->len))
            c->inv_fail++;
        m_text(c, e->data, e->len);
        return;
    case VTP_EXEC:
        m_exec(c, e->final);
        return;
    case VTP_ESC:
        if (e->ninter > VTP_INTER_MAX)
            c->inv_fail++;
        m_esc(c, e->final, e->inter, e->ninter);
        return;
    case VTP_CSI:
    case VTP_DCS_START:
        if (e->nparams > VTP_PARAMS_MAX || e->ninter > VTP_INTER_MAX)
            c->inv_fail++;
        for (i = 0; i < e->nparams; i++)
            if (e->params[i] < -1)
                c->inv_fail++;
        if (e->kind == VTP_DCS_START) {
            if (c->in_dcs)
                c->inv_fail++;
            c->in_dcs = 1;
        }
        m_csi(c, e->kind == VTP_CSI ? 'C' : 'D', e->final, e->priv, e->params, e->nparams, e->colon, e->inter, e->ninter);
        return;
    case VTP_OSC:
        m_str(c, 'O', e->data, e->len, e->term);
        return;
    case VTP_APC:
        m_str(c, 'A', e->data, e->len, e->term);
        return;
    case VTP_PM:
        m_str(c, 'P', e->data, e->len, e->term);
        return;
    case VTP_SOS:
        m_str(c, 'S', e->data, e->len, e->term);
        return;
    case VTP_DCS_DATA:
        if (!c->in_dcs || !e->len)
            c->inv_fail++;
        m_dcsdata(c, e->data, e->len);
        return;
    case VTP_DCS_END:
        if (!c->in_dcs)
            c->inv_fail++;
        c->in_dcs = 0;
        m_dcsend(c, e->term);
        return;
    case VTP_OVERFLOW:
        m_ovf(c, e->what);
        return;
    default:
        c->inv_fail++;
        return;
    }
}


#endif
