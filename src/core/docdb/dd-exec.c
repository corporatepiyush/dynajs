#include <stdlib.h>
#include <string.h>
#include "dd.h"
#include "../dyn-par.h"
#include "../dyn-harden.h"

typedef struct {
    dd_view v;
    const uint32_t* hids;
    const dd_sort* sort;
    dd_sortrec* r;
    uint32_t hn;
    struct {
        dyn_ks_buf kb;
        uint32_t lo;
        uint32_t hi;
        int oom;
    }* ch;
} dd_sortkey_job;

static void par_sortkey_worker(void* arg, unsigned wi, unsigned nw, dyn_par_t* par)
{
    dd_sortkey_job* j = arg;
    uint32_t lo = (uint32_t)(((uint64_t)j->hn * wi) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)j->hn * (wi + 1u)) / nw);
    uint32_t i;
    dyn_ks_buf lkb;
    dd_view_rc_t vrc;
    int oom = 0;
    (void)par;
    dyn_ks_init(&lkb);
    dd_view_rc_init(&vrc, j->v);
    for (i = lo; i < hi; i++) {
        size_t from = lkb.n;
        const uint8_t* doc = dd_view_rc_get(&vrc, j->hids[i], NULL);
        if (doc)
            dd_sort_key(j->sort, doc, &lkb);
        if (lkb.oom || lkb.n - from > UINT32_MAX || lkb.n > UINT32_MAX) {
            oom = 1;
            break;
        }
        j->r[i].off = (uint32_t)from;
        j->r[i].len = (uint32_t)(lkb.n - from);
        j->r[i].id = j->hids[i];
    }
    dd_view_rc_release(&vrc);
    j->ch[wi].kb = lkb;
    j->ch[wi].lo = lo;
    j->ch[wi].hi = hi;
    j->ch[wi].oom = oom;
}

