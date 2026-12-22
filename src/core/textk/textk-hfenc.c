#include "../unicode-width/unicode-width.h"
#include "textk-hfint.h"

typedef struct {
    uint8_t* p;
    size_t n;
    uint32_t* os;
    uint32_t* oe;
    int own;
} hf_str_t;

static void hf_str_free(hf_str_t* s)
{
    if (s->own) {
        dyn_tk_free(s->p);
    }
    dyn_tk_free(s->os);
    dyn_tk_free(s->oe);
    memset(s, 0, sizeof *s);
}

static int hf_compose(hf_str_t* prev, dyn_tk_nstr_t* op, int want, hf_str_t* out)
{
    out->p = op->p;
    out->n = op->n;
    out->own = 1;
    out->os = NULL;
    out->oe = NULL;
    if (!want) {
        dyn_tk_free(op->ost);
        dyn_tk_free(op->oen);
        return 0;
    }
    if (!prev->os) {
        out->os = op->ost;
        out->oe = op->oen;
        return 0;
    }
    if (!op->ost) {
        out->os = prev->os;
        out->oe = prev->oe;
        prev->os = prev->oe = NULL;
        return 0;
    }
    {
        size_t i;
        uint32_t* a = dyn_tk_malloc((op->n + 1) * 4);
        uint32_t* b = dyn_tk_malloc((op->n + 1) * 4);
        if (!a || !b) {
            dyn_tk_free(a);
            dyn_tk_free(b);
            dyn_tk_free(op->ost);
            dyn_tk_free(op->oen);
            dyn_tk_free(op->p);
            return DYN_TK_E_NOMEM;
        }
        for (i = 0; i < op->n; i++) {
            a[i] = prev->os[op->ost[i]];
            b[i] = prev->oe[op->oen[i] - 1];
        }
        dyn_tk_free(op->ost);
        dyn_tk_free(op->oen);
        out->os = a;
        out->oe = b;
    }
    return 0;
}

static int hf_nz_one(const nz_op_t* op, const hf_str_t* cur, int want, dyn_tk_nstr_t* o)
{
    int rc;
    memset(o, 0, sizeof *o);
    switch (op->kind) {
    case NZ_BERT:
        return dyn_tk_bert_normalize(&op->bert, cur->p, cur->n, want, o);
    case NZ_NF: {
        uint8_t* ob = NULL;
        size_t on = 0;
        rc = dyn_tk_normalize_aligned(op->form, cur->p, cur->n, &ob, &on, want ? &o->ost : NULL, want ? &o->oen : NULL);
        if (rc == 0) {
            o->p = ob;
            o->n = on;
        }
        return rc;
    }
    case NZ_PRE:
        return dyn_tk_pre_normalize(op->pre, cur->p, cur->n, want, o);
    case NZ_STRIP:
        return tk_nz_strip(cur->p, cur->n, op->left, op->right, want, o);
    case NZ_PREPEND:
        return tk_nz_prepend(op->data, op->dlen, cur->p, cur->n, want, o);
    default: {
        tk_rep_t r;
        r.pat = op->data;
        r.plen = op->dlen;
        r.content = op->content;
        r.clen = op->clen;
        r.run_min = op->run_min;
        return tk_nz_replace(&r, cur->p, cur->n, want, o);
    }
    }
}

static int hf_normalize(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, int want, hf_str_t* out)
{
    hf_str_t cur;
    size_t i;
    memset(&cur, 0, sizeof cur);
    cur.p = (uint8_t*)(uintptr_t)s;
    cur.n = n;
    for (i = 0; i < h->nnz; i++) {
        dyn_tk_nstr_t o;
        hf_str_t nx;
        int rc = hf_nz_one(&h->nz[i], &cur, want, &o);
        if (rc == 1)
            continue;
        if (rc < 0)
            goto fail;
        rc = hf_compose(&cur, &o, want, &nx);
        if (rc)
            goto fail;
        if (cur.own)
            dyn_tk_free(cur.p);
        dyn_tk_free(cur.os);
        dyn_tk_free(cur.oe);
        cur = nx;
        continue;
    fail:
        hf_str_free(&cur);
        return rc;
    }
    *out = cur;
    return 0;
}

typedef struct {
    uint32_t* v;
    size_t n;
    size_t cap;
} hf_pcs_t;

static int hf_pcs_reserve(hf_pcs_t* p, size_t cap)
{
    uint32_t* nv;
    if (cap <= p->cap)
        return 0;
    nv = dyn_tk_realloc(p->v, cap * 2 * sizeof *nv);
    if (!nv)
        return DYN_TK_E_NOMEM;
    p->v = nv;
    p->cap = cap;
    return 0;
}

static int hf_pcs_push(hf_pcs_t* p, size_t a, size_t b)
{
    if (a >= b)
        return 0;
    if (p->n == p->cap) {
        size_t nc = p->cap ? p->cap * 2 : 64;
        uint32_t* nv = dyn_tk_realloc(p->v, nc * 2 * sizeof *nv);
        if (!nv)
            return DYN_TK_E_NOMEM;
        p->v = nv;
        p->cap = nc;
    }
    p->v[2 * p->n] = (uint32_t)a;
    p->v[2 * p->n + 1] = (uint32_t)b;
    p->n++;
    return 0;
}

typedef struct {
    size_t a;
    size_t b;
    int m;
} hf_seg_t;

typedef struct {
    hf_seg_t* v;
    size_t n;
    size_t cap;
} hf_segs_t;

static int hf_seg_push(hf_segs_t* s, size_t a, size_t b, int m)
{
    if (a >= b)
        return 0;
    if (s->n && s->v[s->n - 1].m == m && m == 0) {
        s->v[s->n - 1].b = b;
        return 0;
    }
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 32;
        hf_seg_t* nv = dyn_tk_realloc(s->v, nc * sizeof *nv);
        if (!nv)
            return DYN_TK_E_NOMEM;
        s->v = nv;
        s->cap = nc;
    }
    s->v[s->n].a = a;
    s->v[s->n].b = b;
    s->v[s->n].m = m;
    s->n++;
    return 0;
}

