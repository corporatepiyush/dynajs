#include "mds-ast.h"

#include <stdlib.h>

// Routing table column slice indices (12 contiguous partition-ID arrays in meta.mds routing table)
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

static inline mds_ast_smeta_t* mds_ast_sm(mds_store_t* st)
{
    return (mds_ast_smeta_t*)mds_store_smeta(st);
}

static inline const mds_ast_smeta_t* mds_ast_sm_const(const mds_store_t* st)
{
    return (const mds_ast_smeta_t*)mds_store_smeta_const(st);
}

static uint32_t mds_ast_ctz32(uint32_t v)
{
    uint32_t s = 0u;
    while (v > 1u) {
        v >>= 1;
        s++;
    }
    return s;
}

static const uint32_t* mds_ast_rt_slice(const mds_store_t* st, int which, uint32_t* out_cnt)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    const uint32_t* rt = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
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
    return rt + off;
}

typedef struct {
    mds_store_t* st;
    const uint32_t* pids;
    const void* base;
    uint32_t cur_pid;
    uint32_t shift;
    uint32_t mask;
    uint32_t np;
} mds_ast_rc_t;

static inline void mds_ast_rc_init(mds_ast_rc_t* rc, mds_store_t* st, int which, uint32_t shift, uint32_t epp)
{
    rc->st = st;
    rc->pids = mds_ast_rt_slice(st, which, &rc->np);
    rc->base = NULL;
    rc->cur_pid = MDS_INVALID_ID;
    rc->shift = shift;
    rc->mask = epp - 1u;
}

static inline void mds_ast_rc_done(mds_ast_rc_t* rc)
{
    if (rc->cur_pid != MDS_INVALID_ID) {
        mds_part_release_ro(rc->st, rc->cur_pid);
        rc->cur_pid = MDS_INVALID_ID;
        rc->base = NULL;
    }
}

