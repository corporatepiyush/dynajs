#include "../dyn-imapk.h"
#include "../dyn-mailk.h"
#include "imapk-int.h"

#include <stdlib.h>
#include <string.h>

enum { ST_LINE = 0, ST_CR, ST_LIT };

void* imapk__realloc_default(void* ud, void* p, size_t n)
{
    (void)ud;
    if (!n) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

int imapk__ci(const uint8_t* s, size_t n, const char* w)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t a = s[i], b = (uint8_t)w[i];
        if (!b)
            return 0;
        if (a >= 'a' && a <= 'z')
            a = (uint8_t)(a - 32);
        if (a != b)
            return 0;
    }
    return w[n] == 0;
}

int imapk__utf8_cp(const uint8_t* s, size_t n, uint32_t* cp)
{
    int k = mailk_utf8_len(s, n), i;
    if (k <= 0)
        return 0;
    if (k == 1) {
        *cp = s[0];
        return 1;
    }
    *cp = s[0] & (k == 2 ? 0x1Fu : k == 3 ? 0x0Fu : 0x07u);
    for (i = 1; i < k; i++)
        *cp = (*cp << 6) | (s[i] & 0x3Fu);
    return k;
}

int imapk_atom_char(uint8_t c)
{
    return c > 0x20 && c < 0x7f && !strchr("(){%*\"\\]", c);
}

void imapk_cfg_default(imapk_cfg_t* c)
{
    memset(c, 0, sizeof *c);
    c->line_max = IMAPK_LINE_MAX_DEFAULT;
    c->literal_max = IMAPK_LITERAL_MAX_DEFAULT;
    c->resp_max = IMAPK_RESP_MAX_DEFAULT;
    c->depth_max = IMAPK_DEPTH_MAX_DEFAULT;
    c->items_max = IMAPK_ITEMS_MAX_DEFAULT;
    c->realloc_fn = imapk__realloc_default;
}

void imapk_buf_init(imapk_buf_t* b, const imapk_cfg_t* cfg)
{
    memset(b, 0, sizeof *b);
    b->fn = cfg && cfg->realloc_fn ? cfg->realloc_fn : imapk__realloc_default;
    b->ud = cfg ? cfg->ud : NULL;
}

void imapk_buf_free(imapk_buf_t* b)
{
    if (b->p)
        b->fn(b->ud, b->p, 0);
    b->p = NULL;
    b->n = b->cap = 0;
    b->oom = 0;
}

