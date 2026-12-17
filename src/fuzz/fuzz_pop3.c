#include "modules/pop3/pop3-internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_pop3: oracle failed at line %d\n", line);
    abort();
}

#define FZ(c)                \
    do {                     \
        if (!(c))            \
            fz_die(__LINE__); \
    } while (0)

#define NX 40

static const int scripts[4][NX] = {
    { K_GREET, K_PASS, K_STAT, K_LIST, K_RETR, K_DELE, K_QUIT },
    { K_GREET, K_CAPA, K_UIDL, K_NOOP },
    { K_GREET, K_AUTH, K_NOOP },
    { K_GREET, K_RETR, K_RETRS, K_RETRS, K_RETR },
};

static const int pick[] = { K_CAPA, K_STAT, K_LIST, K_LISTN, K_UIDL, K_UIDLN, K_RETR, K_TOP, K_DELE, K_NOOP, K_AUTH, K_QUIT, K_STLS, K_USER, K_LANG, K_LANGN, K_RETRS };

static unsigned plan(unsigned b0, int* xs)
{
    unsigned i, r = b0 * 2654435761u + 12345u;
    if ((b0 & 7u) < 4u) {
        for (i = 0; i < NX && scripts[b0 & 3u][i]; i++)
            xs[i] = scripts[b0 & 3u][i];
        return i;
    }
    xs[0] = K_GREET;
    for (i = 1; i < NX; i++) {
        r = r * 1103515245u + 12345u;
        xs[i] = pick[(r >> 16) % (sizeof pick / sizeof pick[0])];
    }
    return 2u + ((b0 >> 4) & 7u) * 5u;
}

static size_t chunk_of(unsigned split, size_t at, size_t left)
{
    size_t c;
    if (!split)
        return left;
    c = 1 + (split * 31u + at * 7u) % (split & 15u ? split & 15u : 3u);
    return c < left ? c : left;
}

static void rec_core(dyn_sb_t* o, int kind, int rk, const char* t, size_t tn, const char* b, size_t bn)
{
    char h[64];
    snprintf(h, sizeof h, "%d|%d|%zu|", kind, rk, tn);
    dyn_sb_puts(o, h);
    dyn_sb_put(o, t, tn);
    snprintf(h, sizeof h, "|%zu|", bn);
    dyn_sb_puts(o, h);
    dyn_sb_put(o, b, bn);
    dyn_sb_putc(o, ';');
}

