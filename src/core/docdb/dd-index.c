#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "../dyn-par.h"
#include "dd.h"

#define IX_MAX_FIELDS 32

typedef struct {
    dyn_ks_buf* kb;
    uint32_t* offs;
    uint32_t n, cap;
    uint8_t desc;
    uint8_t from_array;
    uint8_t oom;
    uint8_t pad;
} ix_collect;

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(ix_collect) == 32, "ix_collect must fit in 32 B");
#else
_Static_assert(sizeof(ix_collect) <= 2 * sizeof(void*) + 16, "ix_collect grew unexpectedly");
#endif

static int ix_has_key(const ix_collect* c, size_t start)
{
    uint32_t i;
    size_t len = c->kb->n - start;
    for (i = 0; i < c->n; i++) {
        size_t a = c->offs[i], b = i + 1 < c->n ? c->offs[i + 1] : start;
        if (b - a == len && memcmp(c->kb->p + a, c->kb->p + start, len) == 0)
            return 1;
    }
    return 0;
}

static int ix_visit(void* ud, dyn_bson_val v, int is_elem, int32_t aidx)
{
    ix_collect* c = ud;
    size_t start = c->kb->n;
    if (is_elem || aidx >= 0)
        c->from_array = 1;
    if (!is_elem && v.type == DYN_BSON_ARRAY) {
        if (v.vlen > 5) {
            c->from_array = 1;
            return 0;
        }
        c->from_array = 1;
        v.type = DYN_BSON_UNDEFINED;
        v.vlen = 0;
        dyn_ks_type_floor(c->kb, 1, c->desc);
    } else if (v.type == 0) {
        dyn_ks_missing(c->kb, c->desc);
    } else {
        dyn_ks_value(c->kb, v, c->desc);
    }
    if (c->kb->oom) {
        c->oom = 1;
        return 1;
    }
    if (ix_has_key(c, start)) {
        c->kb->n = start;
        return 0;
    }
    if (c->n == c->cap) {
        uint32_t nc = c->cap ? c->cap * 2 : 8;
        uint32_t* np = realloc(c->offs, (size_t)nc * sizeof *np);
        if (!np) {
            c->oom = 1;
            return 1;
        }
        c->offs = np;
        c->cap = nc;
    }
    c->offs[c->n++] = (uint32_t)start;
    return 0;
}

static int ix_present_visit(void* ud, dyn_bson_val v, int is_elem, int32_t aidx)
{
    int* found = ud;
    (void)is_elem;
    (void)aidx;
    if (v.type != 0) {
        *found = 1;
        return 1;
    }
    return 0;
}

static int ix_field_present(const uint8_t* doc, const dd_path* p)
{
    int present = 0;
    dd_path_walk(doc, p, ix_present_visit, &present);
    return present;
}

static int ix_keys_one(const dd_index* ix, const uint8_t* doc, dyn_ks_buf* out, uint32_t** offs, uint32_t* nkeys,
    uint32_t* cap, dd_err* e)
{
    ix_collect col;
    memset(&col, 0, sizeof col);
    col.kb = out;
    col.desc = ix->f[0].desc ? 1u : 0u;
    col.offs = *offs;
    col.cap = *cap;
    dd_path_walk(doc, &ix->f[0].path, ix_visit, &col);
    *offs = col.offs;
    *cap = col.cap;
    if (col.oom || out->oom)
        return dd_fail(e, DD_E_OOM, "out of memory");
    if (col.n == 0) {
        if (*cap < 1) {
            uint32_t* np = realloc(*offs, sizeof *np);
            if (!np)
                return dd_fail(e, DD_E_OOM, "out of memory");
            *offs = np;
            *cap = 1;
        }
        dyn_ks_type_floor(out, 1, col.desc);
        if (out->oom)
            return dd_fail(e, DD_E_OOM, "out of memory");
        (*offs)[0] = 0;
        col.n = 1;
    }
    *nkeys = col.n;
    return 0;
}

static __attribute__((noinline)) int ix_keys_multi(const dd_index* ix, const uint8_t* doc, dyn_ks_buf* out,
    uint32_t** offs, uint32_t* nkeys, uint32_t* cap, dd_err* e)
{
    dyn_ks_buf fk[IX_MAX_FIELDS];
    ix_collect col[IX_MAX_FIELDS];
    int i, multi = -1, rc = 0;
    uint32_t k;
    for (i = 0; i < ix->nf; i++) {
        dyn_ks_init(&fk[i]);
        memset(&col[i], 0, sizeof col[i]);
        col[i].kb = &fk[i];
        col[i].desc = ix->f[i].desc ? 1u : 0u;
    }
    for (i = 0; i < ix->nf; i++) {
        dd_path_walk(doc, &ix->f[i].path, ix_visit, &col[i]);
        if (col[i].oom) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto done;
        }
        if (col[i].n == 0) {
            dyn_ks_type_floor(&fk[i], 1, col[i].desc);
            col[i].offs = malloc(sizeof(uint32_t));
            if (!col[i].offs) {
                rc = dd_fail(e, DD_E_OOM, "out of memory");
                goto done;
            }
            col[i].offs[0] = 0;
            col[i].n = 1;
            col[i].cap = 1;
        }
        if (col[i].from_array || col[i].n > 1) {
            if (multi >= 0) {
                rc = dd_fail(e, DD_E_PARALLELARRAYS, "cannot index parallel arrays [%s] [%s]", ix->f[multi].path.text,
                    ix->f[i].path.text);
                goto done;
            }
            multi = i;
        }
    }
    {
        uint32_t nk = multi >= 0 ? col[multi].n : 1;
        if (nk > *cap) {
            uint32_t* np = realloc(*offs, (size_t)nk * sizeof *np);
            if (!np) {
                rc = dd_fail(e, DD_E_OOM, "out of memory");
                goto done;
            }
            *offs = np;
            *cap = nk;
        }
        for (k = 0; k < nk; k++) {
            (*offs)[k] = (uint32_t)out->n;
            for (i = 0; i < ix->nf; i++) {
                uint32_t j = i == multi ? k : 0;
                size_t a = col[i].offs[j], b = j + 1 < col[i].n ? col[i].offs[j + 1] : fk[i].n;
                dyn_ks_raw(out, fk[i].p + a, b - a);
            }
        }
        *nkeys = nk;
        if (out->oom)
            rc = dd_fail(e, DD_E_OOM, "out of memory");
    }
