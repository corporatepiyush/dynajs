#include "pr-int.h"

#define NONE ((size_t)-1)
#define F_DIS 1u
#define F_SEL 2u
#define PAGE_DEFAULT 10

struct pr_list {
    pr_list_cfg_t c;
    uint8_t* b;
    size_t nb, capb;
    uint32_t* off;
    size_t n, capn;
    uint32_t* hl;
    size_t caphl;
    uint8_t* fl;
    size_t capfl;
    uint32_t *cand, *view;
    size_t ncand, capcand, nview, capview;
    int filtered;
    uint8_t* q;
    size_t qn;
    pr_fz_t* fz;
    size_t cur, top, page, nsel;
    uint8_t* out;
    size_t nout, capout;
    uw_opts uo;
};

static void* lmem(const pr_list_t* l, void* p, size_t n)
{
    return pr_mem(&l->c.env, p, n);
}

pr_list_t* pr_list_new(const pr_list_cfg_t* cfg)
{
    pr_list_t* l;
    pr_list_cfg_t z;
    memset(&z, 0, sizeof z);
    if (!cfg)
        cfg = &z;
    l = (pr_list_t*)pr_mem(&cfg->env, NULL, sizeof *l);
    if (!l)
        return NULL;
    memset(l, 0, sizeof *l);
    l->c = *cfg;
    if (l->c.ambiguous != 2)
        l->c.ambiguous = 1;
    l->cur = NONE;
    l->page = PAGE_DEFAULT;
    l->uo = uw_opts_default();
    l->uo.ambiguous = l->c.ambiguous;
    return l;
}

void pr_list_free(pr_list_t* l)
{
    if (!l)
        return;
    pr_fz_free(l->fz);
    (void)lmem(l, l->b, 0);
    (void)lmem(l, l->off, 0);
    (void)lmem(l, l->hl, 0);
    (void)lmem(l, l->fl, 0);
    (void)lmem(l, l->cand, 0);
    (void)lmem(l, l->view, 0);
    (void)lmem(l, l->q, 0);
    (void)lmem(l, l->out, 0);
    (void)lmem(l, l, 0);
}

size_t pr_list_count(const pr_list_t* l)
{
    return l->n;
}

static size_t nview(const pr_list_t* l)
{
    return l->filtered ? l->nview : l->n;
}

static size_t vat(const pr_list_t* l, size_t pos)
{
    return l->filtered ? l->view[pos] : pos;
}

static int enabled(const pr_list_t* l, size_t pos)
{
    return !(l->fl[vat(l, pos)] & F_DIS);
}

static size_t first_enabled(const pr_list_t* l)
{
    size_t p, nv = nview(l);
    for (p = 0; p < nv; p++)
        if (enabled(l, p))
            return p;
    return NONE;
}

static size_t san(uint8_t* d, const uint8_t* s, size_t n)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c >= 0x20 && c < 0x7f) {
            d[o++] = c;
            i++;
        } else if (c < 0x80) {
            d[o++] = ' ';
            i++;
        } else {
            size_t k;
            uint32_t cp = uw_decode(s + i, n - i, &k);
            if (cp >= 0x80 && cp <= 0x9f) {
                d[o++] = ' ';
            } else if (cp == 0xFFFD && !(k == 3 && s[i] == 0xEF && s[i + 1] == 0xBF && s[i + 2] == 0xBD)) {
                d[o++] = 0xEF;
                d[o++] = 0xBF;
                d[o++] = 0xBD;
            } else {
                memcpy(d + o, s + i, k);
                o += k;
            }
            i += k;
        }
    }
    return o;
}

static void reset_query(pr_list_t* l)
{
    pr_fz_free(l->fz);
    l->fz = NULL;
    l->qn = 0;
    l->filtered = 0;
    l->nview = l->ncand = 0;
    l->top = 0;
    l->cur = first_enabled(l);
}