static int hf_is_numeric(uint32_t c)
{
    unsigned g = dyn_tk_gc(c);
    return g >= DYN_TK_GC_ND && g <= DYN_TK_GC_NO;
}

static int hf_find_segs(const pt_op_t* op, const uint8_t* s, size_t a, size_t b, hf_segs_t* sg)
{
    size_t pos = a, last = a;
    int rc = 0;
    if (op->kind == PT_DIGITS) {
        while (pos < b) {
            size_t at = pos;
            uint32_t c = dyn_tk_utf8_next(s, b, &pos);
            if (hf_is_numeric(c)) {
                if ((rc = hf_seg_push(sg, last, at, 0)) != 0 || (rc = hf_seg_push(sg, at, pos, 1)) != 0)
                    return rc;
                last = pos;
            }
        }
    } else if (op->spl == SP_STRING) {
        while (pos < b) {
            if (pos + op->dlen <= b && s[pos] == op->data[0] && memcmp(s + pos, op->data, op->dlen) == 0) {
                if ((rc = hf_seg_push(sg, last, pos, 0)) != 0 || (rc = hf_seg_push(sg, pos, pos + op->dlen, 1)) != 0)
                    return rc;
                pos += op->dlen;
                last = pos;
            } else {
                pos++;
            }
        }
    } else {
        int pat = op->spl == SP_GPT2 ? DYN_TK_PAT_GPT2 : op->spl == SP_CL100K ? DYN_TK_PAT_CL100K : DYN_TK_PAT_O200K;
        while (pos < b) {
            size_t e = dyn_tk_split_next(pat, s, b, pos);
            if (e <= pos)
                e = pos + 1;
            if ((rc = hf_seg_push(sg, pos, e, 1)) != 0)
                return rc;
            pos = e;
        }
        last = b;
    }
    if (last < b && (rc = hf_seg_push(sg, last, b, 0)) != 0)
        return rc;
    if (op->invert) {
        size_t i;
        for (i = 0; i < sg->n; i++)
            sg->v[i].m = !sg->v[i].m;
    }
    return 0;
}

static int hf_pcs_extend_last(hf_pcs_t* out, size_t from, size_t b)
{
    if (out->n > from) {
        out->v[2 * (out->n - 1) + 1] = (uint32_t)b;
        return 1;
    }
    return 0;
}

static int hf_behave(int beh, const hf_segs_t* sg, hf_pcs_t* out)
{
    size_t i, from = out->n;
    int rc = 0, prev = 0;
    switch (beh) {
    case SB_REMOVED:
        for (i = 0; i < sg->n && !rc; i++)
            if (!sg->v[i].m)
                rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
        break;
    case SB_ISOLATED:
        for (i = 0; i < sg->n && !rc; i++)
            rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
        break;
    case SB_PREV:
        for (i = 0; i < sg->n && !rc; i++) {
            if (sg->v[i].m && !prev) {
                if (!hf_pcs_extend_last(out, from, sg->v[i].b))
                    rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
            } else {
                rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
            }
            prev = sg->v[i].m;
        }
        break;
    case SB_CONTIG:
        for (i = 0; i < sg->n && !rc; i++) {
            if (sg->v[i].m == prev) {
                if (!hf_pcs_extend_last(out, from, sg->v[i].b))
                    rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
            } else {
                rc = hf_pcs_push(out, sg->v[i].a, sg->v[i].b);
            }
            prev = sg->v[i].m;
        }
        break;
    default: {
        size_t cnt = 0, lo = 0, k;
        hf_seg_t* t = dyn_tk_malloc((sg->n + 1) * sizeof *t);
        if (!t)
            return DYN_TK_E_NOMEM;
        for (i = sg->n; i-- > 0;) {
            if (sg->v[i].m && !prev && cnt) {
                t[cnt - 1].a = sg->v[i].a;
            } else {
                t[cnt++] = sg->v[i];
            }
            prev = sg->v[i].m;
        }
        (void)lo;
        for (k = cnt; k-- > 0 && !rc;)
            rc = hf_pcs_push(out, t[k].a, t[k].b);
        dyn_tk_free(t);
        break;
    }
    }
    return rc;
}

static int hf_split(const pt_op_t* op, const uint8_t* s, hf_pcs_t* in, hf_pcs_t* out)
{
    size_t k;
    for (k = 0; k < in->n; k++) {
        size_t a = in->v[2 * k], b = in->v[2 * k + 1], pos = a;
        int rc = 0;
        if (op->kind == PT_DIGITS || op->kind == PT_SPLIT) {
            hf_segs_t sg;
            memset(&sg, 0, sizeof sg);
            rc = hf_find_segs(op, s, a, b, &sg);
            if (!rc)
                rc = hf_behave(op->kind == PT_DIGITS ? (op->individual ? SB_ISOLATED : SB_CONTIG) : op->behavior, &sg, out);
            dyn_tk_free(sg.v);
            if (rc)
                return rc;
            continue;
        }
        if (op->kind == PT_BERT) {

            size_t ws, we;
            while (dyn_tk_bert_next(s, b, &pos, &ws, &we)) {
                if ((rc = hf_pcs_push(out, ws, we)) != 0)
                    return rc;
            }
        } else if (op->kind == PT_WS) {
            size_t i = a, st = a;
            int inw = 0;
            while (i < b) {
                size_t at = i;
                uint32_t c = dyn_tk_utf8_next(s, b, &i);
                int sp = c == '\t' || c == '\n' || c == '\r' || dyn_tk_is_space(c);
                if (sp && inw) {
                    if ((rc = hf_pcs_push(out, st, at)) != 0)
                        return rc;
                    inw = 0;
                } else if (!sp && !inw) {
                    st = at;
                    inw = 1;
                }
            }
            if (inw && (rc = hf_pcs_push(out, st, b)) != 0)
                return rc;
        } else {
            size_t i = a, st = a;
            while (i < b) {
                size_t at = i;
                uint32_t c = dyn_tk_utf8_next(s, b, &i);
                if (dyn_tk_is_punct(c)) {
                    if ((rc = hf_pcs_push(out, st, at)) != 0 || (rc = hf_pcs_push(out, at, i)) != 0)
                        return rc;
                    st = i;
                }
            }
            if ((rc = hf_pcs_push(out, st, b)) != 0)
                return rc;
        }
    }
    return 0;
}

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
    uint32_t* ms;
    uint32_t* me;
    int want;
    int err;
} hf_mb_t;

