#include "mds-interner.h"

#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_IN_SIMD_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_IN_SIMD_SSE2 1
#endif

#define MDS_IN_RT_MAGIC 0x4D444952u
#define MDS_IN_HDR_OFF 64u
#define MDS_IN_CTRL_EMPTY 0x80u

// 80-byte 16-way SwissTable group block: 16B ctrl + 64B ids (fits in single cache line!)
typedef struct {
    uint8_t ctrl[16];
    uint32_t ids[16];
} mds_in_hblk_t;

_Static_assert(sizeof(mds_in_hblk_t) == 80, "mds_in_hblk_t must be 80 bytes");

typedef struct {
    uint32_t magic;
    uint32_t id_parts;
    uint32_t id_cap;
    uint32_t hash_parts;
    uint32_t hash_cap;
    uint32_t str_parts;
    uint32_t str_cap;
    uint32_t flags;
} mds_in_rt_hdr_t;

_Static_assert(sizeof(mds_in_rt_hdr_t) == 32, "mds_in_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_in_rt_hdr_t* hdr;
    uint32_t* id_pids;
    uint32_t* hash_pids;
    uint32_t* str_pids;
    size_t off_ipids;
    size_t off_hpids;
    size_t off_spids;
    size_t total_bytes;
} mds_in_rt_t;

static inline mds_intern_smeta_t* mds_in_sm(intn_store_t* st)
{
    return (mds_intern_smeta_t*)intn_store_smeta(st);
}

static inline const mds_intern_smeta_t* mds_in_sm_const(const intn_store_t* st)
{
    return (const mds_intern_smeta_t*)intn_store_smeta_const(st);
}

static inline uint32_t mds_in_expected_iepp(const intn_store_t* st)
{
    uint32_t psize = intn_store_part_size(st);
    return (psize > MDS_IN_HDR_OFF) ? ((psize - MDS_IN_HDR_OFF) >> 4) : 0u;
}

static inline uint32_t mds_in_hbshift(const intn_store_t* st)
{
    return intn_store_part_shift(st) - 7u;
}

static inline uint32_t mds_in_expected_hepp(const intn_store_t* st)
{
    return 1u << (mds_in_hbshift(st) + 4u);
}

static inline uint8_t mds_in_h2(uint64_t h)
{
    return (uint8_t)((h >> 57) & 0x7Fu);
}

static inline intn_dpart_hdr_t* mds_in_dhdr(void* pbase)
{
    return (intn_dpart_hdr_t*)pbase;
}

static inline const intn_dpart_hdr_t* mds_in_dhdr_const(const void* pbase)
{
    return (const intn_dpart_hdr_t*)pbase;
}

static inline mds_intern_id_rec_t* mds_in_recs_ptr(void* pbase)
{
    return (mds_intern_id_rec_t*)(void*)((uint8_t*)pbase + MDS_IN_HDR_OFF);
}

static inline const mds_intern_id_rec_t* mds_in_recs_const(const void* pbase)
{
    return (const mds_intern_id_rec_t*)(const void*)((const uint8_t*)pbase + MDS_IN_HDR_OFF);
}

static inline mds_in_hblk_t* mds_in_hblks_ptr(void* pbase)
{
    return (mds_in_hblk_t*)(void*)((uint8_t*)pbase + MDS_IN_HDR_OFF);
}

static inline const mds_in_hblk_t* mds_in_hblks_const(const void* pbase)
{
    return (const mds_in_hblk_t*)(const void*)((const uint8_t*)pbase + MDS_IN_HDR_OFF);
}

static void mds_in_init_dpart(intn_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    intn_dpart_hdr_t* dh = mds_in_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = INTN_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)INTN_KIND_INTERNER;
    dh->used_bytes = used_bytes;
    intn_part_set_used(st, pid, used_bytes);
}

static int mds_in_dpart_valid(const intn_store_t* st, uint32_t pid, const void* pbase)
{
    const intn_dpart_hdr_t* dh = mds_in_dhdr_const(pbase);
    uint32_t psize = intn_store_part_size(st);
    return dh->magic == INTN_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)INTN_KIND_INTERNER
        && dh->used_bytes >= MDS_IN_HDR_OFF && dh->used_bytes <= psize;
}

static int mds_in_rt_layout(uint32_t icap, uint32_t hcap, uint32_t scap, mds_in_rt_t* out)
{
    if (icap > (1u << 24) || hcap > (1u << 24) || scap > (1u << 24))
        return INTN_ERR_FULL;
    size_t off_i = sizeof(mds_in_rt_hdr_t);
    size_t off_h = off_i + (size_t)icap * sizeof(uint32_t);
    size_t off_s = off_h + (size_t)hcap * sizeof(uint32_t);
    size_t tot = off_s + (size_t)scap * sizeof(uint32_t);
    memset(out, 0, sizeof(*out));
    out->off_ipids = off_i;
    out->off_hpids = off_h;
    out->off_spids = off_s;
    out->total_bytes = tot;
    return INTN_OK;
}

