#include "kv-int.h"
#include "kv-compact.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const kv_cinput_t* tabs;
    uint32_t n, at;
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
} kv_csrc_t;

typedef struct {
    const kv_merge_ctx_t* mc;
    kv_merge_out_t* out;
    kv_sstw_t* w;
    uint64_t sst_num;
    kv_vslabw_t* vw;
    uint64_t vslab_num;
    uint64_t vslab_live_bytes;
    uint32_t vslab_live_count;
    uint8_t* key;
    uint16_t lo, hi;
    uint8_t* vscratch;
    size_t vscap;
} kv_cout_t;

static uint64_t kv_level_bytes(const kv_list_t* l)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < l->n; i++)
        sum += l->tab[i].bytes;
    return sum;
}

static void kv_overlap(const kv_list_t* l, const uint8_t* lo, size_t nlo, const uint8_t* hi, size_t nhi, kv_plan_t* p)
{
    uint32_t i = kv_ver_lower(l, lo, nlo);
    p->down = i;
    while (i < l->n && kv_cmp(l->tab[i].key, l->tab[i].lo, hi, nhi) <= 0)
        i++;
    p->ndown = i - p->down;
}

static void kv_plan_l0(const kv_ver_t* v, kv_plan_t* p)
{
    const kv_list_t* l = &v->lvl[0];
    const kv_tab_t *lo = &l->tab[0], *hi = &l->tab[0];
    for (uint32_t i = 1; i < l->n; i++) {
        const kv_tab_t* t = &l->tab[i];
        if (kv_cmp(t->key, t->lo, lo->key, lo->lo) < 0)
            lo = t;
        if (kv_cmp(t->key + t->lo, t->hi, hi->key + hi->lo, hi->hi) > 0)
            hi = t;
    }
    p->level = 0;
    p->up = 0;
    p->nup = l->n;
    kv_overlap(&v->lvl[1], lo->key, lo->lo, hi->key + hi->lo, hi->hi, p);
    p->move = 0;
    p->force_all = 0;
}

int kv_pick(const kv_ver_t* v, const kv_limits_t* lim, int urgent, uint32_t* turn, kv_plan_t* out)
{
    uint32_t most = urgent ? lim->l0_stop : lim->l0_trigger;
    uint64_t target = lim->level_bytes;
    double best = 0;
    uint32_t level = 0;
    int found = 0;
    const kv_tab_t* t;
    memset(out, 0, sizeof *out);
    if (v->lvl[0].n && v->lvl[0].n >= most) {
        best = (double)v->lvl[0].n / (double)lim->l0_trigger;
        found = 1;
    }
    for (uint32_t l = 1; l + 1 < KV_LEVELS; l++) {
        uint64_t bytes = kv_level_bytes(&v->lvl[l]);
        uint64_t over = urgent && target <= UINT64_MAX / 2 ? target * 2 : target;
        double score = (double)bytes / (double)target;
        if (bytes > over && (!found || score > best)) {
            best = score;
            level = l;
            found = 1;
        }
        target = target > UINT64_MAX / lim->level_mult ? UINT64_MAX : target * lim->level_mult;
    }
    if (!found)
        return 0;
    if (!level) {
        kv_plan_l0(v, out);
        return 1;
    }
    out->level = level;
    out->up = turn[level]++ % v->lvl[level].n;
    out->nup = 1;
    t = &v->lvl[level].tab[out->up];
    kv_overlap(&v->lvl[level + 1], t->key, t->lo, t->key + t->lo, t->hi, out);
    out->move = !out->ndown;
    return 1;
}

