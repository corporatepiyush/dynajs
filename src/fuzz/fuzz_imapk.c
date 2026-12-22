#include <stdarg.h>
#include "core/dyn-imapk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_imapk oracle: %s\n", why);
    abort();
}

static void fz_put(imapk_buf_t* b, const void* s, size_t n)
{
    if (imapk_buf_put(b, s, n) != IMAPK_OK)
        fz_die("dump out of memory");
}

__attribute__((format(printf, 2, 3))) static void fz_putf(imapk_buf_t* b, const char* f, ...)
{
    char t[96];
    va_list ap;
    int k;
    va_start(ap, f);
    k = vsnprintf(t, sizeof t, f, ap);
    va_end(ap);
    fz_put(b, t, (size_t)k);
}

static void fz_dump(imapk_buf_t* o, const imapk_resp_t* r)
{
    uint32_t i;
    fz_putf(o, "R%llu.%llu.", (unsigned long long)r->kind, (unsigned long long)r->status);
    fz_putf(o, "%llu.%llu.", (unsigned long long)r->data, (unsigned long long)r->code);
    fz_putf(o, "%llu.%llu|", (unsigned long long)r->num, (unsigned long long)r->cnum);
    fz_put(o, r->base + r->tag, r->tagn);
    fz_put(o, "|", 1);
    fz_put(o, r->base + r->kw, r->kwn);
    fz_put(o, "|", 1);
    fz_put(o, r->base + r->cname, r->cnamen);
    fz_put(o, "|", 1);
    fz_put(o, r->base + r->carg, r->cargn);
    fz_put(o, "|", 1);
    fz_put(o, r->base + r->text, r->textn);
    fz_putf(o, "|%llu %llu|", (unsigned long long)r->nitems, (unsigned long long)r->cnitems);
    for (i = r->first; i < r->nnodes; i++) {
        const imapk_node_t* d = &r->nodes[i];
        fz_putf(o, "<%llu.%llu.", (unsigned long long)d->type, (unsigned long long)d->fl);
        fz_putf(o, "%llu.%llu.", (unsigned long long)d->nkids, (unsigned long long)(d->end - i));
        fz_putf(o, "%llu.%llu:", (unsigned long long)d->num, (unsigned long long)d->len);
        if (d->type != IMAPK_T_LIST)
            fz_put(o, r->base + d->off, d->len);
        if (d->fl & IMAPK_N_SECT)
            fz_put(o, r->base + d->soff, d->slen);
        fz_put(o, ">", 1);
    }
    fz_put(o, "\n", 1);
}

static size_t fz_chunk(unsigned split, size_t at, size_t left)
{
    size_t c;
    if (!split)
        return left;
    c = 1 + (split * 131u + at * 7u) % (split & 31u ? split & 31u : 5u);
    return c < left ? c : left;
}

static void fz_ser(imapk_buf_t* o, const imapk_resp_t* r, uint32_t i);

static void fz_ser_kids(imapk_buf_t* o, const imapk_resp_t* r, uint32_t i, uint32_t k)
{
    uint32_t j;
    for (j = 0; j < k; j++, i = r->nodes[i].end) {
        if (j && !(r->nodes[i].fl & IMAPK_N_NOSP))
            fz_put(o, " ", 1);
        fz_ser(o, r, i);
    }
}

static void fz_ser(imapk_buf_t* o, const imapk_resp_t* r, uint32_t i)
{
    const imapk_node_t* d = &r->nodes[i];
    switch (d->type) {
    case IMAPK_T_LIST:
        fz_put(o, "(", 1);
        fz_ser_kids(o, r, i + 1, d->nkids);
        fz_put(o, ")", 1);
        return;
    case IMAPK_T_QSTR:
        fz_put(o, "\"", 1);
        fz_put(o, r->base + d->off, d->len);
        fz_put(o, "\"", 1);
        return;
    case IMAPK_T_LIT:
    case IMAPK_T_LIT8:
        fz_putf(o, d->type == IMAPK_T_LIT8 ? "~{%llu}\r\n" : "{%llu}\r\n", (unsigned long long)d->len);
        fz_put(o, r->base + d->off, d->len);
        return;
    case IMAPK_T_ATOM:
        fz_put(o, r->base + d->off, d->len);
        if (d->fl & IMAPK_N_SECT) {
            fz_put(o, "[", 1);
            fz_ser_kids(o, r, i + 1, d->nkids);
            fz_put(o, "]", 1);
            if (d->fl & IMAPK_N_ORIGIN)
                fz_putf(o, "<%llu>", (unsigned long long)d->num);
        }
        return;
    case IMAPK_T_NUM:
    case IMAPK_T_NIL:
    case IMAPK_T_FLAG:
        fz_put(o, r->base + d->off, d->len);
        return;
    default:
        fz_die("unknown node type");
    }
}