static inline int mds_in_rt_bind(void* base, size_t rlen, mds_in_rt_t* out)
{
    if (__builtin_expect(!base || rlen < sizeof(mds_in_rt_hdr_t), 0))
        return INTN_ERR_CORRUPT;
    mds_in_rt_hdr_t* h = (mds_in_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_IN_RT_MAGIC || h->flags != 0u
            || h->id_parts > h->id_cap || h->hash_parts > h->hash_cap || h->str_parts > h->str_cap, 0))
        return INTN_ERR_CORRUPT;
    if (mds_in_rt_layout(h->id_cap, h->hash_cap, h->str_cap, out) != INTN_OK || out->total_bytes > rlen)
        return INTN_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->id_pids = (uint32_t*)(void*)(p + out->off_ipids);
    out->hash_pids = (uint32_t*)(void*)(p + out->off_hpids);
    out->str_pids = (uint32_t*)(void*)(p + out->off_spids);
    return INTN_OK;
}

static inline int mds_in_rt_get(intn_store_t* st, mds_in_rt_t* out)
{
    size_t rlen = 0u;
    void* base = intn_store_routing_ptr(st, &rlen);
    return mds_in_rt_bind(base, rlen, out);
}

static inline int mds_in_rt_get_const(const intn_store_t* st, mds_in_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = intn_store_routing_ptr_const(st, &rlen);
    return mds_in_rt_bind((void*)(uintptr_t)base, rlen, out);
}

static int mds_in_rt_ensure(intn_store_t* st, uint32_t min_ip, uint32_t min_hp, uint32_t min_sp)
{
    mds_in_rt_t cur;
    int rc = mds_in_rt_get(st, &cur);
    if (rc != INTN_OK)
        return rc;
    uint32_t nic = cur.hdr->id_cap;
    uint32_t nhc = cur.hdr->hash_cap;
    uint32_t nsc = cur.hdr->str_cap;
    if (min_ip <= nic && min_hp <= nhc && min_sp <= nsc)
        return INTN_OK;
    if (nic == 0u)
        nic = 4u;
    while (nic < min_ip) {
        if (nic >= (1u << 24))
            return INTN_ERR_FULL;
        nic <<= 1;
    }
    if (nhc == 0u)
        nhc = 4u;
    while (nhc < min_hp) {
        if (nhc >= (1u << 24))
            return INTN_ERR_FULL;
        nhc <<= 1;
    }
    if (nsc == 0u)
        nsc = 4u;
    while (nsc < min_sp) {
        if (nsc >= (1u << 24))
            return INTN_ERR_FULL;
        nsc <<= 1;
    }

    mds_in_rt_t nlay;
    rc = mds_in_rt_layout(nic, nhc, nsc, &nlay);
    if (rc != INTN_OK)
        return rc;
    uint8_t* tmp = (uint8_t*)calloc(1u, nlay.total_bytes);
    if (!tmp)
        return INTN_ERR_OOM;
    mds_in_rt_hdr_t* nh = (mds_in_rt_hdr_t*)(void*)tmp;
    nh->magic = MDS_IN_RT_MAGIC;
    nh->id_parts = cur.hdr->id_parts;
    nh->id_cap = nic;
    nh->hash_parts = cur.hdr->hash_parts;
    nh->hash_cap = nhc;
    nh->str_parts = cur.hdr->str_parts;
    nh->str_cap = nsc;
    if (cur.hdr->id_parts > 0u)
        memcpy(tmp + nlay.off_ipids, cur.id_pids, (size_t)cur.hdr->id_parts * sizeof(uint32_t));
    if (cur.hdr->hash_parts > 0u)
        memcpy(tmp + nlay.off_hpids, cur.hash_pids, (size_t)cur.hdr->hash_parts * sizeof(uint32_t));
    if (cur.hdr->str_parts > 0u)
        memcpy(tmp + nlay.off_spids, cur.str_pids, (size_t)cur.hdr->str_parts * sizeof(uint32_t));

    rc = intn_store_routing_resize(st, nlay.total_bytes);
    if (rc != INTN_OK) {
        free(tmp);
        return rc;
    }
    memcpy(intn_store_routing_ptr(st, NULL), tmp, nlay.total_bytes);
    free(tmp);
    intn_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
    return INTN_OK;
}

static inline uint32_t mds_in_match_byte(const uint8_t ctrl[16], uint8_t target)
{
#if defined(MDS_IN_SIMD_NEON)
    static const uint8_t bit_mask[16] = {
        1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u,
        1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u,
    };
    uint8x16_t v = vld1q_u8(ctrl);
    uint8x16_t cmp = vceqq_u8(v, vdupq_n_u8(target));
    uint8x16_t m = vandq_u8(cmp, vld1q_u8(bit_mask));
    return (uint32_t)vaddv_u8(vget_low_u8(m)) | ((uint32_t)vaddv_u8(vget_high_u8(m)) << 8);
#elif defined(MDS_IN_SIMD_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)(const void*)ctrl);
    return (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_set1_epi8((char)target)));
#else
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if (ctrl[i] == target)
            mask |= (1u << i);
    }
    return mask;
#endif
}

static inline void mds_in_id_loc(uint32_t id, uint32_t iepp, uint64_t inv, uint32_t* out_pi, uint32_t* out_off)
{
    uint32_t pi = intn_fastdiv32_q(id, iepp, inv);
    *out_pi = pi;
    *out_off = id - pi * iepp;
}

