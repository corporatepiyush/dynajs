#include "ds-ast.h"
#include "ds-alloc.h"
#include <string.h>

static void* ast_arr(size_t n, size_t sz)
{
    return dyn_ds_malloc((n ? n : 1) * sz);
}

void dyn_ast_free(dyn_ast_t* t)
{
    if (!t)
        return;
    dyn_ds_free(t->kind);
    dyn_ds_free(t->role);
    dyn_ds_free(t->parent);
    dyn_ds_free(t->end);
    dyn_ds_free(t->depth);
    dyn_ds_free(t->tok);
    dyn_ds_free(t->tok_end);
    dyn_ds_free(t->value);
    dyn_ds_free(t->orig);
    dyn_ds_free(t->kind_off);
    dyn_ds_free(t->kind_ids);
    dyn_ds_free(t);
}

#define AST_PAR_MIN 65536u
#define AST_PAR_MAX 64u

static unsigned ast_plan(const dyn_ast_par* p, size_t units)
{
    unsigned nw;
    if (!p)
        return 1;
    nw = p->plan(p->ud, units, AST_PAR_MIN, AST_PAR_MAX);
    return nw < 1 ? 1 : nw > AST_PAR_MAX ? AST_PAR_MAX : nw;
}

static unsigned ast_run(const dyn_ast_par* p, unsigned nw, dyn_ast_par_fn fn, void* arg)
{
    if (!p || nw <= 1) {
        fn(arg, 0, 1, NULL);
        return 1;
    }
    return p->run(p->ud, nw, fn, arg);
}

static void ast_barrier(const dyn_ast_par* p, void* par)
{
    if (p && par)
        p->barrier(par);
}

typedef struct {
    const dyn_ast_input* in;
    uint32_t mk[AST_PAR_MAX], mr[AST_PAR_MAX], bad[AST_PAR_MAX], back[AST_PAR_MAX];
} ast_check_job;

static void ast_chunk(uint32_t n, unsigned w, unsigned nw, uint32_t* lo, uint32_t* hi)
{
    *lo = (uint32_t)(((uint64_t)n * w) / nw);
    *hi = (uint32_t)(((uint64_t)n * (w + 1)) / nw);
}

static void ast_check_worker(void* arg, unsigned w, unsigned nw, void* par)
{
    ast_check_job* j = (ast_check_job*)arg;
    const dyn_ast_input* in = j->in;
    uint32_t i, lo, hi, n = in->n, mk = 0, mr = 0, bad = 0, back = 0;
    (void)par;
    ast_chunk(n, w, nw, &lo, &hi);
    for (i = lo; i < hi; i++)
        mk = in->kind[i] > mk ? in->kind[i] : mk;
    if (in->role)
        for (i = lo; i < hi; i++)
            mr = in->role[i] > mr ? in->role[i] : mr;
    if (in->tok)
        for (i = lo; i < hi; i++)
            bad |= in->tok[i] > in->tok_end[i];
    if (in->parent)
        for (i = lo; i < hi; i++) {
            uint32_t p = in->parent[i];
            bad |= ((p != DYN_AST_NONE) & (p >= n)) << 1;
            back |= (p != DYN_AST_NONE) & (p >= i);
        }
    j->mk[w] = mk;
    j->mr[w] = mr;
    j->bad[w] = bad;
    j->back[w] = back;
}

static int ast_check_input(const dyn_ast_input* in, uint32_t* back)
{
    ast_check_job j;
    uint32_t mk = 0, mr = 0, bad = 0, bk = 0;
    unsigned w, nw;
    if (in->n > DYN_AST_MAX_NODES || in->nkinds == 0 || in->nkinds > DYN_AST_MAX_KINDS || in->nroles > DYN_AST_MAX_ROLES)
        return DYN_AST_ELIMIT;
    if (!in->kind)
        return DYN_AST_EKIND;
    if ((in->tok == NULL) != (in->tok_end == NULL))
        return DYN_AST_ESPAN;
    if (in->role && in->nroles == 0)
        return DYN_AST_EROLE;
    if (!in->n) {
        *back = 0;
        return DYN_AST_OK;
    }
    j.in = in;
    nw = ast_run(in->par, ast_plan(in->par, in->n), ast_check_worker, &j);
    for (w = 0; w < nw; w++) {
        mk = j.mk[w] > mk ? j.mk[w] : mk;
        mr = j.mr[w] > mr ? j.mr[w] : mr;
        bad |= j.bad[w];
        bk |= j.back[w];
    }
    if (mk >= in->nkinds)
        return DYN_AST_EKIND;
    if (in->role && mr >= in->nroles)
        return DYN_AST_EROLE;
    if (bad & 1)
        return DYN_AST_ESPAN;
    if (bad & 2)
        return DYN_AST_EPARENT;
    *back = bk;
    return DYN_AST_OK;
}

