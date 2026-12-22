#include "mds-roaring.h"

#include <stdlib.h>

// Each container slot is 8192 bytes (holds either 1024 u64 bitmap words or <= 4096 u16 sorted array)
#define MDS_ROAR_SLOT_BYTES MDS_ROAR_BITMAP_BYTES

static inline uint32_t mds_popcnt64(uint64_t x)
{
    return (uint32_t)__builtin_popcountll(x);
}

static inline uint32_t mds_ctz64(uint64_t x)
{
    return (uint32_t)__builtin_ctzll(x);
}

static inline uint32_t mds_clz64(uint64_t x)
{
    return (uint32_t)__builtin_clzll(x);
}

static inline int mds_roar_dir_valid(const mds_roar_smeta_t* sm, const mds_roar_dir_t* d)
{
    if (d->slot_idx >= sm->slots_per_part)
        return 0;
    if (d->kind == MDS_ROAR_KIND_ARRAY && d->card > MDS_ROAR_ARRAY_MAX)
        return 0;
    if (d->kind > MDS_ROAR_KIND_BITMAP)
        return 0;
    return 1;
}

static mds_roar_dir_t* mds_roar_dir(mds_store_t* st)
{
    return (mds_roar_dir_t*)mds_store_routing_ptr(st, NULL);
}

static const mds_roar_dir_t* mds_roar_dir_const(const mds_store_t* st)
{
    return (const mds_roar_dir_t*)mds_store_routing_ptr_const(st, NULL);
}

static int mds_roar_find_hi(const mds_roar_dir_t* dir, uint32_t n, uint16_t hi, uint32_t* out_idx)
{
    uint32_t lo = 0u, up = n;
    while (lo < up) {
        uint32_t mid = lo + ((up - lo) >> 1);
        if (dir[mid].hi < hi)
            lo = mid + 1u;
        else
            up = mid;
    }
    *out_idx = lo;
    return (lo < n && dir[lo].hi == hi) ? 1 : 0;
}

static void mds_roar_free_slot(mds_store_t* st, uint32_t pid, uint32_t sidx)
{
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    if (pid == MDS_INVALID_ID || sidx >= sm->slots_per_part)
        return;
    void* pbase = NULL;
    if (mds_part_acquire_rw(st, pid, &pbase) != MDS_OK)
        return;
    uint32_t* link = (uint32_t*)(void*)(((uint8_t*)pbase) + (size_t)sidx * MDS_ROAR_SLOT_BYTES);
    link[0] = sm->free_slot_head;
    link[1] = sm->free_slot_idx;
    mds_part_release_rw(st, pid, 1);
    sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    sm->free_slot_head = pid;
    sm->free_slot_idx = sidx;
    mds_store_mark_meta_dirty(st);
}

static int mds_roar_alloc_slot(mds_store_t* st, uint32_t* out_pid, uint32_t* out_slot)
{
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    if (sm->free_slot_head != MDS_INVALID_ID) {
        uint32_t pid = sm->free_slot_head;
        uint32_t sidx = sm->free_slot_idx;
        if (sidx < sm->slots_per_part) {
            const void* pbase = NULL;
            if (mds_part_acquire_ro(st, pid, &pbase) == MDS_OK) {
                const uint32_t* link = (const uint32_t*)(const void*)(((const uint8_t*)pbase)
                    + (size_t)sidx * MDS_ROAR_SLOT_BYTES);
                uint32_t next_pid = link[0];
                uint32_t next_sidx = link[1];
                mds_part_release_ro(st, pid);
                sm = (mds_roar_smeta_t*)mds_store_smeta(st);
                sm->free_slot_head = next_pid;
                sm->free_slot_idx = next_sidx;
                mds_store_mark_meta_dirty(st);
                *out_pid = pid;
                *out_slot = sidx;
                return MDS_OK;
            }
        }
        sm->free_slot_head = MDS_INVALID_ID;
        sm->free_slot_idx = 0u;
    }
    if (sm->next_slot_part != MDS_INVALID_ID && sm->next_slot_idx < sm->slots_per_part) {
        *out_pid = sm->next_slot_part;
        *out_slot = sm->next_slot_idx++;
        return MDS_OK;
    }
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
    if (rc != MDS_OK)
        return rc;
    sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    sm->alloc_parts++;
    sm->next_slot_part = pid;
    sm->next_slot_idx = 1u;
    *out_pid = pid;
    *out_slot = 0u;
    return MDS_OK;
}