int pr_list_reserve(pr_list_t* l, size_t items, size_t bytes)
{
    int e;
    if (items > PR_LIST_MAX_ITEMS || bytes > PR_LIST_MAX_BYTES)
        return PR_E_BIG;
    if ((e = pr_grow(&l->c.env, (void**)&l->b, &l->capb, bytes + 1, 1)) != 0)
        return e;
    if ((e = pr_grow(&l->c.env, (void**)&l->off, &l->capn, items + 2, sizeof *l->off)) != 0)
        return e;
    return pr_grow(&l->c.env, (void**)&l->fl, &l->capfl, items + 1, 1);
}

int pr_list_add(pr_list_t* l, const uint8_t* label, size_t nl, const uint8_t* hint, size_t nh, int disabled)
{
    size_t need, at;
    void* p;
    int e;
    if (nl > PR_LIST_MAX_LABEL || nh > PR_LIST_MAX_LABEL || l->n >= PR_LIST_MAX_ITEMS)
        return PR_E_BIG;
    need = l->nb + 3 * (nl + nh) + 1;
    if (l->nb + nl + nh > PR_LIST_MAX_BYTES || need > (size_t)UINT32_MAX)
        return PR_E_BIG;
    if ((e = pr_grow(&l->c.env, (void**)&l->b, &l->capb, need, 1)) != 0)
        return e;
    if ((e = pr_grow(&l->c.env, (void**)&l->off, &l->capn, l->n + 2, sizeof *l->off)) != 0)
        return e;
    if ((e = pr_grow(&l->c.env, (void**)&l->fl, &l->capfl, l->n + 1, 1)) != 0)
        return e;
    if (nh && !l->hl) {
        p = lmem(l, NULL, l->capn * sizeof *l->hl);
        if (!p)
            return PR_E_NOMEM;
        memset(p, 0, l->capn * sizeof *l->hl);
        l->hl = (uint32_t*)p;
        l->caphl = l->capn;
    }
    if (l->hl && l->caphl < l->capn) {
        p = lmem(l, l->hl, l->capn * sizeof *l->hl);
        if (!p)
            return PR_E_NOMEM;
        memset((uint32_t*)p + l->caphl, 0, (l->capn - l->caphl) * sizeof *l->hl);
        l->hl = (uint32_t*)p;
        l->caphl = l->capn;
    }
    if (l->filtered)
        reset_query(l);
    at = l->n;
    if (!at)
        l->off[0] = 0;
    {
        size_t a = san(l->b + l->nb, label, nl);
        size_t h = nh ? san(l->b + l->nb + a, hint, nh) : 0;
        l->nb += a + h;
        if (l->hl)
            l->hl[at] = (uint32_t)h;
    }
    l->off[at + 1] = (uint32_t)l->nb;
    l->fl[at] = disabled ? F_DIS : 0;
    l->n++;
    if (l->cur == NONE && !disabled)
        l->cur = at;
    return 0;
}

const uint8_t* pr_list_item(const pr_list_t* l, size_t idx, size_t* nl, const uint8_t** hint, size_t* nh)
{
    size_t h;
    if (idx >= l->n) {
        *nl = 0;
        if (hint)
            *hint = NULL;
        if (nh)
            *nh = 0;
        return NULL;
    }
    h = l->hl ? l->hl[idx] : 0;
    *nl = (size_t)(l->off[idx + 1] - l->off[idx]) - h;
    if (hint)
        *hint = l->b + l->off[idx] + *nl;
    if (nh)
        *nh = h;
    return l->b + l->off[idx];
}

size_t pr_list_matches(const pr_list_t* l)
{
    return nview(l);
}

static void radix(uint32_t* v, uint32_t* k, uint32_t* tv, uint32_t* tk, size_t m)
{
    uint32_t *sv = v, *sk = k, *dv = tv, *dk = tk;
    int pass;
    size_t i;
    for (pass = 0; pass < 4; pass++) {
        size_t cnt[256];
        int sh = 8 * pass, skip = 0;
        uint32_t* t;
        memset(cnt, 0, sizeof cnt);
        for (i = 0; i < m; i++)
            cnt[(sk[i] >> sh) & 255u]++;
        for (i = 0; i < 256; i++)
            if (cnt[i] == m)
                skip = 1;
        if (skip)
            continue;
        {
            size_t sum = 0;
            for (i = 0; i < 256; i++) {
                size_t c = cnt[i];
                cnt[i] = sum;
                sum += c;
            }
        }
        for (i = 0; i < m; i++) {
            size_t d = cnt[(sk[i] >> sh) & 255u]++;
            dv[d] = sv[i];
            dk[d] = sk[i];
        }
        t = sv;
        sv = dv;
        dv = t;
        t = sk;
        sk = dk;
        dk = t;
    }
    if (sv != v)
        memcpy(v, sv, m * sizeof *v);
}