static inline int mds_ast_rc_pin(mds_ast_rc_t* rc, uint32_t p_idx)
{
    if (__builtin_expect(p_idx >= rc->np, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = rc->pids[p_idx];
    if (pid == rc->cur_pid && rc->base)
        return MDS_OK;
    if (rc->cur_pid != MDS_INVALID_ID) {
        mds_part_release_ro(rc->st, rc->cur_pid);
        rc->cur_pid = MDS_INVALID_ID;
        rc->base = NULL;
    }
    const void* base = NULL;
    int err = mds_part_acquire_ro(rc->st, pid, &base);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    rc->cur_pid = pid;
    rc->base = base;
    return MDS_OK;
}

static inline int mds_ast_rc_u32(mds_ast_rc_t* rc, uint32_t idx, uint32_t* out)
{
    int err = mds_ast_rc_pin(rc, idx >> rc->shift);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    const uint32_t* arr = (const uint32_t*)rc->base;
    *out = arr[idx & rc->mask];
    return MDS_OK;
}

static inline int mds_ast_rc_u16(mds_ast_rc_t* rc, uint32_t idx, uint16_t* out)
{
    int err = mds_ast_rc_pin(rc, idx >> rc->shift);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    const uint16_t* arr = (const uint16_t*)rc->base;
    *out = arr[idx & rc->mask];
    return MDS_OK;
}

static inline int mds_ast_rc_u8(mds_ast_rc_t* rc, uint32_t idx, uint8_t* out)
{
    int err = mds_ast_rc_pin(rc, idx >> rc->shift);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    const uint8_t* arr = (const uint8_t*)rc->base;
    *out = arr[idx & rc->mask];
    return MDS_OK;
}

static int mds_ast_read_bytes(mds_store_t* st, int which, uint64_t byte_off, size_t len, uint8_t* dst)
{
    if (len == 0u)
        return MDS_OK;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, which, &np);
    uint32_t psize = sm->u8_epp;
    uint32_t shift = sm->u8_shift;
    uint32_t mask = psize - 1u;
    size_t done = 0u;
    while (done < len) {
        uint64_t pos = byte_off + done;
        uint32_t pi = (uint32_t)(pos >> shift);
        uint32_t off = (uint32_t)(pos & (uint64_t)mask);
        if (pi >= np)
            return MDS_ERR_CORRUPT;
        size_t take = (size_t)(psize - off);
        if (take > len - done)
            take = len - done;
        const void* base = NULL;
        int rc = mds_part_acquire_ro(st, pids[pi], &base);
        if (rc != MDS_OK)
            return rc;
        memcpy(dst + done, (const uint8_t*)base + off, take);
        mds_part_release_ro(st, pids[pi]);
        done += take;
    }
    return MDS_OK;
}

static int mds_ast_write_stream(mds_store_t* st, const uint32_t* pids, uint32_t np, const void* src, size_t total_bytes)
{
    uint32_t psize = mds_store_part_size(st);
    const uint8_t* p = (const uint8_t*)src;
    size_t rem = total_bytes;
    for (uint32_t i = 0; i < np; i++) {
        void* base = NULL;
        int rc = mds_part_acquire_rw(st, pids[i], &base);
        if (rc != MDS_OK)
            return rc;
        size_t take = rem < (size_t)psize ? rem : (size_t)psize;
        if (take > 0u)
            memcpy(base, p, take);
        if (take < (size_t)psize)
            memset((uint8_t*)base + take, 0, (size_t)psize - take);
        mds_part_release_rw(st, pids[i], 1);
        rc = mds_part_seal(st, pids[i]);
        if (rc != MDS_OK)
            return rc;
        p += take;
        rem -= take;
    }
    return MDS_OK;
}

static int mds_ast_u32_push(uint32_t** buf, uint32_t* len, uint32_t* cap, uint32_t v)
{
    if (*len == *cap) {
        uint32_t nc = *cap ? (*cap <= (UINT32_MAX >> 1) ? (*cap << 1) : UINT32_MAX) : 64u;
        if (nc <= *len)
            return MDS_ERR_OOM;
        uint32_t* nb = *buf ? (uint32_t*)realloc(*buf, (size_t)nc * sizeof(uint32_t))
                            : (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        if (!nb)
            return MDS_ERR_OOM;
        *buf = nb;
        *cap = nc;
    }
    (*buf)[(*len)++] = v;
    return MDS_OK;
}

static void mds_ast_radix_order(const uint32_t* key, uint32_t* perm, uint32_t* tmp, uint32_t* cnt, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        perm[i] = i;
    for (uint32_t pass = 0; pass < 2u; pass++) {
        uint32_t shift = pass * 16u;
        uint32_t sum = 0u;
        memset(cnt, 0, 65536u * sizeof(uint32_t));
        for (uint32_t i = 0; i < n; i++)
            cnt[(key[perm[i]] >> shift) & 0xFFFFu]++;
        for (uint32_t i = 0; i < 65536u; i++) {
            uint32_t c = cnt[i];
            cnt[i] = sum;
            sum += c;
        }
        for (uint32_t i = 0; i < n; i++)
            tmp[cnt[(key[perm[i]] >> shift) & 0xFFFFu]++] = perm[i];
        memcpy(perm, tmp, (size_t)n * sizeof(uint32_t));
    }
}

static int mds_ast_preorder_pass(uint32_t n, const uint32_t* par, uint32_t* out_parent, uint32_t* out_end,
    uint32_t* out_depth, uint32_t* out_orig, uint32_t* stk, uint32_t* out_nroots)
{
    uint32_t sp = 0u;
    uint32_t nroots = 0u;
    for (uint32_t i = 0; i < n; i++) {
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
    if (items == 0u)
        return 0u;
    return (uint32_t)((items + (uint64_t)epp - 1u) / (uint64_t)epp);
}

static int mds_ast_pack_names(const char* const* k_names, const size_t* k_lens, uint32_t nk,
    const char* const* r_names, const size_t* r_lens, uint32_t nr,
    uint8_t** out_buf, size_t* out_bytes, uint32_t* out_kbytes, uint32_t* out_rbytes)
{
    uint64_t kb = 0u;
    for (uint32_t i = 0; i < nk; i++) {
        kb += k_lens[i];
        if (kb > 0x7FFFFFFFu)
            return MDS_ERR_FULL;
    }
    uint64_t rb = 0u;
    for (uint32_t i = 0; i < nr; i++) {
        rb += r_lens[i];
        if (rb > 0x7FFFFFFFu)
            return MDS_ERR_FULL;
    }
    uint64_t k_off_bytes = ((uint64_t)nk + 1u) * sizeof(uint32_t);
    uint64_t r_off_bytes = ((uint64_t)nr + 1u) * sizeof(uint32_t);
    uint64_t total = k_off_bytes + kb + r_off_bytes + rb;
    if (total > SIZE_MAX)
        return MDS_ERR_OOM;
    uint8_t* buf = (uint8_t*)malloc(total ? (size_t)total : 1u);
    if (!buf)
        return MDS_ERR_OOM;
    uint32_t* koff = (uint32_t*)(void*)buf;
    uint32_t at = 0u;
    uint8_t* kdst = buf + k_off_bytes;
    for (uint32_t i = 0; i < nk; i++) {
        koff[i] = at;
        if (k_lens[i] > 0u)
            memcpy(kdst + at, k_names[i], k_lens[i]);
        at += (uint32_t)k_lens[i];
    }
    koff[nk] = at;
    uint8_t* roff = kdst + kb;
    uint8_t* rdst = roff + r_off_bytes;
    at = 0u;
    for (uint32_t i = 0; i < nr; i++) {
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
    return MDS_OK;
}

int mds_ast_build(mds_store_t* st, const mds_ast_input_t* in)
{
    if (!st || !in)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (in->n > MDS_AST_MAX_NODES || in->nkinds == 0u || in->nkinds > MDS_AST_MAX_KINDS
        || in->nroles > MDS_AST_MAX_ROLES)
        return MDS_ERR_INVALID;
    if (!in->kind_names || !in->kind_lens)
        return MDS_ERR_INVALID;
    if ((in->tok == NULL) != (in->tok_end == NULL))
        return MDS_ERR_INVALID;
    if (in->role && in->nroles == 0u)
        return MDS_ERR_INVALID;
    if (in->nroles > 0u && (!in->role_names || !in->role_lens))
        return MDS_ERR_INVALID;
    if (in->n > 0u && (!in->parent || !in->kind))
        return MDS_ERR_INVALID;

    uint32_t n = in->n;
    uint32_t nk = in->nkinds;
    uint32_t nr = in->nroles;
    uint32_t back = 0u;
    for (uint32_t i = 0; i < n; i++) {
        if (in->kind[i] >= nk)
            return MDS_ERR_INVALID;
        uint32_t p = in->parent[i];
        if (p != MDS_AST_NONE) {
            if (p >= n)
                return MDS_ERR_INVALID;
            if (p >= i)
                back = 1u;
        }
    }
    if (in->role) {
        for (uint32_t i = 0; i < n; i++) {
            if (in->role[i] >= nr)
                return MDS_ERR_INVALID;
        }
    }
    if (in->tok) {
        for (uint32_t i = 0; i < n; i++) {
            if (in->tok[i] > in->tok_end[i])
                return MDS_ERR_INVALID;
        }
    }

    uint8_t* names_buf = NULL;
    size_t names_bytes = 0u;
    uint32_t kbytes = 0u;
    uint32_t rbytes = 0u;
    int rc = mds_ast_pack_names(in->kind_names, in->kind_lens, nk, in->role_names, in->role_lens, nr,
        &names_buf, &names_bytes, &kbytes, &rbytes);
    if (rc != MDS_OK)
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
        rc = MDS_ERR_OOM;
        goto cleanup;
    }

    if (n > 0u) {
        t_parent = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_parent) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        t_end = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_end) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        t_depth = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_depth) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        t_orig = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_orig) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        t_kind = (uint16_t*)malloc(na * sizeof(uint16_t));
        if (!t_kind) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        t_kind_ids = (uint32_t*)malloc(na * sizeof(uint32_t));
        if (!t_kind_ids) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        if (in->role) {
            t_role = (uint8_t*)malloc(na);
            if (!t_role) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
        }
        if (in->tok) {
            t_tok = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!t_tok) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            t_tok_end = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!t_tok_end) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
        }
        if (in->value) {
            t_value = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!t_value) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
        }

        int ident = 0;
        if (!in->order && !back && mds_ast_preorder_pass(n, in->parent, t_parent, t_end, t_depth, t_orig, t_kind_ids,
                &nroots)) {
            ident = 1;
        } else if (!in->order && !back) {
            // Topological fast path: every parent precedes its children
            aux = (uint32_t*)calloc((size_t)n * 3u + 1u, sizeof(uint32_t));
            if (!aux) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            for (uint32_t i = n; i-- > 0u;) {
                uint32_t p = in->parent[i];
                if (p != MDS_AST_NONE)
                    aux[3u * (size_t)p] += aux[3u * (size_t)i] + 1u;
            }
            uint32_t root_pos = 0u;
            for (uint32_t i = 0; i < n; i++) {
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
            for (uint32_t i = 0; i < n; i++) {
                uint32_t v = t_orig[i];
                uint32_t p = in->parent[v];
                t_parent[i] = (p == MDS_AST_NONE) ? MDS_AST_NONE : aux[3u * (size_t)p + 1u];
                t_end[i] = aux[3u * (size_t)v];
                t_depth[i] = aux[3u * (size_t)v + 2u];
            }
            free(aux);
            aux = NULL;
        } else {
            // General O(n) path: optional radix sort + CSR children + iterative DFS (detects cycles)
            perm = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!perm) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            choff = (uint32_t*)calloc((size_t)n + 2u, sizeof(uint32_t));
            if (!choff) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            if (in->order) {
                uint32_t* rcnt = (uint32_t*)malloc(65536u * sizeof(uint32_t));
                if (!rcnt) {
                    rc = MDS_ERR_OOM;
                    goto cleanup;
                }
                uint32_t* rtmp = (uint32_t*)malloc(na * sizeof(uint32_t));
                if (!rtmp) {
                    free(rcnt);
                    rc = MDS_ERR_OOM;
                    goto cleanup;
                }
                mds_ast_radix_order(in->order, perm, rtmp, rcnt, n);
                free(rtmp);
                free(rcnt);
            } else {
                for (uint32_t i = 0; i < n; i++)
                    perm[i] = i;
            }
            for (uint32_t i = 0; i < n; i++) {
                uint32_t p = in->parent[i];
                choff[(p == MDS_AST_NONE ? n : p) + 1u]++;
            }
            for (uint32_t i = 0; i <= n; i++)
                choff[i + 1u] += choff[i];
            ch = (uint32_t*)calloc(na, sizeof(uint32_t));
            if (!ch) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            cur = (uint32_t*)malloc(((size_t)n + 1u) * sizeof(uint32_t));
            if (!cur) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            memcpy(cur, choff, ((size_t)n + 1u) * sizeof(uint32_t));
            for (uint32_t i = 0; i < n; i++) {
                uint32_t v = perm[i];
                uint32_t p = in->parent[v];
                ch[cur[p == MDS_AST_NONE ? n : p]++] = v;
            }
            free(perm);
            perm = NULL;

            stk = (uint32_t*)malloc(((size_t)n + 1u) * sizeof(uint32_t));
            if (!stk) {
                rc = MDS_ERR_OOM;
                goto cleanup;
            }
            pre = (uint32_t*)malloc(na * sizeof(uint32_t));
            if (!pre) {
                rc = MDS_ERR_OOM;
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
                rc = MDS_ERR_INVALID;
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
            for (uint32_t i = 0; i < n; i++)
                t_kind[i] = in->kind[t_orig[i]];
            if (t_role) {
                for (uint32_t i = 0; i < n; i++)
                    t_role[i] = in->role[t_orig[i]];
            }
            if (t_tok) {
                for (uint32_t i = 0; i < n; i++)
                    t_tok[i] = in->tok[t_orig[i]];
                for (uint32_t i = 0; i < n; i++)
                    t_tok_end[i] = in->tok_end[t_orig[i]];
            }
            if (t_value) {
                for (uint32_t i = 0; i < n; i++)
                    t_value[i] = in->value[t_orig[i]];
            }
        }

        // Build per-kind ascending preorder index (kind_off + kind_ids)
        for (uint32_t i = 0; i < n; i++)
            t_kind_off[t_kind[i] + 1u]++;
        for (uint32_t k = 0; k < nk; k++)
            t_kind_off[k + 1u] += t_kind_off[k];
        kcur = (uint32_t*)malloc((size_t)nk * sizeof(uint32_t));
        if (!kcur) {
            rc = MDS_ERR_OOM;
            goto cleanup;
        }
        memcpy(kcur, t_kind_off, (size_t)nk * sizeof(uint32_t));
        for (uint32_t i = 0; i < n; i++)
            t_kind_ids[kcur[t_kind[i]]++] = i;
        free(kcur);
        kcur = NULL;
    }

    uint32_t psize = mds_store_part_size(st);
    uint32_t u32_epp = psize >> 2;
    uint32_t u16_epp = psize >> 1;
    uint32_t u8_epp = psize;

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
    sm_local.u32_shift = mds_ast_ctz32(u32_epp);
    sm_local.u16_epp = u16_epp;
    sm_local.u16_shift = mds_ast_ctz32(u16_epp);
    sm_local.u8_epp = u8_epp;
    sm_local.u8_shift = mds_ast_ctz32(u8_epp);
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

    uint64_t tot_parts64 = (uint64_t)sm_local.p_kind + sm_local.p_parent + sm_local.p_end + sm_local.p_depth
        + sm_local.p_orig + sm_local.p_kind_ids + sm_local.p_kind_off + sm_local.p_role + sm_local.p_tok
        + sm_local.p_tok_end + sm_local.p_value + sm_local.p_names;
    if (tot_parts64 > (uint64_t)(UINT32_MAX / sizeof(uint32_t))) {
        rc = MDS_ERR_FULL;
        goto cleanup;
    }
    uint32_t tot_parts = (uint32_t)tot_parts64;
    rc = mds_store_routing_resize(st, (size_t)tot_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        goto cleanup;
    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
    for (uint32_t i = 0; i < tot_parts; i++)
        rt[i] = MDS_INVALID_ID;
    for (uint32_t i = 0; i < tot_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            goto cleanup;
        rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
        rt[i] = pid;
    }

    *mds_ast_sm(st) = sm_local;

    uint32_t cnt = 0u;
    if (rc == MDS_OK && sm_local.p_kind > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND, &cnt), cnt, t_kind, (size_t)n * 2u);
    if (rc == MDS_OK && sm_local.p_parent > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_PARENT, &cnt), cnt, t_parent, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_end > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_END, &cnt), cnt, t_end, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_depth > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_DEPTH, &cnt), cnt, t_depth, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_orig > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_ORIG, &cnt), cnt, t_orig, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_kind_ids > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND_IDS, &cnt), cnt, t_kind_ids, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_kind_off > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_KIND_OFF, &cnt), cnt, t_kind_off,
            ((size_t)nk + 1u) * 4u);
    if (rc == MDS_OK && sm_local.p_role > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_ROLE, &cnt), cnt, t_role, (size_t)n);
    if (rc == MDS_OK && sm_local.p_tok > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_TOK, &cnt), cnt, t_tok, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_tok_end > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_TOK_END, &cnt), cnt, t_tok_end, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_value > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_VALUE, &cnt), cnt, t_value, (size_t)n * 4u);
    if (rc == MDS_OK && sm_local.p_names > 0u)
        rc = mds_ast_write_stream(st, mds_ast_rt_slice(st, AST_RT_NAMES, &cnt), cnt, names_buf, names_bytes);

    if (rc == MDS_OK)
        mds_store_mark_meta_dirty(st);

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

