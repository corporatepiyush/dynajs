#ifndef TK_MODEL_H
#define TK_MODEL_H

#include "dyn-termkeys.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdarg.h>

typedef struct {
    char* b;
    size_t n, cap;
    int nev;
} tkb_t;

static __attribute__((unused)) void tkb_cat(tkb_t* c, const char* s, size_t n)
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

static __attribute__((unused)) void tkb_f(tkb_t* c, const char* f, ...)
{
    char t[512];
    va_list ap;
    int k;
    va_start(ap, f);
    k = vsnprintf(t, sizeof t, f, ap);
    va_end(ap);
    tkb_cat(c, t, (size_t)k);
}

static __attribute__((unused)) void tkb_esc(tkb_t* c, const uint8_t* p, size_t n)
{
    size_t i;
    tkb_cat(c, "\"", 1);
    for (i = 0; i < n; i++) {
        if (p[i] >= 0x20 && p[i] < 0x7f && p[i] != '"' && p[i] != '\\')
            tkb_cat(c, (const char*)p + i, 1);
        else
            tkb_f(c, "\\x%02x", p[i]);
    }
    tkb_cat(c, "\"", 1);
}

static __attribute__((unused)) void tkb_key(tkb_t* c, uint32_t key)
{
    char nb[8];
    const char* nm = tk_key_name(key, nb);
    if (nm)
        tkb_cat(c, nm, strlen(nm));
    else
        tkb_f(c, "?%u", key);
}

static __attribute__((unused)) void tkb_event(tkb_t* c, const tk_event_t* e)
{
    static const char* const MN[] = { "shift+", "alt+", "ctrl+", "super+", "hyper+", "meta+", "caps+", "num+" };
    static const char* const MA[] = { "", "press", "release", "move", "drag", "wheel" };
    int i;
    if (c->nev++)
        tkb_cat(c, "|", 1);
    switch (e->kind) {
    case TK_KEY: {
        char nb[8];
        const char* nm = tk_key_name(e->key, nb);
        for (i = 0; i < 8; i++)
            if (e->mods & (1u << i))
                tkb_cat(c, MN[i], strlen(MN[i]));
        tkb_key(c, e->key);
        if (e->action == TK_REPEAT)
            tkb_cat(c, ":rep", 4);
        else if (e->action == TK_RELEASE)
            tkb_cat(c, ":rel", 4);
        if (e->shifted) {
            tkb_cat(c, " s=", 3);
            tkb_key(c, e->shifted);
        }
        if (e->base) {
            tkb_cat(c, " b=", 3);
            tkb_key(c, e->base);
        }
        if (e->len && (e->key >= TK_KEY_BASE || !nm || strlen(nm) != e->len || memcmp(nm, e->data, e->len))) {
            tkb_cat(c, " t=", 3);
            tkb_esc(c, e->data, e->len);
        }
        break;
    }
    case TK_MOUSE:
        tkb_f(c, "mouse:%s b%d %d,%d", MA[e->action], e->button, e->a, e->b);
        if (e->mods)
            tkb_f(c, " m=%u", e->mods);
        break;
    case TK_PASTE:
        tkb_cat(c, "paste:", 6);
        tkb_esc(c, e->data, e->len);
        if (e->dropped)
            tkb_f(c, " drop=%zu", e->dropped);
        if (e->flags & TK_F_TRUNC)
            tkb_cat(c, " trunc", 6);
        if (e->flags & TK_F_UNTERM)
            tkb_cat(c, " unterm", 7);
        break;
    case TK_FOCUS:
        tkb_f(c, "focus:%s", e->action ? "in" : "out");
        break;
    case TK_RESIZE:
        tkb_f(c, "resize:%d,%d,%d,%d", e->a, e->b, e->c, e->d);
        break;
    case TK_REPLY:
        tkb_f(c, "reply:%d a=%d b=%d c=%d act=%d", e->what, e->a, e->b, e->c, e->action);
        if (e->np) {
            tkb_cat(c, " p=", 3);
            for (i = 0; i < e->np; i++)
                tkb_f(c, "%s%d", i ? "," : "", e->p[i]);
        }
        if (e->len) {
            tkb_cat(c, " d=", 3);
            tkb_esc(c, e->data, e->len);
        }
        if (e->flags & TK_F_BAD)
            tkb_cat(c, " bad", 4);
        break;
    case TK_CLIP:
        tkb_f(c, "clip:%d/%d", e->what, e->action);
        if (e->auxlen) {
            tkb_cat(c, " mime=", 6);
            tkb_esc(c, e->aux, e->auxlen);
        }
        if (e->aux2len) {
            tkb_cat(c, " pw=", 4);
            tkb_esc(c, e->aux2, e->aux2len);
        }
        if (e->len) {
            tkb_cat(c, " d=", 3);
            tkb_esc(c, e->data, e->len);
        }
        if (e->flags & TK_F_BAD)
            tkb_cat(c, " bad", 4);
        break;
    case TK_UNKNOWN:
        tkb_f(c, "unk:%c ", e->what);
        tkb_esc(c, e->data, e->len);
        if (e->flags & TK_F_BAD)
            tkb_cat(c, " bad", 4);
        if (e->flags & TK_F_TRUNC)
            tkb_cat(c, " trunc", 6);
        break;
    default:
        tkb_f(c, "ovf:%c", e->what);
        break;
    }
}

