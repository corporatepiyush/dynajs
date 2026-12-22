#include "mds-ast.h"

#include <stdlib.h>

#define MDS_AST_RT_MAGIC 0x53544149u
#define MDS_AST_HDR_OFF 64u

enum {
    AST_RT_KIND = 0,
    AST_RT_PARENT = 1,
    AST_RT_END = 2,
    AST_RT_DEPTH = 3,
    AST_RT_ORIG = 4,
    AST_RT_KIND_IDS = 5,
    AST_RT_KIND_OFF = 6,
    AST_RT_ROLE = 7,
    AST_RT_TOK = 8,
    AST_RT_TOK_END = 9,
    AST_RT_VALUE = 10,
    AST_RT_NAMES = 11
};

// 32-byte per-u32-partition summary in idx.mds for O(1) kind-bloom & depth-range block skipping!
typedef struct {
    uint64_t kind_lo;
    uint64_t kind_hi;
    uint32_t min_depth;
    uint32_t max_depth;
    uint32_t max_end;
    uint32_t pad0;
} mds_ast_blk_sum_t;

_Static_assert(sizeof(mds_ast_blk_sum_t) == 32, "mds_ast_blk_sum_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t total_parts;
    uint32_t blk_count;
    uint32_t flags;
} mds_ast_rt_hdr_t;

_Static_assert(sizeof(mds_ast_rt_hdr_t) == 16, "mds_ast_rt_hdr_t must be 16 bytes");

typedef struct {
    const mds_ast_rt_hdr_t* hdr;
    const uint32_t* pids;
    const mds_ast_blk_sum_t* blks;
    size_t off_blks;
    size_t total_bytes;
} mds_ast_rt_t;

static inline mds_ast_smeta_t* mds_ast_sm(ast_store_t* st)
{
    return (mds_ast_smeta_t*)ast_store_smeta(st);
}

static inline const mds_ast_smeta_t* mds_ast_sm_const(const ast_store_t* st)
{
    return (const mds_ast_smeta_t*)ast_store_smeta_const(st);
}

static inline uint32_t mds_ast_expected_u8(const ast_store_t* st)
{
    uint32_t psize = ast_store_part_size(st);
    return (psize > MDS_AST_HDR_OFF) ? (psize - MDS_AST_HDR_OFF) : 0u;
}

static inline void mds_ast_kind_mask_add(uint64_t* lo, uint64_t* hi, uint16_t k)
{
    if (k < 64u)
        *lo |= 1ull << k;
    else
        *hi |= 1ull << (k & 63u);
}

static void mds_ast_init_dpart(ast_store_t* st, uint32_t pid, void* pbase, uint32_t items, uint32_t used_bytes)
{
    ast_dpart_hdr_t* dh = (ast_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = AST_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)AST_KIND_SYNTAXTREE;
    dh->item_count = items;
    dh->used_bytes = used_bytes;
    ast_part_set_used(st, pid, used_bytes);
}

static int mds_ast_dpart_valid(const ast_store_t* st, uint32_t pid, const void* pbase)
{
    const ast_dpart_hdr_t* dh = (const ast_dpart_hdr_t*)pbase;
    uint32_t psize = ast_store_part_size(st);
    return dh->magic == AST_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)AST_KIND_SYNTAXTREE
        && dh->used_bytes >= MDS_AST_HDR_OFF && dh->used_bytes <= psize;
}

static inline size_t mds_ast_align8(size_t n)
{
    return (n + 7u) & ~(size_t)7u;
}

static inline int mds_ast_rt_layout(uint32_t tot_parts, uint32_t blk_cnt, size_t* out_off_blks, size_t* out_tot)
{
    if (tot_parts > (1u << 24) || blk_cnt > (1u << 24))
        return AST_ERR_FULL;
    size_t off_b = mds_ast_align8(sizeof(mds_ast_rt_hdr_t) + (size_t)tot_parts * sizeof(uint32_t));
    size_t tot = off_b + (size_t)blk_cnt * sizeof(mds_ast_blk_sum_t);
    *out_off_blks = off_b;
    *out_tot = tot;
    return AST_OK;
}

static inline int mds_ast_rt_get(const ast_store_t* st, mds_ast_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = ast_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!base || rlen < sizeof(mds_ast_rt_hdr_t), 0))
        return AST_ERR_CORRUPT;
    const mds_ast_rt_hdr_t* h = (const mds_ast_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_AST_RT_MAGIC || h->flags != 0u, 0))
        return AST_ERR_CORRUPT;
    size_t off_b = 0u, tot = 0u;
    if (mds_ast_rt_layout(h->total_parts, h->blk_count, &off_b, &tot) != AST_OK || tot > rlen)
        return AST_ERR_CORRUPT;
    const uint8_t* p = (const uint8_t*)base;
    out->hdr = h;
    out->pids = (const uint32_t*)(const void*)(p + sizeof(mds_ast_rt_hdr_t));
    out->blks = (const mds_ast_blk_sum_t*)(const void*)(p + off_b);
    out->off_blks = off_b;
    out->total_bytes = tot;
    return AST_OK;
}

static const uint32_t* mds_ast_rt_slice(const ast_store_t* st, int which, uint32_t* out_cnt)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    mds_ast_rt_t rt;
    if (mds_ast_rt_get(st, &rt) != AST_OK) {
        if (out_cnt)
            *out_cnt = 0u;
        return NULL;
    }
    uint32_t off = 0u;
    uint32_t cnt = 0u;
    switch (which) {
    case AST_RT_KIND:
        cnt = sm->p_kind;
        break;
    case AST_RT_PARENT:
        off = sm->p_kind;
        cnt = sm->p_parent;
        break;
    case AST_RT_END:
        off = sm->p_kind + sm->p_parent;
        cnt = sm->p_end;
        break;
    case AST_RT_DEPTH:
        off = sm->p_kind + sm->p_parent + sm->p_end;
        cnt = sm->p_depth;
        break;
    case AST_RT_ORIG:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth;
        cnt = sm->p_orig;
        break;
    case AST_RT_KIND_IDS:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig;
        cnt = sm->p_kind_ids;
        break;
    case AST_RT_KIND_OFF:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids;
        cnt = sm->p_kind_off;
        break;
    case AST_RT_ROLE:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids + sm->p_kind_off;
        cnt = sm->p_role;
        break;
    case AST_RT_TOK:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids + sm->p_kind_off
            + sm->p_role;
        cnt = sm->p_tok;
        break;
    case AST_RT_TOK_END:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids + sm->p_kind_off
            + sm->p_role + sm->p_tok;
        cnt = sm->p_tok_end;
        break;
    case AST_RT_VALUE:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids + sm->p_kind_off
            + sm->p_role + sm->p_tok + sm->p_tok_end;
        cnt = sm->p_value;
        break;
    default:
        off = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids + sm->p_kind_off
            + sm->p_role + sm->p_tok + sm->p_tok_end + sm->p_value;
        cnt = sm->p_names;
        break;
    }
    if (out_cnt)
        *out_cnt = cnt;
    return rt.pids + off;
}

typedef struct {
    ast_store_t* st;
    const uint32_t* pids;
    const void* base;
    uint64_t inv;
    uint32_t cur_pid;
    uint32_t epp;
    uint32_t np;
    uint32_t pad0;
} mds_ast_rc_t;

static inline void mds_ast_rc_init(mds_ast_rc_t* rc, ast_store_t* st, int which, uint32_t epp)
{
    rc->st = st;
    rc->pids = mds_ast_rt_slice(st, which, &rc->np);
    rc->base = NULL;
    rc->inv = ast_fastdiv32_inv(epp);
    rc->cur_pid = AST_INVALID_ID;
    rc->epp = epp;
    rc->pad0 = 0u;
}

static inline void mds_ast_rc_done(mds_ast_rc_t* rc)
{
    if (rc->cur_pid != AST_INVALID_ID) {
        ast_part_release_ro(rc->st, rc->cur_pid);
        rc->cur_pid = AST_INVALID_ID;
        rc->base = NULL;
    }
}

static inline int mds_ast_rc_pin(mds_ast_rc_t* rc, uint32_t p_idx)
{
    if (__builtin_expect(!rc->pids || p_idx >= rc->np, 0))
        return AST_ERR_CORRUPT;
    uint32_t pid = rc->pids[p_idx];
    if (pid == rc->cur_pid && rc->base)
        return AST_OK;
    if (rc->cur_pid != AST_INVALID_ID) {
        ast_part_release_ro(rc->st, rc->cur_pid);
        rc->cur_pid = AST_INVALID_ID;
        rc->base = NULL;
    }
    const void* base = NULL;
    int err = ast_part_acquire_ro(rc->st, pid, &base);
    if (__builtin_expect(err != AST_OK, 0))
        return err;
    rc->cur_pid = pid;
    rc->base = base;
    return AST_OK;
}

static inline int mds_ast_rc_u32(mds_ast_rc_t* rc, uint32_t idx, uint32_t* out)
{
    uint32_t pi = ast_fastdiv32_q(idx, rc->epp, rc->inv);
    int err = mds_ast_rc_pin(rc, pi);
    if (__builtin_expect(err != AST_OK, 0))
        return err;
    const uint32_t* arr = (const uint32_t*)(const void*)((const uint8_t*)rc->base + MDS_AST_HDR_OFF);
    *out = arr[idx - pi * rc->epp];
    return AST_OK;
}

static inline int mds_ast_rc_u16(mds_ast_rc_t* rc, uint32_t idx, uint16_t* out)
{
    uint32_t pi = ast_fastdiv32_q(idx, rc->epp, rc->inv);
    int err = mds_ast_rc_pin(rc, pi);
    if (__builtin_expect(err != AST_OK, 0))
        return err;
    const uint16_t* arr = (const uint16_t*)(const void*)((const uint8_t*)rc->base + MDS_AST_HDR_OFF);
    *out = arr[idx - pi * rc->epp];
    return AST_OK;
}

static inline int mds_ast_rc_u8(mds_ast_rc_t* rc, uint32_t idx, uint8_t* out)
{
    uint32_t pi = ast_fastdiv32_q(idx, rc->epp, rc->inv);
    int err = mds_ast_rc_pin(rc, pi);
    if (__builtin_expect(err != AST_OK, 0))
        return err;
    const uint8_t* arr = (const uint8_t*)rc->base + MDS_AST_HDR_OFF;
    *out = arr[idx - pi * rc->epp];
    return AST_OK;
}

static int mds_ast_read_bytes(ast_store_t* st, int which, uint64_t byte_off, size_t len, uint8_t* dst)
{
    if (len == 0u)
        return AST_OK;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, which, &np);
    uint32_t epp = sm->u8_epp;
    if (!pids || epp == 0u)
        return AST_ERR_CORRUPT;
    size_t done = 0u;
    while (done < len) {
        uint64_t pos = byte_off + done;
        uint32_t pi = (uint32_t)(pos / (uint64_t)epp);
        uint32_t off = (uint32_t)(pos % (uint64_t)epp);
        if (pi >= np)
            return AST_ERR_CORRUPT;
        size_t take = (size_t)(epp - off);
        if (take > len - done)
            take = len - done;
        const void* base = NULL;
        int rc = ast_part_acquire_ro(st, pids[pi], &base);
        if (rc != AST_OK)
            return rc;
        memcpy(dst + done, (const uint8_t*)base + MDS_AST_HDR_OFF + off, take);
        ast_part_release_ro(st, pids[pi]);
        done += take;
    }
    return AST_OK;
}

