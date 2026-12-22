#include "pop3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_POP3)
#include <stdio.h>
#include "core/dyn-hash.h"

static void wipe(void* p, size_t n)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (p && n--)
        *v++ = 0;
}

static void sb_wipe_free(dyn_sb_t* b)
{
    wipe(b->p, b->n);
    dyn_sb_free(b);
}

int pop3p_multi(int kind)
{
    return kind == K_CAPA || kind == K_LIST || kind == K_UIDL || kind == K_RETR || kind == K_TOP || kind == K_LANG || kind == K_RETRS;
}

void pop3p_init(pop3p_t* p, const pop3_cfg_t* cfg)
{
    memset(p, 0, sizeof *p);
    p->cfg = *cfg;
    mailk_line_init(&p->line, cfg->line_max);
    dyn_sb_init(&p->text);
    dyn_sb_init(&p->body);
}

void pop3p_free(pop3p_t* p)
{
    wipe(p->line.buf.p, p->line.buf.n);
    mailk_line_free(&p->line);
    sb_wipe_free(&p->text);
    dyn_sb_free(&p->body);
}

int pop3p_expect(pop3p_t* p, int kind)
{
    if (p->xn >= POP3_XQ)
        return P3_EFULL;
    p->xq[(p->xh + p->xn) % POP3_XQ] = (uint8_t)kind;
    p->xn++;
    return P3_OK;
}

static void pop_x(pop3p_t* p)
{
    p->xh = (p->xh + 1) % POP3_XQ;
    p->xn--;
}

static int status(pop3p_t* p, const char* l, size_t n)
{
    const char* t;
    size_t tn;
    int rk;
    if (n && memchr(l, 0, n))
        return P3_EBAD;
    if (n >= 3 && !memcmp(l, "+OK", 3) && (n == 3 || l[3] == ' ')) {
        rk = RK_OK;
        t = l + (n > 3 ? 4 : 3);
        tn = n > 3 ? n - 4 : 0;
    } else if (n >= 4 && !memcmp(l, "-ERR", 4) && (n == 4 || l[4] == ' ')) {
        rk = RK_ERR;
        t = l + (n > 4 ? 5 : 4);
        tn = n > 4 ? n - 5 : 0;
    } else if (n >= 1 && l[0] == '+' && (n == 1 || l[1] == ' ')) {
        rk = RK_CONT;
        t = l + (n > 1 ? 2 : 1);
        tn = n > 1 ? n - 2 : 0;
    } else
        return P3_EBAD;
    if (!p->xn)
        return P3_EORPHAN;
    p->kind = p->xq[p->xh];
    if (rk == RK_CONT && p->kind != K_AUTH)
        return P3_EBAD;
    p->rk = rk;
    p->text.n = 0;
    dyn_sb_put(&p->text, t, tn);
    if (p->text.oom)
        return P3_ENOMEM;
    if (rk == RK_OK && pop3p_multi(p->kind)) {
        p->in_body = 1;
        mailk_unstuff_init(&p->un, 0, p->cfg.body_max);
        return P3_OK;
    }
    if (rk != RK_CONT)
        pop_x(p);
    return P3_OK;
}

int pop3p_feed(pop3p_t* p, const uint8_t* in, size_t n, size_t* used)
{
    size_t off = 0;
    for (;;) {
        size_t u = 0;
        int rc;
        if (p->in_body) {
            rc = mailk_unstuff_feed(&p->un, &p->body, in + off, n - off, &u);
            off += u;
            *used = off;
            if (p->un.over)
                return P3_ELONG;
            if (rc == MAILK_ENOMEM || p->body.oom)
                return P3_ENOMEM;
            if (rc == MAILK_OK) {
                p->in_body = 0;
                pop_x(p);
                return P3_OK;
            }
            return P3_NEED;
        }
        if (off >= n) {
            *used = off;
            return P3_NEED;
        }
        rc = mailk_line_feed(&p->line, in + off, n - off, &u);
        off += u;
        *used = off;
        if (rc == MAILK_NEED)
            return P3_NEED;
        if (rc == MAILK_ELONG)
            return P3_ELONG;
        if (rc == MAILK_ENOMEM)
            return P3_ENOMEM;
        if (rc != MAILK_OK)
            return P3_EBAD;
        rc = status(p, p->line.buf.p ? p->line.buf.p : "", p->line.buf.n);
        wipe(p->line.buf.p, p->line.buf.n);
        mailk_line_reset(&p->line);
        if (rc != P3_OK)
            return rc;
        if (!p->in_body)
            return P3_OK;
    }
}