static void fz_roundtrip(const imapk_resp_t* r, const imapk_cfg_t* cfg)
{
    imapk_buf_t w, d1, d2;
    imapk_parser_t q;
    if (r->kind != IMAPK_R_UNTAGGED || !r->data)
        return;
    imapk_buf_init(&w, NULL);
    imapk_buf_init(&d1, NULL);
    imapk_buf_init(&d2, NULL);
    fz_put(&w, "* ", 2);
    if (r->data == IMAPK_D_EXISTS || r->data == IMAPK_D_RECENT || r->data == IMAPK_D_EXPUNGE || r->data == IMAPK_D_FETCH
        || (r->kw != 2))
        fz_putf(&w, "%llu ", (unsigned long long)r->num);
    fz_put(&w, r->base + r->kw, r->kwn);
    if (r->nitems) {
        fz_put(&w, " ", 1);
        fz_ser_kids(&w, r, r->first, r->nitems);
    }
    fz_put(&w, "\r\n", 2);
    fz_dump(&d1, r);
    imapk_parser_init(&q, cfg);
    if (imapk_parse_frame(&q, (const uint8_t*)w.p, w.n) != IMAPK_OK)
        fz_die("re-serialised response does not parse");
    fz_dump(&d2, &q.resp);
    if (d1.n != d2.n || memcmp(d1.p, d2.p, d1.n))
        fz_die("re-serialised response parses differently");
    imapk_parser_free(&q);
    imapk_buf_free(&w);
    imapk_buf_free(&d1);
    imapk_buf_free(&d2);
}

typedef struct {
    size_t lens[512];
    size_t nf;
    char term;
} fz_frames_t;

static void fz_stream(const uint8_t* d, size_t n, unsigned split, const imapk_cfg_t* cfg, imapk_buf_t* dump, fz_frames_t* f, int rt)
{
    imapk_parser_t p;
    size_t at = 0, fstart = 0, guard = 0;
    imapk_parser_init(&p, cfg);
    f->nf = 0;
    f->term = 'E';
    while (at < n && guard++ < 4 * n + 8) {
        size_t c = fz_chunk(split, at, n - at), u = 9999999;
        int rc = imapk_feed(&p, d + at, c, &u);
        if (u > c)
            fz_die("feed used past its chunk");
        at += u;
        if (rc == IMAPK_OK) {
            if (p.resp.len != at - fstart)
                fz_die("frame length differs from bytes consumed");
            if (f->nf < 512)
                f->lens[f->nf++] = at - fstart;
            fstart = at;
            fz_dump(dump, &p.resp);
            if (rt)
                fz_roundtrip(&p.resp, cfg);
            continue;
        }
        if (rc == IMAPK_NEED) {
            if (u != c)
                fz_die("NEED without consuming the chunk");
            continue;
        }
        if (p.done) {
            if (f->nf < 512)
                f->lens[f->nf++] = at - fstart;
            f->term = 'P';
        } else
            f->term = 'X';
        fz_putf(dump, "E%llu@%llu\n", (unsigned long long)-rc, (unsigned long long)at);
        if (imapk_feed(&p, d + at, n - at, &u) != rc || u)
            fz_die("error not sticky");
        break;
    }
    if (f->term == 'E' && fstart != n)
        f->term = 'N';
    imapk_parser_free(&p);
}

static int fz_ci(const uint8_t* s, size_t n, const char* w)
{
    size_t i, l = strlen(w);
    if (n < l)
        return 0;
    for (i = 0; i < l; i++)
        if ((s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]) != (uint8_t)w[i])
            return 0;
    return 1;
}

static int fz_kwat(const uint8_t* h, size_t hn, size_t at, const char* w)
{
    size_t l = strlen(w);
    return at + l <= hn && fz_ci(h + at, l, w) && (at + l == hn || h[at + l] == ' ');
}