static int kv_vdelta_add(kv_merge_out_t* out, uint64_t slab_num, uint64_t dead_bytes, uint32_t dead_count)
{
    for (uint32_t i = 0; i < out->nvdeltas; i++) {
        if (out->vdeltas[i].slab_num == slab_num) {
            out->vdeltas[i].dead_bytes += dead_bytes;
            out->vdeltas[i].dead_count += dead_count;
            return KV_OK;
        }
    }
    if (out->nvdeltas == out->cap_vdeltas) {
        uint32_t nc = out->cap_vdeltas ? out->cap_vdeltas * 2u : 8u;
        kv_vdelta_t* p = (kv_vdelta_t*)realloc(out->vdeltas, (size_t)nc * sizeof *p);
        if (!p)
            return KV_ENOMEM;
        out->vdeltas = p;
        out->cap_vdeltas = nc;
    }
    out->vdeltas[out->nvdeltas].slab_num = slab_num;
    out->vdeltas[out->nvdeltas].dead_bytes = dead_bytes;
    out->vdeltas[out->nvdeltas].dead_count = dead_count;
    out->nvdeltas++;
    return KV_OK;
}

static const kv_vslab_ent_t* kv_mc_find_vslab(const kv_merge_ctx_t* mc, uint64_t num)
{
    uint32_t lo = 0, hi = mc->nvslabs;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (mc->vslabs[mid].num < num)
            lo = mid + 1u;
        else if (mc->vslabs[mid].num > num)
            hi = mid;
        else
            return &mc->vslabs[mid];
    }
    return NULL;
}

static int kv_csrc_next(kv_csrc_t* s)
{
    for (;;) {
        int rc;
        if (!s->it) {
            if (s->at >= s->n || !s->tabs)
                return KV_OK;
            kv_sst_advise(s->tabs[s->at].t, 1);
            rc = kv_sst_iter_new(s->tabs[s->at].t, &s->it);
            if (rc != KV_OK)
                return rc;
        }
        rc = kv_sst_iter_next(s->it, &s->op, &s->seq);
        if (rc == KV_OK)
            return KV_OK;
        kv_sst_iter_free(s->it);
        s->it = NULL;
        s->at++;
        if (rc != KV_NOTFOUND)
            return rc;
    }
}

static kv_csrc_t* kv_csrc_min(kv_csrc_t* src, uint32_t n)
{
    kv_csrc_t* best = NULL;
    for (uint32_t i = 0; i < n; i++) {
        kv_csrc_t* s = &src[i];
        int c;
        if (!s->it)
            continue;
        c = best ? kv_cmp(s->op.key, s->op.klen, best->op.key, best->op.klen) : -1;
        if (c < 0 || (!c && s->seq > best->seq))
            best = s;
    }
    return best;
}

static int kv_cout_finish_vslab(kv_cout_t* o)
{
    kv_vslab_info_t vi;
    kv_vslab_ent_t ent;
    char* path;
    int rc;
    if (!o->vw)
        return KV_OK;
    rc = kv_vslabw_finish(o->vw, &vi);
    o->vw = NULL;
    if (rc != KV_OK)
        return rc;
    path = kv_path(o->mc->dir, o->vslab_num, ".val");
    if (!path)
        return KV_ENOMEM;
    memset(&ent, 0, sizeof ent);
    rc = kv_vslab_open(o->mc->env, path, o->vslab_num, &ent.vs);
    free(path);
    if (rc != KV_OK)
        return rc;
    ent.num = o->vslab_num;
    ent.file_bytes = vi.file_bytes;
    ent.total_bytes = vi.total_bytes;
    ent.live_bytes = o->vslab_live_bytes;
    ent.total_count = vi.total_count;
    ent.live_count = o->vslab_live_count;
    ent.synced = 0;
    ent.gc_mark = 0;
    if (o->out->nout_vslabs == o->out->cap_out_vslabs) {
        uint32_t nc = o->out->cap_out_vslabs ? o->out->cap_out_vslabs * 2u : 4u;
        kv_vslab_ent_t* p = (kv_vslab_ent_t*)realloc(o->out->out_vslabs, (size_t)nc * sizeof *p);
        if (!p) {
            kv_vslab_close(ent.vs);
            return KV_ENOMEM;
        }
        o->out->out_vslabs = p;
        o->out->cap_out_vslabs = nc;
    }
    o->out->out_vslabs[o->out->nout_vslabs++] = ent;
    o->out->written_vslab += vi.file_bytes;
    o->vslab_num = 0;
    o->vslab_live_bytes = 0;
    o->vslab_live_count = 0;
    return KV_OK;
}

