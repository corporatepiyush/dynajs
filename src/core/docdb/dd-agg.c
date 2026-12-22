#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "dd-agg.h"
#include "../dyn-harden.h"
#include "../dyn-par.h"
#include "../dyn-sat.h"

enum {
    S_MATCH = 1,
    S_PROJECT,
    S_ADDFIELDS,
    S_UNSET,
    S_UNWIND,
    S_GROUP,
    S_SORT,
    S_LIMIT,
    S_SKIP,
    S_COUNT,
    S_LOOKUP,
    S_GRAPHLOOKUP,
    S_FACET,
    S_REPLACEROOT,
};

enum { A_SUM = 1,
    A_AVG,
    A_MIN,
    A_MAX,
    A_FIRST,
    A_LAST,
    A_PUSH,
    A_ADDTOSET,
    A_STDDEVPOP,
    A_STDDEVSAMP };

typedef struct rchunk {
    struct rchunk* next;
    size_t used, cap;
    uint8_t data[] DYN_COUNTED_BY(cap);
} rchunk;

struct dd_rows {
    const uint8_t** p;
    rchunk* chunks;
    rchunk* tail;
    uint32_t n, cap;
    dd_view view;
    uint32_t* ids;
    uint32_t ids_cap;
    int has_view;
};

typedef struct ag_node {
    char* name;
    struct ag_node* kids;
    uint32_t nlen;
    uint32_t nkids;
    uint32_t kcap;
    int leaf;
} ag_node;

typedef struct {
    char* name;
    dd_xn* arg;
    uint32_t nlen;
    int op;
} ag_acc;

typedef struct ag_stage {
    uint64_t n;
    dd_xn** ex;
    dd_xn* expr;
    ag_acc* acc;
    char* name;
    size_t name_n;
    char* from;
    size_t from_n;
    char* depth_field;
    size_t depth_n;
    struct dd_agg** facets;
    char** fnames;
    uint32_t* fnlens;
    uint8_t* bspec;
    dyn_bson_val* bounds;
    uint8_t* spec;
    dyn_bson_val defv;
    dd_filter f;
    dd_proj proj;
    dd_sort sort;
    dd_path path;
    dd_path local, foreign;
    ag_node tree;
    int kind;
    int has_f;
    int has_proj;
    int nex, ex_cap;
    int id_mode;
    int has_path;
    int has_index;
    int preserve;
    int nacc, acc_cap;
    int has_sort;
    int has_lf;
    int has_max_depth;
    int nfacets, fac_cap;
    int nbounds, bounds_cap;
    int bucket;
    int has_def;
} ag_stage;

struct dd_agg {
    ag_stage* st;
    char** lnames;
    size_t* llens;
    void* re_opaque;
    uint64_t pskip, plimit;
    const uint8_t* lmatch;
    const uint8_t* lsort;
    int n, st_cap;
    int nl, ln_cap;
    int has_regex;
    int prefix;
    dd_col_ent* group_col;
    const uint32_t* group_ids;
    uint32_t group_nids;
};

typedef struct {
    const dd_agg_source* srcs;
    int nsrc;
    int has_regex;
    dd_err* e;
    dd_xctx x;
    dyn_bson_w w, w2;
    dyn_ks_buf kb;
    dd_col_ent* group_col;
    const uint32_t* group_ids;
    uint32_t group_nids;
} ag_run;

static dd_rows* rows_new(void)
{
    return calloc(1, sizeof(dd_rows));
}

void dd_rows_free(dd_rows* r)
{
    rchunk* c;
    if (!r)
        return;
    c = r->chunks;
    while (c) {
        rchunk* nx = c->next;
        free(c);
        c = nx;
    }
    free(r->p);
    free(r->ids);
    free(r);
}

uint32_t dd_rows_count(const dd_rows* r)
{
    return r ? r->n : 0;
}

const uint8_t* dd_rows_at(const dd_rows* r, uint32_t i)
{
    return r && i < r->n ? r->p[i] : NULL;
}

static int rows_reserve(dd_rows* r, uint32_t need)
{
    uint32_t nc;
    const uint8_t** np;
    size_t bytes = 0;
    if (need <= r->cap)
        return 0;
    nc = r->cap ? r->cap : 64u;
    while (nc < need) {
        if (nc > UINT32_MAX / 2u) {
            nc = need;
            break;
        }
        nc *= 2u;
    }
    if (DYN_CKD_MUL(&bytes, (size_t)nc, sizeof *np))
        return -1;
    np = realloc(r->p, bytes);
    if (!np)
        return -1;
    r->p = np;
    r->cap = nc;
    return 0;
}

static int rows_push(dd_rows* r, const uint8_t* d)
{
    if (r->n == UINT32_MAX)
        return -1;
    if (r->n == r->cap && rows_reserve(r, r->n + 1u) < 0)
        return -1;
    r->p[r->n++] = d;
    return 0;
}

static int rows_push_copy(dd_rows* r, const uint8_t* p, size_t n)
{
    rchunk* c = r->chunks;
    uint8_t* d;
    if (!c || c->cap - c->used < n) {
        size_t cap = n > (256u << 10) ? n : (256u << 10);
        c = malloc(sizeof *c + cap);
        if (!c)
            return -1;
        c->cap = cap;
        c->used = 0;
        c->next = r->chunks;
        r->chunks = c;
        if (!r->tail)
            r->tail = c;
    }
    d = c->data + c->used;
    memcpy(d, p, n);
    c->used += n;
    return rows_push(r, d);
}

static void rows_adopt(dd_rows* restrict dst, dd_rows* restrict src)
{
    if (!src->chunks)
        return;
    src->tail->next = dst->chunks;
    dst->chunks = src->chunks;
    if (!dst->tail)
        dst->tail = src->tail;
    src->chunks = NULL;
    src->tail = NULL;
}

static int rows_reserve_ids(dd_rows* r, uint32_t need)
{
    uint32_t nc;
    uint32_t* np;
    size_t bytes = 0;
    if (need <= r->ids_cap)
        return 0;
    nc = r->ids_cap ? r->ids_cap : 64u;
    while (nc < need) {
        if (nc > UINT32_MAX / 2u) {
            nc = need;
            break;
        }
        nc *= 2u;
    }
    if (DYN_CKD_MUL(&bytes, (size_t)nc, sizeof *np))
        return -1;
    np = realloc(r->ids, bytes);
    if (!np)
        return -1;
    r->ids = np;
    r->ids_cap = nc;
    return 0;
}

static int rows_push_id(dd_rows* r, uint32_t id)
{
    if (r->n == UINT32_MAX)
        return -1;
    if (r->n == r->ids_cap && rows_reserve_ids(r, r->n + 1u) < 0)
        return -1;
    r->ids[r->n++] = id;
    return 0;
}

typedef struct {
    const dd_rows* r;
    dd_view_rc_t vrc;
} rows_reader_t;

static inline void rows_reader_init(rows_reader_t* rr, const dd_rows* r)
{
    rr->r = r;
    if (r->has_view)
        dd_view_rc_init(&rr->vrc, r->view);
    else
        memset(&rr->vrc, 0, sizeof rr->vrc);
}

static inline void rows_reader_release(rows_reader_t* rr)
{
    if (rr->r && rr->r->has_view)
        dd_view_rc_release(&rr->vrc);
}

static inline const uint8_t* rows_reader_get(rows_reader_t* rr, uint32_t i, const uint8_t** fidx, uint16_t* boff)
{
    if (fidx)
        *fidx = NULL;
    if (boff)
        *boff = 0u;
    if (!rr->r->has_view)
        return rr->r->p[i];
    return dd_view_rc_get_fidx(&rr->vrc, rr->r->ids[i], NULL, fidx, boff);
}

static int rows_materialize(dd_rows* r, dd_err* e)
{
    uint32_t i, n;
    dd_view_rc_t vrc;
    uint32_t* ids;
    if (!r->has_view)
        return 0;
    n = r->n;
    ids = r->ids;
    r->ids = NULL;
    r->ids_cap = 0u;
    r->n = 0u;
    r->has_view = 0;
    if (n && rows_reserve(r, n) < 0) {
        free(ids);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    dd_view_rc_init(&vrc, r->view);
    for (i = 0u; i < n; i++) {
        uint32_t len = 0u;
        const uint8_t* doc = dd_view_rc_get(&vrc, ids[i], &len);
        if (doc && rows_push_copy(r, doc, len) < 0) {
            dd_view_rc_release(&vrc);
            free(ids);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
    }
    dd_view_rc_release(&vrc);
    free(ids);
    return 0;
}

static void node_free(ag_node* n)
{
    uint32_t i;
    for (i = 0; i < n->nkids; i++)
        node_free(&n->kids[i]);
    free(n->kids);
    free(n->name);
}

static int path_ok(const char* s, size_t n)
{
    size_t i, start = 0;
    if (n == 0 || s[0] == '$' || memchr(s, 0, n))
        return 0;
    for (i = 0; i <= n; i++) {
        if (i == n || s[i] == '.') {
            if (i == start)
                return 0;
            start = i + 1;
        }
    }
    return 1;
}

static int tree_add(ag_node* root, const char* s, size_t n, int leaf, const char* who, dd_err* e)
{
    ag_node* cur = root;
    size_t start = 0, i;
    if (!path_ok(s, n))
        return dd_fail(e, 40352, "%s: FieldPath '%.*s' must not be empty, start with '$' or contain an empty part or a NUL byte", who, (int)n, s);
    for (i = 0; i <= n; i++) {
        uint32_t k;
        ag_node* nk;
        if (i < n && s[i] != '.')
            continue;
        if (cur->leaf >= 0 && cur != root)
            return dd_fail(e, 31250, "%s: path collision at %.*s", who, (int)n, s);
        for (k = 0; k < cur->nkids; k++)
            if (cur->kids[k].nlen == i - start && memcmp(cur->kids[k].name, s + start, i - start) == 0)
                break;
        if (k == cur->nkids) {
            if (cur->nkids == cur->kcap) {
                uint32_t ncap = cur->kcap ? (cur->kcap <= UINT32_MAX / 2u ? cur->kcap * 2u : 0u) : 4u;
                size_t bytes = 0;
                if (!ncap || DYN_CKD_MUL(&bytes, (size_t)ncap, sizeof *nk))
                    return dd_fail(e, DD_E_OOM, "out of memory");
                nk = realloc(cur->kids, bytes);
                if (!nk)
                    return dd_fail(e, DD_E_OOM, "out of memory");
                cur->kids = nk;
                cur->kcap = ncap;
            }
            nk = cur->kids;
            memset(&nk[k], 0, sizeof nk[k]);
            nk[k].leaf = -1;
            nk[k].name = malloc(i - start + 1);
            if (!nk[k].name)
                return dd_fail(e, DD_E_OOM, "out of memory");
            memcpy(nk[k].name, s + start, i - start);
            nk[k].name[i - start] = 0;
            nk[k].nlen = (uint32_t)(i - start);
            cur->nkids++;
        } else if (i == n || cur->kids[k].leaf >= 0) {
            return dd_fail(e, 31250, "%s: path collision at %.*s", who, (int)n, s);
        }
        cur = &cur->kids[k];
        start = i + 1;
    }
    cur->leaf = leaf;
    return 0;
}

static void write_tree(dyn_bson_w* w, const ag_node* n, const uint8_t* doc, const dd_xv* vals, const dd_xctx* c);

static void write_node_fresh(dyn_bson_w* w, const ag_node* k, const char* key, size_t klen, int idx, const dd_xv* vals,
    const dd_xctx* c)
{
    if (k->leaf >= 0) {
        dyn_bson_val v = dd_xv_val(c, &vals[k->leaf]);
        if (v.type == 0)
            return;
        if (idx >= 0) {
            dyn_bson_w_index_key(w, v.type, (uint32_t)idx);
            dyn_bson_w_bytes(w, v.val, v.vlen);
        } else {
            dyn_bson_w_value(w, key, klen, v);
        }
        return;
    }
    if (idx >= 0) {
        dyn_bson_w_index_key(w, DYN_BSON_DOC, (uint32_t)idx);
        dyn_bson_w_doc_begin(w);
    } else {
        dyn_bson_w_sub_begin(w, DYN_BSON_DOC, key, klen);
    }
    write_tree(w, k, NULL, vals, c);
    dyn_bson_w_doc_end(w);
}

static void write_tree(dyn_bson_w* w, const ag_node* n, const uint8_t* doc, const dd_xv* vals, const dd_xctx* c)
{
    uint8_t seen_small[64];
    uint8_t* seen = n->nkids <= 64 ? seen_small : calloc(n->nkids, 1);
    uint32_t k;
    if (!seen) {
        w->oom = 1;
        return;
    }
    memset(seen, 0, n->nkids <= 64 ? 64 : 0);
    if (doc) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, doc, dyn_bson_rd32(doc));
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_val v = dyn_bson_iter_val(&it);
            for (k = 0; k < n->nkids; k++)
                if (n->kids[k].nlen == it.klen && memcmp(n->kids[k].name, it.key, it.klen) == 0)
                    break;
            if (k == n->nkids) {
                dyn_bson_w_value(w, it.key, it.klen, v);
                continue;
            }
            seen[k] = 1;
            if (n->kids[k].leaf >= 0) {
                write_node_fresh(w, &n->kids[k], it.key, it.klen, -1, vals, c);
            } else if (v.type == DYN_BSON_DOC) {
                dyn_bson_w_sub_begin(w, DYN_BSON_DOC, it.key, it.klen);
                write_tree(w, &n->kids[k], v.val, vals, c);
                dyn_bson_w_doc_end(w);
            } else if (v.type == DYN_BSON_ARRAY) {
                dyn_bson_iter ai;
                uint32_t idx = 0;
                dyn_bson_w_sub_begin(w, DYN_BSON_ARRAY, it.key, it.klen);
                dyn_bson_iter_init(&ai, v.val, v.vlen);
                while (dyn_bson_iter_next(&ai) > 0) {
                    dyn_bson_val el = dyn_bson_iter_val(&ai);
                    if (el.type == DYN_BSON_DOC) {
                        dyn_bson_w_index_key(w, DYN_BSON_DOC, idx++);
                        dyn_bson_w_doc_begin(w);
                        write_tree(w, &n->kids[k], el.val, vals, c);
                        dyn_bson_w_doc_end(w);
                    } else {
                        write_node_fresh(w, &n->kids[k], NULL, 0, (int)idx++, vals, c);
                    }
                }
                dyn_bson_w_doc_end(w);
            } else {
                write_node_fresh(w, &n->kids[k], it.key, it.klen, -1, vals, c);
            }
        }
    }
    for (k = 0; k < n->nkids; k++)
        if (!seen[k])
            write_node_fresh(w, &n->kids[k], n->kids[k].name, n->kids[k].nlen, -1, vals, c);
    if (seen != seen_small)
        free(seen);
}

static void stage_free(ag_stage* s)
{
    int i;
    if (s->has_f)
        dd_filter_free(&s->f);
    if (s->has_proj)
        dd_proj_free(&s->proj);
    node_free(&s->tree);
    for (i = 0; i < s->nex; i++)
        dd_expr_free(s->ex[i]);
    free(s->ex);
    dd_expr_free(s->expr);
    if (s->has_path)
        dd_path_free(&s->path);
    for (i = 0; i < s->nacc; i++) {
        free(s->acc[i].name);
        dd_expr_free(s->acc[i].arg);
    }
    free(s->acc);
    if (s->has_sort)
        dd_sort_free(&s->sort);
    free(s->name);
    free(s->from);
    free(s->depth_field);
    if (s->has_lf) {
        dd_path_free(&s->local);
        dd_path_free(&s->foreign);
    }
    for (i = 0; i < s->nfacets; i++) {
        dd_agg_free(s->facets[i]);
        free(s->fnames[i]);
    }
    free(s->facets);
    free(s->fnames);
    free(s->fnlens);
    free(s->bspec);
    free(s->bounds);
    free(s->spec);
}

void dd_agg_free(dd_agg* a)
{
    int i;
    if (!a)
        return;
    for (i = 0; i < a->n; i++)
        stage_free(&a->st[i]);
    free(a->st);
    for (i = 0; i < a->nl; i++)
        free(a->lnames[i]);
    free(a->lnames);
    free(a->llens);
    free(a);
}

static int cap_next_int(int cur, int init)
{
    if (cur <= 0)
        return init;
    return cur <= INT_MAX / 2 ? cur * 2 : 0;
}

static ag_stage* new_stage(dd_agg* a, int kind)
{
    if (a->n == a->st_cap) {
        int ncap = cap_next_int(a->st_cap, 4);
        size_t bytes = 0;
        ag_stage* ns;
        if (!ncap || DYN_CKD_MUL(&bytes, (size_t)ncap, sizeof *ns))
            return NULL;
        ns = realloc(a->st, bytes);
        if (!ns)
            return NULL;
        a->st = ns;
        a->st_cap = ncap;
    }
    memset(&a->st[a->n], 0, sizeof a->st[a->n]);
    a->st[a->n].kind = kind;
    a->st[a->n].tree.leaf = -1;
    return &a->st[a->n++];
}

static int add_expr(dd_agg* a, ag_stage* s, dyn_bson_val v, dd_err* e)
{
    dd_xn* x = NULL;
    if (dd_expr_compile_re(&x, v, a->re_opaque, &a->has_regex, e) < 0)
        return -1;
    if (s->nex == s->ex_cap) {
        int ncap = cap_next_int(s->ex_cap, 4);
        size_t bytes = 0;
        dd_xn** nx;
        if (!ncap || DYN_CKD_MUL(&bytes, (size_t)ncap, sizeof *nx) || !(nx = realloc(s->ex, bytes))) {
            dd_expr_free(x);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
        s->ex = nx;
        s->ex_cap = ncap;
    }
    s->ex[s->nex] = x;
    return s->nex++;
}

static int is_flag(dyn_bson_val v)
{
    return dyn_bson_is_number(v.type) || v.type == DYN_BSON_BOOL;
}

static int is_leaf_spec(dyn_bson_val v)
{
    dyn_bson_iter it;
    if (v.type != DYN_BSON_DOC)
        return 1;
    dyn_bson_iter_init(&it, v.val, v.vlen);
    if (dyn_bson_iter_next(&it) <= 0)
        return 1;
    return it.klen > 0 && it.key[0] == '$';
}

typedef struct {
    dd_agg* a;
    ag_stage* s;
    dyn_bson_w* pure;
    int inc, exc, id_flag, computed;
    int allow_flags;
    const char* who;
    dd_err* e;
} flat_ctx;

static int flatten(flat_ctx* fc, const uint8_t* doc, const char* prefix, size_t plen)
{
    dyn_bson_iter it;
    char buf[1024] DD_SCRATCH;
    dyn_bson_iter_init(&it, doc, dyn_bson_rd32(doc));
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val v = dyn_bson_iter_val(&it);
        size_t n = plen ? plen + 1 + it.klen : it.klen;
        if (n >= sizeof buf)
            return dd_fail(fc->e, DD_E_BADVALUE, "%s: field path too long", fc->who);
        if (plen) {
            memcpy(buf, prefix, plen);
            buf[plen] = '.';
            memcpy(buf + plen + 1, it.key, it.klen);
        } else {
            memcpy(buf, it.key, it.klen);
        }
        buf[n] = 0;
        if (!path_ok(buf, n))
            return dd_fail(fc->e, 40352, "%s: FieldPath '%s' must not be empty, start with '$' or contain an empty part", fc->who, buf);
        if (fc->allow_flags && is_flag(v)) {
            int on = v.type == DYN_BSON_BOOL ? v.val[0] != 0 : dyn_bson_num_f64(v) != 0;
            if (n == 3 && memcmp(buf, "_id", 3) == 0)
                fc->id_flag = on ? 1 : 0;
            else if (on)
                fc->inc = 1;
            else
                fc->exc = 1;
            if (on || n != 3 || memcmp(buf, "_id", 3) != 0) {
                if (on)
                    dyn_bson_w_int32(fc->pure, buf, n, 1);
                else
                    dyn_bson_w_int32(fc->pure, buf, n, 0);
            }
            continue;
        }
        if (!is_leaf_spec(v)) {
            if (flatten(fc, v.val, buf, n) < 0)
                return -1;
            continue;
        }
        {
            int ix = add_expr(fc->a, fc->s, v, fc->e);
            if (ix < 0 || tree_add(&fc->s->tree, buf, n, ix, fc->who, fc->e) < 0)
                return -1;
            fc->computed = 1;
        }
    }
    return 0;
}