static void hf_mb_reserve(hf_mb_t* m, size_t nc)
{
    uint8_t* np;
    if (m->err || nc <= m->cap)
        return;
    np = dyn_tk_realloc(m->p, nc);
    if (!np) {
        m->err = 1;
        return;
    }
    m->p = np;
    if (m->want) {
        uint32_t* ns = dyn_tk_realloc(m->ms, nc * 4);
        uint32_t* ne;
        if (!ns) {
            m->err = 1;
            return;
        }
        m->ms = ns;
        ne = dyn_tk_realloc(m->me, nc * 4);
        if (!ne) {
            m->err = 1;
            return;
        }
        m->me = ne;
    }
    m->cap = nc;
}

static void hf_mb_put(hf_mb_t* m, const uint8_t* b, size_t l, uint32_t rs, uint32_t re)
{
    size_t i;
    if (m->err)
        return;
    if (m->n + l > m->cap)
        hf_mb_reserve(m, m->cap * 2 + l + 64);
    if (m->err)
        return;
    memcpy(m->p + m->n, b, l);
    if (m->want)
        for (i = 0; i < l; i++) {
            m->ms[m->n + i] = rs;
            m->me[m->n + i] = re;
        }
    m->n += l;
}

typedef struct {
    uint8_t* p;
    size_t n;
    uint32_t* ms;
    uint32_t* me;
} hf_buf_t;

static int hf_meta(const pt_op_t* op, hf_buf_t* cur, hf_pcs_t* in, hf_pcs_t* out, int want, int first)
{
    hf_mb_t m;
    size_t k;
    int rc = 0;
    memset(&m, 0, sizeof m);
    m.want = want;
    hf_mb_reserve(&m, cur->n + cur->n / 4 + in->n * op->rlen + 64);
    for (k = 0; k < in->n; k++) {
        size_t a = in->v[2 * k], b = in->v[2 * k + 1], i = a, base = m.n, ci = a;
        int starts = (b - a >= op->rlen && memcmp(cur->p + a, op->repl, op->rlen) == 0) || cur->p[a] == ' ';
        uint32_t fs, fe;
        dyn_tk_utf8_next(cur->p, b, &ci);
        fs = cur->ms ? cur->ms[a] : (uint32_t)a;
        fe = cur->me ? cur->me[ci - 1] : (uint32_t)ci;
        if ((op->scheme == SC_ALWAYS || (op->scheme == SC_FIRST && first && a == 0)) && !starts)
            hf_mb_put(&m, op->repl, op->rlen, fs, fe);
        while (i < b) {
            size_t at = i;
            uint32_t c = dyn_tk_utf8_next(cur->p, b, &i);
            uint32_t rs = cur->ms ? cur->ms[at] : (uint32_t)at, re = cur->me ? cur->me[i - 1] : (uint32_t)i;
            if (c == ' ')
                hf_mb_put(&m, op->repl, op->rlen, rs, re);
            else
                hf_mb_put(&m, cur->p + at, i - at, rs, re);
        }
        if (m.err) {
            rc = DYN_TK_E_NOMEM;
            break;
        }
        if (op->split) {
            size_t j = base, st = base;
            while (j < m.n) {
                if (j > st && j + op->rlen <= m.n && memcmp(m.p + j, op->repl, op->rlen) == 0) {
                    if ((rc = hf_pcs_push(out, st, j)) != 0)
                        goto done;
                    st = j;
                }
                j++;
                while (j < m.n && (m.p[j] & 0xC0u) == 0x80u)
                    j++;
            }
            if ((rc = hf_pcs_push(out, st, m.n)) != 0)
                goto done;
        } else if ((rc = hf_pcs_push(out, base, m.n)) != 0) {
            goto done;
        }
    }
done:
    if (rc) {
        dyn_tk_free(m.p);
        dyn_tk_free(m.ms);
        dyn_tk_free(m.me);
        return rc;
    }
    dyn_tk_free(cur->ms);
    dyn_tk_free(cur->me);
    cur->p = m.p;
    cur->n = m.n;
    cur->ms = m.ms;
    cur->me = m.me;
    return 0;
}

int hf_bl_cp(uint8_t b, uint8_t* out)
{
    uint32_t cp;
    if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174)
        cp = b;
    else if (b <= 32)
        cp = 256u + b;
    else if (b <= 160)
        cp = 256u + 33u + (b - 127u);
    else
        cp = 256u + 67u;
    if (cp < 0x80u) {
        out[0] = (uint8_t)cp;
        return 1;
    }
    out[0] = (uint8_t)(0xC0u | (cp >> 6));
    out[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 2;
}

int hf_bl_byte(uint32_t cp)
{
    if (cp < 256u)
        return (cp >= 33 && cp <= 126) || (cp >= 161 && cp <= 172) || cp >= 174 ? (int)cp : -1;
    if (cp < 256u + 33u)
        return (int)(cp - 256u);
    if (cp < 256u + 67u)
        return (int)(cp - 256u - 33u + 127u);
    if (cp == 256u + 67u)
        return 173;
    return -1;
}