static int exec_sorted(dd_view v, const dd_idvec* restrict hits, const dd_sort* restrict sort, uint64_t skip,
    uint64_t limit, dd_idvec* restrict out, dd_err* e)
{
    dyn_ks_buf kb;
    dd_sortrec* r;
    dd_view_rc_t vrc;
    uint32_t i, hn = hits->n;
    const uint32_t* hids = hits->ids;
    size_t rbytes;
    int kept;
    uint64_t want = limit ? skip + limit : 0;
    if (hn == 0)
        return 0;
    rbytes = (size_t)hn * sizeof *r;
    if (rbytes / sizeof *r != (size_t)hn)
        return dd_fail(e, DD_E_OOM, "out of memory");
    r = malloc(rbytes);
    if (!r)
        return dd_fail(e, DD_E_OOM, "out of memory");
    dyn_ks_init(&kb);
    if (hn >= DD_EXEC_PAR_MIN) {
        unsigned nw = dyn_par_plan(hn, DD_EXEC_PAR_UNIT, 0);
        if (nw > 1u) {
            dd_sortkey_job job;
            job.v = v;
            job.hids = hids;
            job.sort = sort;
            job.r = r;
            job.hn = hn;
            job.ch = calloc(nw, sizeof *job.ch);
            if (job.ch) {
                unsigned ran = dyn_par_run(nw, par_sortkey_worker, &job), w;
                size_t total = 0, off = 0;
                int oom = 0;
                for (w = 0u; w < ran; w++) {
                    if (job.ch[w].oom || job.ch[w].kb.n > (size_t)UINT32_MAX - total) {
                        oom = 1;
                        break;
                    }
                    total += job.ch[w].kb.n;
                }
                if (!oom && total > 0u) {
                    kb.p = malloc(total);
                    if (!kb.p)
                        oom = 1;
                    else
                        kb.cap = total;
                }
                if (!oom) {
                    for (w = 0u; w < ran; w++) {
                        uint32_t k, lo = job.ch[w].lo, hi = job.ch[w].hi;
                        size_t kn = job.ch[w].kb.n;
                        if (kn)
                            memcpy(kb.p + off, job.ch[w].kb.p, kn);
                        if (off) {
                            uint32_t add = (uint32_t)off;
                            for (k = lo; k < hi; k++)
                                r[k].off += add;
                        }
                        off += kn;
                        dyn_ks_free(&job.ch[w].kb);
                    }
                    kb.n = off;
                    free(job.ch);
                    goto have_keys;
                }
                for (w = 0u; w < ran; w++)
                    dyn_ks_free(&job.ch[w].kb);
                free(job.ch);
                free(r);
                dyn_ks_free(&kb);
                return dd_fail(e, DD_E_OOM, "out of memory building sort keys");
            }
        }
    }
    if (v.store && !v.docs && !v.snap && !v.use_rwlock && hn >= 8u)
        dd_docstore_prefetch_docs(v.store, hids, hn, 0);
    dd_view_rc_init(&vrc, v);
    for (i = 0; i < hn; i++) {
        size_t from = kb.n;
        const uint8_t* doc = dd_view_rc_get(&vrc, hids[i], NULL);
        if (doc)
            dd_sort_key(sort, doc, &kb);
        if (kb.oom || kb.n - from > UINT32_MAX || kb.n > UINT32_MAX) {
            dd_view_rc_release(&vrc);
            free(r);
            dyn_ks_free(&kb);
            return dd_fail(e, DD_E_OOM, "out of memory building sort keys");
        }
        r[i].off = (uint32_t)from;
        r[i].len = (uint32_t)(kb.n - from);
        r[i].id = hids[i];
    }
    dd_view_rc_release(&vrc);
have_keys:
    kept = dd_sort_records(r, hits->n, kb.p, want);
    if (kept < 0) {
        free(r);
        dyn_ks_free(&kb);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    for (i = (uint32_t)(skip < (uint64_t)kept ? skip : (uint64_t)kept); i < (uint32_t)kept; i++) {
        if (dd_idvec_push(out, r[i].id) < 0) {
            free(r);
            dyn_ks_free(&kb);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
    }
    free(r);
    dyn_ks_free(&kb);
    return 0;
}

static inline int dd_match_doc(const dd_filter* f, const uint8_t* doc, const uint8_t* fidx, uint16_t boff,
    void* re_op, dd_err* e, int* failed)
{
    dd_match_ctx mc;
    int m;
    dd_mc_init(&mc, e, re_op);
    mc.fidx = fidx;
    mc.bson_off = boff;
    m = dd_filter_match(f, doc, &mc);
    *failed = mc.failed;
    return m;
}

typedef struct {
    dd_idvec out;
    uint64_t ex;
    dd_err err;
    int failed;
} dd_scan_chunk;

typedef struct {
    dd_view v;
    const uint32_t* cand;
    uint32_t n;
    const dd_filter* f;
    const dd_zone_plan* zp;
    dd_scan_chunk* ch;
} dd_scan_job;

static void par_scan_worker(void* arg, unsigned wi, unsigned nw, dyn_par_t* par)
{
    dd_scan_job* j = arg;
    dd_idvec lout = { NULL, 0, 0 };
    dd_err lerr = { 0 };
    dd_view_rc_t vrc;
    uint32_t i;
    uint64_t ex = 0;
    int ch_failed = 0;
    (void)par;
    dd_view_rc_init(&vrc, j->v);
    if (!j->cand && j->zp && j->zp->n > 0u) {
        uint32_t nblocks = (j->n + DD_ZONE_SIZE - 1u) >> DD_ZONE_SHIFT;
        uint32_t b_lo = (uint32_t)(((uint64_t)nblocks * wi) / nw);
        uint32_t b_hi = (uint32_t)(((uint64_t)nblocks * (wi + 1u)) / nw);
        uint32_t b;
        for (b = b_lo; b < b_hi && !ch_failed; b++) {
            uint32_t lo = b << DD_ZONE_SHIFT;
            uint32_t hi = lo + DD_ZONE_SIZE;
            if (hi > j->n)
                hi = j->n;
            if (dd_zone_block_skip(j->zp, b))
                continue;
            if (j->zp->single_exact && !(j->zp->p[0].ent->zones[b].flags & DD_Z_OTHER)) {
                const uint8_t* tags = j->zp->p[0].ent->tag;
                for (i = lo; i < hi; i++) {
                    if (tags[i] == DD_CT_DEAD)
                        continue;
                    ex++;
                    if (dd_zone_doc_match_single(j->zp, i) && dd_idvec_push(&lout, i) < 0) {
                        dd_fail(&lerr, DD_E_OOM, "out of memory");
                        ch_failed = 1;
                        break;
                    }
                }
            } else {
                for (i = lo; i < hi; i++) {
                    const uint8_t* fidx = NULL;
                    uint16_t boff = 0u;
                    const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
                    int failed = 0, m;
                    if (!doc)
                        continue;
                    ex++;
                    m = dd_match_doc(j->f, doc, fidx, boff, NULL, &lerr, &failed);
                    if (dd_unlikely(failed)) {
                        ch_failed = 1;
                        break;
                    }
                    if (m && dd_idvec_push(&lout, i) < 0) {
                        dd_fail(&lerr, DD_E_OOM, "out of memory");
                        ch_failed = 1;
                        break;
                    }
                }
            }
        }
    } else if (!j->cand) {
        uint32_t lo = (uint32_t)(((uint64_t)j->n * wi) / nw);
        uint32_t hi = (uint32_t)(((uint64_t)j->n * (wi + 1u)) / nw);
        for (i = lo; i < hi; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
            int failed = 0, m;
            if (!doc)
                continue;
            ex++;
            m = dd_match_doc(j->f, doc, fidx, boff, NULL, &lerr, &failed);
            if (dd_unlikely(failed)) {
                ch_failed = 1;
                break;
            }
            if (m && dd_idvec_push(&lout, i) < 0) {
                dd_fail(&lerr, DD_E_OOM, "out of memory");
                ch_failed = 1;
                break;
            }
        }
    } else {
        uint32_t lo = (uint32_t)(((uint64_t)j->n * wi) / nw);
        uint32_t hi = (uint32_t)(((uint64_t)j->n * (wi + 1u)) / nw);
        for (i = lo; i < hi; i++) {
            uint32_t id = j->cand[i];
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc;
            int failed = 0, m;
            if (id >= j->v.ndocs || !(doc = dd_view_rc_get_fidx(&vrc, id, NULL, &fidx, &boff)))
                continue;
            ex++;
            m = dd_match_doc(j->f, doc, fidx, boff, NULL, &lerr, &failed);
            if (dd_unlikely(failed)) {
                ch_failed = 1;
                break;
            }
            if (m && dd_idvec_push(&lout, id) < 0) {
                dd_fail(&lerr, DD_E_OOM, "out of memory");
                ch_failed = 1;
                break;
            }
        }
    }
    dd_view_rc_release(&vrc);
    j->ch[wi].out = lout;
    j->ch[wi].ex = ex;
    j->ch[wi].err = lerr;
    j->ch[wi].failed = ch_failed;
}

static int par_scan_range(dd_view v, const uint32_t* cand, uint32_t n,
    const dd_filter* f, const dd_zone_plan* zp, dd_idvec* out, uint64_t* examined, dd_err* e)
{
    unsigned nw, ran, w;
    dd_scan_job job;
    uint32_t total = 0;
    uint64_t ex = 0;
    int failed = 0;
    if (n < DD_EXEC_PAR_MIN || !f || f->has_regex)
        return 1;
    nw = dyn_par_plan(n, DD_EXEC_PAR_UNIT, 0);
    if (nw <= 1u)
        return 1;
    job.v = v;
    job.cand = cand;
    job.n = n;
    job.f = f;
    job.zp = zp;
    job.ch = calloc(nw, sizeof *job.ch);
    if (!job.ch)
        return 1;
    ran = dyn_par_run(nw, par_scan_worker, &job);
    for (w = 0u; w < ran; w++) {
        ex += job.ch[w].ex;
        if (job.ch[w].failed) {
            if (job.ch[w].err.code) {
                if (e)
                    *e = job.ch[w].err;
            } else {
                dd_fail(e, DD_E_OOM, "out of memory");
            }
            failed = 1;
            break;
        }
        if (job.ch[w].out.n > UINT32_MAX - total) {
            dd_fail(e, DD_E_OOM, "out of memory");
            failed = 1;
            break;
        }
        total += job.ch[w].out.n;
    }
    if (!failed && total > 0u) {
        if (total > out->cap - out->n) {
            uint32_t need = out->n + total;
            size_t nbytes;
            if (need < out->n || DYN_CKD_MUL(&nbytes, (size_t)need, sizeof *out->ids)) {
                dd_fail(e, DD_E_OOM, "out of memory");
                failed = 1;
            } else {
                uint32_t* np = realloc(out->ids, nbytes);
                if (!np) {
                    dd_fail(e, DD_E_OOM, "out of memory");
                    failed = 1;
                } else {
                    out->ids = np;
                    out->cap = need;
                }
            }
        }
    }
    if (!failed && total > 0u && out->ids) {
        for (w = 0u; w < ran; w++) {
            if (job.ch[w].out.n) {
                memcpy(out->ids + out->n, job.ch[w].out.ids, (size_t)job.ch[w].out.n * sizeof *out->ids);
                out->n += job.ch[w].out.n;
            }
            dd_idvec_free(&job.ch[w].out);
        }
    } else {
        for (w = 0u; w < ran; w++)
            dd_idvec_free(&job.ch[w].out);
    }
    free(job.ch);
    *examined = ex;
    return failed ? -1 : 0;
}

static int scan_all_nosort(dd_view v, const dd_filter* f,
    const dd_zone_plan* zp, uint64_t skip, uint64_t limit, dd_idvec* out, uint64_t* examined, dd_err* e)
{
    uint64_t ex = 0, seen = 0;
    uint32_t i, ndocs = v.ndocs;
    dd_view_rc_t vrc;
    if (f) {
        void* re_op = f->re_opaque;
        if (skip == 0 && limit == 0) {
            int prc = par_scan_range(v, NULL, ndocs, f, zp, out, examined, e);
            if (prc <= 0)
                return prc;
        }
        dd_view_rc_init(&vrc, v);
        if (zp && zp->n > 0u) {
            uint32_t nblocks = (ndocs + DD_ZONE_SIZE - 1u) >> DD_ZONE_SHIFT, b;
            for (b = 0u; b < nblocks; b++) {
                uint32_t lo = b << DD_ZONE_SHIFT;
                uint32_t hi = lo + DD_ZONE_SIZE;
                if (hi > ndocs)
                    hi = ndocs;
                if (dd_zone_block_skip(zp, b))
                    continue;
                if (zp->single_exact && !(zp->p[0].ent->zones[b].flags & DD_Z_OTHER)) {
                    const uint8_t* tags = zp->p[0].ent->tag;
                    for (i = lo; i < hi; i++) {
                        if (tags[i] == DD_CT_DEAD)
                            continue;
                        ex++;
                        if (!dd_zone_doc_match_single(zp, i) || seen++ < skip)
                            continue;
                        if (dd_idvec_push(out, i) < 0) {
                            dd_view_rc_release(&vrc);
                            *examined = ex;
                            return dd_fail(e, DD_E_OOM, "out of memory");
                        }
                        if (limit && out->n >= limit) {
                            dd_view_rc_release(&vrc);
                            *examined = ex;
                            return 0;
                        }
                    }
                } else {
                    for (i = lo; i < hi; i++) {
                        const uint8_t* fidx = NULL;
                        uint16_t boff = 0u;
                        const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
                        int failed = 0, m;
                        if (!doc)
                            continue;
                        ex++;
                        m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
                        if (dd_unlikely(failed)) {
                            dd_view_rc_release(&vrc);
                            *examined = ex;
                            return -1;
                        }
                        if (!m || seen++ < skip)
                            continue;
                        if (dd_idvec_push(out, i) < 0) {
                            dd_view_rc_release(&vrc);
                            *examined = ex;
                            return dd_fail(e, DD_E_OOM, "out of memory");
                        }
                        if (limit && out->n >= limit) {
                            dd_view_rc_release(&vrc);
                            *examined = ex;
                            return 0;
                        }
                    }
                }
            }
            dd_view_rc_release(&vrc);
            *examined = ex;
            return 0;
        }
        for (i = 0; i < ndocs; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
            int failed = 0, m;
            if (!doc)
                continue;
            ex++;
            m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
            if (dd_unlikely(failed)) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return -1;
            }
            if (!m || seen++ < skip)
                continue;
            if (dd_idvec_push(out, i) < 0) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            if (limit && out->n >= limit)
                break;
        }
        dd_view_rc_release(&vrc);
    } else {
        dd_view_rc_init(&vrc, v);
        for (i = 0; i < ndocs; i++) {
            if (!dd_view_rc_is_live(&vrc, i))
                continue;
            ex++;
            if (seen++ < skip)
                continue;
            if (dd_idvec_push(out, i) < 0) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            if (limit && out->n >= limit)
                break;
        }
        dd_view_rc_release(&vrc);
    }
    *examined = ex;
    return 0;
}

static int scan_cand_nosort(dd_view v, const uint32_t* cand, uint32_t ncand,
    const dd_filter* f, uint64_t skip, uint64_t limit, dd_idvec* out, uint64_t* examined, dd_err* e)
{
    uint64_t ex = 0, seen = 0;
    uint32_t i, ndocs = v.ndocs;
    dd_view_rc_t vrc;
    if (f) {
        void* re_op = f->re_opaque;
        if (v.store && !v.docs && !v.snap && !v.use_rwlock && ncand >= 8u)
            dd_docstore_prefetch_docs(v.store, cand, ncand, 0);
        if (skip == 0 && limit == 0) {
            int prc = par_scan_range(v, cand, ncand, f, NULL, out, examined, e);
            if (prc <= 0)
                return prc;
        }
        dd_view_rc_init(&vrc, v);
        for (i = 0; i < ncand; i++) {
            uint32_t id = cand[i];
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc;
            int failed = 0, m;
            if (id >= ndocs || !(doc = dd_view_rc_get_fidx(&vrc, id, NULL, &fidx, &boff)))
                continue;
            ex++;
            m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
            if (dd_unlikely(failed)) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return -1;
            }
            if (!m || seen++ < skip)
                continue;
            if (dd_idvec_push(out, id) < 0) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            if (limit && out->n >= limit)
                break;
        }
        dd_view_rc_release(&vrc);
    } else {
        dd_view_rc_init(&vrc, v);
        for (i = 0; i < ncand; i++) {
            uint32_t id = cand[i];
            if (id >= ndocs || !dd_view_rc_is_live(&vrc, id))
                continue;
            ex++;
            if (seen++ < skip)
                continue;
            if (dd_idvec_push(out, id) < 0) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            if (limit && out->n >= limit)
                break;
        }
        dd_view_rc_release(&vrc);
    }
    *examined = ex;
    return 0;
}