int imapk_buf_put(imapk_buf_t* b, const void* s, size_t n)
{
    if (b->oom)
        return IMAPK_ENOMEM;
    if (!n)
        return IMAPK_OK;
    if (n > SIZE_MAX / 4 - b->n) {
        b->oom = 1;
        return IMAPK_ENOMEM;
    }
    if (b->n + n > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        void* q;
        while (nc < b->n + n)
            nc *= 2;
        q = b->fn(b->ud, b->p, nc);
        if (!q) {
            b->oom = 1;
            return IMAPK_ENOMEM;
        }
        b->p = q;
        b->cap = nc;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    return IMAPK_OK;
}

void imapk_parser_init(imapk_parser_t* p, const imapk_cfg_t* cfg)
{
    memset(p, 0, sizeof *p);
    if (cfg)
        p->cfg = *cfg;
    else
        imapk_cfg_default(&p->cfg);
    if (!p->cfg.realloc_fn)
        p->cfg.realloc_fn = imapk__realloc_default;
    imapk_buf_init(&p->buf, &p->cfg);
    imapk_parser_reset(p);
}

void imapk_parser_free(imapk_parser_t* p)
{
    imapk_buf_free(&p->buf);
    if (p->nodes)
        p->cfg.realloc_fn(p->cfg.ud, p->nodes, 0);
    p->nodes = NULL;
    p->nn = p->ncap = 0;
}

void imapk_parser_reset(imapk_parser_t* p)
{
    p->st = ST_LINE;
    p->err = p->done = p->lit8 = 0;
    p->textmode = -1;
    p->first = 1;
    p->lit_left = p->total = 0;
    p->linelen = 0;
    p->hn = p->tn = 0;
    p->buf.n = 0;
    p->buf.oom = 0;
    p->nn = 0;
    memset(&p->resp, 0, sizeof p->resp);
}

static int fr_kw(const uint8_t* h, uint32_t hn, uint32_t at, const char* w)
{
    size_t l = strlen(w);
    if (at + l > hn || !imapk__ci(h + at, l, w))
        return 0;
    return at + l == hn || h[at + l] == ' ';
}

static int fr_textmode(const imapk_parser_t* p)
{
    const uint8_t* h = p->head;
    uint32_t hn = p->hn, t;
    if (!hn)
        return 0;
    if (h[0] == '+')
        return 1;
    if (h[0] == '*') {
        if (hn < 2 || h[1] != ' ')
            return 0;
        return fr_kw(h, hn, 2, "OK") || fr_kw(h, hn, 2, "NO") || fr_kw(h, hn, 2, "BAD") || fr_kw(h, hn, 2, "BYE") || fr_kw(h, hn, 2, "PREAUTH");
    }
    for (t = 0; t < hn && h[t] != ' '; t++)
        ;
    if (t >= hn)
        return 0;
    return fr_kw(h, hn, t + 1, "OK") || fr_kw(h, hn, t + 1, "NO") || fr_kw(h, hn, t + 1, "BAD");
}

static int fr_back(const imapk_parser_t* p, uint32_t j)
{
    uint32_t have = p->tn < 32 ? p->tn : 32;
    if (j >= have)
        return -1;
    return p->tail[(p->tn - 1 - j) & 31u];
}

static int fr_literal(imapk_parser_t* p)
{
    uint32_t j = 0, d = 0, k;
    int c;
    uint64_t v = 0;
    if (fr_back(p, j) != '}')
        return 0;
    j++;
    if (fr_back(p, j) == '+')
        j++;
    while ((c = fr_back(p, j)) >= '0' && c <= '9') {
        if (++d > 20)
            return IMAPK_ELONG;
        j++;
    }
    if (!d || c != '{')
        return 0;
    for (k = 0; k < d; k++) {
        unsigned dg = (unsigned)(fr_back(p, j - 1 - k) - '0');
        if (v > (IMAPK_NUM64_MAX - dg) / 10)
            return IMAPK_ELONG;
        v = v * 10 + dg;
    }
    j++;
    p->lit8 = fr_back(p, j) == '~';
    if (p->lit8)
        j++;
    c = fr_back(p, j);
    if (c != ' ' && c != '(')
        return 0;
    if (v > p->cfg.literal_max || v > p->cfg.resp_max - p->total)
        return IMAPK_ELONG;
    p->total += v;
    p->lit_left = v;
    return 1;
}

int imapk_feed(imapk_parser_t* p, const uint8_t* in, size_t n, size_t* used)
{
    size_t i = 0;
    int rc = IMAPK_NEED, zc;
    *used = 0;
    if (p->err)
        return p->err;
    if (p->done)
        imapk_parser_reset(p);
    zc = p->total == 0;
    while (i < n) {
        uint8_t c;
        if (p->st == ST_LIT) {
            size_t k = p->lit_left < (uint64_t)(n - i) ? (size_t)p->lit_left : n - i;
            const uint8_t* z = !p->lit8 && !(p->cfg.flags & IMAPK_F_LITNUL) ? memchr(in + i, 0, k) : NULL;
            if (z) {
                i = (size_t)(z - in);
                rc = IMAPK_EBAD;
                break;
            }
            i += k;
            p->lit_left -= k;
            if (!p->lit_left) {
                p->st = ST_LINE;
                p->linelen = 0;
                p->tn = 0;
            }
            continue;
        }
        c = in[i++];
        if (p->total >= p->cfg.resp_max) {
            rc = IMAPK_ELONG;
            break;
        }
        p->total++;
        if (p->st == ST_CR) {
            int lr;
            if (c != '\n') {
                rc = IMAPK_EBAD;
                break;
            }
            if (p->first) {
                p->textmode = fr_textmode(p);
                p->first = 0;
            }
            lr = p->textmode ? 0 : fr_literal(p);
            if (lr < 0) {
                rc = lr;
                break;
            }
            if (!lr) {
                rc = IMAPK_OK;
                break;
            }
            p->st = p->lit_left ? ST_LIT : ST_LINE;
            p->linelen = 0;
            p->tn = 0;
            continue;
        }
        if (c == '\r') {
            p->st = ST_CR;
            continue;
        }
        if (c == '\n' || c == 0) {
            rc = IMAPK_EBAD;
            break;
        }
        if (++p->linelen > p->cfg.line_max) {
            rc = IMAPK_ELONG;
            break;
        }
        if (p->first && p->hn < sizeof p->head)
            p->head[p->hn++] = c;
        p->tail[p->tn++ & 31u] = c;
    }
    *used = i;
    if (rc == IMAPK_NEED) {
        if (imapk_buf_put(&p->buf, in, i) != IMAPK_OK)
            return p->err = IMAPK_ENOMEM;
        return rc;
    }
    if (rc != IMAPK_OK)
        return p->err = rc;
    p->done = 1;
    if (zc)
        rc = imapk_parse_frame(p, in, i);
    else if (imapk_buf_put(&p->buf, in, i) != IMAPK_OK)
        rc = IMAPK_ENOMEM;
    else
        rc = imapk_parse_frame(p, (const uint8_t*)p->buf.p, p->buf.n);
    if (rc != IMAPK_OK)
        p->err = rc;
    return rc;
}

typedef struct {
    imapk_parser_t* p;
    const uint8_t* b;
    size_t n, i;
} tk_t;

static int tk_node(tk_t* t, uint8_t type, size_t off, size_t len, uint32_t* out)
{
    imapk_parser_t* p = t->p;
    imapk_node_t* nd;
    if (p->nn >= p->cfg.items_max)
        return IMAPK_ELONG;
    if (p->nn == p->ncap) {
        uint32_t nc = p->ncap ? p->ncap * 2 : 32;
        void* q;
        size_t bytes;
        if (nc < p->ncap || __builtin_mul_overflow((size_t)nc, sizeof *nd, &bytes))
            return IMAPK_ENOMEM;
        q = p->cfg.realloc_fn(p->cfg.ud, p->nodes, bytes);
        if (!q)
            return IMAPK_ENOMEM;
        p->nodes = q;
        p->ncap = nc;
    }
    nd = &p->nodes[p->nn];
    memset(nd, 0, sizeof *nd);
    nd->type = type;
    nd->off = off;
    nd->len = len;
    *out = p->nn++;
    nd->end = p->nn;
    return IMAPK_OK;
}

static int tk_sect_name(const uint8_t* s, size_t n)
{
    return imapk__ci(s, n, "BODY") || imapk__ci(s, n, "BODY.PEEK") || imapk__ci(s, n, "BINARY") || imapk__ci(s, n, "BINARY.PEEK")
        || imapk__ci(s, n, "BINARY.SIZE");
}

static int tk_items(tk_t* t, int stop, uint32_t depth, int nolit, uint32_t* count);

static int tk_num(const uint8_t* s, size_t n, uint64_t max, uint64_t* v)
{
    size_t i;
    *v = 0;
    if (!n || n > 20)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned d;
        if (s[i] < '0' || s[i] > '9')
            return 0;
        d = (unsigned)(s[i] - '0');
        if (*v > (max - d) / 10)
            return 0;
        *v = *v * 10 + d;
    }
    return 1;
}