static int hf_bytelevel(const pt_op_t* op, hf_buf_t* cur, hf_pcs_t* in, hf_pcs_t* out, int want)
{
    hf_mb_t m;
    size_t k;
    int rc = 0;
    memset(&m, 0, sizeof m);
    m.want = want;
    hf_mb_reserve(&m, cur->n * 2 + in->n * 2 + 64);
    for (k = 0; k < in->n && !rc; k++) {
        size_t a = in->v[2 * k], b = in->v[2 * k + 1], pos = 0, tn, pre, ci = a;
        const uint8_t* text;
        uint8_t* tmp = NULL;
        uint32_t fs, fe;
        dyn_tk_utf8_next(cur->p, b, &ci);
        fs = cur->ms ? cur->ms[a] : (uint32_t)a;
        fe = cur->me ? cur->me[ci - 1] : (uint32_t)ci;
        pre = op->prefix && cur->p[a] != ' ';
        if (pre) {
            tmp = dyn_tk_malloc(b - a + 2);
            if (!tmp) {
                rc = DYN_TK_E_NOMEM;
                break;
            }
            tmp[0] = ' ';
            memcpy(tmp + 1, cur->p + a, b - a);
            text = tmp;
            tn = b - a + 1;
        } else {
            text = cur->p + a;
            tn = b - a;
        }
        while (pos < tn && !rc) {
            size_t e = op->regex ? dyn_tk_split_next(DYN_TK_PAT_GPT2, text, tn, pos) : tn, base = m.n, i = pos;
            if (e <= pos)
                e = pos + 1;
            if (e > tn)
                e = tn;
            while (i < e) {
                size_t at = i, j = i, q;
                uint32_t rs, re;
                dyn_tk_utf8_next(text, tn, &j);
                if (pre && at == 0) {
                    rs = fs;
                    re = fe;
                } else {
                    size_t sa = a + at - pre, sb = a + j - pre;
                    rs = cur->ms ? cur->ms[sa] : (uint32_t)sa;
                    re = cur->me ? cur->me[sb - 1] : (uint32_t)sb;
                }
                for (q = at; q < j; q++) {
                    uint8_t ob[2];
                    int l = hf_bl_cp(text[q], ob);
                    hf_mb_put(&m, ob, (size_t)l, rs, re);
                }
                i = j;
            }
            if (m.err) {
                rc = DYN_TK_E_NOMEM;
                break;
            }
            rc = hf_pcs_push(out, base, m.n);
            pos = e;
        }
        dyn_tk_free(tmp);
    }
    if (rc || m.err) {
        dyn_tk_free(m.p);
        dyn_tk_free(m.ms);
        dyn_tk_free(m.me);
        return rc ? rc : DYN_TK_E_NOMEM;
    }
    dyn_tk_free(cur->ms);
    dyn_tk_free(cur->me);
    cur->p = m.p;
    cur->n = m.n;
    cur->ms = m.ms;
    cur->me = m.me;
    return 0;
}

static int hf_segment_run(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, size_t base, int want, dyn_tk_ebuf_t* eb, int first)
{
    hf_str_t ns;
    hf_buf_t buf;
    hf_pcs_t a, b;
    size_t i, m0 = eb->n, k;
    int rc;
    int owned_buf = 0;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    rc = hf_normalize(h, s, n, want, &ns);
    if (rc)
        return rc;
    if ((rc = hf_pcs_reserve(&a, ns.n / 4 + 16)) != 0 || (rc = hf_pcs_reserve(&b, ns.n / 4 + 16)) != 0) {
        hf_str_free(&ns);
        dyn_tk_free(a.v);
        dyn_tk_free(b.v);
        return rc;
    }
    buf.p = ns.p;
    buf.n = ns.n;
    buf.ms = NULL;
    buf.me = NULL;
    if ((rc = hf_pcs_push(&a, 0, ns.n)) != 0)
        goto done;
    for (i = 0; i < h->npt; i++) {
        const pt_op_t* op = &h->pt[i];
        b.n = 0;
        if (op->kind == PT_META) {
            uint8_t* old = buf.p;
            int was = owned_buf;
            if ((rc = hf_meta(op, &buf, &a, &b, want, first)) != 0)
                goto done;
            if (was)
                dyn_tk_free(old);
            owned_buf = 1;
        } else if (op->kind == PT_BL) {
            uint8_t* old = buf.p;
            int was = owned_buf;
            if ((rc = hf_bytelevel(op, &buf, &a, &b, want)) != 0)
                goto done;
            if (was)
                dyn_tk_free(old);
            owned_buf = 1;
        } else if ((rc = hf_split(op, buf.p, &a, &b)) != 0) {
            goto done;
        }
        {
            hf_pcs_t t = a;
            a = b;
            b = t;
        }
    }
    for (k = 0; k < a.n; k++) {
        size_t pa = a.v[2 * k], pb = a.v[2 * k + 1];
        if (h->model == M_WP)
            rc = dyn_tk_wp_word(h->wp, buf.p + pa, pb - pa, pa, eb);
        else if (h->model == M_BPE)
            rc = dyn_tk_hbpe_word(h->bpe, buf.p + pa, pb - pa, pa, eb);
        else
            rc = dyn_tk_uni_text(h->uni, buf.p + pa, pb - pa, pa, eb);
        if (rc)
            goto done;
    }
    if (want)
        for (k = m0; k < eb->n; k++) {
            uint32_t st = eb->off[2 * k], en = eb->off[2 * k + 1];
            if (buf.ms) {
                st = buf.ms[st];
                en = buf.me[en - 1];
            }
            if (ns.os) {
                st = ns.os[st];
                en = ns.oe[en - 1];
            } else if (!buf.ms) {
                while (st > 0 && st < n && (s[st] & 0xC0u) == 0x80u)
                    st--;
                while (en < n && (s[en] & 0xC0u) == 0x80u)
                    en++;
            }
            eb->off[2 * k] = (uint32_t)(st + base);
            eb->off[2 * k + 1] = (uint32_t)(en + base);
        }
done:
    if (owned_buf)
        dyn_tk_free(buf.p);
    dyn_tk_free(buf.ms);
    dyn_tk_free(buf.me);
    dyn_tk_free(a.v);
    dyn_tk_free(b.v);
    hf_str_free(&ns);
    return rc;
}