static dyn_ast_t* ast_alloc(const dyn_ast_input* in)
{
    uint32_t n = in->n;
    dyn_ast_t* t = (dyn_ast_t*)dyn_ds_calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->n = n;
    t->nkinds = in->nkinds;
    t->nroles = in->role ? in->nroles : 0;
    t->kind = (uint16_t*)ast_arr(n, sizeof(uint16_t));
    t->parent = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    t->end = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    t->depth = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    t->orig = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    t->kind_off = (uint32_t*)dyn_ds_calloc((size_t)in->nkinds + 1, sizeof(uint32_t));
    t->kind_ids = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    if (in->role)
        t->role = (uint8_t*)ast_arr(n, 1);
    if (in->tok) {
        t->tok = (uint32_t*)ast_arr(n, sizeof(uint32_t));
        t->tok_end = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    }
    if (in->value)
        t->value = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    if (!t->kind || !t->parent || !t->end || !t->depth || !t->orig || !t->kind_off || !t->kind_ids
        || (in->role && !t->role) || (in->tok && (!t->tok || !t->tok_end)) || (in->value && !t->value)) {
        dyn_ast_free(t);
        return NULL;
    }
    return t;
}

enum { AST_GATHER, AST_IDENT, AST_TOPO };

typedef struct {
    dyn_ast_t* t;
    const dyn_ast_input* in;
    const uint32_t* aux;
    uint32_t* cnt;
    int mode;
} ast_fill_job;

static void ast_fill_worker(void* arg, unsigned w, unsigned nw, void* par)
{
    ast_fill_job* j = (ast_fill_job*)arg;
    dyn_ast_t* t = j->t;
    const dyn_ast_input* in = j->in;
    const uint32_t *o = t->orig, *aux = j->aux;
    uint32_t i, lo, hi, k, nk = t->nkinds, *cnt = j->cnt + (size_t)w * nk;
    ast_chunk(t->n, w, nw, &lo, &hi);
    if (j->mode == AST_IDENT) {
        size_t m = hi - lo;
        memcpy(t->kind + lo, in->kind + lo, sizeof(uint16_t) * m);
        if (t->role)
            memcpy(t->role + lo, in->role + lo, m);
        if (t->tok) {
            memcpy(t->tok + lo, in->tok + lo, sizeof(uint32_t) * m);
            memcpy(t->tok_end + lo, in->tok_end + lo, sizeof(uint32_t) * m);
        }
        if (t->value)
            memcpy(t->value + lo, in->value + lo, sizeof(uint32_t) * m);
    } else {
        if (j->mode == AST_TOPO)
            for (i = lo; i < hi; i++) {
                uint32_t v = o[i], p = in->parent[v];
                t->parent[i] = p == DYN_AST_NONE ? DYN_AST_NONE : aux[3 * (size_t)p + 1];
                t->end[i] = aux[3 * (size_t)v];
                t->depth[i] = aux[3 * (size_t)v + 2];
            }
        for (i = lo; i < hi; i++)
            t->kind[i] = in->kind[o[i]];
        if (t->role)
            for (i = lo; i < hi; i++)
                t->role[i] = in->role[o[i]];
        if (t->tok) {
            for (i = lo; i < hi; i++)
                t->tok[i] = in->tok[o[i]];
            for (i = lo; i < hi; i++)
                t->tok_end[i] = in->tok_end[o[i]];
        }
        if (t->value)
            for (i = lo; i < hi; i++)
                t->value[i] = in->value[o[i]];
    }
    memset(cnt, 0, sizeof(uint32_t) * nk);
    for (i = lo; i < hi; i++)
        cnt[t->kind[i]]++;
    ast_barrier(in->par, par);
    if (w == 0) {
        uint32_t sum = 0;
        unsigned x;
        for (k = 0; k < nk; k++) {
            t->kind_off[k] = sum;
            for (x = 0; x < nw; x++) {
                uint32_t c = j->cnt[(size_t)x * nk + k];
                j->cnt[(size_t)x * nk + k] = sum;
                sum += c;
            }
        }
        t->kind_off[nk] = sum;
    }
    ast_barrier(in->par, par);
    for (i = lo; i < hi; i++)
        t->kind_ids[cnt[t->kind[i]]++] = i;
}

static int ast_fill_columns(dyn_ast_t* t, const dyn_ast_input* in, int mode, const uint32_t* aux)
{
    ast_fill_job j;
    unsigned nw = ast_plan(in->par, t->n);
    while (nw > 1 && (size_t)t->nkinds * nw > t->n / 4)
        nw--;
    j.t = t;
    j.in = in;
    j.aux = aux;
    j.mode = mode;
    j.cnt = (uint32_t*)ast_arr((size_t)t->nkinds * nw, sizeof(uint32_t));
    if (!j.cnt)
        return 0;
    ast_run(in->par, nw, ast_fill_worker, &j);
    dyn_ds_free(j.cnt);
    return 1;
}