int mds_ast_validate_open(const mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t psize = mds_store_part_size(st);
    if (sm->magic != MDS_AST_MAGIC || sm->nkinds == 0u || sm->nkinds > MDS_AST_MAX_KINDS
        || sm->nroles > MDS_AST_MAX_ROLES || sm->n > MDS_AST_MAX_NODES)
        return MDS_ERR_CORRUPT;
    if ((sm->flags & ~(MDS_AST_FLAG_ROLE | MDS_AST_FLAG_TOK | MDS_AST_FLAG_VALUE)) != 0u)
        return MDS_ERR_CORRUPT;
    if ((sm->flags & MDS_AST_FLAG_ROLE) != 0u && sm->nroles == 0u)
        return MDS_ERR_CORRUPT;
    if (sm->nroles == 0u && sm->role_blob_bytes != 0u)
        return MDS_ERR_CORRUPT;
    if (sm->kind_blob_bytes > 0x7FFFFFFFu || sm->role_blob_bytes > 0x7FFFFFFFu)
        return MDS_ERR_CORRUPT;
    if (sm->u8_epp != psize || sm->u16_epp != (psize >> 1) || sm->u32_epp != (psize >> 2))
        return MDS_ERR_CORRUPT;
    if (sm->u8_shift != mds_ast_ctz32(sm->u8_epp) || sm->u16_shift != mds_ast_ctz32(sm->u16_epp)
        || sm->u32_shift != mds_ast_ctz32(sm->u32_epp))
        return MDS_ERR_CORRUPT;
    uint64_t n = sm->n;
    uint64_t nbytes = ((uint64_t)sm->nkinds + 1u) * 4u + sm->kind_blob_bytes + ((uint64_t)sm->nroles + 1u) * 4u
        + sm->role_blob_bytes;
    uint32_t exp_u32 = mds_ast_parts_for(n, sm->u32_epp);
    uint32_t exp_u16 = mds_ast_parts_for(n, sm->u16_epp);
    uint32_t exp_u8 = mds_ast_parts_for(n, sm->u8_epp);
    if (sm->p_kind != exp_u16 || sm->p_parent != exp_u32 || sm->p_end != exp_u32 || sm->p_depth != exp_u32
        || sm->p_orig != exp_u32 || sm->p_kind_ids != exp_u32
        || sm->p_kind_off != mds_ast_parts_for((uint64_t)sm->nkinds + 1u, sm->u32_epp)
        || sm->p_role != ((sm->flags & MDS_AST_FLAG_ROLE) ? exp_u8 : 0u)
        || sm->p_tok != ((sm->flags & MDS_AST_FLAG_TOK) ? exp_u32 : 0u)
        || sm->p_tok_end != ((sm->flags & MDS_AST_FLAG_TOK) ? exp_u32 : 0u)
        || sm->p_value != ((sm->flags & MDS_AST_FLAG_VALUE) ? exp_u32 : 0u)
        || sm->p_names != mds_ast_parts_for(nbytes, sm->u8_epp))
        return MDS_ERR_CORRUPT;
    uint64_t tot = (uint64_t)sm->p_kind + sm->p_parent + sm->p_end + sm->p_depth + sm->p_orig + sm->p_kind_ids
        + sm->p_kind_off + sm->p_role + sm->p_tok + sm->p_tok_end + sm->p_value + sm->p_names;
    size_t rbytes = 0u;
    (void)mds_store_routing_ptr_const(st, &rbytes);
    if (tot * sizeof(uint32_t) > rbytes)
        return MDS_ERR_CORRUPT;
    return MDS_OK;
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

int mds_ast_get_u16(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint16_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx >> sm->u16_shift;
    if (pi >= np)
        return MDS_ERR_CORRUPT;
    const void* base = NULL;
    int rc = mds_part_acquire_ro(st, pids[pi], &base);
    if (rc != MDS_OK)
        return rc;
    *out = ((const uint16_t*)base)[idx & (sm->u16_epp - 1u)];
    mds_part_release_ro(st, pids[pi]);
    return MDS_OK;
}

int mds_ast_get_u8(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint8_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx >> sm->u8_shift;
    if (pi >= np)
        return MDS_ERR_CORRUPT;
    const void* base = NULL;
    int rc = mds_part_acquire_ro(st, pids[pi], &base);
    if (rc != MDS_OK)
        return rc;
    *out = ((const uint8_t*)base)[idx & (sm->u8_epp - 1u)];
    mds_part_release_ro(st, pids[pi]);
    return MDS_OK;
}

int mds_ast_get_u32(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint32_t* out)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;
    uint32_t np = 0u;
    const uint32_t* pids = mds_ast_rt_slice(st, mds_ast_col_to_rt(col), &np);
    uint32_t pi = idx >> sm->u32_shift;
    if (pi >= np)
        return MDS_ERR_CORRUPT;
    const void* base = NULL;
    int rc = mds_part_acquire_ro(st, pids[pi], &base);
    if (rc != MDS_OK)
        return rc;
    *out = ((const uint32_t*)base)[idx & (sm->u32_epp - 1u)];
    mds_part_release_ro(st, pids[pi]);
    return MDS_OK;
}