static int fz_textmode(const uint8_t* s, size_t len)
{
    size_t hn = len < 48 ? len : 48, t;
    if (!hn)
        return 0;
    if (s[0] == '+')
        return 1;
    if (s[0] == '*')
        return hn >= 2 && s[1] == ' '
            && (fz_kwat(s, hn, 2, "OK") || fz_kwat(s, hn, 2, "NO") || fz_kwat(s, hn, 2, "BAD") || fz_kwat(s, hn, 2, "BYE") || fz_kwat(s, hn, 2, "PREAUTH"));
    t = (size_t)((const uint8_t*)memchr(s, ' ', hn) ? (const uint8_t*)memchr(s, ' ', hn) - s : (ptrdiff_t)hn);
    if (t >= hn)
        return 0;
    return fz_kwat(s, hn, t + 1, "OK") || fz_kwat(s, hn, t + 1, "NO") || fz_kwat(s, hn, t + 1, "BAD");
}

static int fz_marker(const uint8_t* s, size_t len, unsigned long long* v, int* l8)
{
    size_t e = len, k, d;
    unsigned long long x = 0;
    if (!e || s[e - 1] != '}')
        return 0;
    e--;
    if (e && s[e - 1] == '+')
        e--;
    for (d = 0; d < e && s[e - 1 - d] >= '0' && s[e - 1 - d] <= '9'; d++)
        ;
    if (d > 20)
        return -1;
    if (!d || d >= e || s[e - 1 - d] != '{')
        return 0;
    for (k = e - d; k < e; k++) {
        if (x > (9223372036854775807ull - (unsigned)(s[k] - '0')) / 10)
            return -1;
        x = x * 10 + (unsigned)(s[k] - '0');
    }
    k = e - d - 1;
    *l8 = k && s[k - 1] == '~';
    if (*l8)
        k--;
    if (!k || (s[k - 1] != ' ' && s[k - 1] != '('))
        return 0;
    *v = x;
    return 1;
}

static void fz_model(const uint8_t* s, size_t n, fz_frames_t* f)
{
    size_t pos = 0;
    f->nf = 0;
    while (pos < n) {
        size_t start = pos;
        int first = 1, tm = 0;
        for (;;) {
            size_t j = pos;
            unsigned long long v;
            int l8 = 0, mk;
            while (j < n && s[j] != '\r') {
                if (s[j] == '\n' || !s[j]) {
                    f->term = 'X';
                    return;
                }
                j++;
            }
            if (j + 1 >= n) {
                f->term = 'N';
                return;
            }
            if (s[j + 1] != '\n') {
                f->term = 'X';
                return;
            }
            if (first) {
                tm = fz_textmode(s + pos, j - pos);
                first = 0;
            }
            mk = tm ? 0 : fz_marker(s + pos, j - pos, &v, &l8);
            if (mk < 0 || (mk && v > IMAPK_LITERAL_MAX_DEFAULT)) {
                f->term = 'X';
                return;
            }
            if (!mk) {
                if (f->nf < 512)
                    f->lens[f->nf++] = j + 2 - start;
                pos = j + 2;
                break;
            }
            pos = j + 2;
            if (v > n - pos) {
                f->term = (!l8 && memchr(s + pos, 0, n - pos)) ? 'X' : 'N';
                return;
            }
            if (!l8 && memchr(s + pos, 0, (size_t)v)) {
                f->term = 'X';
                return;
            }
            pos += (size_t)v;
        }
    }
    f->term = 'E';
}

static void fz_frames_cmp(const fz_frames_t* st, const fz_frames_t* m)
{
    size_t k;
    if (st->term == 'P') {
        if (m->nf < st->nf)
            fz_die("model has fewer frames than a parse error point");
    } else if (st->term != m->term || st->nf != m->nf)
        fz_die("framer differs from the whole-buffer model");
    for (k = 0; k < st->nf; k++)
        if (st->lens[k] != m->lens[k]) {
            fprintf(stderr, "frame %zu stream %zu model %zu (stream %c/%zu model %c/%zu)\n", k, st->lens[k], m->lens[k], st->term, st->nf, m->term, m->nf);
            fz_die("frame boundary differs from the model");
        }
}

static int fz_b64(uint8_t c)
{
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";
    const char* p = c ? strchr(a, c) : NULL;
    return p ? (int)(p - a) : -1;
}