done:
    for (i = 0; i < ix->nf; i++) {
        dyn_ks_free(&fk[i]);
        free(col[i].offs);
    }
    return rc;
}

int dd_index_doc_keys(const dd_index* ix, const uint8_t* doc, dyn_ks_buf* out, uint32_t** offs, uint32_t* nkeys,
    uint32_t* cap, dd_err* e)
{
    int i;
    *nkeys = 0;
    out->n = 0;
    out->oom = 0;
    if (ix->sparse) {
        int any = 0;
        for (i = 0; i < ix->nf && !any; i++)
            any = ix_field_present(doc, &ix->f[i].path);
        if (!any)
            return 0;
    }
    if (ix->partial) {
        dd_match_ctx mc;
        dd_mc_init(&mc, NULL, NULL);
        if (!dd_filter_match(ix->partial, doc, &mc))
            return 0;
    }
    if (ix->nf == 1)
        return ix_keys_one(ix, doc, out, offs, nkeys, cap, e);
    return ix_keys_multi(ix, doc, out, offs, nkeys, cap, e);
}

static int ix_dup_fail(const dd_index* ix, const uint8_t* doc, dd_err* e)
{
    char vals[240];
    size_t o = 0;
    vals[0] = 0;
    for (int i = 0; i < ix->nf && o + 8 < sizeof vals; i++) {
        dyn_bson_val v;
        char r[120];
        if (!dd_path_get_exact(doc, &ix->f[i].path, &v))
            v.type = DYN_BSON_NULL;
        o += (size_t)snprintf(vals + o, sizeof vals - o, "%s%s: %s", i ? ", " : "", ix->f[i].path.text,
            dd_repr(v, r, sizeof r));
    }
    return dd_fail(e, DD_E_DUPKEY, "E11000 duplicate key error collection: %s.%s index: %s dup key: { %s }",
        ix->owner && ix->owner->db ? ix->owner->db->name : "", ix->owner ? ix->owner->name : "", ix->name, vals);
}

static int ix_unique_ok(const dd_index* ix, uint32_t docno, const uint8_t* doc, const dyn_ks_buf* kb,
    const uint32_t* offs, uint32_t nk, dd_err* e)
{
    for (uint32_t k = 0; k < nk; k++) {
        size_t a = offs[k], b = k + 1 < nk ? offs[k + 1] : kb->n;
        int hit = dd_mix_has_other(ix->mix, kb->p + a, (uint32_t)(b - a), docno);
        if (hit < 0)
            return dd_mds_fail(e, hit, "unique check");
        if (hit > 0)
            return ix_dup_fail(ix, doc, e);
    }
    return 0;
}

int dd_index_check_unique(dd_index* ix, uint32_t docno, const uint8_t* doc, dd_err* e)
{
    uint32_t nk = 0;
    if (!ix->unique && ix->nf == 1)
        return 0;
    int rc = dd_index_doc_keys(ix, doc, &ix->skb, &ix->soffs, &nk, &ix->scap, e);
    if (rc == 0 && ix->unique)
        rc = ix_unique_ok(ix, docno, doc, &ix->skb, ix->soffs, nk, e);
    return rc < 0 ? -1 : 0;
}

int dd_index_add(dd_index* ix, uint32_t docno, const uint8_t* doc, dd_err* e)
{
    uint32_t nk = 0;
    int rc = dd_index_doc_keys(ix, doc, &ix->skb, &ix->soffs, &nk, &ix->scap, e);
    if (rc < 0)
        return -1;
    if (nk > 1) {
        ix->multikey = 1;
        dd_mix_set_multikey(ix->mix, 1);
    }
    for (uint32_t k = 0; k < nk; k++) {
        size_t a = ix->soffs[k], b = k + 1 < nk ? ix->soffs[k + 1] : ix->skb.n;
        int mrc = dd_mix_add(ix->mix, ix->skb.p + a, (uint32_t)(b - a), docno);
        if (mrc != DDMX_OK) {
            for (uint32_t j = 0; j < k; j++) {
                size_t pa = ix->soffs[j], pb = j + 1 < nk ? ix->soffs[j + 1] : ix->skb.n;
                (void)dd_mix_remove(ix->mix, ix->skb.p + pa, (uint32_t)(pb - pa), docno);
            }
            ix->entries = dd_mix_entries(ix->mix);
            return dd_mds_fail(e, mrc, "index add");
        }
    }
    ix->entries = dd_mix_entries(ix->mix);
    return 0;
}