static int mds_roar_insert_dir(mds_store_t* st, uint32_t pos, const mds_roar_dir_t* entry)
{
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    uint32_t nc = sm->num_containers;
    int rc = mds_store_routing_resize(st, (size_t)(nc + 1u) * sizeof(mds_roar_dir_t));
    if (rc != MDS_OK)
        return rc;
    mds_roar_dir_t* dir = mds_roar_dir(st);
    if (pos < nc)
        memmove(&dir[pos + 1u], &dir[pos], (size_t)(nc - pos) * sizeof(mds_roar_dir_t));
    dir[pos] = *entry;
    sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    sm->num_containers = nc + 1u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static void mds_roar_erase_dir(mds_store_t* st, uint32_t pos)
{
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    mds_roar_dir_t* dir = mds_roar_dir(st);
    uint32_t fpid = dir[pos].part_id;
    uint32_t fslot = dir[pos].slot_idx;
    if (pos + 1u < sm->num_containers)
        memmove(&dir[pos], &dir[pos + 1u], (size_t)(sm->num_containers - pos - 1u) * sizeof(mds_roar_dir_t));
    sm->num_containers--;
    mds_store_mark_meta_dirty(st);
    mds_roar_free_slot(st, fpid, fslot);
}

static void mds_roar_array_to_bitmap_buf(const uint16_t* arr, uint32_t card, uint64_t* bm)
{
    memset(bm, 0, MDS_ROAR_BITMAP_BYTES);
    uint32_t lim = card <= MDS_ROAR_ARRAY_MAX ? card : MDS_ROAR_ARRAY_MAX;
    for (uint32_t i = 0; i < lim; i++)
        bm[arr[i] >> 6] |= 1ull << (arr[i] & 63u);
}

static void mds_roar_bitmap_to_array_buf(const uint64_t* bm, uint16_t* arr, uint32_t cap)
{
    uint32_t pos = 0u;
    for (uint32_t w = 0; w < MDS_ROAR_BITMAP_WORDS && pos < cap; w++) {
        uint64_t x = bm[w];
        while (x && pos < cap) {
            arr[pos++] = (uint16_t)((w << 6) | mds_ctz64(x));
            x &= x - 1ull;
        }
    }
}

// Out-of-line cold helpers keep the 8 KiB transition buffer off the hot add/remove stack frames.
static __attribute__((noinline, cold)) void mds_roar_promote_slot(void* slot, uint32_t card, uint16_t lo)
{
    uint64_t tmp[MDS_ROAR_BITMAP_WORDS];
    mds_roar_array_to_bitmap_buf((const uint16_t*)slot, card, tmp);
    tmp[lo >> 6] |= 1ull << (lo & 63u);
    memcpy(slot, tmp, MDS_ROAR_BITMAP_BYTES);
}

static __attribute__((noinline, cold)) void mds_roar_demote_slot(void* slot, uint32_t card)
{
    uint16_t tmp[MDS_ROAR_ARRAY_MAX];
    mds_roar_bitmap_to_array_buf((const uint64_t*)slot, tmp, MDS_ROAR_ARRAY_MAX);
    uint32_t n = card <= MDS_ROAR_ARRAY_MAX ? card : MDS_ROAR_ARRAY_MAX;
    memcpy(slot, tmp, (size_t)n * sizeof(uint16_t));
}

static uint32_t mds_roar_arr_lb(const uint16_t* arr, uint32_t n, uint16_t v)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (arr[mid] < v)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static int mds_roar_read_container_as_bm(mds_store_t* st, const mds_roar_dir_t* d, uint64_t bm[MDS_ROAR_BITMAP_WORDS])
{
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_roar_dir_valid(sm, d))
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    const void* slot = ((const uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    if (d->kind == MDS_ROAR_KIND_BITMAP)
        memcpy(bm, slot, MDS_ROAR_BITMAP_BYTES);
    else
        mds_roar_array_to_bitmap_buf((const uint16_t*)slot, d->card, bm);
    mds_part_release_ro(st, d->part_id);
    return MDS_OK;
}

static int mds_roar_write_bm_to_container(mds_store_t* st, mds_roar_dir_t* d, const uint64_t bm[MDS_ROAR_BITMAP_WORDS], uint32_t card)
{
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    if (d->slot_idx >= sm->slots_per_part)
        return MDS_ERR_CORRUPT;
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    void* slot = ((uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    if (card <= MDS_ROAR_ARRAY_MAX) {
        mds_roar_bitmap_to_array_buf(bm, (uint16_t*)slot, MDS_ROAR_ARRAY_MAX);
        d->kind = MDS_ROAR_KIND_ARRAY;
    } else {
        memcpy(slot, bm, MDS_ROAR_BITMAP_BYTES);
        d->kind = MDS_ROAR_KIND_BITMAP;
    }
    d->card = card;
    mds_part_release_rw(st, d->part_id, 1);
    return MDS_OK;
}

int mds_roar_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_ROAR_MAGIC)
        return MDS_OK;
    uint32_t spp = mds_store_part_size(st) / MDS_ROAR_SLOT_BYTES;
    if (spp == 0u)
        return MDS_ERR_INVALID;
    sm->magic = MDS_ROAR_MAGIC;
    sm->num_containers = 0u;
    sm->slots_per_part = spp;
    sm->free_slot_head = MDS_INVALID_ID;
    sm->alloc_parts = 0u;
    sm->next_slot_part = MDS_INVALID_ID;
    sm->next_slot_idx = 0u;
    sm->free_slot_idx = 0u;
    sm->total_card = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_roar_add(mds_store_t* st, uint32_t x, int* out_added)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_added)
        *out_added = 0;

    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    uint32_t pos = 0u;
    int found = mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, hi, &pos);

    if (!found) {
        uint32_t pid = MDS_INVALID_ID, sidx = 0u;
        int rc = mds_roar_alloc_slot(st, &pid, &sidx);
        if (rc != MDS_OK)
            return rc;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            mds_roar_free_slot(st, pid, sidx);
            return rc;
        }
        uint16_t* arr = (uint16_t*)(void*)(((uint8_t*)pbase) + (size_t)sidx * MDS_ROAR_SLOT_BYTES);
        arr[0] = lo;
        mds_part_release_rw(st, pid, 1);
        mds_roar_dir_t ent = { hi, MDS_ROAR_KIND_ARRAY, 1u, pid, sidx };
        rc = mds_roar_insert_dir(st, pos, &ent);
        if (rc != MDS_OK) {
            mds_roar_free_slot(st, pid, sidx);
            return rc;
        }
        ((mds_roar_smeta_t*)mds_store_smeta(st))->total_card++;
        if (out_added)
            *out_added = 1;
        return MDS_OK;
    }

    mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
    if (!mds_roar_dir_valid(sm, d))
        return MDS_ERR_CORRUPT;
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    void* slot = ((uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    int added = 0;

    if (d->kind == MDS_ROAR_KIND_ARRAY) {
        uint16_t* arr = (uint16_t*)slot;
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        if (idx < d->card && arr[idx] == lo) {
            mds_part_release_rw(st, d->part_id, 0);
            return MDS_OK;
        }
        if (d->card < MDS_ROAR_ARRAY_MAX) {
            if (idx < d->card)
                memmove(&arr[idx + 1u], &arr[idx], (size_t)(d->card - idx) * sizeof(uint16_t));
            arr[idx] = lo;
            d->card++;
            added = 1;
        } else {
            mds_roar_promote_slot(slot, d->card, lo);
            d->kind = MDS_ROAR_KIND_BITMAP;
            d->card++;
            added = 1;
        }
    } else {
        uint64_t* bm = (uint64_t*)slot;
        uint64_t bit = 1ull << (lo & 63u);
        if ((bm[lo >> 6] & bit) == 0u) {
            bm[lo >> 6] |= bit;
            d->card++;
            added = 1;
        }
    }

    mds_part_release_rw(st, d->part_id, added);
    if (added) {
        ((mds_roar_smeta_t*)mds_store_smeta(st))->total_card++;
        mds_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
    }
    return MDS_OK;
}

int mds_roar_remove(mds_store_t* st, uint32_t x, int* out_removed)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_removed)
        *out_removed = 0;

    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    uint32_t pos = 0u;
    if (!mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, hi, &pos))
        return MDS_OK;

    mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
    if (!mds_roar_dir_valid(sm, d))
        return MDS_ERR_CORRUPT;
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    void* slot = ((uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    int removed = 0;

    if (d->kind == MDS_ROAR_KIND_ARRAY) {
        uint16_t* arr = (uint16_t*)slot;
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        if (idx < d->card && arr[idx] == lo) {
            if (idx + 1u < d->card)
                memmove(&arr[idx], &arr[idx + 1u], (size_t)(d->card - idx - 1u) * sizeof(uint16_t));
            d->card--;
            removed = 1;
        }
    } else {
        uint64_t* bm = (uint64_t*)slot;
        uint64_t bit = 1ull << (lo & 63u);
        if ((bm[lo >> 6] & bit) != 0u) {
            bm[lo >> 6] &= ~bit;
            if (d->card > 0u)
                d->card--;
            removed = 1;
            if (d->card <= MDS_ROAR_ARRAY_MAX) {
                mds_roar_demote_slot(slot, d->card);
                d->kind = MDS_ROAR_KIND_ARRAY;
            }
        }
    }
    uint32_t new_card = d->card;
    mds_part_release_rw(st, d->part_id, removed);

    if (removed) {
        if (new_card == 0u)
            mds_roar_erase_dir(st, pos);
        mds_roar_smeta_t* sm2 = (mds_roar_smeta_t*)mds_store_smeta(st);
        if (sm2->total_card > 0u)
            sm2->total_card--;
        mds_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
    }
    return MDS_OK;
}

int mds_roar_has(mds_store_t* st, uint32_t x, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    uint32_t pos = 0u;
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    if (!mds_roar_find_hi(dir, sm->num_containers, hi, &pos))
        return MDS_OK;

    const mds_roar_dir_t* d = &dir[pos];
    if (!mds_roar_dir_valid(sm, d))
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    const void* slot = ((const uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    if (d->kind == MDS_ROAR_KIND_ARRAY) {
        const uint16_t* arr = (const uint16_t*)slot;
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        *out_has = (idx < d->card && arr[idx] == lo) ? 1 : 0;
    } else {
        const uint64_t* bm = (const uint64_t*)slot;
        *out_has = ((bm[lo >> 6] >> (lo & 63u)) & 1ull) ? 1 : 0;
    }
    mds_part_release_ro(st, d->part_id);
    return MDS_OK;
}

static void mds_roar_bm_set_range(uint64_t bm[MDS_ROAR_BITMAP_WORDS], uint32_t lo, uint32_t hi_incl, int set)
{
    uint32_t w0 = lo >> 6;
    uint32_t w1 = hi_incl >> 6;
    uint64_t m0 = (~0ull) << (lo & 63u);
    uint64_t m1 = (~0ull) >> (63u - (hi_incl & 63u));
    if (w0 == w1) {
        uint64_t m = m0 & m1;
        if (set)
            bm[w0] |= m;
        else
            bm[w0] &= ~m;
    } else {
        if (set) {
            bm[w0] |= m0;
            for (uint32_t w = w0 + 1u; w < w1; w++)
                bm[w] = ~0ull;
            bm[w1] |= m1;
        } else {
            bm[w0] &= ~m0;
            for (uint32_t w = w0 + 1u; w < w1; w++)
                bm[w] = 0ull;
            bm[w1] &= ~m1;
        }
    }
}

static uint32_t mds_roar_bm_card(const uint64_t bm[MDS_ROAR_BITMAP_WORDS])
{
    uint32_t c = 0u;
    for (uint32_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
        c += mds_popcnt64(bm[w]);
    return c;
}

int mds_roar_add_range(mds_store_t* st, uint64_t lo, uint64_t hi)
{
    if (!st || hi > 0x100000000ull || lo > 0x100000000ull)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (lo >= hi)
        return MDS_OK;

    uint32_t h0 = (uint32_t)(lo >> 16);
    uint32_t h1 = (uint32_t)((hi - 1ull) >> 16);
    uint64_t bm[MDS_ROAR_BITMAP_WORDS];
    for (uint32_t h = h0; h <= h1; h++) {
        uint32_t l0 = (h == h0) ? (uint32_t)(lo & 0xFFFFu) : 0u;
        uint32_t l1 = (h == h1) ? (uint32_t)((hi - 1ull) & 0xFFFFu) : 0xFFFFu;
        mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
        uint32_t pos = 0u;
        int found = mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, (uint16_t)h, &pos);
        if (!found) {
            memset(bm, 0, sizeof(bm));
            mds_roar_bm_set_range(bm, l0, l1, 1);
            uint32_t card = (l1 - l0) + 1u;
            uint32_t pid = MDS_INVALID_ID, sidx = 0u;
            int rc = mds_roar_alloc_slot(st, &pid, &sidx);
            if (rc != MDS_OK)
                return rc;
            mds_roar_dir_t ent = { (uint16_t)h, MDS_ROAR_KIND_BITMAP, card, pid, sidx };
            rc = mds_roar_write_bm_to_container(st, &ent, bm, card);
            if (rc != MDS_OK) {
                mds_roar_free_slot(st, pid, sidx);
                return rc;
            }
            rc = mds_roar_insert_dir(st, pos, &ent);
            if (rc != MDS_OK) {
                mds_roar_free_slot(st, pid, sidx);
                return rc;
            }
            ((mds_roar_smeta_t*)mds_store_smeta(st))->total_card += card;
        } else {
            mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
            uint32_t old_card = d->card;
            int rc = mds_roar_read_container_as_bm(st, d, bm);
            if (rc != MDS_OK)
                return rc;
            mds_roar_bm_set_range(bm, l0, l1, 1);
            uint32_t new_card = mds_roar_bm_card(bm);
            rc = mds_roar_write_bm_to_container(st, d, bm, new_card);
            if (rc != MDS_OK)
                return rc;
            mds_roar_smeta_t* sw = (mds_roar_smeta_t*)mds_store_smeta(st);
            if (new_card >= old_card)
                sw->total_card += (uint64_t)(new_card - old_card);
            else {
                uint64_t diff = (uint64_t)(old_card - new_card);
                sw->total_card = (sw->total_card >= diff) ? (sw->total_card - diff) : 0u;
            }
        }
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_roar_remove_range(mds_store_t* st, uint64_t lo, uint64_t hi)
{
    if (!st || hi > 0x100000000ull || lo > 0x100000000ull)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (lo >= hi)
        return MDS_OK;

    uint32_t h0 = (uint32_t)(lo >> 16);
    uint32_t h1 = (uint32_t)((hi - 1ull) >> 16);
    uint64_t bm[MDS_ROAR_BITMAP_WORDS];
    for (uint32_t h = h0; h <= h1; h++) {
        uint32_t l0 = (h == h0) ? (uint32_t)(lo & 0xFFFFu) : 0u;
        uint32_t l1 = (h == h1) ? (uint32_t)((hi - 1ull) & 0xFFFFu) : 0xFFFFu;
        mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
        uint32_t pos = 0u;
        if (!mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, (uint16_t)h, &pos))
            continue;
        mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
        uint32_t old_card = d->card;
        if (l0 == 0u && l1 == 0xFFFFu) {
            mds_roar_erase_dir(st, pos);
            mds_roar_smeta_t* sw = (mds_roar_smeta_t*)mds_store_smeta(st);
            sw->total_card = (sw->total_card >= old_card) ? (sw->total_card - old_card) : 0u;
            continue;
        }
        int rc = mds_roar_read_container_as_bm(st, d, bm);
        if (rc != MDS_OK)
            return rc;
        mds_roar_bm_set_range(bm, l0, l1, 0);
        uint32_t new_card = mds_roar_bm_card(bm);
        if (new_card == 0u) {
            mds_roar_erase_dir(st, pos);
        } else {
            rc = mds_roar_write_bm_to_container(st, d, bm, new_card);
            if (rc != MDS_OK)
                return rc;
        }
        mds_roar_smeta_t* sw = (mds_roar_smeta_t*)mds_store_smeta(st);
        if (old_card >= new_card) {
            uint64_t diff = (uint64_t)(old_card - new_card);
            sw->total_card = (sw->total_card >= diff) ? (sw->total_card - diff) : 0u;
        } else {
            sw->total_card += (uint64_t)(new_card - old_card);
        }
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_roar_rank(mds_store_t* st, uint32_t x, uint64_t* out_rank)
{
    if (!st || !out_rank)
        return MDS_ERR_INVALID;
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    uint64_t r = 0u;
    for (uint32_t i = 0; i < sm->num_containers; i++) {
        if (dir[i].hi < hi) {
            r += dir[i].card;
            continue;
        }
        if (dir[i].hi > hi)
            break;
        if (!mds_roar_dir_valid(sm, &dir[i]))
            return MDS_ERR_CORRUPT;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, dir[i].part_id, &pbase);
        if (rc != MDS_OK)
            return rc;
        const void* slot = ((const uint8_t*)pbase) + (size_t)dir[i].slot_idx * MDS_ROAR_SLOT_BYTES;
        if (dir[i].kind == MDS_ROAR_KIND_ARRAY) {
            const uint16_t* arr = (const uint16_t*)slot;
            uint32_t idx = mds_roar_arr_lb(arr, dir[i].card, lo);
            if (idx < dir[i].card && arr[idx] == lo)
                idx++;
            r += idx;
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            uint32_t w = lo >> 6;
            for (uint32_t j = 0; j < w; j++)
                r += mds_popcnt64(bm[j]);
            uint64_t mask = (~0ull) >> (63u - (lo & 63u));
            r += mds_popcnt64(bm[w] & mask);
        }
        mds_part_release_ro(st, dir[i].part_id);
        break;
    }
    *out_rank = r;
    return MDS_OK;
}

int mds_roar_select(mds_store_t* st, uint64_t idx, uint32_t* out_val, int* out_found)
{
    if (!st || !out_val || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    if (idx >= sm->total_card)
        return MDS_OK;
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint64_t rem = idx;
    for (uint32_t i = 0; i < sm->num_containers; i++) {
        if (rem >= dir[i].card) {
            rem -= dir[i].card;
            continue;
        }
        if (!mds_roar_dir_valid(sm, &dir[i]))
            return MDS_ERR_CORRUPT;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, dir[i].part_id, &pbase);
        if (rc != MDS_OK)
            return rc;
        const void* slot = ((const uint8_t*)pbase) + (size_t)dir[i].slot_idx * MDS_ROAR_SLOT_BYTES;
        uint32_t base = (uint32_t)dir[i].hi << 16;
        if (dir[i].kind == MDS_ROAR_KIND_ARRAY) {
            *out_val = base | ((const uint16_t*)slot)[rem];
            *out_found = 1;
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            for (uint32_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++) {
                uint32_t pc = mds_popcnt64(bm[w]);
                if (rem >= pc) {
                    rem -= pc;
                    continue;
                }
                uint64_t x = bm[w];
                while (rem > 0u) {
                    x &= x - 1ull;
                    rem--;
                }
                *out_val = base | (w << 6) | mds_ctz64(x);
                *out_found = 1;
                break;
            }
        }
        mds_part_release_ro(st, dir[i].part_id);
        return MDS_OK;
    }
    return MDS_OK;
}

int mds_roar_range_card(mds_store_t* st, uint64_t lo, uint64_t hi, uint64_t* out_card)
{
    if (!st || !out_card || lo > 0x100000000ull || hi > 0x100000000ull)
        return MDS_ERR_INVALID;
    if (lo >= hi) {
        *out_card = 0u;
        return MDS_OK;
    }
    uint64_t rhi = 0u, rlo = 0u;
    int rc = mds_roar_rank(st, (uint32_t)(hi - 1ull), &rhi);
    if (rc != MDS_OK)
        return rc;
    if (lo > 0u) {
        rc = mds_roar_rank(st, (uint32_t)(lo - 1ull), &rlo);
        if (rc != MDS_OK)
            return rc;
    }
    *out_card = rhi - rlo;
    return MDS_OK;
}

int mds_roar_min(mds_store_t* st, uint32_t* out_val, int* out_found)
{
    return mds_roar_select(st, 0u, out_val, out_found);
}

int mds_roar_max(mds_store_t* st, uint32_t* out_val, int* out_found)
{
    if (!st || !out_val || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    if (sm->total_card == 0u || sm->num_containers == 0u)
        return MDS_OK;
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    const mds_roar_dir_t* d = &dir[sm->num_containers - 1u];
    if (!mds_roar_dir_valid(sm, d) || d->card == 0u)
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, d->part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    const void* slot = ((const uint8_t*)pbase) + (size_t)d->slot_idx * MDS_ROAR_SLOT_BYTES;
    uint32_t base = (uint32_t)d->hi << 16;
    if (d->kind == MDS_ROAR_KIND_ARRAY) {
        *out_val = base | ((const uint16_t*)slot)[d->card - 1u];
        *out_found = 1;
    } else {
        const uint64_t* bm = (const uint64_t*)slot;
        for (uint32_t w = MDS_ROAR_BITMAP_WORDS; w-- > 0u;) {
            if (bm[w] != 0ull) {
                *out_val = base | (w << 6) | (63u - mds_clz64(bm[w]));
                *out_found = 1;
                break;
            }
        }
    }
    mds_part_release_ro(st, d->part_id);
    return MDS_OK;
}

int mds_roar_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    mds_roar_smeta_t* sm = (mds_roar_smeta_t*)mds_store_smeta(st);
    sm->num_containers = 0u;
    sm->free_slot_head = MDS_INVALID_ID;
    sm->free_slot_idx = 0u;
    sm->alloc_parts = 0u;
    sm->next_slot_part = MDS_INVALID_ID;
    sm->next_slot_idx = 0u;
    sm->total_card = 0u;
    (void)mds_store_routing_resize(st, 0u);
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_roar_to_array(mds_store_t* st, uint32_t** out_arr, size_t* out_n)
{
    if (!st || !out_arr || !out_n)
        return MDS_ERR_INVALID;
    *out_arr = NULL;
    *out_n = 0u;
    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    if (sm->total_card == 0u)
        return MDS_OK;
    if (sm->total_card > (1ull << 28))
        return MDS_ERR_FULL;
    size_t cap = (size_t)sm->total_card;
    uint32_t* arr = (uint32_t*)malloc(cap * sizeof(uint32_t));
    if (!arr)
        return MDS_ERR_OOM;

    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    size_t pos = 0u;
    for (uint32_t i = 0; i < sm->num_containers; i++) {
        if (!mds_roar_dir_valid(sm, &dir[i])) {
            free(arr);
            return MDS_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, dir[i].part_id, &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        const void* slot = ((const uint8_t*)pbase) + (size_t)dir[i].slot_idx * MDS_ROAR_SLOT_BYTES;
        uint32_t base = (uint32_t)dir[i].hi << 16;
        if (dir[i].kind == MDS_ROAR_KIND_ARRAY) {
            const uint16_t* a = (const uint16_t*)slot;
            for (uint32_t k = 0; k < dir[i].card; k++) {
                if (pos >= cap) {
                    mds_part_release_ro(st, dir[i].part_id);
                    free(arr);
                    return MDS_ERR_CORRUPT;
                }
                arr[pos++] = base | a[k];
            }
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            for (uint32_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++) {
                uint64_t x = bm[w];
                while (x) {
                    if (pos >= cap) {
                        mds_part_release_ro(st, dir[i].part_id);
                        free(arr);
                        return MDS_ERR_CORRUPT;
                    }
                    arr[pos++] = base | (w << 6) | mds_ctz64(x);
                    x &= x - 1ull;
                }
            }
        }
        mds_part_release_ro(st, dir[i].part_id);
    }
    *out_arr = arr;
    *out_n = pos;
    return MDS_OK;
}

int mds_roar_scan(mds_store_t* st, uint32_t lo, uint32_t hi, int has_after, uint32_t after, size_t limit,
    uint32_t* out_vals, size_t* out_n, int* out_has_more, uint32_t* out_next)
{
    if (!st || !out_n || !out_has_more)
        return MDS_ERR_INVALID;
    *out_n = 0u;
    *out_has_more = 0;
    if (out_next)
        *out_next = 0u;
    if (limit == 0u || lo > hi)
        return MDS_OK;
    if (has_after) {
        if (after >= hi || after == UINT32_MAX)
            return MDS_OK;
        if (after + 1u > lo)
            lo = after + 1u;
    }

    const mds_roar_smeta_t* sm = (const mds_roar_smeta_t*)mds_store_smeta_const(st);
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint16_t hi_lo = (uint16_t)(lo >> 16);
    uint16_t hi_hi = (uint16_t)(hi >> 16);
    uint32_t pos = 0u;
    (void)mds_roar_find_hi(dir, sm->num_containers, hi_lo, &pos);

    size_t cnt = 0u;
    for (uint32_t i = pos; i < sm->num_containers; i++) {
        if (dir[i].hi > hi_hi)
            break;
        if (!mds_roar_dir_valid(sm, &dir[i]))
            return MDS_ERR_CORRUPT;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, dir[i].part_id, &pbase);
        if (rc != MDS_OK)
            return rc;
        const void* slot = ((const uint8_t*)pbase) + (size_t)dir[i].slot_idx * MDS_ROAR_SLOT_BYTES;
        uint32_t base = (uint32_t)dir[i].hi << 16;
        uint16_t min_l = (dir[i].hi == hi_lo) ? (uint16_t)(lo & 0xFFFFu) : 0u;
        uint16_t max_l = (dir[i].hi == hi_hi) ? (uint16_t)(hi & 0xFFFFu) : 0xFFFFu;

        if (dir[i].kind == MDS_ROAR_KIND_ARRAY) {
            const uint16_t* a = (const uint16_t*)slot;
            uint32_t idx = mds_roar_arr_lb(a, dir[i].card, min_l);
            for (; idx < dir[i].card; idx++) {
                if (a[idx] > max_l)
                    break;
                if (cnt >= limit) {
                    *out_has_more = 1;
                    mds_part_release_ro(st, dir[i].part_id);
                    *out_n = cnt;
                    return MDS_OK;
                }
                uint32_t v = base | a[idx];
                out_vals[cnt++] = v;
                if (out_next)
                    *out_next = v;
            }
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            uint32_t w0 = min_l >> 6;
            uint32_t w1 = max_l >> 6;
            for (uint32_t w = w0; w <= w1; w++) {
                uint64_t x = bm[w];
                if (w == w0)
                    x &= (~0ull) << (min_l & 63u);
                if (w == w1)
                    x &= (~0ull) >> (63u - (max_l & 63u));
                while (x) {
                    if (cnt >= limit) {
                        *out_has_more = 1;
                        mds_part_release_ro(st, dir[i].part_id);
                        *out_n = cnt;
                        return MDS_OK;
                    }
                    uint32_t v = base | (w << 6) | mds_ctz64(x);
                    out_vals[cnt++] = v;
                    if (out_next)
                        *out_next = v;
                    x &= x - 1ull;
                }
            }
        }
        mds_part_release_ro(st, dir[i].part_id);
    }
    *out_n = cnt;
    return MDS_OK;
}

int mds_roar_binop(mds_store_t* dst, mds_store_t* other, mds_roar_op_t op)
{
    if (!dst || !other)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    if (dst == other) {
        if (op == MDS_ROAR_OP_XOR || op == MDS_ROAR_OP_ANDNOT)
            return mds_roar_clear(dst);
        return MDS_OK;
    }

    // Snapshot both directories so we can cleanly apply set algebra
    const mds_roar_smeta_t* sb = (const mds_roar_smeta_t*)mds_store_smeta_const(other);
    uint32_t nb = sb->num_containers;
    mds_roar_dir_t* db = NULL;
    if (nb > 0u) {
        db = (mds_roar_dir_t*)malloc((size_t)nb * sizeof(mds_roar_dir_t));
        if (!db)
            return MDS_ERR_OOM;
        memcpy(db, mds_roar_dir_const(other), (size_t)nb * sizeof(mds_roar_dir_t));
    }

    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    int rc = MDS_OK;

    if (op == MDS_ROAR_OP_AND) {
        mds_roar_smeta_t* sa = (mds_roar_smeta_t*)mds_store_smeta(dst);
        uint32_t i = 0u;
        while (i < sa->num_containers) {
            mds_roar_dir_t* d = &mds_roar_dir(dst)[i];
            uint32_t j = 0u;
            if (nb == 0u || !db || !mds_roar_find_hi(db, nb, d->hi, &j)) {
                sa->total_card -= d->card;
                mds_roar_erase_dir(dst, i);
                continue;
            }
            rc = mds_roar_read_container_as_bm(dst, d, ba);
            if (rc == MDS_OK)
                rc = mds_roar_read_container_as_bm(other, &db[j], bb);
            if (rc != MDS_OK)
                break;
            uint32_t card = 0u;
            for (uint32_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++) {
                ba[w] &= bb[w];
                card += mds_popcnt64(ba[w]);
            }
            uint32_t oldc = d->card;
            if (card == 0u) {
                mds_roar_erase_dir(dst, i);
            } else {
                rc = mds_roar_write_bm_to_container(dst, d, ba, card);
                if (rc != MDS_OK)
                    break;
                i++;
            }
            sa = (mds_roar_smeta_t*)mds_store_smeta(dst);
            sa->total_card = sa->total_card - oldc + card;
        }
    } else {
        for (uint32_t j = 0; j < nb && rc == MDS_OK; j++) {
            mds_roar_smeta_t* sa = (mds_roar_smeta_t*)mds_store_smeta(dst);
            uint32_t pos = 0u;
            int found = mds_roar_find_hi(mds_roar_dir_const(dst), sa->num_containers, db[j].hi, &pos);
            rc = mds_roar_read_container_as_bm(other, &db[j], bb);
            if (rc != MDS_OK)
                break;
            if (!found) {
                if (op == MDS_ROAR_OP_ANDNOT)
                    continue;
                uint32_t pid = MDS_INVALID_ID, sidx = 0u;
                rc = mds_roar_alloc_slot(dst, &pid, &sidx);
                if (rc != MDS_OK)
                    break;
                mds_roar_dir_t ent = { db[j].hi, MDS_ROAR_KIND_BITMAP, db[j].card, pid, sidx };
                rc = mds_roar_write_bm_to_container(dst, &ent, bb, db[j].card);
                if (rc != MDS_OK) {
                    mds_roar_free_slot(dst, pid, sidx);
                    break;
                }
                rc = mds_roar_insert_dir(dst, pos, &ent);
                if (rc != MDS_OK) {
                    mds_roar_free_slot(dst, pid, sidx);
                    break;
                }
                ((mds_roar_smeta_t*)mds_store_smeta(dst))->total_card += db[j].card;
            } else {
                mds_roar_dir_t* d = &mds_roar_dir(dst)[pos];
                uint32_t oldc = d->card;
                rc = mds_roar_read_container_as_bm(dst, d, ba);
                if (rc != MDS_OK)
                    break;
                if (op == MDS_ROAR_OP_OR) {
                    for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] |= bb[w];
                } else if (op == MDS_ROAR_OP_XOR) {
                    for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] ^= bb[w];
                } else {
                    for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] &= ~bb[w];
                }
                uint32_t card = 0u;
                for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                    card += mds_popcnt64(ba[w]);
                if (card == 0u) {
                    mds_roar_erase_dir(dst, pos);
                } else {
                    rc = mds_roar_write_bm_to_container(dst, d, ba, card);
                    if (rc != MDS_OK)
                        break;
                }
                mds_roar_smeta_t* sw = (mds_roar_smeta_t*)mds_store_smeta(dst);
                sw->total_card = sw->total_card - oldc + card;
            }
        }
    }

    free(db);
    mds_store_mark_meta_dirty(dst);
    return rc;
}

int mds_roar_binop_card(mds_store_t* a, mds_store_t* b, mds_roar_op_t op, uint64_t* out_card)
{
    if (!a || !b || !out_card)
        return MDS_ERR_INVALID;
    const mds_roar_smeta_t* sa = (const mds_roar_smeta_t*)mds_store_smeta_const(a);
    const mds_roar_smeta_t* sb = (const mds_roar_smeta_t*)mds_store_smeta_const(b);
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);

    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    uint64_t total = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi) {
            if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR || op == MDS_ROAR_OP_ANDNOT)
                total += da[ia].card;
            ia++;
        } else if (da[ia].hi > db[ib].hi) {
            if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR)
                total += db[ib].card;
            ib++;
        } else {
            int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
            if (rc == MDS_OK)
                rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
            if (rc != MDS_OK)
                return rc;
            uint32_t c = 0u;
            if (op == MDS_ROAR_OP_AND) {
                for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] & bb[w]);
            } else if (op == MDS_ROAR_OP_OR) {
                for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] | bb[w]);
            } else if (op == MDS_ROAR_OP_XOR) {
                for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] ^ bb[w]);
            } else {
                for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] & ~bb[w]);
            }
            total += c;
            ia++;
            ib++;
        }
    }
    if (op != MDS_ROAR_OP_AND) {
        for (; ia < sa->num_containers; ia++)
            total += da[ia].card;
    }
    if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR) {
        for (; ib < sb->num_containers; ib++)
            total += db[ib].card;
    }
    *out_card = total;
    return MDS_OK;
}