int mds_ast_is_ancestor(mds_store_t* st, uint32_t a, uint32_t b, int* out_yes)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (a >= sm->n || b >= sm->n)
        return MDS_ERR_INVALID;
    if (a >= b) {
        *out_yes = 0;
        return MDS_OK;
    }
    uint32_t ea = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, a, &ea);
    if (rc != MDS_OK)
        return rc;
    *out_yes = (b < ea) ? 1 : 0;
    return MDS_OK;
}

static uint64_t mds_ast_name_section_off(const mds_ast_smeta_t* sm, int is_role)
{
    if (!is_role)
        return 0u;
    return ((uint64_t)sm->nkinds + 1u) * sizeof(uint32_t) + (uint64_t)sm->kind_blob_bytes;
}

int mds_ast_name_at(mds_store_t* st, int is_role, uint32_t idx, char** out_str, size_t* out_len)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t cnt = is_role ? sm->nroles : sm->nkinds;
    if (idx >= cnt)
        return MDS_ERR_INVALID;
    uint64_t sec = mds_ast_name_section_off(sm, is_role);
    uint32_t offs[2] = { 0u, 0u };
    int rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec + (uint64_t)idx * sizeof(uint32_t), 2u * sizeof(uint32_t),
        (uint8_t*)offs);
    if (rc != MDS_OK)
        return rc;
    uint32_t blob_sz = is_role ? sm->role_blob_bytes : sm->kind_blob_bytes;
    if (offs[1] < offs[0] || offs[1] > blob_sz)
        return MDS_ERR_CORRUPT;
    size_t slen = (size_t)(offs[1] - offs[0]);
    char* s = (char*)malloc(slen + 1u);
    if (!s)
        return MDS_ERR_OOM;
    uint64_t blob_off = sec + ((uint64_t)cnt + 1u) * sizeof(uint32_t) + (uint64_t)offs[0];
    rc = mds_ast_read_bytes(st, AST_RT_NAMES, blob_off, slen, (uint8_t*)s);
    if (rc != MDS_OK) {
        free(s);
        return rc;
    }
    s[slen] = '\0';
    *out_str = s;
    *out_len = slen;
    return MDS_OK;
}

int mds_ast_find_name(mds_store_t* st, int is_role, const char* s, size_t len, uint32_t* out_idx, int* out_found)
{
    *out_found = 0;
    *out_idx = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t cnt = is_role ? sm->nroles : sm->nkinds;
    if (cnt == 0u)
        return MDS_OK;
    uint32_t blob_sz = is_role ? sm->role_blob_bytes : sm->kind_blob_bytes;
    uint64_t sec = mds_ast_name_section_off(sm, is_role);
    size_t off_bytes = ((size_t)cnt + 1u) * sizeof(uint32_t);
    uint32_t* offs = (uint32_t*)malloc(off_bytes);
    if (!offs)
        return MDS_ERR_OOM;
    int rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec, off_bytes, (uint8_t*)offs);
    if (rc != MDS_OK) {
        free(offs);
        return rc;
    }
    uint8_t* blob = (uint8_t*)malloc(blob_sz ? (size_t)blob_sz : 1u);
    if (!blob) {
        free(offs);
        return MDS_ERR_OOM;
    }
    rc = mds_ast_read_bytes(st, AST_RT_NAMES, sec + off_bytes, blob_sz, blob);
    if (rc != MDS_OK) {
        free(blob);
        free(offs);
        return rc;
    }
    for (uint32_t i = 0; i < cnt; i++) {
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
    return MDS_OK;
}

int mds_ast_children(mds_store_t* st, uint32_t node, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t c = 0u;
    uint32_t lim = sm->n;
    if (node != MDS_AST_NONE) {
        if (node >= sm->n)
            return MDS_ERR_INVALID;
        int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
        if (rc != MDS_OK)
            return rc;
        if (lim > sm->n)
            return MDS_ERR_CORRUPT;
        c = node + 1u;
    }
    mds_ast_rc_t erc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_shift, sm->u32_epp);
    uint32_t* buf = NULL;
    uint32_t len = 0u;
    uint32_t cap = 0u;
    int rc = MDS_OK;
    while (c < lim) {
        rc = mds_ast_u32_push(&buf, &len, &cap, c);
        if (rc != MDS_OK)
            break;
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != MDS_OK)
            break;
        if (next_c <= c) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&erc);
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return MDS_OK;
}

int mds_ast_children_of_kind(mds_store_t* st, uint32_t node, uint32_t kind, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || kind >= sm->nkinds)
        return MDS_ERR_INVALID;
    uint32_t lim = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
    if (rc != MDS_OK)
        return rc;
    if (lim > sm->n)
        return MDS_ERR_CORRUPT;
    mds_ast_rc_t erc;
    mds_ast_rc_t krc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_shift, sm->u16_epp);
    uint32_t* buf = NULL;
    uint32_t len = 0u;
    uint32_t cap = 0u;
    uint32_t c = node + 1u;
    while (c < lim) {
        uint16_t ck = 0u;
        rc = mds_ast_rc_u16(&krc, c, &ck);
        if (rc != MDS_OK)
            break;
        if ((uint32_t)ck == kind) {
            rc = mds_ast_u32_push(&buf, &len, &cap, c);
            if (rc != MDS_OK)
                break;
        }
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != MDS_OK)
            break;
        if (next_c <= c) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&krc);
    mds_ast_rc_done(&erc);
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return MDS_OK;
}

