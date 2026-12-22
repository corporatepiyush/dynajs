#include "kv-int.h"
#include "kv-compact.h"
#include "kv-man.h"
#include "kv-store.h"
#include "../dyn-pool.h"

#include <errno.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define KV_FLUSH_DEFAULT ((size_t)8 << 20)
#define KV_DEFAULT_MAX_RESIDENT ((uint64_t)256u << 20)

struct kv_snap {
    uint64_t seq;
};

typedef struct {
    uint64_t seq;
    uint32_t refs;
} kv_snap_slot_t;

typedef struct {
    const kv_mem_t* mem;
    uint64_t sst_num;
    kv_tab_t out_tab;
    int has_tab;
    kv_vslab_ent_t* out_vslabs;
    uint32_t nout_vslabs, cap_out_vslabs;
    uint64_t written_sst, written_vslab;
    int rc;
} kv_flush_job_t;

typedef struct {
    int is_move;
    uint64_t move_num;
    uint8_t move_dst_level;
    uint64_t* in_nums;
    uint32_t nin_nums;
    kv_merge_ctx_t ctx;
    kv_merge_out_t out;
    int rc;
} kv_compact_job_t;

typedef struct {
    uint64_t num;
    int is_vslab;
} kv_retired_t;

struct kv_store {
    const kv_env_t* env;
    char* dir;
    int is_disk;
    int read_only;
    int dirty_since_persist;
    int prev_slot_files_intact;
    kv_man_t man;
    kv_ver_t ver;
    kv_mem_t *mem, *imm;
    uint64_t last_seq;
    _Atomic uint64_t next_num_atomic;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint32_t vsep_threshold;
    uint64_t max_resident_bytes;
    int preload;
    int background;
    dyn_pool_t* pool;
    dyn_pool_chan_t *flush_chan, *compact_chan;
    kv_sst_opts_t sst;
    kv_limits_t lim;
    size_t flush_bytes;
    uint32_t turn[KV_LEVELS];
    uint64_t flushes, compactions, moves, stalls;
    uint64_t flush_written, compact_written, vslab_gc_written, persist_count;
    kv_snap_slot_t* snap_tab;
    uint32_t snap_head, snap_tail, snap_cap;
    uint64_t nsnaps;
    kv_retired_t* retired;
    uint32_t nretired, cap_retired;
    int flush_busy, compact_busy, want_compact;
    _Atomic int failed;
    void (*unlock_w)(void*);
    void (*lock_w)(void*);
    void* lock_ud;
    uint8_t* get_scratch;
    size_t get_scratch_cap;
    kv_flush_job_t fjob;
    kv_compact_job_t cjob;
};

static inline void kv_unlock_w(kv_store_t* s)
{
    if (s->unlock_w)
        s->unlock_w(s->lock_ud);
}

static inline void kv_lock_w(kv_store_t* s)
{
    if (s->lock_w)
        s->lock_w(s->lock_ud);
}

void kv_store_set_lock_hooks(kv_store_t* s, void (*unlock_w)(void*), void (*lock_w)(void*), void* ud)
{
    if (!s)
        return;
    s->unlock_w = unlock_w;
    s->lock_w = lock_w;
    s->lock_ud = ud;
}

static uint64_t kv_alloc_num_cb(void* ud)
{
    kv_store_t* s = (kv_store_t*)ud;
    return atomic_fetch_add_explicit(&s->next_num_atomic, 1u, memory_order_relaxed);
}

static uint64_t kv_min_snap(const kv_store_t* s)
{
    return s->snap_head < s->snap_tail ? s->snap_tab[s->snap_head].seq : UINT64_MAX;
}

static void kv_remove_num(const kv_store_t* s, uint64_t num, const char* ext)
{
    char* path = kv_path(s->dir, num, ext);
    if (!path)
        return;
    (void)s->env->remove(s->env->ud, path);
    free(path);
}

static void kv_retire_add(kv_store_t* s, uint64_t num, int is_vslab)
{
    if (s->nretired == s->cap_retired) {
        uint32_t nc = s->cap_retired ? s->cap_retired * 2u : 16u;
        kv_retired_t* p = (kv_retired_t*)realloc(s->retired, (size_t)nc * sizeof *p);
        if (!p) {
            kv_remove_num(s, num, is_vslab ? ".val" : ".sst");
            return;
        }
        s->retired = p;
        s->cap_retired = nc;
    }
    s->retired[s->nretired].num = num;
    s->retired[s->nretired].is_vslab = is_vslab;
    s->nretired++;
}

static uint32_t kv_retire_unlink_all(kv_store_t* s)
{
    uint32_t n = s->nretired;
    for (uint32_t i = 0; i < n; i++)
        kv_remove_num(s, s->retired[i].num, s->retired[i].is_vslab ? ".val" : ".sst");
    s->nretired = 0;
    return n;
}

static int kv_mark_store_dirty(kv_store_t* s)
{
    if (!s->is_disk || s->dirty_since_persist)
        return KV_OK;
    int rc = kv_man_mark_dirty(&s->man);
    if (rc != KV_OK) {
        atomic_store_explicit(&s->failed, rc, memory_order_release);
        return rc;
    }
    s->dirty_since_persist = 1;
    return KV_OK;
}

static void kv_enforce_resident_budget(kv_store_t* s)
{
    uint64_t mapped = 0;
    if (!s->is_disk || !s->max_resident_bytes)
        return;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
            if (s->ver.lvl[l].tab[i].t)
                mapped += kv_sst_mapped_bytes(s->ver.lvl[l].tab[i].t);
        }
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
        if (s->ver.vslabs[i].vs)
            mapped += kv_vslab_mapped_bytes(s->ver.vslabs[i].vs);
    }
    if (mapped <= s->max_resident_bytes)
        return;
    for (uint32_t l = 2; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++)
            kv_sst_evict_cold(s->ver.lvl[l].tab[i].t);
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++)
        kv_vslab_evict_cold(s->ver.vslabs[i].vs);
}

static uint64_t kv_new_mem_seed(void)
{
    uint64_t seed = 0x9e3779b97f4a7c15ULL;
    (void)kv_entropy(&seed);
    return seed | 1u;
}

static int kv_table_open_verify(const kv_store_t* s, kv_tab_t* tab)
{
    char* path = kv_path(s->dir, tab->num, ".sst");
    const uint8_t* last = NULL;
    size_t nlast = 0;
    kv_sst_info_t info;
    int rc;
    if (!path)
        return KV_ENOMEM;
    errno = 0;
    rc = kv_sst_open(s->env, path, &tab->t);
    if (rc == KV_EIO && errno == ENOENT)
        rc = KV_ECORRUPT;
    free(path);
    if (rc != KV_OK)
        return rc;
    kv_sst_info(tab->t, &info);
    kv_sst_last(tab->t, &last, &nlast);
    if (info.entries != tab->entries || info.bytes != tab->bytes || info.max_seq != tab->max_seq ||
        kv_cmp(last, nlast, tab->key + tab->lo, tab->hi) != 0)
        return KV_ECORRUPT;
    return KV_OK;
}

static int kv_open_all_handles(kv_store_t* s)
{
    uint64_t preloaded = 0;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
            kv_tab_t* t = &s->ver.lvl[l].tab[i];
            int rc = kv_table_open_verify(s, t);
            if (rc != KV_OK)
                return rc;
            t->committed = 1;
            if (s->preload && preloaded < s->max_resident_bytes) {
                kv_sst_preload(t->t);
                preloaded += kv_sst_mapped_bytes(t->t);
            }
        }
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
        kv_vslab_ent_t* ve = &s->ver.vslabs[i];
        kv_vslab_info_t vi;
        char* path = kv_path(s->dir, ve->num, ".val");
        int rc;
        if (!path)
            return KV_ENOMEM;
        errno = 0;
        rc = kv_vslab_open(s->env, path, ve->num, &ve->vs);
        if (rc == KV_EIO && errno == ENOENT)
            rc = KV_ECORRUPT;
        free(path);
        if (rc != KV_OK)
            return rc;
        kv_vslab_info(ve->vs, &vi);
        if (vi.file_bytes != ve->file_bytes || vi.total_bytes != ve->total_bytes || vi.total_count != ve->total_count)
            return KV_ECORRUPT;
        ve->committed = 1;
        if (s->preload && preloaded < s->max_resident_bytes) {
            kv_vslab_preload(ve->vs);
            preloaded += kv_vslab_mapped_bytes(ve->vs);
        }
    }
    return KV_OK;
}

static int kv_fjob_finish_vslab(kv_store_t* s, kv_vslabw_t** vw, uint64_t* vnum, uint64_t* live_b, uint32_t* live_c)
{
    kv_flush_job_t* j = &s->fjob;
    kv_vslab_info_t vi;
    kv_vslab_ent_t ent;
    char* path;
    int rc;
    if (!*vw)
        return KV_OK;
    rc = kv_vslabw_finish(*vw, &vi);
    *vw = NULL;
    if (rc != KV_OK)
        return rc;
    path = kv_path(s->dir, *vnum, ".val");
    if (!path)
        return KV_ENOMEM;
    memset(&ent, 0, sizeof ent);
    rc = kv_vslab_open(s->env, path, *vnum, &ent.vs);
    free(path);
    if (rc != KV_OK)
        return rc;
    ent.num = *vnum;
    ent.file_bytes = vi.file_bytes;
    ent.total_bytes = vi.total_bytes;
    ent.live_bytes = *live_b;
    ent.total_count = vi.total_count;
    ent.live_count = *live_c;
    ent.synced = 0;
    ent.gc_mark = 0;
    if (j->nout_vslabs == j->cap_out_vslabs) {
        uint32_t nc = j->cap_out_vslabs ? j->cap_out_vslabs * 2u : 4u;
        kv_vslab_ent_t* p = (kv_vslab_ent_t*)realloc(j->out_vslabs, (size_t)nc * sizeof *p);
        if (!p) {
            kv_vslab_close(ent.vs);
            return KV_ENOMEM;
        }
        j->out_vslabs = p;
        j->cap_out_vslabs = nc;
    }
    j->out_vslabs[j->nout_vslabs++] = ent;
    j->written_vslab += vi.file_bytes;
    *vnum = 0;
    *live_b = 0;
    *live_c = 0;
    return KV_OK;
}