int mds_roar_intersects(mds_store_t* a, mds_store_t* b, int* out_yes)
{
    if (!a || !b || !out_yes)
        return MDS_ERR_INVALID;
    *out_yes = 0;
    const mds_roar_smeta_t* sa = (const mds_roar_smeta_t*)mds_store_smeta_const(a);
    const mds_roar_smeta_t* sb = (const mds_roar_smeta_t*)mds_store_smeta_const(b);
    if (sa->num_containers == 0u || sb->num_containers == 0u)
        return MDS_OK;
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);
    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi) {
            ia++;
        } else if (da[ia].hi > db[ib].hi) {
            ib++;
        } else {
            int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
            if (rc == MDS_OK)
                rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
            if (rc != MDS_OK)
                return rc;
            for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++) {
                if ((ba[w] & bb[w]) != 0ull) {
                    *out_yes = 1;
                    return MDS_OK;
                }
            }
            ia++;
            ib++;
        }
    }
    return MDS_OK;
}

int mds_roar_is_subset(mds_store_t* a, mds_store_t* b, int* out_yes)
{
    if (!a || !b || !out_yes)
        return MDS_ERR_INVALID;
    *out_yes = 0;
    const mds_roar_smeta_t* sa = (const mds_roar_smeta_t*)mds_store_smeta_const(a);
    const mds_roar_smeta_t* sb = (const mds_roar_smeta_t*)mds_store_smeta_const(b);
    if (sa->total_card > sb->total_card || sa->num_containers > sb->num_containers)
        return MDS_OK;
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);
    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi)
            return MDS_OK;
        if (da[ia].hi > db[ib].hi) {
            ib++;
            continue;
        }
        if (da[ia].card > db[ib].card)
            return MDS_OK;
        int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
        if (rc == MDS_OK)
            rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
        if (rc != MDS_OK)
            return rc;
        for (size_t w = 0; w < MDS_ROAR_BITMAP_WORDS; w++) {
            if ((ba[w] & ~bb[w]) != 0ull)
                return MDS_OK;
        }
        ia++;
        ib++;
    }
    if (ia == sa->num_containers)
        *out_yes = 1;
    return MDS_OK;
}