static int kv_cout_write_vblob(kv_cout_t* o, const uint8_t* val, size_t vlen, kv_vref_t* out_ref)
{
    uint64_t slab_limit = o->mc->table_bytes >= (16u << 20) ? o->mc->table_bytes : (16u << 20);
    int rc;
    if (o->vw && (kv_vslabw_size(o->vw) >= slab_limit || kv_vslabw_size(o->vw) + vlen + 16u > (uint64_t)(UINT32_MAX - 256u))) {
        rc = kv_cout_finish_vslab(o);
        if (rc != KV_OK)
            return rc;
    }
    if (!o->vw) {
        uint64_t num = o->mc->alloc_num(o->mc->alloc_ud);
        char* path = kv_path(o->mc->dir, num, ".val");
        if (!path)
            return KV_ENOMEM;
        rc = kv_vslabw_open(o->mc->env, path, num, o->mc->part_size, &o->vw);
        free(path);
        if (rc != KV_OK)
            return rc;
        o->vslab_num = num;
        o->vslab_live_bytes = 0;
        o->vslab_live_count = 0;
    }
    rc = kv_vslabw_add(o->vw, val, vlen, out_ref);
    if (rc == KV_OK) {
        o->vslab_live_bytes += vlen;
        o->vslab_live_count++;
    }
    return rc;
}

static int kv_cout_close_sst(kv_cout_t* o)
{
    kv_sst_info_t info;
    kv_tab_t t;
    char* path;
    size_t ktot;
    int rc;
    if (!o->w)
        return KV_OK;
    rc = kv_sstw_done(o->w, &info);
    o->w = NULL;
    if (rc != KV_OK)
        return rc;
    path = kv_path(o->mc->dir, o->sst_num, ".sst");
    if (!path)
        return KV_ENOMEM;
    memset(&t, 0, sizeof t);
    rc = kv_sst_open(o->mc->env, path, &t.t);
    free(path);
    if (rc != KV_OK)
        return rc;
    ktot = (size_t)o->lo + (size_t)o->hi;
    t.key = (uint8_t*)malloc(ktot + 1u);
    if (!t.key) {
        kv_sst_close(t.t);
        return KV_ENOMEM;
    }
    if (ktot)
        memcpy(t.key, o->key, ktot);
    t.key[ktot] = 0;
    t.num = o->sst_num;
    t.level = o->mc->out_level;
    t.entries = info.entries;
    t.bytes = info.bytes;
    t.max_seq = info.max_seq;
    t.lo = o->lo;
    t.hi = o->hi;
    t.synced = 0;
    if (o->out->nout_tabs == o->out->cap_out_tabs) {
        uint32_t nc = o->out->cap_out_tabs ? o->out->cap_out_tabs * 2u : 8u;
        kv_tab_t* p = (kv_tab_t*)realloc(o->out->out_tabs, (size_t)nc * sizeof *p);
        if (!p) {
            kv_sst_close(t.t);
            free(t.key);
            return KV_ENOMEM;
        }
        o->out->out_tabs = p;
        o->out->cap_out_tabs = nc;
    }
    o->out->out_tabs[o->out->nout_tabs++] = t;
    o->out->written_sst += info.bytes;
    o->sst_num = 0;
    return KV_OK;
}