static int fz_u7_model(const uint8_t* s, size_t n, imapk_buf_t* o)
{
    size_t i = 0;
    int last_run = 0;
    while (i < n) {
        size_t e, k, nbits, u;
        uint32_t hi = 0;
        if (s[i] < 0x20 || s[i] > 0x7e)
            return -1;
        if (s[i] != '&') {
            fz_put(o, s + i, 1);
            i++;
            last_run = 0;
            continue;
        }
        if (i + 1 < n && s[i + 1] == '-') {
            fz_put(o, "&", 1);
            i += 2;
            last_run = 0;
            continue;
        }
        for (e = i + 1; e < n && s[e] != '-'; e++)
            if (fz_b64(s[e]) < 0)
                return -1;
        if (e >= n || last_run)
            return -1;
        nbits = (e - i - 1) * 6;
        if (nbits < 16 || nbits % 16 >= 6)
            return -1;
        for (k = nbits - nbits % 16; k < nbits; k++)
            if ((fz_b64(s[i + 1 + k / 6]) >> (5 - k % 6)) & 1)
                return -1;
        for (u = 0; u < nbits / 16; u++) {
            uint32_t un = 0, cp;
            char b[4];
            size_t bl;
            for (k = u * 16; k < u * 16 + 16; k++)
                un = (un << 1) | (uint32_t)((fz_b64(s[i + 1 + k / 6]) >> (5 - k % 6)) & 1);
            if (hi) {
                if (un < 0xDC00 || un > 0xDFFF)
                    return -1;
                cp = 0x10000 + ((hi - 0xD800) << 10) + (un - 0xDC00);
                hi = 0;
            } else if (un >= 0xD800 && un <= 0xDBFF) {
                hi = un;
                continue;
            } else if ((un >= 0xDC00 && un <= 0xDFFF) || !un || (un >= 0x20 && un <= 0x7e))
                return -1;
            else
                cp = un;
            if (cp < 0x80) {
                b[0] = (char)cp;
                bl = 1;
            } else if (cp < 0x800) {
                b[0] = (char)(0xC0 | (cp >> 6));
                b[1] = (char)(0x80 | (cp & 63));
                bl = 2;
            } else if (cp < 0x10000) {
                b[0] = (char)(0xE0 | (cp >> 12));
                b[1] = (char)(0x80 | ((cp >> 6) & 63));
                b[2] = (char)(0x80 | (cp & 63));
                bl = 3;
            } else {
                b[0] = (char)(0xF0 | (cp >> 18));
                b[1] = (char)(0x80 | ((cp >> 12) & 63));
                b[2] = (char)(0x80 | ((cp >> 6) & 63));
                b[3] = (char)(0x80 | (cp & 63));
                bl = 4;
            }
            fz_put(o, b, bl);
        }
        if (hi)
            return -1;
        i = e + 1;
        last_run = 1;
    }
    return 0;
}

static void fz_utf7(const uint8_t* s, size_t n)
{
    imapk_buf_t a, b, c;
    int ra, rb;
    imapk_buf_init(&a, NULL);
    imapk_buf_init(&b, NULL);
    imapk_buf_init(&c, NULL);
    ra = imapk_mutf7_decode(&a, (const char*)s, n);
    rb = fz_u7_model(s, n, &b);
    if ((ra == IMAPK_OK) != (rb == 0))
        fz_die("mutf7 decode accept differs from the model");
    if (ra == IMAPK_OK) {
        if (a.n != b.n || (a.n && memcmp(a.p, b.p, a.n)))
            fz_die("mutf7 decode output differs from the model");
        if (imapk_mutf7_encode(&c, a.p ? a.p : "", a.n) != IMAPK_OK || c.n != n || (n && memcmp(c.p, s, n)))
            fz_die("mutf7 decode then encode is not the identity");
    }
    a.n = b.n = c.n = 0;
    if (imapk_mutf7_encode(&a, (const char*)s, n) == IMAPK_OK) {
        if (imapk_mutf7_decode(&b, a.p ? a.p : "", a.n) != IMAPK_OK || b.n != n || (n && memcmp(b.p, s, n)))
            fz_die("mutf7 encode then decode is not the identity");
        if (imapk_mbox_decode(&c, (const char*)s, n, IMAPK_F_UTF8) != IMAPK_OK)
            fz_die("UTF8=ACCEPT refused valid UTF-8");
    }
    imapk_buf_free(&a);
    imapk_buf_free(&b);
    imapk_buf_free(&c);
}