static int compile_project(dd_agg* a, ag_stage* s, dyn_bson_val v, dd_err* e)
{
    flat_ctx fc;
    dyn_bson_w pure;
    int rc = 0;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 15969, "$project specification must be an object");
    memset(&fc, 0, sizeof fc);
    fc.a = a;
    fc.s = s;
    fc.pure = &pure;
    fc.id_flag = -1;
    fc.allow_flags = 1;
    fc.who = "$project";
    fc.e = e;
    dyn_bson_w_init(&pure);
    dyn_bson_w_doc_begin(&pure);
    if (flatten(&fc, v.val, NULL, 0) < 0) {
        dyn_bson_w_free(&pure);
        return -1;
    }
    if (fc.id_flag == 0)
        dyn_bson_w_int32(&pure, "_id", 3, 0);
    dyn_bson_w_doc_end(&pure);
    if (pure.oom) {
        dyn_bson_w_free(&pure);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    if (!fc.inc && !fc.exc && !fc.computed && fc.id_flag < 0) {
        dyn_bson_w_free(&pure);
        return dd_fail(e, 51272, "$project specification must have at least one field");
    }
    if ((fc.inc || fc.computed) && fc.exc) {
        dyn_bson_w_free(&pure);
        return dd_fail(e, 31254, "Invalid $project :: caused by :: Cannot do exclusion on a field in inclusion projection");
    }
    s->id_mode = fc.id_flag;
    if (fc.inc || fc.exc || (!fc.computed && fc.id_flag == 0)) {
        rc = dd_proj_parse(&s->proj, pure.p, e);
        if (rc == 0)
            s->has_proj = 1;
    }
    dyn_bson_w_free(&pure);
    return rc;
}

static int compile_addfields(dd_agg* a, ag_stage* s, dyn_bson_val v, const char* who, dd_err* e)
{
    flat_ctx fc;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 40272, "%s specification stage must be an object", who);
    memset(&fc, 0, sizeof fc);
    fc.a = a;
    fc.s = s;
    fc.who = who;
    fc.e = e;
    return flatten(&fc, v.val, NULL, 0);
}

static int compile_unset(ag_stage* s, dyn_bson_val v, dd_err* e)
{
    dyn_bson_w w;
    int n = 0, rc;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    if (v.type == DYN_BSON_STRING) {
        size_t l = dyn_bson_rd32(v.val) - 1;
        if (!path_ok((const char*)v.val + 4, l)) {
            dyn_bson_w_free(&w);
            return dd_fail(e, 40352, "$unset: invalid field path");
        }
        dyn_bson_w_int32(&w, (const char*)v.val + 4, l, 0);
        n = 1;
    } else if (v.type == DYN_BSON_ARRAY) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, v.val, v.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_val el = dyn_bson_iter_val(&it);
            size_t l;
            if (el.type != DYN_BSON_STRING) {
                dyn_bson_w_free(&w);
                return dd_fail(e, 31120, "$unset specification must be a string or an array containing only string values");
            }
            l = dyn_bson_rd32(el.val) - 1;
            if (!path_ok((const char*)el.val + 4, l)) {
                dyn_bson_w_free(&w);
                return dd_fail(e, 40352, "$unset: invalid field path");
            }
            dyn_bson_w_int32(&w, (const char*)el.val + 4, l, 0);
            n++;
        }
    }
    dyn_bson_w_doc_end(&w);
    if (n == 0) {
        dyn_bson_w_free(&w);
        return dd_fail(e, 31119, "$unset specification must be a string or an array with at least one field");
    }
    if (w.oom) {
        dyn_bson_w_free(&w);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    rc = dd_proj_parse(&s->proj, w.p, e);
    if (rc == 0)
        s->has_proj = 1;
    dyn_bson_w_free(&w);
    return rc;
}

static int str_val(dyn_bson_val v, const char** s, size_t* n)
{
    if (v.type != DYN_BSON_STRING)
        return 0;
    *s = (const char*)v.val + 4;
    *n = dyn_bson_rd32(v.val) - 1;
    return 1;
}

static int dupn(char** out, const char* s, size_t n)
{
    *out = malloc(n + 1);
    if (!*out)
        return -1;
    memcpy(*out, s, n);
    (*out)[n] = 0;
    return 0;
}

static int compile_unwind(ag_stage* s, dyn_bson_val v, dd_err* e)
{
    const char* p;
    size_t pn;
    dyn_bson_val pv = v, iv, nv;
    if (v.type == DYN_BSON_DOC) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, v.val, v.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            if (!((it.klen == 4 && memcmp(it.key, "path", 4) == 0) || (it.klen == 17 && memcmp(it.key, "includeArrayIndex", 17) == 0)
                    || (it.klen == 26 && memcmp(it.key, "preserveNullAndEmptyArrays", 26) == 0)))
                return dd_fail(e, 28811, "unrecognized option to $unwind stage: %.*s", (int)it.klen, it.key);
        }
        if (!dyn_bson_find(v.val, "path", 4, &pv))
            return dd_fail(e, 28812, "no path specified to $unwind stage");
        if (dyn_bson_find(v.val, "preserveNullAndEmptyArrays", 26, &nv)) {
            if (nv.type != DYN_BSON_BOOL)
                return dd_fail(e, 28809, "expected a boolean for the preserveNullAndEmptyArrays option to $unwind stage");
            s->preserve = nv.val[0] != 0;
        }
        if (dyn_bson_find(v.val, "includeArrayIndex", 17, &iv)) {
            const char* is;
            size_t in;
            if (!str_val(iv, &is, &in) || in == 0 || is[0] == '$' || !path_ok(is, in))
                return dd_fail(e, 28810, "includeArrayIndex must be a non-empty string field path not starting with '$'");
            s->has_index = 1;
            if (dupn(&s->name, is, in) < 0)
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->name_n = in;
        }
    } else if (v.type != DYN_BSON_STRING) {
        return dd_fail(e, 15981, "expected either a string or an object as specification for $unwind stage");
    }
    if (!str_val(pv, &p, &pn))
        return dd_fail(e, 28808, "expected a string as the path for $unwind stage");
    if (pn < 2 || p[0] != '$' || !path_ok(p + 1, pn - 1))
        return dd_fail(e, 28818, "path option to $unwind stage should be prefixed with a '$': %.*s", (int)pn, p);
    if (dd_path_parse(&s->path, p + 1, pn - 1, e) < 0)
        return -1;
    s->has_path = 1;
    if (tree_add(&s->tree, p + 1, pn - 1, 0, "$unwind", e) < 0)
        return -1;
    if (s->has_index && tree_add(&s->tree, s->name, s->name_n, 1, "$unwind", e) < 0)
        return -1;
    return 0;
}

static const struct {
    const char* name;
    int op;
} ACCS[] = {
    { "$sum", A_SUM },
    { "$avg", A_AVG },
    { "$min", A_MIN },
    { "$max", A_MAX },
    { "$first", A_FIRST },
    { "$last", A_LAST },
    { "$push", A_PUSH },
    { "$addToSet", A_ADDTOSET },
    { "$stdDevPop", A_STDDEVPOP },
    { "$stdDevSamp", A_STDDEVSAMP },
    { "$count", A_SUM },
};

static int compile_accs(dd_agg* a, ag_stage* s, const uint8_t* doc, int skip_id, const char* who, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_iter_init(&it, doc, dyn_bson_rd32(doc));
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val v = dyn_bson_iter_val(&it), arg;
        dyn_bson_iter ai;
        ag_acc* na;
        size_t i;
        int k;
        if (skip_id && it.klen == 3 && memcmp(it.key, "_id", 3) == 0)
            continue;
        if (it.klen == 0 || memchr(it.key, '.', it.klen) || it.key[0] == '$')
            return dd_fail(e, 40235, "%s: the field name '%.*s' cannot be an operator name or contain '.'", who, (int)it.klen, it.key);
        if (v.type != DYN_BSON_DOC)
            return dd_fail(e, 40234, "%s: the field '%.*s' must be an accumulator object", who, (int)it.klen, it.key);
        dyn_bson_iter_init(&ai, v.val, v.vlen);
        if (dyn_bson_iter_next(&ai) <= 0)
            return dd_fail(e, 40234, "%s: the field '%.*s' must be an accumulator object", who, (int)it.klen, it.key);
        for (i = 0; i < sizeof ACCS / sizeof ACCS[0]; i++)
            if (strlen(ACCS[i].name) == ai.klen && memcmp(ACCS[i].name, ai.key, ai.klen) == 0)
                break;
        if (i == sizeof ACCS / sizeof ACCS[0])
            return dd_fail(e, 15952, "unknown group operator '%.*s'", (int)ai.klen, ai.key);
        arg = dyn_bson_iter_val(&ai);
        if (dyn_bson_iter_next(&ai) > 0)
            return dd_fail(e, 40238, "%s: the field '%.*s' must specify one accumulator", who, (int)it.klen, it.key);
        for (k = 0; k < s->nacc; k++)
            if (s->acc[k].nlen == it.klen && memcmp(s->acc[k].name, it.key, it.klen) == 0)
                return dd_fail(e, 16406, "duplicate field name specified in object literal: %.*s", (int)it.klen, it.key);
        if (s->nacc == s->acc_cap) {
            int ncap = cap_next_int(s->acc_cap, 4);
            size_t bytes = 0;
            if (!ncap || DYN_CKD_MUL(&bytes, (size_t)ncap, sizeof *na) || !(na = realloc(s->acc, bytes)))
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->acc = na;
            s->acc_cap = ncap;
        }
        na = s->acc;
        memset(&na[s->nacc], 0, sizeof na[s->nacc]);
        if (dupn(&na[s->nacc].name, it.key, it.klen) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        na[s->nacc].nlen = (uint32_t)it.klen;
        na[s->nacc].op = ACCS[i].op;
        s->nacc++;
        if (ACCS[i].name[1] == 'c') {
            static const uint8_t one[4] = { 1, 0, 0, 0 };
            dyn_bson_val ov = { DYN_BSON_INT32, one, 4 };
            dyn_bson_iter ci;
            dyn_bson_iter_init(&ci, arg.val, arg.vlen);
            if (arg.type != DYN_BSON_DOC || dyn_bson_iter_next(&ci) > 0)
                return dd_fail(e, 40181, "$count takes no arguments, i.e. $count: {}");
            arg = ov;
        } else if (arg.type == DYN_BSON_ARRAY) {
            return dd_fail(e, 40237, "The %s accumulator is a unary operator", ACCS[i].name);
        }
        if (dd_expr_compile_re(&na[s->nacc - 1].arg, arg, a->re_opaque, &a->has_regex, e) < 0)
            return -1;
    }
    return 0;
}

static int compile_group(dd_agg* a, ag_stage* s, dyn_bson_val v, dd_err* e)
{
    dyn_bson_val id;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 15947, "a group's fields must be specified in an object");
    if (!dyn_bson_find(v.val, "_id", 3, &id))
        return dd_fail(e, 15955, "a group specification must include an _id");
    if (dd_expr_compile_re(&s->expr, id, a->re_opaque, &a->has_regex, e) < 0)
        return -1;
    return compile_accs(a, s, v.val, 1, "$group", e);
}

static int compile_bucket(dd_agg* a, ag_stage* s, dyn_bson_val v, dd_err* e)
{
    dyn_bson_val gb, bd, def, out;
    dyn_bson_iter it;
    int i;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 40201, "Argument to $bucket stage must be an object");
    dyn_bson_iter_init(&it, v.val, v.vlen);
    while (dyn_bson_iter_next(&it) > 0)
        if (!((it.klen == 7 && memcmp(it.key, "groupBy", 7) == 0) || (it.klen == 10 && memcmp(it.key, "boundaries", 10) == 0)
                || (it.klen == 7 && memcmp(it.key, "default", 7) == 0) || (it.klen == 6 && memcmp(it.key, "output", 6) == 0)))
            return dd_fail(e, 40197, "Unrecognized option to $bucket: %.*s", (int)it.klen, it.key);
    if (!dyn_bson_find(v.val, "groupBy", 7, &gb) || !dyn_bson_find(v.val, "boundaries", 10, &bd))
        return dd_fail(e, 40198, "$bucket requires 'groupBy' and 'boundaries' to be specified");
    if (bd.type != DYN_BSON_ARRAY)
        return dd_fail(e, 40200, "The $bucket 'boundaries' field must be an array");
    s->bucket = 1;
    s->bspec = malloc(v.vlen);
    if (!s->bspec)
        return dd_fail(e, DD_E_OOM, "out of memory");
    memcpy(s->bspec, v.val, v.vlen);
    dyn_bson_find(s->bspec, "boundaries", 10, &bd);
    dyn_bson_iter_init(&it, bd.val, bd.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        if (s->nbounds == s->bounds_cap) {
            int ncap = cap_next_int(s->bounds_cap, 8);
            size_t bytes = 0;
            dyn_bson_val* nb;
            if (!ncap || DYN_CKD_MUL(&bytes, (size_t)ncap, sizeof *nb) || !(nb = realloc(s->bounds, bytes)))
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->bounds = nb;
            s->bounds_cap = ncap;
        }
        s->bounds[s->nbounds++] = dyn_bson_iter_val(&it);
    }
    if (s->nbounds < 2)
        return dd_fail(e, 40192, "The $bucket 'boundaries' field must have at least 2 values");
    for (i = 1; i < s->nbounds; i++) {
        if (dyn_bson_canon_rank(s->bounds[i].type) != dyn_bson_canon_rank(s->bounds[0].type))
            return dd_fail(e, 40193, "All values in the $bucket 'boundaries' field must have the same type");
        if (dyn_bson_cmp(s->bounds[i - 1], s->bounds[i]) >= 0)
            return dd_fail(e, 40194, "The $bucket 'boundaries' field must be sorted in ascending order");
    }
    if (dyn_bson_find(s->bspec, "default", 7, &def)) {
        if (dyn_bson_canon_rank(def.type) == dyn_bson_canon_rank(s->bounds[0].type) && dyn_bson_cmp(def, s->bounds[0]) >= 0
            && dyn_bson_cmp(def, s->bounds[s->nbounds - 1]) < 0)
            return dd_fail(e, 40199, "The $bucket 'default' field must be less than the lowest boundary or greater than or equal to the highest boundary");
        s->has_def = 1;
        s->defv = def;
    }
    if (dd_expr_compile_re(&s->expr, gb, a->re_opaque, &a->has_regex, e) < 0)
        return -1;
    if (dyn_bson_find(s->bspec, "output", 6, &out)) {
        if (out.type != DYN_BSON_DOC)
            return dd_fail(e, 40196, "The $bucket 'output' field must be an object");
        return compile_accs(a, s, out.val, 0, "$bucket", e);
    } else {
        static const uint8_t cnt[] = { 27, 0, 0, 0, 3, 'c', 'o', 'u', 'n', 't', 0, 15, 0, 0, 0, 0x10, '$', 's', 'u', 'm', 0, 1, 0, 0, 0, 0, 0 };
        return compile_accs(a, s, cnt, 0, "$bucket", e);
    }
}

static int parse_count(dyn_bson_val v, uint64_t* out, int positive, dd_err* e)
{
    double d;
    if (!dyn_bson_is_number(v.type))
        return dd_fail(e, positive ? 15957 : 15972, "the %s must be specified as a number", positive ? "limit" : "skip");
    d = dyn_bson_num_f64(v);
    if (d != floor(d) || d >= 9.2e18)
        return dd_fail(e, positive ? 15957 : 15972, "the %s must be an integer", positive ? "limit" : "skip");
    if (positive ? d <= 0 : d < 0)
        return dd_fail(e, positive ? 15958 : 15956, positive ? "the limit must be positive" : "the skip must be non-negative");
    *out = v.type == DYN_BSON_INT64 ? dyn_bson_rd64(v.val) : (uint64_t)d;
    return 0;
}

static int add_lname(dd_agg* a, const char* s, size_t n, dd_err* e);

static int compile_lookup(dd_agg* a, ag_stage* s, dyn_bson_val v, dd_err* e)
{
    static const char* const req[] = { "from", "localField", "foreignField", "as" };
    const char* sv[4];
    size_t sn[4];
    dyn_bson_iter it;
    int i;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 40319, "the $lookup specification must be an object");
    dyn_bson_iter_init(&it, v.val, v.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        for (i = 0; i < 4; i++)
            if (strlen(req[i]) == it.klen && memcmp(req[i], it.key, it.klen) == 0)
                break;
        if (i == 4)
            return dd_fail(e, 9, "unknown argument to $lookup: %.*s (only from, localField, foreignField and as are supported)", (int)it.klen, it.key);
    }
    for (i = 0; i < 4; i++) {
        dyn_bson_val f;
        if (!dyn_bson_find(v.val, req[i], strlen(req[i]), &f))
            return dd_fail(e, i == 3 ? 40321 : 40320, "$lookup requires '%s'", req[i]);
        if (!str_val(f, &sv[i], &sn[i]) || sn[i] == 0)
            return dd_fail(e, 4570, "$lookup argument '%s' must be a non-empty string", req[i]);
    }
    if (memchr(sv[0], 0, sn[0]))
        return dd_fail(e, DD_E_BADVALUE, "$lookup argument 'from' must not contain a NUL byte");
    if (dupn(&s->from, sv[0], sn[0]) < 0 || dupn(&s->name, sv[3], sn[3]) < 0)
        return dd_fail(e, DD_E_OOM, "out of memory");
    s->from_n = sn[0];
    s->name_n = sn[3];
    if (dd_path_parse(&s->local, sv[1], sn[1], e) < 0)
        return -1;
    if (dd_path_parse(&s->foreign, sv[2], sn[2], e) < 0) {
        dd_path_free(&s->local);
        return -1;
    }
    s->has_lf = 1;
    if (tree_add(&s->tree, sv[3], sn[3], 0, "$lookup", e) < 0)
        return -1;
    return add_lname(a, sv[0], sn[0], e);
}