static int mds_in_read_id(intn_store_t* st, const mds_in_rt_t* rt, uint32_t id, mds_intern_id_rec_t* out)
{
    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    if (__builtin_expect(id >= sm->size || sm->id_epp == 0u, 0))
        return INTN_ERR_CORRUPT;
    uint32_t pi = 0u, off = 0u;
    mds_in_id_loc(id, sm->id_epp, intn_fastdiv32_inv(sm->id_epp), &pi, &off);
    if (__builtin_expect(pi >= rt->hdr->id_parts, 0))
        return INTN_ERR_CORRUPT;
    uint32_t pid = rt->id_pids[pi];
    const void* pbase = NULL;
    int rc = intn_part_acquire_ro(st, pid, &pbase);
    if (rc != INTN_OK)
        return rc;
    *out = mds_in_recs_const(pbase)[off];
    intn_part_release_ro(st, pid);
    return INTN_OK;
}

static int mds_in_write_id(intn_store_t* st, const mds_in_rt_t* rt, uint32_t id, const mds_intern_id_rec_t* rec)
{
    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    if (__builtin_expect(sm->id_epp == 0u, 0))
        return INTN_ERR_CORRUPT;
    uint32_t pi = 0u, off = 0u;
    mds_in_id_loc(id, sm->id_epp, intn_fastdiv32_inv(sm->id_epp), &pi, &off);
    if (__builtin_expect(pi >= rt->hdr->id_parts, 0))
        return INTN_ERR_CORRUPT;
    uint32_t pid = rt->id_pids[pi];
    void* pbase = NULL;
    int rc = intn_part_acquire_rw(st, pid, &pbase);
    if (rc != INTN_OK)
        return rc;
    mds_in_recs_ptr(pbase)[off] = *rec;
    uint32_t end_b = MDS_IN_HDR_OFF + (off + 1u) * (uint32_t)sizeof(mds_intern_id_rec_t);
    intn_dpart_hdr_t* dh = mds_in_dhdr(pbase);
    if (end_b > dh->used_bytes) {
        dh->used_bytes = end_b;
        intn_part_set_used(st, pid, end_b);
    }
    intn_part_release_rw(st, pid, 1);
    return INTN_OK;
}