long pr_list_set_query(pr_list_t* l, const uint8_t* q, size_t n)
{
    pr_fz_t* fz = NULL;
    uint32_t *c2 = NULL, *k2 = NULL, *v2 = NULL, *tv = NULL, *tk = NULL;
    uint8_t* qc = NULL;
    const uint32_t* src = NULL;
    size_t srcn, i, m = 0;
    int e = 0;
    if (n > PR_QUERY_MAX)
        return PR_E_BIG;
    if (!n) {
        reset_query(l);
        return (long)l->n;
    }
    if ((e = pr_fz_new(&fz, &l->c.env, q, n)) != 0)
        return e;
    if (l->filtered && l->qn && n >= l->qn && !memcmp(q, l->q, l->qn) && (n == l->qn || (q[l->qn] & 0xC0) != 0x80)) {
        src = l->cand;
        srcn = l->ncand;
    } else {
        srcn = l->n;
    }
    qc = (uint8_t*)lmem(l, NULL, n);
    c2 = (uint32_t*)lmem(l, NULL, (srcn ? srcn : 1) * sizeof *c2);
    k2 = (uint32_t*)lmem(l, NULL, (srcn ? srcn : 1) * sizeof *k2);
    if (!qc || !c2 || !k2) {
        e = PR_E_NOMEM;
        goto done;
    }
    for (i = 0; i < srcn; i++) {
        size_t idx = src ? src[i] : i, nl, nh;
        const uint8_t* lab;
        int32_t sc;
        uint32_t ncp;
        int r;
        if (l->c.env.poll && !(i % PR_POLL_ITEMS) && l->c.env.poll(l->c.env.ud)) {
            e = PR_E_INTR;
            goto done;
        }
        lab = pr_list_item(l, idx, &nl, NULL, &nh);
        r = pr_fz_score(fz, lab, nl, &sc, &ncp);
        if (r < 0) {
            e = r;
            goto done;
        }
        if (r) {
            c2[m] = (uint32_t)idx;
            k2[m] = pr_fz_key(sc, ncp);
            m++;
        }
    }
    v2 = (uint32_t*)lmem(l, NULL, (m ? m : 1) * sizeof *v2);
    tv = (uint32_t*)lmem(l, NULL, (m ? m : 1) * sizeof *tv);
    tk = (uint32_t*)lmem(l, NULL, (m ? m : 1) * sizeof *tk);
    if (!v2 || !tv || !tk) {
        e = PR_E_NOMEM;
        goto done;
    }
    memcpy(v2, c2, m * sizeof *v2);
    radix(v2, k2, tv, tk, m);
    memcpy(qc, q, n);
    (void)lmem(l, l->cand, 0);
    (void)lmem(l, l->view, 0);
    (void)lmem(l, l->q, 0);
    pr_fz_free(l->fz);
    l->cand = c2;
    l->view = v2;
    l->q = qc;
    l->fz = fz;
    l->qn = n;
    l->ncand = l->nview = m;
    l->capcand = l->capview = m;
    l->filtered = 1;
    l->top = 0;
    c2 = v2 = NULL;
    qc = NULL;
    fz = NULL;
    l->cur = first_enabled(l);
    (void)lmem(l, tv, 0);
    (void)lmem(l, tk, 0);
    (void)lmem(l, k2, 0);
    return (long)m;
done:
    pr_fz_free(fz);
    (void)lmem(l, c2, 0);
    (void)lmem(l, k2, 0);
    (void)lmem(l, v2, 0);
    (void)lmem(l, tv, 0);
    (void)lmem(l, tk, 0);
    (void)lmem(l, qc, 0);
    return e;
}