int dd_index_remove(dd_index* ix, uint32_t docno, const uint8_t* doc)
{
    uint32_t nk = 0;
    int rc = dd_index_doc_keys(ix, doc, &ix->skb, &ix->soffs, &nk, &ix->scap, NULL);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    for (uint32_t k = 0; k < nk; k++) {
        size_t a = ix->soffs[k], b = k + 1 < nk ? ix->soffs[k + 1] : ix->skb.n;
        int mrc = dd_mix_remove(ix->mix, ix->skb.p + a, (uint32_t)(b - a), docno);
        if (mrc != DDMX_OK)
            return -1;
    }
    ix->entries = dd_mix_entries(ix->mix);
    return 0;
}

int dd_index_merge(dd_index* ix)
{
    if (!ix || !ix->mix)
        return 0;
    return dd_mix_flush(ix->mix) == DDMX_OK ? 0 : -1;
}

int dd_index_lookup_eq(const dd_index* ix, const uint8_t* k, size_t n, uint32_t* kid)
{
    (void)kid;
    int hit = dd_mix_has_other(ix->mix, k, (uint32_t)n, UINT32_MAX);
    return hit > 0 ? 1 : 0;
}

static void ix_conv_ivs(const dd_interval* iv, int niv, dd_mix_interval_t* out)
{
    for (int i = 0; i < niv; i++) {
        out[i].lo = iv[i].lo;
        out[i].lo_n = iv[i].lo_n;
        out[i].lo_incl = iv[i].lo_incl;
        out[i].hi = iv[i].hi;
        out[i].hi_n = iv[i].hi_n;
        out[i].hi_incl = iv[i].hi_incl;
        out[i].exact = iv[i].exact;
    }
}

int dd_index_scan(dd_index* ix, const dd_interval* iv, int niv, dyn_roar_t* out, uint64_t* keys_examined)
{
    dd_mix_interval_t stk[64], *miv = stk;
    if (niv > 64) {
        miv = (dd_mix_interval_t*)malloc((size_t)niv * sizeof(*miv));
        if (!miv)
            return -1;
    }
    ix_conv_ivs(iv, niv, miv);
    int rc = dd_mix_scan(ix->mix, miv, niv, out, keys_examined);
    if (miv != stk)
        free(miv);
    return rc == DDMX_OK ? 0 : -1;
}

int dd_index_walk(dd_index* ix, const dd_interval* iv, int niv, int rev, dd_ix_take take, void* arg,
    uint64_t* keys_examined)
{
    if (niv > 64)
        return 1;
    dd_mix_interval_t miv[64];
    ix_conv_ivs(iv, niv, miv);
    return dd_mix_walk(ix->mix, miv, niv, rev, take, arg, keys_examined);
}

int dd_index_walk_all(dd_index* ix, int rev, dd_ix_take take, void* arg, uint64_t* keys_examined)
{
    return dd_mix_walk_all(ix->mix, rev, take, arg, keys_examined);
}

uint64_t dd_index_scan_card(dd_index* ix, const dd_interval* iv, int niv, uint64_t* keys_examined, uint64_t cap)
{
    dd_mix_interval_t stk[64], *miv = stk;
    if (niv > 64) {
        miv = (dd_mix_interval_t*)malloc((size_t)niv * sizeof(*miv));
        if (!miv)
            return UINT64_MAX;
    }
    ix_conv_ivs(iv, niv, miv);
    uint64_t r = dd_mix_scan_card(ix->mix, miv, niv, keys_examined, cap);
    if (miv != stk)
        free(miv);
    return r;
}

void dd_index_free(dd_index* ix)
{
    if (!ix)
        return;
    if (ix->mix)
        dd_mix_close(ix->mix);
    dyn_ks_free(&ix->skb);
    free(ix->soffs);
    for (int f = 0; f < ix->nf; f++)
        dd_path_free(&ix->f[f].path);
    free(ix->f);
    if (ix->partial) {
        dd_filter_free(ix->partial);
        free(ix->partial);
    }
    free(ix->spec);
    free(ix->name);
    free(ix);
}

dd_index* dd_index_find(dd_coll* c, const char* name, size_t n)
{
    for (int i = 0; i < c->nix; i++)
        if (strlen(c->ix[i]->name) == n && memcmp(c->ix[i]->name, name, n) == 0)
            return c->ix[i];
    return NULL;
}

static int ix_default_name(dd_index* ix, const uint8_t* keys)
{
    dyn_bson_iter it;
    size_t n = 0, cap = 64;
    char* s = malloc(cap);
    if (!s)
        return -1;
    dyn_bson_iter_init(&it, keys, dyn_bson_rd32(keys));
    while (dyn_bson_iter_next(&it) > 0) {
        char num[32];
        int nl;
        dyn_bson_val v = dyn_bson_iter_val(&it);
        double d = dyn_bson_num_f64(v);
        nl = snprintf(num, sizeof num, "%s%g", n ? "_" : "", d);
        if (n + it.klen + (size_t)nl + 4 > cap) {
            char* ns;
            while (n + it.klen + (size_t)nl + 4 > cap)
                cap *= 2;
            ns = realloc(s, cap);
            if (!ns) {
                free(s);
                return -1;
            }
            s = ns;
        }
        if (n)
            s[n++] = '_';
        memcpy(s + n, it.key, it.klen);
        n += it.klen;
        nl = snprintf(s + n, cap - n, "_%g", d);
        n += (size_t)nl;
    }
    s[n] = 0;
    ix->name = s;
    return 0;
}

