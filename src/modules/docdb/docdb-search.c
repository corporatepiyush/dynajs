#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <malloc.h>
#endif
#include "docdb-internal.h"
#include "core/dyn-ftsk.h"
#include "core/dyn-par.h"
#include "core/dyn-simdk.h"
#include "core/vec/veck-rerank.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_DOCDB)

#define SRCH_MAX_LIMIT 100000u
#define SRCH_MAX_PIPES 32u
#define SRCH_MAX_DIM 65536u
#define SRCH_DEFAULT_SF "_searchScore"
#define SRCH_DEFAULT_FTS_LIMIT 100u
#define SRCH_CACHE_MAX_FTS 4
#define SRCH_CACHE_MAX_FTS_BYTES (128u * 1024u * 1024u)

typedef struct {
    _Atomic uint32_t refs;
    uint64_t version;
    uint64_t last_used;
    uint32_t nf;
    char* names[FTSK_MAX_FIELDS];
    size_t lens[FTSK_MAX_FIELDS];
    dd_path paths[FTSK_MAX_FIELDS];
    ftsk_index_t* idx;
} fts_cache_entry;

struct DocSearchCache {
    _Alignas(64) _Atomic uint32_t refs;
    _Alignas(64) pthread_mutex_t mu;
    uint64_t clock;
    fts_cache_entry* fts[SRCH_CACHE_MAX_FTS];
};

static void* alloc_aligned64(size_t bytes)
{
    void* p = NULL;
    if (bytes == 0u)
        bytes = 64u;
#if defined(_WIN32)
    return _aligned_malloc(bytes, 64u);
#else
    if (posix_memalign(&p, 64u, bytes) != 0)
        return NULL;
    return p;
#endif
}

static void free_aligned64(void* p)
{
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

static void fts_entry_release(fts_cache_entry* e)
{
    uint32_t i;
    if (!e)
        return;
    if (atomic_fetch_sub_explicit(&e->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    for (i = 0u; i < e->nf; i++) {
        free(e->names[i]);
        dd_path_free(&e->paths[i]);
    }
    ftsk_index_free(e->idx);
    free(e);
}

static int doc_field_eq(const uint8_t* old_doc, const uint8_t* new_doc, const dd_path* p)
{
    dyn_bson_val vo, vn;
    int fo = dd_path_get_exact(old_doc, p, &vo);
    int fn = dd_path_get_exact(new_doc, p, &vn);
    if (fo != fn)
        return 0;
    if (!fo)
        return 1;
    if (vo.type != vn.type || vo.vlen != vn.vlen)
        return 0;
    return vo.vlen == 0u || memcmp(vo.val, vn.val, vo.vlen) == 0;
}

static void search_cache_on_update_cb(void* p, uint64_t new_ver, const uint8_t* old_doc, const uint8_t* new_doc)
{
    DocSearchCache* sc = p;
    int i;
    uint32_t j;
    if (!sc || !old_doc || !new_doc || new_ver == 0u)
        return;
    pthread_mutex_lock(&sc->mu);
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++) {
        fts_cache_entry* e = sc->fts[i];
        int same = 1;
        if (!e || e->version != new_ver - 1u)
            continue;
        for (j = 0u; j < e->nf; j++) {
            if (!e->paths[j].n || !doc_field_eq(old_doc, new_doc, &e->paths[j])) {
                same = 0;
                break;
            }
        }
        if (same)
            e->version = new_ver;
    }
    pthread_mutex_unlock(&sc->mu);
}

void docdb_search_cache_release(DocSearchCache* sc)
{
    int i;
    if (!sc)
        return;
    if (atomic_fetch_sub_explicit(&sc->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++)
        fts_entry_release(sc->fts[i]);
    pthread_mutex_destroy(&sc->mu);
    free_aligned64(sc);
}

static void search_cache_free_cb(void* p)
{
    docdb_search_cache_release(p);
}

DocSearchCache* docdb_search_cache_get(dd_coll* c)
{
    DocSearchCache* sc;
    if (!c)
        return NULL;
    if (c->search_cache) {
        sc = c->search_cache;
        atomic_fetch_add_explicit(&sc->refs, 1u, memory_order_relaxed);
        return sc;
    }
    sc = alloc_aligned64(sizeof *sc);
    if (!sc)
        return NULL;
    memset(sc, 0, sizeof *sc);
    if (pthread_mutex_init(&sc->mu, NULL) != 0) {
        free_aligned64(sc);
        return NULL;
    }
    /* One ref owned by dd_coll->search_cache, one returned to the caller. */
    atomic_init(&sc->refs, 2u);
    c->search_cache = sc;
    c->search_cache_free = search_cache_free_cb;
    c->search_cache_on_update = search_cache_on_update_cb;
    return sc;
}

static int fts_entry_match(const fts_cache_entry* e, uint64_t version, const ftsk_field_spec_t* fspecs, uint32_t nf)
{
    uint32_t i;
    if (!e || e->version != version || e->nf != nf)
        return 0;
    for (i = 0u; i < nf; i++) {
        if (e->lens[i] != fspecs[i].name_len || memcmp(e->names[i], fspecs[i].name, fspecs[i].name_len) != 0)
            return 0;
    }
    return 1;
}

static fts_cache_entry* cache_find_fts(DocSearchCache* sc, uint64_t version, const ftsk_field_spec_t* fspecs,
    uint32_t nf)
{
    int i;
    if (!sc)
        return NULL;
    pthread_mutex_lock(&sc->mu);
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++) {
        if (fts_entry_match(sc->fts[i], version, fspecs, nf)) {
            fts_cache_entry* e = sc->fts[i];
            e->last_used = ++sc->clock;
            atomic_fetch_add_explicit(&e->refs, 1u, memory_order_relaxed);
            pthread_mutex_unlock(&sc->mu);
            return e;
        }
    }
    pthread_mutex_unlock(&sc->mu);
    return NULL;
}

static fts_cache_entry* cache_put_fts(DocSearchCache* sc, uint64_t version, const ftsk_field_spec_t* fspecs,
    uint32_t nf, ftsk_index_t* idx)
{
    fts_cache_entry *ne = NULL, *old = NULL;
    uint32_t j;
    int i, victim = 0;
    if (!sc)
        return NULL;
    ne = calloc(1, sizeof *ne);
    if (!ne)
        return NULL;
    for (j = 0u; j < nf; j++) {
        ne->names[j] = malloc(fspecs[j].name_len);
        if (!ne->names[j] || dd_path_parse(&ne->paths[j], fspecs[j].name, fspecs[j].name_len, NULL) < 0) {
            uint32_t k;
            free(ne->names[j]);
            for (k = 0u; k < j; k++) {
                free(ne->names[k]);
                dd_path_free(&ne->paths[k]);
            }
            free(ne);
            return NULL;
        }
        memcpy(ne->names[j], fspecs[j].name, fspecs[j].name_len);
        ne->lens[j] = fspecs[j].name_len;
    }
    /* Takes ownership of idx; one ref for cache slot, one for caller. */
    atomic_init(&ne->refs, 2u);
    ne->version = version;
    ne->nf = nf;
    ne->idx = idx;
    pthread_mutex_lock(&sc->mu);
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++) {
        if (fts_entry_match(sc->fts[i], version, fspecs, nf)) {
            fts_cache_entry* ex = sc->fts[i];
            ex->last_used = ++sc->clock;
            atomic_fetch_add_explicit(&ex->refs, 1u, memory_order_relaxed);
            pthread_mutex_unlock(&sc->mu);
            for (j = 0u; j < nf; j++) {
                free(ne->names[j]);
                dd_path_free(&ne->paths[j]);
            }
            ftsk_index_free(ne->idx);
            free(ne);
            return ex;
        }
    }
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++) {
        if (sc->fts[i] && sc->fts[i]->version > version) {
            pthread_mutex_unlock(&sc->mu);
            /* Stale writer: keep newer cache slot intact; caller releases ne via fts_entry_release. */
            atomic_store_explicit(&ne->refs, 1u, memory_order_relaxed);
            return ne;
        }
    }
    for (i = 0; i < SRCH_CACHE_MAX_FTS; i++) {
        if (!sc->fts[i]) {
            victim = i;
            break;
        }
        if (sc->fts[i]->version < sc->fts[victim]->version
            || (sc->fts[i]->version == sc->fts[victim]->version
                && sc->fts[i]->last_used < sc->fts[victim]->last_used))
            victim = i;
    }
    old = sc->fts[victim];
    ne->last_used = ++sc->clock;
    sc->fts[victim] = ne;
    pthread_mutex_unlock(&sc->mu);
    fts_entry_release(old);
    return ne;
}

enum {
    SRCH_NONE = 0,
    SRCH_VECTOR = 1,
    SRCH_TEXT = 2,
    SRCH_RRF = 3,
};

enum {
    VEC_COSINE = 0,
    VEC_EUCLIDEAN = 1,
    VEC_DOT = 2,
};

typedef struct {
    uint64_t docno;
    double score;
} srch_hit;

typedef struct {
    uint32_t cap, n;
    srch_hit* a;
} srch_heap;

static int stage_kind_of(const char* k, size_t n)
{
    if (n == 13u && memcmp(k, "$vectorSearch", 13u) == 0)
        return SRCH_VECTOR;
    if (n == 7u && memcmp(k, "$search", 7u) == 0)
        return SRCH_TEXT;
    if (n == 11u && memcmp(k, "$rankFusion", 11u) == 0)
        return SRCH_RRF;
    return SRCH_NONE;
}