// Demand-paged stream writer: ONLY writes 64B header + payload (ZERO memset tail on 64 MiB parts!)
static int mds_ast_write_stream(ast_store_t* st, const uint32_t* pids, uint32_t np,
    const void* src, size_t total_bytes, uint32_t esz)
{
    uint32_t cap = mds_ast_expected_u8(st);
    const uint8_t* p = (const uint8_t*)src;
    size_t rem = total_bytes;
    for (uint32_t i = 0u; i < np; i++) {
        void* base = NULL;
        int rc = ast_part_acquire_rw(st, pids[i], &base);
        if (rc != AST_OK)
            return rc;
        size_t take = rem < (size_t)cap ? rem : (size_t)cap;
        uint32_t items = esz ? (uint32_t)(take / esz) : (uint32_t)take;
        mds_ast_init_dpart(st, pids[i], base, items, MDS_AST_HDR_OFF + (uint32_t)take);
        if (take > 0u)
            memcpy((uint8_t*)base + MDS_AST_HDR_OFF, p, take);
        ast_part_release_rw(st, pids[i], 1);
        rc = ast_part_seal(st, pids[i]);
        if (rc != AST_OK)
            return rc;
        p += take;
        rem -= take;
    }
    return AST_OK;
}

static int mds_ast_u32_push(uint32_t** buf, uint32_t* len, uint32_t* cap, uint32_t v)
{
    if (*len == *cap) {
        uint32_t nc = *cap ? (*cap <= (UINT32_MAX >> 1) ? (*cap << 1) : UINT32_MAX) : 64u;
        if (nc <= *len)
            return AST_ERR_OOM;
        uint32_t* nb = *buf ? (uint32_t*)realloc(*buf, (size_t)nc * sizeof(uint32_t))
                            : (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        if (!nb)
            return AST_ERR_OOM;
        *buf = nb;
        *cap = nc;
    }
    (*buf)[(*len)++] = v;
    return AST_OK;
}

static void mds_ast_radix_order(const uint32_t* key, uint32_t* perm, uint32_t* tmp, uint32_t* cnt, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++)
        perm[i] = i;
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        uint32_t shift = pass * 16u;
        uint32_t sum = 0u;
        memset(cnt, 0, 65536u * sizeof(uint32_t));
        for (uint32_t i = 0u; i < n; i++)
            cnt[(key[perm[i]] >> shift) & 0xFFFFu]++;
        for (uint32_t i = 0u; i < 65536u; i++) {
            uint32_t c = cnt[i];
            cnt[i] = sum;
            sum += c;
        }
        for (uint32_t i = 0u; i < n; i++)
            tmp[cnt[(key[perm[i]] >> shift) & 0xFFFFu]++] = perm[i];
        memcpy(perm, tmp, (size_t)n * sizeof(uint32_t));
    }
}

static int mds_ast_preorder_pass(uint32_t n, const uint32_t* par, uint32_t* out_parent, uint32_t* out_end,
    uint32_t* out_depth, uint32_t* out_orig, uint32_t* stk, uint32_t* out_nroots)
{
    uint32_t sp = 0u;
    uint32_t nroots = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t p = par[i];
        while (sp > 0u && stk[sp - 1u] != p)
            out_end[stk[--sp]] = i;
        if (p != MDS_AST_NONE && sp == 0u)
            return 0;
        if (sp == 0u)
            nroots++;
        out_parent[i] = p;
        out_depth[i] = sp;
        out_orig[i] = i;
        stk[sp++] = i;
    }
    while (sp > 0u)
        out_end[stk[--sp]] = n;
    *out_nroots = nroots;
    return 1;
}

static uint32_t mds_ast_parts_for(uint64_t items, uint32_t epp)
{
    if (items == 0u || epp == 0u)
        return 0u;
    return (uint32_t)((items + (uint64_t)epp - 1u) / (uint64_t)epp);
}

static int mds_ast_pack_names(const char* const* k_names, const size_t* k_lens, uint32_t nk,
    const char* const* r_names, const size_t* r_lens, uint32_t nr,
    uint8_t** out_buf, size_t* out_bytes, uint32_t* out_kbytes, uint32_t* out_rbytes)
{
    uint64_t kb = 0u;
    for (uint32_t i = 0u; i < nk; i++) {
        kb += k_lens[i];
        if (kb > 0x7FFFFFFFu)
            return AST_ERR_FULL;
    }
    uint64_t rb = 0u;
    for (uint32_t i = 0u; i < nr; i++) {
        rb += r_lens[i];
        if (rb > 0x7FFFFFFFu)
            return AST_ERR_FULL;
    }
    uint64_t k_off_bytes = ((uint64_t)nk + 1u) * sizeof(uint32_t);
    uint64_t r_off_bytes = ((uint64_t)nr + 1u) * sizeof(uint32_t);
    uint64_t total = k_off_bytes + kb + r_off_bytes + rb;
    if (total > SIZE_MAX)
        return AST_ERR_OOM;
    uint8_t* buf = (uint8_t*)malloc(total ? (size_t)total : 1u);
    if (!buf)
        return AST_ERR_OOM;
    uint32_t* koff = (uint32_t*)(void*)buf;
    uint32_t at = 0u;
    uint8_t* kdst = buf + k_off_bytes;
    for (uint32_t i = 0u; i < nk; i++) {
        koff[i] = at;
        if (k_lens[i] > 0u)
            memcpy(kdst + at, k_names[i], k_lens[i]);
        at += (uint32_t)k_lens[i];
    }
    koff[nk] = at;
    uint8_t* roff = kdst + kb;
    uint8_t* rdst = roff + r_off_bytes;
    at = 0u;
    for (uint32_t i = 0u; i < nr; i++) {
        memcpy(roff + (size_t)i * sizeof(uint32_t), &at, sizeof(uint32_t));
        if (r_lens[i] > 0u)
            memcpy(rdst + at, r_names[i], r_lens[i]);
        at += (uint32_t)r_lens[i];
    }
    memcpy(roff + (size_t)nr * sizeof(uint32_t), &at, sizeof(uint32_t));
    *out_buf = buf;
    *out_bytes = (size_t)total;
    *out_kbytes = (uint32_t)kb;
    *out_rbytes = (uint32_t)rb;
    return AST_OK;
}