static int fz_seq_model(const uint8_t* s, size_t n, unsigned fl, imapk_range_t* out, size_t* cnt)
{
    size_t i = 0;
    *cnt = 0;
    if (!n)
        return -1;
    while (i <= n) {
        size_t e = i, c;
        uint32_t v[2] = { 0, 0 };
        int h = 0;
        while (e < n && s[e] != ',')
            e++;
        if (e == i)
            return -1;
        for (c = i; c < e; c++) {
            if (s[c] == ':') {
                if (h++ || c == i || c + 1 == e)
                    return -1;
                continue;
            }
            if (s[c] == '*') {
                if (!(fl & IMAPK_SEQ_STAR) || (c > i && s[c - 1] != ':') || (c + 1 < e && s[c + 1] != ':'))
                    return -1;
                continue;
            }
            if (s[c] < '0' || s[c] > '9' || ((c == i || s[c - 1] == ':') && s[c] == '0'))
                return -1;
            if ((uint64_t)v[h] * 10 + (uint64_t)(s[c] - '0') > 4294967295u)
                return -1;
            v[h] = v[h] * 10 + (uint32_t)(s[c] - '0');
        }
        if (*cnt < 64) {
            out[*cnt].lo = v[0];
            out[*cnt].hi = h ? v[1] : v[0];
        }
        (*cnt)++;
        i = e + 1;
        if (e == n)
            break;
        if (e + 1 == n)
            return -1;
    }
    return 0;
}

static void fz_seq(const uint8_t* s, size_t n, unsigned fl)
{
    imapk_range_t a[64], b[64];
    size_t ca, cb, k;
    int ra = imapk_seqset_parse((const char*)s, n, fl, a, 64, &ca), rb;
    if (ra == IMAPK_SEQ_LAST) {
        if (!(fl & IMAPK_SEQ_DOLLAR) || n != 1 || s[0] != '$')
            fz_die("seqset $ outside its rule");
        return;
    }
    rb = fz_seq_model(s, n, fl, b, &cb);
    if ((ra == IMAPK_OK) != (rb == 0))
        fz_die("seqset accept differs from the model");
    if (ra != IMAPK_OK)
        return;
    if (ca != cb)
        fz_die("seqset range count differs");
    for (k = 0; k < ca && k < 64; k++)
        if (a[k].lo != b[k].lo || a[k].hi != b[k].hi)
            fz_die("seqset range differs");
    if (ca <= 64) {
        uint32_t x;
        for (x = 0; x < 40; x++)
            if (imapk_seqset_has(a, ca, x, 17) != imapk_seqset_has(b, cb, x, 17))
                fz_die("seqset membership differs");
    }
}