static int ix_spec_build(dd_index* ix, const uint8_t* keys, dd_err* e)
{
    dyn_bson_w w;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    dyn_bson_w_int32(&w, "v", 1, 2);
    dyn_bson_w_key(&w, DYN_BSON_DOC, "key", 3);
    dyn_bson_w_bytes(&w, keys, dyn_bson_rd32(keys));
    dyn_bson_w_string(&w, "name", 4, ix->name, strlen(ix->name));
    if (ix->unique)
        dyn_bson_w_bool(&w, "unique", 6, 1);
    if (ix->sparse)
        dyn_bson_w_bool(&w, "sparse", 6, 1);
    if (ix->partial) {
        dyn_bson_w_key(&w, DYN_BSON_DOC, "partialFilterExpression", 23);
        dyn_bson_w_bytes(&w, ix->partial->src, ix->partial->src_n);
    }
    dyn_bson_w_doc_end(&w);
    if (w.oom) {
        dyn_bson_w_free(&w);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    ix->spec = w.p;
    ix->spec_n = w.n;
    return 0;
}

static int ix_same_keys(const dd_index* ix, const uint8_t* keys)
{
    dyn_bson_val k;
    if (!dyn_bson_find(ix->spec, "key", 3, &k))
        return 0;
    return dyn_bson_rd32(k.val) == dyn_bson_rd32(keys) && memcmp(k.val, keys, dyn_bson_rd32(keys)) == 0;
}

static int ix_install_on_coll(dd_coll* c, dd_index* ix, dd_err* e)
{
    if (c->nix == c->capix) {
        if (c->capix > INT_MAX / 2)
            return dd_fail(e, DD_E_OOM, "out of memory");
        int nc = c->capix ? c->capix * 2 : 1;
        dd_index** np = realloc(c->ix, (size_t)nc * sizeof *np);
        if (!np)
            return dd_fail(e, DD_E_OOM, "out of memory");
        c->ix = np;
        c->capix = nc;
    }
    c->ix[c->nix++] = ix;
    return 0;
}

static int ix_parse_meta(dd_coll* c, const uint8_t* keys, const uint8_t* opts, dd_index** out_ix, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_val v;
    int nf = 0;
    *out_ix = NULL;
    dyn_bson_iter_init(&it, keys, dyn_bson_rd32(keys));
    while (dyn_bson_iter_next(&it) > 0) {
        double dir;
        if (!dyn_bson_is_number(it.type))
            return dd_fail(e, DD_E_BADVALUE, "Values in the index key pattern can only be 1 or -1 (field '%.*s')",
                (int)it.klen, it.key);
        dir = dyn_bson_num_f64(dyn_bson_iter_val(&it));
        if (dir != 1 && dir != -1)
            return dd_fail(e, DD_E_BADVALUE, "Values in the index key pattern can only be 1 or -1 (field '%.*s')",
                (int)it.klen, it.key);
        nf++;
    }
    if (nf == 0)
        return dd_fail(e, DD_E_BADVALUE, "Index keys cannot be an empty object");
    if (nf > IX_MAX_FIELDS)
        return dd_fail(e, DD_E_BADVALUE, "Index has more than %d fields", IX_MAX_FIELDS);
    dd_index* ix = calloc(1, sizeof *ix);
    if (!ix)
        return dd_fail(e, DD_E_OOM, "out of memory");
    ix->owner = c;
    ix->f = calloc((size_t)nf, sizeof *ix->f);
    if (!ix->f) {
        free(ix);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    dyn_bson_iter_init(&it, keys, dyn_bson_rd32(keys));
    while (dyn_bson_iter_next(&it) > 0) {
        if (dd_path_parse(&ix->f[ix->nf].path, it.key, it.klen, e) < 0) {
            dd_index_free(ix);
            return -1;
        }
        ix->f[ix->nf].desc = dyn_bson_num_f64(dyn_bson_iter_val(&it)) < 0;
        ix->nf++;
    }
    if (opts) {
        if (dyn_bson_find(opts, "unique", 6, &v) && v.type == DYN_BSON_BOOL)
            ix->unique = v.val[0];
        if (dyn_bson_find(opts, "sparse", 6, &v) && v.type == DYN_BSON_BOOL)
            ix->sparse = v.val[0];
        if (dyn_bson_find(opts, "partialFilterExpression", 23, &v)) {
            if (v.type != DYN_BSON_DOC) {
                dd_index_free(ix);
                return dd_fail(e, DD_E_BADVALUE, "partialFilterExpression must be an object");
            }
            ix->partial = calloc(1, sizeof *ix->partial);
            if (!ix->partial || dd_filter_compile(ix->partial, v.val, NULL, e) < 0) {
                if (!ix->partial)
                    dd_fail(e, DD_E_OOM, "out of memory");
                dd_index_free(ix);
                return -1;
            }
            if (ix->partial->has_regex) {
                dd_index_free(ix);
                return dd_fail(e, DD_E_BADVALUE, "a partialFilterExpression may not use $regex");
            }
        }
        if (dyn_bson_find(opts, "name", 4, &v)) {
            if (v.type != DYN_BSON_STRING || dyn_bson_rd32(v.val) <= 1
                || memchr(v.val + 4, 0, dyn_bson_rd32(v.val) - 1)) {
                dd_index_free(ix);
                return dd_fail(e, DD_E_BADVALUE, "index name must be a non-empty string without NUL");
            }
            ix->name = strndup((const char*)v.val + 4, dyn_bson_rd32(v.val) - 1);
        }
    }
    if (!ix->name && ix_default_name(ix, keys) < 0) {
        dd_index_free(ix);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    if (!ix->name) {
        dd_index_free(ix);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    if (strcmp(ix->name, "_id_") == 0) {
        dd_index_free(ix);
        return dd_fail(e, DD_E_BADVALUE, "the _id_ index is implicit");
    }
    if (ix_spec_build(ix, keys, e) < 0) {
        dd_index_free(ix);
        return -1;
    }
    *out_ix = ix;
    return 0;
}

int dd_index_open_disk(dd_coll* c, uint32_t ix_id, const uint8_t* spec, size_t spec_n, dd_err* e)
{
    dyn_bson_err be;
    if (!spec || spec_n < 5u || dyn_bson_validate(spec, spec_n, 200, &be) != 0)
        return dd_fail(e, DD_E_CORRUPT, "corrupted index specification in catalog");
    dyn_bson_val keys;
    if (!dyn_bson_find(spec, "key", 3, &keys) || keys.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_CORRUPT, "corrupted index specification in catalog");
    dd_index* ix = NULL;
    if (ix_parse_meta(c, keys.val, spec, &ix, e) < 0)
        return -1;
    ix->ix_id = ix_id;
    char idir[PATH_MAX];
    if (!c->dir_path || snprintf(idir, sizeof(idir), "%s/ix_%u", c->dir_path, ix_id) >= (int)sizeof(idir)) {
        dd_index_free(ix);
        return dd_fail(e, DD_E_IO, "index path too long");
    }
    ddmx_opts_t mopts = { 0 };
    mopts.partition_size = c->db->store_opts.partition_size;
    mopts.meta_partition_size = c->db->store_opts.meta_partition_size;
    mopts.max_resident_bytes = c->db->store_opts.max_resident_bytes;
    mopts.read_only = c->db->store_opts.read_only;
    mopts.preload = c->db->store_opts.preload;
    int mrc = dd_mix_open(&ix->mix, idir, &mopts);
    if (mrc != DDMX_OK) {
        dd_index_free(ix);
        return dd_mds_fail(e, mrc, "Database.open(index)");
    }
    ix->entries = dd_mix_entries(ix->mix);
    ix->multikey = dd_mix_multikey(ix->mix);
    if (ix_install_on_coll(c, ix, e) < 0) {
        dd_index_free(ix);
        return -1;
    }
    return 0;
}

static int ix_create(dd_coll* c, const uint8_t* keys, const uint8_t* opts, dd_index** out, dd_err* e, int fill)
{
    *out = NULL;
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "createIndex: database is read-only");
    if (c->nix >= (int)DD_CAT_MAX_INDEXES)
        return dd_fail(e, DD_E_BADVALUE, "index limit exceeded (%u)", DD_CAT_MAX_INDEXES);
    dd_index* ix = NULL;
    if (ix_parse_meta(c, keys, opts, &ix, e) < 0)
        return -1;
    for (int i = 0; i < c->nix; i++) {
        dd_index* o = c->ix[i];
        int same_name = strcmp(o->name, ix->name) == 0, same_keys = ix_same_keys(o, keys);
        if (same_name && same_keys && o->unique == ix->unique && o->sparse == ix->sparse && !o->partial == !ix->partial) {
            dd_index_free(ix);
            *out = o;
            return 0;
        }
        if (same_name) {
            int code = same_keys ? DD_E_INDEXOPTIONSCONFLICT : DD_E_INDEXKEYSPECSCONFLICT;
            dd_index_free(ix);
            return dd_fail(e, code, "An existing index has the same name as the requested index but different %s",
                same_keys ? "options" : "keys");
        }
        if (same_keys && !o->partial && !ix->partial) {
            dd_index_free(ix);
            return dd_fail(e, DD_E_INDEXOPTIONSCONFLICT, "Index already exists with a different name: %s", o->name);
        }
    }

    ix->ix_id = c->next_ix_id++;
    char idir[PATH_MAX];
    const char* ipath = NULL;
    if (c->dir_path) {
        if (snprintf(idir, sizeof(idir), "%s/ix_%u", c->dir_path, ix->ix_id) >= (int)sizeof(idir)) {
            dd_index_free(ix);
            return dd_fail(e, DD_E_IO, "index path too long");
        }
        ipath = idir;
    }
    ddmx_opts_t mopts = { 0 };
    if (c->db) {
        mopts.partition_size = c->db->store_opts.partition_size;
        mopts.meta_partition_size = c->db->store_opts.meta_partition_size;
        mopts.max_resident_bytes = c->db->store_opts.max_resident_bytes;
        mopts.read_only = c->db->store_opts.read_only;
        mopts.preload = c->db->store_opts.preload;
    }
    int mrc = dd_mix_create(&ix->mix, ipath, c->db ? &mopts : NULL);
    if (mrc != DDMX_OK) {
        dd_index_free(ix);
        return dd_mds_fail(e, mrc, "createIndex");
    }

    if (fill && dd_index_fill(c, ix, e) < 0) {
        dd_mix_mark_unlink(ix->mix);
        dd_index_free(ix);
        return -1;
    }
    if (ix_install_on_coll(c, ix, e) < 0) {
        dd_mix_mark_unlink(ix->mix);
        dd_index_free(ix);
        return -1;
    }
    if (c->db && c->db->is_disk)
        (void)dd_db_sync_catalog(c->db, 0, 0);
    *out = ix;
    return 1;
}

// ==================== Parallel Bottom-Up Bulk Index Fill ====================

typedef struct {
    dd_kmap map;
    dyn_roar_t* post;
    uint32_t* koff;
    uint32_t* klen;
    uint32_t nkeys, capkeys;
} ix_bulk_acc_t;

static void ix_bulk_acc_free(ix_bulk_acc_t* a)
{
    for (uint32_t i = 0; i < a->nkeys; i++)
        dyn_roar_clear(&a->post[i]);
    free(a->post);
    free(a->koff);
    free(a->klen);
    dd_kmap_free(&a->map);
}

static int ix_bulk_acc_add(ix_bulk_acc_t* a, const uint8_t* k, uint32_t kl, uint32_t docno, int unique, int* out_dup)
{
    *out_dup = 0;
    if (a->nkeys == a->capkeys) {
        uint32_t nc = a->capkeys ? a->capkeys * 2u : 64u;
        dyn_roar_t* np = realloc(a->post, (size_t)nc * sizeof *np);
        uint32_t *no, *nl;
        if (!np)
            return -1;
        a->post = np;
        no = realloc(a->koff, (size_t)nc * sizeof *no);
        if (!no)
            return -1;
        a->koff = no;
        nl = realloc(a->klen, (size_t)nc * sizeof *nl);
        if (!nl)
            return -1;
        a->klen = nl;
        a->capkeys = nc;
    }
    uint32_t id = a->nkeys, existing = 0u;
    int r = dd_kmap_put(&a->map, k, kl, id, &existing);
    if (r < 0)
        return -1;
    if (r == 1) {
        if (unique && dyn_roar_card(&a->post[existing]) > 0u) {
            *out_dup = 1;
            return 0;
        }
        return dyn_roar_add(&a->post[existing], docno) < 0 ? -1 : 0;
    }
    memset(&a->post[id], 0, sizeof a->post[id]);
    a->koff[id] = (uint32_t)(a->map.pool_n - kl);
    a->klen[id] = kl;
    a->nkeys++;
    return dyn_roar_add(&a->post[id], docno) < 0 ? -1 : 0;
}

static void ix_sort_bulk_ids(const ix_bulk_acc_t* a, uint32_t* v, uint32_t* tmp, uint32_t n)
{
    if (n < 2u)
        return;
    const uint8_t* pool = a->map.pool;
    const uint32_t* koff = a->koff;
    const uint32_t* klen = a->klen;
    for (uint32_t w = 1u; w < n; w *= 2u) {
        for (uint32_t i = 0u; i < n; i += 2u * w) {
            uint32_t lo = i, mid = i + w < n ? i + w : n, hi = i + 2u * w < n ? i + 2u * w : n;
            uint32_t p = lo, q = mid, o = lo;
            while (p < mid && q < hi) {
                uint32_t ip = v[p], iq = v[q];
                uint32_t np = klen[ip], nq = klen[iq];
                uint32_t m = np < nq ? np : nq;
                int c = m ? memcmp(pool + koff[ip], pool + koff[iq], m) : 0;
                if (!c)
                    c = np < nq ? -1 : (np > nq ? 1 : 0);
                if (c <= 0)
                    tmp[o++] = v[p++];
                else
                    tmp[o++] = v[q++];
            }
            while (p < mid)
                tmp[o++] = v[p++];
            while (q < hi)
                tmp[o++] = v[q++];
        }
        memcpy(v, tmp, (size_t)n * sizeof *v);
    }
}

static int ix_bulk_commit(dd_index* ix, const ix_bulk_acc_t* acc, dd_err* e)
{
    if (acc->nkeys == 0u) {
        ix->entries = 0u;
        return 0;
    }
    uint32_t n = acc->nkeys;
    uint32_t* ord = malloc((size_t)n * sizeof *ord);
    uint32_t* tmp = malloc((size_t)n * sizeof *tmp);
    dd_mix_bulk_ent_t* ents = malloc((size_t)n * sizeof *ents);
    if (!ord || !tmp || !ents) {
        free(ord);
        free(tmp);
        free(ents);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    for (uint32_t i = 0u; i < n; i++)
        ord[i] = i;
    ix_sort_bulk_ids(acc, ord, tmp, n);
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t id = ord[i];
        ents[i].key = acc->map.pool + acc->koff[id];
        ents[i].klen = acc->klen[id];
        ents[i].post = &acc->post[id];
    }
    int mrc = dd_mix_bulk_load(ix->mix, ents, n);
    free(ord);
    free(tmp);
    free(ents);
    if (mrc != DDMX_OK)
        return dd_mds_fail(e, mrc, "index fill");
    ix->entries = dd_mix_entries(ix->mix);
    dd_mix_set_multikey(ix->mix, ix->multikey);
    return 0;
}

static int ix_fill_seq(const dd_coll* c, dd_index* ix, dd_err* e)
{
    uint32_t nslots = dd_coll_nslots(c);
    ix_bulk_acc_t acc;
    memset(&acc, 0, sizeof acc);
    dd_kmap_init(&acc.map);
    dyn_ks_buf kb;
    uint32_t *offs = NULL, nk = 0, cap = 0;
    int rc = 0;
    dyn_ks_init(&kb);
    dd_doc_rc_t drc;
    dd_doc_rc_init(&drc, c->store, 0);
    for (uint32_t d = 0; d < nslots && rc == 0; d++) {
        const uint8_t* doc = dd_doc_rc_get(&drc, d, NULL);
        if (!doc)
            continue;
        rc = dd_index_doc_keys(ix, doc, &kb, &offs, &nk, &cap, e);
        if (rc == 0) {
            if (nk > 1)
                ix->multikey = 1;
            for (uint32_t k = 0; k < nk; k++) {
                size_t a = offs[k], b = k + 1 < nk ? offs[k + 1] : kb.n;
                int dup = 0;
                if (ix_bulk_acc_add(&acc, kb.p + a, (uint32_t)(b - a), d, ix->unique, &dup) < 0) {
                    rc = dd_fail(e, DD_E_OOM, "out of memory");
                    break;
                }
                if (dup) {
                    rc = ix_dup_fail(ix, doc, e);
                    break;
                }
            }
        }
    }
    dd_doc_rc_release(&drc);
    dyn_ks_free(&kb);
    free(offs);
    if (rc == 0)
        rc = ix_bulk_commit(ix, &acc, e);
    ix_bulk_acc_free(&acc);
    return rc < 0 ? -1 : 0;
}

#define IX_PAR_MIN_DOCS 4096u
#define IX_PAR_MAX 64u

typedef struct {
    dd_kmap local;
    uint32_t* loff;
    uint32_t* llen;
    uint32_t nloc, caploc;
    uint32_t* lids;
    uint32_t nl, capl;
    uint32_t* cnt;
    uint32_t fail_at;
    int oom;
    dd_err err;
} ix_part;

typedef struct {
    const dd_coll* c;
    uint32_t nslots;
    dd_index** ix;
    int nix;
    ix_part* parts;
    dd_err* err;
    int* rc;
} ix_fill_job;

static int part_push(uint32_t** v, uint32_t* n, uint32_t* cap, uint32_t x)
{
    if (*n == *cap) {
        uint32_t nc = *cap ? *cap * 2 : 256;
        uint32_t* np = realloc(*v, (size_t)nc * sizeof *np);
        if (!np)
            return -1;
        *v = np;
        *cap = nc;
    }
    (*v)[(*n)++] = x;
    return 0;
}

static int part_keys(ix_part* pt, const dyn_ks_buf* kb, const uint32_t* offs, uint32_t nk)
{
    for (uint32_t k = 0; k < nk; k++) {
        size_t a = offs[k], b = k + 1 < nk ? offs[k + 1] : kb->n;
        uint32_t lid = pt->nloc, have;
        int r = dd_kmap_put(&pt->local, kb->p + a, b - a, lid, &have);
        if (r < 0)
            return -1;
        if (r == 1) {
            lid = have;
        } else {
            uint32_t cl = pt->caploc;
            if (part_push(&pt->loff, &pt->nloc, &pt->caploc, (uint32_t)(pt->local.pool_n - (b - a))) < 0)
                return -1;
            pt->nloc--;
            pt->caploc = cl;
            if (part_push(&pt->llen, &pt->nloc, &pt->caploc, (uint32_t)(b - a)) < 0)
                return -1;
        }
        if (part_push(&pt->lids, &pt->nl, &pt->capl, lid) < 0)
            return -1;
    }
    return 0;
}

static void ix_fill_keys(ix_fill_job* j, unsigned w, unsigned nw)
{
    const dd_coll* c = j->c;
    uint32_t lo = (uint32_t)((uint64_t)j->nslots * w / nw);
    uint32_t hi = (uint32_t)((uint64_t)j->nslots * (w + 1) / nw);
    dyn_ks_buf kb;
    uint32_t *offs = NULL, cap = 0;
    dyn_ks_init(&kb);
    for (int i = 0; i < j->nix; i++) {
        ix_part* pt = &j->parts[(size_t)w * (size_t)j->nix + (size_t)i];
        pt->fail_at = UINT32_MAX;
        pt->cnt = malloc((size_t)(hi > lo ? hi - lo : 1) * sizeof *pt->cnt);
        if (!pt->cnt) {
            pt->oom = 1;
            pt->fail_at = lo;
        }
    }
    dd_doc_rc_t drc;
    dd_doc_rc_init(&drc, c->store, 0);
    for (uint32_t d = lo; d < hi; d++) {
        const uint8_t* doc = dd_doc_rc_get(&drc, d, NULL);
        for (int i = 0; i < j->nix; i++) {
            ix_part* pt = &j->parts[(size_t)w * (size_t)j->nix + (size_t)i];
            uint32_t nk = 0;
            if (pt->fail_at != UINT32_MAX)
                continue;
            if (doc && dd_index_doc_keys(j->ix[i], doc, &kb, &offs, &nk, &cap, &pt->err) < 0) {
                pt->fail_at = d;
                continue;
            }
            if (part_keys(pt, &kb, offs, nk) < 0) {
                pt->oom = 1;
                pt->fail_at = d;
                continue;
            }
            pt->cnt[d - lo] = nk;
        }
    }
    dd_doc_rc_release(&drc);
    dyn_ks_free(&kb);
    free(offs);
}

static int ix_fill_merge(ix_fill_job* j, int i, unsigned nw, dd_err* e)
{
    const dd_coll* c = j->c;
    dd_index* ix = j->ix[i];
    ix_bulk_acc_t acc;
    memset(&acc, 0, sizeof acc);
    dd_kmap_init(&acc.map);
    int rc = 0;

    for (unsigned w = 0; w < nw && rc == 0; w++) {
        ix_part* pt = &j->parts[(size_t)w * (size_t)j->nix + (size_t)i];
        uint32_t lo = (uint32_t)((uint64_t)j->nslots * w / nw);
        uint32_t hi = (uint32_t)((uint64_t)j->nslots * (w + 1) / nw);
        uint32_t at = 0;
        for (uint32_t d = lo; d < hi && rc == 0; d++) {
            if (d == pt->fail_at) {
                if (pt->oom)
                    rc = dd_fail(e, DD_E_OOM, "out of memory");
                else {
                    *e = pt->err;
                    rc = -1;
                }
                break;
            }
            uint32_t nk = pt->cnt[d - lo];
            if (nk > 1)
                ix->multikey = 1;
            for (uint32_t k = 0; k < nk; k++, at++) {
                uint32_t lid = pt->lids[at];
                const uint8_t* kp = dd_kmap_key(&pt->local, pt->loff[lid]);
                uint32_t kl = pt->llen[lid];
                int dup = 0;
                if (ix_bulk_acc_add(&acc, kp, kl, d, ix->unique, &dup) < 0) {
                    rc = dd_fail(e, DD_E_OOM, "out of memory");
                    break;
                }
                if (dup) {
                    dd_doc_rc_t drc;
                    dd_doc_rc_init(&drc, c->store, 0);
                    const uint8_t* doc = dd_doc_rc_get(&drc, d, NULL);
                    rc = doc ? ix_dup_fail(ix, doc, e) : dd_fail(e, DD_E_DUPKEY, "duplicate key error");
                    dd_doc_rc_release(&drc);
                    break;
                }
            }
        }
    }
    if (rc == 0)
        rc = ix_bulk_commit(ix, &acc, e);
    ix_bulk_acc_free(&acc);
    return rc < 0 ? -1 : 0;
}

static void ix_fill_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    ix_fill_job* j = arg;
    ix_fill_keys(j, w, nw);
    dyn_par_barrier(par);
    for (int i = (int)w; i < j->nix; i += (int)nw)
        j->rc[i] = ix_fill_merge(j, i, nw, &j->err[i]);
}

void dd_index_fill_many(const dd_coll* c, dd_index** ix, int nix, dd_err* err, int* rc)
{
    uint32_t nslots = dd_coll_nslots(c);
    unsigned nw = nslots >= IX_PAR_MIN_DOCS ? dyn_par_plan(nslots, IX_PAR_MIN_DOCS / 4, IX_PAR_MAX) : 1;
    if (nw <= 1 || nix <= 0) {
        for (int i = 0; i < nix; i++)
            rc[i] = ix_fill_seq(c, ix[i], &err[i]);
        return;
    }
    ix_fill_job j;
    size_t np = (size_t)IX_PAR_MAX * (size_t)nix;
    j.c = c;
    j.nslots = nslots;
    j.ix = ix;
    j.nix = nix;
    j.err = err;
    j.rc = rc;
    j.parts = calloc(np, sizeof *j.parts);
    if (!j.parts) {
        for (int i = 0; i < nix; i++)
            rc[i] = ix_fill_seq(c, ix[i], &err[i]);
        return;
    }
    for (size_t k = 0; k < np; k++)
        dd_kmap_init(&j.parts[k].local);
    dyn_par_run(nw, ix_fill_worker, &j);
    for (size_t k = 0; k < np; k++) {
        dd_kmap_free(&j.parts[k].local);
        free(j.parts[k].loff);
        free(j.parts[k].llen);
        free(j.parts[k].lids);
        free(j.parts[k].cnt);
    }
    free(j.parts);
}

int dd_index_fill(const dd_coll* c, dd_index* ix, dd_err* e)
{
    return ix_fill_seq(c, ix, e);
}

int dd_index_create(dd_coll* c, const uint8_t* keys, const uint8_t* opts, dd_index** out, dd_err* e)
{
    return ix_create(c, keys, opts, out, e, 1);
}

int dd_index_create_unfilled(dd_coll* c, const uint8_t* keys, const uint8_t* opts, dd_index** out, dd_err* e)
{
    return ix_create(c, keys, opts, out, e, 0);
}

int dd_index_drop(dd_coll* c, const char* name, size_t n, dd_err* e)
{
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "dropIndex: database is read-only");
    for (int i = 0; i < c->nix; i++) {
        if (strlen(c->ix[i]->name) == n && memcmp(c->ix[i]->name, name, n) == 0) {
            dd_mix_mark_unlink(c->ix[i]->mix);
            dd_index_free(c->ix[i]);
            memmove(c->ix + i, c->ix + i + 1, (size_t)(c->nix - i - 1) * sizeof *c->ix);
            c->nix--;
            if (c->db && c->db->is_disk)
                (void)dd_db_sync_catalog(c->db, 0, 0);
            return 0;
        }
    }
    if (n == 4 && memcmp(name, "_id_", 4) == 0)
        return dd_fail(e, DD_E_INVALIDOPTIONS, "cannot drop _id index");
    return dd_fail(e, DD_E_INDEXNOTFOUND, "index not found with name [%.*s]", (int)n, name);
}