static int stage0_info(const uint8_t* pipe, int* out_kind, dyn_bson_val* out_spec, dd_err* e)
{
    dyn_bson_iter it, si;
    dyn_bson_val st;
    int kind;
    *out_kind = SRCH_NONE;
    if (out_spec)
        memset(out_spec, 0, sizeof *out_spec);
    if (!pipe)
        return 0;
    dyn_bson_iter_init(&it, pipe, dyn_bson_rd32(pipe));
    if (dyn_bson_iter_next(&it) <= 0)
        return 0;
    st = dyn_bson_iter_val(&it);
    if (st.type != DYN_BSON_DOC)
        return 0;
    dyn_bson_iter_init(&si, st.val, st.vlen);
    if (dyn_bson_iter_next(&si) <= 0)
        return 0;
    kind = stage_kind_of(si.key, si.klen);
    if (kind == SRCH_NONE)
        return 0;
    if (dyn_bson_iter_next(&si) > 0)
        return dd_fail(e, 40323, "a pipeline stage specification object must contain exactly one field");
    dyn_bson_iter_init(&si, st.val, st.vlen);
    dyn_bson_iter_next(&si);
    *out_kind = kind;
    if (out_spec)
        *out_spec = dyn_bson_iter_val(&si);
    return kind;
}

int docdb_search_head(const uint8_t* pipe)
{
    dyn_bson_iter it, si;
    dyn_bson_val st;
    if (!pipe)
        return 0;
    dyn_bson_iter_init(&it, pipe, dyn_bson_rd32(pipe));
    if (dyn_bson_iter_next(&it) <= 0)
        return 0;
    st = dyn_bson_iter_val(&it);
    if (st.type != DYN_BSON_DOC)
        return 0;
    dyn_bson_iter_init(&si, st.val, st.vlen);
    if (dyn_bson_iter_next(&si) <= 0)
        return 0;
    if (si.klen == 0u || si.key[0] != '$')
        return 0;
    if (stage_kind_of(si.key, si.klen) == SRCH_NONE)
        return 0;
    return dyn_bson_iter_next(&si) <= 0 ? 1 : 0;
}

static int bson_has_regex(const uint8_t* doc, uint32_t len, int depth)
{
    dyn_bson_iter it;
    if (depth > 64)
        return 1;
    dyn_bson_iter_init(&it, doc, len);
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val v = dyn_bson_iter_val(&it);
        if (it.klen == 6u && memcmp(it.key, "$regex", 6u) == 0)
            return 1;
        if (v.type == DYN_BSON_REGEX)
            return 1;
        if ((v.type == DYN_BSON_DOC || v.type == DYN_BSON_ARRAY)
            && bson_has_regex(v.val, v.vlen, depth + 1))
            return 1;
    }
    return 0;
}

int docdb_search_has_regex(const uint8_t* pipe)
{
    return pipe ? bson_has_regex(pipe, dyn_bson_rd32(pipe), 0) : 0;
}

static int map_ftsk_err(dd_err* e, int rc, const char* what)
{
    if (rc == FTSK_E_NOMEM)
        return dd_fail(e, DD_E_OOM, "out of memory");
    if (rc == FTSK_E_QUERY)
        return dd_fail(e, DD_E_BADVALUE, "$search: invalid query syntax");
    if (rc == FTSK_E_ARG || rc == FTSK_E_DUP || rc == FTSK_E_UTF8 || rc == FTSK_E_LIMIT)
        return dd_fail(e, DD_E_BADVALUE, "$search: %s (%d)", what, rc);
    return dd_fail(e, DD_E_INTERNAL, "$search: %s (%d)", what, rc);
}

static int hit_worse(srch_hit a, srch_hit b)
{
    if (a.score != b.score)
        return a.score < b.score;
    return a.docno > b.docno;
}

static void heap_sift_up(srch_hit* a, uint32_t i)
{
    while (i > 0u) {
        uint32_t p = (i - 1u) / 2u;
        if (!hit_worse(a[i], a[p]))
            break;
        srch_hit t = a[i];
        a[i] = a[p];
        a[p] = t;
        i = p;
    }
}

static void heap_sift_down(srch_hit* a, uint32_t n, uint32_t i)
{
    for (;;) {
        uint32_t l = i * 2u + 1u, r = l + 1u, w = i;
        if (l < n && hit_worse(a[l], a[w]))
            w = l;
        if (r < n && hit_worse(a[r], a[w]))
            w = r;
        if (w == i)
            break;
        srch_hit t = a[i];
        a[i] = a[w];
        a[w] = t;
        i = w;
    }
}

static void heap_push(srch_heap* h, srch_hit x)
{
    if (h->cap == 0u)
        return;
    if (h->n < h->cap) {
        h->a[h->n] = x;
        heap_sift_up(h->a, h->n++);
    } else if (hit_worse(h->a[0], x)) {
        h->a[0] = x;
        heap_sift_down(h->a, h->n, 0u);
    }
}

static void heap_sort_desc(srch_hit* a, uint32_t n)
{
    while (n > 1u) {
        srch_hit worst = a[0];
        a[0] = a[--n];
        a[n] = worst;
        heap_sift_down(a, n, 0u);
    }
}

static int bson_str_get(dyn_bson_val v, const char** s, size_t* n)
{
    if (v.type != DYN_BSON_STRING)
        return 0;
    *s = (const char*)v.val + 4;
    *n = (size_t)dyn_bson_rd32(v.val) - 1u;
    return 1;
}

static int bson_pos_u32(dyn_bson_val v, uint32_t maxv, uint32_t* out)
{
    double d;
    if (!dyn_bson_is_number(v.type))
        return 0;
    d = dyn_bson_num_f64(v);
    if (!isfinite(d) || floor(d) != d || d < 1.0 || d > (double)maxv)
        return 0;
    *out = (uint32_t)d;
    return 1;
}

static int check_score_field(dyn_bson_val v, const char** sf, size_t* sfn, dd_err* e, const char* who)
{
    const char* s;
    size_t n;
    if (!bson_str_get(v, &s, &n) || n == 0u || s[0] == '$' || memchr(s, 0, n) || memchr(s, '.', n)
        || (n == 3u && memcmp(s, "_id", 3u) == 0))
        return dd_fail(e, DD_E_BADVALUE, "%s: invalid scoreField name", who);
    *sf = s;
    *sfn = n;
    return 0;
}

static int check_allowed_keys(dyn_bson_val doc, const char* const* allowed, int nallow, dd_err* e, const char* who)
{
    dyn_bson_iter it;
    dyn_bson_iter_init(&it, doc.val, doc.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        int i;
        for (i = 0; i < nallow; i++) {
            if (strlen(allowed[i]) == it.klen && memcmp(allowed[i], it.key, it.klen) == 0)
                break;
        }
        if (i == nallow)
            return dd_fail(e, DD_E_INVALIDOPTIONS, "%s: unknown option '%.*s'", who, (int)it.klen, it.key);
    }
    return 0;
}

int docdb_search_build_rest(const uint8_t* pipe, uint8_t** out_rest, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_w w;
    uint32_t idx = 0u;
    int first = 1;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    dyn_bson_iter_init(&it, pipe, dyn_bson_rd32(pipe));
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val v;
        if (first) {
            first = 0;
            continue;
        }
        v = dyn_bson_iter_val(&it);
        dyn_bson_w_index_key(&w, v.type, idx++);
        dyn_bson_w_bytes(&w, v.val, v.vlen);
    }
    dyn_bson_w_doc_end(&w);
    if (w.oom) {
        dyn_bson_w_free(&w);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    *out_rest = w.p;
    return 0;
}

static inline int bson_read_vec_num(const uint8_t** pp, const uint8_t* end, double* out)
{
    const uint8_t* p = *pp;
    uint8_t tp = *p++;
    double x;
    while (p < end && *p++) { }
    if (p == end)
        return 0;
    if (tp == DYN_BSON_DOUBLE && (size_t)(end - p) >= 8u) {
        x = dyn_bson_rdf64(p);
        p += 8u;
    } else if (tp == DYN_BSON_INT32 && (size_t)(end - p) >= 4u) {
        x = (double)(int32_t)dyn_bson_rd32(p);
        p += 4u;
    } else if (tp == DYN_BSON_INT64 && (size_t)(end - p) >= 8u) {
        x = (double)(int64_t)dyn_bson_rd64(p);
        p += 8u;
    } else {
        dyn_bson_val ev = { tp, p, (uint32_t)(end - p) };
        uint32_t vsz = 0u;
        if (!dyn_bson_is_number(tp) || dyn_bson_value_size(tp, p, (size_t)(end - p), &vsz) < 0)
            return 0;
        x = dyn_bson_num_f64(ev);
        p += vsz;
    }
    if (!isfinite(x))
        return 0;
    *pp = p;
    *out = x;
    return 1;
}

static double vec_scaled_norm(const double* v, uint32_t n)
{
    double mx = 0.0, s = 0.0;
    uint32_t i;
    for (i = 0u; i < n; i++) {
        double a = fabs(v[i]);
        if (a > mx)
            mx = a;
    }
    if (mx == 0.0)
        return 0.0;
    for (i = 0u; i < n; i++) {
        double t = v[i] / mx;
        s += t * t;
    }
    return mx * sqrt(s);
}

static int parse_vec_precision(dyn_bson_val spec, uint8_t* out_prec, dd_err* e)
{
    dyn_bson_val prv;
    *out_prec = DD_VEC_F64;
    if (!dyn_bson_find(spec.val, "precision", 9, &prv))
        return 0;
    const char* s = NULL;
    size_t n = 0u;
    if (!bson_str_get(prv, &s, &n))
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: precision must be a string");
    if (n == 3u && memcmp(s, "f64", 3u) == 0) {
        *out_prec = DD_VEC_F64;
        return 0;
    }
    if (n == 3u && memcmp(s, "f32", 3u) == 0) {
        *out_prec = DD_VEC_F32;
        return 0;
    }
    return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: precision must be 'f64' or 'f32'");
}