static int hf_ws_text(const uint8_t* s, size_t n)
{
    size_t i = 0;
    if (n == 0)
        return 0;
    while (i < n) {
        uint32_t c = dyn_tk_utf8_next(s, n, &i);
        if (!(c == '\t' || c == '\n' || c == '\r' || c == ' ' || dyn_tk_is_space(c)))
            return 0;
    }
    return 1;
}

void hf_chunk_setup(dyn_tk_hf_t* h)
{
    static const uint8_t cand[] = { ' ', '\n', '\t' };
    size_t i;
    h->chunk = HF_CHUNK;
    h->chunk_mode = CH_NONE;
    h->chunk_flags = 0;
    memset(h->chunk_ok, 0, sizeof h->chunk_ok);
    for (i = 0; i < h->nnz; i++) {
        const nz_op_t* op = &h->nz[i];
        if (op->kind == NZ_PRE)
            h->chunk_flags |= CF_NOPREPEND;
        else if (op->kind == NZ_REPLACE) {
            size_t q;
            if (op->run_min || memchr(op->data, ' ', op->dlen))
                h->chunk_flags |= CF_NOTSPACE;
            for (q = 1; q < op->dlen && !op->run_min; q++)
                if (op->data[q] == ' ' || op->data[q] == '\n' || op->data[q] == '\t')
                    return;
        } else if (op->kind != NZ_BERT && op->kind != NZ_NF) {
            return;
        }
    }
    if (!h->npt)
        return;
    if (h->pt[0].kind == PT_BERT || h->pt[0].kind == PT_WS)
        h->chunk_mode = CH_WS;
    else if (h->pt[0].kind == PT_META && h->pt[0].split)
        h->chunk_mode = CH_SPACE;
    else if (h->pt[0].kind == PT_BL && h->pt[0].regex) {
        h->chunk_mode = CH_NOSPACE;
        h->chunk_flags |= CF_NOTSPACE;
    } else
        return;
    for (i = 0; i < sizeof cand; i++) {
        hf_str_t ns;
        int ok = 0, rc;
        if (h->chunk_mode != CH_WS && cand[i] != ' ')
            continue;
        rc = hf_normalize(h, cand + i, 1, 0, &ns);
        if (rc == 0) {
            ok = h->chunk_mode == CH_WS ? hf_ws_text(ns.p, ns.n) : (ns.n == 1 && ns.p[0] == ' ');
            hf_str_free(&ns);
        } else if (rc == 1) {
            ok = 0;
        }
        h->chunk_ok[cand[i]] = (uint8_t)ok;
    }
}

void dyn_tk_hf_set_chunk(dyn_tk_hf_t* h, size_t n)
{
    h->chunk = n ? n : HF_CHUNK;
}

static size_t hf_chunk_end(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, size_t pos)
{
    size_t i;
    if (!h->chunk_mode || n - pos <= h->chunk)
        return n;
    for (i = pos + h->chunk; i < n; i++)
        if (h->chunk_ok[s[i]] && i > pos) {
            size_t k = i - 1, ci;
            uint32_t c;
            while (k > pos && (s[k] & 0xC0u) == 0x80u)
                k--;
            ci = k;
            c = dyn_tk_utf8_next(s, i, &ci);
            if ((h->chunk_flags & CF_NOTSPACE) && (c == '\t' || c == '\n' || c == '\r' || c == ' ' || dyn_tk_is_space(c)))
                continue;
            if ((h->chunk_flags & CF_NOPREPEND) && (UW_P_GCB(uw_prop(c)) == UW_G_PREPEND || (c == '\r' && s[i] == '\n')))
                continue;
            return i;
        }
    return n;
}

static int hf_segment(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, size_t base, int want, dyn_tk_ebuf_t* eb)
{
    size_t pos = 0;
    int first = 1;
    while (pos < n) {
        size_t e = hf_chunk_end(h, s, n, pos);
        int rc = hf_segment_run(h, s + pos, e - pos, base + pos, want, eb, first);
        if (rc)
            return rc;
        first = 0;
        pos = e;
    }
    return 0;
}

static int hf_is_word(uint32_t c)
{
    unsigned g;
    if (c < 0x80u)
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    if (c == 0x200Cu || c == 0x200Du)
        return 1;
    g = dyn_tk_gc(c);
    return g <= DYN_TK_GC_LO || (g >= DYN_TK_GC_MN && g <= DYN_TK_GC_ME) || g == DYN_TK_GC_ND || g == DYN_TK_GC_NL || g == DYN_TK_GC_PC;
}

static int hf_ends_word(const uint8_t* s, size_t at)
{
    size_t k, i;
    uint32_t c;
    if (at == 0)
        return 0;
    k = at - 1;
    while (k > 0 && (s[k] & 0xC0u) == 0x80u)
        k--;
    i = k;
    c = dyn_tk_utf8_next(s, at, &i);
    return hf_is_word(c);
}

static int hf_starts_word(const uint8_t* s, size_t n, size_t at)
{
    size_t i = at;
    uint32_t c;
    if (at >= n)
        return 0;
    c = dyn_tk_utf8_next(s, n, &i);
    return hf_is_word(c);
}

static int hf_space_at(const uint8_t* s, size_t n, size_t at, size_t* end)
{
    size_t i = at;
    uint32_t c;
    if (at >= n)
        return 0;
    c = dyn_tk_utf8_next(s, n, &i);
    if (c == '\t' || c == '\n' || c == '\r' || dyn_tk_is_space(c)) {
        *end = i;
        return 1;
    }
    return 0;
}