static int tk_quoted(tk_t* t, uint32_t* out)
{
    size_t j = t->i + 1;
    unsigned fl = 0;
    int rc;
    while (j < t->n && t->b[j] != '"') {
        uint8_t c = t->b[j];
        if (c == '\\') {
            if (j + 1 >= t->n || (t->b[j + 1] != '"' && t->b[j + 1] != '\\'))
                return IMAPK_EBAD;
            fl |= IMAPK_N_ESC;
            j += 2;
        } else if (c >= 0x80) {
            int k = mailk_utf8_len(t->b + j, t->n - j);
            if (k <= 1)
                return IMAPK_EBAD;
            fl |= IMAPK_N_UTF8;
            j += (size_t)k;
        } else if (c == 0 || c == '\r' || c == '\n')
            return IMAPK_EBAD;
        else
            j++;
    }
    if (j >= t->n)
        return IMAPK_EBAD;
    if ((rc = tk_node(t, IMAPK_T_QSTR, t->i + 1, j - t->i - 1, out)) != IMAPK_OK)
        return rc;
    t->p->nodes[*out].fl = (uint8_t)fl;
    t->i = j + 1;
    return IMAPK_OK;
}

static int tk_literal(tk_t* t, uint32_t* out)
{
    size_t j = t->i, d;
    int l8 = t->b[j] == '~', rc;
    uint64_t v;
    if (l8)
        j++;
    if (j >= t->n || t->b[j] != '{')
        return IMAPK_EBAD;
    j++;
    for (d = 0; j + d < t->n && t->b[j + d] >= '0' && t->b[j + d] <= '9'; d++)
        ;
    if (!tk_num(t->b + j, d, IMAPK_NUM64_MAX, &v))
        return d > 19 ? IMAPK_ELONG : IMAPK_EBAD;
    j += d;
    if (j < t->n && t->b[j] == '+')
        j++;
    if (j + 2 >= t->n || t->b[j] != '}' || t->b[j + 1] != '\r' || t->b[j + 2] != '\n')
        return IMAPK_EBAD;
    j += 3;
    if (v > t->p->cfg.literal_max)
        return IMAPK_ELONG;
    if (v > t->n - j)
        return IMAPK_EBAD;
    if (!l8 && !(t->p->cfg.flags & IMAPK_F_LITNUL) && memchr(t->b + j, 0, (size_t)v))
        return IMAPK_EBAD;
    if ((rc = tk_node(t, l8 ? IMAPK_T_LIT8 : IMAPK_T_LIT, j, (size_t)v, out)) != IMAPK_OK)
        return rc;
    t->i = j + (size_t)v;
    return IMAPK_OK;
}