pop3_frame_t* pop3_frame_take(pop3p_t* p)
{
    pop3_frame_t* f = (pop3_frame_t*)calloc(1, sizeof *f + p->text.n + 1);
    if (!f)
        return NULL;
    f->kind = p->kind;
    f->rk = p->rk;
    f->text = (char*)(f + 1);
    if (p->text.n)
        memcpy(f->text, p->text.p, p->text.n);
    f->textn = p->text.n;
    wipe(p->text.p, p->text.n);
    p->text.n = 0;
    if (p->rk == RK_OK && pop3p_multi(p->kind)) {
        f->body = p->body;
        dyn_sb_init(&p->body);
    } else
        dyn_sb_init(&f->body);
    return f;
}

int pop3_frame_part(pop3p_t* p, pop3_frame_t** out)
{
    pop3_frame_t* f;
    *out = NULL;
    if (!p->in_body || p->kind != K_RETRS || !p->body.n)
        return P3_OK;
    f = (pop3_frame_t*)calloc(1, sizeof *f + 1);
    if (!f)
        return P3_ENOMEM;
    f->kind = K_RETRS;
    f->rk = RK_OK;
    f->partial = 1;
    f->text = (char*)(f + 1);
    f->body = p->body;
    dyn_sb_init(&p->body);
    *out = f;
    return P3_OK;
}

void pop3_frames_free(pop3_frame_t* f)
{
    while (f) {
        pop3_frame_t* n = f->next;
        if (f->reply) {
            wipe(f->reply, f->replyn);
            free(f->reply);
        }
        dyn_sb_free(&f->body);
        free(f->msg);
        free(f->size);
        free(f->uoff);
        free(f->tok);
        wipe(f + 1, f->textn);
        free(f);
        f = n;
    }
}

int pop3_resp_code(const char* s, size_t n, size_t* len)
{
    size_t i;
    int lvl = 0;
    if (!n || s[0] != '[')
        return 0;
    for (i = 1; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c == ']') {
            if (!lvl)
                return 0;
            *len = i - 1;
            return 1;
        }
        if (c == '/') {
            if (!lvl)
                return 0;
            lvl = 0;
            continue;
        }
        if (c < 0x21 || c > 0x7F)
            return 0;
        lvl++;
    }
    return 0;
}

int pop3_stamp(const char* s, size_t n, size_t* off, size_t* len)
{
    const char* a = (const char*)memchr(s, '<', n);
    size_t i, k, at = 0;
    if (!a)
        return 0;
    i = (size_t)(a - s);
    for (k = i + 1; k < n && s[k] != '>'; k++) {
        uint8_t c = (uint8_t)s[k];
        if (c < 0x21 || c > 0x7E || c == '<')
            return 0;
        if (c == '@')
            at = k;
    }
    if (k >= n || !at || at == i + 1 || at + 1 == k || k - i + 1 > POP3_STAMP_MAX)
        return 0;
    *off = i;
    *len = k - i + 1;
    return 1;
}

static int num(const char* s, size_t n, size_t* i, uint64_t max, uint64_t* out)
{
    uint64_t v = 0;
    size_t k = *i;
    if (k >= n || s[k] < '0' || s[k] > '9')
        return 0;
    while (k < n && s[k] >= '0' && s[k] <= '9') {
        v = v * 10u + (uint64_t)(s[k] - '0');
        if (v > max)
            return 0;
        k++;
    }
    *i = k;
    *out = v;
    return 1;
}

#define NUM_MAX 9007199254740991ull

static int alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