static int prepare_one_vec(dd_coll* c, dyn_bson_val spec, dd_vecstore_t*** arr, int* narr, int* cap, dd_err* e)
{
    dyn_bson_val pv, qv;
    const char* ps;
    size_t pn;
    uint32_t dim = 0u;
    uint8_t prec = DD_VEC_F64;
    dyn_bson_iter it;
    dd_err ignored = { 0 };
    if (spec.type != DYN_BSON_DOC)
        return 0;
    if (!dyn_bson_find(spec.val, "path", 4, &pv) || !bson_str_get(pv, &ps, &pn) || pn == 0u || pn >= DD_VS_PATH_MAX)
        return 0;
    if (!dyn_bson_find(spec.val, "queryVector", 11, &qv) || qv.type != DYN_BSON_ARRAY)
        return 0;
    if (parse_vec_precision(spec, &prec, &ignored) < 0)
        return 0;
    dyn_bson_iter_init(&it, qv.val, qv.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        if (++dim > SRCH_MAX_DIM)
            return 0;
    }
    if (dim == 0u)
        return 0;
    for (int i = 0; i < *narr; i++) {
        dd_vecstore_t* ex = (*arr)[i];
        if (ex->dim == dim && ex->precision == prec && ex->field_path_len == pn && memcmp(ex->field_path, ps, pn) == 0)
            return 0;
    }
    // In readOnly mode, only reuse an already-persisted vector store; never mutate disk!
    dd_vecstore_t* vs = NULL;
    if (c->db && c->db->read_only) {
        for (int i = 0; i < c->nvec; i++) {
            if (c->vecs[i]->dim == dim && c->vecs[i]->precision == prec && c->vecs[i]->field_path_len == pn
                && memcmp(c->vecs[i]->field_path, ps, pn) == 0) {
                vs = c->vecs[i];
                break;
            }
        }
        if (!vs)
            return 0;
    } else {
        dd_err le = { 0 };
        vs = dd_coll_get_or_create_vecstore(c, ps, pn, dim, prec, &le);
        if (!vs) {
            if (le.code == DD_E_OOM) {
                *e = le;
                return -1;
            }
            return 0;
        }
    }
    if (dd_vecstore_promote_async(vs) != DDVS_OK)
        return dd_fail(e, DD_E_OOM, "out of memory");
    if (*narr == *cap) {
        int nc = *cap ? *cap * 2 : 4;
        dd_vecstore_t** na = realloc(*arr, (size_t)nc * sizeof *na);
        if (!na)
            return dd_fail(e, DD_E_OOM, "out of memory");
        *arr = na;
        *cap = nc;
    }
    dd_vecstore_retain(vs);
    (*arr)[(*narr)++] = vs;
    return 0;
}

int docdb_search_prepare_vecs(dd_coll* c, const uint8_t* pipe, dd_vecstore_t*** out_vecs, int* out_nvecs, dd_err* e)
{
    int kind = SRCH_NONE, narr = 0, cap = 0;
    dyn_bson_val spec;
    dd_vecstore_t** arr = NULL;
    dd_err ignored = { 0 };
    *out_vecs = NULL;
    *out_nvecs = 0;
    if (!c || !pipe)
        return 0;
    if (stage0_info(pipe, &kind, &spec, &ignored) <= 0)
        return 0;
    if (kind == SRCH_VECTOR) {
        if (prepare_one_vec(c, spec, &arr, &narr, &cap, e) < 0)
            goto fail;
    } else if (kind == SRCH_RRF && spec.type == DYN_BSON_DOC) {
        dyn_bson_val iv, pv;
        if (dyn_bson_find(spec.val, "input", 5, &iv) && iv.type == DYN_BSON_DOC
            && dyn_bson_find(iv.val, "pipelines", 9, &pv) && pv.type == DYN_BSON_DOC) {
            dyn_bson_iter it;
            dyn_bson_iter_init(&it, pv.val, pv.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dyn_bson_val pl = dyn_bson_iter_val(&it), sub_spec;
                int skind = SRCH_NONE;
                if (pl.type == DYN_BSON_ARRAY && stage0_info(pl.val, &skind, &sub_spec, &ignored) > 0
                    && skind == SRCH_VECTOR) {
                    if (prepare_one_vec(c, sub_spec, &arr, &narr, &cap, e) < 0)
                        goto fail;
                }
            }
        }
    }
    *out_vecs = arr;
    *out_nvecs = narr;
    return 0;
fail:
    for (int i = 0; i < narr; i++)
        dd_vecstore_release(arr[i]);
    free(arr);
    return -1;
}

typedef struct {
    dd_view view;
    const dd_filter* flt;
    void* re_opaque;
    int has_filter;
    pthread_mutex_t err_mu;
    int failed;
    dd_err err;
} vec_filter_ctx_t;

static int vec_filter_cb(void* ud, uint32_t docno)
{
    vec_filter_ctx_t* fc = (vec_filter_ctx_t*)ud;
    if (docno >= fc->view.ndocs)
        return 0;
    if (!fc->has_filter) {
        if (fc->view.snap)
            return fc->view.snap[docno].p1 != 0u ? 1 : 0;
        if (fc->view.docs)
            return fc->view.docs[docno] != NULL ? 1 : 0;
        dd_view_rc_t vrc;
        dd_view_rc_init(&vrc, fc->view);
        int live = dd_view_rc_is_live(&vrc, docno);
        dd_view_rc_release(&vrc);
        return live;
    }
    dd_view_rc_t vrc;
    dd_view_rc_init(&vrc, fc->view);
    const uint8_t* fidx = NULL;
    uint16_t boff = 0u;
    const uint8_t* doc = dd_view_rc_get_fidx(&vrc, docno, NULL, &fidx, &boff);
    if (!doc) {
        dd_view_rc_release(&vrc);
        return 0;
    }
    dd_err le = { 0 };
    dd_match_ctx mc;
    dd_mc_init(&mc, &le, fc->re_opaque);
    mc.fidx = fidx;
    mc.bson_off = boff;
    int m = dd_filter_match(fc->flt, doc, &mc);
    dd_view_rc_release(&vrc);
    if (dd_unlikely(mc.failed)) {
        pthread_mutex_lock(&fc->err_mu);
        if (!fc->failed) {
            fc->failed = 1;
            fc->err = le;
        }
        pthread_mutex_unlock(&fc->err_mu);
        return -1;
    }
    return m ? 1 : 0;
}

static dd_vecstore_t* find_prepared_vec(
    dd_vecstore_t* const* vecs, int nvecs, const char* ps, size_t pn, uint32_t dim, uint8_t prec)
{
    for (int i = 0; i < nvecs; i++) {
        if (vecs[i] && vecs[i]->dim == dim && vecs[i]->precision == prec && vecs[i]->field_path_len == pn
            && memcmp(vecs[i]->field_path, ps, pn) == 0)
            return vecs[i];
    }
    return NULL;
}