static int scan_for_sort(dd_view v, const uint32_t* cand, uint32_t ncand,
    int all, const dd_filter* f, const dd_zone_plan* zp, dd_idvec* hits, uint64_t* examined, dd_err* e)
{
    uint32_t ndocs = v.ndocs;
    uint32_t n = all ? ndocs : ncand, i;
    uint64_t ex = 0;
    dd_view_rc_t vrc;
    if (!f && n > 0) {
        size_t bytes = (size_t)n * sizeof *hits->ids;
        if (bytes / sizeof *hits->ids != (size_t)n)
            return dd_fail(e, DD_E_OOM, "out of memory");
        hits->ids = malloc(bytes);
        if (!hits->ids)
            return dd_fail(e, DD_E_OOM, "out of memory");
        hits->cap = n;
    }
    if (all) {
        if (f) {
            void* re_op = f->re_opaque;
            int prc = par_scan_range(v, NULL, ndocs, f, zp, hits, examined, e);
            if (prc <= 0)
                return prc;
            dd_view_rc_init(&vrc, v);
            if (zp && zp->n > 0u) {
                uint32_t nblocks = (ndocs + DD_ZONE_SIZE - 1u) >> DD_ZONE_SHIFT, b;
                for (b = 0u; b < nblocks; b++) {
                    uint32_t lo = b << DD_ZONE_SHIFT;
                    uint32_t hi = lo + DD_ZONE_SIZE;
                    if (hi > ndocs)
                        hi = ndocs;
                    if (dd_zone_block_skip(zp, b))
                        continue;
                    if (zp->single_exact && !(zp->p[0].ent->zones[b].flags & DD_Z_OTHER)) {
                        const uint8_t* tags = zp->p[0].ent->tag;
                        for (i = lo; i < hi; i++) {
                            if (tags[i] == DD_CT_DEAD)
                                continue;
                            ex++;
                            if (dd_zone_doc_match_single(zp, i) && dd_idvec_push(hits, i) < 0) {
                                dd_view_rc_release(&vrc);
                                *examined = ex;
                                return dd_fail(e, DD_E_OOM, "out of memory");
                            }
                        }
                    } else {
                        for (i = lo; i < hi; i++) {
                            const uint8_t* fidx = NULL;
                            uint16_t boff = 0u;
                            const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
                            int failed = 0, m;
                            if (!doc)
                                continue;
                            ex++;
                            m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
                            if (dd_unlikely(failed)) {
                                dd_view_rc_release(&vrc);
                                *examined = ex;
                                return -1;
                            }
                            if (m && dd_idvec_push(hits, i) < 0) {
                                dd_view_rc_release(&vrc);
                                *examined = ex;
                                return dd_fail(e, DD_E_OOM, "out of memory");
                            }
                        }
                    }
                }
                dd_view_rc_release(&vrc);
                *examined = ex;
                return 0;
            }
            for (i = 0; i < ndocs; i++) {
                const uint8_t* fidx = NULL;
                uint16_t boff = 0u;
                const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
                int failed = 0, m;
                if (!doc)
                    continue;
                ex++;
                m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
                if (dd_unlikely(failed)) {
                    dd_view_rc_release(&vrc);
                    *examined = ex;
                    return -1;
                }
                if (m && dd_idvec_push(hits, i) < 0) {
                    dd_view_rc_release(&vrc);
                    *examined = ex;
                    return dd_fail(e, DD_E_OOM, "out of memory");
                }
            }
            dd_view_rc_release(&vrc);
        } else {
            dd_view_rc_init(&vrc, v);
            for (i = 0; i < ndocs; i++) {
                if (!dd_view_rc_is_live(&vrc, i))
                    continue;
                ex++;
                hits->ids[hits->n++] = i;
            }
            dd_view_rc_release(&vrc);
        }
    } else if (f) {
        void* re_op = f->re_opaque;
        if (v.store && !v.docs && !v.snap && !v.use_rwlock && ncand >= 8u)
            dd_docstore_prefetch_docs(v.store, cand, ncand, 0);
        int prc = par_scan_range(v, cand, ncand, f, NULL, hits, examined, e);
        if (prc <= 0)
            return prc;
        dd_view_rc_init(&vrc, v);
        for (i = 0; i < ncand; i++) {
            uint32_t id = cand[i];
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc;
            int failed = 0, m;
            if (id >= ndocs || !(doc = dd_view_rc_get_fidx(&vrc, id, NULL, &fidx, &boff)))
                continue;
            ex++;
            m = dd_match_doc(f, doc, fidx, boff, re_op, e, &failed);
            if (dd_unlikely(failed)) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return -1;
            }
            if (m && dd_idvec_push(hits, id) < 0) {
                dd_view_rc_release(&vrc);
                *examined = ex;
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
        }
        dd_view_rc_release(&vrc);
    } else {
        dd_view_rc_init(&vrc, v);
        for (i = 0; i < ncand; i++) {
            uint32_t id = cand[i];
            if (id >= ndocs || !dd_view_rc_is_live(&vrc, id))
                continue;
            ex++;
            hits->ids[hits->n++] = id;
        }
        dd_view_rc_release(&vrc);
    }
    *examined = ex;
    return 0;
}