int pop3_lang_range(const char* s, size_t n)
{
    size_t i = 0, k;
    if (n == 1 && s[0] == '*')
        return 1;
    if (n > POP3_LANG_MAX)
        return 0;
    for (;;) {
        for (k = i; k < n && (alpha(s[k]) || (i && s[k] >= '0' && s[k] <= '9')); k++)
            ;
        if (k == i || k - i > 8)
            return 0;
        if (k == n)
            return 1;
        if (s[k] != '-')
            return 0;
        i = k + 1;
    }
}

static size_t lang_tag(const char* s, size_t n)
{
    size_t k = 0;
    while (k < n && (alpha(s[k]) || (s[k] >= '0' && s[k] <= '9') || s[k] == '-'))
        k++;
    return k && (k == n || s[k] == ' ') ? k : 0;
}

static int msg_size(const char* s, size_t n, uint64_t* m, uint64_t* z)
{
    size_t i = 0;
    if (!num(s, n, &i, 0xFFFFFFFFull, m) || !*m || i >= n || s[i] != ' ')
        return 0;
    i++;
    if (!num(s, n, &i, NUM_MAX, z))
        return 0;
    return i == n || s[i] == ' ';
}

static int msg_uid(const char* s, size_t n, uint64_t* m, size_t* uo, size_t* ul)
{
    size_t i = 0, k;
    if (!num(s, n, &i, 0xFFFFFFFFull, m) || !*m || i >= n || s[i] != ' ')
        return 0;
    i++;
    for (k = i; k < n && (uint8_t)s[k] >= 0x21 && (uint8_t)s[k] <= 0x7E; k++)
        ;
    if (k == i || k - i > POP3_UID_MAX || (k < n && s[k] != ' '))
        return 0;
    *uo = i;
    *ul = k - i;
    return 1;
}

static int lines(const char* b, size_t n, size_t max, uint32_t* cnt)
{
    size_t i = 0;
    uint32_t c = 0;
    while (i < n) {
        const char* e = (const char*)memchr(b + i, '\r', n - i);
        size_t k;
        if (!e || (size_t)(e - b) + 1 >= n || e[1] != '\n')
            return 0;
        k = (size_t)(e - b);
        if (k - i > max || memchr(b + i, '\n', k - i) || memchr(b + i, 0, k - i))
            return 0;
        if (c == 0xFFFFFFFFu)
            return 0;
        c++;
        i = k + 2;
    }
    *cnt = c;
    return 1;
}

static const struct {
    const char* n;
    unsigned b;
} mech_names[] = { { "PLAIN", MAILK_MECH_PLAIN }, { "LOGIN", MAILK_MECH_LOGIN }, { "XOAUTH2", MAILK_MECH_XOAUTH2 }, { "OAUTHBEARER", MAILK_MECH_OAUTHBEARER },
    { "SCRAM-SHA-1", MAILK_MECH_SCRAM_SHA1 }, { "SCRAM-SHA-256", MAILK_MECH_SCRAM_SHA256 }, { "SCRAM-SHA-512", MAILK_MECH_SCRAM_SHA512 } };

static int ieq(const char* a, size_t n, const char* b)
{
    size_t i;
    if (strlen(b) != n)
        return 0;
    for (i = 0; i < n; i++) {
        char c = a[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 32);
        if (c != b[i])
            return 0;
    }
    return 1;
}