static int tk_word(tk_t* t, int stop, uint32_t depth, int nolit, uint32_t* out)
{
    size_t j = t->i, s = t->i;
    unsigned fl = 0;
    uint64_t v;
    int rc;
    imapk_node_t* nd;
    while (j < t->n) {
        uint8_t c = t->b[j];
        if (c <= 0x20 || c >= 0x7f || c == '(' || c == ')' || c == '{' || c == '"' || c == '\\' || (c == ']' && stop == ']'))
            break;
        if (c == '[' && tk_sect_name(t->b + s, j - s))
            break;
        if (c == '[' || c == ']')
            fl |= IMAPK_N_ASTR;
        if (c == '*' || c == '%')
            fl |= IMAPK_N_WILD;
        j++;
    }
    if (j == s)
        return IMAPK_EBAD;
    if (j < t->n && t->b[j] == '[') {
        uint32_t k;
        if (depth >= t->p->cfg.depth_max)
            return IMAPK_ELONG;
        if ((rc = tk_node(t, IMAPK_T_ATOM, s, j - s, out)) != IMAPK_OK)
            return rc;
        t->i = j + 1;
        t->p->nodes[*out].soff = t->i;
        if ((rc = tk_items(t, ']', depth + 1, nolit, &k)) != IMAPK_OK)
            return rc;
        nd = &t->p->nodes[*out];
        nd->fl = IMAPK_N_SECT;
        nd->nkids = k;
        nd->slen = t->i - nd->soff;
        t->i++;
        if (t->i < t->n && t->b[t->i] == '<') {
            size_t e = t->i + 1;
            while (e < t->n && t->b[e] >= '0' && t->b[e] <= '9')
                e++;
            if (e >= t->n || t->b[e] != '>' || !tk_num(t->b + t->i + 1, e - t->i - 1, 4294967295u, &v))
                return IMAPK_EBAD;
            nd->num = v;
            nd->fl |= IMAPK_N_ORIGIN;
            t->i = e + 1;
        }
        nd->end = t->p->nn;
        return IMAPK_OK;
    }
    if (!fl && imapk__ci(t->b + s, j - s, "NIL"))
        rc = tk_node(t, IMAPK_T_NIL, s, j - s, out);
    else if (!fl && j - s <= 19 && tk_num(t->b + s, j - s, IMAPK_NUM64_MAX, &v)) {
        if ((rc = tk_node(t, IMAPK_T_NUM, s, j - s, out)) == IMAPK_OK)
            t->p->nodes[*out].num = v;
    } else if ((rc = tk_node(t, IMAPK_T_ATOM, s, j - s, out)) == IMAPK_OK)
        t->p->nodes[*out].fl = (uint8_t)fl;
    t->i = j;
    return rc;
}