static int ast_preorder_pass(dyn_ast_t* t, const uint32_t* par)
{
    uint32_t i, n = t->n, sp = 0, *stk = t->kind_ids;
    for (i = 0; i < n; i++) {
        uint32_t p = par[i];
        while (sp && stk[sp - 1] != p)
            t->end[stk[--sp]] = i;
        if (p != DYN_AST_NONE && !sp)
            return 0;
        if (!sp)
            t->nroots++;
        t->parent[i] = p;
        t->depth[i] = sp;
        t->orig[i] = i;
        stk[sp++] = i;
    }
    while (sp)
        t->end[stk[--sp]] = n;
    return 1;
}

static uint32_t* ast_topo_pass(dyn_ast_t* t, const uint32_t* par)
{
    uint32_t i, n = t->n, root = 0;
    uint32_t* a = (uint32_t*)dyn_ds_calloc((size_t)n * 3 + 1, sizeof(uint32_t));
    if (!a)
        return NULL;
    for (i = n; i-- > 0;) {
        uint32_t p = par[i];
        if (p != DYN_AST_NONE)
            a[3 * (size_t)p] += a[3 * (size_t)i] + 1;
    }
    t->nroots = 0;
    for (i = 0; i < n; i++) {
        uint32_t p = par[i], sz = a[3 * (size_t)i] + 1, q, d;
        if (p == DYN_AST_NONE) {
            q = root;
            root += sz;
            d = 0;
            t->nroots++;
        } else {
            uint32_t* ap = a + 3 * (size_t)p;
            q = ap[0];
            ap[0] = q + sz;
            d = ap[2] + 1;
        }
        a[3 * (size_t)i] = q + 1;
        a[3 * (size_t)i + 1] = q;
        a[3 * (size_t)i + 2] = d;
        t->orig[q] = i;
    }
    return a;
}

static void ast_radix_order(const uint32_t* key, uint32_t* perm, uint32_t* tmp, uint32_t* cnt, uint32_t n)
{
    uint32_t pass, i;
    for (i = 0; i < n; i++)
        perm[i] = i;
    for (pass = 0; pass < 2; pass++) {
        uint32_t shift = pass * 16, sum = 0;
        memset(cnt, 0, sizeof(uint32_t) * 65536);
        for (i = 0; i < n; i++)
            cnt[(key[perm[i]] >> shift) & 0xFFFF]++;
        for (i = 0; i < 65536; i++) {
            uint32_t c = cnt[i];
            cnt[i] = sum;
            sum += c;
        }
        for (i = 0; i < n; i++)
            tmp[cnt[(key[perm[i]] >> shift) & 0xFFFF]++] = perm[i];
        memcpy(perm, tmp, sizeof(uint32_t) * n);
    }
}