static int lang_tag_ok(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!(s[i] == '-' || (s[i] >= '0' && s[i] <= '9') || ((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z')))
            return 0;
    return n > 0;
}

static int lang_list_ok(const char* b, size_t n, size_t max)
{
    size_t i = 0;
    while (i < n) {
        size_t e = i, sp;
        while (e < n && b[e] != '\r')
            e++;
        if (e + 1 >= n || b[e + 1] != '\n' || e - i > max || memchr(b + i, '\n', e - i) || memchr(b + i, 0, e - i))
            return 0;
        for (sp = i; sp < e && b[sp] != ' '; sp++)
            ;
        if (!lang_tag_ok(b + i, sp - i))
            return 0;
        i = e + 2;
    }
    return 1;
}

static void check_listing(const pop3_frame_t* f, size_t lmax)
{
    uint32_t i, crlf = 0;
    size_t k;
    const char* b = f->body.p ? f->body.p : "";
    if (f->rk == RK_OK && f->kind == K_LANG)
        FZ(!f->bad == lang_list_ok(b, f->body.n, lmax));
    if (f->rk == RK_OK && f->kind == K_LANGN) {
        const char* sp = (const char*)memchr(f->text, ' ', f->textn);
        size_t tl = sp ? (size_t)(sp - f->text) : f->textn;
        FZ(!f->bad == lang_tag_ok(f->text, tl));
        if (!f->bad)
            FZ(f->a == tl && f->b == tl + (sp != NULL));
    }
    if (f->bad || f->rk != RK_OK)
        return;
    if (f->kind == K_LANG) {
        for (k = 0; k + 1 < f->body.n; k++)
            crlf += b[k] == '\r' && b[k + 1] == '\n';
        FZ(f->n == crlf && !f->msg);
        for (i = 0, k = 0; i < f->n; i++) {
            const uint32_t* u = f->uoff + 4 * (size_t)i;
            size_t e = k, sp = k, d;
            while (b[e] != '\r')
                e++;
            while (sp < e && b[sp] != ' ')
                sp++;
            d = sp + (sp < e);
            FZ(u[0] == k && u[1] == sp - k && u[2] == d && u[3] == e - d);
            k = e + 2;
        }
    }
    if (f->kind == K_LIST || f->kind == K_UIDL) {
        for (k = 0; k + 1 < f->body.n; k++)
            crlf += b[k] == '\r' && b[k + 1] == '\n';
        FZ(f->n == crlf);
        for (i = 0; i < f->n; i++) {
            FZ(f->msg[i] >= 1);
            if (f->kind == K_UIDL) {
                uint32_t o = f->uoff[2 * i], l = f->uoff[2 * i + 1], q;
                FZ(l >= 1 && l <= POP3_UID_MAX && (size_t)o + l <= f->body.n);
                for (q = 0; q < l; q++)
                    FZ((uint8_t)b[o + q] >= 0x21 && (uint8_t)b[o + q] <= 0x7E);
            } else
                FZ(f->size[i] <= 9007199254740991ull);
        }
    }
    if (f->kind == K_LISTN || f->kind == K_UIDLN)
        FZ(f->a >= 1 && f->a <= 0xFFFFFFFFull);
    if (f->kind == K_UIDLN)
        FZ((f->b & 0xFFFFFFFFu) >= 1 && (f->b & 0xFFFFFFFFu) <= POP3_UID_MAX && (f->b >> 32) + (f->b & 0xFFFFFFFFu) <= f->textn);
    if (f->kind == K_CAPA) {
        FZ(f->ntok % 3 == 0);
        for (i = 0; i < f->ntok; i += 3) {
            FZ(f->tok[i + 1] >= 1 && (size_t)f->tok[i] + f->tok[i + 1] <= f->body.n);
            for (k = 0; k < f->tok[i + 1]; k++)
                FZ(b[f->tok[i] + k] != ' ' && b[f->tok[i] + k] != '\r');
        }
        FZ(!f->ntok || f->tok[2] == 1);
    }
    (void)lmax;
}

static int run(const uint8_t* p, size_t n, const pop3_cfg_t* cfg, const int* xs, unsigned nx, unsigned split, dyn_sb_t* full, dyn_sb_t* core)
{
    pop3p_t ps;
    size_t at = 0, guard = 0;
    int rc = P3_NEED, i;
    dyn_sb_t part;
    dyn_sb_init(&part);
    pop3p_init(&ps, cfg);
    for (i = 0; i < (int)nx; i++)
        FZ(pop3p_expect(&ps, xs[i]) == P3_OK);
    while (at < n && guard++ < 4 * n + 16) {
        size_t c = chunk_of(split, at, n - at), u = 0;
        rc = pop3p_feed(&ps, p + at, c, &u);
        FZ(u <= c);
        at += u;
        if (rc == P3_NEED) {
            pop3_frame_t* pf = NULL;
            FZ(u == c);
            FZ(pop3_frame_part(&ps, &pf) == P3_OK);
            if (pf) {
                FZ(pf->partial && pf->kind == K_RETRS && pf->rk == RK_OK && pf->body.n && ps.body.n == 0);
                dyn_sb_put(&part, pf->body.p, pf->body.n);
                FZ(part.n <= cfg->body_max);
                pop3_frames_free(pf);
            }
            continue;
        }
        if (rc != P3_OK)
            break;
        {
            pop3_frame_t* f = pop3_frame_take(&ps);
            char h[96];
            int lr;
            FZ(f);
            FZ(f->rk == RK_OK || f->rk == RK_ERR || f->rk == RK_CONT);
            FZ(f->rk != RK_CONT || f->kind == K_AUTH);
            FZ(f->body.n == 0 || (f->rk == RK_OK && pop3p_multi(f->kind)));
            FZ(f->body.n <= cfg->body_max);
            FZ(!memchr(f->text, '\r', f->textn) && !memchr(f->text, '\n', f->textn) && (!f->textn || !memchr(f->text, 0, f->textn)));
            FZ(!f->partial);
            if (f->kind == K_RETRS && f->rk == RK_OK) {
                dyn_sb_put(&part, f->body.p, f->body.n);
                dyn_sb_free(&f->body);
                f->body = part;
                dyn_sb_init(&part);
                FZ(f->body.n <= cfg->body_max);
            }
            rec_core(core, f->kind, f->rk, f->text, f->textn, f->body.p ? f->body.p : "", f->body.n);
            lr = pop3_listing(f, cfg->line_max);
            FZ(lr != P3_ENOMEM);
            f->bad = lr != P3_OK;
            check_listing(f, cfg->line_max);
            if (f->rk == RK_ERR) {
                size_t l = 0;
                if (pop3_resp_code(f->text, f->textn, &l))
                    FZ(l >= 1 && l + 2 <= f->textn && f->text[l + 1] == ']');
            }
            if (f->kind == K_GREET) {
                size_t so = 0, sl = 0;
                if (pop3_stamp(f->text, f->textn, &so, &sl))
                    FZ(sl >= 5 && sl <= POP3_STAMP_MAX && so + sl <= f->textn && f->text[so] == '<' && f->text[so + sl - 1] == '>' && memchr(f->text + so, '@', sl));
            }
            rec_core(full, f->kind, f->rk, f->text, f->textn, f->body.p ? f->body.p : "", f->body.n);
            snprintf(h, sizeof h, "%d|%u|%llu|%llu|%u|%x|%x|", f->bad, f->n, (unsigned long long)f->a, (unsigned long long)f->b, f->ntok, f->capfl, f->mechs);
            dyn_sb_puts(full, h);
            if (f->n && !f->bad && f->msg)
                dyn_sb_put(full, (const char*)f->msg, f->n * sizeof *f->msg);
            if (f->n && !f->bad && f->kind == K_LANG)
                dyn_sb_put(full, (const char*)f->uoff, f->n * 4u * sizeof *f->uoff);
            pop3_frames_free(f);
        }
        rc = P3_NEED;
    }
    {
        char h[32];
        snprintf(h, sizeof h, "#%d", rc);
        dyn_sb_puts(full, h);
        dyn_sb_puts(core, h);
    }
    dyn_sb_free(&part);
    pop3p_free(&ps);
    return rc;
}

static int multi(int k)
{
    return k == K_CAPA || k == K_LIST || k == K_UIDL || k == K_RETR || k == K_TOP || k == K_LANG || k == K_RETRS;
}

static void model(const uint8_t* p, size_t n, const pop3_cfg_t* cfg, const int* xs, unsigned nx, dyn_sb_t* core)
{
    size_t pos = 0;
    int xi = 0, rc = P3_NEED;
    dyn_sb_t body;
    char h[32];
    dyn_sb_init(&body);
    while (pos < n) {
        size_t k = pos, ln, tn;
        const char* l = (const char*)p + pos;
        const char* t;
        int rk, kind;
        while (k < n && p[k] != '\r' && p[k] != '\n')
            k++;
        if (k - pos > cfg->line_max) {
            rc = P3_ELONG;
            break;
        }
        if (k == n)
            break;
        if (p[k] == '\n') {
            rc = P3_EBAD;
            break;
        }
        if (k + 1 == n)
            break;
        if (p[k + 1] != '\n') {
            rc = P3_EBAD;
            break;
        }
        ln = k - pos;
        if (ln && memchr(l, 0, ln)) {
            rc = P3_EBAD;
            break;
        }
        if (ln >= 3 && !memcmp(l, "+OK", 3) && (ln == 3 || l[3] == ' '))
            rk = RK_OK, t = l + (ln > 3 ? 4 : 3), tn = ln > 3 ? ln - 4 : 0;
        else if (ln >= 4 && !memcmp(l, "-ERR", 4) && (ln == 4 || l[4] == ' '))
            rk = RK_ERR, t = l + (ln > 4 ? 5 : 4), tn = ln > 4 ? ln - 5 : 0;
        else if (ln >= 1 && l[0] == '+' && (ln == 1 || l[1] == ' '))
            rk = RK_CONT, t = l + (ln > 1 ? 2 : 1), tn = ln > 1 ? ln - 2 : 0;
        else {
            rc = P3_EBAD;
            break;
        }
        if (xi >= (int)nx) {
            rc = P3_EORPHAN;
            break;
        }
        kind = xs[xi];
        if (rk == RK_CONT && kind != K_AUTH) {
            rc = P3_EBAD;
            break;
        }
        pos = k + 2;
        body.n = 0;
        if (rk == RK_OK && multi(kind)) {
            int done = 0, over = 0;
            size_t q = pos;
            for (;;) {
                size_t e;
                if (q < n && p[q] == '.') {
                    if (q + 2 < n + 0 && p[q + 1] == '\r' && p[q + 2] == '\n') {
                        q += 3;
                        done = 1;
                        break;
                    }
                    if (q + 1 >= n || (p[q + 1] == '\r' && q + 2 >= n))
                        break;
                    q++;
                }
                for (e = q; e + 1 < n && !(p[e] == '\r' && p[e + 1] == '\n'); e++)
                    ;
                if (e + 1 >= n) {
                    size_t keep = n - q;
                    if (keep && p[n - 1] == '\r')
                        keep--;
                    dyn_sb_put(&body, (const char*)p + q, keep);
                    q = n;
                    break;
                }
                dyn_sb_put(&body, (const char*)p + q, e + 2 - q);
                q = e + 2;
                if (body.n > cfg->body_max) {
                    over = 1;
                    break;
                }
            }
            if (body.n > cfg->body_max || over) {
                rc = P3_ELONG;
                break;
            }
            if (!done)
                break;
            pos = q;
        }
        rec_core(core, kind, rk, t, tn, body.p ? body.p : "", body.n);
        if (rk != RK_CONT)
            xi++;
    }
    snprintf(h, sizeof h, "#%d", rc);
    dyn_sb_puts(core, h);
    dyn_sb_free(&body);
}

static void roundtrip(const uint8_t* p, size_t n, unsigned split)
{
    dyn_sb_t w, m;
    pop3p_t ps;
    pop3_cfg_t cfg = { 64, (uint64_t)n * 2 + 64 };
    size_t i = 0, at = 0, ls = 0;
    int rc = P3_NEED, got = 0, kind = split & 2u ? K_RETRS : K_RETR;
    dyn_sb_t part;
    dyn_sb_init(&part);
    dyn_sb_init(&w);
    dyn_sb_init(&m);
    dyn_sb_put(&m, (const char*)p, n);
    if (n < 2 || p[n - 2] != '\r' || p[n - 1] != '\n')
        dyn_sb_put(&m, "\r\n", 2);
    dyn_sb_puts(&w, "+OK x\r\n");
    for (i = 0; i < m.n; i++) {
        if (i == ls && m.p[i] == '.')
            dyn_sb_putc(&w, '.');
        dyn_sb_putc(&w, m.p[i]);
        if (i > 0 && m.p[i - 1] == '\r' && m.p[i] == '\n')
            ls = i + 1;
    }
    dyn_sb_puts(&w, ".\r\n+OK\r\n");
    FZ(!w.oom && !m.oom);
    pop3p_init(&ps, &cfg);
    FZ(pop3p_expect(&ps, kind) == P3_OK);
    FZ(pop3p_expect(&ps, K_NOOP) == P3_OK);
    while (at < w.n) {
        size_t c = chunk_of(split, at, w.n - at), u = 0;
        rc = pop3p_feed(&ps, (const uint8_t*)w.p + at, c, &u);
        at += u;
        if (rc == P3_NEED) {
            pop3_frame_t* pf = NULL;
            FZ(pop3_frame_part(&ps, &pf) == P3_OK);
            if (pf) {
                dyn_sb_put(&part, pf->body.p, pf->body.n);
                pop3_frames_free(pf);
            }
            continue;
        }
        FZ(rc == P3_OK);
        {
            pop3_frame_t* f = pop3_frame_take(&ps);
            FZ(f);
            if (got == 0) {
                FZ(f->kind == kind && f->rk == RK_OK);
                dyn_sb_put(&part, f->body.p, f->body.n);
                FZ(part.n == m.n && (!m.n || !memcmp(part.p, m.p, m.n)));
            } else
                FZ(f->kind == K_NOOP && f->rk == RK_OK && f->body.n == 0);
            got++;
            pop3_frames_free(f);
        }
    }
    FZ(got == 2 && ps.xn == 0);
    pop3p_free(&ps);
    dyn_sb_free(&part);
    dyn_sb_free(&w);
    dyn_sb_free(&m);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    int xs[NX];
    unsigned b0, b1, nx;
    pop3_cfg_t cfg;
    dyn_sb_t f1, c1, f2, c2, cm;
    if (size < 2 || size > 65536)
        return 0;
    b0 = data[0];
    b1 = data[1];
    data += 2;
    size -= 2;
    if (b0 & 0x80u) {
        roundtrip(data, size, b1 | 1u);
        return 0;
    }
    nx = plan(b0, xs);
    cfg.line_max = b0 & 8u ? 16u + (b1 & 63u) : 8192u;
    cfg.body_max = b0 & 8u ? 8u + (b1 & 127u) : 1u << 20;
    dyn_sb_init(&f1);
    dyn_sb_init(&c1);
    dyn_sb_init(&f2);
    dyn_sb_init(&c2);
    dyn_sb_init(&cm);
    run(data, size, &cfg, xs, nx, 0, &f1, &c1);
    run(data, size, &cfg, xs, nx, b1 | 1u, &f2, &c2);
    model(data, size, &cfg, xs, nx, &cm);
    FZ(!f1.oom && !f2.oom && !c1.oom && !cm.oom);
    FZ(f1.n == f2.n && !memcmp(f1.p, f2.p, f1.n));
    FZ(c1.n == cm.n && !memcmp(c1.p, cm.p, c1.n));
    dyn_sb_free(&f1);
    dyn_sb_free(&c1);
    dyn_sb_free(&f2);
    dyn_sb_free(&c2);
    dyn_sb_free(&cm);
    return 0;
}