static int hf_split_added(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, hf_pcs_t* segs, uint32_t** seg_tok)
{
    size_t pos = 0, start_off = 0, cap = 0, cnt = 0;
    uint32_t* tk = NULL;
    int rc = 0;
    while (pos < n) {
        uint32_t v = 0, best = TK_NONE;
        size_t k, bend = 0, st, stop;
        if (!h->afirst[s[pos]]) {
            pos++;
            continue;
        }
        for (k = pos; k < n; k++) {
            v = tk_trie_child(h->atrie, v, s[k]);
            if (v == TK_NONE)
                break;
            if (h->atrie->tok[v] != TK_NONE) {
                best = h->atrie->tok[v];
                bend = k + 1;
            }
        }
        if (best == TK_NONE) {
            pos++;
            continue;
        }
        st = pos;
        stop = bend;
        pos = bend;
        {
            const added_t* at = &h->added[best];
            if (at->single) {
                int start_space = st == 0 || !hf_ends_word(s, st);
                int stop_space = stop == n || !hf_starts_word(s, n, stop);
                if (!stop_space || !start_space)
                    continue;
            }
            if (at->lstrip) {
                size_t ns = st;
                while (ns > start_off) {
                    size_t k2 = ns - 1, e2;
                    while (k2 > 0 && (s[k2] & 0xC0u) == 0x80u)
                        k2--;
                    if (!hf_space_at(s, n, k2, &e2) || e2 != ns)
                        break;
                    ns = k2;
                }
                st = ns > start_off ? ns : start_off;
            }
            if (at->rstrip) {
                size_t e2;
                while (hf_space_at(s, n, stop, &e2))
                    stop = e2;
            }
        }
        if (cnt + 2 >= cap) {
            size_t nc = cap ? cap * 2 : 16;
            uint32_t* nt = dyn_tk_realloc(tk, nc * sizeof *nt);
            if (!nt) {
                rc = DYN_TK_E_NOMEM;
                goto fail;
            }
            tk = nt;
            cap = nc;
        }
        if (start_off < st) {
            if ((rc = hf_pcs_push(segs, start_off, st)) != 0)
                goto fail;
            tk[cnt++] = TK_NONE;
        }
        if ((rc = hf_pcs_push(segs, st, stop)) != 0)
            goto fail;
        tk[cnt++] = best;
        start_off = stop;
        if (stop > pos)
            pos = stop;
    }
    if (start_off < n) {
        if (cnt + 1 >= cap) {
            size_t nc = cap ? cap * 2 : 16;
            uint32_t* nt = dyn_tk_realloc(tk, nc * sizeof *nt);
            if (!nt) {
                rc = DYN_TK_E_NOMEM;
                goto fail;
            }
            tk = nt;
            cap = nc;
        }
        if ((rc = hf_pcs_push(segs, start_off, n)) != 0)
            goto fail;
        tk[cnt++] = TK_NONE;
    }
    *seg_tok = tk;
    return 0;
fail:
    dyn_tk_free(tk);
    return rc;
}

void dyn_tk_hfout_free(dyn_tk_hfout_t* o)
{
    dyn_tk_free(o->ids);
    dyn_tk_free(o->off);
    dyn_tk_free(o->spec);
    dyn_tk_free(o->att);
    dyn_tk_free(o->typ);
    dyn_tk_free(o->seq);
    memset(o, 0, sizeof *o);
}

static int hf_eb_reserve(dyn_tk_ebuf_t* b, size_t need)
{
    size_t nc;
    uint32_t* ni;
    if (need <= b->cap)
        return 0;
    nc = b->cap ? b->cap : need;
    while (nc < need)
        nc += nc / 2 + 16;
    ni = dyn_tk_realloc(b->ids, nc * sizeof *ni);
    if (!ni)
        return DYN_TK_E_NOMEM;
    b->ids = ni;
    if (b->want_off) {
        uint32_t* no = dyn_tk_realloc(b->off, nc * 2 * sizeof *no);
        if (!no)
            return DYN_TK_E_NOMEM;
        b->off = no;
    }
    if (b->want_spec) {
        uint8_t* ns = dyn_tk_realloc(b->spec, nc);
        if (!ns)
            return DYN_TK_E_NOMEM;
        b->spec = ns;
    }
    b->cap = nc;
    return 0;
}

static void hf_eb_shrink(dyn_tk_ebuf_t* b)
{
    size_t keep = b->n ? b->n : 1;
    if (b->cap <= 2 * keep + 64)
        return;
    {
        uint32_t* ni = dyn_tk_realloc(b->ids, keep * sizeof *ni);
        if (ni)
            b->ids = ni;
    }
    if (b->want_off) {
        uint32_t* no = dyn_tk_realloc(b->off, keep * 2 * sizeof *no);
        if (no)
            b->off = no;
    }
    if (b->want_spec) {
        uint8_t* ns = dyn_tk_realloc(b->spec, keep);
        if (ns)
            b->spec = ns;
    }
    b->cap = keep;
}

static void hf_eb_shift(dyn_tk_ebuf_t* b, size_t from, size_t to, size_t count)
{
    memmove(b->ids + to, b->ids + from, count * sizeof *b->ids);
    if (b->want_off)
        memmove(b->off + 2 * to, b->off + 2 * from, count * 2 * sizeof *b->off);
    if (b->want_spec)
        memmove(b->spec + to, b->spec + from, count);
}

static int hf_trim_ws(uint32_t c)
{
    return c == 0x120u || c == '\t' || c == '\n' || c == '\r' || c == ' ' || dyn_tk_is_space(c);
}