int mds_ast_build(ast_store_t* st, const mds_ast_input_t* in)
{
    if (!st || !in)
        return AST_ERR_INVALID;
    if (ast_store_is_readonly(st))
        return AST_ERR_RDONLY;
    if (in->n > MDS_AST_MAX_NODES || in->nkinds == 0u || in->nkinds > MDS_AST_MAX_KINDS
        || in->nroles > MDS_AST_MAX_ROLES)
        return AST_ERR_INVALID;
    if (!in->kind_names || !in->kind_lens)
        return AST_ERR_INVALID;
    if ((in->tok == NULL) != (in->tok_end == NULL))
        return AST_ERR_INVALID;
    if (in->role && in->nroles == 0u)
        return AST_ERR_INVALID;
    if (in->nroles > 0u && (!in->role_names || !in->role_lens))
        return AST_ERR_INVALID;
    if (in->n > 0u && (!in->parent || !in->kind))
        return AST_ERR_INVALID;

    uint32_t n = in->n;
    uint32_t nk = in->nkinds;
    uint32_t nr = in->nroles;
    uint32_t back = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        if (in->kind[i] >= nk)
            return AST_ERR_INVALID;
        uint32_t p = in->parent[i];
        if (p != MDS_AST_NONE) {
            if (p >= n)
                return AST_ERR_INVALID;
            if (p >= i)
                back = 1u;
        }
    }
    if (in->role) {
        for (uint32_t i = 0u; i < n; i++) {
            if (in->role[i] >= nr)
                return AST_ERR_INVALID;
        }
    }
    if (in->tok) {
        for (uint32_t i = 0u; i < n; i++) {
            if (in->tok[i] > in->tok_end[i])
                return AST_ERR_INVALID;
        }
    }

    uint8_t* names_buf = NULL;
    size_t names_bytes = 0u;
    uint32_t kbytes = 0u;
    uint32_t rbytes = 0u;
    int rc = mds_ast_pack_names(in->kind_names, in->kind_lens, nk, in->role_names, in->role_lens, nr,
        &names_buf, &names_bytes, &kbytes, &rbytes);
    if (rc != AST_OK)
        return rc;

    uint32_t* t_parent = NULL;
    uint32_t* t_end = NULL;
    uint32_t* t_depth = NULL;
    uint32_t* t_orig = NULL;
    uint16_t* t_kind = NULL;
    uint8_t* t_role = NULL;
    uint32_t* t_tok = NULL;
    uint32_t* t_tok_end = NULL;
    uint32_t* t_value = NULL;
    uint32_t* t_kind_off = NULL;
    uint32_t* t_kind_ids = NULL;
    uint32_t* kcur = NULL;
    uint32_t* perm = NULL;
    uint32_t* choff = NULL;
    uint32_t* ch = NULL;
    uint32_t* cur = NULL;
    uint32_t* stk = NULL;
    uint32_t* pre = NULL;
    uint32_t* aux = NULL;
    uint32_t nroots = 0u;

    size_t na = n ? (size_t)n : 1u;
    t_kind_off = (uint32_t*)calloc((size_t)nk + 1u, sizeof(uint32_t));
    if (!t_kind_off) {
        rc = AST_ERR_OOM;
        goto cleanup;
    }

    if (n > 0u) {
        t_parent = (uint32_t*)malloc(na * sizeof(uint32_t));
        t_end = (uint32_t*)malloc(na * sizeof(uint32_t));
        t_depth = (uint32_t*)malloc(na * sizeof(uint32_t));
        t_orig = (uint32_t*)malloc(na * sizeof(uint32_t));
        t_kind = (uint16_t*)malloc(na * sizeof(uint16_t));
        t_kind_ids = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_parent || !t_end || !t_depth || !t_orig || !t_kind || !t_kind_ids) {
            rc = AST_ERR_OOM;
            goto cleanup;
        }
        if (in->role) {
            t_role = (uint8_t*)malloc(na);
            if (!t_role) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
        }
        if (in->tok) {
            t_tok = (uint32_t*)malloc(na * sizeof(uint32_t));
            t_tok_end = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!t_tok || !t_tok_end) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
        }
        if (in->value) {
            t_value = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!t_value) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
        }

        int ident = 0;
        if (!in->order && !back && mds_ast_preorder_pass(n, in->parent, t_parent, t_end, t_depth, t_orig, t_kind_ids,
                &nroots)) {
            ident = 1;
        } else if (!in->order && !back) {
            aux = (uint32_t*)calloc((size_t)n * 3u + 1u, sizeof(uint32_t));
            if (!aux) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
            for (uint32_t i = n; i-- > 0u;) {
                uint32_t p = in->parent[i];
                if (p != MDS_AST_NONE)
                    aux[3u * (size_t)p] += aux[3u * (size_t)i] + 1u;
            }
            uint32_t root_pos = 0u;
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t p = in->parent[i];
                uint32_t sz = aux[3u * (size_t)i] + 1u;
                uint32_t q = 0u;
                uint32_t d = 0u;
                if (p == MDS_AST_NONE) {
                    q = root_pos;
                    root_pos += sz;
                    nroots++;
                } else {
                    uint32_t* ap = aux + 3u * (size_t)p;
                    q = ap[0];
                    ap[0] = q + sz;
                    d = ap[2] + 1u;
                }
                aux[3u * (size_t)i] = q + 1u;
                aux[3u * (size_t)i + 1u] = q;
                aux[3u * (size_t)i + 2u] = d;
                t_orig[q] = i;
            }
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t v = t_orig[i];
                uint32_t p = in->parent[v];
                t_parent[i] = (p == MDS_AST_NONE) ? MDS_AST_NONE : aux[3u * (size_t)p + 1u];
                t_end[i] = aux[3u * (size_t)v];
                t_depth[i] = aux[3u * (size_t)v + 2u];
            }
            free(aux);
            aux = NULL;
        } else {
            perm = (uint32_t*)malloc(na * sizeof(uint32_t));
            choff = (uint32_t*)calloc((size_t)n + 2u, sizeof(uint32_t));
            if (!perm || !choff) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
            if (in->order) {
                uint32_t* rcnt = (uint32_t*)malloc(65536u * sizeof(uint32_t));
                uint32_t* rtmp = (uint32_t*)malloc(na * sizeof(uint32_t));
                if (!rcnt || !rtmp) {
                    free(rcnt);
                    free(rtmp);
                    rc = AST_ERR_OOM;
                    goto cleanup;
                }
                mds_ast_radix_order(in->order, perm, rtmp, rcnt, n);
                free(rtmp);
                free(rcnt);
            } else {
                for (uint32_t i = 0u; i < n; i++)
                    perm[i] = i;
            }
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t p = in->parent[i];
                choff[(p == MDS_AST_NONE ? n : p) + 1u]++;
            }
            for (uint32_t i = 0u; i <= n; i++)
                choff[i + 1u] += choff[i];
            ch = (uint32_t*)calloc(na, sizeof(uint32_t));
            cur = (uint32_t*)malloc(((size_t)n + 1u) * sizeof(uint32_t));
            if (!ch || !cur) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
            memcpy(cur, choff, ((size_t)n + 1u) * sizeof(uint32_t));
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t v = perm[i];
                uint32_t p = in->parent[v];
                ch[cur[p == MDS_AST_NONE ? n : p]++] = v;
            }
            free(perm);
            perm = NULL;

            stk = (uint32_t*)malloc(((size_t)n + 1u) * sizeof(uint32_t));
            pre = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!stk || !pre) {
                rc = AST_ERR_OOM;
                goto cleanup;
            }
            memcpy(cur, choff, ((size_t)n + 1u) * sizeof(uint32_t));
            nroots = choff[n + 1u] - choff[n];
            uint32_t sp = 0u;
            uint32_t next = 0u;
            stk[sp++] = n;
            while (sp > 0u) {
                uint32_t v = stk[sp - 1u];
                uint32_t lim = choff[v + 1u];
                if (cur[v] < lim) {
                    uint32_t c = ch[cur[v]++];
                    uint32_t id = next++;
                    pre[c] = id;
                    t_orig[id] = c;
                    t_depth[id] = sp - 1u;
                    t_parent[id] = (v == n) ? MDS_AST_NONE : pre[v];
                    stk[sp++] = c;
                } else {
                    if (v != n)
                        t_end[pre[v]] = next;
                    sp--;
                }
            }
            free(pre);
            pre = NULL;
            free(stk);
            stk = NULL;
            free(cur);
            cur = NULL;
            free(ch);
            ch = NULL;
            free(choff);
            choff = NULL;
            if (next != n) {
                rc = AST_ERR_INVALID;
                goto cleanup;
            }
        }

        if (ident) {
            memcpy(t_kind, in->kind, (size_t)n * sizeof(uint16_t));
            if (t_role)
                memcpy(t_role, in->role, (size_t)n);
            if (t_tok) {
                memcpy(t_tok, in->tok, (size_t)n * sizeof(uint32_t));
                memcpy(t_tok_end, in->tok_end, (size_t)n * sizeof(uint32_t));
            }
            if (t_value)
                memcpy(t_value, in->value, (size_t)n * sizeof(uint32_t));
        } else {
            for (uint32_t i = 0u; i < n; i++)
                t_kind[i] = in->kind[t_orig[i]];
            if (t_role) {
                for (uint32_t i = 0u; i < n; i++)
                    t_role[i] = in->role[t_orig[i]];
            }
            if (t_tok) {
                for (uint32_t i = 0u; i < n; i++)
                    t_tok[i] = in->tok[t_orig[i]];
                for (uint32_t i = 0u; i < n; i++)
                    t_tok_end[i] = in->tok_end[t_orig[i]];
            }
            if (t_value) {
                for (uint32_t i = 0u; i < n; i++)
                    t_value[i] = in->value[t_orig[i]];
            }
        }

        for (uint32_t i = 0u; i < n; i++)
            t_kind_off[t_kind[i] + 1u]++;
        for (uint32_t k = 0u; k < nk; k++)
            t_kind_off[k + 1u] += t_kind_off[k];
        kcur = (uint32_t*)malloc((size_t)nk * sizeof(uint32_t));
        if (!kcur) {
            rc = AST_ERR_OOM;
            goto cleanup;
        }
        memcpy(kcur, t_kind_off, (size_t)nk * sizeof(uint32_t));
        for (uint32_t i = 0u; i < n; i++)
            t_kind_ids[kcur[t_kind[i]]++] = i;
        free(kcur);
        kcur = NULL;
    }

    uint32_t u8_epp = mds_ast_expected_u8(st);
    uint32_t u16_epp = u8_epp >> 1;
    uint32_t u32_epp = u8_epp >> 2;

    mds_ast_smeta_t sm_local;
    memset(&sm_local, 0, sizeof(sm_local));
    sm_local.magic = MDS_AST_MAGIC;
    sm_local.n = n;
    sm_local.nkinds = nk;
    sm_local.nroles = nr;
    sm_local.nroots = nroots;
    sm_local.flags = (in->role ? MDS_AST_FLAG_ROLE : 0u) | (in->tok ? MDS_AST_FLAG_TOK : 0u)
        | (in->value ? MDS_AST_FLAG_VALUE : 0u);
    sm_local.u32_epp = u32_epp;
    sm_local.u16_epp = u16_epp;
    sm_local.u8_epp = u8_epp;
    sm_local.kind_blob_bytes = kbytes;
    sm_local.role_blob_bytes = rbytes;
    sm_local.p_kind = mds_ast_parts_for(n, u16_epp);
    sm_local.p_parent = mds_ast_parts_for(n, u32_epp);
    sm_local.p_end = mds_ast_parts_for(n, u32_epp);
    sm_local.p_depth = mds_ast_parts_for(n, u32_epp);
    sm_local.p_orig = mds_ast_parts_for(n, u32_epp);
    sm_local.p_kind_ids = mds_ast_parts_for(n, u32_epp);
    sm_local.p_kind_off = mds_ast_parts_for((uint64_t)nk + 1u, u32_epp);
    sm_local.p_role = in->role ? mds_ast_parts_for(n, u8_epp) : 0u;
    sm_local.p_tok = in->tok ? mds_ast_parts_for(n, u32_epp) : 0u;
    sm_local.p_tok_end = in->tok ? mds_ast_parts_for(n, u32_epp) : 0u;
    sm_local.p_value = in->value ? mds_ast_parts_for(n, u32_epp) : 0u;
    sm_local.p_names = mds_ast_parts_for((uint64_t)names_bytes, u8_epp);
    sm_local.blk_count = sm_local.p_end;

    uint64_t tot64 = (uint64_t)sm_local.p_kind + sm_local.p_parent + sm_local.p_end + sm_local.p_depth
        + sm_local.p_orig + sm_local.p_kind_ids + sm_local.p_kind_off + sm_local.p_role + sm_local.p_tok
        + sm_local.p_tok_end + sm_local.p_value + sm_local.p_names;
    if (tot64 > (1u << 24)) {
        rc = AST_ERR_FULL;
        goto cleanup;
    }
    uint32_t tot_parts = (uint32_t)tot64;
    size_t off_blks = 0u, rbytes_tot = 0u;
    rc = mds_ast_rt_layout(tot_parts, sm_local.blk_count, &off_blks, &rbytes_tot);
    if (rc != AST_OK)
        goto cleanup;

    uint32_t* alloc_pids = tot_parts ? (uint32_t*)malloc((size_t)tot_parts * sizeof(uint32_t)) : NULL;
    if (tot_parts && !alloc_pids) {
        rc = AST_ERR_OOM;
        goto cleanup;
    }
    uint32_t alloc_cnt = 0u;
    for (uint32_t i = 0u; i < tot_parts; i++) {
        uint32_t pid = AST_INVALID_ID;
        rc = ast_part_alloc(st, AST_PART_ACTIVE, &pid);
        if (rc != AST_OK) {
            for (uint32_t j = 0u; j < alloc_cnt; j++)
                (void)ast_part_free(st, alloc_pids[j]);
            free(alloc_pids);
            goto cleanup;
        }
        alloc_pids[alloc_cnt++] = pid;
    }

    rc = ast_store_routing_resize(st, rbytes_tot);
    if (rc != AST_OK) {
        for (uint32_t j = 0u; j < alloc_cnt; j++)
            (void)ast_part_free(st, alloc_pids[j]);
        free(alloc_pids);
        goto cleanup;
    }
    void* rbase = ast_store_routing_ptr(st, NULL);
    memset(rbase, 0, rbytes_tot);
    mds_ast_rt_hdr_t* rh = (mds_ast_rt_hdr_t*)rbase;
    rh->magic = MDS_AST_RT_MAGIC;
    rh->total_parts = tot_parts;
    rh->blk_count = sm_local.blk_count;

    uint32_t* rt_pids = (uint32_t*)(void*)((uint8_t*)rbase + sizeof(mds_ast_rt_hdr_t));
    if (tot_parts > 0u)
        memcpy(rt_pids, alloc_pids, (size_t)tot_parts * sizeof(uint32_t));

    // Build per-block kind-bloom + depth [min, max] + max_end summaries directly in idx.mds!
    mds_ast_blk_sum_t* blks = (mds_ast_blk_sum_t*)(void*)((uint8_t*)rbase + off_blks);
    for (uint32_t b = 0u; b < sm_local.blk_count; b++) {
        uint32_t lo = b * u32_epp;
        uint32_t hi = lo + u32_epp;
        if (hi > n)
            hi = n;
        uint64_t klo = 0u, khi = 0u;
        uint32_t md = UINT32_MAX, xd = 0u, xe = 0u;
        for (uint32_t i = lo; i < hi; i++) {
            mds_ast_kind_mask_add(&klo, &khi, t_kind[i]);
            uint32_t d = t_depth[i];
            if (d < md)
                md = d;
            if (d > xd)
                xd = d;
            if (t_end[i] > xe)
                xe = t_end[i];
        }
        blks[b].kind_lo = klo;
        blks[b].kind_hi = khi;
        blks[b].min_depth = md;
        blks[b].max_depth = xd;
        blks[b].max_end = xe;
        blks[b].pad0 = 0u;
    }
    ast_store_mark_routing_dirty(st, 0u, rbytes_tot);
    *mds_ast_sm(st) = sm_local;

    uint32_t cnt = 0u;
    if (rc == AST_OK && sm_local.p_kind > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND, &cnt), cnt, t_kind, (size_t)n * 2u, 2u);
    if (rc == AST_OK && sm_local.p_parent > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_PARENT, &cnt), cnt, t_parent, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_end > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_END, &cnt), cnt, t_end, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_depth > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_DEPTH, &cnt), cnt, t_depth, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_orig > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_ORIG, &cnt), cnt, t_orig, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_kind_ids > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND_IDS, &cnt), cnt, t_kind_ids, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_kind_off > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND_OFF, &cnt), cnt, t_kind_off,
            ((size_t)nk + 1u) * 4u, 4u);
    if (rc == AST_OK && sm_local.p_role > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_ROLE, &cnt), cnt, t_role, (size_t)n, 1u);
    if (rc == AST_OK && sm_local.p_tok > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_TOK, &cnt), cnt, t_tok, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_tok_end > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_TOK_END, &cnt), cnt, t_tok_end, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_value > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_VALUE, &cnt), cnt, t_value, (size_t)n * 4u, 4u);
    if (rc == AST_OK && sm_local.p_names > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_NAMES, &cnt), cnt, names_buf, names_bytes, 1u);

    if (rc == AST_OK) {
        ast_store_mark_meta_dirty(st);
    } else {
        for (uint32_t j = 0u; j < alloc_cnt; j++)
            (void)ast_part_free(st, alloc_pids[j]);
        memset(mds_ast_sm(st), 0, sizeof(mds_ast_smeta_t));
    }
    free(alloc_pids);