static int kv_cout_add(kv_cout_t* o, const kv_op_t* op, uint64_t seq)
{
    kv_op_t emit = *op;
    uint8_t vref_buf[KV_VREF_SIZE];
    int rc;
    if (op->type == KV_OP_VREF) {
        kv_vref_t old_r;
        const kv_vslab_ent_t* ve;
        if (op->vlen != KV_VREF_SIZE)
            return KV_ECORRUPT;
        kv_vref_decode(op->val, &old_r);
        ve = kv_mc_find_vslab(o->mc, old_r.slab_num);
        if (!ve || !ve->vs)
            return KV_ECORRUPT;
        if (ve->gc_mark || (o->mc->gc_all_vslabs && ve->live_bytes < ve->total_bytes)) {
            const uint8_t* vptr = NULL;
            kv_vref_t new_r;
            rc = kv_vslab_get(ve->vs, &old_r, &o->vscratch, &o->vscap, &vptr);
            if (rc != KV_OK)
                return rc;
            rc = kv_cout_write_vblob(o, vptr, old_r.len, &new_r);
            if (rc != KV_OK)
                return rc;
            rc = kv_vdelta_add(o->out, old_r.slab_num, old_r.len, 1u);
            if (rc != KV_OK)
                return rc;
            kv_vref_encode(vref_buf, &new_r);
            emit.type = KV_OP_VREF;
            emit.val = vref_buf;
            emit.vlen = KV_VREF_SIZE;
        }
    }
    if (!o->w) {
        uint64_t num = o->mc->alloc_num(o->mc->alloc_ud);
        char* path = kv_path(o->mc->dir, num, ".sst");
        if (!path)
            return KV_ENOMEM;
        rc = kv_sstw_open(o->mc->env, path, o->mc->sst, &o->w);
        free(path);
        if (rc != KV_OK)
            return rc;
        o->sst_num = num;
        o->lo = (uint16_t)emit.klen;
        if (emit.klen)
            memcpy(o->key, emit.key, emit.klen);
    }
    o->hi = (uint16_t)emit.klen;
    if (emit.klen)
        memcpy(o->key + o->lo, emit.key, emit.klen);
    return kv_sstw_add(o->w, &emit, seq);
}

static int kv_drop_vref_if_needed(kv_merge_out_t* out, const kv_op_t* op)
{
    if (op->type == KV_OP_VREF && op->vlen == KV_VREF_SIZE) {
        kv_vref_t r;
        kv_vref_decode(op->val, &r);
        return kv_vdelta_add(out, r.slab_num, r.len, 1u);
    }
    return KV_OK;
}