static int capa(pop3_frame_t* f, size_t max)
{
    char* b = f->body.p;
    size_t n = f->body.n, i = 0, cap = 0;
    uint32_t nl;
    if (!lines(b ? b : "", n, max, &nl))
        return P3_EBAD;
    while (i < n) {
        size_t e = (size_t)((char*)memchr(b + i, '\r', n - i) - b), k = i, t0 = 0, tn = 0;
        int first = 1;
        while (k < e) {
            size_t s0 = k;
            while (k < e && b[k] != ' ')
                k++;
            if (k > s0) {
                size_t q;
                for (q = s0; q < k; q++)
                    if ((uint8_t)b[q] < 0x21 || (uint8_t)b[q] == 0x7F)
                        return P3_EBAD;
                if (first) {
                    for (q = s0; q < k; q++)
                        if (b[q] >= 'a' && b[q] <= 'z')
                            b[q] = (char)(b[q] - 32);
                    t0 = s0;
                    tn = k - s0;
                } else if (ieq(b + t0, tn, "SASL")) {
                    size_t m;
                    for (m = 0; m < countof(mech_names); m++)
                        if (ieq(b + s0, k - s0, mech_names[m].n))
                            f->mechs |= mech_names[m].b;
                } else if (ieq(b + t0, tn, "UTF8") && ieq(b + s0, k - s0, "USER"))
                    f->capfl |= CAP_UTF8USER;
                if (f->ntok + 3 > cap) {
                    size_t nc = cap ? cap * 2 : 48;
                    uint32_t* q2 = (uint32_t*)realloc(f->tok, nc * sizeof *q2);
                    if (!q2)
                        return P3_ENOMEM;
                    f->tok = q2;
                    cap = nc;
                }
                f->tok[f->ntok++] = (uint32_t)s0;
                f->tok[f->ntok++] = (uint32_t)(k - s0);
                f->tok[f->ntok++] = (uint32_t)first;
                first = 0;
            } else if (first)
                return P3_EBAD;
            if (k < e)
                k++;
        }
        if (first)
            return P3_EBAD;
        if (ieq(b + t0, tn, "TOP"))
            f->capfl |= CAP_TOP;
        else if (ieq(b + t0, tn, "UIDL"))
            f->capfl |= CAP_UIDL;
        else if (ieq(b + t0, tn, "USER"))
            f->capfl |= CAP_USER;
        else if (ieq(b + t0, tn, "PIPELINING"))
            f->capfl |= CAP_PIPE;
        else if (ieq(b + t0, tn, "STLS"))
            f->capfl |= CAP_STLS;
        else if (ieq(b + t0, tn, "SASL"))
            f->capfl |= CAP_SASL;
        else if (ieq(b + t0, tn, "RESP-CODES"))
            f->capfl |= CAP_RESPCODES;
        else if (ieq(b + t0, tn, "AUTH-RESP-CODE"))
            f->capfl |= CAP_AUTHRESP;
        else if (ieq(b + t0, tn, "UTF8"))
            f->capfl |= CAP_UTF8;
        else if (ieq(b + t0, tn, "EXPIRE"))
            f->capfl |= CAP_EXPIRE;
        else if (ieq(b + t0, tn, "LOGIN-DELAY"))
            f->capfl |= CAP_LOGINDELAY;
        i = e + 2;
    }
    if (f->tok && f->ntok > 0xFFFFFFu)
        return P3_EBAD;
    return P3_OK;
}