static void hf_trim_offsets(const dyn_tk_hf_t* h, dyn_tk_ebuf_t* eb, size_t from)
{
    size_t i;
    for (i = from; i < eb->n; i++) {
        const uint8_t* p;
        size_t pn, k = 0, lead = 0, trail = 0, e;
        int sp;
        uint32_t* o = eb->off + 2 * i;
        if (hf_token_text(h, eb->ids[i], &p, &pn, &sp) != 0)
            continue;
        while (k < pn) {
            size_t at = k;
            if (!hf_trim_ws(dyn_tk_utf8_next(p, pn, &k))) {
                k = at;
                break;
            }
            lead++;
        }
        e = pn;
        while (e > 0) {
            size_t q = e - 1, qi;
            while (q > 0 && (p[q] & 0xC0u) == 0x80u)
                q--;
            qi = q;
            if (!hf_trim_ws(dyn_tk_utf8_next(p, e, &qi)))
                break;
            trail++;
            e = q;
        }
        if (lead > 0) {
            int is_first = i == from || o[0] == 0;
            if (is_first && h->bl_prefix && lead == 1)
                lead = 0;
            o[0] = (uint32_t)(o[0] + lead < o[1] ? o[0] + lead : o[1]);
        }
        if (trail > 0 && o[1] >= trail)
            o[1] = (uint32_t)(o[1] - trail > o[0] ? o[1] - trail : o[0]);
    }
}

int hf_encode_seq(const dyn_tk_hf_t* h, const uint8_t* text, size_t n, int want_off, int want_spec, size_t lead, dyn_tk_ebuf_t* eb)
{
    hf_pcs_t segs;
    uint32_t* stok = NULL;
    size_t k, from;
    int rc;
    memset(eb, 0, sizeof *eb);
    memset(&segs, 0, sizeof segs);
    eb->want_off = want_off;
    eb->want_spec = want_spec;
    if (n > 0xFFFFFFF0u)
        return DYN_TK_E_LIMIT;
    if ((rc = hf_eb_reserve(eb, (h->model == M_BPE ? n / 2 : n / 3) + 64 + lead)) != 0)
        goto fail;
    eb->n = lead;
    from = lead;
    if (h->nadded) {
        rc = hf_split_added(h, text, n, &segs, &stok);
        if (rc)
            goto fail;
    } else if (n) {
        if ((rc = hf_pcs_push(&segs, 0, n)) != 0)
            goto fail;
    }
    for (k = 0; k < segs.n; k++) {
        size_t a = segs.v[2 * k], b = segs.v[2 * k + 1];
        if (stok && stok[k] != TK_NONE) {
            const added_t* at2 = &h->added[stok[k]];
            rc = dyn_tk_ebuf_push_sp(eb, at2->id, a, b, at2->special);
        } else {
            rc = hf_segment(h, text + a, b - a, a, want_off, eb);
        }
        if (rc)
            goto fail;
    }
    if (h->bl_trim && want_off)
        hf_trim_offsets(h, eb, from);
    dyn_tk_free(segs.v);
    dyn_tk_free(stok);
    return 0;
fail:
    dyn_tk_ebuf_free(eb);
    dyn_tk_free(segs.v);
    dyn_tk_free(stok);
    return rc;
}

static size_t hf_count_special(const tp_item_t* t, size_t n)
{
    size_t i, c = 0;
    for (i = 0; i < n; i++)
        c += t[i].kind == TP_SPECIAL;
    return c;
}

static void hf_eb_drop_front(dyn_tk_ebuf_t* b, size_t base, size_t drop, size_t keep)
{
    if (drop)
        hf_eb_shift(b, base + drop, base, keep);
    b->n = base + keep;
}

static int hf_trunc_lens(int strategy, int pair, size_t room, size_t* na, size_t* nb)
{
    size_t a = *na, b = *nb, over, shorter, keep;
    if (room == 0) {
        *na = 0;
        *nb = 0;
        return 0;
    }
    if (a + b <= room)
        return 0;
    over = a + b - room;
    if (strategy == TR_LONGEST) {
        if (!pair) {
            *na = room;
            return 0;
        }
        shorter = a < b ? a : b;
        keep = shorter <= room / 2 ? shorter : room / 2;
        *na = a > b ? room - keep : keep;
        *nb = a > b ? keep : room - keep;
        return 0;
    }
    if (strategy == TR_FIRST) {
        if (a <= over)
            return DYN_TK_E_TRUNC;
        *na = a - over;
        return 0;
    }
    if (!pair || b <= over)
        return DYN_TK_E_TRUNC;
    *nb = b - over;
    return 0;
}