cleanup:
    free(aux);
    free(pre);
    free(stk);
    free(cur);
    free(ch);
    free(choff);
    free(perm);
    free(kcur);
    free(t_kind_ids);
    free(t_kind_off);
    free(t_value);
    free(t_tok_end);
    free(t_tok);
    free(t_role);
    free(t_kind);
    free(t_orig);
    free(t_depth);
    free(t_end);
    free(t_parent);
    free(names_buf);
    return rc;
}

int mds_ast_validate_open(ast_store_t* st)
{
    if (!st)
        return AST_ERR_CORRUPT;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t exp_u8 = mds_ast_expected_u8(st);
    if (sm->magic != MDS_AST_MAGIC || sm->nkinds == 0u || sm->nkinds > MDS_AST_MAX_KINDS
        || sm->nroles > MDS_AST_MAX_ROLES || sm->n > MDS_AST_MAX_NODES || exp_u8 == 0u)
        return AST_ERR_CORRUPT;
    if ((sm->flags & ~(MDS_AST_FLAG_ROLE | MDS_AST_FLAG_TOK | MDS_AST_FLAG_VALUE)) != 0u)
        return AST_ERR_CORRUPT;
    if ((sm->flags & MDS_AST_FLAG_ROLE) != 0u && sm->nroles == 0u)
        return AST_ERR_CORRUPT;
    if (sm->nroles == 0u && sm->role_blob_bytes != 0u)
        return AST_ERR_CORRUPT;
    if (sm->kind_blob_bytes > 0x7FFFFFFFu || sm->role_blob_bytes > 0x7FFFFFFFu)
        return AST_ERR_CORRUPT;
    if (sm->u8_epp != exp_u8 || sm->u16_epp != (exp_u8 >> 1) || sm->u32_epp != (exp_u8 >> 2))
        return AST_ERR_CORRUPT;

    uint64_t n = sm->n;
    uint64_t nbytes = ((uint64_t)sm->nkinds + 1u) * 4u + sm->kind_blob_bytes + ((uint64_t)sm->nroles + 1u) * 4u
        + sm->role_blob_bytes;
    uint32_t exp_p32 = mds_ast_parts_for(n, sm->u32_epp);
    uint32_t exp_p16 = mds_ast_parts_for(n, sm->u16_epp);
    uint32_t exp_p8 = mds_ast_parts_for(n, sm->u8_epp);
    if (sm->p_kind != exp_p16 || sm->p_parent != exp_p32 || sm->p_end != exp_p32 || sm->p_depth != exp_p32
        || sm->p_orig != exp_p32 || sm->p_kind_ids != exp_p32 || sm->blk_count != exp_p32
        || sm->p_kind_off != mds_ast_parts_for((uint64_t)sm->nkinds + 1u, sm->u32_epp)
        || sm->p_role != ((sm->flags & MDS_AST_FLAG_ROLE) ? exp_p8 : 0u)
        || sm->p_tok != ((sm->flags & MDS_AST_FLAG_TOK) ? exp_p32 : 0u)
        || sm->p_tok_end != ((sm->flags & MDS_AST_FLAG_TOK) ? exp_p32 : 0u)
        || sm->p_value != ((sm->flags & MDS_AST_FLAG_VALUE) ? exp_p32 : 0u)
        || sm->p_names != mds_ast_parts_for(nbytes, sm->u8_epp))
        return AST_ERR_CORRUPT;

    uint32_t tot = sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids
        + sm->p_kind_off + sm->p_role + sm->p_tok + sm->p_tok_end + sm->p_value + sm->p_names;
    mds_ast_rt_t rt;
    if (mds_ast_rt_get(st, &rt) != AST_OK || rt.hdr->total_parts != tot || rt.hdr->blk_count != sm->blk_count)
        return AST_ERR_CORRUPT;

    uint32_t pcnt = ast_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return AST_ERR_OOM;
    for (uint32_t i = 0u; i < tot; i++) {
        uint32_t pid = rt.pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return AST_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const ast_part_entry_t* pe = ast_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & AST_PART_FREE) != 0u) {
            free(seen);
            return AST_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = ast_part_acquire_ro(st, pid, &pbase);
        if (rc != AST_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_ast_dpart_valid(st, pid, pbase);
        ast_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return AST_ERR_CORRUPT;
        }
    }
    free(seen);
    return AST_OK;
}

static int mds_ast_col_to_rt(mds_ast_col_t col)
{
    switch (col) {
    case MDS_AST_COL_KIND:
        return AST_RT_KIND;
    case MDS_AST_COL_PARENT:
        return AST_RT_PARENT;
    case MDS_AST_COL_END:
        return AST_RT_END;
    case MDS_AST_COL_DEPTH:
        return AST_RT_DEPTH;
    case MDS_AST_COL_ORIG:
        return AST_RT_ORIG;
    case MDS_AST_COL_ROLE:
        return AST_RT_ROLE;
    case MDS_AST_COL_TOK:
        return AST_RT_TOK;
    case MDS_AST_COL_TOK_END:
        return AST_RT_TOK_END;
    case MDS_AST_COL_VALUE:
    default:
        return AST_RT_VALUE;
    }
}

int mds_ast_get_u16(ast_store_t* st, mds_ast_col_t col, uint32_t idx, uint16_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n || sm->u16_epp == 0u)
        return AST_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx / sm->u16_epp;
    if (!pids || pi >= np)
        return AST_ERR_CORRUPT;
    const void* base = NULL;
    int rc = ast_part_acquire_ro(st, pids[pi], &base);
    if (rc != AST_OK)
        return rc;
    *out = ((const uint16_t*)(const void*)((const uint8_t*)base + MDS_AST_HDR_OFF))[idx - pi * sm->u16_epp];
    ast_part_release_ro(st, pids[pi]);
    return AST_OK;
}

int mds_ast_get_u8(ast_store_t* st, mds_ast_col_t col, uint32_t idx, uint8_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n || sm->u8_epp == 0u)
        return AST_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx / sm->u8_epp;
    if (!pids || pi >= np)
        return AST_ERR_CORRUPT;
    const void* base = NULL;
    int rc = ast_part_acquire_ro(st, pids[pi], &base);
    if (rc != AST_OK)
        return rc;
    *out = ((const uint8_t*)base + MDS_AST_HDR_OFF)[idx - pi * sm->u8_epp];
    ast_part_release_ro(st, pids[pi]);
    return AST_OK;
}

int mds_ast_get_u32(ast_store_t* st, mds_ast_col_t col, uint32_t idx, uint32_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n || sm->u32_epp == 0u)
        return AST_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx / sm->u32_epp;
    if (!pids || pi >= np)
        return AST_ERR_CORRUPT;
    const void* base = NULL;
    int rc = ast_part_acquire_ro(st, pids[pi], &base);
    if (rc != AST_OK)
        return rc;
    *out = ((const uint32_t*)(const void*)((const uint8_t*)base + MDS_AST_HDR_OFF))[idx - pi * sm->u32_epp];
    ast_part_release_ro(st, pids[pi]);
    return AST_OK;
}

int mds_ast_is_ancestor(ast_store_t* st, uint32_t a, uint32_t b, int* out_yes)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (a >= sm->n || b >= sm->n)
        return AST_ERR_INVALID;
    if (a >= b) {
        *out_yes = 0;
        return AST_OK;
    }
    uint32_t ea = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, a, &ea);
    if (rc != AST_OK)
        return rc;
    *out_yes = (b < ea) ? 1 : 0;
    return AST_OK;
}

static uint64_t mds_ast_name_section_off(const mds_ast_smeta_t* sm, int is_role)
{
    if (!is_role)
        return 0u;
    return ((uint64_t)sm->nkinds + 1u) * sizeof(uint32_t) + (uint64_t)sm->kind_blob_bytes;
}

int mds_ast_name_at(ast_store_t* st, int is_role, uint32_t idx, char** out_str, size_t* out_len)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t cnt = is_role ? sm->nroles : sm->nkinds;
    if (idx >= cnt)
        return AST_ERR_INVALID;
    uint64_t sec = mds_ast_name_section_off(sm, is_role);
    uint32_t offs[2] = { 0u, 0u };
    int rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec + (uint64_t)idx * sizeof(uint32_t), 2u * sizeof(uint32_t),
        (uint8_t*)offs);
    if (rc != AST_OK)
        return rc;
    uint32_t blob_sz = is_role ? sm->role_blob_bytes : sm->kind_blob_bytes;
    if (offs[1] < offs[0] || offs[1] > blob_sz)
        return AST_ERR_CORRUPT;
    size_t slen = (size_t)(offs[1] - offs[0]);
    char* s = (char*)malloc(slen + 1u);
    if (!s)
        return AST_ERR_OOM;
    uint64_t blob_off = sec + ((uint64_t)cnt + 1u) * sizeof(uint32_t) + (uint64_t)offs[0];
    rc = mds_ast_read_bytes(st, AST_RT_NAMES, blob_off, slen, (uint8_t*)s);
    if (rc != AST_OK) {
        free(s);
        return rc;
    }
    s[slen] = '\0';
    *out_str = s;
    *out_len = slen;
    return AST_OK;
}