// Worker thread: flushes immutable memtable to NNNNNN.sst (+ vMMMMMM.val for large values) without touching s->ver
static void kv_flush_work(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_flush_job_t* j = &s->fjob;
    const kv_node_t* n = kv_mem_first(j->mem);
    kv_sstw_t* w = NULL;
    kv_vslabw_t* vw = NULL;
    uint64_t vnum = 0, vlive_b = 0;
    uint32_t vlive_c = 0;
    uint64_t slab_limit = s->lim.table_bytes >= (16u << 20) ? s->lim.table_bytes : (16u << 20);
    kv_op_t first = { 0 }, last = { 0 };
    kv_sst_info_t info;
    char* path = NULL;
    int have_first = 0, rc = KV_OK;
    if (!n) {
        j->rc = KV_OK;
        return;
    }
    path = kv_path(s->dir, j->sst_num, ".sst");
    if (!path) {
        j->rc = KV_ENOMEM;
        return;
    }
    rc = kv_sstw_open(s->env, path, &s->sst, &w);
    for (; rc == KV_OK && n; n = kv_node_next(j->mem, n)) {
        kv_op_t op, emit;
        uint64_t seq;
        uint8_t vref_buf[KV_VREF_SIZE];
        kv_node_read(n, &op, &seq);
        if (!have_first) {
            first = op;
            have_first = 1;
        }
        last = op;
        emit = op;
        if (op.type == KV_OP_PUT && s->vsep_threshold != UINT32_MAX && op.vlen > s->vsep_threshold) {
            kv_vref_t vr;
            if (vw && (kv_vslabw_size(vw) >= slab_limit || kv_vslabw_size(vw) + op.vlen + 16u > (uint64_t)(UINT32_MAX - 256u)))
                rc = kv_fjob_finish_vslab(s, &vw, &vnum, &vlive_b, &vlive_c);
            if (rc == KV_OK && !vw) {
                char* vpath;
                vnum = kv_alloc_num_cb(s);
                vpath = kv_path(s->dir, vnum, ".val");
                if (!vpath)
                    rc = KV_ENOMEM;
                else {
                    rc = kv_vslabw_open(s->env, vpath, vnum, s->partition_size, &vw);
                    free(vpath);
                }
            }
            if (rc == KV_OK)
                rc = kv_vslabw_add(vw, op.val, op.vlen, &vr);
            if (rc == KV_OK) {
                vlive_b += op.vlen;
                vlive_c++;
                kv_vref_encode(vref_buf, &vr);
                emit.type = KV_OP_VREF;
                emit.val = vref_buf;
                emit.vlen = KV_VREF_SIZE;
            }
        }
        if (rc == KV_OK)
            rc = kv_sstw_add(w, &emit, seq);
    }
    if (rc == KV_OK)
        rc = kv_fjob_finish_vslab(s, &vw, &vnum, &vlive_b, &vlive_c);
    if (rc == KV_OK) {
        rc = kv_sstw_done(w, &info);
        w = NULL;
    }
    if (rc == KV_OK) {
        kv_tab_t t;
        size_t ktot = first.klen + last.klen;
        memset(&t, 0, sizeof t);
        rc = kv_sst_open(s->env, path, &t.t);
        if (rc == KV_OK) {
            t.key = (uint8_t*)malloc(ktot + 1u);
            if (!t.key) {
                kv_sst_close(t.t);
                rc = KV_ENOMEM;
            } else {
                if (first.klen)
                    memcpy(t.key, first.key, first.klen);
                if (last.klen)
                    memcpy(t.key + first.klen, last.key, last.klen);
                t.key[ktot] = 0;
                t.num = j->sst_num;
                t.level = 0;
                t.entries = info.entries;
                t.bytes = info.bytes;
                t.max_seq = info.max_seq;
                t.lo = (uint16_t)first.klen;
                t.hi = (uint16_t)last.klen;
                t.synced = 0;
                j->out_tab = t;
                j->has_tab = 1;
                j->written_sst = info.bytes;
            }
        }
    }
    if (w)
        kv_sstw_abort(w);
    if (vw)
        kv_vslabw_abort(vw);
    if (rc != KV_OK) {
        if (j->has_tab) {
            kv_sst_close(j->out_tab.t);
            free(j->out_tab.key);
            j->has_tab = 0;
        }
        if (path)
            (void)s->env->remove(s->env->ud, path);
        for (uint32_t i = 0; i < j->nout_vslabs; i++) {
            kv_vslab_close(j->out_vslabs[i].vs);
            kv_remove_num(s, j->out_vslabs[i].num, ".val");
        }
        free(j->out_vslabs);
        j->out_vslabs = NULL;
        j->nout_vslabs = j->cap_out_vslabs = 0;
    }
    free(path);
    j->rc = rc;
}

static void kv_flush_done(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_flush_job_t* j = &s->fjob;
    int rc = j->rc;
    if (rc == KV_OK) {
        // Pre-reserve version arrays BEFORE mutating s->ver so partial OOM never splits SSTable & vslabs
        if (j->has_tab)
            rc = kv_ver_reserve_tab(&s->ver, 0u, 1u);
        if (rc == KV_OK && j->nout_vslabs)
            rc = kv_ver_reserve_vslabs(&s->ver, j->nout_vslabs);
        if (rc == KV_OK && (j->has_tab || j->nout_vslabs))
            rc = kv_mark_store_dirty(s);
        if (rc == KV_OK && j->has_tab) {
            rc = kv_ver_insert_tab(&s->ver, &j->out_tab);
            if (rc == KV_OK) {
                j->has_tab = 0;
                s->flushes++;
                s->flush_written += j->written_sst + j->written_vslab;
                s->want_compact = 1;
            }
        }
        for (uint32_t i = 0; rc == KV_OK && i < j->nout_vslabs; i++) {
            rc = kv_ver_add_vslab(&s->ver, &j->out_vslabs[i]);
            if (rc == KV_OK)
                j->out_vslabs[i].vs = NULL;
        }
        s->ver.next_num = atomic_load_explicit(&s->next_num_atomic, memory_order_relaxed);
    }
    if (j->has_tab) {
        kv_sst_close(j->out_tab.t);
        free(j->out_tab.key);
        j->has_tab = 0;
    }
    for (uint32_t i = 0; i < j->nout_vslabs; i++)
        kv_vslab_close(j->out_vslabs[i].vs);
    free(j->out_vslabs);
    j->out_vslabs = NULL;
    j->nout_vslabs = j->cap_out_vslabs = 0;
    if (rc == KV_OK) {
        kv_mem_free(s->imm);
        s->imm = NULL;
        kv_enforce_resident_budget(s);
    } else {
        atomic_store_explicit(&s->failed, rc, memory_order_release);
    }
    s->flush_busy = 0;
}

static void kv_flush_wait(kv_store_t* s)
{
    while (s->flush_busy) {
        dyn_pool_drain(s->flush_chan);
        if (s->flush_busy) {
            struct pollfd p = { 0, POLLIN, 0 };
            p.fd = dyn_pool_wake_fd(s->flush_chan);
            kv_unlock_w(s);
            (void)poll(&p, 1, -1);
            kv_lock_w(s);
        }
    }
}

static void kv_flush_start(kv_store_t* s)
{
    kv_flush_job_t* j = &s->fjob;
    memset(j, 0, sizeof *j);
    j->mem = s->imm;
    j->sst_num = kv_alloc_num_cb(s);
    j->rc = KV_OK;
    s->flush_busy = 1;
    if (!s->flush_chan || dyn_pool_submit(s->flush_chan, kv_flush_work, kv_flush_done, s) != 0) {
        kv_unlock_w(s);
        kv_flush_work(s);
        kv_lock_w(s);
        kv_flush_done(s);
    }
}

static void kv_compact_work(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_compact_job_t* j = &s->cjob;
    if (j->is_move) {
        j->rc = KV_OK;
        return;
    }
    j->rc = kv_merge_exec(&j->ctx, &j->out);
}