static unsigned set_cur(pr_list_t* l, size_t p)
{
    if (p == l->cur)
        return 0;
    l->cur = p;
    return PR_EV_CHANGED;
}

static unsigned move(pr_list_t* l, int dir)
{
    size_t nv = nview(l), p;
    if (l->cur == NONE)
        return PR_EV_BELL;
    if (dir < 0) {
        for (p = l->cur; p-- > 0;)
            if (enabled(l, p))
                return set_cur(l, p);
        if (l->c.flags & PR_L_WRAP)
            for (p = nv; p-- > l->cur + 1;)
                if (enabled(l, p))
                    return set_cur(l, p);
    } else {
        for (p = l->cur + 1; p < nv; p++)
            if (enabled(l, p))
                return set_cur(l, p);
        if (l->c.flags & PR_L_WRAP)
            for (p = 0; p < l->cur; p++)
                if (enabled(l, p))
                    return set_cur(l, p);
    }
    return PR_EV_BELL;
}

static unsigned page(pr_list_t* l, int dir)
{
    size_t nv = nview(l), p, t;
    if (l->cur == NONE)
        return PR_EV_BELL;
    if (dir < 0) {
        t = l->cur > l->page ? l->cur - l->page : 0;
        for (p = t; p < l->cur; p++)
            if (enabled(l, p))
                return set_cur(l, p);
        for (p = t; p-- > 0;)
            if (enabled(l, p))
                return set_cur(l, p);
    } else {
        t = l->cur + l->page < nv ? l->cur + l->page : nv - 1;
        for (p = t; p > l->cur; p--)
            if (enabled(l, p))
                return set_cur(l, p);
        for (p = t + 1; p < nv; p++)
            if (enabled(l, p))
                return set_cur(l, p);
    }
    return PR_EV_BELL;
}

static unsigned toggle_item(pr_list_t* l, size_t idx)
{
    if (l->fl[idx] & F_SEL) {
        l->fl[idx] &= (uint8_t)~F_SEL;
        l->nsel--;
        return PR_EV_CHANGED;
    }
    if (l->c.max_sel && l->nsel >= l->c.max_sel)
        return PR_EV_BELL;
    l->fl[idx] |= F_SEL;
    l->nsel++;
    return PR_EV_CHANGED;
}

unsigned pr_list_cmd(pr_list_t* l, int cmd)
{
    size_t nv = nview(l), p, i;
    unsigned ev = 0;
    switch (cmd) {
    case PR_C_UP:
        return move(l, -1);
    case PR_C_DOWN:
        return move(l, 1);
    case PR_C_PAGE_UP:
        return page(l, -1);
    case PR_C_PAGE_DOWN:
        return page(l, 1);
    case PR_C_HOME:
        p = first_enabled(l);
        return p == NONE ? PR_EV_BELL : set_cur(l, p);
    case PR_C_END:
        for (p = nv; p-- > 0;)
            if (enabled(l, p))
                return set_cur(l, p);
        return PR_EV_BELL;
    case PR_C_TOGGLE:
        if (!(l->c.flags & PR_L_MULTI) || l->cur == NONE)
            return PR_EV_BELL;
        return toggle_item(l, vat(l, l->cur));
    case PR_C_ALL: {
        int all = 1;
        size_t any = 0;
        if (!(l->c.flags & PR_L_MULTI))
            return PR_EV_BELL;
        for (p = 0; p < nv; p++)
            if (enabled(l, p)) {
                any++;
                if (!(l->fl[vat(l, p)] & F_SEL))
                    all = 0;
            }
        if (!any)
            return PR_EV_BELL;
        for (p = 0; p < nv; p++) {
            i = vat(l, p);
            if (l->fl[i] & F_DIS)
                continue;
            if (all) {
                l->fl[i] &= (uint8_t)~F_SEL;
                l->nsel--;
                ev = PR_EV_CHANGED;
            } else if (!(l->fl[i] & F_SEL)) {
                if (l->c.max_sel && l->nsel >= l->c.max_sel) {
                    ev |= PR_EV_BELL;
                    break;
                }
                l->fl[i] |= F_SEL;
                l->nsel++;
                ev |= PR_EV_CHANGED;
            }
        }
        return ev;
    }
    case PR_C_NONE:
        if (!(l->c.flags & PR_L_MULTI))
            return PR_EV_BELL;
        if (!l->nsel)
            return 0;
        for (i = 0; i < l->n; i++)
            l->fl[i] &= (uint8_t)~F_SEL;
        l->nsel = 0;
        return PR_EV_CHANGED;
    default:
        return PR_EV_BELL;
    }
}