int mds_ast_find_name(ast_store_t* st, int is_role, const char* s, size_t len, uint32_t* out_idx, int* out_found)
{
    *out_found = 0;
    *out_idx = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t cnt = is_role ? sm->nroles : sm->nkinds;
    if (cnt == 0u)
        return AST_OK;
    uint32_t blob_sz = is_role ? sm->role_blob_bytes : sm->kind_blob_bytes;
    uint64_t sec = mds_ast_name_section_off(sm, is_role);
    size_t off_bytes = ((size_t)cnt + 1u) * sizeof(uint32_t);
    uint32_t* offs = (uint32_t*)malloc(off_bytes);
    if (!offs)
        return AST_ERR_OOM;
    int rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec, off_bytes, (uint8_t*)offs);
    if (rc != AST_OK) {
        free(offs);
        return rc;
    }
    uint8_t* blob = (uint8_t*)malloc(blob_sz ? (size_t)blob_sz : 1u);
    if (!blob) {
        free(offs);
        return AST_ERR_OOM;
    }
    rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec + off_bytes, blob_sz, blob);
    if (rc != AST_OK) {
        free(blob);
        free(offs);
        return rc;
    }
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t a = offs[i];
        uint32_t b = offs[i + 1u];
        if (b >= a && (size_t)(b - a) == len && b <= blob_sz && (len == 0u || memcmp(blob + a, s, len) == 0)) {
            *out_idx = i;
            *out_found = 1;
            break;
        }
    }
    free(blob);
    free(offs);
    return AST_OK;
}

int mds_ast_children(ast_store_t* st, uint32_t node, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t c = 0u;
    uint32_t lim = sm->n;
    if (node != MDS_AST_NONE) {
        if (node >= sm->n)
            return AST_ERR_INVALID;
        int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
        if (rc != AST_OK)
            return rc;
        if (lim <= node || lim > sm->n)
            return AST_ERR_CORRUPT;
        c = node + 1u;
    }
    mds_ast_rc_t erc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_epp);
    uint32_t* buf = NULL;
    uint32_t len = 0u, cap = 0u;
    int rc = AST_OK;
    while (c < lim) {
        rc = mds_ast_u32_push(&buf, &len, &cap, c);
        if (rc != AST_OK)
            break;
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != AST_OK)
            break;
        if (next_c <= c) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&erc);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return AST_OK;
}

int mds_ast_children_of_kind(ast_store_t* st, uint32_t node, uint32_t kind, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || kind >= sm->nkinds)
        return AST_ERR_INVALID;
    uint32_t lim = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
    if (rc != AST_OK)
        return rc;
    if (lim <= node || lim > sm->n)
        return AST_ERR_CORRUPT;
    mds_ast_rc_t erc, krc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_epp);
    uint32_t* buf = NULL;
    uint32_t len = 0u, cap = 0u;
    uint32_t c = node + 1u;
    while (c < lim) {
        uint16_t ck = 0u;
        rc = mds_ast_rc_u16(&krc, c, &ck);
        if (rc != AST_OK)
            break;
        if ((uint32_t)ck == kind) {
            rc = mds_ast_u32_push(&buf, &len, &cap, c);
            if (rc != AST_OK)
                break;
        }
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != AST_OK)
            break;
        if (next_c <= c) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&krc);
    mds_ast_rc_done(&erc);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return AST_OK;
}

int mds_ast_child_by_role(ast_store_t* st, uint32_t node, uint8_t role, uint32_t* out_child)
{
    *out_child = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || role >= sm->nroles)
        return AST_ERR_INVALID;
    if ((sm->flags & MDS_AST_FLAG_ROLE) == 0u)
        return AST_OK;
    uint32_t lim = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
    if (rc != AST_OK)
        return rc;
    if (lim <= node || lim > sm->n)
        return AST_ERR_CORRUPT;
    mds_ast_rc_t erc, rrc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_epp);
    mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_epp);
    uint32_t c = node + 1u;
    while (c < lim) {
        uint8_t cr = 0u;
        rc = mds_ast_rc_u8(&rrc, c, &cr);
        if (rc != AST_OK)
            break;
        if (cr == role) {
            *out_child = c;
            break;
        }
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != AST_OK)
            break;
        if (next_c <= c) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&rrc);
    mds_ast_rc_done(&erc);
    return rc;
}

int mds_ast_ancestor_of_kind(ast_store_t* st, uint32_t node, uint32_t kind, uint32_t* out_anc)
{
    *out_anc = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || kind >= sm->nkinds)
        return AST_ERR_INVALID;
    mds_ast_rc_t prc, krc;
    mds_ast_rc_init(&prc, st, AST_RT_PARENT, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_epp);
    uint32_t p = MDS_AST_NONE;
    int rc = mds_ast_rc_u32(&prc, node, &p);
    if (rc == AST_OK && p != MDS_AST_NONE && p >= node)
        rc = AST_ERR_CORRUPT;
    while (rc == AST_OK && p != MDS_AST_NONE) {
        uint16_t pk = 0u;
        rc = mds_ast_rc_u16(&krc, p, &pk);
        if (rc != AST_OK)
            break;
        if ((uint32_t)pk == kind) {
            *out_anc = p;
            break;
        }
        uint32_t np = MDS_AST_NONE;
        rc = mds_ast_rc_u32(&prc, p, &np);
        if (rc != AST_OK)
            break;
        if (np != MDS_AST_NONE && np >= p) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        p = np;
    }
    mds_ast_rc_done(&krc);
    mds_ast_rc_done(&prc);
    return rc;
}

static inline int mds_ast_bit_test(const uint64_t* bits, uint32_t nwords, uint32_t k)
{
    uint32_t w = k >> 6;
    return w < nwords && ((bits[w] >> (k & 63u)) & 1u) != 0u;
}

int mds_ast_ancestor_any(ast_store_t* st, uint32_t node, const uint64_t* bits, uint32_t nwords, uint32_t* out_anc)
{
    *out_anc = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n)
        return AST_ERR_INVALID;
    mds_ast_rc_t prc, krc;
    mds_ast_rc_init(&prc, st, AST_RT_PARENT, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_epp);
    uint32_t p = MDS_AST_NONE;
    int rc = mds_ast_rc_u32(&prc, node, &p);
    if (rc == AST_OK && p != MDS_AST_NONE && p >= node)
        rc = AST_ERR_CORRUPT;
    while (rc == AST_OK && p != MDS_AST_NONE) {
        uint16_t pk = 0u;
        rc = mds_ast_rc_u16(&krc, p, &pk);
        if (rc != AST_OK)
            break;
        if (mds_ast_bit_test(bits, nwords, pk)) {
            *out_anc = p;
            break;
        }
        uint32_t np = MDS_AST_NONE;
        rc = mds_ast_rc_u32(&prc, p, &np);
        if (rc != AST_OK)
            break;
        if (np != MDS_AST_NONE && np >= p) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        p = np;
    }
    mds_ast_rc_done(&krc);
    mds_ast_rc_done(&prc);
    return rc;
}

int mds_ast_copy_column(ast_store_t* st, mds_ast_col_t col, void** out_buf, size_t* out_bytes)
{
    *out_buf = NULL;
    *out_bytes = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    size_t esz = 4u;
    if (col == MDS_AST_COL_KIND)
        esz = 2u;
    else if (col == MDS_AST_COL_ROLE)
        esz = 1u;
    if (col == MDS_AST_COL_ROLE && (sm->flags & MDS_AST_FLAG_ROLE) == 0u)
        return AST_ERR_NOTFOUND;
    if ((col == MDS_AST_COL_TOK || col == MDS_AST_COL_TOK_END) && (sm->flags & MDS_AST_FLAG_TOK) == 0u)
        return AST_ERR_NOTFOUND;
    if (col == MDS_AST_COL_VALUE && (sm->flags & MDS_AST_FLAG_VALUE) == 0u)
        return AST_ERR_NOTFOUND;

    size_t total = (size_t)sm->n * esz;
    uint8_t* buf = (uint8_t*)malloc(total ? total : 1u);
    if (!buf)
        return AST_ERR_OOM;
    int rc = mds_ast_read_bytes(st, mds_ast_col_to_rt(col), 0u, total, buf);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_buf = buf;
    *out_bytes = total;
    return AST_OK;
}

static int mds_ast_kind_range(ast_store_t* st, uint32_t kind, uint32_t* out_lo, uint32_t* out_hi)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (kind >= sm->nkinds)
        return AST_ERR_INVALID;
    mds_ast_rc_t orc;
    mds_ast_rc_init(&orc, st, AST_RT_KIND_OFF, sm->u32_epp);
    uint32_t lo = 0u, hi = 0u;
    int rc = mds_ast_rc_u32(&orc, kind, &lo);
    if (rc == AST_OK)
        rc = mds_ast_rc_u32(&orc, kind + 1u, &hi);
    mds_ast_rc_done(&orc);
    if (rc != AST_OK)
        return rc;
    if (hi < lo || hi > sm->n)
        return AST_ERR_CORRUPT;
    *out_lo = lo;
    *out_hi = hi;
    return AST_OK;
}