int dd_exec_find(dd_view v, const uint32_t* cand, uint32_t ncand, int all, const dd_filter* f, const dd_sort* sort,
    uint64_t skip, uint64_t limit, dd_idvec* out, dd_stats* st, dd_err* e)
{
    dd_idvec hits = { NULL, 0, 0 };
    const dd_filter* flt = (f && !f->empty) ? f : NULL;
    dd_zone_plan zp;
    uint64_t examined = 0;
    int rc;
    memset(&zp, 0, sizeof zp);
    if (all && flt && v.col_cache && v.ndocs >= DD_COL_MIN_DOCS && (sort || limit == 0 || limit > 16))
        dd_zone_plan_init(&zp, v.col_cache, v, flt);
    if (sort && sort->n > 0) {
        rc = scan_for_sort(v, cand, ncand, all, flt, zp.n ? &zp : NULL, &hits, &examined, e);
        if (rc == 0)
            rc = exec_sorted(v, &hits, sort, skip, limit, out, e);
        dd_idvec_free(&hits);
    } else if (all) {
        rc = scan_all_nosort(v, flt, zp.n ? &zp : NULL, skip, limit, out, &examined, e);
    } else {
        rc = scan_cand_nosort(v, cand, ncand, flt, skip, limit, out, &examined, e);
    }
    if (zp.n)
        dd_zone_plan_free(&zp);
    if (st) {
        st->docs_examined += examined;
        st->n_returned = out->n;
    }
    return rc;
}