int pr_list_select(pr_list_t* l, size_t idx, int on)
{
    if (!(l->c.flags & PR_L_MULTI) || idx >= l->n || (l->fl[idx] & F_DIS))
        return PR_E_ARG;
    if (on) {
        if (l->fl[idx] & F_SEL)
            return 0;
        if (l->c.max_sel && l->nsel >= l->c.max_sel)
            return PR_E_MAX;
        l->fl[idx] |= F_SEL;
        l->nsel++;
    } else if (l->fl[idx] & F_SEL) {
        l->fl[idx] &= (uint8_t)~F_SEL;
        l->nsel--;
    }
    return 0;
}

int pr_list_goto(pr_list_t* l, size_t idx)
{
    size_t p, nv = nview(l);
    if (idx >= l->n || (l->fl[idx] & F_DIS))
        return PR_E_ARG;
    for (p = 0; p < nv; p++)
        if (vat(l, p) == idx) {
            l->cur = p;
            return 0;
        }
    return PR_E_ARG;
}

long pr_list_current(const pr_list_t* l)
{
    return l->cur == NONE ? -1 : (long)vat(l, l->cur);
}

size_t pr_list_nsel(const pr_list_t* l)
{
    return l->nsel;
}

int pr_list_accept(const pr_list_t* l)
{
    if (l->c.flags & PR_L_MULTI)
        return l->nsel < l->c.min_sel ? PR_E_MIN : 0;
    return l->cur == NONE ? PR_E_EMPTY : 0;
}

size_t pr_list_result(const pr_list_t* l, uint32_t* out, size_t cap)
{
    size_t i, k = 0;
    if (!(l->c.flags & PR_L_MULTI)) {
        if (l->cur == NONE)
            return 0;
        if (cap)
            out[0] = (uint32_t)vat(l, l->cur);
        return 1;
    }
    for (i = 0; i < l->n; i++)
        if (l->fl[i] & F_SEL) {
            if (k < cap)
                out[k] = (uint32_t)i;
            k++;
        }
    return k;
}

static int put(pr_list_t* l, const void* p, size_t n)
{
    int e = pr_grow(&l->c.env, (void**)&l->out, &l->capout, l->nout + n + 1, 1);
    if (e)
        return e;
    memcpy(l->out + l->nout, p, n);
    l->nout += n;
    return 0;
}

static int put_cut(pr_list_t* l, const uint8_t* s, size_t n, size_t avail, const uint32_t* pos, size_t npos, size_t* used, int* cut)
{
    uint64_t w = 0, cw64 = 0;
    size_t b0 = 0, b1 = n, i = 0, pi = 0, cpi = 0;
    int hl = 0, e;
    uint32_t ew = uw_cp_width(0x2026, l->c.ambiguous);
    *cut = 0;
    *used = 0;
    if (uw_width(&l->uo, s, n, &w) != 0)
        return PR_E_INTR;
    if (w > avail) {
        *cut = 1;
        if (avail <= ew)
            return 0;
        (void)uw_slice(&l->uo, s, n, 0, avail - ew, &b0, &b1);
    }
    while (i < b1) {
        uint32_t cw;
        size_t k = uw_next(&l->uo, s, b1, i, &cw), ncp = 0, j;
        int on = 0;
        if (k <= i)
            k = i + 1;
        for (j = i; j < k; ncp++) {
            size_t cl;
            (void)uw_decode(s + j, n - j, &cl);
            j += cl;
        }
        while (pi < npos && pos[pi] < cpi)
            pi++;
        if (pi < npos && pos[pi] < cpi + ncp)
            on = 1;
        while (pi < npos && pos[pi] < cpi + ncp)
            pi++;
        if (on != hl) {
            e = on ? put(l, "\x1b[1;4m", 6) : put(l, "\x1b[22;24m", 8);
            if (e)
                return e;
            hl = on;
        }
        if ((e = put(l, s + i, k - i)) != 0)
            return e;
        cpi += ncp;
        i = k;
    }
    if (hl && (e = put(l, "\x1b[22;24m", 8)) != 0)
        return e;
    if (*cut) {
        (void)uw_width(&l->uo, s + b0, b1 - b0, &cw64);
        if ((e = put(l, "\xe2\x80\xa6", 3)) != 0)
            return e;
        *used = (size_t)cw64 + ew;
    } else {
        *used = (size_t)w;
    }
    return 0;
}