static int mds_ast_lower_bound(mds_ast_rc_t* kirc, uint32_t lo, uint32_t hi, uint32_t key, uint32_t* out_pos)
{
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t mv = 0u;
        int rc = mds_ast_rc_u32(kirc, mid, &mv);
        if (rc != AST_OK)
            return rc;
        if (mv < key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *out_pos = lo;
    return AST_OK;
}

int mds_ast_of_kind(ast_store_t* st, uint32_t root, uint32_t kind, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t lo = 0u, hi = 0u;
    int rc = mds_ast_kind_range(st, kind, &lo, &hi);
    if (rc != AST_OK)
        return rc;
    if (root != MDS_AST_NONE) {
        if (root >= sm->n)
            return AST_ERR_INVALID;
        uint32_t lim = 0u;
        rc = mds_ast_get_u32(st, MDS_AST_COL_END, root, &lim);
        if (rc != AST_OK)
            return rc;
        if (lim <= root || lim > sm->n)
            return AST_ERR_CORRUPT;
        mds_ast_rc_t kirc;
        mds_ast_rc_init(&kirc, st, AST_RT_KIND_IDS, sm->u32_epp);
        uint32_t a = lo;
        rc = mds_ast_lower_bound(&kirc, lo, hi, root, &a);
        if (rc == AST_OK)
            rc = mds_ast_lower_bound(&kirc, a, hi, lim, &hi);
        mds_ast_rc_done(&kirc);
        if (rc != AST_OK)
            return rc;
        lo = a;
    }
    uint32_t cnt = hi - lo;
    if (cnt == 0u)
        return AST_OK;
    uint32_t* buf = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
    if (!buf)
        return AST_ERR_OOM;
    rc = mds_ast_read_bytes(st, AST_RT_KIND_IDS, (uint64_t)lo * sizeof(uint32_t), (size_t)cnt * sizeof(uint32_t),
        (uint8_t*)buf);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    for (uint32_t j = 0u; j < cnt; j++) {
        if (buf[j] >= sm->n) {
            free(buf);
            return AST_ERR_CORRUPT;
        }
    }
    *out_ids = buf;
    *out_n = cnt;
    return AST_OK;
}

static int mds_ast_u32_cmp(const void* a, const void* b)
{
    uint32_t x = *(const uint32_t*)a;
    uint32_t y = *(const uint32_t*)b;
    return (x > y) - (x < y);
}

static int mds_ast_match_rest(const mds_ast_find_spec_t* spec, mds_ast_rc_t* rrc, mds_ast_rc_t* vrc,
    uint32_t i, uint16_t k, int* out_ok)
{
    if (spec->has_kind == 1u && k != spec->single_kind) {
        *out_ok = 0;
        return AST_OK;
    }
    if (spec->has_kind == 2u && !mds_ast_bit_test(spec->kind_bits, spec->kind_nwords, k)) {
        *out_ok = 0;
        return AST_OK;
    }
    if (spec->has_role) {
        uint8_t r = 0u;
        int rc = mds_ast_rc_u8(rrc, i, &r);
        if (rc != AST_OK)
            return rc;
        if (!mds_ast_bit_test(spec->role_bits, 4u, r)) {
            *out_ok = 0;
            return AST_OK;
        }
    }
    if (spec->has_value) {
        uint32_t v = 0u;
        int rc = mds_ast_rc_u32(vrc, i, &v);
        if (rc != AST_OK)
            return rc;
        if (v != spec->value) {
            *out_ok = 0;
            return AST_OK;
        }
    }
    *out_ok = 1;
    return AST_OK;
}

static inline void mds_ast_spec_kind_masks(const mds_ast_find_spec_t* spec, uint32_t nkinds,
    uint64_t* out_qlo, uint64_t* out_qhi, int* out_has_q,
    uint64_t* out_nulo, uint64_t* out_nuhi)
{
    uint64_t qlo = 0u, qhi = 0u;
    int has_q = 0;
    if (spec->has_kind == 1u) {
        mds_ast_kind_mask_add(&qlo, &qhi, spec->single_kind);
        has_q = 1;
    } else if (spec->has_kind == 2u) {
        has_q = 1;
        uint32_t nw = spec->kind_nwords;
        if (nw > 0u)
            qlo = spec->kind_bits[0];
        for (uint32_t w = 1u; w < nw; w++)
            qhi |= spec->kind_bits[w];
    }
    uint64_t nulo = 0u, nuhi = 0u;
    if (spec->has_not_under == 1u) {
        mds_ast_kind_mask_add(&nulo, &nuhi, spec->single_not_under);
    } else if (spec->has_not_under == 2u) {
        uint32_t nw = spec->not_under_nwords;
        if (nw > 0u)
            nulo = spec->not_under_bits[0];
        for (uint32_t w = 1u; w < nw; w++)
            nuhi |= spec->not_under_bits[w];
    }
    (void)nkinds;
    *out_qlo = qlo;
    *out_qhi = qhi;
    *out_has_q = has_q;
    *out_nulo = nulo;
    *out_nuhi = nuhi;
}

static inline int mds_ast_blk_can_skip(const mds_ast_blk_sum_t* blk, uint32_t b_end,
    uint32_t abs_min_d, uint32_t abs_max_d,
    int has_q, uint64_t qlo, uint64_t qhi,
    int has_nu, uint64_t nulo, uint64_t nuhi)
{
    int depth_disjoint = (blk->max_depth < abs_min_d || blk->min_depth > abs_max_d);
    int kind_disjoint = has_q && ((blk->kind_lo & qlo) == 0u && (blk->kind_hi & qhi) == 0u);
    if (!depth_disjoint && !kind_disjoint)
        return 0;
    if (!has_nu)
        return 1;
    // Sound with notUnderKind: skip only if no notUnderKind exists in block OR no subtree escapes block
    if ((blk->kind_lo & nulo) == 0u && (blk->kind_hi & nuhi) == 0u)
        return 1;
    return blk->max_end <= b_end;
}

static int mds_ast_filter_sorted_ids(ast_store_t* st, const uint32_t* ids, uint32_t cnt,
    const mds_ast_find_spec_t* spec, uint32_t abs_min_d, uint32_t abs_max_d,
    uint32_t** out_ids, uint32_t* out_n)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    mds_ast_rc_t drc, rrc, vrc;
    mds_ast_rc_init(&drc, st, AST_RT_DEPTH, sm->u32_epp);
    mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_epp);
    mds_ast_rc_init(&vrc, st, AST_RT_VALUE, sm->u32_epp);
    uint32_t* buf = NULL;
    uint32_t len = 0u, cap = 0u;
    uint32_t limit = spec->limit;
    int rc = AST_OK;
    for (uint32_t j = 0u; j < cnt; j++) {
        uint32_t id = ids[j];
        if (id >= sm->n) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        uint32_t d = 0u;
        rc = mds_ast_rc_u32(&drc, id, &d);
        if (rc != AST_OK)
            break;
        if (d < abs_min_d || d > abs_max_d)
            continue;
        if (spec->has_role) {
            uint8_t r = 0u;
            rc = mds_ast_rc_u8(&rrc, id, &r);
            if (rc != AST_OK)
                break;
            if (!mds_ast_bit_test(spec->role_bits, 4u, r))
                continue;
        }
        if (spec->has_value) {
            uint32_t v = 0u;
            rc = mds_ast_rc_u32(&vrc, id, &v);
            if (rc != AST_OK)
                break;
            if (v != spec->value)
                continue;
        }
        rc = mds_ast_u32_push(&buf, &len, &cap, id);
        if (rc != AST_OK || len == limit)
            break;
    }
    mds_ast_rc_done(&vrc);
    mds_ast_rc_done(&rrc);
    mds_ast_rc_done(&drc);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return AST_OK;
}

int mds_ast_find_in_subtree(ast_store_t* st, uint32_t root, const mds_ast_find_spec_t* spec,
    uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (root >= sm->n)
        return AST_ERR_INVALID;
    if (spec->limit == 0u || spec->min_depth > spec->max_depth || spec->has_kind == 3u)
        return AST_OK;
    if (spec->has_role && (sm->flags & MDS_AST_FLAG_ROLE) == 0u)
        return AST_OK;
    if (spec->has_value && (sm->flags & MDS_AST_FLAG_VALUE) == 0u)
        return AST_OK;

    mds_ast_rt_t rt;
    int rc = mds_ast_rt_get(st, &rt);
    if (rc != AST_OK)
        return rc;

    uint32_t lim = 0u, base_d = 0u;
    rc = mds_ast_get_u32(st, MDS_AST_COL_END, root, &lim);
    if (rc == AST_OK)
        rc = mds_ast_get_u32(st, MDS_AST_COL_DEPTH, root, &base_d);
    if (rc != AST_OK)
        return rc;
    if (lim <= root || lim > sm->n)
        return AST_ERR_CORRUPT;
    if (spec->min_depth > UINT32_MAX - base_d)
        return AST_OK;
    uint32_t abs_min_d = base_d + spec->min_depth;
    uint32_t abs_max_d = (spec->max_depth >= UINT32_MAX - base_d) ? UINT32_MAX : (base_d + spec->max_depth);

    // Indexed fast path 1: single kind with no notUnderKind
    if (spec->has_kind == 1u && spec->has_not_under == 0u) {
        uint32_t* kids = NULL;
        uint32_t kcnt = 0u;
        rc = mds_ast_of_kind(st, root, spec->single_kind, &kids, &kcnt);
        if (rc != AST_OK || kcnt == 0u)
            return rc;
        if (spec->min_depth == 0u && spec->max_depth == UINT32_MAX && !spec->has_role && !spec->has_value) {
            *out_ids = kids;
            *out_n = kcnt < spec->limit ? kcnt : spec->limit;
            return AST_OK;
        }
        rc = mds_ast_filter_sorted_ids(st, kids, kcnt, spec, abs_min_d, abs_max_d, out_ids, out_n);
        free(kids);
        return rc;
    }

    // Indexed fast path 2: selective multi-kind query with no notUnderKind
    if (spec->has_kind == 2u && spec->has_not_under == 0u) {
        uint64_t total_k = 0u;
        uint32_t sub_sz = lim - root;
        for (uint32_t w = 0u; w < spec->kind_nwords && rc == AST_OK; w++) {
            uint64_t bits = spec->kind_bits[w];
            while (bits != 0u) {
                uint32_t k = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                if (k >= sm->nkinds)
                    continue;
                uint32_t klo = 0u, khi = 0u;
                rc = mds_ast_kind_range(st, k, &klo, &khi);
                if (rc != AST_OK)
                    break;
                total_k += (khi - klo);
            }
        }
        if (rc != AST_OK)
            return rc;
        if (total_k == 0u)
            return AST_OK;
        if (total_k <= (uint64_t)(sub_sz >> 2) + 64u && total_k <= (1u << 22)) {
            uint32_t* merged = (uint32_t*)malloc((size_t)total_k * sizeof(uint32_t));
            if (!merged)
                return AST_ERR_OOM;
            uint32_t mn = 0u;
            for (uint32_t w = 0u; w < spec->kind_nwords && rc == AST_OK; w++) {
                uint64_t bits = spec->kind_bits[w];
                while (bits != 0u) {
                    uint32_t k = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                    bits &= bits - 1u;
                    if (k >= sm->nkinds)
                        continue;
                    uint32_t* kids = NULL;
                    uint32_t kcnt = 0u;
                    rc = mds_ast_of_kind(st, root, k, &kids, &kcnt);
                    if (rc != AST_OK)
                        break;
                    if (kcnt > 0u) {
                        if ((uint64_t)mn + kcnt <= total_k) {
                            memcpy(merged + mn, kids, (size_t)kcnt * sizeof(uint32_t));
                            mn += kcnt;
                        }
                        free(kids);
                    }
                }
            }
            if (rc != AST_OK) {
                free(merged);
                return rc;
            }
            if (mn == 0u) {
                free(merged);
                return AST_OK;
            }
            if (mn > 1u)
                qsort(merged, mn, sizeof(uint32_t), mds_ast_u32_cmp);
            if (spec->min_depth == 0u && spec->max_depth == UINT32_MAX && !spec->has_role && !spec->has_value) {
                *out_ids = merged;
                *out_n = mn < spec->limit ? mn : spec->limit;
                return AST_OK;
            }
            rc = mds_ast_filter_sorted_ids(st, merged, mn, spec, abs_min_d, abs_max_d, out_ids, out_n);
            free(merged);
            return rc;
        }
    }

    uint64_t qlo = 0u, qhi = 0u, nulo = 0u, nuhi = 0u;
    int has_q = 0;
    mds_ast_spec_kind_masks(spec, sm->nkinds, &qlo, &qhi, &has_q, &nulo, &nuhi);
    uint32_t blk_epp = sm->u32_epp;
    uint64_t blk_inv = ast_fastdiv32_inv(blk_epp);
    uint32_t nblks = rt.hdr->blk_count;

    mds_ast_rc_t krc, erc, drc, rrc, vrc;
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_epp);
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_epp);
    mds_ast_rc_init(&drc, st, AST_RT_DEPTH, sm->u32_epp);
    mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_epp);
    mds_ast_rc_init(&vrc, st, AST_RT_VALUE, sm->u32_epp);

    uint32_t* buf = NULL;
    uint32_t len = 0u, cap = 0u;
    uint32_t limit = spec->limit;

    if (base_d >= abs_min_d && base_d <= abs_max_d) {
        uint16_t rk = 0u;
        int ok = 0;
        rc = mds_ast_rc_u16(&krc, root, &rk);
        if (rc == AST_OK)
            rc = mds_ast_match_rest(spec, &rrc, &vrc, root, rk, &ok);
        if (rc == AST_OK && ok) {
            rc = mds_ast_u32_push(&buf, &len, &cap, root);
            if (rc == AST_OK && len == limit)
                goto done_scan;
        }
    }

    // Block-accelerated preorder scan using meta-resident idx.mds kind-bloom & depth [min, max]
    uint32_t i = root + 1u;
    uint32_t cur_blk = UINT32_MAX;
    uint32_t cur_blk_end = 0u;
    int has_nu = (spec->has_not_under != 0u);
    while (rc == AST_OK && i < lim) {
        if (i >= cur_blk_end) {
            uint32_t b = ast_fastdiv32_q(i, blk_epp, blk_inv);
            while (b < nblks) {
                uint32_t b_end = (b + 1u) * blk_epp;
                if (b_end > lim)
                    b_end = lim;
                if (mds_ast_blk_can_skip(&rt.blks[b], b_end, abs_min_d, abs_max_d,
                        has_q, qlo, qhi, has_nu, nulo, nuhi)) {
                    i = b_end;
                    if (i >= lim)
                        goto done_scan;
                    b++;
                    continue;
                }
                cur_blk = b;
                cur_blk_end = b_end;
                break;
            }
            if (b >= nblks)
                break;
            (void)cur_blk;
        }

        if (spec->has_not_under == 1u) {
            uint16_t k = 0u;
            rc = mds_ast_rc_u16(&krc, i, &k);
            if (rc != AST_OK)
                break;
            if (k == spec->single_not_under) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != AST_OK)
                    break;
                if (ei <= i) {
                    rc = AST_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != AST_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != AST_OK)
                    break;
                if (ei <= i) {
                    rc = AST_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                int ok = 0;
                rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != AST_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != AST_OK || len == limit)
                        break;
                }
            }
            i++;
        } else if (spec->has_not_under == 2u) {
            uint16_t k = 0u;
            rc = mds_ast_rc_u16(&krc, i, &k);
            if (rc != AST_OK)
                break;
            if (mds_ast_bit_test(spec->not_under_bits, spec->not_under_nwords, k)) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != AST_OK)
                    break;
                if (ei <= i) {
                    rc = AST_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != AST_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != AST_OK)
                    break;
                if (ei <= i) {
                    rc = AST_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                int ok = 0;
                rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != AST_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != AST_OK || len == limit)
                        break;
                }
            }
            i++;
        } else {
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != AST_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != AST_OK)
                    break;
                if (ei <= i) {
                    rc = AST_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                uint16_t k = 0u;
                int ok = 0;
                rc = mds_ast_rc_u16(&krc, i, &k);
                if (rc == AST_OK)
                    rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != AST_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != AST_OK || len == limit)
                        break;
                }
            }
            i++;
        }
    }