static int tk_item(tk_t* t, int stop, uint32_t depth, int nolit, uint32_t* out)
{
    uint8_t c;
    int rc;
    if (t->i >= t->n)
        return IMAPK_EBAD;
    c = t->b[t->i];
    if (c == '(') {
        uint32_t k;
        size_t s = t->i;
        if (depth >= t->p->cfg.depth_max)
            return IMAPK_ELONG;
        if ((rc = tk_node(t, IMAPK_T_LIST, s, 0, out)) != IMAPK_OK)
            return rc;
        t->i++;
        if ((rc = tk_items(t, ')', depth + 1, nolit, &k)) != IMAPK_OK)
            return rc;
        t->i++;
        t->p->nodes[*out].nkids = k;
        t->p->nodes[*out].len = t->i - s;
        t->p->nodes[*out].end = t->p->nn;
        return IMAPK_OK;
    }
    if (c == '"')
        return tk_quoted(t, out);
    if (c == '{' || (c == '~' && t->i + 1 < t->n && t->b[t->i + 1] == '{'))
        return nolit ? IMAPK_EBAD : tk_literal(t, out);
    if (c == '\\') {
        size_t j = t->i + 1;
        if (j < t->n && t->b[j] == '*')
            j++;
        else
            while (j < t->n && imapk_atom_char(t->b[j]))
                j++;
        if (j == t->i + 1)
            return IMAPK_EBAD;
        rc = tk_node(t, IMAPK_T_FLAG, t->i, j - t->i, out);
        t->i = j;
        return rc;
    }
    return tk_word(t, stop, depth, nolit, out);
}

static int tk_items(tk_t* t, int stop, uint32_t depth, int nolit, uint32_t* count)
{
    uint32_t cnt = 0, idx;
    int prev_list = 0, rc;
    for (;;) {
        int nosp = 0;
        if (stop ? (t->i < t->n && t->b[t->i] == stop) : t->i == t->n)
            break;
        if (t->i >= t->n)
            return IMAPK_EBAD;
        if (cnt) {
            if (t->b[t->i] == ' ')
                t->i++;
            else if (prev_list && t->b[t->i] == '(')
                nosp = 1;
            else
                return IMAPK_EBAD;
        }
        if ((rc = tk_item(t, stop, depth, nolit, &idx)) != IMAPK_OK)
            return rc;
        if (nosp)
            t->p->nodes[idx].fl |= IMAPK_N_NOSP;
        prev_list = t->p->nodes[idx].type == IMAPK_T_LIST;
        cnt++;
    }
    *count = cnt;
    return IMAPK_OK;
}