// Allocate demand-paged 80B SwissTable hash partitions (only initializes blocks in cap!)
static int mds_in_alloc_htable(intn_store_t* st, uint32_t cap, uint32_t* out_hp, uint32_t** out_pids)
{
    uint32_t total_g = cap >> 4;
    uint32_t bsh = mds_in_hbshift(st);
    uint32_t bpp = 1u << bsh;
    uint32_t hp = (total_g + bpp - 1u) >> bsh;
    uint32_t* pids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    if (!pids)
        return INTN_ERR_OOM;
    for (uint32_t i = 0u; i < hp; i++) {
        uint32_t pid = INTN_INVALID_ID;
        int rc = intn_part_alloc(st, INTN_PART_ACTIVE, &pid);
        if (rc != INTN_OK) {
            for (uint32_t j = 0u; j < i; j++)
                (void)intn_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        void* pbase = NULL;
        rc = intn_part_acquire_rw(st, pid, &pbase);
        if (rc != INTN_OK) {
            (void)intn_part_free(st, pid);
            for (uint32_t j = 0u; j < i; j++)
                (void)intn_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        uint32_t rem = total_g - (i << bsh);
        uint32_t take = rem < bpp ? rem : bpp;
        uint32_t used_b = MDS_IN_HDR_OFF + take * (uint32_t)sizeof(mds_in_hblk_t);
        mds_in_init_dpart(st, pid, pbase, used_b);
        mds_in_hblk_t* blks = mds_in_hblks_ptr(pbase);
        for (uint32_t g = 0u; g < take; g++)
            memset(blks[g].ctrl, MDS_IN_CTRL_EMPTY, 16u);
        intn_part_release_rw(st, pid, 1);
        pids[i] = pid;
    }
    *out_hp = hp;
    *out_pids = pids;
    return INTN_OK;
}

static int mds_in_htable_insert_fresh(intn_store_t* st, const uint32_t* hpids, uint32_t hp, uint32_t cap,
    uint64_t h, uint32_t id)
{
    uint32_t ng = cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_in_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint8_t h2 = mds_in_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (hpi >= hp)
            return INTN_ERR_CORRUPT;
        void* base = NULL;
        int rc = intn_part_acquire_rw(st, hpids[hpi], &base);
        if (rc != INTN_OK)
            return rc;
        mds_in_hblk_t* blk = &mds_in_hblks_ptr(base)[g & bmask];
        uint32_t em = mds_in_match_byte(blk->ctrl, MDS_IN_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t s = (uint32_t)__builtin_ctz(em);
            blk->ctrl[s] = h2;
            blk->ids[s] = id;
            intn_part_release_rw(st, hpids[hpi], 1);
            return INTN_OK;
        }
        intn_part_release_rw(st, hpids[hpi], 0);
        g = (g + 1u) & gmask;
    }
    return INTN_ERR_FULL;
}

// Rehash sequentially from ID records + string arena (0 old-hash touches!)
static int mds_in_rehash(intn_store_t* st, uint32_t new_cap)
{
    mds_intern_smeta_t* sm = mds_in_sm(st);
    uint32_t old_hp = sm->hash_parts;
    uint32_t ip = sm->id_parts;
    uint32_t iepp = sm->id_epp;
    uint32_t n = sm->size;
    uint32_t psize = intn_store_part_size(st);

    mds_in_rt_t rt;
    int rc = mds_in_rt_get(st, &rt);
    if (rc != INTN_OK)
        return rc;

    uint32_t* old_hpids = old_hp ? (uint32_t*)malloc((size_t)old_hp * sizeof(uint32_t)) : NULL;
    if (old_hp && !old_hpids)
        return INTN_ERR_OOM;
    if (old_hp > 0u)
        memcpy(old_hpids, rt.hash_pids, (size_t)old_hp * sizeof(uint32_t));

    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    rc = mds_in_alloc_htable(st, new_cap, &new_hp, &new_hpids);
    if (rc != INTN_OK) {
        free(old_hpids);
        return rc;
    }

    uint32_t new_ng = new_cap >> 4;
    uint32_t new_gmask = new_ng - 1u;
    intn_part_rc_t src;
    intn_part_rc_init(&src, st);

    void* single_h = NULL;
    if (n > 0u && new_hp == 1u) {
        rc = intn_part_acquire_rw(st, new_hpids[0], &single_h);
        if (rc == INTN_OK && !single_h)
            rc = INTN_ERR_CORRUPT;
    }
    mds_in_hblk_t* nblks = single_h ? mds_in_hblks_ptr(single_h) : NULL;

    for (uint32_t pi = 0u; pi < ip && rc == INTN_OK; pi++) {
        uint32_t base_id = pi * iepp;
        if (base_id >= n)
            break;
        uint32_t take = n - base_id;
        if (take > iepp)
            take = iepp;
        const void* ipb = NULL;
        rc = intn_part_acquire_ro(st, rt.id_pids[pi], &ipb);
        if (rc != INTN_OK)
            break;
        const mds_intern_id_rec_t* recs = mds_in_recs_const(ipb);
        for (uint32_t loc = 0u; loc < take && rc == INTN_OK; loc++) {
            uint64_t h = 0u;
            if (recs[loc].len == 0u) {
                h = intn_hash_bytes("", 0u);
            } else {
                if (recs[loc].off < MDS_IN_HDR_OFF || (uint64_t)recs[loc].off + recs[loc].len > psize) {
                    rc = INTN_ERR_CORRUPT;
                    break;
                }
                rc = intn_part_rc_pin(&src, recs[loc].part_id);
                if (rc != INTN_OK)
                    break;
                h = intn_hash_bytes((const uint8_t*)src.base + recs[loc].off, recs[loc].len);
            }
            uint32_t id = base_id + loc;
            if (nblks) {
                uint8_t h2 = mds_in_h2(h);
                uint32_t dg = (uint32_t)h & new_gmask;
                uint32_t step = 0u;
                for (; step < new_ng; step++) {
                    uint32_t em = mds_in_match_byte(nblks[dg].ctrl, MDS_IN_CTRL_EMPTY);
                    if (em != 0u) {
                        uint32_t ds = (uint32_t)__builtin_ctz(em);
                        nblks[dg].ctrl[ds] = h2;
                        nblks[dg].ids[ds] = id;
                        break;
                    }
                    dg = (dg + 1u) & new_gmask;
                }
                if (step >= new_ng)
                    rc = INTN_ERR_CORRUPT;
            } else {
                rc = mds_in_htable_insert_fresh(st, new_hpids, new_hp, new_cap, h, id);
            }
        }
        intn_part_release_ro(st, rt.id_pids[pi]);
    }
    if (single_h)
        intn_part_release_rw(st, new_hpids[0], rc == INTN_OK);
    intn_part_rc_done(&src);

    if (rc == INTN_OK)
        rc = mds_in_rt_ensure(st, ip, new_hp, mds_in_sm_const(st)->str_parts);
    if (rc != INTN_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)intn_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(old_hpids);
        return rc;
    }

    rc = mds_in_rt_get(st, &rt);
    if (rc != INTN_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)intn_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(old_hpids);
        return rc;
    }
    memcpy(rt.hash_pids, new_hpids, (size_t)new_hp * sizeof(uint32_t));
    rt.hdr->hash_parts = new_hp;
    intn_store_mark_routing_dirty(st, 0u, rt.off_hpids + (size_t)new_hp * sizeof(uint32_t));

    sm = mds_in_sm(st);
    sm->hash_parts = new_hp;
    sm->hash_cap = new_cap;
    intn_store_mark_meta_dirty(st);
    for (uint32_t i = 0u; i < old_hp; i++)
        (void)intn_part_free(st, old_hpids[i]);
    free(new_hpids);
    free(old_hpids);
    return INTN_OK;
}