done_scan:
    mds_ast_rc_done(&vrc);
    mds_ast_rc_done(&rrc);
    mds_ast_rc_done(&drc);
    mds_ast_rc_done(&erc);
    mds_ast_rc_done(&krc);
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return AST_OK;
}

static int mds_ast_join_grow(uint32_t** stk, uint32_t** stk_end, uint32_t* cap, uint32_t* s_in, uint32_t* e_in)
{
    uint32_t nc = (*cap <= (UINT32_MAX >> 1)) ? (*cap << 1) : UINT32_MAX;
    if (nc <= *cap)
        return AST_ERR_OOM;
    if (*stk == s_in) {
        uint32_t* ns = (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        uint32_t* ne = (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        if (!ns || !ne) {
            free(ns);
            free(ne);
            return AST_ERR_OOM;
        }
        memcpy(ns, s_in, (size_t)(*cap) * sizeof(uint32_t));
        memcpy(ne, e_in, (size_t)(*cap) * sizeof(uint32_t));
        *stk = ns;
        *stk_end = ne;
    } else {
        uint32_t* ns = (uint32_t*)realloc(*stk, (size_t)nc * sizeof(uint32_t));
        if (!ns)
            return AST_ERR_OOM;
        *stk = ns;
        uint32_t* ne = (uint32_t*)realloc(*stk_end, (size_t)nc * sizeof(uint32_t));
        if (!ne)
            return AST_ERR_OOM;
        *stk_end = ne;
    }
    *cap = nc;
    return AST_OK;
}

int mds_ast_subtrees_join(ast_store_t* st, uint32_t outer_k, uint32_t inner_k, int direct_only,
    uint32_t limit, uint32_t** out_pairs, uint32_t* out_npairs)
{
    *out_pairs = NULL;
    *out_npairs = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (outer_k >= sm->nkinds || inner_k >= sm->nkinds)
        return AST_ERR_INVALID;
    if (limit == 0u)
        return AST_OK;

    uint32_t alo = 0u, ahi = 0u, blo = 0u, bhi = 0u;
    int rc = mds_ast_kind_range(st, outer_k, &alo, &ahi);
    if (rc == AST_OK)
        rc = mds_ast_kind_range(st, inner_k, &blo, &bhi);
    if (rc != AST_OK || alo == ahi || blo == bhi)
        return rc;

    mds_ast_rc_t arc, brc, erc;
    mds_ast_rc_init(&arc, st, AST_RT_KIND_IDS, sm->u32_epp);
    mds_ast_rc_init(&brc, st, AST_RT_KIND_IDS, sm->u32_epp);
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_epp);

    uint32_t s_in[64] = { 0 };
    uint32_t e_in[64] = { 0 };
    uint32_t* stk = s_in;
    uint32_t* stk_end = e_in;
    uint32_t stk_cap = 64u, sp = 0u;
    uint32_t* buf = NULL;
    uint32_t len = 0u, cap = 0u, ia = alo;

    for (uint32_t ib = blo; ib < bhi && rc == AST_OK; ib++) {
        uint32_t b = 0u;
        rc = mds_ast_rc_u32(&brc, ib, &b);
        if (rc != AST_OK)
            break;
        if (b >= sm->n) {
            rc = AST_ERR_CORRUPT;
            break;
        }
        while (ia < ahi) {
            uint32_t a = 0u;
            rc = mds_ast_rc_u32(&arc, ia, &a);
            if (rc != AST_OK)
                break;
            if (a >= sm->n) {
                rc = AST_ERR_CORRUPT;
                break;
            }
            if (a >= b)
                break;
            ia++;
            uint32_t ea = 0u;
            rc = mds_ast_rc_u32(&erc, a, &ea);
            if (rc != AST_OK)
                break;
            if (ea <= b)
                continue;
            while (sp > 0u && stk_end[sp - 1u] <= a)
                sp--;
            if (sp == stk_cap) {
                rc = mds_ast_join_grow(&stk, &stk_end, &stk_cap, s_in, e_in);
                if (rc != AST_OK)
                    break;
            }
            stk[sp] = a;
            stk_end[sp] = ea;
            sp++;
        }
        if (rc != AST_OK)
            break;
        while (sp > 0u && stk_end[sp - 1u] <= b)
            sp--;
        if (direct_only) {
            if (sp == 0u)
                continue;
            rc = mds_ast_u32_push(&buf, &len, &cap, stk[sp - 1u]);
            if (rc == AST_OK)
                rc = mds_ast_u32_push(&buf, &len, &cap, b);
            if (rc != AST_OK || (len >> 1) == limit)
                break;
        } else {
            for (uint32_t j = 0u; j < sp; j++) {
                rc = mds_ast_u32_push(&buf, &len, &cap, stk[j]);
                if (rc == AST_OK)
                    rc = mds_ast_u32_push(&buf, &len, &cap, b);
                if (rc != AST_OK || (len >> 1) == limit)
                    goto join_done;
            }
        }
    }

join_done:
    mds_ast_rc_done(&erc);
    mds_ast_rc_done(&brc);
    mds_ast_rc_done(&arc);
    if (stk != s_in) {
        free(stk);
        free(stk_end);
    }
    if (rc != AST_OK) {
        free(buf);
        return rc;
    }
    *out_pairs = buf;
    *out_npairs = len >> 1;
    return AST_OK;
}

static int mds_ast_streams_eq(ast_store_t* a, ast_store_t* b, int which, uint64_t total_bytes,
    uint8_t* ba, uint8_t* bb, size_t chunk, int* out_eq)
{
    uint64_t off = 0u;
    while (off < total_bytes) {
        size_t take = (total_bytes - off) < chunk ? (size_t)(total_bytes - off) : chunk;
        int rc = mds_ast_read_bytes(a, which, off, take, ba);
        if (rc != AST_OK)
            return rc;
        rc = mds_ast_read_bytes(b, which, off, take, bb);
        if (rc != AST_OK)
            return rc;
        if (memcmp(ba, bb, take) != 0) {
            *out_eq = 0;
            return AST_OK;
        }
        off += take;
    }
    *out_eq = 1;
    return AST_OK;
}

int mds_ast_equals(ast_store_t* a, ast_store_t* b, int* out_eq)
{
    *out_eq = 0;
    if (a == b) {
        *out_eq = 1;
        return AST_OK;
    }
    const mds_ast_smeta_t* sa = mds_ast_sm_const(a);
    const mds_ast_smeta_t* sb = mds_ast_sm_const(b);
    if (sa->n != sb->n || sa->nkinds != sb->nkinds || sa->nroles != sb->nroles || sa->flags != sb->flags
        || sa->kind_blob_bytes != sb->kind_blob_bytes || sa->role_blob_bytes != sb->role_blob_bytes)
        return AST_OK;
    uint8_t* scratch = (uint8_t*)malloc(8192u);
    if (!scratch)
        return AST_ERR_OOM;
    uint8_t* ba = scratch;
    uint8_t* bb = scratch + 4096u;
    uint64_t n = sa->n;
    uint64_t nbytes = ((uint64_t)sa->nkinds + 1u) * 4u + sa->kind_blob_bytes + ((uint64_t)sa->nroles + 1u) * 4u
        + sa->role_blob_bytes;
    int eq = 1;
    int rc = mds_ast_streams_eq(a, b, AST_RT_NAMES, nbytes, ba, bb, 4096u, &eq);
    if (rc == AST_OK && eq && n > 0u)
        rc = mds_ast_streams_eq(a, b, AST_RT_KIND, n * 2u, ba, bb, 4096u, &eq);
    if (rc == AST_OK && eq && n > 0u)
        rc = mds_ast_streams_eq(a, b, AST_RT_END, n * 4u, ba, bb, 4096u, &eq);
    if (rc == AST_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_ROLE))
        rc = mds_ast_streams_eq(a, b, AST_RT_ROLE, n, ba, bb, 4096u, &eq);
    if (rc == AST_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_TOK)) {
        rc = mds_ast_streams_eq(a, b, AST_RT_TOK, n * 4u, ba, bb, 4096u, &eq);
        if (rc == AST_OK && eq)
            rc = mds_ast_streams_eq(a, b, AST_RT_TOK_END, n * 4u, ba, bb, 4096u, &eq);
    }
    if (rc == AST_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_VALUE))
        rc = mds_ast_streams_eq(a, b, AST_RT_VALUE, n * 4u, ba, bb, 4096u, &eq);
    free(scratch);
    if (rc == AST_OK)
        *out_eq = eq;
    return rc;
}