int dyn_ast_from_parents(const dyn_ast_input* in, dyn_ast_t** out)
{
    uint32_t n, i, *perm = NULL, *tmp = NULL, *choff = NULL, *ch = NULL, *stk = NULL, *cur = NULL, *pre = NULL;
    uint32_t sp, next = 0, back = 0;
    dyn_ast_t* t = NULL;
    int rc;
    *out = NULL;
    if (!in->parent) {
        rc = ast_check_input(in, &back);
        return rc != DYN_AST_OK ? rc : DYN_AST_EPARENT;
    }
    if ((rc = ast_check_input(in, &back)) != DYN_AST_OK)
        return rc;
    n = in->n;
    if (!in->order && !back) {
        uint32_t* aux = NULL;
        int ok;
        if (!(t = ast_alloc(in)))
            return DYN_AST_ENOMEM;
        if (ast_preorder_pass(t, in->parent))
            ok = ast_fill_columns(t, in, AST_IDENT, NULL);
        else
            ok = (aux = ast_topo_pass(t, in->parent)) != NULL && ast_fill_columns(t, in, AST_TOPO, aux);
        dyn_ds_free(aux);
        if (!ok) {
            dyn_ast_free(t);
            return DYN_AST_ENOMEM;
        }
        *out = t;
        return DYN_AST_OK;
    }
    rc = DYN_AST_ENOMEM;
    perm = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    choff = (uint32_t*)dyn_ds_calloc((size_t)n + 2, sizeof(uint32_t));
    if (!perm || !choff)
        goto done;
    if (in->order) {
        uint32_t* cnt = (uint32_t*)ast_arr(65536, sizeof(uint32_t));
        tmp = (uint32_t*)ast_arr(n, sizeof(uint32_t));
        if (!cnt || !tmp) {
            dyn_ds_free(cnt);
            goto done;
        }
        ast_radix_order(in->order, perm, tmp, cnt, n);
        dyn_ds_free(cnt);
        dyn_ds_free(tmp);
        tmp = NULL;
    } else {
        for (i = 0; i < n; i++)
            perm[i] = i;
    }
    for (i = 0; i < n; i++) {
        uint32_t p = in->parent[i];
        choff[(p == DYN_AST_NONE ? n : p) + 1]++;
    }
    for (i = 0; i <= n; i++)
        choff[i + 1] += choff[i];
    ch = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    cur = (uint32_t*)ast_arr((size_t)n + 1, sizeof(uint32_t));
    if (!ch || !cur)
        goto done;
    memcpy(cur, choff, sizeof(uint32_t) * ((size_t)n + 1));
    for (i = 0; i < n; i++) {
        uint32_t v = perm[i], p = in->parent[v];
        ch[cur[p == DYN_AST_NONE ? n : p]++] = v;
    }
    dyn_ds_free(perm);
    perm = NULL;
    if (!(t = ast_alloc(in)))
        goto done;
    stk = (uint32_t*)ast_arr((size_t)n + 1, sizeof(uint32_t));
    pre = (uint32_t*)ast_arr(n, sizeof(uint32_t));
    if (!stk || !pre)
        goto done;
    memcpy(cur, choff, sizeof(uint32_t) * ((size_t)n + 1));
    t->nroots = choff[n + 1] - choff[n];
    sp = 0;
    stk[sp++] = n;
    while (sp) {
        uint32_t v = stk[sp - 1], lim = choff[v + 1];
        if (cur[v] < lim) {
            uint32_t c = ch[cur[v]++], id = next++;
            pre[c] = id;
            t->orig[id] = c;
            t->depth[id] = sp - 1;
            t->parent[id] = v == n ? DYN_AST_NONE : pre[v];
            stk[sp++] = c;
        } else {
            if (v != n)
                t->end[pre[v]] = next;
            sp--;
        }
    }
    if (next != n) {
        rc = DYN_AST_ECYCLE;
        goto done;
    }
    if (!ast_fill_columns(t, in, AST_GATHER, NULL))
        goto done;
    *out = t;
    t = NULL;
    rc = DYN_AST_OK;
done:
    dyn_ast_free(t);
    dyn_ds_free(perm);
    dyn_ds_free(tmp);
    dyn_ds_free(choff);
    dyn_ds_free(ch);
    dyn_ds_free(cur);
    dyn_ds_free(stk);
    dyn_ds_free(pre);
    return rc;
}

int dyn_ast_from_preorder(const dyn_ast_input* in, const uint32_t* end, const uint32_t* orig, dyn_ast_t** out)
{
    uint32_t n, i, sp = 0, *stk = NULL;
    uint64_t* seen = NULL;
    dyn_ast_t* t = NULL;
    int rc;
    uint32_t bk = 0;
    *out = NULL;
    if ((rc = ast_check_input(in, &bk)) != DYN_AST_OK)
        return rc;
    n = in->n;
    if (!end)
        return DYN_AST_ENEST;
    rc = DYN_AST_ENOMEM;
    if (!(t = ast_alloc(in)) || !(stk = (uint32_t*)ast_arr(n, sizeof(uint32_t))))
        goto done;
    rc = DYN_AST_ENEST;
    for (i = 0; i < n; i++) {
        uint32_t e = end[i];
        while (sp && end[stk[sp - 1]] <= i)
            sp--;
        if (e <= i || e > n || (sp && e > end[stk[sp - 1]]))
            goto done;
        t->parent[i] = sp ? stk[sp - 1] : DYN_AST_NONE;
        t->depth[i] = sp;
        t->end[i] = e;
        if (!sp)
            t->nroots++;
        stk[sp++] = i;
    }
    if (orig) {
        rc = DYN_AST_ENOMEM;
        if (!(seen = (uint64_t*)dyn_ds_calloc(((size_t)n + 63) / 64 + 1, sizeof(uint64_t))))
            goto done;
        rc = DYN_AST_EORIG;
        for (i = 0; i < n; i++) {
            uint32_t o = orig[i];
            if (o >= n || (seen[o >> 6] >> (o & 63)) & 1)
                goto done;
            seen[o >> 6] |= (uint64_t)1 << (o & 63);
        }
    }
    for (i = 0; i < n; i++)
        t->orig[i] = i;
    rc = DYN_AST_ENOMEM;
    if (!ast_fill_columns(t, in, AST_IDENT, NULL))
        goto done;
    if (orig)
        memcpy(t->orig, orig, sizeof(uint32_t) * n);
    *out = t;
    t = NULL;
    rc = DYN_AST_OK;
done:
    dyn_ast_free(t);
    dyn_ds_free(stk);
    dyn_ds_free(seen);
    return rc;
}