static void kv_compact_done(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_compact_job_t* j = &s->cjob;
    int rc = j->rc;
    if (rc == KV_OK) {
        // Mark store dirty BEFORE mutating s->ver so clean close / crash recovery never skips meta.kv commit!
        rc = kv_mark_store_dirty(s);
        if (rc == KV_OK && j->is_move) {
            rc = kv_ver_reserve_tab(&s->ver, j->move_dst_level, 1u);
            if (rc == KV_OK) {
                kv_tab_t moved;
                if (kv_ver_remove_tab(&s->ver, j->move_num, &moved) == KV_OK) {
                    moved.level = j->move_dst_level;
                    rc = kv_ver_insert_tab(&s->ver, &moved);
                    if (rc != KV_OK) {
                        kv_sst_close(moved.t);
                        free(moved.key);
                    } else {
                        s->moves++;
                        s->want_compact = 1;
                    }
                }
            }
        } else if (rc == KV_OK) {
            // Pre-reserve version arrays BEFORE removing inputs so OOM never orphans or destroys live inputs!
            if (j->out.nout_tabs)
                rc = kv_ver_reserve_tab(&s->ver, j->ctx.out_level, j->out.nout_tabs);
            if (rc == KV_OK && j->out.nout_vslabs)
                rc = kv_ver_reserve_vslabs(&s->ver, j->out.nout_vslabs);
            if (rc == KV_OK) {
                // Remove input SSTables by num; defer unlinking of committed files until meta.kv commits
                for (uint32_t i = 0; i < j->nin_nums; i++) {
                    kv_tab_t rem;
                    if (kv_ver_remove_tab(&s->ver, j->in_nums[i], &rem) == KV_OK) {
                        kv_sst_close(rem.t);
                        free(rem.key);
                        if (rem.committed) {
                            s->prev_slot_files_intact = 0;
                            kv_retire_add(s, j->in_nums[i], 0);
                        } else {
                            kv_remove_num(s, j->in_nums[i], ".sst");
                        }
                    }
                }
                for (uint32_t i = 0; rc == KV_OK && i < j->out.nout_tabs; i++) {
                    rc = kv_ver_insert_tab(&s->ver, &j->out.out_tabs[i]);
                    if (rc == KV_OK) {
                        j->out.out_tabs[i].t = NULL;
                        j->out.out_tabs[i].key = NULL;
                    }
                }
                for (uint32_t i = 0; rc == KV_OK && i < j->out.nout_vslabs; i++) {
                    rc = kv_ver_add_vslab(&s->ver, &j->out.out_vslabs[i]);
                    if (rc == KV_OK)
                        j->out.out_vslabs[i].vs = NULL;
                }
                // Apply value slab dead-byte deltas; defer unlinking of committed slabs until meta.kv commits
                for (uint32_t i = 0; rc == KV_OK && i < j->out.nvdeltas; i++) {
                    kv_vslab_ent_t* ve = kv_ver_find_vslab(&s->ver, j->out.vdeltas[i].slab_num);
                    if (!ve)
                        continue;
                    ve->live_bytes = j->out.vdeltas[i].dead_bytes >= ve->live_bytes
                        ? 0u
                        : ve->live_bytes - j->out.vdeltas[i].dead_bytes;
                    ve->live_count = j->out.vdeltas[i].dead_count >= ve->live_count
                        ? 0u
                        : ve->live_count - j->out.vdeltas[i].dead_count;
                    if (ve->live_count == 0u || ve->live_bytes == 0u) {
                        uint64_t dead_num = ve->num;
                        int was_committed = ve->committed != 0;
                        kv_ver_remove_vslab(&s->ver, dead_num);
                        if (was_committed) {
                            s->prev_slot_files_intact = 0;
                            kv_retire_add(s, dead_num, 1);
                        } else {
                            kv_remove_num(s, dead_num, ".val");
                        }
                    } else if (ve->live_bytes * 2u <= ve->total_bytes) {
                        ve->gc_mark = 1u;
                    }
                }
                if (rc == KV_OK) {
                    s->compactions++;
                    s->compact_written += j->out.written_sst;
                    s->vslab_gc_written += j->out.written_vslab;
                    s->want_compact = 1;
                    kv_enforce_resident_budget(s);
                }
            }
        }
        s->ver.next_num = atomic_load_explicit(&s->next_num_atomic, memory_order_relaxed);
    }
    kv_merge_out_free(&j->out, 1);
    kv_merge_ctx_free(&j->ctx);
    free(j->in_nums);
    j->in_nums = NULL;
    j->nin_nums = 0;
    if (rc != KV_OK)
        atomic_store_explicit(&s->failed, rc, memory_order_release);
    s->compact_busy = 0;
}

static void kv_compact_wait(kv_store_t* s)
{
    while (s->compact_busy) {
        dyn_pool_drain(s->compact_chan);
        if (s->compact_busy) {
            struct pollfd p = { 0, POLLIN, 0 };
            p.fd = dyn_pool_wake_fd(s->compact_chan);
            kv_unlock_w(s);
            (void)poll(&p, 1, -1);
            kv_lock_w(s);
        }
    }
}

static void kv_drain_channels(kv_store_t* s)
{
    if (s->flush_busy && s->flush_chan)
        dyn_pool_drain(s->flush_chan);
    if (s->compact_busy && s->compact_chan)
        dyn_pool_drain(s->compact_chan);
}

static int kv_has_below(const kv_ver_t* v, uint32_t out_level)
{
    for (uint32_t l = out_level + 1u; l < KV_LEVELS; l++) {
        if (v->lvl[l].n > 0)
            return 1;
    }
    return 0;
}

static int kv_has_gc_marked_vslab(const kv_ver_t* v)
{
    for (uint32_t i = 0; i < v->nvslabs; i++) {
        if (v->vslabs[i].gc_mark)
            return 1;
    }
    return 0;
}

static int kv_compact_start_plan(kv_store_t* s, const kv_plan_t* p, int gc_all_vslabs)
{
    kv_compact_job_t* j = &s->cjob;
    uint32_t nup = p->nup, ndown = p->ndown;
    memset(j, 0, sizeof *j);
    if (p->move && !gc_all_vslabs && !s->ver.nrtombs && !kv_has_gc_marked_vslab(&s->ver)) {
        j->is_move = 1;
        j->move_num = s->ver.lvl[p->level].tab[p->up].num;
        j->move_dst_level = (uint8_t)(p->level + 1u);
        j->rc = KV_OK;
        s->compact_busy = 1;
        kv_compact_done(s);
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    }
    j->nin_nums = nup + ndown;
    j->in_nums = (uint64_t*)malloc((size_t)(j->nin_nums ? j->nin_nums : 1u) * sizeof *j->in_nums);
    if (!j->in_nums)
        return KV_ENOMEM;
    j->ctx.env = s->env;
    j->ctx.dir = s->dir;
    j->ctx.sst = &s->sst;
    j->ctx.part_size = s->partition_size;
    j->ctx.vsep_threshold = s->vsep_threshold;
    j->ctx.table_bytes = s->lim.table_bytes;
    j->ctx.min_snap = kv_min_snap(s);
    j->ctx.out_level = p->force_all ? (uint8_t)p->level : (uint8_t)(p->level + 1u);
    j->ctx.drop_bottom = !kv_has_below(&s->ver, j->ctx.out_level);
    j->ctx.gc_all_vslabs = gc_all_vslabs;
    j->ctx.alloc_num = kv_alloc_num_cb;
    j->ctx.alloc_ud = s;
    if (nup) {
        j->ctx.up_tabs = (kv_cinput_t*)calloc(nup, sizeof *j->ctx.up_tabs);
        if (!j->ctx.up_tabs)
            goto oom;
        for (uint32_t i = 0; i < nup; i++) {
            kv_tab_t* t = &s->ver.lvl[p->level].tab[p->up + i];
            kv_sst_ref(t->t);
            j->ctx.up_tabs[i].num = t->num;
            j->ctx.up_tabs[i].t = t->t;
            j->ctx.up_tabs[i].level = (uint8_t)p->level;
            j->in_nums[i] = t->num;
        }
        j->ctx.nup = nup;
    }
    if (ndown) {
        j->ctx.down_tabs = (kv_cinput_t*)calloc(ndown, sizeof *j->ctx.down_tabs);
        if (!j->ctx.down_tabs)
            goto oom;
        for (uint32_t i = 0; i < ndown; i++) {
            kv_tab_t* t = &s->ver.lvl[p->level + 1u].tab[p->down + i];
            kv_sst_ref(t->t);
            j->ctx.down_tabs[i].num = t->num;
            j->ctx.down_tabs[i].t = t->t;
            j->ctx.down_tabs[i].level = (uint8_t)(p->level + 1u);
            j->in_nums[nup + i] = t->num;
        }
        j->ctx.ndown = ndown;
    }
    if (s->ver.nvslabs) {
        j->ctx.vslabs = (kv_vslab_ent_t*)calloc(s->ver.nvslabs, sizeof *j->ctx.vslabs);
        if (!j->ctx.vslabs)
            goto oom;
        for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
            j->ctx.vslabs[i] = s->ver.vslabs[i];
            kv_vslab_ref(j->ctx.vslabs[i].vs);
        }
        j->ctx.nvslabs = s->ver.nvslabs;
    }
    if (kv_ver_clone_rtombs(&s->ver, &j->ctx.rtombs, &j->ctx.nrtombs) != KV_OK)
        goto oom;
    j->rc = KV_OK;
    s->compact_busy = 1;
    if (!s->compact_chan || dyn_pool_submit(s->compact_chan, kv_compact_work, kv_compact_done, s) != 0) {
        kv_unlock_w(s);
        kv_compact_work(s);
        kv_lock_w(s);
        kv_compact_done(s);
    }
    return atomic_load_explicit(&s->failed, memory_order_acquire);
oom:
    kv_merge_ctx_free(&j->ctx);
    free(j->in_nums);
    j->in_nums = NULL;
    j->nin_nums = 0;
    return KV_ENOMEM;
}

