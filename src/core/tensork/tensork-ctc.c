#include "tensork-int.h"
#include "tensork-nn.h"
#include "../dyn-harden.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline double ctc_logaddexp(double a, double b)
{
    if (a == -HUGE_VAL) return b;
    if (b == -HUGE_VAL) return a;
    if (a != a || b != b) return (double)NAN;
    if (a == HUGE_VAL || b == HUGE_VAL) return HUGE_VAL;
    if (a < b) {
        double t = a;
        a = b;
        b = t;
    }
    return a + log1p(exp(b - a));
}

static uint64_t ctc_hash_ids(const uint32_t* ids, size_t len)
{
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)ids[i];
        h *= 1099511628211ull;
    }
    return h;
}

typedef struct {
    uint32_t* ids;
    size_t len;
    uint64_t hash;
    double p_b;
    double p_nb;
} CtcBeam;

typedef struct {
    CtcBeam* items;
    size_t count;
    size_t cap;
    size_t* table;
    size_t table_cap;
} CtcBeamMap;

static void ctc_map_free(CtcBeamMap* map)
{
    for (size_t i = 0u; i < map->count; i++)
        free(map->items[i].ids);
    free(map->items);
    free(map->table);
    memset(map, 0, sizeof *map);
}

static int ctc_map_rehash(CtcBeamMap* map, size_t new_cap)
{
    size_t bytes = 0;
    if (DYN_CKD_MUL(&bytes, new_cap, sizeof(size_t)))
        return TK_EOVERFLOW;
    size_t* nt = (size_t*)malloc(bytes);
    if (!nt)
        return TK_ENOMEM;
    for (size_t i = 0u; i < new_cap; i++)
        nt[i] = SIZE_MAX;
    size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < map->count; i++) {
        size_t slot = (size_t)map->items[i].hash & mask;
        while (nt[slot] != SIZE_MAX)
            slot = (slot + 1u) & mask;
        nt[slot] = i;
    }
    free(map->table);
    map->table = nt;
    map->table_cap = new_cap;
    return TK_OK;
}

static int ctc_map_add(CtcBeamMap* map, const uint32_t* ids, size_t len, uint64_t hash, double add_b, double add_nb)
{
    size_t load_n = 0, load2 = 0;
    if (DYN_CKD_ADD(&load_n, map->count, 1u) || DYN_CKD_MUL(&load2, load_n, 2u))
        return TK_EOVERFLOW;
    if (map->table_cap == 0u || load2 > map->table_cap) {
        size_t nt = 64u;
        if (map->table_cap && DYN_CKD_MUL(&nt, map->table_cap, 2u))
            return TK_EOVERFLOW;
        int rc = ctc_map_rehash(map, nt);
        if (rc != TK_OK)
            return rc;
    }
    size_t mask = map->table_cap - 1u;
    size_t slot = (size_t)hash & mask;
    while (map->table[slot] != SIZE_MAX) {
        CtcBeam* b = &map->items[map->table[slot]];
        if (b->hash == hash && b->len == len && (len == 0u || memcmp(b->ids, ids, len * sizeof(uint32_t)) == 0)) {
            b->p_b = ctc_logaddexp(b->p_b, add_b);
            b->p_nb = ctc_logaddexp(b->p_nb, add_nb);
            return TK_OK;
        }
        slot = (slot + 1u) & mask;
    }
    if (map->count == map->cap) {
        size_t nc = 32u, nbytes = 0;
        if (map->cap && DYN_CKD_MUL(&nc, map->cap, 2u))
            return TK_EOVERFLOW;
        if (DYN_CKD_MUL(&nbytes, nc, sizeof(CtcBeam)))
            return TK_EOVERFLOW;
        CtcBeam* ni = (CtcBeam*)realloc(map->items, nbytes);
        if (!ni)
            return TK_ENOMEM;
        map->items = ni;
        map->cap = nc;
    }
    uint32_t* copy = NULL;
    if (len > 0u) {
        size_t cbytes = 0;
        if (DYN_CKD_MUL(&cbytes, len, sizeof(uint32_t)))
            return TK_EOVERFLOW;
        copy = (uint32_t*)malloc(cbytes);
        if (!copy)
            return TK_ENOMEM;
        memcpy(copy, ids, cbytes);
    }
    CtcBeam* dst = &map->items[map->count];
    dst->ids = copy;
    dst->len = len;
    dst->hash = hash;
    dst->p_b = add_b;
    dst->p_nb = add_nb;
    map->table[slot] = map->count;
    map->count++;
    return TK_OK;
}