int dyn_tk_hf_encode(const dyn_tk_hf_t* h, const uint8_t* text, size_t n, const dyn_tk_hfopt_t* o, dyn_tk_hfout_t* out)
{
    dyn_tk_ebuf_t ea, bb;
    tp_item_t dflt1[1], dflt2[2];
    const tp_item_t* tp;
    size_t ntp, k, nlead = 0, na, nb = 0, tlen, padn = 0, final, pos, nspec;
    uint32_t maxl, padto;
    int rc, want = o->want_off, pair = o->pair, add = o->add_special, left_trunc;
    uint8_t *typ = NULL, *seq = NULL;
    memset(&ea, 0, sizeof ea);
    memset(&bb, 0, sizeof bb);
    memset(out, 0, sizeof *out);
    dflt1[0].kind = TP_A;
    dflt1[0].type = 0;
    dflt1[0].id = 0;
    dflt2[0].kind = TP_A;
    dflt2[0].type = 0;
    dflt2[0].id = 0;
    dflt2[1].kind = TP_B;
    dflt2[1].type = 1;
    dflt2[1].id = 0;
    if (pair && !h->has_pair && (h->ntp1 || h->ntp2))
        return DYN_TK_E_ARG;
    if (pair) {
        tp = h->has_pair ? h->tp2 : dflt2;
        ntp = h->has_pair ? h->ntp2 : 2;
    } else {
        tp = h->ntp1 ? h->tp1 : dflt1;
        ntp = h->ntp1 ? h->ntp1 : 1;
    }
    for (k = 0; k < ntp && tp[k].kind != TP_A; k++)
        nlead += add && tp[k].kind == TP_SPECIAL;
    if ((rc = hf_encode_seq(h, text, n, want, o->want_masks, nlead, &ea)) != 0)
        return rc;
    na = ea.n - nlead;
    if (pair && (rc = hf_encode_seq(h, o->text2, o->n2, want, o->want_masks, 0, &bb)) != 0) {
        dyn_tk_ebuf_free(&ea);
        return rc;
    }
    nb = bb.n;
    nspec = add ? hf_count_special(tp, ntp) : 0;
    maxl = o->no_trunc ? 0 : o->max_len ? o->max_len : h->trunc_max;
    left_trunc = (o->trunc_side_set || o->trunc_left) ? o->trunc_left : h->trunc_left;
    if (maxl) {
        size_t fa = na, fb = nb;
        if ((rc = hf_trunc_lens(h->trunc_strategy, pair, maxl > nspec ? maxl - nspec : 0, &fa, &fb)) != 0)
            goto fail;
        if (fa != na) {
            if (left_trunc)
                hf_eb_drop_front(&ea, nlead, na - fa, fa);
            else
                ea.n = nlead + fa;
            na = fa;
        }
        if (fb != nb) {
            if (left_trunc)
                hf_eb_drop_front(&bb, 0, nb - fb, fb);
            else
                bb.n = fb;
            nb = fb;
        }
    }
    tlen = nspec + na + nb;
    padto = o->pad_to ? o->pad_to : (!o->no_pad && h->has_pad && h->pad_len != DYN_TK_HF_PAD_LONGEST ? h->pad_len : 0);
    final = tlen;
    if (padto && tlen < padto) {
        padn = padto - tlen;
        final = padto;
    }
    if ((rc = hf_eb_reserve(&ea, final + 1)) != 0)
        goto fail;
    if (o->want_types) {
        typ = dyn_tk_malloc(final + 1);
        seq = dyn_tk_malloc(final + 1);
        if (!typ || !seq) {
            rc = DYN_TK_E_NOMEM;
            goto fail;
        }
    }
    pos = 0;
    {
        size_t ai = 0, a_at = nlead;
        int seen_a = 0;
        size_t cursor = nlead + na;
        for (k = 0; k < ntp; k++) {
            if (tp[k].kind == TP_SPECIAL) {
                if (!add)
                    continue;
                if (!seen_a) {
                    ea.ids[ai] = tp[k].id;
                    if (ea.want_off)
                        ea.off[2 * ai] = ea.off[2 * ai + 1] = 0;
                    if (ea.want_spec)
                        ea.spec[ai] = 1;
                    ai++;
                } else {
                    ea.ids[cursor] = tp[k].id;
                    if (ea.want_off)
                        ea.off[2 * cursor] = ea.off[2 * cursor + 1] = 0;
                    if (ea.want_spec)
                        ea.spec[cursor] = 1;
                    cursor++;
                }
                if (typ) {
                    typ[pos] = tp[k].type;
                    seq[pos] = 2;
                }
                pos++;
            } else if (tp[k].kind == TP_A) {
                seen_a = 1;
                if (typ) {
                    memset(typ + pos, tp[k].type, na);
                    memset(seq + pos, 0, na);
                }
                pos += na;
                (void)a_at;
            } else {
                size_t bt = nb;
                if (cursor + bt > ea.cap && (rc = hf_eb_reserve(&ea, cursor + bt + 1)) != 0)
                    goto fail;
                if (bt) {
                    memcpy(ea.ids + cursor, bb.ids, bt * 4);
                    if (ea.want_off)
                        memcpy(ea.off + 2 * cursor, bb.off, bt * 8);
                    if (ea.want_spec)
                        memcpy(ea.spec + cursor, bb.spec, bt);
                }
                cursor += bt;
                if (typ) {
                    uint8_t ty = tp[k].type;
                    if (h->roberta && !add)
                        ty = 1;
                    memset(typ + pos, ty, nb);
                    memset(seq + pos, 1, nb);
                }
                pos += nb;
            }
        }
        ea.n = cursor;
    }
    if (padn) {
        uint32_t pid = h->has_pad ? h->pad_id : 0;
        int pleft = (o->pad_side_set || o->pad_left) ? o->pad_left : h->pad_left;
        size_t base = ea.n;
        if (pleft) {
            hf_eb_shift(&ea, 0, padn, base);
            if (typ) {
                memmove(typ + padn, typ, base);
                memmove(seq + padn, seq, base);
            }
        }
        for (k = 0; k < padn; k++) {
            size_t at = pleft ? k : base + k;
            ea.ids[at] = pid;
            if (ea.want_off)
                ea.off[2 * at] = ea.off[2 * at + 1] = 0;
            if (ea.want_spec)
                ea.spec[at] = 1;
            if (typ) {
                typ[at] = (uint8_t)h->pad_type;
                seq[at] = 2;
            }
        }
        ea.n = final;
        if (o->want_masks) {
            out->att = dyn_tk_malloc(final + 1);
            if (!out->att) {
                rc = DYN_TK_E_NOMEM;
                goto fail;
            }
            memset(out->att, 1, final);
            if (pleft)
                memset(out->att, 0, padn);
            else
                memset(out->att + final - padn, 0, padn);
        }
    } else if (o->want_masks) {
        out->att = dyn_tk_malloc(final + 1);
        if (!out->att) {
            rc = DYN_TK_E_NOMEM;
            goto fail;
        }
        memset(out->att, 1, final);
    }
    hf_eb_shrink(&ea);
    out->ids = ea.ids;
    out->off = ea.off;
    out->spec = ea.spec;
    out->typ = typ;
    out->seq = seq;
    out->n = ea.n;
    out->na = na;
    out->nb = nb;
    if (!out->ids) {
        out->ids = dyn_tk_malloc(4);
        if (!out->ids) {
            rc = DYN_TK_E_NOMEM;
            goto fail;
        }
    }
    dyn_tk_ebuf_free(&bb);
    return 0;
fail:
    dyn_tk_ebuf_free(&ea);
    dyn_tk_ebuf_free(&bb);
    dyn_tk_free(typ);
    dyn_tk_free(seq);
    dyn_tk_free(out->att);
    memset(out, 0, sizeof *out);
    return rc;
}