static void kv_schedule_compact(kv_store_t* s)
{
    while (s->is_disk && s->want_compact && !s->compact_busy && !atomic_load_explicit(&s->failed, memory_order_acquire)) {
        kv_plan_t plan;
        if (!kv_pick(&s->ver, &s->lim, 0, s->turn, &plan)) {
            s->want_compact = 0;
            return;
        }
        if (kv_compact_start_plan(s, &plan, 0) != KV_OK) {
            int f = atomic_load_explicit(&s->failed, memory_order_acquire);
            atomic_store_explicit(&s->failed, f ? f : KV_ENOMEM, memory_order_release);
            return;
        }
    }
}

static int kv_store_rotate(kv_store_t* s)
{
    kv_mem_t* next_mem;
    if (s->flush_busy) {
        s->stalls++;
        kv_flush_wait(s);
    }
    while (!atomic_load_explicit(&s->failed, memory_order_acquire) && s->ver.lvl[0].n >= s->lim.l0_stop) {
        kv_plan_t plan;
        s->stalls++;
        kv_compact_wait(s);
        if (atomic_load_explicit(&s->failed, memory_order_acquire) || !kv_pick(&s->ver, &s->lim, 1, s->turn, &plan))
            break;
        if (kv_compact_start_plan(s, &plan, 0) != KV_OK) {
            int f = atomic_load_explicit(&s->failed, memory_order_acquire);
            atomic_store_explicit(&s->failed, f ? f : KV_ENOMEM, memory_order_release);
            break;
        }
        kv_compact_wait(s);
    }
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    next_mem = kv_mem_new(kv_new_mem_seed());
    if (!next_mem)
        return KV_ENOMEM;
    s->imm = s->mem;
    s->mem = next_mem;
    kv_flush_start(s);
    return atomic_load_explicit(&s->failed, memory_order_acquire);
}

static void kv_store_free(kv_store_t* s)
{
    int err = errno;
    if (!s)
        return;
    free(s->snap_tab);
    free(s->retired);
    kv_mem_free(s->mem);
    kv_mem_free(s->imm);
    kv_ver_free(&s->ver);
    kv_man_close(&s->man);
    dyn_pool_chan_free(s->flush_chan);
    dyn_pool_chan_free(s->compact_chan);
    dyn_pool_free(s->pool);
    free(s->get_scratch);
    free(s->dir);
    free(s);
    errno = err;
}

static int kv_env_ok(const kv_env_t* env)
{
    return !env || (env->open_read && env->remove && env->rename);
}

static int kv_limits(const kv_store_opts_t* o, size_t flush, kv_limits_t* lim)
{
    lim->l0_trigger = o->l0_trigger ? o->l0_trigger : 4u;
    lim->l0_stop = o->l0_stop ? o->l0_stop : (lim->l0_trigger > UINT32_MAX / 3u ? UINT32_MAX : lim->l0_trigger * 3u);
    lim->level_mult = o->level_mult ? o->level_mult : 10u;
    lim->level_bytes = o->level_bytes ? o->level_bytes : (flush > UINT64_MAX / 4u ? UINT64_MAX : (uint64_t)flush * 4u);
    lim->table_bytes = o->table_bytes ? o->table_bytes : (uint64_t)flush;
    return lim->l0_stop >= lim->l0_trigger && lim->level_mult >= 2u;
}

int kv_store_open(const char* dir, const kv_store_opts_t* opts, kv_store_t** out)
{
    static const kv_store_opts_t none;
    kv_store_t* s;
    kv_limits_t lim;
    size_t flush;
    uint32_t ps, mps;
    int rc, is_disk, bg;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!opts)
        opts = &none;
    is_disk = dir != NULL;
    if (is_disk && !*dir)
        return KV_EINVAL;
    if (!is_disk && opts->read_only)
        return KV_EINVAL;
    ps = opts->partition_size;
    mps = opts->meta_partition_size;
    if (ps && (!kv_env_is_pow2_u32(ps) || ps < KV_MIN_PART_SIZE || ps > KV_MAX_PART_SIZE))
        return KV_EINVAL;
    if (mps && (!kv_env_is_pow2_u32(mps) || mps < KV_MIN_META_PART_SIZE || mps > KV_MAX_META_PART_SIZE))
        return KV_EINVAL;
    flush = opts->flush_bytes ? opts->flush_bytes : KV_FLUSH_DEFAULT;
    if (!kv_env_ok(opts->env) || !kv_limits(opts, flush, &lim) ||
        opts->sst.block > KV_SST_BLOCK_SIZE_MAX || opts->sst.meta_block > KV_MAX_META_PART_SIZE ||
        opts->sst.restart > KV_SST_RESTART_MAX || opts->sst.bits > KV_SST_BITS_MAX)
        return KV_EINVAL;
    s = (kv_store_t*)calloc(1, sizeof *s);
    if (!s)
        return KV_ENOMEM;
    s->man.fd = -1;
    s->env = opts->env ? opts->env : kv_env_posix();
    s->is_disk = is_disk;
    s->read_only = opts->read_only != 0;
    s->prev_slot_files_intact = 1;
    s->flush_bytes = flush;
    s->lim = lim;
    s->vsep_threshold = opts->value_threshold ? opts->value_threshold : KV_DEFAULT_VSEP_THRESHOLD;
    s->preload = opts->preload != 0;
    s->sst = opts->sst;
    s->mem = kv_mem_new(kv_new_mem_seed());
    if (!s->mem) {
        kv_store_free(s);
        return KV_ENOMEM;
    }
    if (is_disk) {
        size_t n = strlen(dir) + 1u;
        int created = 0;
        s->dir = (char*)malloc(n);
        if (!s->dir) {
            kv_store_free(s);
            return KV_ENOMEM;
        }
        memcpy(s->dir, dir, n);
        rc = kv_man_open(&s->man, s->dir, ps, mps, s->read_only, opts->create_if_missing, &s->ver, &created);
        if (rc != KV_OK) {
            kv_store_free(s);
            return rc;
        }
        s->partition_size = s->man.part_size;
        s->meta_partition_size = s->man.meta_part_size;
        s->max_resident_bytes = opts->max_resident_bytes ? opts->max_resident_bytes : KV_DEFAULT_MAX_RESIDENT;
        if (s->max_resident_bytes < s->partition_size)
            s->max_resident_bytes = s->partition_size;
        s->last_seq = s->ver.seq;
        atomic_init(&s->next_num_atomic, s->ver.next_num);
        s->sst.block = s->sst.block ? s->sst.block : s->partition_size;
        s->sst.meta_block = s->sst.meta_block ? s->sst.meta_block : s->meta_partition_size;
        rc = kv_open_all_handles(s);
        if (rc != KV_OK) {
            kv_store_free(s);
            return rc;
        }
        bg = (opts->background < 0) ? 1 : (opts->background != 0);
        if (s->read_only)
            bg = 0;
        s->background = bg;
        if (bg) {
            s->pool = dyn_pool_new(2, 0);
            if (s->pool) {
                s->flush_chan = dyn_pool_chan_new(s->pool);
                s->compact_chan = dyn_pool_chan_new(s->pool);
            }
            if (!s->flush_chan || !s->compact_chan) {
                kv_store_free(s);
                return KV_ENOMEM;
            }
        }
        s->want_compact = !s->read_only;
    } else {
        s->partition_size = ps ? ps : KV_DEFAULT_PART_SIZE;
        s->meta_partition_size = mps ? mps : KV_DEFAULT_META_PART_SIZE;
        s->max_resident_bytes = opts->max_resident_bytes ? opts->max_resident_bytes : KV_DEFAULT_MAX_RESIDENT;
        if (s->max_resident_bytes < s->partition_size)
            s->max_resident_bytes = s->partition_size;
        kv_ver_init(&s->ver);
        atomic_init(&s->next_num_atomic, 1u);
    }
    *out = s;
    return KV_OK;
}

int kv_store_write(kv_store_t* s, const kv_batch_t* b)
{
    return kv_store_write_group(s, &b, 1u, NULL);
}