static int text_ok(const uint8_t* s, size_t n, int code)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c >= 0x80) {
            int k;
            if (code || (k = mailk_utf8_len(s + i, n - i)) <= 1)
                return 0;
            i += (size_t)k;
            continue;
        }
        if (!c || c == '\r' || c == '\n' || (code && c == ']'))
            return 0;
        i++;
    }
    return 1;
}

static const struct {
    const char* name;
    int code;
} code_tab[] = { { "ALERT", IMAPK_C_ALERT }, { "APPENDUID", IMAPK_C_APPENDUID }, { "BADCHARSET", IMAPK_C_BADCHARSET },
    { "CAPABILITY", IMAPK_C_CAPABILITY }, { "CLOSED", IMAPK_C_CLOSED }, { "COPYUID", IMAPK_C_COPYUID },
    { "HIGHESTMODSEQ", IMAPK_C_HIGHESTMODSEQ }, { "MODIFIED", IMAPK_C_MODIFIED }, { "NOMODSEQ", IMAPK_C_NOMODSEQ },
    { "PARSE", IMAPK_C_PARSE }, { "PERMANENTFLAGS", IMAPK_C_PERMANENTFLAGS }, { "READ-ONLY", IMAPK_C_READ_ONLY },
    { "READ-WRITE", IMAPK_C_READ_WRITE }, { "TRYCREATE", IMAPK_C_TRYCREATE }, { "UIDNEXT", IMAPK_C_UIDNEXT },
    { "UIDNOTSTICKY", IMAPK_C_UIDNOTSTICKY }, { "UIDVALIDITY", IMAPK_C_UIDVALIDITY }, { "UNSEEN", IMAPK_C_UNSEEN },
    { "ALREADYEXISTS", IMAPK_C_SIMPLE }, { "AUTHENTICATIONFAILED", IMAPK_C_SIMPLE }, { "AUTHORIZATIONFAILED", IMAPK_C_SIMPLE },
    { "CANNOT", IMAPK_C_SIMPLE }, { "CLIENTBUG", IMAPK_C_SIMPLE }, { "CONTACTADMIN", IMAPK_C_SIMPLE },
    { "CORRUPTION", IMAPK_C_SIMPLE }, { "EXPIRED", IMAPK_C_SIMPLE }, { "EXPUNGEISSUED", IMAPK_C_SIMPLE },
    { "HASCHILDREN", IMAPK_C_SIMPLE }, { "INUSE", IMAPK_C_SIMPLE }, { "LIMIT", IMAPK_C_SIMPLE }, { "NONEXISTENT", IMAPK_C_SIMPLE },
    { "NOPERM", IMAPK_C_SIMPLE }, { "OVERQUOTA", IMAPK_C_SIMPLE }, { "PRIVACYREQUIRED", IMAPK_C_SIMPLE },
    { "SERVERBUG", IMAPK_C_SIMPLE }, { "UNAVAILABLE", IMAPK_C_SIMPLE }, { "UNKNOWN-CTE", IMAPK_C_SIMPLE } };

static int resp_text(tk_t* t)
{
    imapk_resp_t* r = &t->p->resp;
    size_t s;
    if (t->i == t->n)
        return IMAPK_OK;
    if (t->b[t->i] != ' ')
        return IMAPK_EBAD;
    t->i++;
    if (t->i < t->n && t->b[t->i] == '[') {
        size_t k;
        s = ++t->i;
        while (t->i < t->n && imapk_atom_char(t->b[t->i]))
            t->i++;
        if (t->i == s || t->i >= t->n)
            return IMAPK_EBAD;
        r->cname = s;
        r->cnamen = t->i - s;
        r->code = IMAPK_C_OTHER;
        for (k = 0; k < sizeof code_tab / sizeof code_tab[0]; k++)
            if (imapk__ci(t->b + s, r->cnamen, code_tab[k].name))
                r->code = code_tab[k].code;
        if (t->b[t->i] == ' ') {
            s = ++t->i;
            while (t->i < t->n && t->b[t->i] != ']')
                t->i++;
            if (t->i == s || t->i >= t->n || !text_ok(t->b + s, t->i - s, 1))
                return IMAPK_EBAD;
            r->carg = s;
            r->cargn = t->i - s;
        } else if (t->b[t->i] != ']')
            return IMAPK_EBAD;
        t->i++;
        if (t->i < t->n) {
            if (t->b[t->i] != ' ')
                return IMAPK_EBAD;
            t->i++;
        }
    }
    if (!text_ok(t->b + t->i, t->n - t->i, 0))
        return IMAPK_EBAD;
    r->text = t->i;
    r->textn = t->n - t->i;
    t->i = t->n;
    return IMAPK_OK;
}