static int run_vector_search(JSContext* ctx, dyn_bson_val spec, dd_view view, dd_vecstore_t* const* vecs, int nvecs,
    srch_hit** out_hits, uint32_t* out_n, const char** out_sf, size_t* out_sfn, dd_err* e)
{
    static const char* const allowed[] = {
        "index", "path", "queryVector", "limit", "numCandidates", "filter", "exact", "metric", "precision", "scoreField",
    };
    dyn_bson_val pv, qv, lv, mv, fv, ncv, exv, sfv, iv;
    const char *ps, *sf = SRCH_DEFAULT_SF;
    size_t pn, sfn = sizeof(SRCH_DEFAULT_SF) - 1u;
    uint32_t limit = 0, dim = 0, i, nc, hcap, ndocs = view.ndocs;
    int metric = VEC_COSINE, has_filter = 0, rc = 0;
    uint8_t prec = DD_VEC_F64;
    double *q = NULL, *qscaled = NULL;
    double qnorm = 0.0, qmax = 0.0;
    dd_path path;
    dd_filter flt;
    srch_heap h = { 0, 0, NULL };
    dd_vecstore_t* vs = NULL;
    dyn_bson_iter it;
    memset(&path, 0, sizeof path);
    memset(&flt, 0, sizeof flt);
    *out_hits = NULL;
    *out_n = 0u;
    if (spec.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_FAILEDTOPARSE, "$vectorSearch requires an object specification");
    if (check_allowed_keys(spec, allowed, (int)(sizeof allowed / sizeof allowed[0]), e, "$vectorSearch") < 0)
        return -1;
    if (dyn_bson_find(spec.val, "index", 5, &iv) && iv.type != DYN_BSON_STRING)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: index must be a string");
    if (!dyn_bson_find(spec.val, "path", 4, &pv) || !bson_str_get(pv, &ps, &pn) || pn == 0u)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: path must be a non-empty string");
    if (!dyn_bson_find(spec.val, "limit", 5, &lv) || !bson_pos_u32(lv, SRCH_MAX_LIMIT, &limit))
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: limit must be an integer in [1, %u]", SRCH_MAX_LIMIT);
    if (dyn_bson_find(spec.val, "numCandidates", 13, &ncv)) {
        if (!bson_pos_u32(ncv, 10000000u, &nc) || nc < limit)
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: numCandidates must be an integer >= limit");
    }
    if (dyn_bson_find(spec.val, "exact", 5, &exv) && exv.type != DYN_BSON_BOOL)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: exact must be a boolean");
    if (dyn_bson_find(spec.val, "metric", 6, &mv)) {
        const char* ms;
        size_t mn;
        if (!bson_str_get(mv, &ms, &mn))
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: metric must be a string");
        if (mn == 6u && memcmp(ms, "cosine", 6u) == 0)
            metric = VEC_COSINE;
        else if (mn == 9u && memcmp(ms, "euclidean", 9u) == 0)
            metric = VEC_EUCLIDEAN;
        else if (mn == 10u && memcmp(ms, "dotProduct", 10u) == 0)
            metric = VEC_DOT;
        else
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: metric must be 'cosine', 'euclidean', or 'dotProduct'");
    }
    if (parse_vec_precision(spec, &prec, e) < 0)
        return -1;
    if (dyn_bson_find(spec.val, "scoreField", 10, &sfv)
        && check_score_field(sfv, &sf, &sfn, e, "$vectorSearch") < 0)
        return -1;
    if (!dyn_bson_find(spec.val, "queryVector", 11, &qv) || qv.type != DYN_BSON_ARRAY)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector must be a non-empty array of finite numbers");
    dyn_bson_iter_init(&it, qv.val, qv.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val ev = dyn_bson_iter_val(&it);
        double d;
        if (!dyn_bson_is_number(ev.type))
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector elements must be finite numbers");
        d = dyn_bson_num_f64(ev);
        if (!isfinite(d))
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector elements must be finite numbers");
        if (dim >= SRCH_MAX_DIM)
            return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector dimension exceeds %u", SRCH_MAX_DIM);
        if (fabs(d) > qmax)
            qmax = fabs(d);
        dim++;
    }
    if (dim == 0u)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector must be non-empty");
    if (metric == VEC_COSINE && qmax == 0.0)
        return dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector cannot be zero for cosine metric");
    if (dd_path_parse(&path, ps, pn, e) < 0)
        return -1;
    if (dyn_bson_find(spec.val, "filter", 6, &fv)) {
        if (fv.type != DYN_BSON_DOC) {
            rc = dd_fail(e, DD_E_BADVALUE, "$vectorSearch: filter must be an object");
            goto out;
        }
        if (dd_filter_compile(&flt, fv.val, ctx, e) < 0) {
            rc = -1;
            goto out;
        }
        has_filter = 1;
    }
    if (ndocs == 0u) {
        *out_sf = sf;
        *out_sfn = sfn;
        goto out;
    }
    hcap = limit < ndocs ? limit : ndocs;
    q = alloc_aligned64((size_t)dim * sizeof *q);
    qscaled = metric == VEC_COSINE ? alloc_aligned64((size_t)dim * sizeof *qscaled) : NULL;
    h.a = malloc((size_t)hcap * sizeof *h.a);
    if (!q || (metric == VEC_COSINE && !qscaled) || !h.a) {
        rc = dd_fail(e, DD_E_OOM, "out of memory");
        goto out;
    }
    h.cap = hcap;
    {
        uint32_t j = 0u;
        dyn_bson_iter_init(&it, qv.val, qv.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            double d = dyn_bson_num_f64(dyn_bson_iter_val(&it));
            q[j] = d;
            if (metric == VEC_COSINE)
                qscaled[j] = d / qmax;
            j++;
        }
    }
    if (metric == VEC_COSINE) {
        qnorm = vec_scaled_norm(qscaled, dim);
        if (qnorm == 0.0) {
            rc = dd_fail(e, DD_E_BADVALUE, "$vectorSearch: queryVector cannot be zero for cosine metric");
            goto out;
        }
    }
    vs = find_prepared_vec(vecs, nvecs, ps, pn, dim, prec);
    if (vs) {
        dd_vec_hit_t* vhits = malloc((size_t)hcap * sizeof *vhits);
        uint32_t nh = 0u;
        if (!vhits) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
        vec_filter_ctx_t fctx;
        memset(&fctx, 0, sizeof fctx);
        fctx.view = view;
        fctx.flt = has_filter ? &flt : NULL;
        fctx.re_opaque = ctx;
        fctx.has_filter = has_filter;
        pthread_mutex_init(&fctx.err_mu, NULL);
        int allow_par = (!has_filter || !flt.has_regex) && hcap <= 4096u;
        double (*dot_fn)(const double* restrict, const double* restrict, size_t)
            = simd.f64_dot ? simd.f64_dot : simd_scalar_f64_dot;
        float (*dot_f32_fn)(const float* restrict, const float* restrict, size_t) = simd.dot;
        int vrc = dd_vecstore_search(vs, metric, q, qscaled, qnorm, metric == VEC_COSINE ? (1.0 / qnorm) : 0.0,
            dot_fn, dot_f32_fn, hcap, vec_filter_cb, &fctx, allow_par, view.evict_cold, vhits, &nh);
        pthread_mutex_destroy(&fctx.err_mu);
        if (fctx.failed) {
            *e = fctx.err;
            free(vhits);
            rc = -1;
            goto out;
        }
        if (vrc != DDVS_OK) {
            free(vhits);
            rc = dd_fail(e, vrc == DDVS_ERR_OOM ? DD_E_OOM : DD_E_IO, "$vectorSearch: vector store scan failed");
            goto out;
        }
        for (i = 0u; i < nh; i++) {
            h.a[i].docno = (uint64_t)vhits[i].docno;
            h.a[i].score = vhits[i].score;
        }
        h.n = nh;
        free(vhits);
        *out_hits = h.a;
        *out_n = h.n;
        *out_sf = sf;
        *out_sfn = sfn;
        h.a = NULL;
        goto out;
    }
    // Streaming fallback (used only when readOnly on an unindexed vector path)
    {
        dd_view_rc_t vrc;
        dd_view_rc_init(&vrc, view);
        for (i = 0u; i < ndocs; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
            dyn_bson_val dv;
            uint32_t j = 0u;
            int ok = 1;
            const uint8_t *p, *end;
            if (!doc)
                continue;
            if (has_filter) {
                dd_match_ctx mc;
                dd_mc_init(&mc, e, ctx);
                mc.fidx = fidx;
                mc.bson_off = boff;
                if (!dd_filter_match(&flt, doc, &mc)) {
                    if (dd_unlikely(mc.failed)) {
                        dd_view_rc_release(&vrc);
                        rc = -1;
                        goto out;
                    }
                    continue;
                }
            }
            if (!dd_path_get_exact(doc, &path, &dv) || dv.type != DYN_BSON_ARRAY || dv.vlen < 5u)
                continue;
            p = dv.val + 4;
            end = dv.val + dv.vlen - 1u;
            if (metric == VEC_COSINE) {
                double dot = 0.0, vnorm = 0.0, vmax = 0.0, score, cs;
                while (p < end) {
                    double x, ax;
                    if (j >= dim || !bson_read_vec_num(&p, end, &x)) {
                        ok = 0;
                        break;
                    }
                    if (prec == DD_VEC_F32) {
                        float fx = (float)x;
                        if (!isfinite(fx)) {
                            ok = 0;
                            break;
                        }
                        x = (double)fx;
                    }
                    ax = fabs(x);
                    if (ax > vmax)
                        vmax = ax;
                    dot += qscaled[j++] * x;
                    vnorm += x * x;
                }
                if (!ok || j != dim || vmax == 0.0)
                    continue;
                if (vmax > 1e150 || vmax < 1e-150) {
                    dot = 0.0;
                    vnorm = 0.0;
                    j = 0u;
                    dyn_bson_iter_init(&it, dv.val, dv.vlen);
                    while (dyn_bson_iter_next(&it) > 0) {
                        double xs = dyn_bson_num_f64(dyn_bson_iter_val(&it)) / vmax;
                        dot += qscaled[j++] * xs;
                        vnorm += xs * xs;
                    }
                }
                vnorm = sqrt(vnorm);
                if (vnorm == 0.0)
                    continue;
                cs = dot / (qnorm * vnorm);
                if (cs > 1.0)
                    cs = 1.0;
                else if (cs < -1.0)
                    cs = -1.0;
                score = 0.5 * (1.0 + cs);
                if (isfinite(score))
                    heap_push(&h, (srch_hit) { (uint64_t)i, score });
            } else if (metric == VEC_EUCLIDEAN) {
                double l2 = 0.0, score;
                while (p < end) {
                    double x, diff;
                    if (j >= dim || !bson_read_vec_num(&p, end, &x)) {
                        ok = 0;
                        break;
                    }
                    if (prec == DD_VEC_F32) {
                        float fx = (float)x;
                        if (!isfinite(fx)) {
                            ok = 0;
                            break;
                        }
                        x = (double)fx;
                    }
                    diff = q[j++] - x;
                    l2 += diff * diff;
                }
                if (!ok || j != dim)
                    continue;
                score = 1.0 / (1.0 + sqrt(l2));
                if (isfinite(score))
                    heap_push(&h, (srch_hit) { (uint64_t)i, score });
            } else {
                double dot = 0.0;
                while (p < end) {
                    double x;
                    if (j >= dim || !bson_read_vec_num(&p, end, &x)) {
                        ok = 0;
                        break;
                    }
                    if (prec == DD_VEC_F32) {
                        float fx = (float)x;
                        if (!isfinite(fx)) {
                            ok = 0;
                            break;
                        }
                        x = (double)fx;
                    }
                    dot += q[j++] * x;
                }
                if (!ok || j != dim)
                    continue;
                if (isfinite(dot))
                    heap_push(&h, (srch_hit) { (uint64_t)i, dot });
            }
        }
        dd_view_rc_release(&vrc);
    }
    if (h.n > 1u)
        heap_sort_desc(h.a, h.n);
    *out_hits = h.a;
    *out_n = h.n;
    *out_sf = sf;
    *out_sfn = sfn;
    h.a = NULL;
out:
    free(h.a);
    free_aligned64(qscaled);
    free_aligned64(q);
    if (has_filter)
        dd_filter_free(&flt);
    dd_path_free(&path);
    return rc;
}

static int is_valid_utf8_fast(const char* s, size_t n)
{
    uint8_t hi = 0u;
    size_t i;
    for (i = 0u; i < n; i++)
        hi |= (uint8_t)s[i];
    return (hi & 0x80u) == 0u || ftsk_valid_utf8((const uint8_t*)s, n);
}

static int fmt_u32_fast(uint32_t v, char out[16])
{
    static const char DIGITS2[201] = "0001020304050607080910111213141516171819"
                                     "2021222324252627282930313233343536373839"
                                     "4041424344454647484950515253545556575859"
                                     "6061626364656667686970717273747576777879"
                                     "8081828384858687888990919293949596979899";
    char rev[16] DD_SCRATCH;
    int n = 0, i;
    while (v >= 100u) {
        uint32_t q = v / 100u;
        uint32_t r = (v - q * 100u) * 2u;
        rev[n++] = DIGITS2[r + 1u];
        rev[n++] = DIGITS2[r];
        v = q;
    }
    if (v >= 10u) {
        uint32_t r = v * 2u;
        rev[n++] = DIGITS2[r + 1u];
        rev[n++] = DIGITS2[r];
    } else {
        rev[n++] = (char)('0' + v);
    }
    for (i = 0; i < n; i++)
        out[i] = rev[n - 1 - i];
    return n;
}