int mds_intern_init(intn_store_t* st)
{
    if (!st)
        return INTN_ERR_INVALID;
    mds_intern_smeta_t* sm = mds_in_sm(st);
    if (sm->magic == MDS_INTERN_MAGIC)
        return INTN_OK;
    if (intn_store_is_readonly(st))
        return INTN_ERR_RDONLY;

    uint32_t id_epp = mds_in_expected_iepp(st);
    uint32_t hash_epp = mds_in_expected_hepp(st);
    uint32_t init_cap = 64u;

    mds_in_rt_t lay;
    int rc = mds_in_rt_layout(4u, 4u, 4u, &lay);
    if (rc != INTN_OK)
        return rc;
    rc = intn_store_routing_resize(st, lay.total_bytes);
    if (rc != INTN_OK)
        return rc;
    void* rbase = intn_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_in_rt_hdr_t* rh = (mds_in_rt_hdr_t*)rbase;
    rh->magic = MDS_IN_RT_MAGIC;
    rh->id_cap = 4u;
    rh->hash_cap = 4u;
    rh->str_cap = 4u;

    uint32_t id_pid = INTN_INVALID_ID;
    rc = intn_part_alloc(st, INTN_PART_ACTIVE, &id_pid);
    if (rc != INTN_OK)
        return rc;
    void* ibase = NULL;
    rc = intn_part_acquire_rw(st, id_pid, &ibase);
    if (rc != INTN_OK) {
        (void)intn_part_free(st, id_pid);
        return rc;
    }
    mds_in_init_dpart(st, id_pid, ibase, MDS_IN_HDR_OFF);
    intn_part_release_rw(st, id_pid, 1);

    uint32_t hp = 0u;
    uint32_t* hpids = NULL;
    rc = mds_in_alloc_htable(st, init_cap, &hp, &hpids);
    if (rc != INTN_OK) {
        (void)intn_part_free(st, id_pid);
        return rc;
    }

    mds_in_rt_t rt;
    rc = mds_in_rt_get(st, &rt);
    if (rc != INTN_OK) {
        (void)intn_part_free(st, id_pid);
        for (uint32_t i = 0u; i < hp; i++)
            (void)intn_part_free(st, hpids[i]);
        free(hpids);
        return rc;
    }
    rt.hdr->id_parts = 1u;
    rt.hdr->hash_parts = hp;
    rt.hdr->str_parts = 0u;
    rt.id_pids[0] = id_pid;
    memcpy(rt.hash_pids, hpids, (size_t)hp * sizeof(uint32_t));
    free(hpids);
    intn_store_mark_routing_dirty(st, 0u, rt.total_bytes);

    sm = mds_in_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_INTERN_MAGIC;
    sm->size = 0u;
    sm->id_parts = 1u;
    sm->id_epp = id_epp;
    sm->hash_parts = hp;
    sm->hash_epp = hash_epp;
    sm->hash_cap = init_cap;
    sm->active_str_part = INTN_INVALID_ID;
    sm->active_str_off = MDS_IN_HDR_OFF;
    sm->str_parts = 0u;
    intn_store_mark_meta_dirty(st);
    return INTN_OK;
}

int mds_intern_validate_open(intn_store_t* st)
{
    if (!st)
        return INTN_ERR_CORRUPT;
    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    uint32_t psize = intn_store_part_size(st);
    uint32_t exp_iepp = mds_in_expected_iepp(st);
    uint32_t exp_hepp = mds_in_expected_hepp(st);
    if (sm->magic != MDS_INTERN_MAGIC || exp_iepp == 0u || sm->id_epp != exp_iepp || sm->hash_epp != exp_hepp
        || sm->hash_cap < 16u || sm->hash_cap > (1u << 30) || !intn_is_pow2_u32(sm->hash_cap)
        || sm->size >= sm->hash_cap)
        return INTN_ERR_CORRUPT;
    if ((uint64_t)sm->size > (uint64_t)sm->id_parts * (uint64_t)sm->id_epp)
        return INTN_ERR_CORRUPT;
    uint32_t bsh = mds_in_hbshift(st);
    uint32_t bpp = 1u << bsh;
    uint32_t exp_hp = ((sm->hash_cap >> 4) + bpp - 1u) >> bsh;
    if (sm->hash_parts != exp_hp)
        return INTN_ERR_CORRUPT;
    if (sm->active_str_off < MDS_IN_HDR_OFF || sm->active_str_off > psize)
        return INTN_ERR_CORRUPT;

    mds_in_rt_t rt;
    if (mds_in_rt_get_const(st, &rt) != INTN_OK)
        return INTN_ERR_CORRUPT;
    if (rt.hdr->id_parts != sm->id_parts || rt.hdr->hash_parts != sm->hash_parts || rt.hdr->str_parts != sm->str_parts)
        return INTN_ERR_CORRUPT;

    uint32_t pcnt = intn_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return INTN_ERR_OOM;

    const uint32_t* lists[3] = { rt.id_pids, rt.hash_pids, rt.str_pids };
    uint32_t counts[3] = { sm->id_parts, sm->hash_parts, sm->str_parts };
    int active_str_ok = (sm->active_str_part == INTN_INVALID_ID);
    for (int k = 0; k < 3; k++) {
        for (uint32_t i = 0u; i < counts[k]; i++) {
            uint32_t pid = lists[k][i];
            if (pid >= pcnt || seen[pid]) {
                free(seen);
                return INTN_ERR_CORRUPT;
            }
            seen[pid] = 1u;
            if (k == 2 && pid == sm->active_str_part)
                active_str_ok = 1;
            const intn_part_entry_t* pe = intn_store_part_entry_const(st, pid);
            if (!pe || (pe->flags & INTN_PART_FREE) != 0u) {
                free(seen);
                return INTN_ERR_CORRUPT;
            }
            const void* pbase = NULL;
            int rc = intn_part_acquire_ro(st, pid, &pbase);
            if (rc != INTN_OK) {
                free(seen);
                return rc;
            }
            int ok = mds_in_dpart_valid(st, pid, pbase);
            intn_part_release_ro(st, pid);
            if (!ok) {
                free(seen);
                return INTN_ERR_CORRUPT;
            }
        }
    }
    free(seen);
    return active_str_ok ? INTN_OK : INTN_ERR_CORRUPT;
}