int pop3_listing(pop3_frame_t* f, size_t max)
{
    uint64_t m = 0, z = 0;
    size_t uo = 0, ul = 0, i = 0;
    uint32_t nl = 0, k = 0;
    const char* b;
    if (f->rk != RK_OK)
        return P3_OK;
    switch (f->kind) {
    case K_STAT:
        {
            size_t j = 0;
            if (!num(f->text, f->textn, &j, 0xFFFFFFFFull, &m) || j >= f->textn || f->text[j] != ' ')
                return P3_EBAD;
            j++;
            if (!num(f->text, f->textn, &j, NUM_MAX, &z) || (j < f->textn && f->text[j] != ' '))
                return P3_EBAD;
        }
        f->a = m;
        f->b = z;
        return P3_OK;
    case K_LISTN:
        if (!msg_size(f->text, f->textn, &m, &z))
            return P3_EBAD;
        f->a = m;
        f->b = z;
        return P3_OK;
    case K_UIDLN:
        if (!msg_uid(f->text, f->textn, &m, &uo, &ul))
            return P3_EBAD;
        f->a = m;
        f->b = ((uint64_t)uo << 32) | ul;
        return P3_OK;
    case K_CAPA:
        return capa(f, max);
    case K_LANGN:
        uo = lang_tag(f->text, f->textn);
        if (!uo)
            return P3_EBAD;
        f->a = uo;
        f->b = uo < f->textn ? uo + 1 : uo;
        return P3_OK;
    case K_LANG:
    case K_LIST:
    case K_UIDL:
        break;
    default:
        return P3_OK;
    }
    b = f->body.p ? f->body.p : "";
    if (!lines(b, f->body.n, max, &nl))
        return P3_EBAD;
    if (nl) {
        if (f->kind != K_LANG)
            f->msg = (uint32_t*)malloc((size_t)nl * sizeof *f->msg);
        if (f->kind == K_LIST)
            f->size = (uint64_t*)malloc((size_t)nl * sizeof *f->size);
        else
            f->uoff = (uint32_t*)calloc((size_t)nl, (f->kind == K_LANG ? 4u : 2u) * sizeof *f->uoff);
        if ((f->kind != K_LANG && !f->msg) || (!f->size && !f->uoff))
            return P3_ENOMEM;
    }
    while (i < f->body.n) {
        size_t e = (size_t)((const char*)memchr(b + i, '\r', f->body.n - i) - b);
        if (f->kind == K_LANG) {
            size_t tl = lang_tag(b + i, e - i), d;
            if (!tl)
                return P3_EBAD;
            d = i + tl + (tl < e - i);
            f->uoff[4 * k] = (uint32_t)i;
            f->uoff[4 * k + 1] = (uint32_t)tl;
            f->uoff[4 * k + 2] = (uint32_t)d;
            f->uoff[4 * k + 3] = (uint32_t)(e - d);
            k++;
            i = e + 2;
            continue;
        }
        if (f->kind == K_LIST) {
            if (!msg_size(b + i, e - i, &m, &z))
                return P3_EBAD;
            f->size[k] = z;
        } else {
            if (!msg_uid(b + i, e - i, &m, &uo, &ul) || i + uo > 0xFFFFFFFFu)
                return P3_EBAD;
            f->uoff[2 * k] = (uint32_t)(i + uo);
            f->uoff[2 * k + 1] = (uint32_t)ul;
        }
        f->msg[k++] = (uint32_t)m;
        i = e + 2;
    }
    f->n = k;
    return P3_OK;
}

void pop3_eng_init(pop3_eng_t* e, const pop3_cfg_t* cfg)
{
    pop3_eng_t keep = *e;
    memset(e, 0, sizeof *e);
    e->user = keep.user;
    e->pass = keep.pass;
    e->token = keep.token;
    e->authzid = keep.authzid;
    e->host = keep.host;
    e->port = keep.port;
    e->scram_max = keep.scram_max;
    pop3p_init(&e->p, cfg);
    pop3p_expect(&e->p, K_GREET);
    mailk_scram_init(&e->scram, MAILK_SCRAM_SHA256);
    dyn_sb_init(&e->ir);
}

void pop3_eng_free(pop3_eng_t* e)
{
    pop3p_free(&e->p);
    mailk_scram_free(&e->scram);
    sb_wipe_free(&e->ir);
    wipe(e->stamp, sizeof e->stamp);
}

static int put_reply(pop3_frame_t* f, const char* s, size_t n)
{
    if (f->reply) {
        wipe(f->reply, f->replyn);
        free(f->reply);
        f->reply = NULL;
        f->replyn = 0;
    }
    f->reply = (uint8_t*)malloc(n + 2);
    if (!f->reply)
        return MAILK_ENOMEM;
    if (n)
        memcpy(f->reply, s, n);
    memcpy(f->reply + n, "\r\n", 2);
    f->replyn = n + 2;
    return MAILK_OK;
}

static int reply_b64(pop3_frame_t* f, const uint8_t* p, size_t n)
{
    dyn_sb_t t;
    int rc;
    dyn_sb_init(&t);
    rc = mailk_b64_encode(&t, p, n);
    if (rc == MAILK_OK)
        rc = t.oom ? MAILK_ENOMEM : put_reply(f, t.p ? t.p : "", t.n);
    sb_wipe_free(&t);
    return rc;
}

static int is_scram(int m)
{
    return m == (int)MAILK_MECH_SCRAM_SHA1 || m == (int)MAILK_MECH_SCRAM_SHA256 || m == (int)MAILK_MECH_SCRAM_SHA512;
}