uint32_t dyn_ast_children(const dyn_ast_t* t, uint32_t i, uint32_t* out, uint32_t cap)
{
    uint32_t c, lim, k = 0;
    if (i == DYN_AST_NONE) {
        c = 0;
        lim = t->n;
    } else {
        c = i + 1;
        lim = t->end[i];
    }
    while (c < lim) {
        if (k < cap)
            out[k] = c;
        k++;
        c = t->end[c];
    }
    return k;
}

static uint32_t ast_lower(const uint32_t* a, uint32_t lo, uint32_t hi, uint32_t key)
{
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (a[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

const uint32_t* dyn_ast_of_kind(const dyn_ast_t* t, uint32_t i, uint32_t k, uint32_t* count)
{
    uint32_t lo = t->kind_off[k], hi = t->kind_off[k + 1];
    if (i != DYN_AST_NONE) {
        uint32_t a = ast_lower(t->kind_ids, lo, hi, i);
        hi = ast_lower(t->kind_ids, a, hi, t->end[i]);
        lo = a;
    }
    *count = hi - lo;
    return t->kind_ids + lo;
}

uint32_t dyn_ast_ancestor_of_kind(const dyn_ast_t* t, uint32_t i, uint32_t k)
{
    uint32_t p = t->parent[i];
    while (p != DYN_AST_NONE && t->kind[p] != k)
        p = t->parent[p];
    return p;
}

static inline int ast_bit_test(const uint64_t* bits, uint32_t nwords, uint32_t k)
{
    uint32_t w = k >> 6;
    return w < nwords && ((bits[w] >> (k & 63)) & 1u) != 0;
}

static int ast_u32_push(uint32_t** buf, uint32_t* len, uint32_t* cap, uint32_t v)
{
    if (*len == *cap) {
        uint32_t nc = *cap ? (*cap <= (UINT32_MAX >> 1) ? (*cap << 1) : UINT32_MAX) : 64u;
        uint32_t* nb;
        if (nc <= *len)
            return 0;
        nb = (uint32_t*)dyn_ds_realloc(*buf, (size_t)nc * sizeof(uint32_t));
        if (!nb)
            return 0;
        *buf = nb;
        *cap = nc;
    }
    (*buf)[(*len)++] = v;
    return 1;
}

static inline int ast_match_rest(const dyn_ast_find_spec* spec, const uint8_t* restrict role,
    const uint32_t* restrict value, uint32_t i, uint16_t k, uint32_t has_kind, uint32_t has_role, uint32_t has_value)
{
    if (has_kind == 1 && k != spec->single_kind)
        return 0;
    if (has_kind == 2 && !ast_bit_test(spec->kind_bits, spec->kind_nwords, k))
        return 0;
    if (has_role && !ast_bit_test(spec->role_bits, 4, role[i]))
        return 0;
    if (has_value && value[i] != spec->value)
        return 0;
    return 1;
}

int dyn_ast_find_in_subtree(const dyn_ast_t* t, uint32_t root, const dyn_ast_find_spec* spec,
    uint32_t** out, uint32_t* count)
{
    uint32_t i, lim, base_d, abs_min_d, abs_max_d, cap = 0, len = 0, steps = 0;
    const uint16_t* restrict kind = t->kind;
    const uint32_t* restrict end = t->end;
    const uint32_t* restrict depth = t->depth;
    const uint8_t* restrict role = t->role;
    const uint32_t* restrict value = t->value;
    uint32_t has_kind = spec->has_kind, has_role = spec->has_role, has_value = spec->has_value;
    uint32_t has_nu = spec->has_not_under, limit = spec->limit;
    uint32_t* buf = NULL;
    *out = NULL;
    *count = 0;
    if (root >= t->n || limit == 0 || spec->min_depth > spec->max_depth || has_kind == 3)
        return DYN_AST_OK;
    if (has_role && !role)
        return DYN_AST_OK;
    if (has_value && !value)
        return DYN_AST_OK;
    lim = end[root];
    base_d = depth[root];
    if (spec->min_depth > UINT32_MAX - base_d)
        return DYN_AST_OK;
    abs_min_d = base_d + spec->min_depth;
    abs_max_d = spec->max_depth >= UINT32_MAX - base_d ? UINT32_MAX : base_d + spec->max_depth;
    if (has_kind == 1 && !has_nu) {
        uint32_t kcnt = 0, j;
        const uint32_t* restrict ids = dyn_ast_of_kind(t, root, spec->single_kind, &kcnt);
        if (!kcnt)
            return DYN_AST_OK;
        if (spec->min_depth == 0 && spec->max_depth == UINT32_MAX && !has_role && !has_value) {
            uint32_t take = kcnt < limit ? kcnt : limit;
            buf = (uint32_t*)dyn_ds_malloc((size_t)take * sizeof(uint32_t));
            if (!buf)
                return DYN_AST_ENOMEM;
            memcpy(buf, ids, (size_t)take * sizeof(uint32_t));
            *out = buf;
            *count = take;
            return DYN_AST_OK;
        }
        if (!has_role && !has_value) {
            for (j = 0; j < kcnt; j++) {
                uint32_t id = ids[j], d;
                if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ECANCEL;
                }
                d = depth[id];
                if (d < abs_min_d || d > abs_max_d)
                    continue;
                if (!ast_u32_push(&buf, &len, &cap, id)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
        } else if (has_role && !has_value) {
            for (j = 0; j < kcnt; j++) {
                uint32_t id = ids[j], d;
                if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ECANCEL;
                }
                d = depth[id];
                if (d < abs_min_d || d > abs_max_d || !ast_bit_test(spec->role_bits, 4, role[id]))
                    continue;
                if (!ast_u32_push(&buf, &len, &cap, id)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
        } else if (!has_role && has_value) {
            uint32_t want_v = spec->value;
            for (j = 0; j < kcnt; j++) {
                uint32_t id = ids[j], d;
                if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ECANCEL;
                }
                d = depth[id];
                if (d < abs_min_d || d > abs_max_d || value[id] != want_v)
                    continue;
                if (!ast_u32_push(&buf, &len, &cap, id)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
        } else {
            uint32_t want_v = spec->value;
            for (j = 0; j < kcnt; j++) {
                uint32_t id = ids[j], d;
                if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ECANCEL;
                }
                d = depth[id];
                if (d < abs_min_d || d > abs_max_d || value[id] != want_v || !ast_bit_test(spec->role_bits, 4, role[id]))
                    continue;
                if (!ast_u32_push(&buf, &len, &cap, id)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
        }
        *out = buf;
        *count = len;
        return DYN_AST_OK;
    }
    if (has_kind == 1 && has_nu == 1 && !has_role && !has_value
        && spec->min_depth == 0 && spec->max_depth == UINT32_MAX) {
        uint16_t want = spec->single_kind, skip_k = spec->single_not_under;
        if (kind[root] == want) {
            if (!ast_u32_push(&buf, &len, &cap, root))
                return DYN_AST_ENOMEM;
            if (len == limit) {
                *out = buf;
                *count = len;
                return DYN_AST_OK;
            }
        }
        i = root + 1;
        while (i < lim) {
            uint16_t k;
            if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                dyn_ds_free(buf);
                return DYN_AST_ECANCEL;
            }
            k = kind[i];
            if (k == skip_k) {
                i = end[i];
                continue;
            }
            if (k == want) {
                if (!ast_u32_push(&buf, &len, &cap, i)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
            i++;
        }
        *out = buf;
        *count = len;
        return DYN_AST_OK;
    }
    if (base_d >= abs_min_d && base_d <= abs_max_d
        && ast_match_rest(spec, role, value, root, kind[root], has_kind, has_role, has_value)) {
        if (!ast_u32_push(&buf, &len, &cap, root))
            return DYN_AST_ENOMEM;
        if (len == limit) {
            *out = buf;
            *count = len;
            return DYN_AST_OK;
        }
    }
    i = root + 1;
    if (has_nu == 0) {
        while (i < lim) {
            uint32_t d;
            if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                dyn_ds_free(buf);
                return DYN_AST_ECANCEL;
            }
            d = depth[i];
            if (d > abs_max_d) {
                i = end[i];
                continue;
            }
            if (d >= abs_min_d && ast_match_rest(spec, role, value, i, kind[i], has_kind, has_role, has_value)) {
                if (!ast_u32_push(&buf, &len, &cap, i)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
            i++;
        }
    } else if (has_nu == 1) {
        uint16_t skip_k = spec->single_not_under;
        while (i < lim) {
            uint32_t d;
            uint16_t k;
            if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                dyn_ds_free(buf);
                return DYN_AST_ECANCEL;
            }
            k = kind[i];
            if (k == skip_k) {
                i = end[i];
                continue;
            }
            d = depth[i];
            if (d > abs_max_d) {
                i = end[i];
                continue;
            }
            if (d >= abs_min_d && ast_match_rest(spec, role, value, i, k, has_kind, has_role, has_value)) {
                if (!ast_u32_push(&buf, &len, &cap, i)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
            i++;
        }
    } else {
        const uint64_t* restrict nu_bits = spec->not_under_bits;
        uint32_t nu_nw = spec->not_under_nwords;
        while (i < lim) {
            uint32_t d;
            uint16_t k;
            if (spec->stop && !(steps++ & 4095u) && spec->stop(spec->stop_ud)) {
                dyn_ds_free(buf);
                return DYN_AST_ECANCEL;
            }
            k = kind[i];
            if (ast_bit_test(nu_bits, nu_nw, k)) {
                i = end[i];
                continue;
            }
            d = depth[i];
            if (d > abs_max_d) {
                i = end[i];
                continue;
            }
            if (d >= abs_min_d && ast_match_rest(spec, role, value, i, k, has_kind, has_role, has_value)) {
                if (!ast_u32_push(&buf, &len, &cap, i)) {
                    dyn_ds_free(buf);
                    return DYN_AST_ENOMEM;
                }
                if (len == limit)
                    break;
            }
            i++;
        }
    }
    *out = buf;
    *count = len;
    return DYN_AST_OK;
}

uint32_t dyn_ast_children_of_kind(const dyn_ast_t* t, uint32_t i, uint32_t k, uint32_t* out, uint32_t cap)
{
    uint32_t c, lim, cnt = 0;
    if (i == DYN_AST_NONE) {
        c = 0;
        lim = t->n;
    } else {
        c = i + 1;
        lim = t->end[i];
    }
    while (c < lim) {
        if (t->kind[c] == k) {
            if (cnt < cap)
                out[cnt] = c;
            cnt++;
        }
        c = t->end[c];
    }
    return cnt;
}

uint32_t dyn_ast_child_by_role(const dyn_ast_t* t, uint32_t i, uint8_t role)
{
    uint32_t c, lim;
    if (!t->role)
        return DYN_AST_NONE;
    if (i == DYN_AST_NONE) {
        c = 0;
        lim = t->n;
    } else {
        c = i + 1;
        lim = t->end[i];
    }
    while (c < lim) {
        if (t->role[c] == role)
            return c;
        c = t->end[c];
    }
    return DYN_AST_NONE;
}

uint32_t dyn_ast_ancestor_any(const dyn_ast_t* t, uint32_t i, const uint64_t* kind_bits, uint32_t nwords)
{
    uint32_t p = t->parent[i];
    while (p != DYN_AST_NONE) {
        if (ast_bit_test(kind_bits, nwords, t->kind[p]))
            return p;
        p = t->parent[p];
    }
    return DYN_AST_NONE;
}

static int ast_join_grow_stk(uint32_t** stk, uint32_t** stk_end, uint32_t* stk_cap,
    uint32_t* stk_in, uint32_t* end_in)
{
    uint32_t nc = *stk_cap <= (UINT32_MAX >> 1) ? (*stk_cap << 1) : UINT32_MAX;
    uint32_t *ns, *ne;
    if (nc <= *stk_cap)
        return 0;
    if (*stk == stk_in) {
        ns = (uint32_t*)dyn_ds_malloc((size_t)nc * sizeof(uint32_t));
        ne = (uint32_t*)dyn_ds_malloc((size_t)nc * sizeof(uint32_t));
        if (!ns || !ne) {
            dyn_ds_free(ns);
            dyn_ds_free(ne);
            return 0;
        }
        memcpy(ns, stk_in, sizeof(uint32_t) * (*stk_cap));
        memcpy(ne, end_in, sizeof(uint32_t) * (*stk_cap));
    } else {
        ns = (uint32_t*)dyn_ds_realloc(*stk, (size_t)nc * sizeof(uint32_t));
        if (!ns)
            return 0;
        *stk = ns;
        ne = (uint32_t*)dyn_ds_realloc(*stk_end, (size_t)nc * sizeof(uint32_t));
        if (!ne)
            return 0;
    }
    *stk = ns;
    *stk_end = ne;
    *stk_cap = nc;
    return 1;
}

int dyn_ast_subtrees_join(const dyn_ast_t* t, uint32_t outer_k, uint32_t inner_k, int direct_only,
    uint32_t limit, dyn_ast_stop_fn stop, void* stop_ud, uint32_t** out, uint32_t* npairs)
{
    const uint32_t *restrict A, *restrict B, *restrict end = t->end;
    uint32_t na, nb, ia = 0, ib, sp = 0, stk_cap = 64, steps = 0;
    uint32_t stk_inline[64], end_inline[64];
    uint32_t *stk = stk_inline, *stk_end = end_inline;
    uint32_t *buf = NULL, len = 0, cap = 0;
    int rc = DYN_AST_OK;
    *out = NULL;
    *npairs = 0;
    if (outer_k >= t->nkinds || inner_k >= t->nkinds || limit == 0)
        return DYN_AST_OK;
    A = t->kind_ids + t->kind_off[outer_k];
    na = t->kind_off[outer_k + 1] - t->kind_off[outer_k];
    B = t->kind_ids + t->kind_off[inner_k];
    nb = t->kind_off[inner_k + 1] - t->kind_off[inner_k];
    if (na == 0 || nb == 0)
        return DYN_AST_OK;
    if (direct_only) {
        for (ib = 0; ib < nb; ib++) {
            uint32_t b = B[ib];
            if (stop && !(steps++ & 4095u) && stop(stop_ud)) {
                rc = DYN_AST_ECANCEL;
                goto fail;
            }
            while (ia < na && A[ia] < b) {
                uint32_t a = A[ia++], ea = end[a];
                if (ea <= b)
                    continue;
                while (sp && stk_end[sp - 1] <= a)
                    sp--;
                if (sp == stk_cap && !ast_join_grow_stk(&stk, &stk_end, &stk_cap, stk_inline, end_inline)) {
                    rc = DYN_AST_ENOMEM;
                    goto fail;
                }
                stk[sp] = a;
                stk_end[sp] = ea;
                sp++;
            }
            while (sp && stk_end[sp - 1] <= b)
                sp--;
            if (!sp)
                continue;
            if (!ast_u32_push(&buf, &len, &cap, stk[sp - 1]) || !ast_u32_push(&buf, &len, &cap, b)) {
                rc = DYN_AST_ENOMEM;
                goto fail;
            }
            if ((len >> 1) == limit)
                break;
        }
    } else {
        for (ib = 0; ib < nb; ib++) {
            uint32_t b = B[ib], j;
            if (stop && !(steps++ & 4095u) && stop(stop_ud)) {
                rc = DYN_AST_ECANCEL;
                goto fail;
            }
            while (ia < na && A[ia] < b) {
                uint32_t a = A[ia++], ea = end[a];
                if (ea <= b)
                    continue;
                while (sp && stk_end[sp - 1] <= a)
                    sp--;
                if (sp == stk_cap && !ast_join_grow_stk(&stk, &stk_end, &stk_cap, stk_inline, end_inline)) {
                    rc = DYN_AST_ENOMEM;
                    goto fail;
                }
                stk[sp] = a;
                stk_end[sp] = ea;
                sp++;
            }
            while (sp && stk_end[sp - 1] <= b)
                sp--;
            for (j = 0; j < sp; j++) {
                if (stop && !(steps++ & 4095u) && stop(stop_ud)) {
                    rc = DYN_AST_ECANCEL;
                    goto fail;
                }
                if (!ast_u32_push(&buf, &len, &cap, stk[j]) || !ast_u32_push(&buf, &len, &cap, b)) {
                    rc = DYN_AST_ENOMEM;
                    goto fail;
                }
                if ((len >> 1) == limit)
                    goto done;
            }
        }
    }
done:
    if (stk != stk_inline) {
        dyn_ds_free(stk);
        dyn_ds_free(stk_end);
    }
    *out = buf;
    *npairs = len >> 1;
    return DYN_AST_OK;
fail:
    if (stk != stk_inline) {
        dyn_ds_free(stk);
        dyn_ds_free(stk_end);
    }
    dyn_ds_free(buf);
    return rc;
}

size_t dyn_ast_memory(const dyn_ast_t* t)
{
    size_t n = t->n, per = 2 + 4 * 5;
    if (t->role)
        per += 1;
    if (t->tok)
        per += 8;
    if (t->value)
        per += 4;
    return sizeof(*t) + n * per + ((size_t)t->nkinds + 1) * 4;
}

static int ast_col_eq(const void* a, const void* b, size_t bytes)
{
    if (!a || !b)
        return a == b;
    return memcmp(a, b, bytes) == 0;
}

int dyn_ast_equals(const dyn_ast_t* a, const dyn_ast_t* b)
{
    size_t n = a->n;
    if (a->n != b->n || a->nkinds != b->nkinds || a->nroles != b->nroles)
        return 0;
    return ast_col_eq(a->kind, b->kind, n * 2) && ast_col_eq(a->role, b->role, n) && ast_col_eq(a->end, b->end, n * 4)
        && ast_col_eq(a->tok, b->tok, n * 4) && ast_col_eq(a->tok_end, b->tok_end, n * 4)
        && ast_col_eq(a->value, b->value, n * 4) && ast_col_eq(a->orig, b->orig, n * 4);
}

dyn_ast_t* dyn_ast_clone(const dyn_ast_t* t)
{
    dyn_ast_input in;
    dyn_ast_t* c = NULL;
    memset(&in, 0, sizeof(in));
    in.n = t->n;
    in.nkinds = t->nkinds;
    in.nroles = t->nroles;
    in.kind = t->kind;
    in.role = t->role;
    in.tok = t->tok;
    in.tok_end = t->tok_end;
    in.value = t->value;
    if (dyn_ast_from_preorder(&in, t->end, NULL, &c) != DYN_AST_OK)
        return NULL;
    memcpy(c->orig, t->orig, sizeof(uint32_t) * t->n);
    return c;
}