static __attribute__((unused)) void tk_collect(void* ud, const tk_event_t* e)
{
    tkb_event((tkb_t*)ud, e);
}

typedef struct {
    tk_cfg_t cfg;
    unsigned expect;
} tkd_t;

static __attribute__((unused)) void tkb_free(tkb_t* c)
{
    free(c->b);
    memset(c, 0, sizeof *c);
}

static __attribute__((unused)) tk_t* tkd_new(const tkd_t* d, void* (*alloc)(void*, size_t))
{
    tk_cfg_t cfg;
    tk_t* t;
    memset(&cfg, 0, sizeof cfg);
    if (d)
        cfg = d->cfg;
    if (alloc)
        cfg.alloc = alloc;
    t = tk_new(&cfg);
    if (t && d && d->expect)
        tk_expect(t, d->expect);
    return t;
}

static __attribute__((unused)) char* tk_run(const uint8_t* s, size_t n, const tkd_t* d, size_t chunk, fk_rng_t* rng)
{
    tkb_t c;
    tk_t* t = tkd_new(d, NULL);
    size_t i = 0;
    memset(&c, 0, sizeof c);
    if (!t)
        abort();
    while (i < n) {
        size_t k = rng ? fk_split(rng, n - i) : chunk ? chunk : n - i;
        if (k > n - i)
            k = n - i;
        (void)tk_feed(t, s + i, k, tk_collect, &c);
        i += k;
    }
    tk_finish(t, tk_collect, &c);
    tk_free(t);
    if (!c.b)
        tkb_cat(&c, "", 0);
    return c.b;
}

static __attribute__((unused)) size_t ref_sanitize(const uint8_t* s, size_t n, uint8_t* out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t c = s[i];
        uint32_t cp = 0;
        size_t need = 0, j;
        uint8_t lo = 0x80, hi = 0xbf;
        if (c < 0x80) {
            out[o++] = (c < 0x20 && c != 9 && c != 10 && c != 13) || c == 0x7f ? ' ' : c;
            i++;
            continue;
        }
        if (c >= 0xc2 && c <= 0xdf) {
            need = 1;
            cp = c & 0x1f;
        } else if (c >= 0xe0 && c <= 0xef) {
            need = 2;
            cp = c & 0xf;
            if (c == 0xe0)
                lo = 0xa0;
            if (c == 0xed)
                hi = 0x9f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            need = 3;
            cp = c & 7;
            if (c == 0xf0)
                lo = 0x90;
            if (c == 0xf4)
                hi = 0x8f;
        }
        if (!need) {
            memcpy(out + o, "\xef\xbf\xbd", 3);
            o += 3;
            i++;
            continue;
        }
        for (j = 1; j <= need; j++) {
            uint8_t b;
            if (i + j >= n || (b = s[i + j], b < lo || b > hi))
                break;
            lo = 0x80;
            hi = 0xbf;
            cp = (cp << 6) | (b & 0x3f);
        }
        if (j <= need) {
            memcpy(out + o, "\xef\xbf\xbd", 3);
            o += 3;
            i += j;
            continue;
        }
        i += need + 1;
        if (cp >= 0x80 && cp <= 0x9f) {
            out[o++] = ' ';
        } else {
            memcpy(out + o, s + i - need - 1, need + 1);
            o += need + 1;
        }
    }
    return o;
}


#define TKM_UNUSED __attribute__((unused))

typedef struct {
    const char* name;
    const uint8_t* in;
    size_t n;
    const char* want;
} tok_t;

#define T(nm, lit, want) { nm, (const uint8_t*)lit, sizeof(lit) - 1, want }