static int compile_graph_lookup(dd_agg* a, ag_stage* s, dyn_bson_val v, void* re_opaque, dd_err* e)
{
    static const char* const allowed[] = {
        "from", "startWith", "connectFromField", "connectToField", "as",
        "maxDepth", "depthField", "restrictSearchWithMatch",
    };
    dyn_bson_iter it;
    dyn_bson_val fv, swv, cfv, ctv, asv, mdv, dfv, rv;
    const char *from_s, *cf_s, *ct_s, *as_s;
    size_t from_n, cf_n, ct_n, as_n;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 40319, "the $graphLookup specification must be an object");
    dyn_bson_iter_init(&it, v.val, v.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        int i;
        for (i = 0; i < (int)(sizeof allowed / sizeof allowed[0]); i++)
            if (strlen(allowed[i]) == it.klen && memcmp(allowed[i], it.key, it.klen) == 0)
                break;
        if (i == (int)(sizeof allowed / sizeof allowed[0]))
            return dd_fail(e, 9, "unknown argument to $graphLookup: %.*s", (int)it.klen, it.key);
    }
    if (!dyn_bson_find(v.val, "from", 4, &fv) || !str_val(fv, &from_s, &from_n) || from_n == 0)
        return dd_fail(e, 40320, "$graphLookup requires non-empty string 'from'");
    if (memchr(from_s, 0, from_n))
        return dd_fail(e, DD_E_BADVALUE, "$graphLookup argument 'from' must not contain a NUL byte");
    if (!dyn_bson_find(v.val, "startWith", 9, &swv))
        return dd_fail(e, 40320, "$graphLookup requires 'startWith'");
    if (!dyn_bson_find(v.val, "connectFromField", 16, &cfv) || !str_val(cfv, &cf_s, &cf_n) || cf_n == 0)
        return dd_fail(e, 40320, "$graphLookup requires non-empty string 'connectFromField'");
    if (!dyn_bson_find(v.val, "connectToField", 14, &ctv) || !str_val(ctv, &ct_s, &ct_n) || ct_n == 0)
        return dd_fail(e, 40320, "$graphLookup requires non-empty string 'connectToField'");
    if (!dyn_bson_find(v.val, "as", 2, &asv) || !str_val(asv, &as_s, &as_n) || as_n == 0)
        return dd_fail(e, 40321, "$graphLookup requires non-empty string 'as'");
    if (dyn_bson_find(v.val, "maxDepth", 8, &mdv)) {
        double md;
        if (!dyn_bson_is_number(mdv.type) || !isfinite(md = dyn_bson_num_f64(mdv)) || floor(md) != md || md < 0.0)
            return dd_fail(e, DD_E_BADVALUE, "$graphLookup 'maxDepth' must be a non-negative integer");
        if (md > (double)UINT32_MAX)
            md = (double)UINT32_MAX;
        s->n = (uint64_t)md;
        s->has_max_depth = 1;
    }
    if (dyn_bson_find(v.val, "depthField", 10, &dfv)) {
        const char* ds;
        size_t dn;
        if (!str_val(dfv, &ds, &dn) || dn == 0 || ds[0] == '$' || memchr(ds, 0, dn) || memchr(ds, '.', dn)
            || (dn == 3 && memcmp(ds, "_id", 3) == 0))
            return dd_fail(e, DD_E_BADVALUE, "$graphLookup 'depthField' must be a valid field name");
        if (dupn(&s->depth_field, ds, dn) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        s->depth_n = dn;
    }
    if (dyn_bson_find(v.val, "restrictSearchWithMatch", 23, &rv)) {
        if (rv.type != DYN_BSON_DOC)
            return dd_fail(e, DD_E_BADVALUE, "$graphLookup 'restrictSearchWithMatch' must be an object");
        if (dd_filter_compile(&s->f, rv.val, re_opaque, e) < 0)
            return -1;
        s->has_f = 1;
        a->has_regex |= s->f.has_regex;
    }
    if (dupn(&s->from, from_s, from_n) < 0 || dupn(&s->name, as_s, as_n) < 0)
        return dd_fail(e, DD_E_OOM, "out of memory");
    s->from_n = from_n;
    s->name_n = as_n;
    if (dd_expr_compile_re(&s->expr, swv, a->re_opaque, &a->has_regex, e) < 0)
        return -1;
    if (dd_path_parse(&s->local, cf_s, cf_n, e) < 0)
        return -1;
    if (dd_path_parse(&s->foreign, ct_s, ct_n, e) < 0) {
        dd_path_free(&s->local);
        return -1;
    }
    s->has_lf = 1;
    if (tree_add(&s->tree, as_s, as_n, 0, "$graphLookup", e) < 0)
        return -1;
    return add_lname(a, from_s, from_n, e);
}

static int add_lname(dd_agg* a, const char* s, size_t n, dd_err* e)
{
    int i;
    for (i = 0; i < a->nl; i++)
        if (a->llens[i] == n && memcmp(a->lnames[i], s, n) == 0)
            return 0;
    if (a->nl == a->ln_cap) {
        int ncap = cap_next_int(a->ln_cap, 4);
        size_t nb1 = 0, nb2 = 0;
        char** nn;
        size_t* nl;
        if (!ncap || DYN_CKD_MUL(&nb1, (size_t)ncap, sizeof *nn) || DYN_CKD_MUL(&nb2, (size_t)ncap, sizeof *nl))
            return dd_fail(e, DD_E_OOM, "out of memory");
        nn = realloc(a->lnames, nb1);
        if (!nn)
            return dd_fail(e, DD_E_OOM, "out of memory");
        a->lnames = nn;
        nl = realloc(a->llens, nb2);
        if (!nl)
            return dd_fail(e, DD_E_OOM, "out of memory");
        a->llens = nl;
        a->ln_cap = ncap;
    }
    if (dupn(&a->lnames[a->nl], s, n) < 0)
        return dd_fail(e, DD_E_OOM, "out of memory");
    a->llens[a->nl++] = n;
    return 0;
}

static int compile_pipeline(dd_agg* a, const uint8_t* pipeline, void* re_opaque, int depth, dd_err* e);

static int compile_facet(dd_agg* a, ag_stage* s, dyn_bson_val v, void* re_opaque, int depth, dd_err* e)
{
    dyn_bson_iter it;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, 15955, "the $facet specification must be a non-empty object");
    dyn_bson_iter_init(&it, v.val, v.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val p = dyn_bson_iter_val(&it);
        dd_agg* sub;
        int i;
        if (it.klen == 0 || it.key[0] == '$' || memchr(it.key, '.', it.klen))
            return dd_fail(e, 40352, "$facet output field '%.*s' must not be empty, start with '$' or contain '.'", (int)it.klen, it.key);
        if (p.type != DYN_BSON_ARRAY)
            return dd_fail(e, 40170, "arguments to $facet must be arrays, '%.*s' is not", (int)it.klen, it.key);
        if (s->nfacets == s->fac_cap) {
            int ncap = cap_next_int(s->fac_cap, 4);
            size_t b1 = 0, b2 = 0, b3 = 0;
            struct dd_agg** nf;
            char** nn;
            uint32_t* nl;
            if (!ncap || DYN_CKD_MUL(&b1, (size_t)ncap, sizeof *nf) || DYN_CKD_MUL(&b2, (size_t)ncap, sizeof *nn)
                || DYN_CKD_MUL(&b3, (size_t)ncap, sizeof *nl))
                return dd_fail(e, DD_E_OOM, "out of memory");
            if (!(nf = realloc(s->facets, b1)))
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->facets = nf;
            if (!(nn = realloc(s->fnames, b2)))
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->fnames = nn;
            if (!(nl = realloc(s->fnlens, b3)))
                return dd_fail(e, DD_E_OOM, "out of memory");
            s->fnlens = nl;
            s->fac_cap = ncap;
        }
        s->facets[s->nfacets] = NULL;
        s->fnames[s->nfacets] = NULL;
        if (dupn(&s->fnames[s->nfacets], it.key, it.klen) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        s->fnlens[s->nfacets] = (uint32_t)it.klen;
        s->nfacets++;
        sub = calloc(1, sizeof *sub);
        if (!sub)
            return dd_fail(e, DD_E_OOM, "out of memory");
        sub->re_opaque = re_opaque;
        s->facets[s->nfacets - 1] = sub;
        if (compile_pipeline(sub, p.val, re_opaque, depth + 1, e) < 0)
            return -1;
        for (i = 0; i < sub->n; i++)
            if (sub->st[i].kind == S_FACET)
                return dd_fail(e, 40600, "$facet is not allowed to be used within a $facet stage");
        if (sub->has_regex)
            a->has_regex = 1;
        for (i = 0; i < sub->nl; i++)
            if (add_lname(a, sub->lnames[i], sub->llens[i], e) < 0)
                return -1;
    }
    if (s->nfacets == 0)
        return dd_fail(e, 40169, "the $facet specification must be a non-empty object");
    return 0;
}

static int compile_sort_spec(ag_stage* s, const uint8_t* spec, size_t n, dd_err* e)
{
    s->spec = malloc(n);
    if (!s->spec)
        return dd_fail(e, DD_E_OOM, "out of memory");
    memcpy(s->spec, spec, n);
    if (dd_sort_parse(&s->sort, s->spec, e) < 0)
        return -1;
    s->has_sort = 1;
    if (s->sort.n == 0)
        return dd_fail(e, 15976, "$sort stage must have at least one sort key");
    return 0;
}