static int mds_ast_copy_stream_between(ast_store_t* dst, const uint32_t* dpids, uint32_t dnp,
    ast_store_t* src, int which, uint64_t total_bytes, uint32_t esz)
{
    uint32_t cap = mds_ast_expected_u8(dst);
    uint64_t off = 0u;
    for (uint32_t i = 0u; i < dnp; i++) {
        void* base = NULL;
        int rc = ast_part_acquire_rw(dst, dpids[i], &base);
        if (rc != AST_OK)
            return rc;
        size_t take = (total_bytes - off) < (uint64_t)cap ? (size_t)(total_bytes - off) : (size_t)cap;
        uint32_t items = esz ? (uint32_t)(take / esz) : (uint32_t)take;
        mds_ast_init_dpart(dst, dpids[i], base, items, MDS_AST_HDR_OFF + (uint32_t)take);
        if (take > 0u)
            rc = mds_ast_read_bytes(src, which, off, take, (uint8_t*)base + MDS_AST_HDR_OFF);
        ast_part_release_rw(dst, dpids[i], rc == AST_OK ? 1 : 0);
        if (rc != AST_OK)
            return rc;
        rc = ast_part_seal(dst, dpids[i]);
        if (rc != AST_OK)
            return rc;
        off += take;
    }
    return AST_OK;
}

int mds_ast_clone(ast_store_t* dst, ast_store_t* src)
{
    if (!dst || !src)
        return AST_ERR_INVALID;
    if (ast_store_is_readonly(dst))
        return AST_ERR_RDONLY;
    const mds_ast_smeta_t* ss = mds_ast_sm_const(src);
    uint32_t u8_epp = mds_ast_expected_u8(dst);
    uint32_t u16_epp = u8_epp >> 1;
    uint32_t u32_epp = u8_epp >> 2;
    uint64_t n = ss->n;
    uint64_t nbytes = ((uint64_t)ss->nkinds + 1u) * 4u + ss->kind_blob_bytes + ((uint64_t)ss->nroles + 1u) * 4u
        + ss->role_blob_bytes;

    mds_ast_smeta_t dm = *ss;
    dm.u32_epp = u32_epp;
    dm.u16_epp = u16_epp;
    dm.u8_epp = u8_epp;
    dm.p_kind = mds_ast_parts_for(n, u16_epp);
    dm.p_parent = mds_ast_parts_for(n, u32_epp);
    dm.p_end = mds_ast_parts_for(n, u32_epp);
    dm.p_depth = mds_ast_parts_for(n, u32_epp);
    dm.p_orig = mds_ast_parts_for(n, u32_epp);
    dm.p_kind_ids = mds_ast_parts_for(n, u32_epp);
    dm.p_kind_off = mds_ast_parts_for((uint64_t)ss->nkinds + 1u, u32_epp);
    dm.p_role = (ss->flags & MDS_AST_FLAG_ROLE) ? mds_ast_parts_for(n, u8_epp) : 0u;
    dm.p_tok = (ss->flags & MDS_AST_FLAG_TOK) ? mds_ast_parts_for(n, u32_epp) : 0u;
    dm.p_tok_end = (ss->flags & MDS_AST_FLAG_TOK) ? mds_ast_parts_for(n, u32_epp) : 0u;
    dm.p_value = (ss->flags & MDS_AST_FLAG_VALUE) ? mds_ast_parts_for(n, u32_epp) : 0u;
    dm.p_names = mds_ast_parts_for(nbytes, u8_epp);
    dm.blk_count = dm.p_end;

    uint64_t tot64 = (uint64_t)dm.p_kind + dm.p_parent + dm.p_end + dm.p_depth + dm.p_orig + dm.p_kind_ids
        + dm.p_kind_off + dm.p_role + dm.p_tok + dm.p_tok_end + dm.p_value + dm.p_names;
    if (tot64 > (1u << 24))
        return AST_ERR_FULL;
    uint32_t tot = (uint32_t)tot64;
    size_t off_blks = 0u, rbytes_tot = 0u;
    int rc = mds_ast_rt_layout(tot, dm.blk_count, &off_blks, &rbytes_tot);
    if (rc != AST_OK)
        return rc;
    uint32_t* alloc_pids = tot ? (uint32_t*)malloc((size_t)tot * sizeof(uint32_t)) : NULL;
    if (tot && !alloc_pids)
        return AST_ERR_OOM;
    uint32_t alloc_cnt = 0u;
    for (uint32_t i = 0u; i < tot; i++) {
        uint32_t pid = AST_INVALID_ID;
        rc = ast_part_alloc(dst, AST_PART_ACTIVE, &pid);
        if (rc != AST_OK) {
            for (uint32_t j = 0u; j < alloc_cnt; j++)
                (void)ast_part_free(dst, alloc_pids[j]);
            free(alloc_pids);
            return rc;
        }
        alloc_pids[alloc_cnt++] = pid;
    }

    rc = ast_store_routing_resize(dst, rbytes_tot);
    if (rc != AST_OK) {
        for (uint32_t j = 0u; j < alloc_cnt; j++)
            (void)ast_part_free(dst, alloc_pids[j]);
        free(alloc_pids);
        return rc;
    }
    void* rbase = ast_store_routing_ptr(dst, NULL);
    memset(rbase, 0, rbytes_tot);
    mds_ast_rt_hdr_t* rh = (mds_ast_rt_hdr_t*)rbase;
    rh->magic = MDS_AST_RT_MAGIC;
    rh->total_parts = tot;
    rh->blk_count = dm.blk_count;

    uint32_t* rt_pids = (uint32_t*)(void*)((uint8_t*)rbase + sizeof(mds_ast_rt_hdr_t));
    if (tot > 0u)
        memcpy(rt_pids, alloc_pids, (size_t)tot * sizeof(uint32_t));

    // Recompute per-block kind-bloom & depth [min, max] for dst's partitionSize
    mds_ast_blk_sum_t* blks = (mds_ast_blk_sum_t*)(void*)((uint8_t*)rbase + off_blks);
    if (dm.blk_count > 0u) {
        mds_ast_rc_t skrc, sdrc, serc;
        mds_ast_rc_init(&skrc, src, AST_RT_KIND, ss->u16_epp);
        mds_ast_rc_init(&sdrc, src, AST_RT_DEPTH, ss->u32_epp);
        mds_ast_rc_init(&serc, src, AST_RT_END, ss->u32_epp);
        for (uint32_t b = 0u; b < dm.blk_count && rc == AST_OK; b++) {
            uint32_t lo = b * u32_epp;
            uint32_t hi = lo + u32_epp;
            if (hi > ss->n)
                hi = ss->n;
            uint64_t klo = 0u, khi = 0u;
            uint32_t md = UINT32_MAX, xd = 0u, xe = 0u;
            for (uint32_t i = lo; i < hi; i++) {
                uint16_t kv = 0u;
                uint32_t dv = 0u, ev = 0u;
                rc = mds_ast_rc_u16(&skrc, i, &kv);
                if (rc == AST_OK)
                    rc = mds_ast_rc_u32(&sdrc, i, &dv);
                if (rc == AST_OK)
                    rc = mds_ast_rc_u32(&serc, i, &ev);
                if (rc != AST_OK)
                    break;
                mds_ast_kind_mask_add(&klo, &khi, kv);
                if (dv < md)
                    md = dv;
                if (dv > xd)
                    xd = dv;
                if (ev > xe)
                    xe = ev;
            }
            blks[b].kind_lo = klo;
            blks[b].kind_hi = khi;
            blks[b].min_depth = md;
            blks[b].max_depth = xd;
            blks[b].max_end = xe;
            blks[b].pad0 = 0u;
        }
        mds_ast_rc_done(&serc);
        mds_ast_rc_done(&sdrc);
        mds_ast_rc_done(&skrc);
        if (rc != AST_OK) {
            for (uint32_t j = 0u; j < alloc_cnt; j++)
                (void)ast_part_free(dst, alloc_pids[j]);
            free(alloc_pids);
            return rc;
        }
    }

    ast_store_mark_routing_dirty(dst, 0u, rbytes_tot);
    *mds_ast_sm(dst) = dm;

    uint32_t cnt = 0u;
    if (rc == AST_OK && dm.p_kind > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND, &cnt), cnt, src, AST_RT_KIND, n * 2u, 2u);
    if (rc == AST_OK && dm.p_parent > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_PARENT, &cnt), cnt, src, AST_RT_PARENT, n * 4u, 4u);
    if (rc == AST_OK && dm.p_end > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_END, &cnt), cnt, src, AST_RT_END, n * 4u, 4u);
    if (rc == AST_OK && dm.p_depth > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_DEPTH, &cnt), cnt, src, AST_RT_DEPTH, n * 4u, 4u);
    if (rc == AST_OK && dm.p_orig > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_ORIG, &cnt), cnt, src, AST_RT_ORIG, n * 4u, 4u);
    if (rc == AST_OK && dm.p_kind_ids > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND_IDS, &cnt), cnt, src, AST_RT_KIND_IDS, n * 4u, 4u);
    if (rc == AST_OK && dm.p_kind_off > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND_OFF, &cnt), cnt, src, AST_RT_KIND_OFF,
            ((uint64_t)ss->nkinds + 1u) * 4u, 4u);
    if (rc == AST_OK && dm.p_role > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_ROLE, &cnt), cnt, src, AST_RT_ROLE, n, 1u);
    if (rc == AST_OK && dm.p_tok > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_TOK, &cnt), cnt, src, AST_RT_TOK, n * 4u, 4u);
    if (rc == AST_OK && dm.p_tok_end > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_TOK_END, &cnt), cnt, src, AST_RT_TOK_END, n * 4u, 4u);
    if (rc == AST_OK && dm.p_value > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_VALUE, &cnt), cnt, src, AST_RT_VALUE, n * 4u, 4u);
    if (rc == AST_OK && dm.p_names > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_NAMES, &cnt), cnt, src, AST_RT_NAMES, nbytes, 1u);
    if (rc == AST_OK) {
        ast_store_mark_meta_dirty(dst);
    } else {
        for (uint32_t j = 0u; j < alloc_cnt; j++)
            (void)ast_part_free(dst, alloc_pids[j]);
        memset(mds_ast_sm(dst), 0, sizeof(mds_ast_smeta_t));
    }
    free(alloc_pids);
    return rc;
}