static void sasl_step(pop3_eng_t* e, pop3_frame_t* f)
{
    dyn_sb_t ch, t;
    int rc = MAILK_OK;
    dyn_sb_init(&ch);
    dyn_sb_init(&t);
    f->sasl = 1;
    if (e->ir_pending) {
        e->ir_pending = 0;
        rc = f->textn ? MAILK_EBAD : e->ir.n ? reply_b64(f, (const uint8_t*)e->ir.p, e->ir.n) : put_reply(f, "", 0);
        goto out;
    }
    if (f->textn && mailk_b64_decode(f->text, f->textn, &ch) != MAILK_OK) {
        rc = MAILK_EBAD;
        goto out;
    }
    if (e->mech == (int)MAILK_MECH_LOGIN) {
        const char* v = e->sub == 0 ? e->user : e->sub == 1 ? e->pass : NULL;
        e->sub++;
        rc = v ? reply_b64(f, (const uint8_t*)v, strlen(v)) : MAILK_EBAD;
    } else if (e->mech == (int)MAILK_MECH_XOAUTH2)
        rc = e->sub++ ? MAILK_EBAD : put_reply(f, "", 0);
    else if (e->mech == (int)MAILK_MECH_OAUTHBEARER)
        rc = e->sub++ ? MAILK_EBAD : put_reply(f, "AQ==", 4);
    else if (!is_scram(e->mech))
        rc = MAILK_EBAD;
    else if (e->sub == 0) {
        rc = mailk_scram_client_final(&e->scram, (const uint8_t*)ch.p, ch.n, &t);
        if (rc == MAILK_OK)
            rc = reply_b64(f, (const uint8_t*)t.p, t.n);
        e->sub = 1;
    } else if (e->sub == 1) {
        rc = mailk_scram_client_verify(&e->scram, (const uint8_t*)ch.p, ch.n);
        if (rc == MAILK_OK)
            rc = put_reply(f, "", 0);
        e->sub = rc == MAILK_OK ? 2 : 3;
    } else
        rc = MAILK_EBAD;
out:
    if (rc != MAILK_OK) {
        f->sasl = rc == MAILK_EAUTH ? -2 : -1;
        if (put_reply(f, "*", 1) != MAILK_OK)
            f->sasl = -4;
    }
    sb_wipe_free(&ch);
    sb_wipe_free(&t);
}

static int ascii(const char* s)
{
    for (; *s; s++)
        if ((uint8_t)*s >= 0x80)
            return 0;
    return 1;
}

static int auth_build(pop3_eng_t* e, dyn_sb_t* w, unsigned mech)
{
    dyn_sb_t t, enc;
    const char* name;
    int rc = MAILK_OK, ir = 1;
    dyn_sb_init(&t);
    dyn_sb_init(&enc);
    e->mech = (int)mech;
    e->sub = 0;
    e->ir_pending = 0;
    sb_wipe_free(&e->ir);
    dyn_sb_init(&e->ir);
    if (!e->user)
        return MAILK_EBAD;
    switch (mech) {
    case MAILK_MECH_PLAIN:
        name = "PLAIN";
        rc = e->pass ? mailk_plain_build(&t, e->authzid, e->user, e->pass) : MAILK_EBAD;
        break;
    case MAILK_MECH_LOGIN:
        name = "LOGIN";
        ir = 0;
        rc = e->pass ? MAILK_OK : MAILK_EBAD;
        break;
    case MAILK_MECH_XOAUTH2:
        name = "XOAUTH2";
        rc = e->token ? mailk_xoauth2_build(&t, e->user, e->token) : MAILK_EBAD;
        break;
    case MAILK_MECH_OAUTHBEARER:
        name = "OAUTHBEARER";
        rc = e->token ? mailk_oauthbearer_build(&t, e->authzid ? e->authzid : e->user, e->host, e->port, e->token) : MAILK_EBAD;
        break;
    case MAILK_MECH_SCRAM_SHA1:
    case MAILK_MECH_SCRAM_SHA256:
    case MAILK_MECH_SCRAM_SHA512:
        name = mech == MAILK_MECH_SCRAM_SHA1 ? "SCRAM-SHA-1" : mech == MAILK_MECH_SCRAM_SHA512 ? "SCRAM-SHA-512" : "SCRAM-SHA-256";
        mailk_scram_free(&e->scram);
        mailk_scram_init(&e->scram, mech == MAILK_MECH_SCRAM_SHA1 ? MAILK_SCRAM_SHA1 : mech == MAILK_MECH_SCRAM_SHA512 ? MAILK_SCRAM_SHA512 : MAILK_SCRAM_SHA256);
        if (e->scram_max)
            e->scram.max_iters = e->scram_max;
        rc = e->pass ? mailk_scram_client_first(&e->scram, e->user, e->authzid, e->pass, NULL, &t) : MAILK_EBAD;
        break;
    default:
        return MAILK_EBAD;
    }
    if (rc == MAILK_OK && t.oom)
        rc = MAILK_ENOMEM;
    if (rc == MAILK_OK && ir && t.n) {
        rc = mailk_b64_encode(&enc, (const uint8_t*)t.p, t.n);
        if (rc == MAILK_OK && enc.oom)
            rc = MAILK_ENOMEM;
    }
    if (rc == MAILK_OK) {
        dyn_sb_puts(w, "AUTH ");
        dyn_sb_puts(w, name);
        if (ir && 5 + strlen(name) + 1 + (t.n ? enc.n : 1) + 2 <= POP3_CMD_MAX) {
            dyn_sb_putc(w, ' ');
            if (t.n)
                dyn_sb_put(w, enc.p, enc.n);
            else
                dyn_sb_putc(w, '=');
        } else if (ir) {
            e->ir_pending = 1;
            dyn_sb_put(&e->ir, t.p ? t.p : "", t.n);
            if (e->ir.oom)
                rc = MAILK_ENOMEM;
        }
    }
    sb_wipe_free(&t);
    sb_wipe_free(&enc);
    return rc;
}

