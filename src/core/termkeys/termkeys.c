#include "termkeys-int.h"

#include <stddef.h>
#include <stdlib.h>

#define PASTE_KEEP 65536u

static const uint8_t PEND[6] = { 0x1b, '[', '2', '0', '1', '~' };

static const uint8_t PLAIN[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

};

static void* dflt_alloc(void* ptr, size_t size)
{
    if (!size) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

int tk_valid_scalar(uint32_t cp)
{
    return cp <= 0x10ffffu && !(cp >= 0xd800u && cp <= 0xdfffu);
}

size_t tk_u8_put(uint8_t* o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (uint8_t)(0xc0 | (cp >> 6));
        o[1] = (uint8_t)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (uint8_t)(0xe0 | (cp >> 12));
        o[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        o[2] = (uint8_t)(0x80 | (cp & 0x3f));
        return 3;
    }
    o[0] = (uint8_t)(0xf0 | (cp >> 18));
    o[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
    o[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
    o[3] = (uint8_t)(0x80 | (cp & 0x3f));
    return 4;
}

int tk_u8_step(tk_u8_t* s, uint8_t c, uint32_t out[2])
{
    if (s->need == 0) {
        if (c < 0x80) {
            out[0] = c;
            return 1;
        }
        s->lo = 0x80;
        s->hi = 0xbf;
        if (c >= 0xc2 && c <= 0xdf) {
            s->need = 1;
            s->cp = c & 0x1fu;
        } else if (c >= 0xe0 && c <= 0xef) {
            if (c == 0xe0)
                s->lo = 0xa0;
            if (c == 0xed)
                s->hi = 0x9f;
            s->need = 2;
            s->cp = c & 0x0fu;
        } else if (c >= 0xf0 && c <= 0xf4) {
            if (c == 0xf0)
                s->lo = 0x90;
            if (c == 0xf4)
                s->hi = 0x8f;
            s->need = 3;
            s->cp = c & 0x07u;
        } else {
            out[0] = TK_FFFD;
            return 1;
        }
        return 0;
    }
    if (c < s->lo || c > s->hi) {
        s->need = 0;
        out[0] = TK_FFFD;
        uint32_t again[2];
        int m = tk_u8_step(s, c, again);
        if (m > 0)
            out[1] = again[0];
        return 1 + m;
    }
    s->lo = 0x80;
    s->hi = 0xbf;
    s->cp = (s->cp << 6) | (c & 0x3fu);
    if (--s->need == 0) {
        out[0] = s->cp;
        return 1;
    }
    return 0;
}

tk_t* tk_new(const tk_cfg_t* cfg)
{
    tk_t* t;
    uint32_t ms = TK_STR_DEFAULT, mp = TK_PASTE_DEFAULT, fl = 0;
    void* (*al)(void*, size_t) = dflt_alloc;
    if (cfg) {
        if (cfg->max_str)
            ms = cfg->max_str;
        if (cfg->max_paste)
            mp = cfg->max_paste;
        fl = cfg->flags;
        if (cfg->alloc)
            al = cfg->alloc;
    }
    if (ms < TK_LIMIT_MIN || ms > TK_LIMIT_MAX || mp < TK_LIMIT_MIN || mp > TK_LIMIT_MAX || (fl & ~TK_PASTE_RAW))
        return NULL;
    t = (tk_t*)al(NULL, sizeof *t);
    if (!t)
        return NULL;
    memset(t, 0, sizeof *t);
    t->alloc = al;
    t->max_str = ms;
    t->max_paste = mp;
    t->flags = fl;
    t->cur = -1;
    return t;
}

void tk_free(tk_t* t)
{
    void* (*al)(void*, size_t);
    if (!t)
        return;
    al = t->alloc;
    (void)al(t->sbuf, 0);
    (void)al(t->pbuf, 0);
    (void)al(t, 0);
}

static void shrink(tk_t* t)
{
    if (t->scap > PASTE_KEEP) {
        (void)t->alloc(t->sbuf, 0);
        t->sbuf = NULL;
        t->scap = 0;
    }
    t->slen = 0;
    if (t->pcap > PASTE_KEEP) {
        (void)t->alloc(t->pbuf, 0);
        t->pbuf = NULL;
        t->pcap = 0;
    }
    t->plen = 0;
    t->pdrop = 0;
    t->ptrunc = 0;
}

void tk_reset(tk_t* t)
{
    t->state = TS_GROUND;
    t->alt = 0;
    t->drop = 0;
    t->bad = 0;
    t->pm = 0;
    t->u.need = 0;
    t->pu.need = 0;
    t->rawn = 0;
    shrink(t);
}

void tk_expect(tk_t* t, unsigned mask)
{
    t->expect = (uint8_t)mask;
}

void tk_ev_init(tk_t* t, int kind)
{
    memset(&t->ev, 0, offsetof(tk_event_t, p));
    memset((char*)&t->ev + offsetof(tk_event_t, data), 0, sizeof t->ev - offsetof(tk_event_t, data));
    t->ev.kind = (uint8_t)kind;
}

void tk_emit(tk_t* t)
{
    if (t->cb)
        t->cb(t->ud, &t->ev);
}

void tk_emit_key(tk_t* t, uint32_t key, unsigned mods, int action)
{
    tk_ev_init(t, TK_KEY);
    t->ev.key = key;
    t->ev.mods = (uint16_t)(mods | (t->alt ? TK_MOD_ALT : 0));
    t->ev.action = (uint8_t)action;
    t->alt = 0;
    if (key >= 0x20 && key != 0x7f && key < TK_KEY_BASE && !(key >= 0x80 && key <= 0x9f)) {
        t->ev.len = tk_u8_put(t->text, key);
        t->ev.data = t->text;
    }
    tk_emit(t);
}

void tk_emit_unknown(tk_t* t, uint8_t intro, const uint8_t* d, size_t n, unsigned flags)
{
    tk_ev_init(t, TK_UNKNOWN);
    t->ev.what = intro;
    t->ev.data = d;
    t->ev.len = n;
    t->ev.flags = (uint8_t)flags;
    tk_emit(t);
}

static void ground_cp(tk_t* t, uint32_t cp)
{
    if (cp >= 0x20 && cp != 0x7f) {
        tk_emit_key(t, cp, 0, TK_PRESS);
        return;
    }
    if (cp == 0x1b) {
        t->state = TS_ESC;
        t->raw[0] = 0x1b;
        t->rawn = 1;
        return;
    }
    if (cp == 0x7f) {
        tk_emit_key(t, TK_KEY_BACKSPACE, 0, TK_PRESS);
        return;
    }
    if (cp == 0x0d) {
        tk_emit_key(t, TK_KEY_ENTER, 0, TK_PRESS);
        return;
    }
    if (cp == 0x09) {
        tk_emit_key(t, TK_KEY_TAB, 0, TK_PRESS);
        return;
    }
    if (cp == 0) {
        tk_emit_key(t, ' ', TK_MOD_CTRL, TK_PRESS);
        return;
    }
    if (cp <= 0x1a) {
        tk_emit_key(t, cp + 96u, TK_MOD_CTRL, TK_PRESS);
        return;
    }
    tk_emit_key(t, cp + 64u, TK_MOD_CTRL, TK_PRESS);
}

static void ground(tk_t* t, uint8_t c)
{
    uint32_t out[2];
    int n, i;
    if (c < 0x80 && !t->u.need) {
        ground_cp(t, c);
        return;
    }
    n = tk_u8_step(&t->u, c, out);
    for (i = 0; i < n; i++)
        ground_cp(t, out[i]);
}

static void csi_start(tk_t* t)
{
    t->state = TS_CSI;
    t->priv = 0;
    t->ninter = 0;
    t->nparams = 0;
    t->colon = 0;
    t->cur = -1;
    t->any = 0;
    t->bad = 0;
}

static int csi_bare(const tk_t* t)
{
    return !t->any && !t->priv && !t->ninter && !t->nparams;
}

static void alt_key(tk_t* t, uint32_t key)
{
    t->alt = 1;
    tk_emit_key(t, key, 0, TK_PRESS);
}

static void to_esc(tk_t* t)
{
    t->state = TS_ESC;
    t->alt = 0;
    t->raw[0] = 0x1b;
    t->rawn = 1;
}

static void str_start(tk_t* t, int kind)
{
    t->state = TS_STR;
    t->strkind = (uint8_t)kind;
    t->slen = 0;
    t->drop = 0;
}

static void esc_byte(tk_t* t, uint8_t c)
{
    t->raw[t->rawn < TK_RAW_MAX ? t->rawn : TK_RAW_MAX - 1] = c;
    t->rawn++;
    switch (c) {
    case '[':
        csi_start(t);
        return;
    case 'O':
        t->state = TS_SS3;
        return;
    case ']':
        str_start(t, TSK_OSC);
        return;
    case 'P':
        str_start(t, TSK_DCS);
        return;
    case '_':
        str_start(t, TSK_APC);
        return;
    case '^':
        str_start(t, TSK_PM);
        return;
    case 'X':
        str_start(t, TSK_SOS);
        return;
    case 0x1b:
        t->alt = 1;
        t->raw[0] = 0x1b;
        t->rawn = 1;
        return;
    default:
        break;
    }
    t->alt = 1;
    t->state = TS_GROUND;
    ground(t, c);
}

static void csi_abort(tk_t* t, uint8_t c)
{
    int bare = csi_bare(t);
    t->state = TS_GROUND;
    if (bare)
        alt_key(t, '[');
    t->alt = 0;
    if (c == 0x1b)
        to_esc(t);
    else if (c != 0x18 && c != 0x1a)
        ground(t, c);
}

static void csi_param(tk_t* t, uint8_t c)
{
    if (t->ninter) {
        t->bad = 1;
        return;
    }
    if (c >= '0' && c <= '9') {
        int d = c - '0';
        t->any = 1;
        if (t->cur < 0)
            t->cur = d;
        else if (t->cur > (TK_PARAM_SAT - d) / 10)
            t->cur = TK_PARAM_SAT;
        else
            t->cur = t->cur * 10 + d;
        return;
    }
    if (c == ';' || c == ':') {
        t->any = 1;
        if (t->nparams >= TK_NPARAMS - 1) {
            t->bad = 1;
            return;
        }
        t->params[t->nparams++] = t->cur;
        if (c == ':')
            t->colon |= 1u << t->nparams;
        t->cur = -1;
        return;
    }
    if (t->any || t->priv || t->nparams) {
        t->bad = 1;
        return;
    }
    t->priv = c;
}

static void csi_byte(tk_t* t, uint8_t c)
{
    if (t->rawn < TK_RAW_MAX)
        t->raw[t->rawn] = c;
    t->rawn++;
    if (c >= 0x30 && c <= 0x3f) {
        csi_param(t, c);
    } else if (c >= 0x20 && c <= 0x2f) {
        if (t->ninter < 2)
            t->inter[t->ninter++] = c;
        else
            t->bad = 1;
    } else if (c >= 0x40 && c <= 0x7e) {
        if (c == '[' && csi_bare(t)) {
            t->state = TS_LINUX;
            return;
        }
        if (c == 'M' && csi_bare(t)) {
            t->state = TS_X10;
            t->xn = 0;
            return;
        }
        t->state = TS_GROUND;
        tk_csi_dispatch(t, c);
        t->alt = 0;
    } else {
        csi_abort(t, c);
    }
}

static size_t csi_run(tk_t* t, const uint8_t* s, size_t n)
{
    size_t i = 0;
    while (i < n && t->state == TS_CSI) {
        uint8_t c = s[i];
        if (!t->ninter && c >= 0x30 && c <= 0x39) {
            int d = c - 0x30;
            if (t->rawn < TK_RAW_MAX)
                t->raw[t->rawn] = c;
            t->rawn++;
            t->any = 1;
            if (t->cur < 0)
                t->cur = d;
            else if (t->cur > (TK_PARAM_SAT - d) / 10)
                t->cur = TK_PARAM_SAT;
            else
                t->cur = t->cur * 10 + d;
        } else {
            csi_byte(t, c);
        }
        i++;
    }
    return i;
}

static void ss3_byte(tk_t* t, uint8_t c)
{
    if (t->rawn < TK_RAW_MAX)
        t->raw[t->rawn] = c;
    t->rawn++;
    if (c >= 0x20 && c <= 0x7e) {
        t->state = TS_GROUND;
        tk_ss3_dispatch(t, c);
        t->alt = 0;
        return;
    }
    t->state = TS_GROUND;
    alt_key(t, 'O');
    t->alt = 0;
    if (c == 0x1b)
        to_esc(t);
    else
        ground(t, c);
}

static void x10_byte(tk_t* t, uint8_t c)
{
    if (c < 0x20 && t->xn == 0) {
        t->state = TS_GROUND;
        t->alt = 0;
        if (c == 0x1b)
            to_esc(t);
        else
            ground(t, c);
        return;
    }
    t->xb[t->xn++] = c;
    if (t->xn == 3) {
        t->state = TS_GROUND;
        tk_x10_dispatch(t);
        t->alt = 0;
    }
}

static void linux_byte(tk_t* t, uint8_t c)
{
    t->state = TS_GROUND;
    if (c >= 'A' && c <= 'E') {
        tk_emit_key(t, TK_K_F1 + (uint32_t)(c - 'A'), 0, TK_PRESS);
        t->alt = 0;
        return;
    }
    t->raw[2] = '[';
    t->rawn = 3;
    t->alt = 0;
    tk_emit_unknown(t, '[', t->raw, 3, TK_F_BAD);
    if (c == 0x1b)
        to_esc(t);
    else
        ground(t, c);
}

static void str_overflow(tk_t* t)
{
    t->drop = 1;
    tk_ev_init(t, TK_OVERFLOW);
    t->ev.what = t->strkind == TSK_OSC ? ']' : t->strkind == TSK_DCS ? 'P' : '_';
    tk_emit(t);
}

static void str_put(tk_t* t, uint8_t c)
{
    if (t->drop || t->strkind >= TSK_PM)
        return;
    if (t->slen >= t->max_str) {
        str_overflow(t);
        return;
    }
    if (t->slen >= t->scap) {
        size_t nc = t->scap ? t->scap * 2 : 256;
        uint8_t* nb;
        if (nc > t->max_str)
            nc = t->max_str;
        nb = (uint8_t*)t->alloc(t->sbuf, nc);
        if (!nb) {
            t->nomem = 1;
            str_overflow(t);
            return;
        }
        t->sbuf = nb;
        t->scap = nc;
    }
    t->sbuf[t->slen++] = c;
}

static void str_end(tk_t* t)
{
    t->state = TS_GROUND;
    if (!t->drop && t->strkind < TSK_PM)
        tk_str_dispatch(t);
    t->alt = 0;
    t->slen = 0;
    t->drop = 0;
}

static void str_byte(tk_t* t, uint8_t c)
{
    if (c == 0x1b) {
        t->state = TS_STR_ESC;
    } else if (c == 0x07 && t->strkind == TSK_OSC) {
        str_end(t);
    } else if (c == 0x18 || c == 0x1a) {
        t->state = TS_GROUND;
        t->alt = 0;
        t->slen = 0;
        t->drop = 0;
    } else {
        str_put(t, c);
    }
}

static void str_esc_byte(tk_t* t, uint8_t c)
{
    if (c == '\\') {
        str_end(t);
        return;
    }
    t->slen = 0;
    t->drop = 0;
    to_esc(t);
    esc_byte(t, c);
}

static void paste_put(tk_t* t, const uint8_t* b, size_t n)
{
    if (t->ptrunc || t->plen + n > t->max_paste) {
        t->pdrop = t->pdrop > SIZE_MAX - n ? SIZE_MAX : t->pdrop + n;
        t->ptrunc = 1;
        return;
    }
    if (t->plen + n > t->pcap) {
        size_t nc = t->pcap ? t->pcap : 256;
        uint8_t* nb;
        while (nc < t->plen + n)
            nc *= 2;
        if (nc > t->max_paste)
            nc = t->max_paste;
        nb = (uint8_t*)t->alloc(t->pbuf, nc);
        if (!nb) {
            t->nomem = 1;
            t->pdrop = t->pdrop > SIZE_MAX - n ? SIZE_MAX : t->pdrop + n;
            t->ptrunc = 1;
            return;
        }
        t->pbuf = nb;
        t->pcap = nc;
    }
    memcpy(t->pbuf + t->plen, b, n);
    t->plen += n;
}

static void paste_run_put(tk_t* t, const uint8_t* b, size_t n)
{
    size_t fit, rest;
    if (t->ptrunc) {
        t->pdrop = t->pdrop > SIZE_MAX - n ? SIZE_MAX : t->pdrop + n;
        return;
    }
    fit = t->max_paste - t->plen;
    if (fit > n)
        fit = n;
    while (t->plen + fit > t->pcap) {
        size_t nc = t->pcap ? t->pcap * 2 : 256;
        uint8_t* nb;
        if (nc < t->plen + 1)
            nc = t->plen + 1;
        if (nc > t->max_paste)
            nc = t->max_paste;
        nb = (uint8_t*)t->alloc(t->pbuf, nc);
        if (!nb) {
            t->nomem = 1;
            fit = t->pcap - t->plen;
            break;
        }
        t->pbuf = nb;
        t->pcap = nc;
    }
    while (!(t->flags & TK_PASTE_RAW) && fit && fit < n && (b[fit] & 0xc0) == 0x80)
        fit--;
    if (fit)
        memcpy(t->pbuf + t->plen, b, fit);
    t->plen += fit;
    rest = n - fit;
    if (rest) {
        t->pdrop = t->pdrop > SIZE_MAX - rest ? SIZE_MAX : t->pdrop + rest;
        t->ptrunc = 1;
    }
}

static void paste_cp(tk_t* t, uint32_t cp)
{
    uint8_t b[4];
    size_t n;
    if (cp < 0x20 && cp != 0x09 && cp != 0x0a && cp != 0x0d)
        cp = ' ';
    else if (cp == 0x7f || (cp >= 0x80 && cp <= 0x9f))
        cp = ' ';
    n = tk_u8_put(b, cp);
    paste_put(t, b, n);
}

static void paste_byte(tk_t* t, uint8_t c)
{
    uint32_t out[2];
    int n, i;
    if (t->flags & TK_PASTE_RAW) {
        paste_put(t, &c, 1);
        return;
    }
    n = tk_u8_step(&t->pu, c, out);
    for (i = 0; i < n; i++)
        paste_cp(t, out[i]);
}

static void paste_flush_pm(tk_t* t)
{
    uint8_t i;
    for (i = 0; i < t->pm; i++)
        paste_byte(t, PEND[i]);
    t->pm = 0;
}

static void paste_end(tk_t* t, unsigned flags)
{
    uint32_t out[2];
    if (t->pu.need) {
        t->pu.need = 0;
        out[0] = TK_FFFD;
        paste_cp(t, out[0]);
    }
    tk_ev_init(t, TK_PASTE);
    t->ev.data = t->pbuf ? t->pbuf : t->text;
    t->ev.len = t->plen;
    t->ev.dropped = t->pdrop;
    t->ev.flags = (uint8_t)(flags | (t->ptrunc ? TK_F_TRUNC : 0));
    t->state = TS_GROUND;
    t->pm = 0;
    tk_emit(t);
    t->plen = 0;
    t->pdrop = 0;
    t->ptrunc = 0;
    if (t->pcap > PASTE_KEEP) {
        (void)t->alloc(t->pbuf, 0);
        t->pbuf = NULL;
        t->pcap = 0;
    }
}

void tk_paste_begin(tk_t* t)
{
    t->state = TS_PASTE;
    t->pm = 0;
    t->plen = 0;
    t->pdrop = 0;
    t->ptrunc = 0;
    t->pu.need = 0;
}

static size_t mb_len(const uint8_t* s, size_t n)
{
    uint8_t c = s[0];
    if (c >= 0xc2 && c <= 0xdf)
        return n >= 2 && (s[1] & 0xc0) == 0x80 && !(c == 0xc2 && s[1] < 0xa0) ? 2 : 0;
    if (c >= 0xe0 && c <= 0xef) {
        uint8_t lo = c == 0xe0 ? 0xa0 : 0x80, hi = c == 0xed ? 0x9f : 0xbf;
        return n >= 3 && s[1] >= lo && s[1] <= hi && (s[2] & 0xc0) == 0x80 ? 3 : 0;
    }
    if (c >= 0xf0 && c <= 0xf4) {
        uint8_t lo = c == 0xf0 ? 0x90 : 0x80, hi = c == 0xf4 ? 0x8f : 0xbf;
        return n >= 4 && s[1] >= lo && s[1] <= hi && (s[2] & 0xc0) == 0x80 && (s[3] & 0xc0) == 0x80 ? 4 : 0;
    }
    return 0;
}

static size_t paste_run(tk_t* t, const uint8_t* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (!t->pm && !t->pu.need) {
            size_t j = i;
            if (t->flags & TK_PASTE_RAW) {
                const uint8_t* e = (const uint8_t*)memchr(s + i, 0x1b, n - i);
                j = e ? (size_t)(e - s) : n;
            } else {
                while (j + 4 <= n && PLAIN[s[j]] && PLAIN[s[j + 1]] && PLAIN[s[j + 2]] && PLAIN[s[j + 3]])
                    j += 4;
                for (;;) {
                    size_t m;
                    while (j < n && PLAIN[s[j]])
                        j++;
                    if (j >= n || s[j] < 0xc2 || !(m = mb_len(s + j, n - j)))
                        break;
                    j += m;
                    while (j + 4 <= n && PLAIN[s[j]] && PLAIN[s[j + 1]] && PLAIN[s[j + 2]] && PLAIN[s[j + 3]])
                        j += 4;
                }
            }
            if (j > i) {
                paste_run_put(t, s + i, j - i);
                i = j;
                if (i >= n)
                    break;
                c = s[i];
            }
        }
        if (t->pm) {
            if (c == PEND[t->pm]) {
                if (++t->pm == 6) {
                    t->pm = 0;
                    paste_end(t, 0);
                    return i + 1;
                }
                continue;
            }
            paste_flush_pm(t);
        }
        if (c == 0x1b)
            t->pm = 1;
        else
            paste_byte(t, c);
    }
    return n;
}

static void step(tk_t* t, uint8_t c)
{
    switch (t->state) {
    case TS_GROUND:
        ground(t, c);
        break;
    case TS_ESC:
        esc_byte(t, c);
        break;
    case TS_SS3:
        ss3_byte(t, c);
        break;
    case TS_CSI:
        csi_byte(t, c);
        break;
    case TS_X10:
        x10_byte(t, c);
        break;
    case TS_LINUX:
        linux_byte(t, c);
        break;
    case TS_STR:
        str_byte(t, c);
        break;
    case TS_STR_ESC:
        str_esc_byte(t, c);
        break;
    default:
        break;
    }
}

int tk_feed(tk_t* t, const uint8_t* s, size_t n, tk_cb_t cb, void* ud)
{
    size_t i = 0;
    t->cb = cb;
    t->ud = ud;
    t->nomem = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (t->state == TS_PASTE) {
            i += paste_run(t, s + i, n - i);
        } else if (t->state == TS_GROUND && !t->u.need && c >= 0x20 && c < 0x7f) {
            tk_ev_init(t, TK_KEY);
            t->ev.action = TK_PRESS;
            t->ev.len = 1;
            t->ev.data = t->text;
            do {
                t->ev.key = c;
                t->text[0] = c;
                tk_emit(t);
                c = ++i < n ? s[i] : 0;
            } while (i < n && c >= 0x20 && c < 0x7f);
        } else if (t->state == TS_CSI) {
            i += csi_run(t, s + i, n - i);
        } else {
            step(t, c);
            i++;
        }
    }
    return t->nomem ? -1 : 0;
}

static void resolve(tk_t* t)
{
    if (t->state == TS_ESC) {
        t->state = TS_GROUND;
        tk_emit_key(t, TK_KEY_ESCAPE, 0, TK_PRESS);
    } else if (t->state == TS_SS3) {
        t->state = TS_GROUND;
        alt_key(t, 'O');
    } else if (t->state == TS_CSI && csi_bare(t)) {
        t->state = TS_GROUND;
        alt_key(t, '[');
    }
    t->alt = 0;
}

int tk_pending(const tk_t* t)
{
    return t->state == TS_ESC || t->state == TS_SS3 || (t->state == TS_CSI && csi_bare(t));
}

void tk_flush(tk_t* t, tk_cb_t cb, void* ud)
{
    t->cb = cb;
    t->ud = ud;
    resolve(t);
}

void tk_finish(tk_t* t, tk_cb_t cb, void* ud)
{
    t->cb = cb;
    t->ud = ud;
    if (t->state == TS_PASTE) {
        paste_flush_pm(t);
        paste_end(t, TK_F_UNTERM);
    }
    resolve(t);
    if (t->u.need) {
        t->u.need = 0;
        tk_emit_key(t, TK_FFFD, 0, TK_PRESS);
    }
    t->state = TS_GROUND;
    t->alt = 0;
    t->slen = 0;
    t->drop = 0;
    t->rawn = 0;
}