static int append_field_text(dyn_bson_val v, dyn_bson_w* w, int* any)
{
    if (v.type == DYN_BSON_STRING) {
        const char* s = (const char*)v.val + 4;
        size_t n = (size_t)dyn_bson_rd32(v.val) - 1u;
        if (n > 0u && is_valid_utf8_fast(s, n)) {
            if (*any)
                dyn_bson_w_bytes(w, " ", 1u);
            dyn_bson_w_bytes(w, s, n);
            *any = 1;
        }
        return w->oom ? -1 : 0;
    }
    if (v.type == DYN_BSON_ARRAY) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, v.val, v.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            if (append_field_text(dyn_bson_iter_val(&it), w, any) < 0)
                return -1;
        }
    }
    return 0;
}

typedef struct {
    dd_view view;
    const dd_path* paths;
    uint32_t ndocs;
    uint32_t nf;
    dyn_bson_w arena;
    dyn_bson_w tmp;
    size_t* toffs;
    size_t* tlens;
    uint32_t* id_offs;
    uint32_t* id_lens;
    const char** texts;
    uint32_t nd;
    int oom;
} fts_ext_chunk_t;

typedef struct {
    fts_ext_chunk_t* ch;
} fts_ext_job_t;

static void fts_extract_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    fts_ext_job_t* job = arg;
    fts_ext_chunk_t* c = &job->ch[w];
    uint32_t ndocs = c->ndocs, nf = c->nf;
    uint32_t lo = (uint32_t)(((uint64_t)w * ndocs) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)(w + 1u) * ndocs) / nw);
    uint32_t count = hi - lo, i, j, nd = 0u;
    size_t ncells = 0u;
    dd_view_rc_t vrc;
    (void)par;
    dyn_bson_w_init(&c->arena);
    dyn_bson_w_init(&c->tmp);
    if (!count)
        return;
    if (DYN_CKD_MUL(&ncells, (size_t)count, (size_t)nf)) {
        c->oom = 1;
        return;
    }
    c->toffs = calloc(ncells, sizeof *c->toffs);
    c->tlens = calloc(ncells, sizeof *c->tlens);
    c->id_offs = calloc(count, sizeof *c->id_offs);
    c->id_lens = calloc(count, sizeof *c->id_lens);
    c->texts = calloc(ncells, sizeof *c->texts);
    if (!c->toffs || !c->tlens || !c->id_offs || !c->id_lens || !c->texts) {
        c->oom = 1;
        return;
    }
    dd_view_rc_init(&vrc, c->view);
    for (i = lo; i < hi; i++) {
        char idbuf[24];
        int idlen, any_doc = 0;
        size_t base = (size_t)nd * nf, off = 0u;
        const uint8_t* doc = dd_view_rc_get(&vrc, i, NULL);
        if (!doc)
            continue;
        for (j = 0u; j < nf; j++) {
            dyn_bson_val fv;
            int any = 0;
            if (!dd_path_get_exact(doc, &c->paths[j], &fv)) {
                c->toffs[base + j] = 0u;
                c->tlens[base + j] = 0u;
                continue;
            }
            if (fv.type == DYN_BSON_STRING) {
                const char* s = (const char*)fv.val + 4;
                size_t n = (size_t)dyn_bson_rd32(fv.val) - 1u;
                if (n > 0u && is_valid_utf8_fast(s, n)) {
                    off = c->arena.n;
                    dyn_bson_w_bytes(&c->arena, s, n);
                    if (c->arena.oom) {
                        dd_view_rc_release(&vrc);
                        c->oom = 1;
                        return;
                    }
                    c->toffs[base + j] = off;
                    c->tlens[base + j] = n;
                    any_doc = 1;
                } else {
                    c->toffs[base + j] = 0u;
                    c->tlens[base + j] = 0u;
                }
                continue;
            }
            c->tmp.n = 0u;
            if (append_field_text(fv, &c->tmp, &any) < 0) {
                dd_view_rc_release(&vrc);
                c->oom = 1;
                return;
            }
            if (c->tmp.n > 0u) {
                off = c->arena.n;
                dyn_bson_w_bytes(&c->arena, c->tmp.p, c->tmp.n);
                if (c->arena.oom) {
                    dd_view_rc_release(&vrc);
                    c->oom = 1;
                    return;
                }
                c->toffs[base + j] = off;
                c->tlens[base + j] = c->tmp.n;
                any_doc = 1;
            } else {
                c->toffs[base + j] = 0u;
                c->tlens[base + j] = 0u;
            }
            (void)any;
        }
        if (!any_doc)
            continue;
        idlen = fmt_u32_fast(i, idbuf);
        off = c->arena.n;
        dyn_bson_w_bytes(&c->arena, idbuf, (size_t)idlen);
        if (c->arena.oom || off > UINT32_MAX) {
            dd_view_rc_release(&vrc);
            c->oom = 1;
            return;
        }
        c->id_offs[nd] = (uint32_t)off;
        c->id_lens[nd] = (uint32_t)idlen;
        nd++;
    }
    dd_view_rc_release(&vrc);
    c->nd = nd;
}

static void fts_ext_chunks_free(fts_ext_chunk_t* ch, unsigned nw)
{
    unsigned w;
    if (!ch)
        return;
    for (w = 0u; w < nw; w++) {
        free(ch[w].texts);
        free(ch[w].id_lens);
        free(ch[w].id_offs);
        free(ch[w].tlens);
        free(ch[w].toffs);
        dyn_bson_w_free(&ch[w].tmp);
        dyn_bson_w_free(&ch[w].arena);
    }
    free(ch);
}