static int cred_ok(pop3_eng_t* e, const char* s, int allow_sp)
{
    return s && *s && (allow_sp || !strchr(s, ' ')) && (ascii(s) || (e->capfl & CAP_UTF8USER));
}

void pop3_eng_build(pop3_eng_t* e, pop3_cmd_t* c)
{
    dyn_sb_t w;
    char nb[48];
    int rc = MAILK_OK;
    dyn_sb_init(&w);
    switch (c->kind) {
    case K_CAPA:
        dyn_sb_puts(&w, "CAPA");
        break;
    case K_STLS:
        dyn_sb_puts(&w, "STLS");
        break;
    case K_UTF8:
        dyn_sb_puts(&w, "UTF8");
        break;
    case K_USER:
        if (!cred_ok(e, e->user, 0))
            rc = MAILK_EBAD;
        dyn_sb_puts(&w, "USER ");
        dyn_sb_puts(&w, e->user ? e->user : "");
        break;
    case K_PASS:
        if (!cred_ok(e, e->pass, 1))
            rc = MAILK_EBAD;
        dyn_sb_puts(&w, "PASS ");
        dyn_sb_puts(&w, e->pass ? e->pass : "");
        break;
    case K_APOP: {
        uint8_t d[16];
        dyn_sb_t m;
        int i;
        if (!cred_ok(e, e->user, 0) || !e->pass || !e->stamp[0]) {
            rc = MAILK_EBAD;
            break;
        }
        dyn_sb_init(&m);
        dyn_sb_puts(&m, e->stamp);
        dyn_sb_puts(&m, e->pass);
        if (m.oom) {
            sb_wipe_free(&m);
            rc = MAILK_ENOMEM;
            break;
        }
        dyn_md5((const uint8_t*)m.p, m.n, d);
        sb_wipe_free(&m);
        dyn_sb_puts(&w, "APOP ");
        dyn_sb_puts(&w, e->user);
        dyn_sb_putc(&w, ' ');
        for (i = 0; i < 16; i++) {
            snprintf(nb, sizeof nb, "%02x", d[i]);
            dyn_sb_put(&w, nb, 2);
        }
        wipe(d, sizeof d);
        break;
    }
    case K_AUTH:
        rc = auth_build(e, &w, c->a);
        break;
    case K_STAT:
        dyn_sb_puts(&w, "STAT");
        break;
    case K_LIST:
        dyn_sb_puts(&w, "LIST");
        break;
    case K_UIDL:
        dyn_sb_puts(&w, "UIDL");
        break;
    case K_LISTN:
    case K_UIDLN:
    case K_RETR:
    case K_RETRS:
    case K_DELE:
        snprintf(nb, sizeof nb, "%s %u", c->kind == K_LISTN ? "LIST" : c->kind == K_UIDLN ? "UIDL" : c->kind == K_DELE ? "DELE" : "RETR", (unsigned)c->a);
        dyn_sb_puts(&w, nb);
        break;
    case K_TOP:
        snprintf(nb, sizeof nb, "TOP %u %u", (unsigned)c->a, (unsigned)c->b);
        dyn_sb_puts(&w, nb);
        break;
    case K_NOOP:
        dyn_sb_puts(&w, "NOOP");
        break;
    case K_RSET:
        dyn_sb_puts(&w, "RSET");
        break;
    case K_QUIT:
        dyn_sb_puts(&w, "QUIT");
        break;
    case K_LANG:
        dyn_sb_puts(&w, "LANG");
        break;
    case K_LANGN:
        dyn_sb_puts(&w, "LANG ");
        dyn_sb_puts(&w, c->arg);
        break;
    default:
        rc = MAILK_EBAD;
        break;
    }
    dyn_sb_put(&w, "\r\n", 2);
    if (rc == MAILK_OK && w.oom)
        rc = MAILK_ENOMEM;
    if (rc == MAILK_OK && c->kind != K_AUTH && w.n > POP3_CMD_MAX)
        rc = MAILK_EBAD;
    if (rc == MAILK_OK && memchr(w.p, 0, w.n))
        rc = MAILK_EBAD;
    if (rc == MAILK_OK && pop3p_expect(&e->p, c->kind) != P3_OK)
        rc = MAILK_ENOMEM;
    if (rc != MAILK_OK) {
        c->berr = rc;
        sb_wipe_free(&w);
        return;
    }
    c->wire = (uint8_t*)w.p;
    c->wn = w.n;
    c->built = 1;
}