static int status_of(const uint8_t* s, size_t n, int tagged)
{
    if (imapk__ci(s, n, "OK"))
        return IMAPK_S_OK;
    if (imapk__ci(s, n, "NO"))
        return IMAPK_S_NO;
    if (imapk__ci(s, n, "BAD"))
        return IMAPK_S_BAD;
    if (tagged)
        return 0;
    if (imapk__ci(s, n, "BYE"))
        return IMAPK_S_BYE;
    if (imapk__ci(s, n, "PREAUTH"))
        return IMAPK_S_PREAUTH;
    return 0;
}

static const struct {
    const char* kw;
    int data;
} data_tab[] = { { "CAPABILITY", IMAPK_D_CAPABILITY }, { "FLAGS", IMAPK_D_FLAGS }, { "LIST", IMAPK_D_LIST }, { "LSUB", IMAPK_D_LSUB },
    { "STATUS", IMAPK_D_STATUS }, { "ESEARCH", IMAPK_D_ESEARCH }, { "SEARCH", IMAPK_D_SEARCH }, { "ENABLED", IMAPK_D_ENABLED },
    { "NAMESPACE", IMAPK_D_NAMESPACE }, { "ID", IMAPK_D_ID }, { "VANISHED", IMAPK_D_VANISHED } };

static int resp_body(tk_t* t)
{
    imapk_resp_t* r = &t->p->resp;
    const uint8_t* b = t->b;
    size_t s;
    int rc;
    if (b[0] == '+') {
        r->kind = IMAPK_R_CONT;
        t->i = 1;
        return resp_text(t);
    }
    if (b[0] == '*') {
        r->kind = IMAPK_R_UNTAGGED;
        if (t->n < 3 || b[1] != ' ')
            return IMAPK_EBAD;
        t->i = 2;
        if (b[2] >= '0' && b[2] <= '9') {
            s = 2;
            while (t->i < t->n && b[t->i] >= '0' && b[t->i] <= '9')
                t->i++;
            if (!tk_num(b + s, t->i - s, 4294967295u, &r->num) || t->i >= t->n || b[t->i] != ' ')
                return IMAPK_EBAD;
            t->i++;
        }
        s = t->i;
        while (t->i < t->n && imapk_atom_char(b[t->i]))
            t->i++;
        if (t->i == s)
            return IMAPK_EBAD;
        r->kw = s;
        r->kwn = t->i - s;
        if (s == 2 && (r->status = status_of(b + s, r->kwn, 0)) != 0)
            return resp_text(t);
        r->data = IMAPK_D_OTHER;
        if (s == 2 && (imapk__ci(b + s, r->kwn, "EXISTS") || imapk__ci(b + s, r->kwn, "RECENT") || imapk__ci(b + s, r->kwn, "EXPUNGE") || imapk__ci(b + s, r->kwn, "FETCH")))
            return IMAPK_EBAD;
        if (s == 2) {
            size_t k;
            for (k = 0; k < sizeof data_tab / sizeof data_tab[0]; k++)
                if (imapk__ci(b + s, r->kwn, data_tab[k].kw))
                    r->data = data_tab[k].data;
        } else if (imapk__ci(b + s, r->kwn, "EXISTS"))
            r->data = IMAPK_D_EXISTS;
        else if (imapk__ci(b + s, r->kwn, "RECENT"))
            r->data = IMAPK_D_RECENT;
        else if (imapk__ci(b + s, r->kwn, "EXPUNGE"))
            r->data = IMAPK_D_EXPUNGE;
        else if (imapk__ci(b + s, r->kwn, "FETCH"))
            r->data = IMAPK_D_FETCH;
        if (t->i < t->n) {
            if (b[t->i] != ' ')
                return IMAPK_EBAD;
            t->i++;
            r->first = t->p->nn;
            if ((rc = tk_items(t, 0, 0, 0, &r->nitems)) != IMAPK_OK)
                return rc;
            if (!r->nitems)
                return IMAPK_EBAD;
        }
        return IMAPK_OK;
    }
    r->kind = IMAPK_R_TAGGED;
    while (t->i < t->n && (imapk_atom_char(b[t->i]) || b[t->i] == ']') && b[t->i] != '+')
        t->i++;
    if (!t->i || t->i > 32 || t->i >= t->n || b[t->i] != ' ')
        return IMAPK_EBAD;
    r->tag = 0;
    r->tagn = t->i;
    s = ++t->i;
    while (t->i < t->n && imapk_atom_char(b[t->i]))
        t->i++;
    r->kw = s;
    r->kwn = t->i - s;
    if (!(r->status = status_of(b + s, r->kwn, 1)))
        return IMAPK_EBAD;
    return resp_text(t);
}