static int ctc_beam_cmp(const void* pa, const void* pb)
{
    const CtcBeam* a = (const CtcBeam*)pa;
    const CtcBeam* b = (const CtcBeam*)pb;
    double ta = ctc_logaddexp(a->p_b, a->p_nb);
    double tb = ctc_logaddexp(b->p_b, b->p_nb);
    if (ta > tb) return -1;
    if (ta < tb) return 1;
    if (a->len < b->len) return -1;
    if (a->len > b->len) return 1;
    for (size_t i = 0u; i < a->len; i++) {
        if (a->ids[i] < b->ids[i]) return -1;
        if (a->ids[i] > b->ids[i]) return 1;
    }
    return 0;
}

typedef struct {
    uint32_t tok;
    float lp;
} CtcTokCand;

static int ctc_cand_cmp(const void* pa, const void* pb)
{
    const CtcTokCand* a = (const CtcTokCand*)pa;
    const CtcTokCand* b = (const CtcTokCand*)pb;
    if (a->lp > b->lp) return -1;
    if (a->lp < b->lp) return 1;
    if (a->tok < b->tok) return -1;
    if (a->tok > b->tok) return 1;
    return 0;
}

int tk_ctc_beam(const float* log_probs, size_t steps, size_t vocab, uint32_t blank, size_t beam_width,
    uint32_t* out_ids, size_t out_cap, size_t* out_len, double* out_score, int (*stop)(void*), void* stop_arg)
{
    if (!out_len)
        return TK_EINVAL;
    *out_len = 0u;
    if (out_score)
        *out_score = 0.0;
    if (beam_width == 0u || beam_width > 64u)
        return TK_ERANGE;
    if (steps == 0u || vocab == 0u)
        return TK_OK;
    if (!log_probs || (out_cap > 0u && !out_ids))
        return TK_EINVAL;
    if (vocab > (size_t)UINT32_MAX + 1u || blank >= vocab)
        return TK_ERANGE;
    size_t total = 0, total_bytes = 0;
    if (DYN_CKD_MUL(&total, steps, vocab) || DYN_CKD_MUL(&total_bytes, total, sizeof(float)))
        return TK_EOVERFLOW;

    CtcBeamMap cur = { 0 }, nxt = { 0 };
    size_t ext_n = 0, ext_bytes = 0, cand_bytes = 0;
    size_t cand_cap = vocab <= 64u ? vocab : (beam_width * 2u > 32u ? beam_width * 2u : 32u);
    if (cand_cap > vocab) cand_cap = vocab;
    if (DYN_CKD_ADD(&ext_n, steps, 1u)
        || DYN_CKD_MUL(&ext_bytes, ext_n, sizeof(uint32_t))
        || DYN_CKD_MUL(&cand_bytes, cand_cap, sizeof(CtcTokCand)))
        return TK_EOVERFLOW;
    uint32_t* ext = (uint32_t*)malloc(ext_bytes);
    CtcTokCand* cands = (CtcTokCand*)malloc(cand_bytes);
    if (!ext || !cands) {
        free(ext);
        free(cands);
        return TK_ENOMEM;
    }

    int rc = ctc_map_add(&cur, NULL, 0u, ctc_hash_ids(NULL, 0u), 0.0, -HUGE_VAL);
    if (rc != TK_OK)
        goto cleanup;

    for (size_t t = 0u; t < steps; t++) {
        if (stop && stop(stop_arg)) {
            rc = TK_ECANCEL;
            goto cleanup;
        }
        const float* row = log_probs + t * vocab;
        int has_nan = 0;
        for (size_t v = 0u; v < vocab; v++) {
            if (row[v] != row[v]) {
                has_nan = 1;
                break;
            }
        }
        if (has_nan)
            continue;

        size_t ncands = 0u;
        if (vocab <= cand_cap) {
            for (size_t v = 0u; v < vocab; v++) {
                cands[ncands].tok = (uint32_t)v;
                cands[ncands].lp = row[v];
                ncands++;
            }
        } else {
            for (size_t v = 0u; v < vocab; v++) {
                float lp = row[v];
                if (ncands < cand_cap) {
                    cands[ncands].tok = (uint32_t)v;
                    cands[ncands].lp = lp;
                    ncands++;
                    if (ncands == cand_cap)
                        qsort(cands, ncands, sizeof(CtcTokCand), ctc_cand_cmp);
                } else if (lp > cands[ncands - 1u].lp) {
                    size_t pos = ncands - 1u;
                    while (pos > 0u && lp > cands[pos - 1u].lp) {
                        cands[pos] = cands[pos - 1u];
                        pos--;
                    }
                    cands[pos].tok = (uint32_t)v;
                    cands[pos].lp = lp;
                }
            }
        }

        double lp_blank = (double)row[blank];
        for (size_t bi = 0u; bi < cur.count; bi++) {
            const CtcBeam* b = &cur.items[bi];
            double tot = ctc_logaddexp(b->p_b, b->p_nb);
            if (tot == -HUGE_VAL)
                continue;
            if (lp_blank > -HUGE_VAL) {
                rc = ctc_map_add(&nxt, b->ids, b->len, b->hash, tot + lp_blank, -HUGE_VAL);
                if (rc != TK_OK)
                    goto cleanup;
            }
            if (b->len > 0u)
                memcpy(ext, b->ids, b->len * sizeof(uint32_t));
            for (size_t ci = 0u; ci < ncands; ci++) {
                uint32_t tok = cands[ci].tok;
                double lp = (double)cands[ci].lp;
                if (tok == blank || lp == -HUGE_VAL)
                    continue;
                if (b->len > 0u && b->ids[b->len - 1u] == tok) {
                    if (b->p_nb > -HUGE_VAL) {
                        rc = ctc_map_add(&nxt, b->ids, b->len, b->hash, -HUGE_VAL, b->p_nb + lp);
                        if (rc != TK_OK)
                            goto cleanup;
                    }
                    if (b->p_b > -HUGE_VAL) {
                        ext[b->len] = tok;
                        uint64_t nh = (b->hash ^ (uint64_t)tok) * 1099511628211ull;
                        rc = ctc_map_add(&nxt, ext, b->len + 1u, nh, -HUGE_VAL, b->p_b + lp);
                        if (rc != TK_OK)
                            goto cleanup;
                    }
                } else {
                    ext[b->len] = tok;
                    uint64_t nh = (b->hash ^ (uint64_t)tok) * 1099511628211ull;
                    rc = ctc_map_add(&nxt, ext, b->len + 1u, nh, -HUGE_VAL, tot + lp);
                    if (rc != TK_OK)
                        goto cleanup;
                }
            }
        }

        if (nxt.count == 0u) {
            rc = ctc_map_add(&nxt, NULL, 0u, ctc_hash_ids(NULL, 0u), -HUGE_VAL, -HUGE_VAL);
            if (rc != TK_OK)
                goto cleanup;
        }
        qsort(nxt.items, nxt.count, sizeof(CtcBeam), ctc_beam_cmp);
        if (nxt.count > beam_width) {
            for (size_t i = beam_width; i < nxt.count; i++) {
                free(nxt.items[i].ids);
                nxt.items[i].ids = NULL;
            }
            nxt.count = beam_width;
        }
        ctc_map_free(&cur);
        cur = nxt;
        memset(&nxt, 0, sizeof nxt);
    }

    if (cur.count > 0u) {
        const CtcBeam* best = &cur.items[0];
        if (out_score)
            *out_score = ctc_logaddexp(best->p_b, best->p_nb);
        if (best->len > out_cap) {
            *out_len = best->len;
            rc = TK_ERANGE;
            goto cleanup;
        }
        if (best->len > 0u)
            memcpy(out_ids, best->ids, best->len * sizeof(uint32_t));
        *out_len = best->len;
    }

cleanup:
    ctc_map_free(&cur);
    ctc_map_free(&nxt);
    free(ext);
    free(cands);
    return rc;
}