void pop3_eng_feed(pop3_eng_t* e, pop3_job_t* j)
{
    size_t off = 0;
    while (off < j->n) {
        size_t used = 0;
        int rc = pop3p_feed(&e->p, j->in + off, j->n - off, &used);
        pop3_frame_t* f;
        off += used;
        if (rc == P3_NEED)
            break;
        if (rc != P3_OK) {
            j->rc = rc;
            return;
        }
        f = pop3_frame_take(&e->p);
        if (!f) {
            j->rc = P3_ENOMEM;
            return;
        }
        if (j->ft)
            j->ft->next = f;
        else
            j->fh = f;
        j->ft = f;
        if (f->rk == RK_CONT) {
            sasl_step(e, f);
            continue;
        }
        if (f->kind == K_AUTH) {
            if (f->rk == RK_OK && is_scram(e->mech) && e->sub != 2)
                f->sasl = -3;
            e->ir_pending = 0;
        }
        if (f->kind == K_GREET && f->rk == RK_OK) {
            size_t so = 0, sl = 0;
            if (pop3_stamp(f->text, f->textn, &so, &sl)) {
                memcpy(e->stamp, f->text + so, sl);
                e->stamp[sl] = 0;
            }
        }
        if (f->rk == RK_ERR && pop3_resp_code(f->text, f->textn, &f->rc_len))
            f->rc_off = 1;
        rc = pop3_listing(f, e->p.cfg.line_max);
        if (rc == P3_ENOMEM) {
            j->rc = rc;
            return;
        }
        f->bad = rc != P3_OK;
        if (f->kind == K_STLS && f->rk == RK_OK) {
            j->stopped = 1;
            j->rest = j->n - off;
            return;
        }
    }
    {
        pop3_frame_t* f = NULL;
        if (pop3_frame_part(&e->p, &f) != P3_OK) {
            j->rc = P3_ENOMEM;
            return;
        }
        if (!f)
            return;
        if (j->ft)
            j->ft->next = f;
        else
            j->fh = f;
        j->ft = f;
    }
}
#endif