int kv_store_write_group(kv_store_t* s, const kv_batch_t* const* batches, size_t n, int* rcs)
{
    size_t i, total_ops = 0;
    int any_ops = 0, first_err = KV_OK, rc;
    uint32_t* refs = NULL;
    size_t nrefs = 0, cap_refs = 0;
    kv_mark_t mark;
    uint32_t old_nrtombs;
    uint64_t next_seq;
    if (!n)
        return KV_OK;
    if (s->read_only) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = KV_ERO;
        return KV_ERO;
    }
    kv_drain_channels(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire)) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = KV_EFAILED;
        return KV_EFAILED;
    }
    for (i = 0; i < n; i++) {
        if (batches[i]->count) {
            any_ops = 1;
            total_ops += batches[i]->count;
        }
    }
    if (!any_ops) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = KV_OK;
        return KV_OK;
    }
    rc = kv_mark_store_dirty(s);
    if (rc != KV_OK) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = rc;
        return rc;
    }
    if (s->is_disk && kv_mem_first(s->mem) && kv_mem_bytes(s->mem) >= s->flush_bytes) {
        rc = kv_store_rotate(s);
        if (rc != KV_OK) {
            for (i = 0; rcs && i < n; i++)
                rcs[i] = rc;
            return rc;
        }
    }
    kv_schedule_compact(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire)) {
        int frc = atomic_load_explicit(&s->failed, memory_order_acquire);
        for (i = 0; rcs && i < n; i++)
            rcs[i] = frc;
        return frc;
    }
    if (total_ops > 0) {
        cap_refs = total_ops;
        refs = (uint32_t*)malloc(cap_refs * sizeof *refs);
        if (!refs) {
            for (i = 0; rcs && i < n; i++)
                rcs[i] = KV_ENOMEM;
            return KV_ENOMEM;
        }
    }
    next_seq = s->last_seq;
    for (i = 0; i < n; i++) {
        const kv_batch_t* b = batches[i];
        size_t at = 0, b_start = nrefs;
        kv_op_t op;
        int r, brc = KV_OK;
        uint64_t b_seq = next_seq;
        kv_mem_mark(s->mem, &mark);
        old_nrtombs = s->ver.nrtombs;
        if (b->count == 0) {
            if (rcs)
                rcs[i] = KV_OK;
            continue;
        }
        while ((r = kv_batch_next(b->p, b->len, &at, &op)) > 0) {
            b_seq++;
            if (op.type == KV_OP_DELRANGE) {
                brc = kv_ver_add_rtomb(&s->ver, op.key, (uint16_t)op.klen, op.val, (uint16_t)op.vlen, b_seq);
                if (brc != KV_OK)
                    break;
            } else {
                uint32_t ref = kv_mem_alloc(s->mem, b_seq, &op);
                if (!ref) {
                    brc = KV_ENOMEM;
                    break;
                }
                if (nrefs == cap_refs) {
                    size_t nc = cap_refs ? cap_refs * 2u : 64u;
                    uint32_t* nr = (uint32_t*)realloc(refs, nc * sizeof *nr);
                    if (!nr) {
                        brc = KV_ENOMEM;
                        break;
                    }
                    refs = nr;
                    cap_refs = nc;
                }
                refs[nrefs++] = ref;
            }
        }
        if (brc == KV_OK && r < 0)
            brc = KV_EINVAL;
        if (brc != KV_OK) {
            kv_mem_rewind(s->mem, &mark);
            while (s->ver.nrtombs > old_nrtombs) {
                s->ver.nrtombs--;
                free(s->ver.rtombs[s->ver.nrtombs].key);
            }
            nrefs = b_start;
            if (first_err == KV_OK)
                first_err = brc;
        } else {
            next_seq = b_seq;
        }
        if (rcs)
            rcs[i] = brc;
    }
    for (i = 0; i < nrefs; i++)
        kv_mem_link(s->mem, refs[i]);
    free(refs);
    s->last_seq = next_seq;
    s->ver.seq = next_seq;
    if (s->ver.nrtombs >= 2u)
        kv_ver_coalesce_rtombs(&s->ver, kv_min_snap(s));
    return first_err;
}

typedef struct {
    const kv_ver_t* ver;
    kv_val_copy_fn cb;
    void* cb_ud;
    uint64_t rt_seq;
    int hidden;
} kv_resolve_ctx_t;

static int kv_sst_resolve_cb(void* ud, int type, const uint8_t* val, size_t vlen, uint64_t seq)
{
    kv_resolve_ctx_t* rc_ctx = (kv_resolve_ctx_t*)ud;
    if (type == KV_OP_DEL || rc_ctx->rt_seq > seq) {
        rc_ctx->hidden = 1;
        return KV_OK;
    }
    if (type == KV_OP_PUT)
        return rc_ctx->cb ? rc_ctx->cb(rc_ctx->cb_ud, val, vlen) : KV_OK;
    if (type == KV_OP_VREF) {
        kv_vref_t vr;
        const kv_vslab_ent_t* ve;
        uint8_t* scratch = NULL;
        size_t scap = 0;
        const uint8_t* vptr = NULL;
        int rc;
        if (vlen != KV_VREF_SIZE)
            return KV_ECORRUPT;
        kv_vref_decode(val, &vr);
        ve = kv_ver_find_vslab(rc_ctx->ver, vr.slab_num);
        if (!ve || !ve->vs)
            return KV_ECORRUPT;
        rc = kv_vslab_get(ve->vs, &vr, &scratch, &scap, &vptr);
        if (rc == KV_OK && rc_ctx->cb)
            rc = rc_ctx->cb(rc_ctx->cb_ud, vptr, vr.len);
        free(scratch);
        return rc;
    }
    return KV_ECORRUPT;
}

static int kv_tables_get_copy(const kv_ver_t* v, const void* key, size_t klen, uint64_t snap, uint64_t hash,
    uint64_t rt_seq, kv_val_copy_fn cb, void* cb_ud)
{
    kv_probe_t probe = { KV_SST_SEED, hash, kv_bloom64_mask(hash), 1 };
    kv_resolve_ctx_t rctx = { v, cb, cb_ud, rt_seq, 0 };
    uint64_t seq = 0;
    int type = KV_OP_PUT;
    for (uint32_t i = v->lvl[0].n; i; i--) {
        const kv_tab_t* t = &v->lvl[0].tab[i - 1u];
        int rc;
        if (kv_cmp(key, klen, t->key, t->lo) < 0 || kv_cmp(key, klen, t->key + t->lo, t->hi) > 0)
            continue;
        rctx.hidden = 0;
        rc = kv_sst_get_copy_probed(t->t, key, klen, snap, &probe, kv_sst_resolve_cb, &rctx, &type, &seq);
        if (rc != KV_NOTFOUND)
            return (rc == KV_OK && (type == KV_OP_DEL || rctx.hidden)) ? KV_NOTFOUND : rc;
    }
    for (uint32_t l = 1; l < KV_LEVELS; l++) {
        const kv_list_t* list = &v->lvl[l];
        const kv_tab_t* t;
        uint32_t i;
        int rc;
        if (!list->n)
            continue;
        i = kv_ver_lower(list, key, klen);
        if (i == list->n)
            continue;
        t = &list->tab[i];
        if (kv_cmp(key, klen, t->key, t->lo) < 0)
            continue;
        rctx.hidden = 0;
        rc = kv_sst_get_copy_probed(t->t, key, klen, snap, &probe, kv_sst_resolve_cb, &rctx, &type, &seq);
        if (rc != KV_NOTFOUND)
            return (rc == KV_OK && (type == KV_OP_DEL || rctx.hidden)) ? KV_NOTFOUND : rc;
    }
    return KV_NOTFOUND;
}

int kv_store_get_copy_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, kv_val_copy_fn cb, void* ud)
{
    kv_op_t op;
    uint64_t hash, seq = 0, rt_seq;
    int found;
    if (!key && klen)
        return KV_EINVAL;
    if (klen > KV_KEY_MAX)
        return KV_NOTFOUND;
    hash = kv_sst_hash(key, klen, KV_SST_SEED);
    rt_seq = s->ver.nrtombs ? kv_ver_rtomb_max_seq(s->ver.rtombs, s->ver.nrtombs, key, klen, snap) : 0u;
    found = kv_mem_may_hold(s->mem, hash) && kv_mem_find(s->mem, key, klen, snap, &op, &seq);
    if (!found && s->imm)
        found = kv_mem_may_hold(s->imm, hash) && kv_mem_find(s->imm, key, klen, snap, &op, &seq);
    if (found) {
        if (op.type == KV_OP_DEL || rt_seq > seq)
            return KV_NOTFOUND;
        return cb ? cb(ud, op.val, op.vlen) : KV_OK;
    }
    if (!s->is_disk)
        return KV_NOTFOUND;
    return kv_tables_get_copy(&s->ver, key, klen, snap, hash, rt_seq, cb, ud);
}

typedef struct {
    kv_store_t* s;
    const uint8_t* ptr;
    size_t len;
} kv_get_at_ctx_t;

static int kv_get_at_cb(void* ud, const uint8_t* val, size_t vlen)
{
    kv_get_at_ctx_t* g = (kv_get_at_ctx_t*)ud;
    if (vlen > g->s->get_scratch_cap) {
        uint8_t* p = (uint8_t*)realloc(g->s->get_scratch, vlen ? vlen : 1u);
        if (!p)
            return KV_ENOMEM;
        g->s->get_scratch = p;
        g->s->get_scratch_cap = vlen ? vlen : 1u;
    }
    if (vlen)
        memcpy(g->s->get_scratch, val, vlen);
    g->ptr = g->s->get_scratch ? g->s->get_scratch : (const uint8_t*)"";
    g->len = vlen;
    return KV_OK;
}

int kv_store_get_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, const uint8_t** val, size_t* vlen)
{
    kv_get_at_ctx_t g = { s, NULL, 0 };
    int rc = kv_store_get_copy_at(s, key, klen, snap, kv_get_at_cb, &g);
    if (rc == KV_OK) {
        *val = g.ptr;
        *vlen = g.len;
    }
    return rc;
}

int kv_store_get(kv_store_t* s, const void* key, size_t klen, const uint8_t** val, size_t* vlen)
{
    return kv_store_get_at(s, key, klen, UINT64_MAX, val, vlen);
}