int kv_merge_exec(const kv_merge_ctx_t* mc, kv_merge_out_t* out)
{
    int l0_up = mc->nup > 0 && mc->up_tabs[0].level == 0;
    uint32_t nup_src = l0_up ? mc->nup : (mc->nup ? 1u : 0u);
    uint32_t nsrc = nup_src + (mc->ndown ? 1u : 0u);
    kv_csrc_t* src;
    uint8_t* keys;
    uint8_t* last;
    kv_cout_t o;
    size_t klen = 0;
    int have = 0, seen_le = 0, rc = KV_OK;
    memset(out, 0, sizeof *out);
    if (!nsrc)
        return KV_OK;
    src = (kv_csrc_t*)calloc(nsrc, sizeof *src);
    keys = (uint8_t*)malloc((size_t)KV_KEY_MAX * 3u + 3u);
    memset(&o, 0, sizeof o);
    o.mc = mc;
    o.out = out;
    o.key = keys;
    if (!src || !keys) {
        free(src);
        free(keys);
        return KV_ENOMEM;
    }
    last = keys + (size_t)KV_KEY_MAX * 2u + 2u;
    if (l0_up) {
        for (uint32_t i = 0; i < mc->nup; i++) {
            src[i].tabs = &mc->up_tabs[i];
            src[i].n = 1u;
        }
    } else if (mc->nup) {
        src[0].tabs = mc->up_tabs;
        src[0].n = mc->nup;
    }
    if (mc->ndown) {
        src[nup_src].tabs = mc->down_tabs;
        src[nup_src].n = mc->ndown;
    }
    for (uint32_t i = 0; rc == KV_OK && i < nsrc; i++)
        rc = kv_csrc_next(&src[i]);
    while (rc == KV_OK) {
        kv_csrc_t* s = kv_csrc_min(src, nsrc);
        if (!s)
            break;
        if (!have || kv_cmp(s->op.key, s->op.klen, last, klen) != 0) {
            if (o.w && kv_sstw_size(o.w) >= mc->table_bytes)
                rc = kv_cout_close_sst(&o);
            have = 1;
            seen_le = 0;
            klen = s->op.klen;
            if (klen)
                memcpy(last, s->op.key, klen);
        }
        if (rc == KV_OK) {
            if (seen_le) {
                rc = kv_drop_vref_if_needed(out, &s->op);
            } else {
                int le = s->seq <= mc->min_snap;
                int drop = 0;
                if (le) {
                    seen_le = 1;
                    if (mc->nrtombs) {
                        uint64_t rt_seq = kv_ver_rtomb_max_seq(mc->rtombs, mc->nrtombs, last, klen, mc->min_snap);
                        if (rt_seq > s->seq)
                            drop = 1;
                    }
                    if (!drop && s->op.type == KV_OP_DEL && mc->drop_bottom)
                        drop = 1;
                }
                if (drop)
                    rc = kv_drop_vref_if_needed(out, &s->op);
                else
                    rc = kv_cout_add(&o, &s->op, s->seq);
            }
        }
        if (rc == KV_OK)
            rc = kv_csrc_next(s);
    }
    if (rc == KV_OK)
        rc = kv_cout_finish_vslab(&o);
    if (rc == KV_OK && o.w)
        rc = kv_cout_close_sst(&o);
    if (o.w)
        kv_sstw_abort(o.w);
    if (o.vw)
        kv_vslabw_abort(o.vw);
    for (uint32_t i = 0; i < nsrc; i++)
        kv_sst_iter_free(src[i].it);
    free(o.vscratch);
    free(src);
    free(keys);
    if (rc != KV_OK) {
        // Clean up any partial outputs already finished before error
        for (uint32_t i = 0; i < out->nout_tabs; i++) {
            char* p = kv_path(mc->dir, out->out_tabs[i].num, ".sst");
            kv_sst_close(out->out_tabs[i].t);
            free(out->out_tabs[i].key);
            if (p) {
                (void)mc->env->remove(mc->env->ud, p);
                free(p);
            }
        }
        for (uint32_t i = 0; i < out->nout_vslabs; i++) {
            char* p = kv_path(mc->dir, out->out_vslabs[i].num, ".val");
            kv_vslab_close(out->out_vslabs[i].vs);
            if (p) {
                (void)mc->env->remove(mc->env->ud, p);
                free(p);
            }
        }
        free(out->out_tabs);
        free(out->out_vslabs);
        free(out->vdeltas);
        memset(out, 0, sizeof *out);
    }
    return rc;
}

void kv_merge_out_free(kv_merge_out_t* out, int close_handles)
{
    if (!out)
        return;
    if (close_handles) {
        for (uint32_t i = 0; i < out->nout_tabs; i++) {
            kv_sst_close(out->out_tabs[i].t);
            free(out->out_tabs[i].key);
        }
        for (uint32_t i = 0; i < out->nout_vslabs; i++)
            kv_vslab_close(out->out_vslabs[i].vs);
    }
    free(out->out_tabs);
    free(out->out_vslabs);
    free(out->vdeltas);
    memset(out, 0, sizeof *out);
}

void kv_merge_ctx_free(kv_merge_ctx_t* mc)
{
    if (!mc)
        return;
    for (uint32_t i = 0; i < mc->nup; i++)
        kv_sst_close(mc->up_tabs[i].t);
    for (uint32_t i = 0; i < mc->ndown; i++)
        kv_sst_close(mc->down_tabs[i].t);
    for (uint32_t i = 0; i < mc->nvslabs; i++)
        kv_vslab_close(mc->vslabs[i].vs);
    free(mc->up_tabs);
    free(mc->down_tabs);
    free(mc->vslabs);
    kv_rtombs_free(mc->rtombs, mc->nrtombs);
    memset(mc, 0, sizeof *mc);
}