static const TKM_UNUSED tok_t TOKS[] = {
    T("ascii", "q", "q"),
    T("utf8", "\xc3\xa9", "\xc3\xa9"),
    T("emoji", "\xf0\x9f\x98\x80", "\xf0\x9f\x98\x80"),
    T("bad", "\xff", "\xef\xbf\xbd"),
    T("ctrl", "\x01", "ctrl+a"),
    T("enter", "\r", "enter"),
    T("bs", "\x7f", "backspace"),
    T("alt", "\x1bz", "alt+z"),
    T("altu", "\x1b\xc3\xa9", "alt+\xc3\xa9"),
    T("up", "\x1b[A", "up"),
    T("cup", "\x1b[1;5A", "ctrl+up"),
    T("del", "\x1b[3~", "delete"),
    T("f5", "\x1b[15;2~", "shift+f5"),
    T("f1", "\x1bOP", "f1"),
    T("kitty", "\x1b[97:65;2;65u", "shift+a s=A t=\"A\""),
    T("rel", "\x1b[97;5:3u", "ctrl+a:rel"),
    T("mok", "\x1b[27;5;97~", "ctrl+a"),
    T("mouse", "\x1b[<35;40;12M", "mouse:move b0 39,11"),
    T("wheel", "\x1b[<64;1;1M", "mouse:wheel b4 0,0"),
    T("focus", "\x1b[I", "focus:in"),
    T("da1", "\x1b[?62;4c", "reply:1 a=62 b=0 c=0 act=0 p=62,4"),
    T("osc", "\x1b]0;hi\x07", "unk:] \"0;hi\""),
    T("color", "\x1b]11;rgb:00/00/00\x1b\\", "reply:10 a=11 b=0 c=0 act=0 p=0,0,0"),
    T("apc", "\x1b_Gx\x1b\\", "unk:_ \"Gx\""),
    T("dcs", "\x1bP>|v\x1b\\", "reply:12 a=0 b=0 c=0 act=0 d=\"v\""),
    T("resize", "\x1b[48;1;2;3;4t", "resize:1,2,4,3"),
    T("cancel", "\x1b[1\x18", ""),
    T("clip", "\x1b]5522;type=read:status=DONE\x1b\\", "clip:1/3"),
};

#undef T

static const TKM_UNUSED uint8_t PASTE_ALPHA[] = { 0x1b, '[', '2', '0', '1', '~', 'a', ' ', '\n', '\r', '\t', 0x01, 0x7f, 0xc3, 0xa9, 0xff, 0xe2, 0x82, 0xac, 0xc2, 0x85, 0xf0, 0x9f, 0x98, 0x80, 0x80, 0xf5, 0xf4, 0x90, 0x8f, 0xed, 0xa0, 0xe0, 0xc0, 0xc1, 0xbf };

static TKM_UNUSED int has_marker(const uint8_t* b, size_t n)
{
    size_t i;
    for (i = 0; i + 6 <= n; i++)
        if (!memcmp(b + i, "\x1b[201~", 6))
            return 1;
    return 0;
}

static TKM_UNUSED size_t u8put(uint8_t* o, uint32_t cp)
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

static TKM_UNUSED void gen_event(fk_rng_t* r, tk_event_t* e, uint8_t* tbuf)
{
    static const uint32_t CPS[] = { 'a', 'z', 'A', 'Z', '0', '9', ' ', '!', '~', '[', '\\', ']', '^', '_', '@', '?', '/', 'O', 'P', 'X', 0xe9, 0x20ac, 0x1f600 };
    memset(e, 0, sizeof *e);
    e->kind = TK_KEY;
    switch (fk_below(r, 6)) {
    case 0:
        e->key = TK_KEY_BASE + fk_below(r, TK_KEY_COUNT);
        break;
    case 1:
        e->key = fk_below(r, 4) == 0 ? TK_KEY_ESCAPE : fk_below(r, 3) == 0 ? TK_KEY_ENTER : fk_below(r, 2) ? TK_KEY_TAB : TK_KEY_BACKSPACE;
        break;
    default:
        e->key = CPS[fk_below(r, sizeof CPS / sizeof CPS[0])];
        break;
    }
    e->mods = fk_chance(r, 50) ? 0 : (uint16_t)fk_below(r, 256);
    e->action = (uint8_t)(1 + (fk_chance(r, 70) ? 0 : fk_below(r, 3)));
    if (e->key < TK_KEY_BASE && fk_chance(r, 20))
        e->shifted = CPS[fk_below(r, sizeof CPS / sizeof CPS[0])];
    if (e->key < TK_KEY_BASE && fk_chance(r, 20))
        e->base = CPS[fk_below(r, sizeof CPS / sizeof CPS[0])];
    if (e->key >= 0x20 && e->key < TK_KEY_BASE && fk_chance(r, 30)) {
        size_t k = 0, n = 1 + fk_below(r, 2), i;
        for (i = 0; i < n; i++)
            k += u8put(tbuf + k, CPS[fk_below(r, sizeof CPS / sizeof CPS[0])]);
        e->data = tbuf;
        e->len = k;
    }
}

typedef struct {
    uint8_t buf[512];
    size_t n;
    tk_enc_t enc;
    int ok, nev;
} re_t;

static TKM_UNUSED void on_re(void* ud, const tk_event_t* e)
{
    re_t* r = (re_t*)ud;
    ptrdiff_t k;
    r->nev++;
    if (e->kind != TK_KEY) {
        r->ok = 0;
        return;
    }
    k = tk_encode_key(r->buf + r->n, sizeof r->buf - r->n, e, &r->enc);
    if (k < 0 || r->n + (size_t)k > sizeof r->buf) {
        r->ok = 0;
        return;
    }
    r->n += (size_t)k;
}

#endif