static int run_text_search(DocSearchCache* sc, uint64_t coll_version, dyn_bson_val spec, dd_view view,
    srch_hit** out_hits, uint32_t* out_n, const char** out_sf, size_t* out_sfn, dd_err* e)
{
    static const char* const allowed[] = { "index", "text", "query", "path", "limit", "scoreField", "defaultOperator" };
    static const char* const txt_allowed[] = { "query", "path" };
    dyn_bson_val tv, qv, pv, lv, sfv, dv, iv;
    const char *qs = NULL, *sf = SRCH_DEFAULT_SF;
    size_t qn = 0u, sfn = sizeof(SRCH_DEFAULT_SF) - 1u;
    uint32_t limit = SRCH_DEFAULT_FTS_LIMIT, nf = 0u, i, j, k, nd = 0u, ndocs = view.ndocs;
    int default_and = 0, rc = 0;
    dd_path* paths = NULL;
    ftsk_field_spec_t* fspecs = NULL;
    ftsk_doc_input_t* dinp = NULL;
    dyn_bson_w arena;
    size_t* toffs = NULL;
    size_t* tlens = NULL;
    uint32_t* id_offs = NULL;
    uint32_t* id_lens = NULL;
    const char** texts = NULL;
    fts_ext_chunk_t* pch = NULL;
    unsigned pnw = 0u;
    ftsk_index_t* idx = NULL;
    const ftsk_index_t* active_idx = NULL;
    fts_cache_entry* fent = NULL;
    ftsk_search_result_t res;
    dyn_bson_w tmp;
    srch_hit* hits = NULL;
    memset(&res, 0, sizeof res);
    dyn_bson_w_init(&arena);
    dyn_bson_w_init(&tmp);
    *out_hits = NULL;
    *out_n = 0u;
    if (spec.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_FAILEDTOPARSE, "$search requires an object specification");
    if (check_allowed_keys(spec, allowed, (int)(sizeof allowed / sizeof allowed[0]), e, "$search") < 0)
        return -1;
    if (dyn_bson_find(spec.val, "index", 5, &iv) && iv.type != DYN_BSON_STRING)
        return dd_fail(e, DD_E_BADVALUE, "$search: index must be a string");
    if (dyn_bson_find(spec.val, "text", 4, &tv)) {
        if (dyn_bson_find(spec.val, "query", 5, &qv) || dyn_bson_find(spec.val, "path", 4, &pv))
            return dd_fail(e, DD_E_BADVALUE, "$search: cannot specify both 'text' and top-level 'query'/'path'");
        if (tv.type != DYN_BSON_DOC)
            return dd_fail(e, DD_E_BADVALUE, "$search: text must be an object");
        if (check_allowed_keys(tv, txt_allowed, 2, e, "$search.text") < 0)
            return -1;
        if (!dyn_bson_find(tv.val, "query", 5, &qv) || !bson_str_get(qv, &qs, &qn))
            return dd_fail(e, DD_E_BADVALUE, "$search.text: query must be a string");
        if (!dyn_bson_find(tv.val, "path", 4, &pv))
            return dd_fail(e, DD_E_BADVALUE, "$search.text: path is required");
    } else {
        if (!dyn_bson_find(spec.val, "query", 5, &qv) || !bson_str_get(qv, &qs, &qn))
            return dd_fail(e, DD_E_BADVALUE, "$search: query must be a string");
        if (!dyn_bson_find(spec.val, "path", 4, &pv))
            return dd_fail(e, DD_E_BADVALUE, "$search: path is required");
    }
    if (qn == 0u || memchr(qs, 0, qn) || !ftsk_valid_utf8((const uint8_t*)qs, qn))
        return dd_fail(e, DD_E_BADVALUE, "$search: query must be a non-empty valid UTF-8 string without NUL");
    if (dyn_bson_find(spec.val, "limit", 5, &lv) && !bson_pos_u32(lv, SRCH_MAX_LIMIT, &limit))
        return dd_fail(e, DD_E_BADVALUE, "$search: limit must be an integer in [1, %u]", SRCH_MAX_LIMIT);
    if (dyn_bson_find(spec.val, "scoreField", 10, &sfv)
        && check_score_field(sfv, &sf, &sfn, e, "$search") < 0)
        return -1;
    if (dyn_bson_find(spec.val, "defaultOperator", 15, &dv)) {
        const char* ds;
        size_t dn;
        if (!bson_str_get(dv, &ds, &dn))
            return dd_fail(e, DD_E_BADVALUE, "$search: defaultOperator must be 'or' or 'and'");
        if (dn == 2u && memcmp(ds, "or", 2u) == 0)
            default_and = 0;
        else if (dn == 3u && memcmp(ds, "and", 3u) == 0)
            default_and = 1;
        else
            return dd_fail(e, DD_E_BADVALUE, "$search: defaultOperator must be 'or' or 'and'");
    }
    paths = calloc(FTSK_MAX_FIELDS, sizeof *paths);
    fspecs = calloc(FTSK_MAX_FIELDS, sizeof *fspecs);
    if (!paths || !fspecs) {
        rc = dd_fail(e, DD_E_OOM, "out of memory");
        goto out;
    }
    if (pv.type == DYN_BSON_STRING) {
        const char* ps;
        size_t pn;
        bson_str_get(pv, &ps, &pn);
        if (pn == 0u || pn > FTSK_MAX_FIELD_NAME || (pn == 2u && memcmp(ps, "id", 2u) == 0)) {
            rc = dd_fail(e, DD_E_BADVALUE, "$search: invalid path name");
            goto out;
        }
        if (dd_path_parse(&paths[0], ps, pn, e) < 0) {
            rc = -1;
            goto out;
        }
        fspecs[0].name = ps;
        fspecs[0].name_len = pn;
        fspecs[0].weight = 1.0;
        nf = 1u;
    } else if (pv.type == DYN_BSON_ARRAY) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, pv.val, pv.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            const char* ps;
            size_t pn;
            if (nf >= FTSK_MAX_FIELDS) {
                rc = dd_fail(e, DD_E_BADVALUE, "$search: too many paths (max %u)", FTSK_MAX_FIELDS);
                goto out;
            }
            if (!bson_str_get(dyn_bson_iter_val(&it), &ps, &pn) || pn == 0u
                || pn > FTSK_MAX_FIELD_NAME || (pn == 2u && memcmp(ps, "id", 2u) == 0)) {
                rc = dd_fail(e, DD_E_BADVALUE, "$search: invalid path entry");
                goto out;
            }
            for (k = 0u; k < nf; k++) {
                if (fspecs[k].name_len == pn && memcmp(fspecs[k].name, ps, pn) == 0) {
                    rc = dd_fail(e, DD_E_BADVALUE, "$search: duplicate path '%.*s'", (int)pn, ps);
                    goto out;
                }
            }
            if (dd_path_parse(&paths[nf], ps, pn, e) < 0) {
                rc = -1;
                goto out;
            }
            fspecs[nf].name = ps;
            fspecs[nf].name_len = pn;
            fspecs[nf].weight = 1.0;
            nf++;
        }
        if (nf == 0u) {
            rc = dd_fail(e, DD_E_BADVALUE, "$search: path array must be non-empty");
            goto out;
        }
    } else {
        rc = dd_fail(e, DD_E_BADVALUE, "$search: path must be a string or array of strings");
        goto out;
    }
    if (ndocs == 0u) {
        *out_sf = sf;
        *out_sfn = sfn;
        goto out;
    }
    fent = cache_find_fts(sc, coll_version, fspecs, nf);
    if (fent) {
        active_idx = fent->idx;
        goto search;
    }
    {
        unsigned nw = ndocs >= 4096u ? dyn_par_plan(ndocs, 2048u, 8u) : 1u;
        if (nw > 1u) {
            pch = calloc(nw, sizeof *pch);
            if (pch) {
                fts_ext_job_t job = { pch };
                unsigned w;
                uint32_t total_nd = 0u;
                int oom_any = 0;
                pnw = nw;
                for (w = 0u; w < nw; w++) {
                    pch[w].view = view;
                    pch[w].paths = paths;
                    pch[w].ndocs = ndocs;
                    pch[w].nf = nf;
                }
                dyn_par_run(nw, fts_extract_worker, &job);
                for (w = 0u; w < nw; w++) {
                    if (pch[w].oom)
                        oom_any = 1;
                    total_nd += pch[w].nd;
                }
                if (oom_any) {
                    rc = dd_fail(e, DD_E_OOM, "out of memory");
                    goto out;
                }
                if (total_nd == 0u) {
                    *out_sf = sf;
                    *out_sfn = sfn;
                    goto out;
                }
                {
                    size_t ncells = 0u;
                    if (DYN_CKD_MUL(&ncells, (size_t)total_nd, (size_t)nf)) {
                        rc = dd_fail(e, DD_E_OOM, "out of memory");
                        goto out;
                    }
                    dinp = malloc((size_t)total_nd * sizeof *dinp);
                    texts = malloc(ncells * sizeof *texts);
                    tlens = malloc(ncells * sizeof *tlens);
                    if (!dinp || !texts || !tlens) {
                        rc = dd_fail(e, DD_E_OOM, "out of memory");
                        goto out;
                    }
                }
                for (w = 0u; w < nw; w++) {
                    fts_ext_chunk_t* c = &pch[w];
                    for (i = 0u; i < c->nd; i++) {
                        size_t sbase = (size_t)i * nf;
                        size_t dbase = (size_t)nd * nf;
                        for (j = 0u; j < nf; j++) {
                            tlens[dbase + j] = c->tlens[sbase + j];
                            if (c->toffs[sbase + j] == SIZE_MAX)
                                texts[dbase + j] = c->texts[sbase + j];
                            else
                                texts[dbase + j] = c->tlens[sbase + j] ? ((const char*)c->arena.p + c->toffs[sbase + j]) : "";
                        }
                        dinp[nd].id = (const char*)c->arena.p + c->id_offs[i];
                        dinp[nd].id_len = c->id_lens[i];
                        dinp[nd].texts = &texts[dbase];
                        dinp[nd].text_lens = &tlens[dbase];
                        dinp[nd].n_fields = nf;
                        nd++;
                    }
                }
                goto fts_build;
            }
        }
    }
    {
        size_t ncells = 0u;
        if (DYN_CKD_MUL(&ncells, (size_t)ndocs, (size_t)nf)) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
        toffs = calloc(ncells, sizeof *toffs);
        tlens = calloc(ncells, sizeof *tlens);
        id_offs = calloc(ndocs, sizeof *id_offs);
        id_lens = calloc(ndocs, sizeof *id_lens);
        dinp = calloc(ndocs, sizeof *dinp);
        texts = calloc(ncells, sizeof *texts);
    }
    if (!toffs || !tlens || !id_offs || !id_lens || !dinp || !texts) {
        rc = dd_fail(e, DD_E_OOM, "out of memory");
        goto out;
    }
    {
        dd_view_rc_t vrc;
        dd_view_rc_init(&vrc, view);
        for (i = 0u; i < ndocs; i++) {
            char idbuf[24];
            int idlen, any_doc = 0;
            size_t base = (size_t)nd * nf, off = 0u;
            const uint8_t* doc = dd_view_rc_get(&vrc, i, NULL);
            if (!doc)
                continue;
            for (j = 0u; j < nf; j++) {
                dyn_bson_val fv;
                int any = 0;
                if (!dd_path_get_exact(doc, &paths[j], &fv)) {
                    toffs[base + j] = 0u;
                    tlens[base + j] = 0u;
                    continue;
                }
                if (fv.type == DYN_BSON_STRING) {
                    const char* s = (const char*)fv.val + 4;
                    size_t n = (size_t)dyn_bson_rd32(fv.val) - 1u;
                    if (n > 0u && is_valid_utf8_fast(s, n)) {
                        off = arena.n;
                        dyn_bson_w_bytes(&arena, s, n);
                        if (arena.oom) {
                            dd_view_rc_release(&vrc);
                            rc = dd_fail(e, DD_E_OOM, "out of memory");
                            goto out;
                        }
                        toffs[base + j] = off;
                        tlens[base + j] = n;
                        any_doc = 1;
                    } else {
                        toffs[base + j] = 0u;
                        tlens[base + j] = 0u;
                    }
                    continue;
                }
                tmp.n = 0u;
                if (append_field_text(fv, &tmp, &any) < 0) {
                    dd_view_rc_release(&vrc);
                    rc = dd_fail(e, DD_E_OOM, "out of memory");
                    goto out;
                }
                if (tmp.n > 0u) {
                    off = arena.n;
                    dyn_bson_w_bytes(&arena, tmp.p, tmp.n);
                    if (arena.oom) {
                        dd_view_rc_release(&vrc);
                        rc = dd_fail(e, DD_E_OOM, "out of memory");
                        goto out;
                    }
                    toffs[base + j] = off;
                    tlens[base + j] = tmp.n;
                    any_doc = 1;
                } else {
                    toffs[base + j] = 0u;
                    tlens[base + j] = 0u;
                }
                (void)any;
            }
            if (!any_doc)
                continue;
            idlen = fmt_u32_fast(i, idbuf);
            off = arena.n;
            dyn_bson_w_bytes(&arena, idbuf, (size_t)idlen);
            if (arena.oom || off > UINT32_MAX) {
                dd_view_rc_release(&vrc);
                rc = dd_fail(e, DD_E_OOM, "out of memory");
                goto out;
            }
            id_offs[nd] = (uint32_t)off;
            id_lens[nd] = (uint32_t)idlen;
            nd++;
        }
        dd_view_rc_release(&vrc);
    }
    if (nd == 0u) {
        *out_sf = sf;
        *out_sfn = sfn;
        goto out;
    }
    for (i = 0u; i < nd; i++) {
        size_t base = (size_t)i * nf;
        for (j = 0u; j < nf; j++) {
            if (toffs[base + j] != SIZE_MAX)
                texts[base + j] = tlens[base + j] ? ((const char*)arena.p + toffs[base + j]) : "";
        }
        dinp[i].id = (const char*)arena.p + id_offs[i];
        dinp[i].id_len = id_lens[i];
        dinp[i].texts = &texts[base];
        dinp[i].text_lens = &tlens[base];
        dinp[i].n_fields = nf;
    }
fts_build:
    {
        int src = ftsk_seg_build_index(fspecs, nf, dinp, nd,
            FTSK_BUILD_TRUSTED_UTF8 | FTSK_BUILD_TRUSTED_UNIQUE_IDS, &idx);
        if (src != FTSK_OK) {
            rc = map_ftsk_err(e, src, "failed to build full-text index");
            goto out;
        }
        if (sc && ftsk_index_memory_bytes(idx) <= SRCH_CACHE_MAX_FTS_BYTES) {
            fent = cache_put_fts(sc, coll_version, fspecs, nf, idx);
            if (fent) {
                idx = NULL;
                active_idx = fent->idx;
            } else {
                active_idx = idx;
            }
        } else {
            active_idx = idx;
        }
    }