int kv_store_snap(kv_store_t* s, kv_snap_t** out)
{
    kv_snap_t* snap;
    uint64_t seq;
    if (!s || !out)
        return KV_EINVAL;
    *out = NULL;
    snap = (kv_snap_t*)calloc(1, sizeof *snap);
    if (!snap)
        return KV_ENOMEM;
    seq = s->last_seq;
    if (s->snap_tail > s->snap_head && s->snap_tab[s->snap_tail - 1u].seq == seq) {
        s->snap_tab[s->snap_tail - 1u].refs++;
    } else {
        if (s->snap_tail == s->snap_cap) {
            uint32_t active = s->snap_tail - s->snap_head;
            if (s->snap_head > 0 && active <= s->snap_cap / 2u) {
                if (active)
                    memmove(s->snap_tab, s->snap_tab + s->snap_head, (size_t)active * sizeof *s->snap_tab);
                s->snap_head = 0;
                s->snap_tail = active;
            } else {
                kv_snap_slot_t* nt;
                size_t cap = s->snap_cap, ncap;
                if (cap > UINT32_MAX / 2u || cap > SIZE_MAX / (2u * sizeof *nt)) {
                    free(snap);
                    return KV_ENOMEM;
                }
                ncap = cap ? cap * 2u : 8u;
                nt = (kv_snap_slot_t*)calloc(ncap, sizeof *nt);
                if (!nt) {
                    free(snap);
                    return KV_ENOMEM;
                }
                if (active)
                    memcpy(nt, s->snap_tab + s->snap_head, (size_t)active * sizeof *nt);
                free(s->snap_tab);
                s->snap_tab = nt;
                s->snap_head = 0;
                s->snap_tail = active;
                s->snap_cap = (uint32_t)ncap;
            }
        }
        s->snap_tab[s->snap_tail].seq = seq;
        s->snap_tab[s->snap_tail].refs = 1u;
        s->snap_tail++;
    }
    snap->seq = seq;
    s->nsnaps++;
    *out = snap;
    return KV_OK;
}

void kv_store_unsnap(kv_store_t* s, kv_snap_t* snap)
{
    uint32_t lo, hi;
    if (!snap)
        return;
    if (!s) {
        free(snap);
        return;
    }
    lo = s->snap_head;
    hi = s->snap_tail;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (s->snap_tab[mid].seq < snap->seq)
            lo = mid + 1u;
        else if (s->snap_tab[mid].seq > snap->seq)
            hi = mid;
        else {
            if (s->snap_tab[mid].refs > 0) {
                s->snap_tab[mid].refs--;
                if (s->nsnaps > 0)
                    s->nsnaps--;
            }
            break;
        }
    }
    while (s->snap_head < s->snap_tail && s->snap_tab[s->snap_head].refs == 0)
        s->snap_head++;
    if (s->snap_head == s->snap_tail) {
        s->snap_head = 0;
        s->snap_tail = 0;
    }
    free(snap);
}

uint64_t kv_snap_seq(const kv_snap_t* snap)
{
    return snap ? snap->seq : UINT64_MAX;
}

enum { KV_ISRC_MEM = 0, KV_ISRC_SST = 1 };

typedef struct {
    int kind, valid;
    const kv_mem_t* mem;
    const kv_node_t* node;
    const kv_tab_t* tab;
    uint32_t n, at;
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
} kv_isrc_t;

struct kv_store_iter {
    const kv_store_t* store;
    kv_isrc_t* src;
    uint32_t n;
    uint64_t snap;
    uint8_t* last;
    size_t last_len, last_cap;
    uint8_t* vbuf;
    size_t vcap;
    int have_last, cur;
};

static int kv_isrc_next(kv_isrc_t* s)
{
    if (s->kind == KV_ISRC_MEM) {
        if (!s->node) {
            s->valid = 0;
            return KV_OK;
        }
        s->node = kv_node_next(s->mem, s->node);
        if (!s->node) {
            s->valid = 0;
            return KV_OK;
        }
        kv_node_read(s->node, &s->op, &s->seq);
        s->valid = 1;
        return KV_OK;
    }
    for (;;) {
        int rc;
        if (!s->it) {
            if (s->at >= s->n) {
                s->valid = 0;
                return KV_OK;
            }
            kv_sst_advise(s->tab[s->at].t, 1);
            rc = kv_sst_iter_new(s->tab[s->at].t, &s->it);
            if (rc != KV_OK)
                return rc;
        }
        rc = kv_sst_iter_next(s->it, &s->op, &s->seq);
        if (rc == KV_OK) {
            s->valid = 1;
            return KV_OK;
        }
        kv_sst_iter_free(s->it);
        s->it = NULL;
        s->at++;
        if (rc != KV_NOTFOUND) {
            s->valid = 0;
            return rc;
        }
    }
}

static int kv_isrc_init_mem(kv_isrc_t* s, const kv_mem_t* mem, const void* start, size_t start_len, uint64_t snap)
{
    s->kind = KV_ISRC_MEM;
    s->mem = mem;
    s->node = start_len ? kv_mem_seek(mem, start, start_len, snap) : kv_mem_first(mem);
    if (s->node) {
        kv_node_read(s->node, &s->op, &s->seq);
        s->valid = 1;
    }
    return KV_OK;
}

static int kv_isrc_init_sst(kv_isrc_t* s, const kv_tab_t* tab, uint32_t n, const void* start, size_t start_len,
    uint64_t snap)
{
    int rc;
    s->kind = KV_ISRC_SST;
    s->tab = tab;
    s->n = n;
    s->at = 0;
    if (!n)
        return KV_OK;
    kv_sst_advise(s->tab[0].t, 1);
    rc = kv_sst_iter_new(s->tab[0].t, &s->it);
    if (rc != KV_OK)
        return rc;
    if (start_len) {
        rc = kv_sst_iter_seek(s->it, start, start_len, snap);
        if (rc != KV_OK)
            return rc;
    }
    return kv_isrc_next(s);
}

void kv_store_iter_free(kv_store_iter_t* it)
{
    if (!it)
        return;
    if (it->src) {
        for (uint32_t i = 0; i < it->n; i++)
            kv_sst_iter_free(it->src[i].it);
    }
    free(it->src);
    free(it->last);
    free(it->vbuf);
    free(it);
}

int kv_store_iter_new(kv_store_t* s, uint64_t snap, const void* start, size_t start_len, kv_store_iter_t** out)
{
    kv_store_iter_t* it;
    uint32_t max_src;
    int rc = KV_OK;
    if (!s || !out || (!start && start_len))
        return KV_EINVAL;
    *out = NULL;
    it = (kv_store_iter_t*)calloc(1, sizeof *it);
    if (!it)
        return KV_ENOMEM;
    it->store = s;
    it->snap = snap;
    it->cur = -1;
    max_src = 2u + s->ver.lvl[0].n + (KV_LEVELS - 1u);
    it->src = (kv_isrc_t*)calloc(max_src, sizeof *it->src);
    if (!it->src) {
        kv_store_iter_free(it);
        return KV_ENOMEM;
    }
    if (kv_mem_first(s->mem))
        rc = kv_isrc_init_mem(&it->src[it->n++], s->mem, start, start_len, snap);
    if (rc == KV_OK && s->imm && kv_mem_first(s->imm))
        rc = kv_isrc_init_mem(&it->src[it->n++], s->imm, start, start_len, snap);
    for (uint32_t i = 0; rc == KV_OK && i < s->ver.lvl[0].n; i++) {
        const kv_tab_t* t = &s->ver.lvl[0].tab[i];
        if (start_len && kv_cmp(t->key + t->lo, t->hi, start, start_len) < 0)
            continue;
        rc = kv_isrc_init_sst(&it->src[it->n++], t, 1u, start, start_len, snap);
    }
    for (uint32_t l = 1; rc == KV_OK && l < KV_LEVELS; l++) {
        const kv_list_t* list = &s->ver.lvl[l];
        uint32_t idx;
        if (!list->n)
            continue;
        idx = start_len ? kv_ver_lower(list, start, start_len) : 0;
        if (idx < list->n)
            rc = kv_isrc_init_sst(&it->src[it->n++], &list->tab[idx], list->n - idx, start, start_len, snap);
    }
    if (rc != KV_OK) {
        kv_store_iter_free(it);
        return rc;
    }
    *out = it;
    return KV_OK;
}

static int kv_iter_save_key(kv_store_iter_t* it, const uint8_t* key, size_t klen)
{
    if (!it->last || klen > it->last_cap) {
        size_t cap = it->last_cap ? it->last_cap * 2u : 256u;
        uint8_t* p;
        if (cap < klen)
            cap = klen;
        p = (uint8_t*)realloc(it->last, cap);
        if (!p)
            return KV_ENOMEM;
        it->last = p;
        it->last_cap = cap;
    }
    if (klen)
        memcpy(it->last, key, klen);
    it->last_len = klen;
    it->have_last = 1;
    return KV_OK;
}