int mds_ast_child_by_role(mds_store_t* st, uint32_t node, uint8_t role, uint32_t* out_child)
{
    *out_child = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || role >= sm->nroles)
        return MDS_ERR_INVALID;
    if ((sm->flags & MDS_AST_FLAG_ROLE) == 0u)
        return MDS_OK;
    uint32_t lim = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, node, &lim);
    if (rc != MDS_OK)
        return rc;
    if (lim > sm->n)
        return MDS_ERR_CORRUPT;
    mds_ast_rc_t erc;
    mds_ast_rc_t rrc;
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_shift, sm->u8_epp);
    uint32_t c = node + 1u;
    while (c < lim) {
        uint8_t cr = 0u;
        rc = mds_ast_rc_u8(&rrc, c, &cr);
        if (rc != MDS_OK)
            break;
        if (cr == role) {
            *out_child = c;
            break;
        }
        uint32_t next_c = 0u;
        rc = mds_ast_rc_u32(&erc, c, &next_c);
        if (rc != MDS_OK)
            break;
        if (next_c <= c) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        c = next_c;
    }
    mds_ast_rc_done(&rrc);
    mds_ast_rc_done(&erc);
    return rc;
}

int mds_ast_ancestor_of_kind(mds_store_t* st, uint32_t node, uint32_t kind, uint32_t* out_anc)
{
    *out_anc = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n || kind >= sm->nkinds)
        return MDS_ERR_INVALID;
    mds_ast_rc_t prc;
    mds_ast_rc_t krc;
    mds_ast_rc_init(&prc, st, AST_RT_PARENT, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_shift, sm->u16_epp);
    uint32_t p = MDS_AST_NONE;
    int rc = mds_ast_rc_u32(&prc, node, &p);
    if (rc == MDS_OK && p != MDS_AST_NONE && p >= node)
        rc = MDS_ERR_CORRUPT;
    while (rc == MDS_OK && p != MDS_AST_NONE) {
        uint16_t pk = 0u;
        rc = mds_ast_rc_u16(&krc, p, &pk);
        if (rc != MDS_OK)
            break;
        if ((uint32_t)pk == kind) {
            *out_anc = p;
            break;
        }
        uint32_t np = MDS_AST_NONE;
        rc = mds_ast_rc_u32(&prc, p, &np);
        if (rc != MDS_OK)
            break;
        if (np != MDS_AST_NONE && np >= p) {
            rc = MDS_ERR_CORRUPT;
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

int mds_ast_ancestor_any(mds_store_t* st, uint32_t node, const uint64_t* bits, uint32_t nwords, uint32_t* out_anc)
{
    *out_anc = MDS_AST_NONE;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (node >= sm->n)
        return MDS_ERR_INVALID;
    mds_ast_rc_t prc;
    mds_ast_rc_t krc;
    mds_ast_rc_init(&prc, st, AST_RT_PARENT, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_shift, sm->u16_epp);
    uint32_t p = MDS_AST_NONE;
    int rc = mds_ast_rc_u32(&prc, node, &p);
    if (rc == MDS_OK && p != MDS_AST_NONE && p >= node)
        rc = MDS_ERR_CORRUPT;
    while (rc == MDS_OK && p != MDS_AST_NONE) {
        uint16_t pk = 0u;
        rc = mds_ast_rc_u16(&krc, p, &pk);
        if (rc != MDS_OK)
            break;
        if (mds_ast_bit_test(bits, nwords, pk)) {
            *out_anc = p;
            break;
        }
        uint32_t np = MDS_AST_NONE;
        rc = mds_ast_rc_u32(&prc, p, &np);
        if (rc != MDS_OK)
            break;
        if (np != MDS_AST_NONE && np >= p) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        p = np;
    }
    mds_ast_rc_done(&krc);
    mds_ast_rc_done(&prc);
    return rc;
}

int mds_ast_copy_column(mds_store_t* st, mds_ast_col_t col, void** out_buf, size_t* out_bytes)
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
        return MDS_ERR_NOTFOUND;
    if ((col == MDS_AST_COL_TOK || col == MDS_AST_COL_TOK_END) && (sm->flags & MDS_AST_FLAG_TOK) == 0u)
        return MDS_ERR_NOTFOUND;
    if (col == MDS_AST_COL_VALUE && (sm->flags & MDS_AST_FLAG_VALUE) == 0u)
        return MDS_ERR_NOTFOUND;

    size_t total = (size_t)sm->n * esz;
    uint8_t* buf = (uint8_t*)malloc(total ? total : 1u);
    if (!buf)
        return MDS_ERR_OOM;
    int rc = mds_ast_read_bytes(st, mds_ast_col_to_rt(col), 0u, total, buf);
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_buf = buf;
    *out_bytes = total;
    return MDS_OK;
}

static int mds_ast_kind_range(mds_store_t* st, uint32_t kind, uint32_t* out_lo, uint32_t* out_hi)
{
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (kind >= sm->nkinds)
        return MDS_ERR_INVALID;
    mds_ast_rc_t orc;
    mds_ast_rc_init(&orc, st, AST_RT_KIND_OFF, sm->u32_shift, sm->u32_epp);
    uint32_t lo = 0u;
    uint32_t hi = 0u;
    int rc = mds_ast_rc_u32(&orc, kind, &lo);
    if (rc == MDS_OK)
        rc = mds_ast_rc_u32(&orc, kind + 1u, &hi);
    mds_ast_rc_done(&orc);
    if (rc != MDS_OK)
        return rc;
    if (hi < lo || hi > sm->n)
        return MDS_ERR_CORRUPT;
    *out_lo = lo;
    *out_hi = hi;
    return MDS_OK;
}

static int mds_ast_lower_bound(mds_ast_rc_t* kirc, uint32_t lo, uint32_t hi, uint32_t key, uint32_t* out_pos)
{
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t mv = 0u;
        int rc = mds_ast_rc_u32(kirc, mid, &mv);
        if (rc != MDS_OK)
            return rc;
        if (mv < key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *out_pos = lo;
    return MDS_OK;
}

int mds_ast_of_kind(mds_store_t* st, uint32_t root, uint32_t kind, uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    uint32_t lo = 0u;
    uint32_t hi = 0u;
    int rc = mds_ast_kind_range(st, kind, &lo, &hi);
    if (rc != MDS_OK)
        return rc;
    if (root != MDS_AST_NONE) {
        if (root >= sm->n)
            return MDS_ERR_INVALID;
        uint32_t lim = 0u;
        rc = mds_ast_get_u32(st, MDS_AST_COL_END, root, &lim);
        if (rc != MDS_OK)
            return rc;
        if (lim > sm->n)
            return MDS_ERR_CORRUPT;
        mds_ast_rc_t kirc;
        mds_ast_rc_init(&kirc, st, AST_RT_KIND_IDS, sm->u32_shift, sm->u32_epp);
        uint32_t a = lo;
        rc = mds_ast_lower_bound(&kirc, lo, hi, root, &a);
        if (rc == MDS_OK)
            rc = mds_ast_lower_bound(&kirc, a, hi, lim, &hi);
        mds_ast_rc_done(&kirc);
        if (rc != MDS_OK)
            return rc;
        lo = a;
    }
    uint32_t cnt = hi - lo;
    if (cnt == 0u)
        return MDS_OK;
    uint32_t* buf = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
    if (!buf)
        return MDS_ERR_OOM;
    rc = mds_ast_read_bytes(st, AST_RT_KIND_IDS, (uint64_t)lo * sizeof(uint32_t), (size_t)cnt * sizeof(uint32_t),
        (uint8_t*)buf);
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = cnt;
    return MDS_OK;
}

static int mds_ast_match_rest(const mds_ast_find_spec_t* spec, mds_ast_rc_t* rrc, mds_ast_rc_t* vrc,
    uint32_t i, uint16_t k, int* out_ok)
{
    if (spec->has_kind == 1u && k != spec->single_kind) {
        *out_ok = 0;
        return MDS_OK;
    }
    if (spec->has_kind == 2u && !mds_ast_bit_test(spec->kind_bits, spec->kind_nwords, k)) {
        *out_ok = 0;
        return MDS_OK;
    }
    if (spec->has_role) {
        uint8_t r = 0u;
        int rc = mds_ast_rc_u8(rrc, i, &r);
        if (rc != MDS_OK)
            return rc;
        if (!mds_ast_bit_test(spec->role_bits, 4u, r)) {
            *out_ok = 0;
            return MDS_OK;
        }
    }
    if (spec->has_value) {
        uint32_t v = 0u;
        int rc = mds_ast_rc_u32(vrc, i, &v);
        if (rc != MDS_OK)
            return rc;
        if (v != spec->value) {
            *out_ok = 0;
            return MDS_OK;
        }
    }
    *out_ok = 1;
    return MDS_OK;
}

int mds_ast_find_in_subtree(mds_store_t* st, uint32_t root, const mds_ast_find_spec_t* spec,
    uint32_t** out_ids, uint32_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (root >= sm->n)
        return MDS_ERR_INVALID;
    if (spec->limit == 0u || spec->min_depth > spec->max_depth || spec->has_kind == 3u)
        return MDS_OK;
    if (spec->has_role && (sm->flags & MDS_AST_FLAG_ROLE) == 0u)
        return MDS_OK;
    if (spec->has_value && (sm->flags & MDS_AST_FLAG_VALUE) == 0u)
        return MDS_OK;

    uint32_t lim = 0u;
    uint32_t base_d = 0u;
    int rc = mds_ast_get_u32(st, MDS_AST_COL_END, root, &lim);
    if (rc == MDS_OK)
        rc = mds_ast_get_u32(st, MDS_AST_COL_DEPTH, root, &base_d);
    if (rc != MDS_OK)
        return rc;
    if (lim > sm->n)
        return MDS_ERR_CORRUPT;
    if (spec->min_depth > UINT32_MAX - base_d)
        return MDS_OK;
    uint32_t abs_min_d = base_d + spec->min_depth;
    uint32_t abs_max_d = (spec->max_depth >= UINT32_MAX - base_d) ? UINT32_MAX : (base_d + spec->max_depth);

    // Indexed fast path: single kind with no notUnderKind filter
    if (spec->has_kind == 1u && spec->has_not_under == 0u) {
        uint32_t* kids = NULL;
        uint32_t kcnt = 0u;
        rc = mds_ast_of_kind(st, root, spec->single_kind, &kids, &kcnt);
        if (rc != MDS_OK || kcnt == 0u)
            return rc;
        if (spec->min_depth == 0u && spec->max_depth == UINT32_MAX && !spec->has_role && !spec->has_value) {
            uint32_t take = kcnt < spec->limit ? kcnt : spec->limit;
            *out_ids = kids;
            *out_n = take;
            return MDS_OK;
        }
        mds_ast_rc_t drc;
        mds_ast_rc_t rrc;
        mds_ast_rc_t vrc;
        mds_ast_rc_init(&drc, st, AST_RT_DEPTH, sm->u32_shift, sm->u32_epp);
        mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_shift, sm->u8_epp);
        mds_ast_rc_init(&vrc, st, AST_RT_VALUE, sm->u32_shift, sm->u32_epp);
        uint32_t* buf = NULL;
        uint32_t len = 0u;
        uint32_t cap = 0u;
        uint32_t limit = spec->limit;
        for (uint32_t j = 0; j < kcnt; j++) {
            uint32_t id = kids[j];
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, id, &d);
            if (rc != MDS_OK)
                break;
            if (d < abs_min_d || d > abs_max_d)
                continue;
            if (spec->has_role) {
                uint8_t r = 0u;
                rc = mds_ast_rc_u8(&rrc, id, &r);
                if (rc != MDS_OK)
                    break;
                if (!mds_ast_bit_test(spec->role_bits, 4u, r))
                    continue;
            }
            if (spec->has_value) {
                uint32_t v = 0u;
                rc = mds_ast_rc_u32(&vrc, id, &v);
                if (rc != MDS_OK)
                    break;
                if (v != spec->value)
                    continue;
            }
            rc = mds_ast_u32_push(&buf, &len, &cap, id);
            if (rc != MDS_OK || len == limit)
                break;
        }
        mds_ast_rc_done(&vrc);
        mds_ast_rc_done(&rrc);
        mds_ast_rc_done(&drc);
        free(kids);
        if (rc != MDS_OK) {
            free(buf);
            return rc;
        }
        *out_ids = buf;
        *out_n = len;
        return MDS_OK;
    }

    mds_ast_rc_t krc;
    mds_ast_rc_t erc;
    mds_ast_rc_t drc;
    mds_ast_rc_t rrc;
    mds_ast_rc_t vrc;
    mds_ast_rc_init(&krc, st, AST_RT_KIND, sm->u16_shift, sm->u16_epp);
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&drc, st, AST_RT_DEPTH, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&rrc, st, AST_RT_ROLE, sm->u8_shift, sm->u8_epp);
    mds_ast_rc_init(&vrc, st, AST_RT_VALUE, sm->u32_shift, sm->u32_epp);

    uint32_t* buf = NULL;
    uint32_t len = 0u;
    uint32_t cap = 0u;
    uint32_t limit = spec->limit;

    // Root node itself is not excluded by notUnderKind (only descendants under matching kinds are)
    if (base_d >= abs_min_d && base_d <= abs_max_d) {
        uint16_t rk = 0u;
        int ok = 0;
        rc = mds_ast_rc_u16(&krc, root, &rk);
        if (rc == MDS_OK)
            rc = mds_ast_match_rest(spec, &rrc, &vrc, root, rk, &ok);
        if (rc == MDS_OK && ok) {
            rc = mds_ast_u32_push(&buf, &len, &cap, root);
            if (rc == MDS_OK && len == limit)
                goto done_scan;
        }
    }

    uint32_t i = root + 1u;
    if (rc == MDS_OK && spec->has_not_under == 0u) {
        while (i < lim) {
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != MDS_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != MDS_OK)
                    break;
                if (ei <= i) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                uint16_t k = 0u;
                int ok = 0;
                rc = mds_ast_rc_u16(&krc, i, &k);
                if (rc == MDS_OK)
                    rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != MDS_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != MDS_OK || len == limit)
                        break;
                }
            }
            i++;
        }
    } else if (rc == MDS_OK && spec->has_not_under == 1u) {
        uint16_t skip_k = spec->single_not_under;
        while (i < lim) {
            uint16_t k = 0u;
            rc = mds_ast_rc_u16(&krc, i, &k);
            if (rc != MDS_OK)
                break;
            if (k == skip_k) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != MDS_OK)
                    break;
                if (ei <= i) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != MDS_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != MDS_OK)
                    break;
                if (ei <= i) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                int ok = 0;
                rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != MDS_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != MDS_OK || len == limit)
                        break;
                }
            }
            i++;
        }
    } else if (rc == MDS_OK) {
        const uint64_t* nu_bits = spec->not_under_bits;
        uint32_t nu_nw = spec->not_under_nwords;
        while (i < lim) {
            uint16_t k = 0u;
            rc = mds_ast_rc_u16(&krc, i, &k);
            if (rc != MDS_OK)
                break;
            if (mds_ast_bit_test(nu_bits, nu_nw, k)) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != MDS_OK)
                    break;
                if (ei <= i) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            uint32_t d = 0u;
            rc = mds_ast_rc_u32(&drc, i, &d);
            if (rc != MDS_OK)
                break;
            if (d > abs_max_d) {
                uint32_t ei = 0u;
                rc = mds_ast_rc_u32(&erc, i, &ei);
                if (rc != MDS_OK)
                    break;
                if (ei <= i) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                i = ei;
                continue;
            }
            if (d >= abs_min_d) {
                int ok = 0;
                rc = mds_ast_match_rest(spec, &rrc, &vrc, i, k, &ok);
                if (rc != MDS_OK)
                    break;
                if (ok) {
                    rc = mds_ast_u32_push(&buf, &len, &cap, i);
                    if (rc != MDS_OK || len == limit)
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
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_ids = buf;
    *out_n = len;
    return MDS_OK;
}

static int mds_ast_join_grow(uint32_t** stk, uint32_t** stk_end, uint32_t* cap, uint32_t* s_in, uint32_t* e_in)
{
    uint32_t nc = (*cap <= (UINT32_MAX >> 1)) ? (*cap << 1) : UINT32_MAX;
    if (nc <= *cap)
        return MDS_ERR_OOM;
    if (*stk == s_in) {
        uint32_t* ns = (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        if (!ns)
            return MDS_ERR_OOM;
        uint32_t* ne = (uint32_t*)malloc((size_t)nc * sizeof(uint32_t));
        if (!ne) {
            free(ns);
            return MDS_ERR_OOM;
        }
        memcpy(ns, s_in, (size_t)(*cap) * sizeof(uint32_t));
        memcpy(ne, e_in, (size_t)(*cap) * sizeof(uint32_t));
        *stk = ns;
        *stk_end = ne;
    } else {
        uint32_t* ns = (uint32_t*)realloc(*stk, (size_t)nc * sizeof(uint32_t));
        if (!ns)
            return MDS_ERR_OOM;
        *stk = ns;
        uint32_t* ne = (uint32_t*)realloc(*stk_end, (size_t)nc * sizeof(uint32_t));
        if (!ne)
            return MDS_ERR_OOM;
        *stk_end = ne;
    }
    *cap = nc;
    return MDS_OK;
}

int mds_ast_subtrees_join(mds_store_t* st, uint32_t outer_k, uint32_t inner_k, int direct_only,
    uint32_t limit, uint32_t** out_pairs, uint32_t* out_npairs)
{
    *out_pairs = NULL;
    *out_npairs = 0u;
    const mds_ast_smeta_t* sm = mds_ast_sm_const(st);
    if (outer_k >= sm->nkinds || inner_k >= sm->nkinds)
        return MDS_ERR_INVALID;
    if (limit == 0u)
        return MDS_OK;

    uint32_t alo = 0u;
    uint32_t ahi = 0u;
    uint32_t blo = 0u;
    uint32_t bhi = 0u;
    int rc = mds_ast_kind_range(st, outer_k, &alo, &ahi);
    if (rc == MDS_OK)
        rc = mds_ast_kind_range(st, inner_k, &blo, &bhi);
    if (rc != MDS_OK || alo == ahi || blo == bhi)
        return rc;

    mds_ast_rc_t arc;
    mds_ast_rc_t brc;
    mds_ast_rc_t erc;
    mds_ast_rc_init(&arc, st, AST_RT_KIND_IDS, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&brc, st, AST_RT_KIND_IDS, sm->u32_shift, sm->u32_epp);
    mds_ast_rc_init(&erc, st, AST_RT_END, sm->u32_shift, sm->u32_epp);

    uint32_t s_in[64] = { 0 };
    uint32_t e_in[64] = { 0 };
    uint32_t* stk = s_in;
    uint32_t* stk_end = e_in;
    uint32_t stk_cap = 64u;
    uint32_t sp = 0u;
    uint32_t* buf = NULL;
    uint32_t len = 0u;
    uint32_t cap = 0u;
    uint32_t ia = alo;

    if (direct_only) {
        for (uint32_t ib = blo; ib < bhi && rc == MDS_OK; ib++) {
            uint32_t b = 0u;
            rc = mds_ast_rc_u32(&brc, ib, &b);
            if (rc != MDS_OK)
                break;
            if (b >= sm->n) {
                rc = MDS_ERR_CORRUPT;
                break;
            }
            while (ia < ahi) {
                uint32_t a = 0u;
                rc = mds_ast_rc_u32(&arc, ia, &a);
                if (rc != MDS_OK)
                    break;
                if (a >= sm->n) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                if (a >= b)
                    break;
                ia++;
                uint32_t ea = 0u;
                rc = mds_ast_rc_u32(&erc, a, &ea);
                if (rc != MDS_OK)
                    break;
                if (ea <= b)
                    continue;
                while (sp > 0u && stk_end[sp - 1u] <= a)
                    sp--;
                if (sp == stk_cap) {
                    rc = mds_ast_join_grow(&stk, &stk_end, &stk_cap, s_in, e_in);
                    if (rc != MDS_OK)
                        break;
                }
                stk[sp] = a;
                stk_end[sp] = ea;
                sp++;
            }
            if (rc != MDS_OK)
                break;
            while (sp > 0u && stk_end[sp - 1u] <= b)
                sp--;
            if (sp == 0u)
                continue;
            rc = mds_ast_u32_push(&buf, &len, &cap, stk[sp - 1u]);
            if (rc == MDS_OK)
                rc = mds_ast_u32_push(&buf, &len, &cap, b);
            if (rc != MDS_OK || (len >> 1) == limit)
                break;
        }
    } else {
        for (uint32_t ib = blo; ib < bhi && rc == MDS_OK; ib++) {
            uint32_t b = 0u;
            rc = mds_ast_rc_u32(&brc, ib, &b);
            if (rc != MDS_OK)
                break;
            if (b >= sm->n) {
                rc = MDS_ERR_CORRUPT;
                break;
            }
            while (ia < ahi) {
                uint32_t a = 0u;
                rc = mds_ast_rc_u32(&arc, ia, &a);
                if (rc != MDS_OK)
                    break;
                if (a >= sm->n) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                if (a >= b)
                    break;
                ia++;
                uint32_t ea = 0u;
                rc = mds_ast_rc_u32(&erc, a, &ea);
                if (rc != MDS_OK)
                    break;
                if (ea <= b)
                    continue;
                while (sp > 0u && stk_end[sp - 1u] <= a)
                    sp--;
                if (sp == stk_cap) {
                    rc = mds_ast_join_grow(&stk, &stk_end, &stk_cap, s_in, e_in);
                    if (rc != MDS_OK)
                        break;
                }
                stk[sp] = a;
                stk_end[sp] = ea;
                sp++;
            }
            if (rc != MDS_OK)
                break;
            while (sp > 0u && stk_end[sp - 1u] <= b)
                sp--;
            for (uint32_t j = 0; j < sp; j++) {
                rc = mds_ast_u32_push(&buf, &len, &cap, stk[j]);
                if (rc == MDS_OK)
                    rc = mds_ast_u32_push(&buf, &len, &cap, b);
                if (rc != MDS_OK || (len >> 1) == limit)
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
    if (rc != MDS_OK) {
        free(buf);
        return rc;
    }
    *out_pairs = buf;
    *out_npairs = len >> 1;
    return MDS_OK;
}

static int mds_ast_streams_eq(mds_store_t* a, mds_store_t* b, int which, uint64_t total_bytes,
    uint8_t* ba, uint8_t* bb, size_t chunk, int* out_eq)
{
    uint64_t off = 0u;
    while (off < total_bytes) {
        size_t take = (total_bytes - off) < chunk ? (size_t)(total_bytes - off) : chunk;
        int rc = mds_ast_read_bytes(a, which, off, take, ba);
        if (rc != MDS_OK)
            return rc;
        rc = mds_ast_read_bytes(b, which, off, take, bb);
        if (rc != MDS_OK)
            return rc;
        if (memcmp(ba, bb, take) != 0) {
            *out_eq = 0;
            return MDS_OK;
        }
        off += take;
    }
    *out_eq = 1;
    return MDS_OK;
}

int mds_ast_equals(mds_store_t* a, mds_store_t* b, int* out_eq)
{
    *out_eq = 0;
    if (a == b) {
        *out_eq = 1;
        return MDS_OK;
    }
    const mds_ast_smeta_t* sa = mds_ast_sm_const(a);
    const mds_ast_smeta_t* sb = mds_ast_sm_const(b);
    if (sa->n != sb->n || sa->nkinds != sb->nkinds || sa->nroles != sb->nroles || sa->flags != sb->flags
        || sa->kind_blob_bytes != sb->kind_blob_bytes || sa->role_blob_bytes != sb->role_blob_bytes)
        return MDS_OK;
    uint8_t* scratch = (uint8_t*)malloc(8192u);
    if (!scratch)
        return MDS_ERR_OOM;
    uint8_t* ba = scratch;
    uint8_t* bb = scratch + 4096u;
    uint64_t n = sa->n;
    uint64_t nbytes = ((uint64_t)sa->nkinds + 1u) * 4u + sa->kind_blob_bytes + ((uint64_t)sa->nroles + 1u) * 4u
        + sa->role_blob_bytes;
    int eq = 1;
    int rc = mds_ast_streams_eq(a, b, AST_RT_NAMES, nbytes, ba, bb, 4096u, &eq);
    if (rc == MDS_OK && eq && n > 0u)
        rc = mds_ast_streams_eq(a, b, AST_RT_KIND, n * 2u, ba, bb, 4096u, &eq);
    if (rc == MDS_OK && eq && n > 0u)
        rc = mds_ast_streams_eq(a, b, AST_RT_END, n * 4u, ba, bb, 4096u, &eq);
    if (rc == MDS_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_ROLE))
        rc = mds_ast_streams_eq(a, b, AST_RT_ROLE, n, ba, bb, 4096u, &eq);
    if (rc == MDS_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_TOK)) {
        rc = mds_ast_streams_eq(a, b, AST_RT_TOK, n * 4u, ba, bb, 4096u, &eq);
        if (rc == MDS_OK && eq)
            rc = mds_ast_streams_eq(a, b, AST_RT_TOK_END, n * 4u, ba, bb, 4096u, &eq);
    }
    if (rc == MDS_OK && eq && n > 0u && (sa->flags & MDS_AST_FLAG_VALUE))
        rc = mds_ast_streams_eq(a, b, AST_RT_VALUE, n * 4u, ba, bb, 4096u, &eq);
    free(scratch);
    if (rc == MDS_OK)
        *out_eq = eq;
    return rc;
}

static int mds_ast_copy_stream_between(mds_store_t* dst, const uint32_t* dpids, uint32_t dnp,
    mds_store_t* src, int which, uint64_t total_bytes)
{
    uint32_t dpsize = mds_store_part_size(dst);
    uint64_t off = 0u;
    for (uint32_t i = 0; i < dnp; i++) {
        void* base = NULL;
        int rc = mds_part_acquire_rw(dst, dpids[i], &base);
        if (rc != MDS_OK)
            return rc;
        size_t take = (total_bytes - off) < (uint64_t)dpsize ? (size_t)(total_bytes - off) : (size_t)dpsize;
        if (take > 0u)
            rc = mds_ast_read_bytes(src, which, off, take, (uint8_t*)base);
        if (rc == MDS_OK && take < (size_t)dpsize)
            memset((uint8_t*)base + take, 0, (size_t)dpsize - take);
        mds_part_release_rw(dst, dpids[i], rc == MDS_OK ? 1 : 0);
        if (rc != MDS_OK)
            return rc;
        rc = mds_part_seal(dst, dpids[i]);
        if (rc != MDS_OK)
            return rc;
        off += take;
    }
    return MDS_OK;
}

int mds_ast_clone(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    const mds_ast_smeta_t* ss = mds_ast_sm_const(src);
    uint32_t psize = mds_store_part_size(dst);
    uint32_t u32_epp = psize >> 2;
    uint32_t u16_epp = psize >> 1;
    uint32_t u8_epp = psize;
    uint64_t n = ss->n;
    uint64_t nbytes = ((uint64_t)ss->nkinds + 1u) * 4u + ss->kind_blob_bytes + ((uint64_t)ss->nroles + 1u) * 4u
        + ss->role_blob_bytes;

    mds_ast_smeta_t dm = *ss;
    dm.u32_epp = u32_epp;
    dm.u32_shift = mds_ast_ctz32(u32_epp);
    dm.u16_epp = u16_epp;
    dm.u16_shift = mds_ast_ctz32(u16_epp);
    dm.u8_epp = u8_epp;
    dm.u8_shift = mds_ast_ctz32(u8_epp);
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

    uint64_t tot64 = (uint64_t)dm.p_kind + dm.p_parent + dm.p_end + dm.p_depth + dm.p_orig + dm.p_kind_ids
        + dm.p_kind_off + dm.p_role + dm.p_tok + dm.p_tok_end + dm.p_value + dm.p_names;
    if (tot64 > (uint64_t)(UINT32_MAX / sizeof(uint32_t)))
        return MDS_ERR_FULL;
    uint32_t tot = (uint32_t)tot64;
    int rc = mds_store_routing_resize(dst, (size_t)tot * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(dst, NULL);
    for (uint32_t i = 0; i < tot; i++)
        rt[i] = MDS_INVALID_ID;
    for (uint32_t i = 0; i < tot; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(dst, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        rt = (uint32_t*)mds_store_routing_ptr(dst, NULL);
        rt[i] = pid;
    }
    *mds_ast_sm(dst) = dm;

    uint32_t cnt = 0u;
    if (rc == MDS_OK && dm.p_kind > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND, &cnt), cnt, src, AST_RT_KIND, n * 2u);
    if (rc == MDS_OK && dm.p_parent > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_PARENT, &cnt), cnt, src, AST_RT_PARENT,
            n * 4u);
    if (rc == MDS_OK && dm.p_end > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_END, &cnt), cnt, src, AST_RT_END, n * 4u);
    if (rc == MDS_OK && dm.p_depth > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_DEPTH, &cnt), cnt, src, AST_RT_DEPTH, n * 4u);
    if (rc == MDS_OK && dm.p_orig > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_ORIG, &cnt), cnt, src, AST_RT_ORIG, n * 4u);
    if (rc == MDS_OK && dm.p_kind_ids > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND_IDS, &cnt), cnt, src, AST_RT_KIND_IDS,
            n * 4u);
    if (rc == MDS_OK && dm.p_kind_off > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_KIND_OFF, &cnt), cnt, src, AST_RT_KIND_OFF,
            ((uint64_t)ss->nkinds + 1u) * 4u);
    if (rc == MDS_OK && dm.p_role > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_ROLE, &cnt), cnt, src, AST_RT_ROLE, n);
    if (rc == MDS_OK && dm.p_tok > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_TOK, &cnt), cnt, src, AST_RT_TOK, n * 4u);
    if (rc == MDS_OK && dm.p_tok_end > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_TOK_END, &cnt), cnt, src, AST_RT_TOK_END,
            n * 4u);
    if (rc == MDS_OK && dm.p_value > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_VALUE, &cnt), cnt, src, AST_RT_VALUE, n * 4u);
    if (rc == MDS_OK && dm.p_names > 0u)
        rc = mds_ast_copy_stream_between(dst, mds_ast_rt_slice(dst, AST_RT_NAMES, &cnt), cnt, src, AST_RT_NAMES, nbytes);
    if (rc == MDS_OK)
        mds_store_mark_meta_dirty(dst);
    return rc;
}