static void fz_build(const uint8_t* s, size_t n, unsigned fl)
{
    imapk_cfg_t cfg;
    imapk_cmd_t c;
    imapk_parser_t p;
    imapk_buf_t w, o;
    int rc, kind = fl & 3u;
    size_t k;
    uint32_t v[64], nv = 0;
    imapk_cfg_default(&cfg);
    cfg.flags = (fl >> 2) & (IMAPK_F_UTF8 | IMAPK_F_LITPLUS | IMAPK_F_LITMINUS | IMAPK_F_BINARY);
    imapk_cmd_init(&c, &cfg);
    imapk_cmd_begin(&c, "A0001", "XCMD");
    imapk_cmd_sp(&c);
    rc = kind == 0 ? imapk_cmd_astring(&c, (const char*)s, n) : kind == 1 ? imapk_cmd_string(&c, (const char*)s, n) : kind == 2 ? imapk_cmd_mailbox(&c, (const char*)s, n) : imapk_cmd_flag(&c, (const char*)s, n);
    imapk_cmd_end(&c);
    if (rc == IMAPK_OK && !c.err && !(kind == 3 && memchr(s, '[', n))) {
        size_t a0 = 11, hend = 0;
        for (k = 0; k < c.nsync; k++)
            if (c.sync[k] < 3 || memcmp(c.b.p + c.sync[k] - 3, "}\r\n", 3))
                fz_die("sync point not after a literal header");
        if (c.b.p[a0] == '{' || (c.b.p[a0] == '~' && c.b.p[a0 + 1] == '{')) {
            const char* e = memchr(c.b.p + a0, '}', c.b.n - a0);
            unsigned long long ln = strtoull(c.b.p + a0 + (c.b.p[a0] == '~' ? 2 : 1), NULL, 10);
            if (!e || e[1] != '\r' || e[2] != '\n')
                fz_die("literal header malformed");
            hend = (size_t)(e - c.b.p) + 3;
            if (ln != c.b.n - 2 - hend || memchr(c.b.p, '\r', hend - 2) || memchr(c.b.p, '\n', hend - 1))
                fz_die("literal length or header bytes wrong");
        } else
            for (k = a0; k + 2 < c.b.n; k++)
                if (c.b.p[k] == '\r' || c.b.p[k] == '\n' || !c.b.p[k])
                    fz_die("CR, LF or NUL outside a literal");
        if (c.nsync > 1 || (c.nsync && c.sync[0] != hend))
            fz_die("sync point count or place wrong");
        imapk_buf_init(&w, NULL);
        imapk_buf_init(&o, NULL);
        fz_put(&w, "* X", 3);
        fz_put(&w, c.b.p + 10, c.b.n - 10);
        imapk_parser_init(&p, &cfg);
        if (imapk_parse_frame(&p, (const uint8_t*)w.p, w.n) != IMAPK_OK || p.resp.nitems != 1)
            fz_die("built argument does not parse as one item");
        if (kind == 3) {
            if (p.resp.nodes[p.resp.first].len != n || memcmp(w.p + p.resp.nodes[p.resp.first].off, s, n))
                fz_die("flag changed");
        } else {
            if (imapk_str(&p.resp, p.resp.first, &o) != IMAPK_OK)
                fz_die("built argument has no string value");
            if (kind == 2) {
                imapk_buf_t m;
                imapk_buf_init(&m, NULL);
                if (imapk_mbox_decode(&m, o.p ? o.p : "", o.n, cfg.flags) != IMAPK_OK || m.n != n || (n && memcmp(m.p, s, n)))
                    fz_die("mailbox round trip");
                imapk_buf_free(&m);
            } else if (o.n != n || (n && memcmp(o.p, s, n)))
                fz_die("string round trip");
        }
        imapk_parser_free(&p);
        imapk_buf_free(&w);
        imapk_buf_free(&o);
    } else if (rc == IMAPK_OK && c.err)
        fz_die("ok with a sticky error");
    imapk_cmd_reset(&c);
    for (k = 0; k + 1 < n && nv < 64; k += 2) {
        uint32_t x = (nv ? v[nv - 1] : 0) + 1u + (s[k] % 4 ? 0u : s[k + 1]);
        v[nv++] = x;
    }
    if (nv && imapk_cmd_seqset(&c, v, nv) == IMAPK_OK) {
        imapk_range_t r[64];
        size_t rc2;
        if (imapk_seqset_parse(c.b.p, c.b.n, 0, r, 64, &rc2) != IMAPK_OK)
            fz_die("built seqset does not parse");
        for (k = 0; k < nv; k++)
            if (!imapk_seqset_has(r, rc2 < 64 ? rc2 : 64, v[k], 0))
                fz_die("built seqset lost a member");
        for (k = 1; k < nv; k++)
            if (v[k] > v[k - 1] + 1 && imapk_seqset_has(r, rc2 < 64 ? rc2 : 64, v[k] - 1, 0))
                fz_die("built seqset gained a member");
    }
    imapk_cmd_free(&c);
}

static void fz_date(const uint8_t* s, size_t n)
{
    int64_t u, u2;
    int z, z2;
    imapk_cmd_t c;
    if (n < 26 || imapk_datetime_parse((const char*)s, 26, &u, &z) != IMAPK_OK)
        return;
    imapk_cmd_init(&c, NULL);
    if (imapk_cmd_datetime(&c, u, z) != IMAPK_OK || c.b.n != 28)
        fz_die("datetime does not format");
    if (imapk_datetime_parse(c.b.p + 1, 26, &u2, &z2) != IMAPK_OK || u2 != u || z2 != z)
        fz_die("datetime format/parse round trip");
    if (s[18] != '6' && s[21] == '+' && s[0] != ' ' && memcmp(c.b.p + 1, s, 26))
        fz_die("datetime is not canonical");
    imapk_cmd_free(&c);
}

typedef struct {
    long left;
} fz_oom_t;

static void* fz_oom_realloc(void* ud, void* p, size_t n)
{
    fz_oom_t* o = (fz_oom_t*)ud;
    if (!n) {
        free(p);
        return NULL;
    }
    if (o->left > 0 && !--o->left)
        return NULL;
    return realloc(p, n);
}