int kv_store_iter_next(kv_store_iter_t* it, kv_op_t* op)
{
    int rc;
    if (!it || !op)
        return KV_EINVAL;
    if (it->cur >= 0) {
        rc = kv_isrc_next(&it->src[it->cur]);
        it->cur = -1;
        if (rc != KV_OK)
            return rc;
    }
    for (;;) {
        int best = -1;
        kv_isrc_t* s;
        for (uint32_t i = 0; i < it->n; i++) {
            int c;
            if (!it->src[i].valid)
                continue;
            if (best < 0) {
                best = (int)i;
                continue;
            }
            c = kv_cmp(it->src[i].op.key, it->src[i].op.klen, it->src[best].op.key, it->src[best].op.klen);
            if (c < 0 || (!c && it->src[i].seq > it->src[best].seq))
                best = (int)i;
        }
        if (best < 0)
            return KV_NOTFOUND;
        s = &it->src[best];
        if (s->seq > it->snap) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        if (it->have_last && kv_cmp(s->op.key, s->op.klen, it->last, it->last_len) == 0) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        rc = kv_iter_save_key(it, s->op.key, s->op.klen);
        if (rc != KV_OK)
            return rc;
        if (s->op.type == KV_OP_DEL ||
            (it->store->ver.nrtombs &&
                kv_ver_rtomb_max_seq(it->store->ver.rtombs, it->store->ver.nrtombs, s->op.key, s->op.klen, it->snap) >
                    s->seq)) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        *op = s->op;
        if (s->op.type == KV_OP_VREF) {
            kv_vref_t vr;
            const kv_vslab_ent_t* ve;
            const uint8_t* vptr = NULL;
            if (s->op.vlen != KV_VREF_SIZE)
                return KV_ECORRUPT;
            kv_vref_decode(s->op.val, &vr);
            ve = kv_ver_find_vslab(&it->store->ver, vr.slab_num);
            if (!ve || !ve->vs)
                return KV_ECORRUPT;
            rc = kv_vslab_get(ve->vs, &vr, &it->vbuf, &it->vcap, &vptr);
            if (rc != KV_OK)
                return rc;
            op->type = KV_OP_PUT;
            op->val = vptr;
            op->vlen = vr.len;
        }
        it->cur = best;
        return KV_OK;
    }
}

int kv_store_flush(kv_store_t* s)
{
    if (!s)
        return KV_EINVAL;
    if (s->read_only)
        return KV_ERO;
    if (!s->is_disk)
        return KV_OK;
    kv_flush_wait(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    if (kv_mem_first(s->mem)) {
        int rc = kv_store_rotate(s);
        if (rc != KV_OK)
            return rc;
        kv_flush_wait(s);
    }
    kv_schedule_compact(s);
    return atomic_load_explicit(&s->failed, memory_order_acquire);
}

static int kv_mem_compact_in_place(kv_store_t* s)
{
    uint64_t min_snap = kv_min_snap(s);
    kv_mem_t* nm = kv_mem_new(kv_new_mem_seed());
    uint8_t* last = NULL;
    size_t last_len = 0, last_cap = 0;
    int have = 0, seen_le = 0;
    if (!nm)
        return KV_ENOMEM;
    for (const kv_node_t* n = kv_mem_first(s->mem); n; n = kv_node_next(s->mem, n)) {
        kv_op_t op;
        uint64_t seq;
        kv_node_read(n, &op, &seq);
        if (!have || kv_cmp(op.key, op.klen, last, last_len) != 0) {
            if (!last || op.klen > last_cap) {
                size_t ncap = op.klen ? op.klen : 1u;
                uint8_t* p = (uint8_t*)realloc(last, ncap);
                if (!p) {
                    free(last);
                    kv_mem_free(nm);
                    return KV_ENOMEM;
                }
                last = p;
                last_cap = ncap;
            }
            if (op.klen)
                memcpy(last, op.key, op.klen);
            last_len = op.klen;
            have = 1;
            seen_le = 0;
        }
        if (seen_le)
            continue;
        if (seq <= min_snap) {
            seen_le = 1;
            if (op.type == KV_OP_DEL)
                continue;
            if (s->ver.nrtombs && kv_ver_rtomb_max_seq(s->ver.rtombs, s->ver.nrtombs, last, last_len, min_snap) > seq)
                continue;
        }
        {
            uint32_t ref = kv_mem_alloc(nm, seq, &op);
            if (!ref) {
                free(last);
                kv_mem_free(nm);
                return KV_ENOMEM;
            }
            kv_mem_link(nm, ref);
        }
    }
    free(last);
    kv_mem_free(s->mem);
    s->mem = nm;
    // Prune range tombstones <= min_snap since all shadowed entries have been dropped
    {
        uint32_t keep = 0;
        for (uint32_t i = 0; i < s->ver.nrtombs; i++) {
            if (s->ver.rtombs[i].seq > min_snap) {
                s->ver.rtombs[keep++] = s->ver.rtombs[i];
            } else {
                free(s->ver.rtombs[i].key);
            }
        }
        s->ver.nrtombs = keep;
    }
    s->compactions++;
    return KV_OK;
}

static void kv_prune_rtombs_after_full_compact(kv_store_t* s, uint64_t min_snap)
{
    uint32_t keep = 0;
    for (uint32_t i = 0; i < s->ver.nrtombs; i++) {
        if (s->ver.rtombs[i].seq > min_snap)
            s->ver.rtombs[keep++] = s->ver.rtombs[i];
        else
            free(s->ver.rtombs[i].key);
    }
    s->ver.nrtombs = keep;
}

static int kv_has_fragmented_vslab(const kv_ver_t* v)
{
    for (uint32_t i = 0; i < v->nvslabs; i++) {
        if (v->vslabs[i].live_bytes < v->vslabs[i].total_bytes)
            return 1;
    }
    return 0;
}

int kv_store_compact(kv_store_t* s)
{
    int rc, bottom_rewritten = 0;
    uint32_t bottom = 1u;
    uint64_t min_snap;
    if (!s)
        return KV_EINVAL;
    if (s->read_only)
        return KV_ERO;
    if (!s->is_disk)
        return kv_mem_compact_in_place(s);
    kv_flush_wait(s);
    kv_compact_wait(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    if (kv_mem_first(s->mem)) {
        rc = kv_store_rotate(s);
        if (rc != KV_OK)
            return rc;
        kv_flush_wait(s);
    }
    kv_compact_wait(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    // Find deepest non-empty level (at least L1)
    for (uint32_t l = KV_LEVELS; l > 1u; l--) {
        if (s->ver.lvl[l - 1u].n > 0) {
            bottom = l - 1u;
            break;
        }
    }
    min_snap = kv_min_snap(s);
    // Merge all upper levels downward into bottom
    for (uint32_t l = 0; l < bottom && !atomic_load_explicit(&s->failed, memory_order_acquire); l++) {
        if (!s->ver.lvl[l].n)
            continue;
        kv_plan_t p;
        memset(&p, 0, sizeof p);
        p.level = l;
        p.up = 0;
        p.nup = s->ver.lvl[l].n;
        p.down = 0;
        p.ndown = s->ver.lvl[l + 1u].n;
        p.move = 0;
        rc = kv_compact_start_plan(s, &p, (l + 1u == bottom) ? 1 : 0);
        if (rc != KV_OK)
            return rc;
        kv_compact_wait(s);
        if (l + 1u == bottom)
            bottom_rewritten = 1;
    }
    // Rewrite bottom level if not already merged into bottom OR if newly fragmented value slabs remain
    if (!atomic_load_explicit(&s->failed, memory_order_acquire) && s->ver.lvl[bottom].n > 0 &&
        (!bottom_rewritten || kv_has_fragmented_vslab(&s->ver))) {
        kv_plan_t p;
        memset(&p, 0, sizeof p);
        p.level = bottom;
        p.up = 0;
        p.nup = s->ver.lvl[bottom].n;
        p.down = 0;
        p.ndown = 0;
        p.move = 0;
        p.force_all = 1;
        rc = kv_compact_start_plan(s, &p, 1);
        if (rc != KV_OK)
            return rc;
        kv_compact_wait(s);
    }
    if (!atomic_load_explicit(&s->failed, memory_order_acquire)) {
        // Re-check min_snap conservatively: only prune rtombs <= min(old_min_snap, current_min_snap)
        uint64_t cur_min = kv_min_snap(s);
        uint32_t before_rt = s->ver.nrtombs;
        kv_prune_rtombs_after_full_compact(s, min_snap < cur_min ? min_snap : cur_min);
        if (s->ver.nrtombs != before_rt)
            (void)kv_mark_store_dirty(s);
        s->want_compact = 0;
    }
    return atomic_load_explicit(&s->failed, memory_order_acquire);
}

static void kv_mark_all_committed(kv_ver_t* v)
{
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < v->lvl[l].n; i++)
            v->lvl[l].tab[i].committed = 1;
    }
    for (uint32_t i = 0; i < v->nvslabs; i++)
        v->vslabs[i].committed = 1;
}

// Explicit user-controlled persist: flushes, syncs unsynced .sst/.val + dir off rwlock, commits ordered A/B meta.kv
int kv_store_persist(kv_store_t* s, int full)
{
    int rc;
    uint32_t prev_slot, unlinked, nsync = 0, sync_cap = 0;
    kv_retired_t* to_sync = NULL;
    kv_meta_hdr_t prev_hdr;
    if (!s)
        return KV_EINVAL;
    if (s->read_only)
        return KV_ERO;
    if (!s->is_disk)
        return KV_OK;
    kv_flush_wait(s);
    kv_compact_wait(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    if (kv_mem_first(s->mem)) {
        rc = kv_store_rotate(s);
        if (rc != KV_OK)
            return rc;
        kv_flush_wait(s);
    }
    kv_compact_wait(s);
    if (atomic_load_explicit(&s->failed, memory_order_acquire))
        return atomic_load_explicit(&s->failed, memory_order_acquire);
    // Collect unsynced .sst/.val file numbers under rwlock, then sync them with rwlock released so readers never stall
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
            if (!s->ver.lvl[l].tab[i].synced)
                sync_cap++;
        }
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
        if (!s->ver.vslabs[i].synced)
            sync_cap++;
    }
    if (sync_cap > 0) {
        to_sync = (kv_retired_t*)malloc((size_t)sync_cap * sizeof *to_sync);
        if (!to_sync)
            return KV_ENOMEM;
        for (uint32_t l = 0; l < KV_LEVELS; l++) {
            for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
                if (!s->ver.lvl[l].tab[i].synced) {
                    to_sync[nsync].num = s->ver.lvl[l].tab[i].num;
                    to_sync[nsync].is_vslab = 0;
                    nsync++;
                }
            }
        }
        for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
            if (!s->ver.vslabs[i].synced) {
                to_sync[nsync].num = s->ver.vslabs[i].num;
                to_sync[nsync].is_vslab = 1;
                nsync++;
            }
        }
    }
    // Step 1 & 2: Sync new files + parent dir off h->rw (write_mu stays held so no other writer can enter)
    kv_unlock_w(s);
    rc = KV_OK;
    for (uint32_t i = 0; rc == KV_OK && i < nsync; i++) {
        char* p = kv_path(s->dir, to_sync[i].num, to_sync[i].is_vslab ? ".val" : ".sst");
        if (!p) {
            rc = KV_ENOMEM;
            break;
        }
        rc = kv_env_sync_file_path(s->env, p, full);
        free(p);
    }
    if (rc == KV_OK)
        rc = kv_env_sync_dir_path(s->dir, full);
    kv_lock_w(s);
    free(to_sync);
    if (rc != KV_OK) {
        atomic_store_explicit(&s->failed, rc, memory_order_release);
        return rc;
    }
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++)
            s->ver.lvl[l].tab[i].synced = 1;
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++)
        s->ver.vslabs[i].synced = 1;
    s->ver.next_num = atomic_load_explicit(&s->next_num_atomic, memory_order_relaxed);
    s->ver.seq = s->last_seq;
    prev_slot = s->man.active_slot;
    prev_hdr = s->man.hdr;
    // Step 3: Commit new Dual-Slot A/B superblock (with state barrier + superblock barrier)
    rc = kv_man_commit(&s->man, &s->ver, 1, 1, full);
    if (rc != KV_OK) {
        atomic_store_explicit(&s->failed, rc, memory_order_release);
        return rc;
    }
    kv_mark_all_committed(&s->ver);
    // Step 4: If previous slot's files are still intact on disk, clear its DIRTY bit and barrier-sync
    if (s->prev_slot_files_intact && (prev_hdr.flags & KV_HDR_DIRTY)) {
        (void)kv_man_clear_slot_dirty(&s->man, prev_slot, &prev_hdr);
        (void)kv_env_sync_fd(s->man.fd, full);
    }
    // Step 5: Unlink retired files ONLY AFTER new clean meta.kv slot is durable
    unlinked = kv_retire_unlink_all(s);
    if (unlinked && full)
        (void)kv_env_sync_dir_path(s->dir, 1);
    s->dirty_since_persist = 0;
    s->prev_slot_files_intact = 1;
    s->persist_count++;
    return KV_OK;
}