int pr_list_render(pr_list_t* l, size_t cols, size_t rows, unsigned flags, pr_list_view_t* v)
{
    size_t nv = nview(l), end, pos, nlines = 0;
    int e;
    if (!cols || !rows)
        return PR_E_ARG;
    l->page = rows;
    l->nout = 0;
    if (l->cur != NONE) {
        if (l->cur < l->top)
            l->top = l->cur;
        else if (l->cur >= l->top + rows)
            l->top = l->cur + 1 - rows;
    }
    if (l->top + rows > nv)
        l->top = nv > rows ? nv - rows : 0;
    end = l->top + rows < nv ? l->top + rows : nv;
    for (pos = l->top; pos < end; pos++) {
        size_t idx = vat(l, pos), nl, nh, pw = 0, avail, used = 0;
        const uint8_t *lab, *hint;
        uint32_t ps[PR_FZ_QMAX];
        size_t np = 0;
        int dis = (l->fl[idx] & F_DIS) != 0, cut = 0, col = (flags & PR_R_COLOR) && pos == l->cur;
        char pre[8];
        size_t pl = 0;
        if (nlines && (e = put(l, "\n", 1)) != 0)
            return e;
        nlines++;
        pre[pl++] = pos == l->cur ? '>' : ' ';
        pre[pl++] = ' ';
        if (l->c.flags & PR_L_MULTI) {
            pre[pl++] = '[';
            pre[pl++] = (l->fl[idx] & F_SEL) ? 'x' : ' ';
            pre[pl++] = ']';
            pre[pl++] = ' ';
        }
        pw = pl;
        if (col && (e = put(l, "\x1b[36m", 5)) != 0)
            return e;
        if (pw >= cols) {
            if ((e = put(l, pre, cols)) != 0)
                return e;
        } else {
            size_t sfx = dis && cols >= pw + 13 ? 11 : 0;
            if ((e = put(l, pre, pl)) != 0)
                return e;
            lab = pr_list_item(l, idx, &nl, &hint, &nh);
            avail = cols - pw - sfx;
            if ((flags & PR_R_HIGHLIGHT) && l->fz && pr_fz_len(l->fz)) {
                int32_t sc;
                if (pr_fz_match(l->fz, lab, nl, &sc, ps, PR_FZ_QMAX, &np) <= 0)
                    np = 0;
            }
            if ((e = put_cut(l, lab, nl, avail, ps, np, &used, &cut)) != 0)
                return e;
            if (sfx && (e = put(l, " (disabled)", 11)) != 0)
                return e;
            if (nh && !cut) {
                size_t rest = avail > used ? avail - used : 0;
                if (rest >= 4) {
                    size_t u2 = 0;
                    int c2;
                    if ((e = put(l, " ", 1)) != 0 || (e = put_cut(l, hint, nh, rest - 1, NULL, 0, &u2, &c2)) != 0)
                        return e;
                }
            }
        }
        if (col && (e = put(l, "\x1b[39m", 5)) != 0)
            return e;
    }
    if ((e = pr_grow(&l->c.env, (void**)&l->out, &l->capout, l->nout + 1, 1)) != 0)
        return e;
    l->out[l->nout] = 0;
    v->text = l->out;
    v->len = l->nout;
    v->nlines = nlines;
    v->first = l->top;
    v->total = nv;
    v->nsel = l->nsel;
    v->cursor_line = l->cur != NONE && l->cur >= l->top && l->cur < end ? (long)(l->cur - l->top) : -1;
    return 0;
}