static void fz_section(const uint8_t* s, size_t n, unsigned split)
{
    static const char alpha[] = "1.2TtEeXx HEADERheader<>:0";
    struct {
        char spec[16];
        size_t n;
        int64_t origin, count;
        int bin;
    } had[64];
    imapk_cfg_t cfg;
    imapk_buf_t seen;
    fz_oom_t o;
    size_t at = 0, nh = 0, i, k;
    o.left = split & 7u;
    imapk_cfg_default(&cfg);
    cfg.realloc_fn = fz_oom_realloc;
    cfg.ud = &o;
    imapk_buf_init(&seen, &cfg);
    while (at + 4 <= n && nh < 64) {
        size_t len = s[at] & 7u;
        int want = 0, got;
        had[nh].origin = (int64_t)(s[at + 1] % 4u) - 1;
        had[nh].count = (int64_t)(s[at + 2] % 3u) - 1;
        had[nh].bin = s[at + 3] & 1;
        at += 4;
        for (k = 0; k < len && at < n; k++, at++)
            had[nh].spec[k] = alpha[s[at] % (sizeof alpha - 1)];
        had[nh].n = k;
        got = imapk_section_take(&seen, had[nh].spec, k, had[nh].origin, had[nh].count, had[nh].bin);
        if (got == IMAPK_ENOMEM) {
            if (!(split & 7u) || !seen.oom)
                fz_die("section: out of memory without a refused allocation");
            break;
        }
        for (i = 0; i < nh && !want; i++) {
            size_t j;
            int same = had[i].n == had[nh].n && had[i].origin == had[nh].origin;
            for (j = 0; same && j < had[nh].n; j++) {
                char x = had[i].spec[j], y = had[nh].spec[j];
                x = x >= 'a' && x <= 'z' ? (char)(x - 32) : x;
                y = y >= 'a' && y <= 'z' ? (char)(y - 32) : y;
                same = x == y;
            }
            want = same && (had[i].count != had[nh].count || had[i].bin != had[nh].bin);
        }
        if (got != want)
            fz_die("section: collision answer differs from the model");
        if (want)
            break;
        nh++;
    }
    imapk_buf_free(&seen);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    unsigned sel, split;
    if (size < 2 || size > 65536)
        return 0;
    sel = data[0];
    split = data[1];
    data += 2;
    size -= 2;
    switch (sel & 7u) {
    case 0:
    case 1:
    case 2:
    case 3: {
        imapk_cfg_t cfg;
        imapk_buf_t a, b;
        fz_frames_t fa, fb, fm;
        int deflt = (sel & 7u) < 2;
        imapk_cfg_default(&cfg);
        if (!deflt) {
            cfg.line_max = 8u + (sel >> 3) * 4u;
            cfg.literal_max = split & 63u;
            cfg.resp_max = 64u + split * 4u;
            cfg.depth_max = (sel >> 4) & 7u;
            cfg.items_max = 4u + (split & 31u);
        }
        if (sel & 8u)
            cfg.flags |= IMAPK_F_LITNUL;
        imapk_buf_init(&a, NULL);
        imapk_buf_init(&b, NULL);
        fz_stream(data, size, 0, &cfg, &a, &fa, 1);
        fz_stream(data, size, split | 1u, &cfg, &b, &fb, 0);
        if (a.n != b.n || (a.n && memcmp(a.p, b.p, a.n)) || fa.term != fb.term || fa.nf != fb.nf) {
            fprintf(stderr, "whole %c %zu [%.*s]\nsplit %c %zu [%.*s]\n", fa.term, fa.nf, (int)(a.n > 600 ? 600 : a.n), a.p ? a.p : "", fb.term, fb.nf, (int)(b.n > 600 ? 600 : b.n), b.p ? b.p : "");
            fz_die("whole and split feeds differ");
        }
        if (deflt && !(sel & 8u)) {
            fz_model(data, size, &fm);
            fz_frames_cmp(&fa, &fm);
        }
        imapk_buf_free(&a);
        imapk_buf_free(&b);
        break;
    }
    case 4:
        fz_utf7(data, size < 4096 ? size : 4096);
        break;
    case 5:
        fz_seq(data, size < 4096 ? size : 4096, (sel >> 3) & 3u);
        break;
    case 6:
        fz_build(data, size < 8192 ? size : 8192, sel >> 3);
        break;
    default:
        if (sel & 8u)
            fz_section(data, size, split);
        else
            fz_date(data, size);
        break;
    }
    return 0;
}