static int mds_in_probe(intn_store_t* st, const mds_in_rt_t* rt, const char* s, size_t len, uint64_t h,
    uint32_t* out_id, uint32_t* out_slot, int* out_found)
{
    *out_found = 0;
    if (out_slot)
        *out_slot = INTN_INVALID_ID;
    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u || sm->id_epp == 0u)
        return INTN_ERR_CORRUPT;
    uint32_t ng = sm->hash_cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_in_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint32_t iepp = sm->id_epp;
    uint64_t iinv = intn_fastdiv32_inv(iepp);
    uint32_t psize = intn_store_part_size(st);
    uint8_t h2 = mds_in_h2(h);
    uint32_t h32 = (uint32_t)h;
    uint32_t g = (uint32_t)h & gmask;

    intn_part_rc_t hrc, irc, src;
    intn_part_rc_init(&hrc, st);
    intn_part_rc_init(&irc, st);
    intn_part_rc_init(&src, st);
    int rc = INTN_OK;

    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (__builtin_expect(hpi >= rt->hdr->hash_parts, 0)) {
            rc = INTN_ERR_CORRUPT;
            break;
        }
        rc = intn_part_rc_pin(&hrc, rt->hash_pids[hpi]);
        if (rc != INTN_OK)
            break;
        const mds_in_hblk_t* blk = &mds_in_hblks_const(hrc.base)[g & bmask];
        uint32_t mm = mds_in_match_byte(blk->ctrl, h2);
        while (mm != 0u) {
            uint32_t sl = (uint32_t)__builtin_ctz(mm);
            mm &= mm - 1u;
            uint32_t id = blk->ids[sl];
            uint32_t ipi = 0u, iloc = 0u;
            mds_in_id_loc(id, iepp, iinv, &ipi, &iloc);
            if (__builtin_expect(id >= sm->size || ipi >= rt->hdr->id_parts, 0)) {
                rc = INTN_ERR_CORRUPT;
                goto done;
            }
            rc = intn_part_rc_pin(&irc, rt->id_pids[ipi]);
            if (rc != INTN_OK)
                goto done;
            mds_intern_id_rec_t rec = mds_in_recs_const(irc.base)[iloc];
            if (rec.hash32 != h32 || rec.len != len)
                continue;
            if (len == 0u) {
                if (out_id)
                    *out_id = id;
                *out_found = 1;
                goto done;
            }
            if (__builtin_expect(rec.off < MDS_IN_HDR_OFF || (uint64_t)rec.off + (uint64_t)rec.len > psize, 0)) {
                rc = INTN_ERR_CORRUPT;
                goto done;
            }
            rc = intn_part_rc_pin(&src, rec.part_id);
            if (rc != INTN_OK)
                goto done;
            if (memcmp((const uint8_t*)src.base + rec.off, s, len) == 0) {
                if (out_id)
                    *out_id = id;
                *out_found = 1;
                goto done;
            }
        }
        uint32_t em = mds_in_match_byte(blk->ctrl, MDS_IN_CTRL_EMPTY);
        if (em != 0u) {
            if (out_slot)
                *out_slot = (g << 4) | (uint32_t)__builtin_ctz(em);
            break;
        }
        g = (g + 1u) & gmask;
    }

done:
    intn_part_rc_done(&src);
    intn_part_rc_done(&irc);
    intn_part_rc_done(&hrc);
    return rc;
}

int mds_intern_lookup(intn_store_t* st, const char* s, size_t len, uint32_t* out_id, int* out_found)
{
    if (!st || !out_found || (!s && len > 0u))
        return INTN_ERR_INVALID;
    *out_found = 0;
    if (mds_in_sm_const(st)->size == 0u)
        return INTN_OK;
    mds_in_rt_t rt;
    int rc = mds_in_rt_get_const(st, &rt);
    if (rc != INTN_OK)
        return rc;
    uint64_t h = intn_hash_bytes(s, len);
    return mds_in_probe(st, &rt, s, len, h, out_id, NULL, out_found);
}