search:
    {
        ftsk_search_opts_t opts;
        int src;
        memset(&opts, 0, sizeof opts);
        opts.limit = limit;
        opts.default_and = default_and;
        opts.k1 = FTSK_DEFAULT_K1;
        opts.b = FTSK_DEFAULT_B;
        opts.max_expansions = FTSK_MAX_EXPANSIONS;
        src = ftsk_index_search(active_idx, qs, qn, &opts, &res);
        if (src != FTSK_OK) {
            rc = map_ftsk_err(e, src, "query execution failed");
            goto out;
        }
    }
    if (res.n_hits > 0u) {
        hits = malloc((size_t)res.n_hits * sizeof *hits);
        if (!hits) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
        for (i = 0u; i < res.n_hits; i++) {
            char idbuf[24];
            size_t il = res.hits[i].id_len;
            if (il >= sizeof idbuf) {
                rc = dd_fail(e, DD_E_INTERNAL, "$search: corrupt internal document id");
                goto out;
            }
            memcpy(idbuf, res.hits[i].id, il);
            idbuf[il] = '\0';
            hits[i].docno = (uint64_t)strtoull(idbuf, NULL, 10);
            hits[i].score = res.hits[i].score;
        }
    }
    *out_hits = hits;
    *out_n = res.n_hits;
    *out_sf = sf;
    *out_sfn = sfn;
    hits = NULL;
out:
    free(hits);
    ftsk_search_result_free(&res);
    fts_entry_release(fent);
    ftsk_index_free(idx);
    fts_ext_chunks_free(pch, pnw);
    free(texts);
    free(dinp);
    free(id_lens);
    free(id_offs);
    free(tlens);
    free(toffs);
    dyn_bson_w_free(&arena);
    dyn_bson_w_free(&tmp);
    if (paths) {
        for (j = 0u; j < nf; j++)
            dd_path_free(&paths[j]);
    }
    free(fspecs);
    free(paths);
    return rc;
}

static int apply_sub_tail(const uint8_t* pipe, srch_hit** hits, uint32_t* nhits, dd_err* e)
{
    dyn_bson_iter it;
    int first = 1;
    dyn_bson_iter_init(&it, pipe, dyn_bson_rd32(pipe));
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val st, sv;
        dyn_bson_iter si;
        uint32_t n;
        if (first) {
            first = 0;
            continue;
        }
        st = dyn_bson_iter_val(&it);
        if (st.type != DYN_BSON_DOC)
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion sub-pipeline stage must be an object");
        dyn_bson_iter_init(&si, st.val, st.vlen);
        if (dyn_bson_iter_next(&si) <= 0)
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion sub-pipeline stage cannot be empty");
        sv = dyn_bson_iter_val(&si);
        if (dyn_bson_iter_next(&si) > 0)
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion sub-pipeline stage must have one field");
        dyn_bson_iter_init(&si, st.val, st.vlen);
        dyn_bson_iter_next(&si);
        if (si.klen == 6u && memcmp(si.key, "$limit", 6u) == 0) {
            if (!bson_pos_u32(sv, SRCH_MAX_LIMIT, &n))
                return dd_fail(e, DD_E_BADVALUE, "$rankFusion $limit must be a positive integer");
            if (n < *nhits)
                *nhits = n;
        } else if (si.klen == 5u && memcmp(si.key, "$skip", 5u) == 0) {
            double d;
            if (!dyn_bson_is_number(sv.type) || !isfinite(d = dyn_bson_num_f64(sv)) || floor(d) != d || d < 0.0)
                return dd_fail(e, DD_E_BADVALUE, "$rankFusion $skip must be a non-negative integer");
            if (d >= (double)*nhits) {
                *nhits = 0u;
            } else {
                uint32_t sk = (uint32_t)d;
                memmove(*hits, *hits + sk, (size_t)(*nhits - sk) * sizeof **hits);
                *nhits -= sk;
            }
        } else {
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion supports $vectorSearch/$search with optional $skip/$limit");
        }
    }
    return 0;
}