int kv_store_verify(kv_store_t* s)
{
    uint8_t* vscratch = NULL;
    size_t vscap = 0;
    int rc;
    if (!s)
        return KV_EINVAL;
    if (!s->is_disk)
        return KV_OK;
    // Strictly read-only: NEVER drain background channels under shared rdlock!
    rc = atomic_load_explicit(&s->failed, memory_order_acquire);
    if (rc)
        return rc;
    rc = kv_man_verify(&s->man);
    if (rc != KV_OK)
        return rc;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
            kv_sst_t* t = s->ver.lvl[l].tab[i].t;
            rc = kv_sst_verify(t);
            if (rc != KV_OK) {
                free(vscratch);
                return rc;
            }
            // Verify referential + CRC integrity of every KV_OP_VREF pointing into active value slabs
            {
                kv_sst_iter_t* it = NULL;
                kv_op_t op;
                uint64_t seq;
                rc = kv_sst_iter_new(t, &it);
                if (rc != KV_OK) {
                    free(vscratch);
                    return rc;
                }
                while ((rc = kv_sst_iter_next(it, &op, &seq)) == KV_OK) {
                    if (op.type == KV_OP_VREF) {
                        kv_vref_t vr;
                        const kv_vslab_ent_t* ve;
                        const uint8_t* vptr = NULL;
                        if (op.vlen != KV_VREF_SIZE) {
                            rc = KV_ECORRUPT;
                            break;
                        }
                        kv_vref_decode(op.val, &vr);
                        ve = kv_ver_find_vslab(&s->ver, vr.slab_num);
                        if (!ve || !ve->vs) {
                            rc = KV_ECORRUPT;
                            break;
                        }
                        rc = kv_vslab_get(ve->vs, &vr, &vscratch, &vscap, &vptr);
                        if (rc != KV_OK)
                            break;
                    }
                }
                kv_sst_iter_free(it);
                if (rc != KV_NOTFOUND) {
                    free(vscratch);
                    return rc;
                }
            }
        }
    }
    free(vscratch);
    for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
        rc = kv_vslab_verify(s->ver.vslabs[i].vs);
        if (rc != KV_OK)
            return rc;
    }
    return KV_OK;
}

void kv_store_evict_cold(kv_store_t* s)
{
    if (!s || !s->is_disk)
        return;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++)
            kv_sst_evict_cold(s->ver.lvl[l].tab[i].t);
    }
    for (uint32_t i = 0; i < s->ver.nvslabs; i++)
        kv_vslab_evict_cold(s->ver.vslabs[i].vs);
}

void kv_store_info(kv_store_t* s, kv_store_info_t* out)
{
    if (!s || !out)
        return;
    kv_drain_channels(s);
    memset(out, 0, sizeof *out);
    out->is_disk = s->is_disk;
    out->read_only = s->read_only;
    out->partition_size = s->partition_size;
    out->meta_partition_size = s->meta_partition_size;
    out->max_resident_bytes = s->max_resident_bytes;
    out->last_seq = s->last_seq;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        out->level_tables[l] = s->ver.lvl[l].n;
        out->tables += s->ver.lvl[l].n;
        for (uint32_t i = 0; i < s->ver.lvl[l].n; i++) {
            const kv_tab_t* t = &s->ver.lvl[l].tab[i];
            out->table_entries += t->entries;
            out->table_bytes += t->bytes;
            if (t->t) {
                out->mapped_bytes += kv_sst_mapped_bytes(t->t);
                out->resident_bytes += kv_sst_resident_bytes(t->t);
            }
        }
    }
    out->vslabs = s->ver.nvslabs;
    for (uint32_t i = 0; i < s->ver.nvslabs; i++) {
        const kv_vslab_ent_t* ve = &s->ver.vslabs[i];
        out->vslab_bytes += ve->file_bytes;
        out->vslab_live_bytes += ve->live_bytes;
        if (ve->vs) {
            out->mapped_bytes += kv_vslab_mapped_bytes(ve->vs);
            out->resident_bytes += kv_vslab_resident_bytes(ve->vs);
        }
    }
    out->range_tombstones = s->ver.nrtombs;
    out->manifest_bytes = s->is_disk ? s->man.file_bytes : 0u;
    out->disk_bytes = out->table_bytes + out->vslab_bytes + out->manifest_bytes;
    out->flushes = s->flushes;
    out->compactions = s->compactions;
    out->moves = s->moves;
    out->stalls = s->stalls;
    out->flush_written = s->flush_written;
    out->compact_written = s->compact_written;
    out->vslab_gc_written = s->vslab_gc_written;
    out->snapshots = s->nsnaps;
    out->persist_count = s->persist_count;
    out->mem_bytes = kv_mem_bytes(s->mem);
    out->flushing = s->flush_busy;
    out->compacting = s->compact_busy;
}

int kv_store_close(kv_store_t* s)
{
    int rc = KV_OK;
    if (!s)
        return KV_OK;
    s->unlock_w = NULL;
    s->lock_w = NULL;
    s->lock_ud = NULL;
    if (s->is_disk) {
        kv_flush_wait(s);
        kv_compact_wait(s);
        if (!s->read_only && !atomic_load_explicit(&s->failed, memory_order_acquire)) {
            if (kv_mem_first(s->mem)) {
                rc = kv_store_rotate(s);
                if (rc == KV_OK)
                    kv_flush_wait(s);
            }
            kv_compact_wait(s);
            if (rc == KV_OK && !atomic_load_explicit(&s->failed, memory_order_acquire) &&
                (s->dirty_since_persist || (s->man.hdr.flags & KV_HDR_DIRTY))) {
                uint32_t prev_slot = s->man.active_slot;
                kv_meta_hdr_t prev_hdr = s->man.hdr;
                s->ver.next_num = atomic_load_explicit(&s->next_num_atomic, memory_order_relaxed);
                s->ver.seq = s->last_seq;
                // Clean close writes clean A/B slot WITHOUT hard fsync (OS decides; persist({full:true}) is user-only)
                rc = kv_man_commit(&s->man, &s->ver, 1, 0, 0);
                if (rc == KV_OK) {
                    kv_mark_all_committed(&s->ver);
                    if (s->prev_slot_files_intact && (prev_hdr.flags & KV_HDR_DIRTY))
                        (void)kv_man_clear_slot_dirty(&s->man, prev_slot, &prev_hdr);
                    (void)kv_retire_unlink_all(s);
                }
            }
        }
        if (atomic_load_explicit(&s->failed, memory_order_acquire) && rc == KV_OK)
            rc = KV_EFAILED;
    }
    kv_store_free(s);
    return rc;
}