int mds_intern_intern(intn_store_t* st, const char* s, size_t len, uint32_t* out_id)
{
    if (!st || !out_id || (!s && len > 0u))
        return INTN_ERR_INVALID;
    if (intn_store_is_readonly(st))
        return INTN_ERR_RDONLY;
    uint32_t psize = intn_store_part_size(st);
    if (len > psize - MDS_IN_HDR_OFF)
        return INTN_ERR_FULL;

    mds_in_rt_t rt;
    int rc = mds_in_rt_get(st, &rt);
    if (rc != INTN_OK)
        return rc;

    uint64_t h = intn_hash_bytes(s, len);
    uint32_t existing = 0u;
    uint32_t slot = INTN_INVALID_ID;
    int found = 0;
    rc = mds_in_probe(st, &rt, s, len, h, &existing, &slot, &found);
    if (rc != INTN_OK)
        return rc;
    if (found) {
        *out_id = existing;
        return INTN_OK;
    }

    mds_intern_smeta_t* sm = mds_in_sm(st);
    if ((uint64_t)(sm->size + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u) {
        if (sm->hash_cap >= (1u << 30))
            return INTN_ERR_FULL;
        rc = mds_in_rehash(st, sm->hash_cap << 1);
        if (rc != INTN_OK)
            return rc;
        rc = mds_in_rt_get(st, &rt);
        if (rc != INTN_OK)
            return rc;
        slot = INTN_INVALID_ID;
        rc = mds_in_probe(st, &rt, s, len, h, &existing, &slot, &found);
        if (rc != INTN_OK)
            return rc;
        if (found) {
            *out_id = existing;
            return INTN_OK;
        }
    }
    if (slot == INTN_INVALID_ID)
        return INTN_ERR_CORRUPT;

    sm = mds_in_sm(st);
    uint32_t id = sm->size;
    if (id == UINT32_MAX || sm->id_epp == 0u)
        return INTN_ERR_FULL;
    uint32_t ipi = id / sm->id_epp;
    if (ipi >= sm->id_parts) {
        rc = mds_in_rt_ensure(st, sm->id_parts + 1u, sm->hash_parts, sm->str_parts);
        if (rc != INTN_OK)
            return rc;
        uint32_t npid = INTN_INVALID_ID;
        rc = intn_part_alloc(st, INTN_PART_ACTIVE, &npid);
        if (rc != INTN_OK)
            return rc;
        void* ibase = NULL;
        rc = intn_part_acquire_rw(st, npid, &ibase);
        if (rc != INTN_OK) {
            (void)intn_part_free(st, npid);
            return rc;
        }
        mds_in_init_dpart(st, npid, ibase, MDS_IN_HDR_OFF);
        intn_part_release_rw(st, npid, 1);

        rc = mds_in_rt_get(st, &rt);
        if (rc != INTN_OK) {
            (void)intn_part_free(st, npid);
            return rc;
        }
        sm = mds_in_sm(st);
        rt.id_pids[sm->id_parts] = npid;
        rt.hdr->id_parts = sm->id_parts + 1u;
        intn_store_mark_routing_dirty(st, 0u, rt.off_ipids + (size_t)rt.hdr->id_parts * sizeof(uint32_t));
        sm->id_parts++;
    }

    uint32_t spid = sm->active_str_part;
    uint32_t soff = sm->active_str_off;
    if (len > 0u) {
        if (spid == INTN_INVALID_ID || (size_t)soff + len > (size_t)psize) {
            rc = mds_in_rt_ensure(st, sm->id_parts, sm->hash_parts, sm->str_parts + 1u);
            if (rc != INTN_OK)
                return rc;
            rc = intn_part_alloc(st, INTN_PART_ACTIVE, &spid);
            if (rc != INTN_OK)
                return rc;
            void* sbase = NULL;
            rc = intn_part_acquire_rw(st, spid, &sbase);
            if (rc != INTN_OK) {
                (void)intn_part_free(st, spid);
                return rc;
            }
            mds_in_init_dpart(st, spid, sbase, MDS_IN_HDR_OFF);
            intn_part_release_rw(st, spid, 1);

            rc = mds_in_rt_get(st, &rt);
            if (rc != INTN_OK) {
                (void)intn_part_free(st, spid);
                return rc;
            }
            sm = mds_in_sm(st);
            rt.str_pids[sm->str_parts] = spid;
            rt.hdr->str_parts = sm->str_parts + 1u;
            intn_store_mark_routing_dirty(st, 0u, rt.total_bytes);
            sm->str_parts++;
            sm->active_str_part = spid;
            sm->active_str_off = MDS_IN_HDR_OFF;
            soff = MDS_IN_HDR_OFF;
        }
        void* sbase = NULL;
        rc = intn_part_acquire_rw(st, spid, &sbase);
        if (rc != INTN_OK)
            return rc;
        memcpy((uint8_t*)sbase + soff, s, len);
        uint32_t new_off = soff + (uint32_t)len;
        intn_dpart_hdr_t* dh = mds_in_dhdr(sbase);
        if (new_off > dh->used_bytes) {
            dh->used_bytes = new_off;
            intn_part_set_used(st, spid, new_off);
        }
        intn_part_release_rw(st, spid, 1);
        sm = mds_in_sm(st);
        sm->active_str_off = new_off;
    }

    rc = mds_in_rt_get(st, &rt);
    if (rc != INTN_OK)
        return rc;
    mds_intern_id_rec_t rec = { len ? spid : INTN_INVALID_ID, len ? soff : MDS_IN_HDR_OFF, (uint32_t)len, (uint32_t)h };
    rc = mds_in_write_id(st, &rt, id, &rec);
    if (rc != INTN_OK)
        return rc;

    uint32_t g = slot >> 4;
    uint32_t sidx = slot & 15u;
    uint32_t bsh = mds_in_hbshift(st);
    uint32_t hpi = g >> bsh;
    if (hpi >= rt.hdr->hash_parts)
        return INTN_ERR_CORRUPT;
    uint32_t hpid = rt.hash_pids[hpi];
    void* hbase = NULL;
    rc = intn_part_acquire_rw(st, hpid, &hbase);
    if (rc != INTN_OK)
        return rc;
    mds_in_hblk_t* blk = &mds_in_hblks_ptr(hbase)[g & ((1u << bsh) - 1u)];
    blk->ctrl[sidx] = mds_in_h2(h);
    blk->ids[sidx] = id;
    intn_part_release_rw(st, hpid, 1);

    sm = mds_in_sm(st);
    sm->size = id + 1u;
    intn_store_mark_meta_dirty(st);
    *out_id = id;
    return INTN_OK;
}

int mds_intern_get(intn_store_t* st, uint32_t id, char** out_str, size_t* out_len, int* out_found)
{
    if (!st || !out_str || !out_len || !out_found)
        return INTN_ERR_INVALID;
    *out_str = NULL;
    *out_len = 0u;
    *out_found = 0;
    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    if (id >= sm->size)
        return INTN_OK;
    mds_in_rt_t rt;
    int rc = mds_in_rt_get_const(st, &rt);
    if (rc != INTN_OK)
        return rc;
    mds_intern_id_rec_t rec;
    rc = mds_in_read_id(st, &rt, id, &rec);
    if (rc != INTN_OK)
        return rc;
    uint32_t psize = intn_store_part_size(st);
    if (rec.len > 0u && (rec.off < MDS_IN_HDR_OFF || (uint64_t)rec.off + (uint64_t)rec.len > psize))
        return INTN_ERR_CORRUPT;
    char* buf = (char*)malloc((size_t)rec.len + 1u);
    if (!buf)
        return INTN_ERR_OOM;
    if (rec.len > 0u) {
        const void* pbase = NULL;
        rc = intn_part_acquire_ro(st, rec.part_id, &pbase);
        if (rc != INTN_OK) {
            free(buf);
            return rc;
        }
        memcpy(buf, (const uint8_t*)pbase + rec.off, rec.len);
        intn_part_release_ro(st, rec.part_id);
    }
    buf[rec.len] = '\0';
    *out_str = buf;
    *out_len = rec.len;
    *out_found = 1;
    return INTN_OK;
}

int mds_intern_clear(intn_store_t* st)
{
    if (!st)
        return INTN_ERR_INVALID;
    if (intn_store_is_readonly(st))
        return INTN_ERR_RDONLY;

    mds_in_rt_t rt;
    uint32_t* all = NULL;
    size_t total = 0u;
    if (mds_in_rt_get_const(st, &rt) == INTN_OK) {
        size_t nip = rt.hdr->id_parts;
        size_t nhp = rt.hdr->hash_parts;
        size_t nsp = rt.hdr->str_parts;
        total = nip + nhp + nsp;
        if (total > 0u) {
            all = (uint32_t*)calloc(total, sizeof(uint32_t));
            if (!all)
                return INTN_ERR_OOM;
            size_t pos = 0u;
            if (nip > 0u) {
                memcpy(all + pos, rt.id_pids, nip * sizeof(uint32_t));
                pos += nip;
            }
            if (nhp > 0u) {
                memcpy(all + pos, rt.hash_pids, nhp * sizeof(uint32_t));
                pos += nhp;
            }
            if (nsp > 0u)
                memcpy(all + pos, rt.str_pids, nsp * sizeof(uint32_t));
        }
    }
    if (all) {
        for (size_t i = 0u; i < total; i++)
            (void)intn_part_free(st, all[i]);
        free(all);
    }

    size_t rb = 0u;
    void* rbase = intn_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_in_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_in_rt_hdr_t));
        intn_store_mark_routing_dirty(st, 0u, sizeof(mds_in_rt_hdr_t));
    }
    memset(mds_in_sm(st), 0, sizeof(mds_intern_smeta_t));
    return mds_intern_init(st);
}

int mds_intern_compact(intn_store_t* st)
{
    if (!st)
        return INTN_ERR_INVALID;
    if (intn_store_is_readonly(st))
        return INTN_ERR_RDONLY;

    const mds_intern_smeta_t* sm = mds_in_sm_const(st);
    uint32_t n = sm->size;
    if (n == 0u)
        return mds_intern_clear(st);

    uint32_t want_hcap = 64u;
    while (((uint64_t)n + 1u) * 4u >= (uint64_t)want_hcap * 3u && want_hcap < (1u << 30))
        want_hcap <<= 1;
    if (want_hcap != sm->hash_cap)
        return mds_in_rehash(st, want_hcap);
    return INTN_OK;
}