static int compile_stage(dd_agg* a, const char* key, size_t klen, dyn_bson_val v, void* re_opaque, int depth, dd_err* e)
{
#define K(lit) (klen == sizeof(lit) - 1 && memcmp(key, lit, klen) == 0)
    ag_stage* s;
    if (K("$match")) {
        if (v.type != DYN_BSON_DOC)
            return dd_fail(e, 15959, "the match filter must be an expression in an object");
        if (!(s = new_stage(a, S_MATCH)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        if (dd_filter_compile(&s->f, v.val, re_opaque, e) < 0)
            return -1;
        s->has_f = 1;
        if (s->f.has_regex)
            a->has_regex = 1;
        return 0;
    }
    if (K("$project")) {
        if (!(s = new_stage(a, S_PROJECT)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_project(a, s, v, e);
    }
    if (K("$addFields") || K("$set")) {
        if (!(s = new_stage(a, S_ADDFIELDS)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_addfields(a, s, v, K("$set") ? "$set" : "$addFields", e);
    }
    if (K("$unset")) {
        if (!(s = new_stage(a, S_UNSET)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_unset(s, v, e);
    }
    if (K("$unwind")) {
        if (!(s = new_stage(a, S_UNWIND)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_unwind(s, v, e);
    }
    if (K("$group")) {
        if (!(s = new_stage(a, S_GROUP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_group(a, s, v, e);
    }
    if (K("$bucket")) {
        if (!(s = new_stage(a, S_GROUP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_bucket(a, s, v, e);
    }
    if (K("$sortByCount")) {
        static const uint8_t cnt[] = { 27, 0, 0, 0, 3, 'c', 'o', 'u', 'n', 't', 0, 15, 0, 0, 0, 0x10, '$', 's', 'u', 'm', 0, 1, 0, 0, 0, 0, 0 };
        static const uint8_t srt[] = { 16, 0, 0, 0, 0x10, 'c', 'o', 'u', 'n', 't', 0, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
        if (!((v.type == DYN_BSON_STRING && dyn_bson_rd32(v.val) > 2 && v.val[4] == '$')
                || (v.type == DYN_BSON_DOC && v.vlen > 5 && is_leaf_spec(v))))
            return dd_fail(e, 40148, "the $sortByCount field must be defined as a $-prefixed path or an expression object");
        if (!(s = new_stage(a, S_GROUP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        if (dd_expr_compile_re(&s->expr, v, a->re_opaque, &a->has_regex, e) < 0
            || compile_accs(a, s, cnt, 0, "$sortByCount", e) < 0)
            return -1;
        if (!(s = new_stage(a, S_SORT)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_sort_spec(s, srt, sizeof srt, e);
    }
    if (K("$sort")) {
        if (v.type != DYN_BSON_DOC)
            return dd_fail(e, 15973, "the $sort key specification must be an object");
        if (!(s = new_stage(a, S_SORT)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_sort_spec(s, v.val, v.vlen, e);
    }
    if (K("$limit") || K("$skip")) {
        if (!(s = new_stage(a, K("$limit") ? S_LIMIT : S_SKIP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return parse_count(v, &s->n, s->kind == S_LIMIT, e);
    }
    if (K("$count")) {
        const char* cs;
        size_t cn;
        if (!str_val(v, &cs, &cn))
            return dd_fail(e, 40156, "the count field must be a non-empty string");
        if (cn == 0)
            return dd_fail(e, 40157, "the count field must be a non-empty string");
        if (memchr(cs, 0, cn))
            return dd_fail(e, 40159, "the count field cannot contain a NUL byte");
        if (cs[0] == '$')
            return dd_fail(e, 40158, "the count field cannot be a $-prefixed path");
        if (memchr(cs, '.', cn))
            return dd_fail(e, 40160, "the count field cannot contain '.'");
        if (!(s = new_stage(a, S_COUNT)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        if (dupn(&s->name, cs, cn) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        s->name_n = cn;
        return 0;
    }
    if (K("$lookup")) {
        if (!(s = new_stage(a, S_LOOKUP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_lookup(a, s, v, e);
    }
    if (K("$graphLookup")) {
        if (!(s = new_stage(a, S_GRAPHLOOKUP)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_graph_lookup(a, s, v, re_opaque, e);
    }
    if (K("$facet")) {
        if (depth > 0)
            return dd_fail(e, 40600, "$facet is not allowed to be used within a $facet stage");
        if (!(s = new_stage(a, S_FACET)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return compile_facet(a, s, v, re_opaque, depth, e);
    }
    if (K("$replaceRoot") || K("$replaceWith")) {
        dyn_bson_val nr = v;
        if (K("$replaceRoot")) {
            dyn_bson_iter it;
            if (v.type != DYN_BSON_DOC || !dyn_bson_find(v.val, "newRoot", 7, &nr))
                return dd_fail(e, 40231, "no newRoot specified for the $replaceRoot stage");
            dyn_bson_iter_init(&it, v.val, v.vlen);
            while (dyn_bson_iter_next(&it) > 0)
                if (!(it.klen == 7 && memcmp(it.key, "newRoot", 7) == 0))
                    return dd_fail(e, 40415, "unrecognized option to $replaceRoot: %.*s", (int)it.klen, it.key);
        }
        if (!(s = new_stage(a, S_REPLACEROOT)))
            return dd_fail(e, DD_E_OOM, "out of memory");
        return dd_expr_compile_re(&s->expr, nr, a->re_opaque, &a->has_regex, e);
    }
#undef K
    return dd_fail(e, 40324, "Unrecognized pipeline stage name: '%.*s'", (int)klen, key);
}

static int compile_pipeline(dd_agg* a, const uint8_t* pipeline, void* re_opaque, int depth, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_iter_init(&it, pipeline, dyn_bson_rd32(pipeline));
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val v = dyn_bson_iter_val(&it);
        dyn_bson_iter si;
        const char* key;
        size_t klen;
        if (v.type != DYN_BSON_DOC)
            return dd_fail(e, 14, "each element of the 'pipeline' array must be an object");
        dyn_bson_iter_init(&si, v.val, v.vlen);
        if (dyn_bson_iter_next(&si) <= 0)
            return dd_fail(e, 40323, "A pipeline stage specification object must contain exactly one field.");
        key = si.key;
        klen = si.klen;
        {
            dyn_bson_val sv = dyn_bson_iter_val(&si);
            if (dyn_bson_iter_next(&si) > 0)
                return dd_fail(e, 40323, "A pipeline stage specification object must contain exactly one field.");
            if (compile_stage(a, key, klen, sv, re_opaque, depth, e) < 0)
                return -1;
        }
    }
    return 0;
}

int dd_agg_compile(dd_agg** out, const uint8_t* pipeline, void* re_opaque, dd_err* e)
{
    dd_agg* a = calloc(1, sizeof *a);
    int i = 0;
    *out = NULL;
    if (!a)
        return dd_fail(e, DD_E_OOM, "out of memory");
    a->re_opaque = re_opaque;
    if (compile_pipeline(a, pipeline, re_opaque, 0, e) < 0) {
        dd_agg_free(a);
        return -1;
    }
    if (i < a->n && a->st[i].kind == S_MATCH) {
        a->lmatch = a->st[i].f.src;
        i++;
    }
    if (i < a->n && a->st[i].kind == S_SORT) {
        a->lsort = a->st[i].spec;
        i++;
    }
    if (i < a->n && a->st[i].kind == S_SKIP) {
        a->pskip = a->st[i].n;
        i++;
    }
    if (i < a->n && a->st[i].kind == S_LIMIT) {
        a->plimit = a->st[i].n;
        i++;
    }
    a->prefix = i;
    for (i = 0; i + 1 < a->n; i++)
        if (a->st[i].kind == S_SORT && a->st[i + 1].kind == S_LIMIT)
            a->st[i].n = a->st[i + 1].n;
    *out = a;
    return 0;
}

int dd_agg_has_regex(const dd_agg* a)
{
    return a->has_regex;
}

int dd_agg_lookup_count(const dd_agg* a)
{
    return a->nl;
}

const char* dd_agg_lookup_name(const dd_agg* a, int i, size_t* n)
{
    *n = a->llens[i];
    return a->lnames[i];
}

const uint8_t* dd_agg_leading_match(const dd_agg* a)
{
    return a->lmatch;
}

const uint8_t* dd_agg_leading_sort(const dd_agg* a)
{
    return a->lsort;
}

int dd_agg_prefix_len(const dd_agg* a)
{
    return a->prefix;
}

uint64_t dd_agg_prefix_skip(const dd_agg* a)
{
    return a->pskip;
}

const dd_path* dd_agg_first_group_path(const dd_agg* a)
{
    const dd_path* p = NULL;
    if (!a || a->prefix >= a->n)
        return NULL;
    if (a->st[a->prefix].kind != S_GROUP || a->st[a->prefix].bucket || a->st[a->prefix].nacc < 1)
        return NULL;
    return dd_expr_is_field(a->st[a->prefix].expr, &p) ? p : NULL;
}

void dd_agg_set_col(dd_agg* a, dd_col_ent* col, const uint32_t* ids, uint32_t nids)
{
    a->group_col = col;
    a->group_ids = ids;
    a->group_nids = nids;
}

uint64_t dd_agg_prefix_limit(const dd_agg* a)
{
    return a->plimit;
}

static int oom(ag_run* r)
{
    return dd_fail(r->e, DD_E_OOM, "out of memory");
}

static int emit_w(ag_run* r, dd_rows* out, dyn_bson_w* w)
{
    if (w->oom)
        return oom(r);
    if (w->n > 16u * 1024 * 1024)
        return dd_fail(r->e, DD_E_TOOLARGE, "an aggregation produced a document larger than 16MB");
    return rows_push_copy(out, w->p, w->n) < 0 ? oom(r) : 0;
}

typedef struct {
    const dd_rows* in;
    uint32_t n;
    const dd_filter* flt;
    dd_rows out;
    dd_err err;
    int failed;
} match_par_chunk_t;

typedef struct {
    match_par_chunk_t* ch;
} match_par_job_t;

static void match_par_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    match_par_job_t* job = arg;
    match_par_chunk_t* c = &job->ch[w];
    uint32_t lo = (uint32_t)(((uint64_t)w * c->n) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)(w + 1u) * c->n) / nw);
    uint32_t i;
    rows_reader_t rr;
    (void)par;
    rows_reader_init(&rr, c->in);
    for (i = lo; i < hi; i++) {
        const uint8_t* fidx = NULL;
        uint16_t boff = 0u;
        const uint8_t* doc = rows_reader_get(&rr, i, &fidx, &boff);
        dd_match_ctx mc;
        int m;
        if (!doc)
            continue;
        dd_mc_init(&mc, &c->err, NULL);
        mc.fidx = fidx;
        mc.bson_off = boff;
        m = dd_filter_match(c->flt, doc, &mc);
        if (dd_unlikely(mc.failed)) {
            c->failed = 1;
            rows_reader_release(&rr);
            return;
        }
        if (m) {
            int pr = c->in->has_view ? rows_push_id(&c->out, c->in->ids[i]) : rows_push(&c->out, doc);
            if (pr < 0) {
                c->failed = 1;
                dd_fail(&c->err, DD_E_OOM, "out of memory");
                rows_reader_release(&rr);
                return;
            }
        }
    }
    rows_reader_release(&rr);
}

static int st_match(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint32_t i, n = in->n;
    const dd_filter* flt = &s->f;
    void* re_op = flt->re_opaque;
    unsigned nw = (n >= 32768u && !r->has_regex && !flt->has_regex) ? dyn_par_plan(n, 16384u, 8u) : 1u;
    if (in->has_view) {
        out->has_view = 1;
        out->view = in->view;
    }
    if (nw > 1u) {
        match_par_chunk_t* ch = calloc(nw, sizeof *ch);
        if (ch) {
            match_par_job_t job = { ch };
            unsigned w;
            uint32_t total = 0u;
            int failed = 0;
            for (w = 0u; w < nw; w++) {
                ch[w].in = in;
                ch[w].n = n;
                ch[w].flt = flt;
            }
            dyn_par_run(nw, match_par_worker, &job);
            for (w = 0u; w < nw; w++) {
                if (ch[w].failed) {
                    *r->e = ch[w].err;
                    failed = 1;
                    break;
                }
                if (ch[w].out.n > UINT32_MAX - total) {
                    failed = 1;
                    oom(r);
                    break;
                }
                total += ch[w].out.n;
            }
            if (!failed && total > 0u) {
                if (in->has_view) {
                    if (rows_reserve_ids(out, out->n + total) < 0) {
                        failed = 1;
                        oom(r);
                    } else {
                        for (w = 0u; w < nw; w++) {
                            if (ch[w].out.n) {
                                memcpy(out->ids + out->n, ch[w].out.ids, (size_t)ch[w].out.n * sizeof *out->ids);
                                out->n += ch[w].out.n;
                            }
                        }
                    }
                } else {
                    if (rows_reserve(out, out->n + total) < 0) {
                        failed = 1;
                        oom(r);
                    } else {
                        for (w = 0u; w < nw; w++) {
                            if (ch[w].out.n) {
                                memcpy(out->p + out->n, ch[w].out.p, (size_t)ch[w].out.n * sizeof *out->p);
                                out->n += ch[w].out.n;
                            }
                        }
                    }
                }
            }
            for (w = 0u; w < nw; w++) {
                free(ch[w].out.p);
                free(ch[w].out.ids);
            }
            free(ch);
            return failed ? -1 : 0;
        }
    }
    {
        rows_reader_t rr;
        rows_reader_init(&rr, in);
        for (i = 0; i < n; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = rows_reader_get(&rr, i, &fidx, &boff);
            dd_match_ctx mc;
            int m;
            if (!doc)
                continue;
            dd_mc_init(&mc, r->e, re_op);
            mc.fidx = fidx;
            mc.bson_off = boff;
            m = dd_filter_match(flt, doc, &mc);
            if (dd_unlikely(mc.failed)) {
                rows_reader_release(&rr);
                return -1;
            }
            if (m) {
                int pr = in->has_view ? rows_push_id(out, in->ids[i]) : rows_push(out, doc);
                if (pr < 0) {
                    rows_reader_release(&rr);
                    return oom(r);
                }
            }
        }
        rows_reader_release(&rr);
    }
    return 0;
}

static int eval_all(ag_stage* s, ag_run* r, dd_xv* vals)
{
    int i;
    for (i = 0; i < s->nex; i++)
        if (dd_expr_eval(s->ex[i], &r->x, &vals[i]) < 0)
            return -1;
    return 0;
}

static int st_project(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint32_t i;
    dd_xv small[16] DD_SCRATCH;
    size_t vbytes = 0;
    dd_xv* vals = s->nex <= 16 ? small : (DYN_CKD_MUL(&vbytes, (size_t)s->nex, sizeof *vals) ? NULL : malloc(vbytes));
    int rc = 0;
    rows_reader_t rr;
    if (!vals)
        return oom(r);
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n && rc == 0; i++) {
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        if (!doc)
            continue;
        dyn_bson_w_reset(&r->w);
        if (s->nex == 0 && s->has_proj) {
            if (dd_proj_apply(&s->proj, doc, &r->w) < 0) {
                rc = oom(r);
                break;
            }
            rc = emit_w(r, out, &r->w);
            continue;
        }
        dd_xctx_reset(&r->x, doc);
        if (eval_all(s, r, vals) < 0) {
            rc = -1;
            break;
        }
        dyn_bson_w_reset(&r->w2);
        if (s->kind == S_PROJECT) {
            if (s->has_proj) {
                if (dd_proj_apply(&s->proj, doc, &r->w2) < 0) {
                    rc = oom(r);
                    break;
                }
            } else {
                dyn_bson_val id;
                dyn_bson_w_doc_begin(&r->w2);
                if (s->id_mode != 0 && dyn_bson_find(doc, "_id", 3, &id))
                    dyn_bson_w_value(&r->w2, "_id", 3, id);
                dyn_bson_w_doc_end(&r->w2);
            }
            if (r->w2.oom) {
                rc = oom(r);
                break;
            }
            doc = r->w2.p;
        }
        dyn_bson_w_doc_begin(&r->w);
        write_tree(&r->w, &s->tree, doc, vals, &r->x);
        dyn_bson_w_doc_end(&r->w);
        rc = emit_w(r, out, &r->w);
    }
    rows_reader_release(&rr);
    if (vals != small)
        free(vals);
    return rc;
}

static int st_replaceroot(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint32_t i;
    rows_reader_t rr;
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n; i++) {
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        dd_xv v;
        dyn_bson_val b;
        if (!doc)
            continue;
        dd_xctx_reset(&r->x, doc);
        if (dd_expr_eval(s->expr, &r->x, &v) < 0) {
            rows_reader_release(&rr);
            return -1;
        }
        b = dd_xv_val(&r->x, &v);
        if (b.type != DYN_BSON_DOC) {
            char rb[96];
            if (b.type == 0)
                b.type = DYN_BSON_UNDEFINED;
            rows_reader_release(&rr);
            return dd_fail(r->e, 40228, "'newRoot' expression must evaluate to an object, but resulting value was: %s",
                dd_repr(b, rb, sizeof rb));
        }
        if (rows_push_copy(out, b.val, b.vlen) < 0) {
            rows_reader_release(&rr);
            return oom(r);
        }
    }
    rows_reader_release(&rr);
    return 0;
}

static int st_unwind(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint32_t i;
    rows_reader_t rr;
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n; i++) {
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        dyn_bson_val v;
        dd_xv vals[2];
        int found;
        if (!doc)
            continue;
        found = dd_path_get_exact(doc, &s->path, &v);
        dd_xctx_reset(&r->x, doc);
        if (found && v.type == DYN_BSON_ARRAY && dyn_bson_rd32(v.val) > 5) {
            dyn_bson_iter it;
            int64_t k = 0;
            dyn_bson_iter_init(&it, v.val, v.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dyn_bson_val el = dyn_bson_iter_val(&it);
                vals[0].type = el.type;
                vals[0].inbuf = 0;
                vals[0].n = el.vlen;
                vals[0].p = el.val;
                vals[0].off = 0;
                if (s->has_index) {
                    uint8_t b[8];
                    dyn_bson_w_reset(&r->x.buf);
                    dyn_bson_wr64(b, (uint64_t)k);
                    if (dd_xv_put(&r->x, DYN_BSON_INT64, b, 8, &vals[1]) < 0) {
                        rows_reader_release(&rr);
                        return -1;
                    }
                }
                k++;
                dyn_bson_w_reset(&r->w);
                dyn_bson_w_doc_begin(&r->w);
                write_tree(&r->w, &s->tree, doc, vals, &r->x);
                dyn_bson_w_doc_end(&r->w);
                if (emit_w(r, out, &r->w) < 0) {
                    rows_reader_release(&rr);
                    return -1;
                }
            }
            continue;
        }
        if (found && v.type != DYN_BSON_ARRAY && v.type != DYN_BSON_NULL && v.type != DYN_BSON_UNDEFINED) {
            vals[0].type = v.type;
            vals[0].inbuf = 0;
            vals[0].n = v.vlen;
            vals[0].p = v.val;
            vals[0].off = 0;
        } else if (!s->preserve) {
            continue;
        } else if (found && v.type != DYN_BSON_ARRAY) {
            vals[0].type = v.type;
            vals[0].inbuf = 0;
            vals[0].n = v.vlen;
            vals[0].p = v.val;
            vals[0].off = 0;
        } else {
            vals[0].type = 0;
        }
        vals[1].type = DYN_BSON_NULL;
        vals[1].inbuf = 0;
        vals[1].n = 0;
        vals[1].p = (const uint8_t*)"";
        vals[1].off = 0;
        dyn_bson_w_reset(&r->w);
        dyn_bson_w_doc_begin(&r->w);
        write_tree(&r->w, &s->tree, doc, vals, &r->x);
        dyn_bson_w_doc_end(&r->w);
        if (emit_w(r, out, &r->w) < 0) {
            rows_reader_release(&rr);
            return -1;
        }
    }
    rows_reader_release(&rr);
    return 0;
}

static int st_unwind_count(ag_stage* su, ag_stage* sc, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint32_t i;
    uint64_t total = 0u;
    rows_reader_t rr;
    rows_reader_init(&rr, in);
    for (i = 0u; i < in->n; i++) {
        const uint8_t* fidx = NULL;
        uint16_t boff = 0u;
        const uint8_t* doc = rows_reader_get(&rr, i, &fidx, &boff);
        dyn_bson_val v;
        int found;
        if (!doc)
            continue;
        found = su->path.n == 1
            ? dd_doc_find_field(doc, fidx, boff, su->path.part[0], su->path.plen[0], &v)
            : dd_path_get_exact(doc, &su->path, &v);
        if (found && v.type == DYN_BSON_ARRAY && dyn_bson_rd32(v.val) > 5) {
            dyn_bson_iter it;
            dyn_bson_iter_init(&it, v.val, v.vlen);
            while (dyn_bson_iter_next(&it) > 0)
                total++;
            continue;
        }
        if ((found && v.type != DYN_BSON_ARRAY && v.type != DYN_BSON_NULL && v.type != DYN_BSON_UNDEFINED)
            || su->preserve)
            total++;
    }
    rows_reader_release(&rr);
    if (total == 0u)
        return 0;
    dyn_bson_w_reset(&r->w);
    dyn_bson_w_doc_begin(&r->w);
    if (total > (uint64_t)INT32_MAX)
        dyn_bson_w_int64(&r->w, sc->name, sc->name_n, (int64_t)total);
    else
        dyn_bson_w_int32(&r->w, sc->name, sc->name_n, (int32_t)total);
    dyn_bson_w_doc_end(&r->w);
    return emit_w(r, out, &r->w);
}

typedef struct {
    dyn_bson_w arr;
    dd_kmap* set;
    uint32_t an;
} ag_arrst;

typedef struct {
    int64_t isum;
    double dsum, comp;
    uint64_t cnt;
    uint32_t vn;
    uint8_t fl;
    uint8_t vt;
    union {
        uint8_t* vb;
        ag_arrst* ext;
    } u;
} ag_accst;

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(ag_accst) == 48, "ag_accst must stay compact (48 B)");
#else
_Static_assert(sizeof(ag_accst) <= 48, "ag_accst must stay compact");
#endif

enum { F_DBL = 1,
    F_LONG = 2,
    F_OVF = 4,
    F_HAS = 8 };

typedef struct {
    dd_kmap map;
    uint8_t* kt;
    uint32_t* koff;
    uint32_t* kn;
    uint32_t* bidx;
    ag_accst* st;
    const ag_acc* acc;
    uint8_t* pool;
    size_t pn, pcap;
    struct ag_kc* kc;
    uint32_t n, cap;
    uint32_t kc_look, kc_hit;
    int nacc;
    int kc_off;
} ag_groups;

enum { AG_KC_N = 1024,
    AG_KC_MAX = 30 };

typedef struct ag_kc {
    uint32_t gi;
    uint8_t t, n;
    uint8_t b[AG_KC_MAX];
} ag_kc;

static void groups_free(ag_groups* g)
{
    uint32_t i;
    int k;
    if (g->st && g->acc) {
        int any_ext = 0;
        for (k = 0; k < g->nacc; k++)
            if (g->acc[k].op == A_PUSH || g->acc[k].op == A_ADDTOSET)
                any_ext = 1;
        if (any_ext) {
            for (i = 0; i < g->n; i++) {
                ag_accst* row = &g->st[(size_t)i * (size_t)g->nacc];
                for (k = 0; k < g->nacc; k++) {
                    if (g->acc[k].op == A_PUSH || g->acc[k].op == A_ADDTOSET) {
                        ag_arrst* ext = row[k].u.ext;
                        if (ext) {
                            dyn_bson_w_free(&ext->arr);
                            if (ext->set) {
                                dd_kmap_free(ext->set);
                                free(ext->set);
                            }
                            free(ext);
                        }
                    } else {
                        free(row[k].u.vb);
                    }
                }
            }
        } else {
            int any_val = 0;
            for (k = 0; k < g->nacc; k++) {
                int op = g->acc[k].op;
                if (op == A_MIN || op == A_MAX || op == A_FIRST || op == A_LAST)
                    any_val = 1;
            }
            if (any_val) {
                for (i = 0; i < g->n; i++) {
                    ag_accst* row = &g->st[(size_t)i * (size_t)g->nacc];
                    for (k = 0; k < g->nacc; k++)
                        free(row[k].u.vb);
                }
            }
        }
    }
    dd_kmap_free(&g->map);
    free(g->kc);
    free(g->kt);
    free(g->koff);
    free(g->kn);
    free(g->bidx);
    free(g->st);
    free(g->pool);
}

static int set_val(ag_accst* a, dyn_bson_val v)
{
    if (v.type == 0) {
        v.type = DYN_BSON_NULL;
        v.vlen = 0;
    }
    if (v.vlen > a->vn || !a->u.vb) {
        uint8_t* nb = realloc(a->u.vb, v.vlen ? v.vlen : 1);
        if (!nb)
            return -1;
        a->u.vb = nb;
    }
    if (v.vlen)
        memcpy(a->u.vb, v.val, v.vlen);
    a->vn = v.vlen;
    a->vt = v.type;
    a->fl |= F_HAS;
    return 0;
}

static dyn_bson_val acc_val(const ag_accst* a)
{
    dyn_bson_val v;
    v.type = a->vt;
    v.val = a->u.vb;
    v.vlen = a->vn;
    return v;
}

static int acc_add(ag_accst* a, int op, dyn_bson_val v, dyn_ks_buf* kb)
{
    switch (op) {
    case A_SUM:
    case A_AVG: {
        double x, t;
        int64_t iv;
        if (!dyn_bson_is_number(v.type))
            return 0;
        a->cnt++;
        if (v.type == DYN_BSON_DOUBLE || v.type == DYN_BSON_DEC128)
            a->fl |= F_DBL;
        if (v.type == DYN_BSON_INT64)
            a->fl |= F_LONG;
        x = dyn_bson_num_f64(v);
        t = a->dsum + x;
        if (!isfinite(t)) {
            a->dsum = t;
            a->comp = 0.0;
        } else {
            if (fabs(a->dsum) >= fabs(x))
                a->comp += (a->dsum - t) + x;
            else
                a->comp += (x - t) + a->dsum;
            a->dsum = t;
        }
        if (!(a->fl & (F_DBL | F_OVF))) {
            iv = v.type == DYN_BSON_INT32 ? (int32_t)dyn_bson_rd32(v.val) : (int64_t)dyn_bson_rd64(v.val);
            if (__builtin_add_overflow(a->isum, iv, &a->isum))
                a->fl |= F_OVF;
        }
        return 0;
    }
    case A_STDDEVPOP:
    case A_STDDEVSAMP: {
        double x, delta, delta2;
        if (!dyn_bson_is_number(v.type))
            return 0;
        x = dyn_bson_num_f64(v);
        a->cnt++;
        delta = x - a->dsum;
        if (!isfinite(delta) && isfinite(x) && isfinite(a->dsum)) {
            a->dsum = x;
            a->comp = (double)INFINITY;
            return 0;
        }
        a->dsum += delta / (double)a->cnt;
        delta2 = x - a->dsum;
        a->comp += delta * delta2;
        return 0;
    }
    case A_MIN:
    case A_MAX: {
        int c;
        if (v.type == 0 || v.type == DYN_BSON_NULL || v.type == DYN_BSON_UNDEFINED)
            return 0;
        if (!(a->fl & F_HAS))
            return set_val(a, v);
        c = dyn_bson_cmp(v, acc_val(a));
        if (op == A_MIN ? c < 0 : c > 0)
            return set_val(a, v);
        return 0;
    }
    case A_FIRST:
        return a->fl & F_HAS ? 0 : set_val(a, v);
    case A_LAST:
        return set_val(a, v);
    case A_PUSH:
    case A_ADDTOSET: {
        ag_arrst* ext = a->u.ext;
        if (v.type == 0)
            return 0;
        if (!ext) {
            ext = calloc(1, sizeof *ext);
            if (!ext)
                return -1;
            dyn_bson_w_init(&ext->arr);
            a->u.ext = ext;
        }
        if (op == A_ADDTOSET) {
            uint32_t ex;
            int r;
            if (!ext->set) {
                ext->set = malloc(sizeof *ext->set);
                if (!ext->set)
                    return -1;
                dd_kmap_init(ext->set);
            }
            kb->n = 0;
            dyn_ks_value(kb, v, 0);
            if (kb->oom)
                return -1;
            r = dd_kmap_put(ext->set, kb->p, kb->n, ext->an, &ex);
            if (r < 0)
                return -1;
            if (r == 1)
                return 0;
        }
        if (ext->arr.n == 0)
            dyn_bson_w_doc_begin(&ext->arr);
        dyn_bson_w_index_key(&ext->arr, v.type, ext->an++);
        dyn_bson_w_bytes(&ext->arr, v.val, v.vlen);
        if (ext->arr.n > 16u * 1024 * 1024)
            return -2;
        return ext->arr.oom ? -1 : 0;
    }
    default:
        return 0;
    }
}

static void acc_write(dyn_bson_w* w, const ag_acc* d, ag_accst* a)
{
    switch (d->op) {
    case A_SUM:
        if (a->fl & (F_DBL | F_OVF))
            dyn_bson_w_double(w, d->name, d->nlen, a->dsum + a->comp);
        else if ((a->fl & F_LONG) || a->isum > INT32_MAX || a->isum < INT32_MIN)
            dyn_bson_w_int64(w, d->name, d->nlen, a->isum);
        else
            dyn_bson_w_int32(w, d->name, d->nlen, (int32_t)a->isum);
        break;
    case A_AVG:
        if (a->cnt)
            dyn_bson_w_double(w, d->name, d->nlen, (a->dsum + a->comp) / (double)a->cnt);
        else
            dyn_bson_w_null(w, d->name, d->nlen);
        break;
    case A_STDDEVPOP:
        if (a->cnt) {
            double v2 = a->comp > 0.0 ? a->comp / (double)a->cnt
                : (a->comp == a->comp ? 0.0 : (double)NAN);
            dyn_bson_w_double(w, d->name, d->nlen, sqrt(v2));
        } else
            dyn_bson_w_null(w, d->name, d->nlen);
        break;
    case A_STDDEVSAMP:
        if (a->cnt >= 2) {
            double v2 = a->comp > 0.0 ? a->comp / (double)(a->cnt - 1u)
                : (a->comp == a->comp ? 0.0 : (double)NAN);
            dyn_bson_w_double(w, d->name, d->nlen, sqrt(v2));
        } else
            dyn_bson_w_null(w, d->name, d->nlen);
        break;
    case A_MIN:
    case A_MAX:
    case A_FIRST:
    case A_LAST:
        if (a->fl & F_HAS)
            dyn_bson_w_value(w, d->name, d->nlen, acc_val(a));
        else
            dyn_bson_w_null(w, d->name, d->nlen);
        break;
    default: {
        ag_arrst* ext = a->u.ext;
        if (!ext) {
            dyn_bson_w_sub_begin(w, DYN_BSON_ARRAY, d->name, d->nlen);
            dyn_bson_w_doc_end(w);
            break;
        }
        if (ext->arr.n == 0)
            dyn_bson_w_doc_begin(&ext->arr);
        dyn_bson_w_doc_end(&ext->arr);
        if (ext->arr.oom) {
            w->oom = 1;
            break;
        }
        dyn_bson_w_key(w, DYN_BSON_ARRAY, d->name, d->nlen);
        dyn_bson_w_bytes(w, ext->arr.p, ext->arr.n);
        break;
    }
    }
}

#define FX_SLOTS 16
#define FX_REFS 32

typedef struct {
    const uint8_t* doc;
    const dd_path* up;
    dyn_bson_val el;
    int nref, nslot;
    const dd_path* ref[FX_REFS];
    uint8_t rslot[FX_REFS];
    const dd_path* sp[FX_SLOTS];
    uint8_t base[FX_SLOTS];
    uint8_t st[FX_SLOTS];
    dyn_bson_val fv[FX_SLOTS];
} fx_ctx;

typedef struct {
    dyn_bson_val v;
    uint8_t b[8];
} fx_slot;

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(fx_slot) == 32, "fx_slot size changed");
#else
_Static_assert(sizeof(fx_slot) <= 32, "fx_slot size changed");
#endif

static int fx_field_get(const dd_path* p, const fx_ctx* c, dyn_bson_val* out)
{
    dyn_bson_val cur;
    int i = 0;
    cur.type = DYN_BSON_DOC;
    cur.val = c->doc;
    cur.vlen = dyn_bson_rd32(c->doc);
    if (c->up) {
        int m = 0;
        while (m < c->up->n && m < p->n && p->plen[m] == c->up->plen[m] && !memcmp(p->part[m], c->up->part[m], p->plen[m]))
            m++;
        if (m == c->up->n) {
            cur = c->el;
            i = m;
            if (cur.type == 0) {
                out->type = 0;
                return 1;
            }
        } else if (m > 0 || p->n == 0)
            return 0;
    }
    for (; i < p->n; i++) {
        if (cur.type == DYN_BSON_ARRAY)
            return 0;
        if (cur.type != DYN_BSON_DOC || !dyn_bson_find(cur.val, p->part[i], p->plen[i], &cur)) {
            out->type = 0;
            return 1;
        }
    }
    *out = cur;
    return 1;
}

static int fx_prefix(const dd_path* p, const dd_path* up)
{
    int m = 0;
    while (m < up->n && m < p->n && p->plen[m] == up->plen[m] && !memcmp(p->part[m], up->part[m], p->plen[m]))
        m++;
    return m;
}

static void fx_collect(fx_ctx* c, const dd_xn* x, int depth)
{
    const dd_path* p;
    const dd_xn* const* args;
    uint32_t n, i;
    int op, j;
    if (dd_expr_is_field(x, &p)) {
        if (c->nref == FX_REFS)
            return;
        for (j = 0; j < c->nslot; j++)
            if (c->sp[j]->tlen == p->tlen && !memcmp(c->sp[j]->text, p->text, p->tlen))
                break;
        if (j == c->nslot) {
            if (c->nslot == FX_SLOTS)
                return;
            c->sp[j] = p;
            c->base[j] = 0;
            if (c->up && p->n == c->up->n + 1 && fx_prefix(p, c->up) == c->up->n)
                c->base[j] = 2;
            else if (p->n == 1 && (!c->up || fx_prefix(p, c->up) == 0))
                c->base[j] = 1;
            c->nslot++;
        }
        c->ref[c->nref] = p;
        c->rslot[c->nref++] = (uint8_t)j;
        return;
    }
    if (depth >= 4 || !dd_expr_arith(x, &op, &args, &n))
        return;
    for (i = 0; i < n; i++)
        fx_collect(c, args[i], depth + 1);
}

static void fx_setup(fx_ctx* c, const ag_stage* s, const dd_path* up)
{
    int k;
    c->up = up;
    c->el.type = 0;
    c->nref = c->nslot = 0;
    fx_collect(c, s->expr, 0);
    for (k = 0; k < s->nacc; k++)
        fx_collect(c, s->acc[k].arg, 0);
}

static void fx_scan(fx_ctx* c, const uint8_t* doc, int base)
{
    uint32_t end = dyn_bson_rd32(doc), off = 4;
    int j, left = 0;
    for (j = 0; j < c->nslot; j++)
        left += c->base[j] == base;
    while (left && end >= 5 && off < end - 1) {
        uint8_t t = doc[off++];
        const uint8_t* k = doc + off;
        uint32_t kl = 0, vl;
        if (!t)
            break;
        while (off + kl < end - 1 && k[kl])
            kl++;
        if (off + kl >= end - 1)
            break;
        off += kl + 1;
        if (dyn_bson_value_size(t, doc + off, (size_t)(end - 1 - off), &vl) < 0)
            break;
        for (j = 0; j < c->nslot; j++) {
            const dd_path* p = c->sp[j];
            int last = p->n - 1;
            if (c->base[j] != base || c->st[j] || kl != p->plen[last] || memcmp(k, p->part[last], kl))
                continue;
            c->fv[j].type = t;
            c->fv[j].val = doc + off;
            c->fv[j].vlen = vl;
            c->st[j] = 1;
            left--;
        }
        off += vl;
    }
    for (j = 0; j < c->nslot; j++)
        if (c->base[j] == base && !c->st[j]) {
            c->fv[j].type = 0;
            c->st[j] = 1;
        }
}

static void fx_row(fx_ctx* c, int newdoc)
{
    int j;
    if (!c->nslot)
        return;
    for (j = 0; j < c->nslot; j++)
        if (newdoc || c->base[j] != 1)
            c->st[j] = 0;
    if (newdoc)
        fx_scan(c, c->doc, 1);
    if (c->el.type == DYN_BSON_DOC)
        fx_scan(c, c->el.val, 2);
}

static int fx_ok(const dd_xn* x, int depth)
{
    const dd_path* p;
    const dd_xn* const* args;
    dyn_bson_val v;
    uint32_t n, i;
    int op;
    if (dd_expr_is_field(x, &p))
        return 1;
    if (dd_expr_lit(x, &v))
        return v.type != DYN_BSON_DOC && v.type != DYN_BSON_ARRAY;
    if (depth >= 4 || !dd_expr_arith(x, &op, &args, &n) || n > 16)
        return 0;
    for (i = 0; i < n; i++)
        if (!fx_ok(args[i], depth + 1))
            return 0;
    return 1;
}

static int64_t fx_i64(dyn_bson_val v)
{
    return v.type == DYN_BSON_INT32 ? (int64_t)(int32_t)dyn_bson_rd32(v.val) : (int64_t)dyn_bson_rd64(v.val);
}

static void fx_put_f64(uint8_t* nb, double d, dyn_bson_val* out)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    dyn_bson_wr64(nb, u);
    out->type = DYN_BSON_DOUBLE;
    out->val = nb;
    out->vlen = 8;
}

static void fx_put_int(uint8_t* nb, int64_t i, int exact64, dyn_bson_val* out)
{
    out->val = nb;
    if (!exact64 && i >= INT32_MIN && i <= INT32_MAX) {
        dyn_bson_wr32(nb, (uint32_t)(int32_t)i);
        out->type = DYN_BSON_INT32;
        out->vlen = 4;
        return;
    }
    dyn_bson_wr64(nb, (uint64_t)i);
    out->type = DYN_BSON_INT64;
    out->vlen = 8;
}

enum {
    FX_OP_FIELD = 1,
    FX_OP_LIT = 2,
    FX_OP_ADD = 3,
    FX_OP_SUB = 4,
    FX_OP_MUL = 5,
};

typedef struct {
    const void* ptr;
    uint32_t vlen;
    uint8_t type;
    uint8_t op;
    uint8_t n;
    uint8_t rslot;
} fx_inst;

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(fx_inst) == 16, "fx_inst size changed");
#elif UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(fx_inst) == 12, "fx_inst size changed");
#endif

#define FX_INL 8u

typedef struct {
    fx_inst inl[FX_INL];
    fx_inst* heap;
    uint32_t n;
    uint32_t cap;
    uint8_t ok;
} fx_prog;

static void fx_prog_free(fx_prog* pr)
{
    free(pr->heap);
    pr->heap = NULL;
    pr->n = pr->cap = 0u;
    pr->ok = 0u;
}

static void fx_progs_free(fx_prog* prs, int n)
{
    int i;
    if (!prs)
        return;
    for (i = 0; i < n; i++)
        fx_prog_free(&prs[i]);
    free(prs);
}

static int fx_prog_push(fx_prog* pr, const fx_inst* ins)
{
    fx_inst* dst;
    if (pr->n < FX_INL && !pr->heap) {
        pr->inl[pr->n++] = *ins;
        return 1;
    }
    if (!pr->heap) {
        uint32_t nc = 16u;
        pr->heap = malloc((size_t)nc * sizeof *pr->heap);
        if (!pr->heap)
            return 0;
        memcpy(pr->heap, pr->inl, (size_t)pr->n * sizeof *pr->heap);
        pr->cap = nc;
    } else if (pr->n == pr->cap) {
        uint32_t nc = pr->cap <= UINT32_MAX / 2u ? pr->cap * 2u : 0u;
        size_t nbytes;
        fx_inst* nh;
        if (!nc || DYN_CKD_MUL(&nbytes, (size_t)nc, sizeof *nh))
            return 0;
        nh = realloc(pr->heap, nbytes);
        if (!nh)
            return 0;
        pr->heap = nh;
        pr->cap = nc;
    }
    dst = pr->heap;
    dst[pr->n++] = *ins;
    return 1;
}

static int fx_compile_node(fx_prog* pr, const dd_xn* x, const fx_ctx* c, int depth)
{
    const dd_path* p;
    const dd_xn* const* args;
    dyn_bson_val lv;
    uint32_t n, i;
    int op;
    fx_inst ins;
    memset(&ins, 0, sizeof ins);
    if (dd_expr_is_field(x, &p)) {
        uint8_t sl = 255u;
        int j;
        for (j = 0; j < c->nref; j++) {
            if (c->ref[j] == p) {
                sl = c->rslot[j];
                break;
            }
        }
        ins.op = FX_OP_FIELD;
        ins.rslot = sl;
        ins.ptr = p;
        return fx_prog_push(pr, &ins);
    }
    if (dd_expr_lit(x, &lv)) {
        if (lv.type == DYN_BSON_DOC || lv.type == DYN_BSON_ARRAY)
            return 0;
        ins.op = FX_OP_LIT;
        ins.ptr = lv.val;
        ins.vlen = lv.vlen;
        ins.type = lv.type;
        return fx_prog_push(pr, &ins);
    }
    if (depth >= 4 || !dd_expr_arith(x, &op, &args, &n) || n > 16u || (op == DD_XA_SUB && n != 2u))
        return 0;
    for (i = 0u; i < n; i++)
        if (!fx_compile_node(pr, args[i], c, depth + 1))
            return 0;
    ins.op = op == DD_XA_ADD ? FX_OP_ADD : op == DD_XA_SUB ? FX_OP_SUB : FX_OP_MUL;
    ins.n = (uint8_t)n;
    return fx_prog_push(pr, &ins);
}

static fx_prog* fx_compile_all(const ag_stage* s, const fx_ctx* c)
{
    int k, cnt = s->nacc + 1;
    fx_prog* prs = calloc((size_t)cnt, sizeof *prs);
    if (!prs)
        return NULL;
    prs[0].ok = (uint8_t)fx_compile_node(&prs[0], s->expr, c, 0);
    for (k = 0; k < s->nacc; k++)
        prs[k + 1].ok = (uint8_t)fx_compile_node(&prs[k + 1], s->acc[k].arg, c, 0);
    return prs;
}

static int fx_eval_prog(const fx_prog* pr, fx_ctx* c, uint8_t* nb, dyn_bson_val* out)
{
    const fx_inst* code = pr->heap ? pr->heap : pr->inl;
    uint32_t pc, pn = pr->n, sp = 0u;
    dyn_bson_val stk[64] DD_SCRATCH;
    uint8_t sb[64][8] DD_SCRATCH;
    if (!pr->ok || pn == 0u)
        return 0;
    for (pc = 0u; pc < pn; pc++) {
        const fx_inst* ins = &code[pc];
        if (ins->op == FX_OP_FIELD) {
            const dd_path* path = ins->ptr;
            if (sp >= 64u)
                return 0;
            if (ins->rslot < FX_SLOTS) {
                if (c->st[ins->rslot]) {
                    if (c->st[ins->rslot] != 1)
                        return 0;
                    stk[sp++] = c->fv[ins->rslot];
                } else {
                    int rc = fx_field_get(path, c, &stk[sp]);
                    if (!rc) {
                        c->st[ins->rslot] = 2;
                        return 0;
                    }
                    c->st[ins->rslot] = 1;
                    c->fv[ins->rslot] = stk[sp++];
                }
            } else {
                if (!fx_field_get(path, c, &stk[sp]))
                    return 0;
                sp++;
            }
        } else if (ins->op == FX_OP_LIT) {
            if (sp >= 64u)
                return 0;
            stk[sp].type = ins->type;
            stk[sp].val = ins->ptr;
            stk[sp].vlen = ins->vlen;
            sp++;
        } else {
            uint32_t n = ins->n, base, i;
            int any_double = 0, any_long = 0, overflow = 0, has_null = 0;
            int64_t isum;
            double dsum;
            if (n > sp || (n == 0u && sp >= 64u))
                return 0;
            base = sp - n;
            for (i = 0u; i < n; i++) {
                uint8_t t = stk[base + i].type;
                if (t == 0 || t == DYN_BSON_NULL || t == DYN_BSON_UNDEFINED) {
                    has_null = 1;
                    break;
                }
                if (t != DYN_BSON_INT32 && t != DYN_BSON_INT64 && t != DYN_BSON_DOUBLE)
                    return 0;
            }
            if (has_null) {
                stk[base].type = DYN_BSON_NULL;
                stk[base].val = sb[base];
                stk[base].vlen = 0u;
                sp = base + 1u;
                continue;
            }
            if (ins->op == FX_OP_SUB) {
                int64_t d;
                if (n != 2u)
                    return 0;
                if (stk[base].type == DYN_BSON_DOUBLE || stk[base + 1u].type == DYN_BSON_DOUBLE)
                    fx_put_f64(sb[base], dyn_bson_num_f64(stk[base]) - dyn_bson_num_f64(stk[base + 1u]), &stk[base]);
                else if (__builtin_sub_overflow(fx_i64(stk[base]), fx_i64(stk[base + 1u]), &d))
                    fx_put_f64(sb[base], dyn_bson_num_f64(stk[base]) - dyn_bson_num_f64(stk[base + 1u]), &stk[base]);
                else
                    fx_put_int(sb[base], d, stk[base].type == DYN_BSON_INT64 || stk[base + 1u].type == DYN_BSON_INT64, &stk[base]);
                sp = base + 1u;
                continue;
            }
            if (ins->op == FX_OP_ADD) {
                isum = 0;
                dsum = 0.0;
                for (i = 0u; i < n; i++) {
                    dyn_bson_val v = stk[base + i];
                    if (v.type == DYN_BSON_DOUBLE)
                        any_double = 1;
                    if (v.type == DYN_BSON_INT64)
                        any_long = 1;
                    dsum += dyn_bson_num_f64(v);
                    if (!any_double && __builtin_add_overflow(isum, fx_i64(v), &isum))
                        overflow = 1;
                }
            } else {
                isum = 1;
                dsum = 1.0;
                for (i = 0u; i < n; i++) {
                    dyn_bson_val v = stk[base + i];
                    if (v.type == DYN_BSON_DOUBLE)
                        any_double = 1;
                    if (v.type == DYN_BSON_INT64)
                        any_long = 1;
                    dsum *= dyn_bson_num_f64(v);
                    if (!any_double && __builtin_mul_overflow(isum, fx_i64(v), &isum))
                        overflow = 1;
                }
            }
            if (any_double || overflow)
                fx_put_f64(sb[base], dsum, &stk[base]);
            else
                fx_put_int(sb[base], isum, any_long, &stk[base]);
            sp = base + 1u;
        }
    }
    if (sp != 1u)
        return 0;
    *out = stk[0];
    if (stk[0].val == sb[0]) {
        if (stk[0].vlen)
            memcpy(nb, sb[0], stk[0].vlen);
        out->val = nb;
    }
    return 1;
}

static uint32_t kc_slot(dyn_bson_val kv)
{
    uint64_t h = (uint64_t)kv.vlen << 8 | kv.type;
    uint32_t i;
    for (i = 0; i < kv.vlen; i += 8) {
        uint64_t w = 0;
        memcpy(&w, kv.val + i, kv.vlen - i < 8 ? kv.vlen - i : 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    h *= 0xBF58476D1CE4E5B9ull;
    return (uint32_t)(h >> 54);
}

static int group_key_slow(ag_stage* s, ag_groups* g, dyn_bson_val kv, ag_run* r, uint32_t* gi);

static int group_key(ag_stage* s, ag_groups* g, dyn_bson_val kv, ag_run* r, uint32_t* gi)
{
    ag_kc* k = NULL;
    int rc;
    if (!s->bucket && !g->kc_off && kv.type && kv.vlen <= AG_KC_MAX) {
        if (!g->kc)
            g->kc = calloc(AG_KC_N, sizeof *g->kc);
        if (g->kc) {
            k = &g->kc[kc_slot(kv)];
            if (++g->kc_look == 4096)
                g->kc_off = g->kc_hit * 2 < g->kc_look;
            if (k->t == kv.type && k->n == kv.vlen && (!kv.vlen || memcmp(k->b, kv.val, kv.vlen) == 0)) {
                g->kc_hit++;
                *gi = k->gi;
                return 0;
            }
        }
    }
    rc = group_key_slow(s, g, kv, r, gi);
    if (rc == 0 && k) {
        k->t = kv.type;
        k->n = (uint8_t)kv.vlen;
        if (kv.vlen)
            memcpy(k->b, kv.val, kv.vlen);
        k->gi = *gi;
    }
    return rc;
}

static int group_key_slow(ag_stage* s, ag_groups* g, dyn_bson_val kv, ag_run* r, uint32_t* gi)
{
    uint32_t ex;
    uint32_t bidx = 0;
    int pr;
    r->kb.n = 0;
    if (s->bucket) {
        int lo = 0, hi = s->nbounds - 1;
        dyn_bson_val q = kv;
        if (q.type == 0)
            q.type = DYN_BSON_NULL;
        if (dyn_bson_canon_rank(q.type) != dyn_bson_canon_rank(s->bounds[0].type) || dyn_bson_cmp(q, s->bounds[0]) < 0
            || dyn_bson_cmp(q, s->bounds[s->nbounds - 1]) >= 0) {
            if (!s->has_def)
                return dd_fail(r->e, 40066,
                    "$switch could not find a matching branch for an input, and no default was specified.");
            bidx = UINT32_MAX;
            kv = s->defv;
        } else {
            while (hi - lo > 1) {
                int mid = (lo + hi) / 2;
                if (dyn_bson_cmp(q, s->bounds[mid]) >= 0)
                    lo = mid;
                else
                    hi = mid;
            }
            bidx = (uint32_t)lo;
            kv = s->bounds[lo];
        }
        dyn_ks_raw(&r->kb, (const uint8_t*)&bidx, 4);
    } else {
        if (kv.type == 0) {
            kv.type = DYN_BSON_NULL;
            kv.vlen = 0;
        }
        dyn_ks_value(&r->kb, kv, 0);
    }
    if (r->kb.oom)
        return oom(r);
    pr = dd_kmap_put(&g->map, r->kb.p, r->kb.n, g->n, &ex);
    if (pr < 0)
        return oom(r);
    if (pr == 1) {
        *gi = ex;
        return 0;
    }
    if (g->n == g->cap) {
        uint32_t nc;
        uint8_t* nkt;
        if (g->cap > UINT32_MAX / 2)
            return oom(r);
        nc = g->cap ? g->cap * 2 : 64;
        nkt = realloc(g->kt, nc);
        uint32_t *nko, *nkn, *nbi;
        ag_accst* nst;
        if (nkt)
            g->kt = nkt;
        nko = realloc(g->koff, (size_t)nc * sizeof *nko);
        if (nko)
            g->koff = nko;
        nkn = realloc(g->kn, (size_t)nc * sizeof *nkn);
        if (nkn)
            g->kn = nkn;
        nbi = realloc(g->bidx, (size_t)nc * sizeof *nbi);
        if (nbi)
            g->bidx = nbi;
        nst = realloc(g->st, dyn_sat_mul3(nc, (size_t)(g->nacc ? g->nacc : 1), sizeof *nst));
        if (nst)
            g->st = nst;
        if (!nkt || !nko || !nkn || !nbi || !nst)
            return oom(r);
        g->cap = nc;
    }
    if (g->pn + kv.vlen > g->pcap) {
        size_t nc = dyn_sat_grow(g->pcap, g->pn + kv.vlen, 4096);
        uint8_t* np;
        np = realloc(g->pool, nc);
        if (!np)
            return oom(r);
        g->pool = np;
        g->pcap = nc;
    }
    if (kv.vlen)
        memcpy(g->pool + g->pn, kv.val, kv.vlen);
    g->kt[g->n] = kv.type;
    g->koff[g->n] = (uint32_t)g->pn;
    g->kn[g->n] = kv.vlen;
    g->bidx[g->n] = bidx;
    g->pn += kv.vlen;
    if (g->nacc)
        memset(&g->st[(size_t)g->n * (size_t)g->nacc], 0, (size_t)g->nacc * sizeof *g->st);
    *gi = g->n++;
    return 0;
}

static void radix_sort_u32_idx(uint32_t* restrict ord, uint32_t n, const uint32_t* restrict keys)
{
    uint32_t* tmp;
    uint32_t* src = ord;
    uint32_t* dst;
    uint32_t mx = 0, i, shift;
    if (n <= 32u) {
        uint32_t j;
        for (i = 1u; i < n; i++) {
            uint32_t t = ord[i], kt = keys[t];
            for (j = i; j > 0u && keys[ord[j - 1u]] > kt; j--)
                ord[j] = ord[j - 1u];
            ord[j] = t;
        }
        return;
    }
    for (i = 0u; i < n; i++)
        mx |= keys[ord[i]];
    tmp = malloc((size_t)n * sizeof *tmp);
    if (!tmp) {
        uint32_t j;
        for (i = 1u; i < n; i++) {
            uint32_t t = ord[i], kt = keys[t];
            for (j = i; j > 0u && keys[ord[j - 1u]] > kt; j--)
                ord[j] = ord[j - 1u];
            ord[j] = t;
        }
        return;
    }
    dst = tmp;
    for (shift = 0u; shift < 32u && (mx >> shift) != 0u; shift += 8u) {
        uint32_t cnt[256];
        uint32_t sum = 0u, b;
        uint32_t* swp;
        memset(cnt, 0, sizeof cnt);
        for (i = 0u; i < n; i++)
            cnt[(keys[src[i]] >> shift) & 0xFFu]++;
        for (b = 0u; b < 256u; b++) {
            uint32_t c = cnt[b];
            cnt[b] = sum;
            sum += c;
        }
        for (i = 0u; i < n; i++) {
            uint32_t id = src[i];
            dst[cnt[(keys[id] >> shift) & 0xFFu]++] = id;
        }
        swp = src;
        src = dst;
        dst = swp;
    }
    if (src != ord)
        memcpy(ord, src, (size_t)n * sizeof *ord);
    free(tmp);
}

static void radix_sort_u32(uint32_t* restrict a, uint32_t n)
{
    uint32_t* tmp;
    uint32_t* src = a;
    uint32_t* dst;
    uint32_t mx = 0u, i, shift;
    if (n <= 32u) {
        uint32_t j;
        for (i = 1u; i < n; i++) {
            uint32_t v = a[i];
            for (j = i; j > 0u && a[j - 1u] > v; j--)
                a[j] = a[j - 1u];
            a[j] = v;
        }
        return;
    }
    for (i = 0u; i < n; i++)
        mx |= a[i];
    tmp = malloc((size_t)n * sizeof *tmp);
    if (!tmp) {
        uint32_t j;
        for (i = 1u; i < n; i++) {
            uint32_t v = a[i];
            for (j = i; j > 0u && a[j - 1u] > v; j--)
                a[j] = a[j - 1u];
            a[j] = v;
        }
        return;
    }
    dst = tmp;
    for (shift = 0u; shift < 32u && (mx >> shift) != 0u; shift += 8u) {
        uint32_t cnt[256];
        uint32_t sum = 0u, b;
        uint32_t* swp;
        memset(cnt, 0, sizeof cnt);
        for (i = 0u; i < n; i++)
            cnt[(src[i] >> shift) & 0xFFu]++;
        for (b = 0u; b < 256u; b++) {
            uint32_t c = cnt[b];
            cnt[b] = sum;
            sum += c;
        }
        for (i = 0u; i < n; i++) {
            uint32_t v = src[i];
            dst[cnt[(v >> shift) & 0xFFu]++] = v;
        }
        swp = src;
        src = dst;
        dst = swp;
    }
    if (src != a)
        memcpy(a, src, (size_t)n * sizeof *a);
    free(tmp);
}

static void sort_by_bidx(uint32_t* ord, uint32_t n, const uint32_t* bi)
{
    radix_sort_u32_idx(ord, n, bi);
}

static int group_acc(ag_stage* s, ag_groups* g, uint32_t gi, int k, dyn_bson_val v, ag_run* r)
{
    int ar = acc_add(&g->st[(size_t)gi * (size_t)g->nacc + (size_t)k], s->acc[k].op, v, &r->kb);
    if (ar < 0)
        return ar == -2 ? dd_fail(r->e, DD_E_TOOLARGE, "$push/$addToSet used too much memory") : oom(r);
    return 0;
}

static int group_fast(ag_stage* s, ag_groups* g, fx_ctx* c, fx_slot* sl, const fx_prog* prs, ag_run* r)
{
    uint32_t gi;
    int k;
    int nacc = s->nacc;
    if (!prs || !fx_eval_prog(&prs[0], c, sl[0].b, &sl[0].v))
        return 0;
    for (k = 0; k < nacc; k++)
        if (!fx_eval_prog(&prs[k + 1], c, sl[k + 1].b, &sl[k + 1].v))
            return 0;
    if (group_key(s, g, sl[0].v, r, &gi) < 0)
        return -1;
    for (k = 0; k < nacc; k++)
        if (group_acc(s, g, gi, k, sl[k + 1].v, r) < 0)
            return -1;
    return 1;
}

static int group_fast_dict(ag_stage* s, ag_groups* g, fx_ctx* c, fx_slot* sl, const fx_prog* prs,
    const dd_col_ent* ce, uint32_t docno, uint32_t* dslot, ag_run* r)
{
    uint32_t gi, bkt;
    int k, nacc = s->nacc;
    uint8_t tg;
    dyn_bson_val kv;
    if (!prs || docno >= ce->ndocs)
        return 0;
    tg = ce->tag[docno];
    if (tg == DD_CT_DICT_STR) {
        bkt = ce->code[docno];
        kv.type = DYN_BSON_STRING;
        kv.val = (const uint8_t*)(ce->dict_pool + ce->dict_off[bkt]);
        kv.vlen = ce->dict_len[bkt] + 1u;
    } else if (tg == DD_CT_NULL || tg == DD_CT_MISSING) {
        bkt = DD_COL_MAX_DICT;
        kv.type = DYN_BSON_NULL;
        kv.val = (const uint8_t*)"";
        kv.vlen = 0u;
    } else {
        return 0;
    }
    for (k = 0; k < nacc; k++)
        if (!fx_eval_prog(&prs[k + 1], c, sl[k + 1].b, &sl[k + 1].v))
            return 0;
    gi = dslot[bkt];
    if (gi == UINT32_MAX) {
        if (group_key_slow(s, g, kv, r, &gi) < 0)
            return -1;
        dslot[bkt] = gi;
    }
    for (k = 0; k < nacc; k++)
        if (group_acc(s, g, gi, k, sl[k + 1].v, r) < 0)
            return -1;
    return 1;
}

static int group_slow(ag_stage* s, ag_groups* g, const uint8_t* doc, ag_run* r)
{
    dd_xv xv;
    uint32_t gi;
    int k;
    dd_xctx_reset(&r->x, doc);
    if (dd_expr_eval(s->expr, &r->x, &xv) < 0)
        return -1;
    if (group_key(s, g, dd_xv_val(&r->x, &xv), r, &gi) < 0)
        return -1;
    for (k = 0; k < s->nacc; k++) {
        dyn_bson_w_reset(&r->x.buf);
        if (dd_expr_eval(s->acc[k].arg, &r->x, &xv) < 0)
            return -1;
        if (group_acc(s, g, gi, k, dd_xv_val(&r->x, &xv), r) < 0)
            return -1;
    }
    return 0;
}

static int group_fast_ok(const ag_stage* s)
{
    int k;
    if (!fx_ok(s->expr, 0))
        return 0;
    for (k = 0; k < s->nacc; k++)
        if (!fx_ok(s->acc[k].arg, 0))
            return 0;
    return 1;
}

static int group_emit(ag_stage* s, ag_groups* g, dd_rows* out, ag_run* r)
{
    uint32_t i, *ord = malloc((size_t)(g->n ? g->n : 1) * sizeof *ord);
    int k, rc = 0;
    if (!ord)
        return oom(r);
    for (i = 0; i < g->n; i++)
        ord[i] = i;
    if (s->bucket)
        sort_by_bidx(ord, g->n, g->bidx);
    for (i = 0; i < g->n && rc == 0; i++) {
        uint32_t gi = ord[i];
        dyn_bson_val kv;
        kv.type = g->kt[gi];
        kv.val = g->pool ? g->pool + g->koff[gi] : (const uint8_t*)"";
        kv.vlen = g->kn[gi];
        dyn_bson_w_reset(&r->w);
        dyn_bson_w_doc_begin(&r->w);
        dyn_bson_w_value(&r->w, "_id", 3, kv);
        for (k = 0; k < s->nacc; k++)
            acc_write(&r->w, &s->acc[k], &g->st[(size_t)gi * (size_t)g->nacc + (size_t)k]);
        dyn_bson_w_doc_end(&r->w);
        rc = emit_w(r, out, &r->w);
    }
    free(ord);
    return rc;
}

static fx_slot* group_begin(ag_stage* s, ag_groups* g, ag_run* r)
{
    fx_slot* sl = malloc((size_t)(s->nacc + 1) * sizeof *sl);
    memset(g, 0, sizeof *g);
    dd_kmap_init(&g->map);
    g->nacc = s->nacc;
    g->acc = s->acc;
    if (!sl)
        oom(r);
    return sl;
}

static int group_par_ok(const ag_stage* s)
{
    int k;
    for (k = 0; k < s->nacc; k++) {
        int op = s->acc[k].op;
        if (op == A_PUSH || op == A_ADDTOSET)
            return 0;
    }
    return 1;
}

static void neumaier_add(ag_accst* dst, double x)
{
    double t = dst->dsum + x;
    if (!isfinite(t)) {
        dst->dsum = t;
        dst->comp = 0.0;
        return;
    }
    if (fabs(dst->dsum) >= fabs(x))
        dst->comp += (dst->dsum - t) + x;
    else
        dst->comp += (x - t) + dst->dsum;
    dst->dsum = t;
}

static int acc_merge(ag_accst* dst, const ag_accst* src, int op)
{
    switch (op) {
    case A_SUM:
    case A_AVG:
        if (src->cnt == 0u)
            return 0;
        if (dst->cnt == 0u) {
            dst->cnt = src->cnt;
            dst->fl = (uint8_t)((dst->fl & ~(F_DBL | F_LONG | F_OVF)) | (src->fl & (F_DBL | F_LONG | F_OVF)));
            dst->dsum = src->dsum;
            dst->comp = src->comp;
            dst->isum = src->isum;
            return 0;
        }
        dst->cnt += src->cnt;
        dst->fl |= (uint8_t)(src->fl & (F_DBL | F_LONG | F_OVF));
        neumaier_add(dst, src->dsum);
        neumaier_add(dst, src->comp);
        if (!(dst->fl & (F_DBL | F_OVF))) {
            if (__builtin_add_overflow(dst->isum, src->isum, &dst->isum))
                dst->fl |= F_OVF;
        }
        return 0;
    case A_STDDEVPOP:
    case A_STDDEVSAMP:
        if (src->cnt == 0u)
            return 0;
        if (dst->cnt == 0u) {
            dst->cnt = src->cnt;
            dst->dsum = src->dsum;
            dst->comp = src->comp;
            return 0;
        }
        if (isnan(dst->comp) || isnan(src->comp) || isnan(dst->dsum) || isnan(src->dsum)
            || !isfinite(dst->dsum) || !isfinite(src->dsum)) {
            dst->dsum = (double)NAN;
            dst->comp = (double)NAN;
        } else if (!isfinite(dst->comp) || !isfinite(src->comp)) {
            dst->dsum = src->dsum;
            dst->comp = (double)INFINITY;
        } else {
            double n1 = (double)dst->cnt, n2 = (double)src->cnt, ntot = n1 + n2;
            double delta = src->dsum - dst->dsum;
            if (!isfinite(delta)) {
                dst->dsum = src->dsum;
                dst->comp = (double)INFINITY;
            } else {
                dst->dsum += delta * (n2 / ntot);
                dst->comp += src->comp + delta * delta * (n1 * n2 / ntot);
            }
        }
        dst->cnt += src->cnt;
        return 0;
    case A_MIN:
    case A_MAX:
        if (!(src->fl & F_HAS))
            return 0;
        if (!(dst->fl & F_HAS))
            return set_val(dst, acc_val(src));
        {
            int c = dyn_bson_cmp(acc_val(src), acc_val(dst));
            if (op == A_MIN ? c < 0 : c > 0)
                return set_val(dst, acc_val(src));
        }
        return 0;
    case A_FIRST:
        if (!(dst->fl & F_HAS) && (src->fl & F_HAS))
            return set_val(dst, acc_val(src));
        return 0;
    case A_LAST:
        if (src->fl & F_HAS)
            return set_val(dst, acc_val(src));
        return 0;
    default:
        return 0;
    }
}

typedef struct {
    ag_stage* s;
    const dd_rows* in;
    const dd_col_ent* col;
    const uint32_t* ids;
    uint32_t n;
    int fast;
    int64_t now;
    ag_groups g;
    dd_err err;
    int rc;
} group_par_chunk_t;

typedef struct {
    group_par_chunk_t* ch;
} group_par_job_t;

static void group_par_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    group_par_job_t* job = arg;
    group_par_chunk_t* c = &job->ch[w];
    uint32_t lo = (uint32_t)(((uint64_t)w * c->n) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)(w + 1u) * c->n) / nw);
    ag_run wr;
    fx_ctx fc;
    fx_slot* sl;
    fx_prog* prs = NULL;
    uint32_t dslot[DD_COL_MAX_DICT + 1u];
    uint32_t i;
    int rc = 0;
    rows_reader_t rr;
    (void)par;
    memset(&wr, 0, sizeof wr);
    wr.e = &c->err;
    dd_xctx_init(&wr.x, c->now, &c->err);
    dyn_bson_w_init(&wr.w);
    dyn_bson_w_init(&wr.w2);
    dyn_ks_init(&wr.kb);
    sl = group_begin(c->s, &c->g, &wr);
    if (!sl) {
        c->rc = -1;
        goto done;
    }
    fx_setup(&fc, c->s, NULL);
    if (c->fast)
        prs = fx_compile_all(c->s, &fc);
    rows_reader_init(&rr, c->in);
    if (c->fast && c->col && c->ids && prs) {
        for (i = 0u; i <= DD_COL_MAX_DICT; i++)
            dslot[i] = UINT32_MAX;
        for (i = lo; i < hi && rc == 0; i++) {
            fc.doc = rows_reader_get(&rr, i, NULL, NULL);
            if (!fc.doc)
                continue;
            fx_row(&fc, 1);
            rc = group_fast_dict(c->s, &c->g, &fc, sl, prs, c->col, c->ids[i], dslot, &wr);
            if (dd_unlikely(rc == 0))
                rc = group_slow(c->s, &c->g, fc.doc, &wr);
            else if (rc > 0)
                rc = 0;
        }
    } else if (c->fast && prs) {
        for (i = lo; i < hi && rc == 0; i++) {
            fc.doc = rows_reader_get(&rr, i, NULL, NULL);
            if (!fc.doc)
                continue;
            fx_row(&fc, 1);
            rc = group_fast(c->s, &c->g, &fc, sl, prs, &wr);
            if (dd_unlikely(rc == 0))
                rc = group_slow(c->s, &c->g, fc.doc, &wr);
            else if (rc > 0)
                rc = 0;
        }
    } else {
        for (i = lo; i < hi && rc == 0; i++) {
            const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
            if (doc)
                rc = group_slow(c->s, &c->g, doc, &wr);
        }
    }
    rows_reader_release(&rr);
    c->rc = rc;
done:
    fx_progs_free(prs, c->s->nacc + 1);
    free(sl);
    dd_xctx_free(&wr.x);
    dyn_bson_w_free(&wr.w);
    dyn_bson_w_free(&wr.w2);
    dyn_ks_free(&wr.kb);
}

static int st_group(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    ag_groups g;
    fx_ctx c;
    fx_prog* prs = NULL;
    uint32_t i, n = in->n;
    const dd_col_ent* col = NULL;
    const uint32_t* ids = NULL;
    int rc = 0, fast = group_fast_ok(s);
    unsigned nw = (n >= 16384u && !r->has_regex && group_par_ok(s)) ? dyn_par_plan(n, 8192u, 8u) : 1u;
    if (r->group_col && r->group_ids && r->group_nids == n && r->group_col->dict_state == 1u && !r->group_col->has_other
        && !s->bucket && s->nacc > 0) {
        const dd_path* gp = NULL;
        if (dd_expr_is_field(s->expr, &gp) && gp->tlen == r->group_col->path.tlen
            && memcmp(gp->text, r->group_col->path.text, gp->tlen) == 0) {
            col = r->group_col;
            ids = r->group_ids;
        }
    }
    if (nw > 1u) {
        group_par_chunk_t* ch = calloc(nw, sizeof *ch);
        if (ch) {
            group_par_job_t job = { ch };
            unsigned w;
            memset(&g, 0, sizeof g);
            dd_kmap_init(&g.map);
            g.nacc = s->nacc;
            g.acc = s->acc;
            for (w = 0u; w < nw; w++) {
                ch[w].s = s;
                ch[w].in = in;
                ch[w].col = col;
                ch[w].ids = ids;
                ch[w].n = n;
                ch[w].fast = fast;
                ch[w].now = r->x.now;
            }
            dyn_par_run(nw, group_par_worker, &job);
            for (w = 0u; w < nw && rc == 0; w++) {
                ag_groups* wg = &ch[w].g;
                uint32_t gi;
                if (ch[w].rc < 0) {
                    *r->e = ch[w].err;
                    rc = -1;
                    break;
                }
                for (gi = 0u; gi < wg->n && rc == 0; gi++) {
                    dyn_bson_val kv;
                    uint32_t dgi;
                    int k;
                    kv.type = wg->kt[gi];
                    kv.val = wg->pool ? wg->pool + wg->koff[gi] : (const uint8_t*)"";
                    kv.vlen = wg->kn[gi];
                    rc = group_key(s, &g, kv, r, &dgi);
                    if (rc < 0)
                        break;
                    for (k = 0; k < s->nacc; k++) {
                        if (acc_merge(&g.st[(size_t)dgi * (size_t)g.nacc + (size_t)k],
                                &wg->st[(size_t)gi * (size_t)wg->nacc + (size_t)k], s->acc[k].op)
                            < 0) {
                            rc = oom(r);
                            break;
                        }
                    }
                }
            }
            for (w = 0u; w < nw; w++)
                groups_free(&ch[w].g);
            free(ch);
            if (rc == 0)
                rc = group_emit(s, &g, out, r);
            groups_free(&g);
            return rc < 0 ? -1 : 0;
        }
    }
    fx_slot* sl = group_begin(s, &g, r);
    if (!sl) {
        groups_free(&g);
        return -1;
    }
    fx_setup(&c, s, NULL);
    if (fast)
        prs = fx_compile_all(s, &c);
    {
        rows_reader_t rr;
        rows_reader_init(&rr, in);
        if (fast && col && ids && prs) {
            uint32_t dslot[DD_COL_MAX_DICT + 1u];
            for (i = 0u; i <= DD_COL_MAX_DICT; i++)
                dslot[i] = UINT32_MAX;
            for (i = 0; i < n && rc == 0; i++) {
                c.doc = rows_reader_get(&rr, i, NULL, NULL);
                if (!c.doc)
                    continue;
                fx_row(&c, 1);
                rc = group_fast_dict(s, &g, &c, sl, prs, col, ids[i], dslot, r);
                if (dd_unlikely(rc == 0))
                    rc = group_slow(s, &g, c.doc, r);
                else if (rc > 0)
                    rc = 0;
            }
        } else if (fast && prs) {
            for (i = 0; i < n && rc == 0; i++) {
                c.doc = rows_reader_get(&rr, i, NULL, NULL);
                if (!c.doc)
                    continue;
                fx_row(&c, 1);
                rc = group_fast(s, &g, &c, sl, prs, r);
                if (dd_unlikely(rc == 0))
                    rc = group_slow(s, &g, c.doc, r);
                else if (rc > 0)
                    rc = 0;
            }
        } else {
            for (i = 0; i < n && rc == 0; i++) {
                const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
                if (doc)
                    rc = group_slow(s, &g, doc, r);
            }
        }
        rows_reader_release(&rr);
    }
    if (rc == 0)
        rc = group_emit(s, &g, out, r);
    fx_progs_free(prs, s->nacc + 1);
    free(sl);
    groups_free(&g);
    return rc < 0 ? -1 : 0;
}

static void xv_ext(dd_xv* v, dyn_bson_val b)
{
    v->type = b.type;
    v->inbuf = 0;
    v->n = b.vlen;
    v->p = b.val;
    v->off = 0;
}

static int unwind_group_one(ag_stage* su, ag_stage* sg, ag_groups* g, fx_ctx* c, fx_slot* sl,
    const fx_prog* prs, int fast, ag_run* r)
{
    dd_xv vals[2];
    int rc;
    if (fast)
        fx_row(c, 0);
    rc = fast && prs ? group_fast(sg, g, c, sl, prs, r) : 0;
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    if (c->el.type)
        xv_ext(&vals[0], c->el);
    else
        vals[0].type = 0;
    vals[1].type = DYN_BSON_NULL;
    vals[1].inbuf = 0;
    vals[1].n = 0;
    vals[1].p = (const uint8_t*)"";
    vals[1].off = 0;
    dd_xctx_reset(&r->x, c->doc);
    dyn_bson_w_reset(&r->w2);
    dyn_bson_w_doc_begin(&r->w2);
    write_tree(&r->w2, &su->tree, c->doc, vals, &r->x);
    dyn_bson_w_doc_end(&r->w2);
    if (r->w2.oom)
        return oom(r);
    return group_slow(sg, g, r->w2.p, r);
}

static int st_unwind_group(ag_stage* su, ag_stage* sg, dd_rows* in, dd_rows* out, ag_run* r)
{
    ag_groups g;
    fx_ctx c;
    uint32_t i;
    int rc = 0, fast = group_fast_ok(sg);
    fx_slot* sl = group_begin(sg, &g, r);
    rows_reader_t rr;
    if (!sl) {
        groups_free(&g);
        return -1;
    }
    fx_setup(&c, sg, &su->path);
    fx_prog* prs = fast ? fx_compile_all(sg, &c) : NULL;
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n && rc == 0; i++) {
        dyn_bson_val v;
        int found;
        c.doc = rows_reader_get(&rr, i, NULL, NULL);
        if (!c.doc)
            continue;
        c.el.type = 0;
        if (fast)
            fx_row(&c, 1);
        found = dd_path_get_exact(c.doc, &su->path, &v);
        if (found && v.type == DYN_BSON_ARRAY && dyn_bson_rd32(v.val) > 5) {
            dyn_bson_iter it;
            dyn_bson_iter_init(&it, v.val, v.vlen);
            while (rc == 0 && dyn_bson_iter_next(&it) > 0) {
                c.el = dyn_bson_iter_val(&it);
                rc = unwind_group_one(su, sg, &g, &c, sl, prs, fast, r);
            }
            continue;
        }
        if (found && v.type != DYN_BSON_ARRAY && v.type != DYN_BSON_NULL && v.type != DYN_BSON_UNDEFINED)
            c.el = v;
        else if (!su->preserve)
            continue;
        else if (found && v.type != DYN_BSON_ARRAY)
            c.el = v;
        else
            c.el.type = 0;
        rc = unwind_group_one(su, sg, &g, &c, sl, prs, fast, r);
    }
    rows_reader_release(&rr);
    if (rc == 0)
        rc = group_emit(sg, &g, out, r);
    fx_progs_free(prs, sg->nacc + 1);
    free(sl);
    groups_free(&g);
    return rc < 0 ? -1 : 0;
}

static int st_sort(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    dd_sortrec* rec;
    uint32_t i;
    int k;
    size_t rbytes = 0;
    rows_reader_t rr;
    if (in->has_view) {
        out->has_view = 1;
        out->view = in->view;
    }
    if (in->n == 0)
        return 0;
    if (DYN_CKD_MUL(&rbytes, (size_t)in->n, sizeof *rec))
        return oom(r);
    rec = malloc(rbytes);
    if (!rec)
        return oom(r);
    r->kb.n = 0;
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n; i++) {
        size_t from = r->kb.n;
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        if (doc)
            dd_sort_key(&s->sort, doc, &r->kb);
        if (r->kb.oom || r->kb.n > UINT32_MAX) {
            rows_reader_release(&rr);
            free(rec);
            return oom(r);
        }
        rec[i].off = (uint32_t)from;
        rec[i].len = (uint32_t)(r->kb.n - from);
        rec[i].id = i;
    }
    rows_reader_release(&rr);
    k = dd_sort_records(rec, in->n, r->kb.p, s->n);
    if (k < 0) {
        free(rec);
        return oom(r);
    }
    if (in->has_view) {
        if ((uint32_t)k > UINT32_MAX - out->n || rows_reserve_ids(out, out->n + (uint32_t)k) < 0) {
            free(rec);
            return oom(r);
        }
        for (i = 0; i < (uint32_t)k; i++)
            out->ids[out->n++] = in->ids[rec[i].id];
    } else {
        if ((uint32_t)k > UINT32_MAX - out->n || rows_reserve(out, out->n + (uint32_t)k) < 0) {
            free(rec);
            return oom(r);
        }
        for (i = 0; i < (uint32_t)k; i++)
            out->p[out->n++] = in->p[rec[i].id];
    }
    free(rec);
    return 0;
}

static int st_slice(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    uint64_t from = s->kind == S_SKIP ? s->n : 0, to = s->kind == S_LIMIT ? s->n : UINT64_MAX;
    uint64_t i, end = (uint64_t)in->n < to ? (uint64_t)in->n : to;
    if (in->has_view) {
        out->has_view = 1;
        out->view = in->view;
        if (from < end) {
            uint32_t add = (uint32_t)(end - from);
            if (add > UINT32_MAX - out->n || rows_reserve_ids(out, out->n + add) < 0)
                return oom(r);
            memcpy(out->ids + out->n, in->ids + from, (size_t)add * sizeof *out->ids);
            out->n += add;
        }
        return 0;
    }
    if (from < end) {
        uint32_t add = (uint32_t)(end - from);
        if (add > UINT32_MAX - out->n || rows_reserve(out, out->n + add) < 0)
            return oom(r);
    }
    for (i = from; i < end; i++)
        out->p[out->n++] = in->p[i];
    return 0;
}

static int st_count(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    if (in->n == 0)
        return 0;
    dyn_bson_w_reset(&r->w);
    dyn_bson_w_doc_begin(&r->w);
    dyn_bson_w_int32(&r->w, s->name, s->name_n, (int32_t)in->n);
    dyn_bson_w_doc_end(&r->w);
    return emit_w(r, out, &r->w);
}

typedef struct {
    dyn_ks_buf* kb;
    size_t* offs;
    uint32_t n, cap;
    int local;
    int oom;
} key_ctx;

static int key_visit(void* ud, dyn_bson_val v, int is_elem, int32_t aidx)
{
    key_ctx* k = ud;
    (void)aidx;
    if (k->local && !is_elem && v.type == DYN_BSON_ARRAY)
        return 0;
    if (v.type == 0 || v.type == DYN_BSON_UNDEFINED) {
        v.type = DYN_BSON_NULL;
        v.vlen = 0;
    }
    if (k->n + 1 >= k->cap) {
        uint32_t nc = k->cap ? k->cap * 2 : 16;
        size_t* no = realloc(k->offs, (size_t)nc * sizeof *no);
        if (!no) {
            k->oom = 1;
            return 1;
        }
        k->offs = no;
        k->cap = nc;
    }
    k->offs[k->n++] = k->kb->n;
    dyn_ks_value(k->kb, v, 0);
    if (k->kb->oom) {
        k->oom = 1;
        return 1;
    }
    return 0;
}

static int collect_keys(const uint8_t* doc, const dd_path* p, int local, dyn_ks_buf* kb, key_ctx* k)
{
    static const dyn_bson_val nul = { DYN_BSON_NULL, NULL, 0 };
    k->kb = kb;
    k->n = 0;
    k->local = local;
    k->oom = 0;
    kb->n = 0;
    dd_path_walk(doc, p, key_visit, k);
    if (!k->oom && k->n == 0)
        key_visit(k, nul, 0, -1);
    if (k->oom)
        return -1;
    if (k->n + 1 > k->cap) {
        uint32_t nc = k->cap ? (k->cap <= UINT32_MAX / 2u ? k->cap * 2u : 0u) : 8u;
        size_t* no;
        if (nc < k->n + 1u)
            nc = k->n + 1u;
        no = realloc(k->offs, (size_t)nc * sizeof *no);
        if (!no)
            return -1;
        k->offs = no;
        k->cap = nc;
    }
    k->offs[k->n] = kb->n;
    return 0;
}

static uint32_t grow_cap_u32(uint32_t cur, uint32_t init)
{
    if (cur == 0u)
        return init;
    return cur <= UINT32_MAX / 2u ? cur * 2u : 0u;
}

static int st_grow_u32(uint32_t** pp, uint32_t n)
{
    uint32_t* p;
    if (n == 0u)
        return -1;
    p = realloc(*pp, (size_t)n * sizeof *p);
    if (!p)
        return -1;
    *pp = p;
    return 0;
}

typedef struct {
    dd_kmap heads;
    uint32_t* offs;
    uint32_t* docs;
    uint32_t nkeys;
} ag_fidx;

static void fidx_free(ag_fidx* fx)
{
    free(fx->offs);
    free(fx->docs);
    dd_kmap_free(&fx->heads);
    memset(fx, 0, sizeof *fx);
}

static const dd_view* find_src_view(const ag_run* r, const char* name, size_t n)
{
    int q;
    for (q = 0; q < r->nsrc; q++) {
        if (r->srcs[q].name_n == n && memcmp(r->srcs[q].name, name, n) == 0)
            return &r->srcs[q].view;
    }
    return NULL;
}

static int fidx_build(ag_fidx* fx, const dd_view* fv, const dd_path* fpath,
    const dd_filter* flt, void* re_opaque, ag_run* r, key_ctx* kc)
{
    uint32_t* cnt = NULL;
    uint32_t* last_doc = NULL;
    uint32_t* tmp_kid = NULL;
    uint32_t* tmp_doc = NULL;
    uint32_t ckeys = 0, np = 0, cp = 0, j, k;
    int rc = 0;
    dd_view_rc_t vrc;
    memset(fx, 0, sizeof *fx);
    dd_kmap_init(&fx->heads);
    if (!fv || fv->ndocs == 0)
        return 0;
    if (!flt && dd_kmap_reserve(&fx->heads, fv->ndocs) < 0)
        return oom(r);
    dd_view_rc_init(&vrc, *fv);
    for (j = 0; j < fv->ndocs && rc == 0; j++) {
        const uint8_t* fidx = NULL;
        uint16_t boff = 0u;
        const uint8_t* fdoc = dd_view_rc_get_fidx(&vrc, j, NULL, &fidx, &boff);
        uint32_t t;
        if (!fdoc)
            continue;
        if (flt) {
            dd_match_ctx mc;
            dd_mc_init(&mc, r->e, re_opaque);
            mc.fidx = fidx;
            mc.bson_off = boff;
            if (!dd_filter_match(flt, fdoc, &mc)) {
                if (mc.failed) {
                    rc = -1;
                    break;
                }
                continue;
            }
        }
        if (collect_keys(fdoc, fpath, 0, &r->kb, kc) < 0) {
            rc = oom(r);
            break;
        }
        for (t = 0; t < kc->n; t++) {
            uint32_t ex, kid;
            int pr;
            pr = dd_kmap_put(&fx->heads, r->kb.p + kc->offs[t], kc->offs[t + 1] - kc->offs[t], fx->nkeys, &ex);
            if (pr < 0) {
                rc = oom(r);
                break;
            }
            if (pr == 1) {
                if (!cnt || !last_doc) {
                    rc = oom(r);
                    break;
                }
                kid = ex;
                if (cnt[kid] > 0u && last_doc[kid] == j)
                    continue;
            } else {
                if (fx->nkeys == ckeys) {
                    uint32_t nc = grow_cap_u32(ckeys, 256u);
                    if (nc <= ckeys || st_grow_u32(&cnt, nc) || st_grow_u32(&last_doc, nc)) {
                        rc = oom(r);
                        break;
                    }
                    ckeys = nc;
                }
                if (!cnt || !last_doc) {
                    rc = oom(r);
                    break;
                }
                kid = fx->nkeys++;
                cnt[kid] = 0u;
            }
            last_doc[kid] = j;
            cnt[kid]++;
            if (np == cp) {
                uint32_t nc = grow_cap_u32(cp, 256u);
                if (st_grow_u32(&tmp_kid, nc) || st_grow_u32(&tmp_doc, nc)) {
                    rc = oom(r);
                    break;
                }
                cp = nc;
            }
            tmp_kid[np] = kid;
            tmp_doc[np] = j;
            np++;
        }
    }
    dd_view_rc_release(&vrc);
    free(last_doc);
    if (rc == 0 && fx->nkeys > 0u && cnt) {
        uint32_t sum = 0u;
        size_t obytes = 0u, dbytes = 0u;
        if (DYN_CKD_MUL(&obytes, (size_t)fx->nkeys + 1u, sizeof *fx->offs)
            || DYN_CKD_MUL(&dbytes, (size_t)(np ? np : 1u), sizeof *fx->docs)) {
            rc = oom(r);
        } else {
            fx->offs = malloc(obytes);
            fx->docs = malloc(dbytes);
            if (!fx->offs || !fx->docs) {
                rc = oom(r);
            } else {
                for (k = 0u; k < fx->nkeys; k++) {
                    uint32_t c = cnt[k];
                    fx->offs[k] = sum;
                    cnt[k] = sum;
                    sum += c;
                }
                fx->offs[fx->nkeys] = sum;
                if (tmp_kid && tmp_doc) {
                    for (j = 0u; j < np; j++)
                        fx->docs[cnt[tmp_kid[j]]++] = tmp_doc[j];
                }
            }
        }
    }
    free(cnt);
    free(tmp_kid);
    free(tmp_doc);
    return rc;
}

static int st_lookup(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    const dd_view* fv = find_src_view(r, s->from, s->from_n);
    ag_fidx fx;
    uint32_t i, *hits = NULL, ch = 0, *seen = NULL, gen = 0;
    key_ctx kc;
    dyn_bson_w aw;
    rows_reader_t rr;
    dd_view_rc_t fvrc;
    int rc = 0;
    memset(&kc, 0, sizeof kc);
    memset(&fvrc, 0, sizeof fvrc);
    dyn_bson_w_init(&aw);
    rc = fidx_build(&fx, fv, &s->foreign, NULL, NULL, r, &kc);
    if (fv)
        dd_view_rc_init(&fvrc, *fv);
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n && rc == 0; i++) {
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        dd_xv vals[1];
        uint32_t t, idx = 0, nh = 0;
        if (!doc)
            continue;
        if (collect_keys(doc, &s->local, 1, &r->kb, &kc) < 0) {
            rc = oom(r);
            break;
        }
        dyn_bson_w_reset(&aw);
        dyn_bson_w_doc_begin(&aw);
        if (kc.n == 1u) {
            uint32_t kid;
            if (fv && dd_kmap_get(&fx.heads, r->kb.p + kc.offs[0], kc.offs[1] - kc.offs[0], &kid)) {
                uint32_t h = fx.offs[kid], end = fx.offs[kid + 1u];
                const uint32_t* fdocs = fx.docs;
                for (; h < end; h++) {
                    uint32_t flen = 0u;
                    const uint8_t* fd = dd_view_rc_get(&fvrc, fdocs[h], &flen);
                    if (!fd)
                        continue;
                    dyn_bson_w_index_key(&aw, DYN_BSON_DOC, idx++);
                    dyn_bson_w_bytes(&aw, fd, flen);
                }
            }
        } else if (kc.n > 1u && fx.nkeys > 0u && fv) {
            const uint32_t* offs = fx.offs;
            const uint32_t* fdocs = fx.docs;
            if (!seen) {
                seen = calloc(fv->ndocs, sizeof *seen);
                if (!seen) {
                    rc = oom(r);
                    break;
                }
            }
            if (++gen == 0u) {
                memset(seen, 0, (size_t)fv->ndocs * sizeof *seen);
                gen = 1u;
            }
            for (t = 0u; t < kc.n && rc == 0; t++) {
                uint32_t kid, h, end;
                if (!dd_kmap_get(&fx.heads, r->kb.p + kc.offs[t], kc.offs[t + 1u] - kc.offs[t], &kid))
                    continue;
                h = offs[kid];
                end = offs[kid + 1u];
                for (; h < end; h++) {
                    uint32_t dno = fdocs[h];
                    if (seen[dno] == gen)
                        continue;
                    seen[dno] = gen;
                    if (nh == ch) {
                        uint32_t nc = grow_cap_u32(ch, 64u);
                        if (st_grow_u32(&hits, nc)) {
                            rc = oom(r);
                            break;
                        }
                        ch = nc;
                    }
                    hits[nh++] = dno;
                }
            }
            if (rc)
                break;
            if (nh > 1u)
                radix_sort_u32(hits, nh);
            for (t = 0u; t < nh; t++) {
                uint32_t flen = 0u;
                const uint8_t* fd = dd_view_rc_get(&fvrc, hits[t], &flen);
                if (!fd)
                    continue;
                dyn_bson_w_index_key(&aw, DYN_BSON_DOC, idx++);
                dyn_bson_w_bytes(&aw, fd, flen);
            }
        }
        dyn_bson_w_doc_end(&aw);
        if (aw.oom) {
            rc = oom(r);
            break;
        }
        if (aw.n > 16u * 1024 * 1024) {
            rc = dd_fail(r->e, DD_E_TOOLARGE, "$lookup produced an array larger than 16MB");
            break;
        }
        vals[0].type = DYN_BSON_ARRAY;
        vals[0].inbuf = 0;
        vals[0].n = (uint32_t)aw.n;
        vals[0].p = aw.p;
        vals[0].off = 0;
        dyn_bson_w_reset(&r->w);
        dyn_bson_w_doc_begin(&r->w);
        write_tree(&r->w, &s->tree, doc, vals, &r->x);
        dyn_bson_w_doc_end(&r->w);
        rc = emit_w(r, out, &r->w);
    }
    rows_reader_release(&rr);
    if (fv)
        dd_view_rc_release(&fvrc);
    free(seen);
    free(kc.offs);
    free(hits);
    dyn_bson_w_free(&aw);
    fidx_free(&fx);
    return rc;
}

static void write_doc_with_depth(dyn_bson_w* aw, const uint8_t* fd, const char* df, size_t dfn, int64_t depth)
{
    if (!df) {
        dyn_bson_w_bytes(aw, fd, dyn_bson_rd32(fd));
        return;
    }
    {
        dyn_bson_iter it;
        dyn_bson_w_doc_begin(aw);
        dyn_bson_iter_init(&it, fd, dyn_bson_rd32(fd));
        while (dyn_bson_iter_next(&it) > 0) {
            if (it.klen == dfn && memcmp(it.key, df, dfn) == 0)
                continue;
            dyn_bson_w_value(aw, it.key, it.klen, dyn_bson_iter_val(&it));
        }
        dyn_bson_w_int64(aw, df, dfn, depth);
        dyn_bson_w_doc_end(aw);
    }
}

static int kc_push_val(key_ctx* kc, dyn_ks_buf* kb, dyn_bson_val el)
{
    if (el.type == 0 || el.type == DYN_BSON_NULL || el.type == DYN_BSON_UNDEFINED)
        return 0;
    if (kc->n == kc->cap) {
        uint32_t nc = grow_cap_u32(kc->cap, 16u);
        size_t* no;
        if (nc == 0u || nc == UINT32_MAX)
            return -1;
        no = realloc(kc->offs, ((size_t)nc + 1u) * sizeof *no);
        if (!no)
            return -1;
        kc->offs = no;
        kc->cap = nc;
    }
    kc->offs[kc->n] = kb->n;
    dyn_ks_value(kb, el, 0);
    if (kb->oom)
        return -1;
    kc->n++;
    return 0;
}

static int kc_push_val_or_arr(key_ctx* kc, dyn_ks_buf* kb, dyn_bson_val v, int depth)
{
    if (v.type == DYN_BSON_ARRAY && depth < 64) {
        dyn_bson_iter ai;
        dyn_bson_iter_init(&ai, v.val, v.vlen);
        while (dyn_bson_iter_next(&ai) > 0) {
            if (kc_push_val_or_arr(kc, kb, dyn_bson_iter_val(&ai), depth + 1) < 0)
                return -1;
        }
        return 0;
    }
    return kc_push_val(kc, kb, v);
}

static int graph_key_visit(void* arg, dyn_bson_val v, int is_elem, int32_t arr_idx)
{
    key_ctx* kc = arg;
    (void)arr_idx;
    if ((!is_elem && v.type == DYN_BSON_ARRAY) || kc->oom)
        return 0;
    if (kc_push_val_or_arr(kc, kc->kb, v, 0) < 0) {
        kc->oom = 1;
        return 1;
    }
    return 0;
}

static int st_graph_lookup(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    const dd_view* fv = find_src_view(r, s->from, s->from_n);
    ag_fidx fx;
    uint32_t* vis = NULL;
    uint32_t* cur = NULL;
    uint32_t* nxt = NULL;
    uint32_t* res_doc = NULL;
    uint32_t* res_dep = NULL;
    uint32_t ccap = 0, ncap = 0, rcap = 0, gen = 0, i;
    key_ctx kc;
    dyn_bson_w aw;
    rows_reader_t rr;
    dd_view_rc_t fvrc;
    int rc = 0;
    memset(&kc, 0, sizeof kc);
    memset(&fvrc, 0, sizeof fvrc);
    dyn_bson_w_init(&aw);
    rc = fidx_build(&fx, fv, &s->foreign, s->has_f ? &s->f : NULL, s->has_f ? s->f.re_opaque : NULL, r, &kc);
    if (rc == 0 && fv && fv->ndocs > 0) {
        vis = calloc(fv->ndocs, sizeof *vis);
        if (!vis)
            rc = oom(r);
    }
    if (fv)
        dd_view_rc_init(&fvrc, *fv);
    rows_reader_init(&rr, in);
    for (i = 0; i < in->n && rc == 0; i++) {
        const uint8_t* doc = rows_reader_get(&rr, i, NULL, NULL);
        dd_xv sv, vals[1];
        dyn_bson_val sval;
        uint32_t nres = 0, ncur = 0, nnxt = 0, depth = 0, idx = 0, t;
        if (!doc)
            continue;
        if (++gen == 0 && fv && fv->ndocs > 0) {
            memset(vis, 0, (size_t)fv->ndocs * sizeof *vis);
            gen = 1;
        }
        dd_xctx_reset(&r->x, doc);
        if (dd_expr_eval(s->expr, &r->x, &sv) < 0) {
            rc = -1;
            break;
        }
        sval = dd_xv_val(&r->x, &sv);
        r->kb.n = 0;
        kc.n = 0;
        kc.kb = &r->kb;
        kc.oom = 0;
        if (kc_push_val_or_arr(&kc, &r->kb, sval, 0) < 0) {
            rc = oom(r);
            break;
        }
        if (kc.n > 0 && kc.offs) {
            size_t kbn = r->kb.n;
            kc.offs[kc.n] = kbn;
        }
        while (rc == 0 && kc.n > 0 && fv) {
            const uint32_t kn = kc.n;
            const size_t* koffs = kc.offs;
            const uint8_t* kbp = r->kb.p;
            for (t = 0; t < kn && rc == 0; t++) {
                uint32_t h, end, kid;
                if (!dd_kmap_get(&fx.heads, kbp + koffs[t], koffs[t + 1] - koffs[t], &kid))
                    continue;
                h = fx.offs[kid];
                end = fx.offs[kid + 1u];
                for (; h < end; h++) {
                    uint32_t dno = fx.docs[h];
                    if (vis[dno] == gen)
                        continue;
                    vis[dno] = gen;
                    if (nres == rcap) {
                        uint32_t nc = grow_cap_u32(rcap, 32u);
                        if (st_grow_u32(&res_doc, nc) || st_grow_u32(&res_dep, nc)) {
                            rc = oom(r);
                            break;
                        }
                        rcap = nc;
                    }
                    res_doc[nres] = dno;
                    res_dep[nres] = depth;
                    nres++;
                    if (nnxt == ncap) {
                        uint32_t nc = grow_cap_u32(ncap, 32u);
                        if (st_grow_u32(&nxt, nc)) {
                            rc = oom(r);
                            break;
                        }
                        ncap = nc;
                    }
                    nxt[nnxt++] = dno;
                }
            }
            if (rc != 0 || nnxt == 0 || (s->has_max_depth && (uint64_t)depth >= s->n))
                break;
            depth++;
            {
                uint32_t* tmp = cur;
                uint32_t tc = ccap;
                cur = nxt;
                ccap = ncap;
                nxt = tmp;
                ncap = tc;
                ncur = nnxt;
                nnxt = 0;
            }
            r->kb.n = 0;
            kc.n = 0;
            kc.oom = 0;
            for (t = 0; t < ncur && rc == 0; t++) {
                const uint8_t* cdoc = dd_view_rc_get(&fvrc, cur[t], NULL);
                if (cdoc)
                    dd_path_walk(cdoc, &s->local, graph_key_visit, &kc);
                if (kc.oom)
                    rc = oom(r);
            }
            if (kc.n > 0 && kc.offs)
                kc.offs[kc.n] = r->kb.n;
        }
        if (rc)
            break;
        dyn_bson_w_reset(&aw);
        dyn_bson_w_doc_begin(&aw);
        for (t = 0; t < nres; t++) {
            const uint8_t* rdoc = fv ? dd_view_rc_get(&fvrc, res_doc[t], NULL) : NULL;
            if (!rdoc)
                continue;
            dyn_bson_w_index_key(&aw, DYN_BSON_DOC, idx++);
            write_doc_with_depth(&aw, rdoc, s->depth_field, s->depth_n, (int64_t)res_dep[t]);
            if (aw.oom) {
                rc = oom(r);
                break;
            }
            if (aw.n > 16u * 1024 * 1024) {
                rc = dd_fail(r->e, DD_E_TOOLARGE, "$graphLookup produced an array larger than 16MB");
                break;
            }
        }
        if (rc)
            break;
        dyn_bson_w_doc_end(&aw);
        if (aw.oom) {
            rc = oom(r);
            break;
        }
        if (aw.n > 16u * 1024 * 1024) {
            rc = dd_fail(r->e, DD_E_TOOLARGE, "$graphLookup produced an array larger than 16MB");
            break;
        }
        vals[0].type = DYN_BSON_ARRAY;
        vals[0].inbuf = 0;
        vals[0].n = (uint32_t)aw.n;
        vals[0].p = aw.p;
        vals[0].off = 0;
        dyn_bson_w_reset(&r->w);
        dyn_bson_w_doc_begin(&r->w);
        write_tree(&r->w, &s->tree, doc, vals, &r->x);
        dyn_bson_w_doc_end(&r->w);
        rc = emit_w(r, out, &r->w);
    }
    rows_reader_release(&rr);
    if (fv)
        dd_view_rc_release(&fvrc);
    free(kc.offs);
    free(vis);
    free(cur);
    free(nxt);
    free(res_doc);
    free(res_dep);
    dyn_bson_w_free(&aw);
    fidx_free(&fx);
    return rc;
}

static int run_from(dd_agg* a, int from, dd_rows** io, ag_run* r);

static int st_facet(ag_stage* s, dd_rows* in, dd_rows* out, ag_run* r)
{
    dyn_bson_w w;
    int f, rc = 0;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    for (f = 0; f < s->nfacets && rc == 0; f++) {
        dd_rows* sub = rows_new();
        uint32_t i;
        size_t pbytes = 0;
        if (!sub) {
            rc = oom(r);
            break;
        }
        if (in->has_view) {
            sub->has_view = 1;
            sub->view = in->view;
            if (in->n) {
                if (DYN_CKD_MUL(&pbytes, (size_t)in->n, sizeof *sub->ids) || !(sub->ids = malloc(pbytes))) {
                    dd_rows_free(sub);
                    rc = oom(r);
                    break;
                }
                memcpy(sub->ids, in->ids, pbytes);
            }
            sub->n = sub->ids_cap = in->n;
        } else {
            if (in->n && (DYN_CKD_MUL(&pbytes, (size_t)in->n, sizeof *sub->p) || !(sub->p = malloc(pbytes)))) {
                dd_rows_free(sub);
                rc = oom(r);
                break;
            }
            if (in->n)
                memcpy(sub->p, in->p, pbytes);
            sub->n = sub->cap = in->n;
        }
        if (run_from(s->facets[f], 0, &sub, r) < 0) {
            dd_rows_free(sub);
            rc = -1;
            break;
        }
        dyn_bson_w_sub_begin(&w, DYN_BSON_ARRAY, s->fnames[f], s->fnlens[f]);
        {
            rows_reader_t sr;
            uint32_t fi = 0u;
            rows_reader_init(&sr, sub);
            for (i = 0; i < sub->n; i++) {
                const uint8_t* sdoc = rows_reader_get(&sr, i, NULL, NULL);
                if (!sdoc)
                    continue;
                dyn_bson_w_index_key(&w, DYN_BSON_DOC, fi++);
                dyn_bson_w_bytes(&w, sdoc, dyn_bson_rd32(sdoc));
            }
            rows_reader_release(&sr);
        }
        dyn_bson_w_doc_end(&w);
        dd_rows_free(sub);
        if (w.n > 16u * 1024 * 1024)
            rc = dd_fail(r->e, DD_E_TOOLARGE, "$facet produced a document larger than 16MB");
    }
    dyn_bson_w_doc_end(&w);
    if (rc == 0)
        rc = emit_w(r, out, &w);
    dyn_bson_w_free(&w);
    return rc;
}

static int run_from(dd_agg* a, int from, dd_rows** io, ag_run* r)
{
    int i;
    for (i = from; i < a->n; i++) {
        ag_stage* s = &a->st[i];
        dd_rows* in = *io;
        dd_rows* out = rows_new();
        int rc, fresh = 1;
        if (!out)
            return oom(r);
        switch (s->kind) {
        case S_MATCH:
            rc = st_match(s, in, out, r);
            fresh = 0;
            break;
        case S_PROJECT:
        case S_ADDFIELDS:
        case S_UNSET:
            rc = st_project(s, in, out, r);
            break;
        case S_REPLACEROOT:
            rc = st_replaceroot(s, in, out, r);
            break;
        case S_UNWIND:
            if (i + 1 < a->n && a->st[i + 1].kind == S_GROUP && !s->has_index) {
                rc = st_unwind_group(s, &a->st[i + 1], in, out, r);
                i++;
            } else if (i + 1 < a->n && a->st[i + 1].kind == S_COUNT) {
                rc = st_unwind_count(s, &a->st[i + 1], in, out, r);
                i++;
            } else
                rc = st_unwind(s, in, out, r);
            break;
        case S_GROUP:
            rc = st_group(s, in, out, r);
            break;
        case S_SORT:
            rc = st_sort(s, in, out, r);
            fresh = 0;
            break;
        case S_LIMIT:
        case S_SKIP:
            rc = st_slice(s, in, out, r);
            fresh = 0;
            break;
        case S_COUNT:
            rc = st_count(s, in, out, r);
            break;
        case S_LOOKUP:
            rc = st_lookup(s, in, out, r);
            break;
        case S_GRAPHLOOKUP:
            rc = st_graph_lookup(s, in, out, r);
            break;
        case S_FACET:
            rc = st_facet(s, in, out, r);
            break;
        default:
            rc = dd_fail(r->e, DD_E_INTERNAL, "unknown stage kind %d", s->kind);
            break;
        }
        if (rc < 0) {
            dd_rows_free(out);
            return -1;
        }
        r->group_col = NULL;
        r->group_ids = NULL;
        r->group_nids = 0u;
        if (!fresh)
            rows_adopt(out, in);
        dd_rows_free(in);
        *io = out;
    }
    return 0;
}

int dd_agg_stream_ok(const dd_agg* a)
{
    int i;
    for (i = 0; i < a->n; i++)
        switch (a->st[i].kind) {
        case S_MATCH:
        case S_PROJECT:
        case S_ADDFIELDS:
        case S_UNSET:
        case S_REPLACEROOT:
            break;
        default:
            return 0;
        }
    return 1;
}

static int agg_exec(dd_agg* a, int from, dd_rows* rows, const dd_agg_source* srcs, int nsrc, int64_t now_ms,
    dd_rows** out, dd_err* e)
{
    ag_run r;
    int rc;
    memset(&r, 0, sizeof r);
    r.srcs = srcs;
    r.nsrc = nsrc;
    r.has_regex = a->has_regex;
    r.e = e;
    if (from == a->prefix) {
        r.group_col = a->group_col;
        r.group_ids = a->group_ids;
        r.group_nids = a->group_nids;
    }
    dd_xctx_init(&r.x, now_ms, e);
    r.x.re_opaque = a->re_opaque;
    dyn_bson_w_init(&r.w);
    dyn_bson_w_init(&r.w2);
    dyn_ks_init(&r.kb);
    rc = run_from(a, from, &rows, &r);
    a->group_col = NULL;
    a->group_ids = NULL;
    a->group_nids = 0u;
    dd_xctx_free(&r.x);
    dyn_bson_w_free(&r.w);
    dyn_bson_w_free(&r.w2);
    dyn_ks_free(&r.kb);
    if (rc < 0) {
        dd_rows_free(rows);
        return -1;
    }
    if (rows->has_view && rows_materialize(rows, e) < 0) {
        dd_rows_free(rows);
        return -1;
    }
    *out = rows;
    return 0;
}

int dd_agg_run(dd_agg* a, int whole, dd_view input_view, const uint32_t* input_ids, uint32_t ninput,
    const dd_agg_source* srcs, int nsrc, int64_t now_ms, dd_rows** out, dd_err* e)
{
    dd_rows* rows = rows_new();
    uint32_t i;
    *out = NULL;
    if (!rows)
        return dd_fail(e, DD_E_OOM, "out of memory");
    if (input_view.store) {
        rows->has_view = 1;
        rows->view = input_view;
        if (input_ids) {
            if (ninput && rows_reserve_ids(rows, ninput) < 0) {
                dd_rows_free(rows);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            if (ninput)
                memcpy(rows->ids, input_ids, (size_t)ninput * sizeof *rows->ids);
            rows->n = ninput;
        } else {
            dd_view_rc_t vrc;
            dd_view_rc_init(&vrc, input_view);
            for (i = 0u; i < input_view.ndocs; i++) {
                if (dd_view_rc_is_live(&vrc, i) && rows_push_id(rows, i) < 0) {
                    dd_view_rc_release(&vrc);
                    dd_rows_free(rows);
                    return dd_fail(e, DD_E_OOM, "out of memory");
                }
            }
            dd_view_rc_release(&vrc);
        }
    } else if (input_view.docs) {
        uint32_t cnt = input_ids ? ninput : input_view.ndocs;
        if (cnt && rows_reserve(rows, cnt) < 0) {
            dd_rows_free(rows);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
        for (i = 0u; i < cnt; i++) {
            uint32_t idx = input_ids ? input_ids[i] : i;
            if (idx < input_view.ndocs && input_view.docs[idx])
                rows->p[rows->n++] = input_view.docs[idx];
        }
    }
    return agg_exec(a, whole ? 0 : a->prefix, rows, srcs, nsrc, now_ms, out, e);
}

int dd_agg_count_ok(const dd_agg* a)
{
    const ag_stage* s;
    dyn_bson_val v;
    int k;
    if (a->prefix >= a->n)
        return 0;
    s = &a->st[a->prefix];
    if (s->kind == S_COUNT)
        return 1;
    if (s->kind != S_GROUP || s->bucket || s->nacc < 1 || !dd_expr_lit(s->expr, &v) || v.type != DYN_BSON_NULL)
        return 0;
    for (k = 0; k < s->nacc; k++)
        if (s->acc[k].op != A_SUM || !dd_expr_lit(s->acc[k].arg, &v) || v.type != DYN_BSON_INT32)
            return 0;
    return 1;
}

int dd_agg_run_count(dd_agg* a, uint32_t n, const dd_agg_source* srcs, int nsrc, int64_t now_ms, dd_rows** out,
    dd_err* e)
{
    dd_rows* rows = rows_new();
    const ag_stage* s = &a->st[a->prefix];
    dyn_bson_w w;
    int k;
    *out = NULL;
    if (!rows)
        return dd_fail(e, DD_E_OOM, "out of memory");
    if (n) {
        dyn_bson_w_init(&w);
        dyn_bson_w_doc_begin(&w);
        if (s->kind == S_COUNT) {
            dyn_bson_w_int32(&w, s->name, s->name_n, (int32_t)n);
        } else {
            dyn_bson_w_null(&w, "_id", 3);
            for (k = 0; k < s->nacc; k++) {
                dyn_bson_val v;
                int64_t t;
                dd_expr_lit(s->acc[k].arg, &v);
                t = (int64_t)(int32_t)dyn_bson_rd32(v.val) * (int64_t)n;
                if (t > INT32_MAX || t < INT32_MIN)
                    dyn_bson_w_int64(&w, s->acc[k].name, s->acc[k].nlen, t);
                else
                    dyn_bson_w_int32(&w, s->acc[k].name, s->acc[k].nlen, (int32_t)t);
            }
        }
        dyn_bson_w_doc_end(&w);
        if (w.oom || rows_push_copy(rows, w.p, w.n) < 0) {
            dyn_bson_w_free(&w);
            dd_rows_free(rows);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
        dyn_bson_w_free(&w);
    }
    return agg_exec(a, a->prefix + 1, rows, srcs, nsrc, now_ms, out, e);
}