static int score_doc_append(const uint8_t* doc, const char* sf, size_t sfn, double score,
    const uint8_t* details, uint32_t details_n, uint8_t** out_doc, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_w w;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    dyn_bson_iter_init(&it, doc, dyn_bson_rd32(doc));
    while (dyn_bson_iter_next(&it) > 0) {
        if (it.klen == sfn && memcmp(it.key, sf, sfn) == 0)
            continue;
        if (details && it.klen == 12u && memcmp(it.key, "scoreDetails", 12u) == 0)
            continue;
        dyn_bson_w_value(&w, it.key, it.klen, dyn_bson_iter_val(&it));
    }
    dyn_bson_w_double(&w, sf, sfn, score);
    if (details)
        dyn_bson_w_value(&w, "scoreDetails", 12u, (dyn_bson_val) { DYN_BSON_DOC, details, details_n });
    dyn_bson_w_doc_end(&w);
    if (w.oom) {
        dyn_bson_w_free(&w);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    if (w.n > DD_MAX_DOC) {
        dyn_bson_w_free(&w);
        return dd_fail(e, DD_E_TOOLARGE, "scored document exceeds maximum document size");
    }
    *out_doc = w.p;
    return 0;
}

static int materialize_hits(dd_view view, const srch_hit* hits, uint32_t nhits,
    const char* sf, size_t sfn, uint8_t* const* details, const uint32_t* details_n,
    uint8_t*** out_owned, uint32_t* out_n, dd_err* e)
{
    uint8_t** owned = NULL;
    uint32_t i, out_idx = 0u;
    dd_view_rc_t vrc;
    if (nhits == 0u) {
        *out_owned = NULL;
        *out_n = 0u;
        return 0;
    }
    owned = calloc(nhits, sizeof *owned);
    if (!owned)
        return dd_fail(e, DD_E_OOM, "out of memory");
    dd_view_rc_init(&vrc, view);
    for (i = 0u; i < nhits; i++) {
        const uint8_t* doc = dd_view_rc_get(&vrc, (uint32_t)hits[i].docno, NULL);
        if (!doc)
            continue;
        if (score_doc_append(doc, sf, sfn, hits[i].score,
                details ? details[i] : NULL, details_n ? details_n[i] : 0u, &owned[out_idx], e) < 0) {
            uint32_t k;
            dd_view_rc_release(&vrc);
            for (k = 0u; k < out_idx; k++)
                free(owned[k]);
            free(owned);
            return -1;
        }
        out_idx++;
    }
    dd_view_rc_release(&vrc);
    *out_owned = owned;
    *out_n = out_idx;
    return 0;
}

static uint64_t u64_mix(uint64_t x)
{
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static int build_score_details(const dyn_vec_rrf_hit_t* fused, size_t nfused,
    const char* const* pnames, const size_t* plens, const double* weights,
    srch_hit* const* phits, const uint32_t* pn, uint32_t np, double rrf_k,
    uint8_t*** out_docs, uint32_t** out_lens, dd_err* e)
{
    typedef struct {
        uint64_t key;
        uint32_t idx;
        uint8_t used;
    } fslot;
    size_t cap = 16u, i, mask;
    fslot* tbl = NULL;
    dyn_bson_w* dw = NULL;
    uint8_t** det_docs = NULL;
    uint32_t* det_lens = NULL;
    uint32_t j, r;
    while (cap < nfused * 2u)
        cap *= 2u;
    mask = cap - 1u;
    tbl = calloc(cap, sizeof *tbl);
    dw = calloc(nfused, sizeof *dw);
    det_docs = calloc(nfused, sizeof *det_docs);
    det_lens = calloc(nfused, sizeof *det_lens);
    if (!tbl || !dw || !det_docs || !det_lens) {
        free(tbl);
        free(dw);
        free(det_docs);
        free(det_lens);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    for (i = 0u; i < nfused; i++) {
        size_t pos = (size_t)(u64_mix(fused[i].id) & mask);
        while (tbl[pos].used)
            pos = (pos + 1u) & mask;
        tbl[pos].used = 1u;
        tbl[pos].key = fused[i].id;
        tbl[pos].idx = (uint32_t)i;
        dyn_bson_w_init(&dw[i]);
        dyn_bson_w_doc_begin(&dw[i]);
        dyn_bson_w_double(&dw[i], "value", 5u, fused[i].score);
        dyn_bson_w_sub_begin(&dw[i], DYN_BSON_ARRAY, "details", 7u);
    }
    for (j = 0u; j < np; j++) {
        for (r = 0u; r < pn[j]; r++) {
            uint64_t id = phits[j][r].docno;
            size_t pos = (size_t)(u64_mix(id) & mask);
            double contrib = weights[j] / (rrf_k + (double)(r + 1u));
            while (tbl[pos].used && tbl[pos].key != id)
                pos = (pos + 1u) & mask;
            if (!tbl[pos].used)
                continue;
            {
                dyn_bson_w* w = &dw[tbl[pos].idx];
                char key[16];
                int kl = fmt_u32_fast(j, key);
                dyn_bson_w_sub_begin(w, DYN_BSON_DOC, key, (size_t)kl);
                dyn_bson_w_string(w, "inputPipelineName", 17u, pnames[j], plens[j]);
                dyn_bson_w_int32(w, "rank", 4u, (int32_t)(r + 1u));
                dyn_bson_w_double(w, "weight", 6u, weights[j]);
                dyn_bson_w_double(w, "value", 5u, contrib);
                dyn_bson_w_sub_end(w);
            }
        }
    }
    free(tbl);
    for (i = 0u; i < nfused; i++) {
        dyn_bson_w_sub_end(&dw[i]);
        dyn_bson_w_doc_end(&dw[i]);
        if (dw[i].oom || dw[i].n > DD_MAX_DOC) {
            size_t m;
            int oom = dw[i].oom;
            for (m = 0u; m < nfused; m++)
                dyn_bson_w_free(&dw[m]);
            free(dw);
            free(det_docs);
            free(det_lens);
            return dd_fail(e, oom ? DD_E_OOM : DD_E_TOOLARGE,
                oom ? "out of memory" : "scoreDetails exceeds maximum document size");
        }
        det_docs[i] = dw[i].p;
        det_lens[i] = (uint32_t)dw[i].n;
    }
    free(dw);
    *out_docs = det_docs;
    *out_lens = det_lens;
    return 0;
}

static int run_rank_fusion(JSContext* ctx, DocSearchCache* sc, uint64_t coll_version, dyn_bson_val spec,
    dd_view view, dd_vecstore_t* const* vecs, int nvecs, uint8_t*** out_owned, uint32_t* out_n, dd_err* e)
{
    static const char* const allowed[] = { "input", "combination", "scoreDetails", "scoreField", "k" };
    static const char* const inp_allowed[] = { "pipelines" };
    static const char* const comb_allowed[] = { "weights" };
    dyn_bson_val iv, pv, cv, wv, sdv, sfv, kv;
    dyn_bson_iter it;
    const char* sf = SRCH_DEFAULT_SF;
    size_t sfn = sizeof(SRCH_DEFAULT_SF) - 1u;
    double rrf_k = 60.0;
    int want_details = 0, rc = 0, rrf_rc;
    const char* pnames[SRCH_MAX_PIPES] DD_SCRATCH;
    size_t plens[SRCH_MAX_PIPES] DD_SCRATCH;
    double weights[SRCH_MAX_PIPES] DD_SCRATCH;
    srch_hit* phits[SRCH_MAX_PIPES];
    uint32_t pn[SRCH_MAX_PIPES];
    uint64_t* ids[SRCH_MAX_PIPES];
    const uint64_t* cids[SRCH_MAX_PIPES] DD_SCRATCH;
    size_t lens[SRCH_MAX_PIPES] DD_SCRATCH;
    uint32_t np = 0u, i, j;
    dyn_vec_rrf_hit_t* fused = NULL;
    size_t nfused = 0u;
    srch_hit* out_hits = NULL;
    uint8_t** det_docs = NULL;
    uint32_t* det_lens = NULL;
    memset(phits, 0, sizeof phits);
    memset(pn, 0, sizeof pn);
    memset(ids, 0, sizeof ids);
    if (spec.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_FAILEDTOPARSE, "$rankFusion requires an object specification");
    if (check_allowed_keys(spec, allowed, (int)(sizeof allowed / sizeof allowed[0]), e, "$rankFusion") < 0)
        return -1;
    if (!dyn_bson_find(spec.val, "input", 5, &iv) || iv.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_BADVALUE, "$rankFusion: input.pipelines is required");
    if (check_allowed_keys(iv, inp_allowed, 1, e, "$rankFusion.input") < 0)
        return -1;
    if (!dyn_bson_find(iv.val, "pipelines", 9, &pv) || pv.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_BADVALUE, "$rankFusion: input.pipelines must be an object");
    if (dyn_bson_find(spec.val, "scoreDetails", 12, &sdv)) {
        if (sdv.type != DYN_BSON_BOOL)
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion: scoreDetails must be a boolean");
        want_details = sdv.val[0] != 0;
    }
    if (dyn_bson_find(spec.val, "scoreField", 10, &sfv)
        && check_score_field(sfv, &sf, &sfn, e, "$rankFusion") < 0)
        return -1;
    if (want_details && sfn == 12u && memcmp(sf, "scoreDetails", 12u) == 0)
        return dd_fail(e, DD_E_BADVALUE, "$rankFusion: scoreField cannot be 'scoreDetails' when scoreDetails is true");
    if (dyn_bson_find(spec.val, "k", 1, &kv)) {
        if (!dyn_bson_is_number(kv.type) || !isfinite(rrf_k = dyn_bson_num_f64(kv)) || rrf_k <= 0.0)
            return dd_fail(e, DD_E_BADVALUE, "$rankFusion: k must be a positive finite number");
    }
    dyn_bson_iter_init(&it, pv.val, pv.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val pl = dyn_bson_iter_val(&it), sub_spec;
        int skind;
        const char* dummy_sf;
        size_t dummy_sfn;
        if (np >= SRCH_MAX_PIPES) {
            rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: too many sub-pipelines (max %u)", SRCH_MAX_PIPES);
            goto out;
        }
        if (pl.type != DYN_BSON_ARRAY) {
            rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: pipeline '%.*s' must be an array", (int)it.klen, it.key);
            goto out;
        }
        if (stage0_info(pl.val, &skind, &sub_spec, e) < 0) {
            rc = -1;
            goto out;
        }
        if (skind != SRCH_VECTOR && skind != SRCH_TEXT) {
            rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: pipeline '%.*s' must start with $vectorSearch or $search",
                (int)it.klen, it.key);
            goto out;
        }
        pnames[np] = it.key;
        plens[np] = it.klen;
        weights[np] = 1.0;
        if (skind == SRCH_VECTOR)
            rc = run_vector_search(ctx, sub_spec, view, vecs, nvecs,
                &phits[np], &pn[np], &dummy_sf, &dummy_sfn, e);
        else
            rc = run_text_search(sc, coll_version, sub_spec, view,
                &phits[np], &pn[np], &dummy_sf, &dummy_sfn, e);
        if (rc < 0)
            goto out;
        if (apply_sub_tail(pl.val, &phits[np], &pn[np], e) < 0) {
            rc = -1;
            goto out;
        }
        np++;
    }
    if (np == 0u) {
        rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: input.pipelines must be non-empty");
        goto out;
    }
    if (dyn_bson_find(spec.val, "combination", 11, &cv)) {
        if (cv.type != DYN_BSON_DOC || check_allowed_keys(cv, comb_allowed, 1, e, "$rankFusion.combination") < 0) {
            rc = e->code ? -1 : dd_fail(e, DD_E_BADVALUE, "$rankFusion: combination must be an object");
            goto out;
        }
        if (dyn_bson_find(cv.val, "weights", 7, &wv)) {
            if (wv.type != DYN_BSON_DOC) {
                rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: combination.weights must be an object");
                goto out;
            }
            dyn_bson_iter_init(&it, wv.val, wv.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dyn_bson_val wval = dyn_bson_iter_val(&it);
                double wd;
                for (j = 0u; j < np; j++) {
                    if (plens[j] == it.klen && memcmp(pnames[j], it.key, it.klen) == 0)
                        break;
                }
                if (j == np) {
                    rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: weight for unknown pipeline '%.*s'",
                        (int)it.klen, it.key);
                    goto out;
                }
                if (!dyn_bson_is_number(wval.type) || !isfinite(wd = dyn_bson_num_f64(wval)) || wd < 0.0) {
                    rc = dd_fail(e, DD_E_BADVALUE, "$rankFusion: weight must be a finite non-negative number");
                    goto out;
                }
                weights[j] = wd;
            }
        }
    }
    for (i = 0u; i < np; i++) {
        if (pn[i] > 0u) {
            ids[i] = malloc((size_t)pn[i] * sizeof *ids[i]);
            if (!ids[i]) {
                rc = dd_fail(e, DD_E_OOM, "out of memory");
                goto out;
            }
            for (j = 0u; j < pn[i]; j++)
                ids[i][j] = phits[i][j].docno;
        }
        cids[i] = ids[i];
        lens[i] = pn[i];
    }
    rrf_rc = dyn_vec_rrf(cids, lens, np, weights, rrf_k, 0u, &fused, &nfused, NULL, NULL);
    if (rrf_rc != DYN_VEC_OK) {
        rc = dd_fail(e, rrf_rc == DYN_VEC_ENOMEM ? DD_E_OOM : DD_E_BADVALUE,
            "$rankFusion: reciprocal rank fusion failed (%d)", rrf_rc);
        goto out;
    }
    if (nfused > 0u) {
        out_hits = malloc(nfused * sizeof *out_hits);
        if (!out_hits) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
        for (i = 0u; i < (uint32_t)nfused; i++) {
            out_hits[i].docno = fused[i].id;
            out_hits[i].score = fused[i].score;
        }
        if (want_details) {
            rc = build_score_details(fused, nfused, pnames, plens, weights, phits, pn, np,
                rrf_k, &det_docs, &det_lens, e);
            if (rc < 0)
                goto out;
        }
    }
    rc = materialize_hits(view, out_hits, (uint32_t)nfused, sf, sfn, det_docs, det_lens, out_owned, out_n, e);
out:
    if (det_docs) {
        for (i = 0u; i < (uint32_t)nfused; i++)
            free(det_docs[i]);
        free(det_docs);
    }
    free(det_lens);
    free(out_hits);
    free(fused);
    for (i = 0u; i < np; i++) {
        free(phits[i]);
        free(ids[i]);
    }
    return rc;
}

int docdb_search_exec(JSContext* ctx, DocSearchCache* sc, uint64_t coll_version, const uint8_t* pipe,
    dd_view view, dd_vecstore_t* const* vecs, int nvecs, uint8_t*** out_owned, uint32_t* out_nowned, dd_err* e)
{
    int kind = SRCH_NONE, rc = 0;
    dyn_bson_val spec;
    srch_hit* hits = NULL;
    uint32_t nhits = 0u;
    const char* sf = SRCH_DEFAULT_SF;
    size_t sfn = sizeof(SRCH_DEFAULT_SF) - 1u;
    *out_owned = NULL;
    *out_nowned = 0u;
    if (stage0_info(pipe, &kind, &spec, e) < 0)
        return -1;
    if (kind == SRCH_NONE)
        return 0;
    if (kind == SRCH_VECTOR)
        rc = run_vector_search(ctx, spec, view, vecs, nvecs, &hits, &nhits, &sf, &sfn, e);
    else if (kind == SRCH_TEXT)
        rc = run_text_search(sc, coll_version, spec, view, &hits, &nhits, &sf, &sfn, e);
    else
        rc = run_rank_fusion(ctx, sc, coll_version, spec, view, vecs, nvecs, out_owned, out_nowned, e);
    if (rc < 0) {
        free(hits);
        return -1;
    }
    if (kind != SRCH_RRF) {
        rc = materialize_hits(view, hits, nhits, sf, sfn, NULL, NULL, out_owned, out_nowned, e);
        free(hits);
        if (rc < 0)
            return -1;
    }
    return 1;
}

#endif