int imapk_parse_frame(imapk_parser_t* p, const uint8_t* b, size_t n)
{
    tk_t t;
    int rc;
    p->nn = 0;
    memset(&p->resp, 0, sizeof p->resp);
    if (n < 3 || b[n - 2] != '\r' || b[n - 1] != '\n')
        return IMAPK_EBAD;
    p->resp.base = b;
    p->resp.len = n;
    t.p = p;
    t.b = b;
    t.n = n - 2;
    t.i = 0;
    if ((rc = resp_body(&t)) != IMAPK_OK)
        return rc;
    if (t.i != t.n)
        return IMAPK_EBAD;
    if (p->resp.cargn && p->resp.code != IMAPK_C_OTHER) {
        t.i = p->resp.carg;
        t.n = p->resp.carg + p->resp.cargn;
        p->resp.cfirst = p->nn;
        if ((rc = tk_items(&t, 0, 0, 1, &p->resp.cnitems)) != IMAPK_OK)
            return rc;
    }
    p->resp.nodes = p->nodes;
    p->resp.nnodes = p->nn;
    if ((rc = imapk__check_code(p)) != IMAPK_OK)
        return rc;
    return imapk__check_data(p);
}

uint32_t imapk_kid(const imapk_resp_t* r, uint32_t list, uint32_t k)
{
    uint32_t i = list + 1;
    while (k-- && i < r->nnodes)
        i = r->nodes[i].end;
    return i;
}

int imapk_str(const imapk_resp_t* r, uint32_t node, imapk_buf_t* out)
{
    const imapk_node_t* nd;
    const uint8_t* s;
    size_t i, run = 0;
    if (node >= r->nnodes)
        return IMAPK_EBAD;
    nd = &r->nodes[node];
    if (nd->type == IMAPK_T_LIST || nd->type == IMAPK_T_NIL)
        return IMAPK_EBAD;
    s = r->base + nd->off;
    if (nd->type != IMAPK_T_QSTR || !(nd->fl & IMAPK_N_ESC))
        return imapk_buf_put(out, s, nd->len);
    for (i = 0; i < nd->len; i++)
        if (s[i] == '\\') {
            if (imapk_buf_put(out, s + run, i - run) != IMAPK_OK)
                return IMAPK_ENOMEM;
            run = ++i;
        }
    return imapk_buf_put(out, s + run, nd->len - run);
}
