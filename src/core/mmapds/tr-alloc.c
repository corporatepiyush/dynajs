#include "tr-alloc.h"

// 8-byte block header immediately preceding every allocated or free block
typedef struct {
    uint32_t size_and_flags;
    uint32_t user_len;
} tr_blk_hdr_t;

#define TR_BLK_FREE_BIT (1u << 31)
#define TR_BLK_SIZE_MASK (~TR_BLK_FREE_BIT)
#define TR_BLK_ALIGN 16u

static uint32_t tr_align16(uint32_t n)
{
    return (n + (TR_BLK_ALIGN - 1u)) & ~(TR_BLK_ALIGN - 1u);
}

static int tr_class_index(uint32_t total_bytes)
{
    if (total_bytes <= 16u)
        return 0;
    if (total_bytes <= 32u)
        return 1;
    if (total_bytes <= 64u)
        return 2;
    if (total_bytes <= 128u)
        return 3;
    if (total_bytes <= 256u)
        return 4;
    if (total_bytes <= 512u)
        return 5;
    if (total_bytes <= 1024u)
        return 6;
    if (total_bytes <= 2048u)
        return 7;
    if (total_bytes <= 4096u)
        return 8;
    return -1;
}

static uint32_t tr_class_bytes(int cls)
{
    return 16u << (uint32_t)cls;
}

void tr_palloc_init(void* part_base, uint32_t part_size)
{
    tr_palloc_hdr_t* h = (tr_palloc_hdr_t*)part_base;
    memset(h, 0, sizeof(*h));
    h->magic = TR_ALLOC_MAGIC;
    h->part_size = part_size;
    h->bump_off = (uint32_t)sizeof(tr_palloc_hdr_t);
    h->large_free_head = 0u;
    for (uint32_t i = 0; i < TR_ALLOC_CLASSES; i++)
        h->free_heads[i] = 0u;
}

static int tr_palloc_hdr_ok(const tr_palloc_hdr_t* h)
{
    return h->magic == TR_ALLOC_MAGIC && h->part_size >= TR_MIN_PART_SIZE
        && h->part_size <= TR_MAX_PART_SIZE && tr_is_pow2_u32(h->part_size);
}

uint32_t tr_palloc_alloc(void* part_base, uint32_t len)
{
    tr_palloc_hdr_t* h = (tr_palloc_hdr_t*)part_base;
    if (!tr_palloc_hdr_ok(h) || len > h->part_size - (uint32_t)sizeof(tr_palloc_hdr_t) - (uint32_t)sizeof(tr_blk_hdr_t))
        return 0u;
    uint32_t ps = h->part_size;
    uint32_t need = tr_align16(len + (uint32_t)sizeof(tr_blk_hdr_t));
    if (need < TR_BLK_ALIGN)
        need = TR_BLK_ALIGN;

    int cls = tr_class_index(need);
    uint8_t* base = (uint8_t*)part_base;

    // 1. O(1) pop from segregated size-class free list
    if (cls >= 0) {
        uint32_t blk_sz = tr_class_bytes(cls);
        uint32_t head = h->free_heads[cls];
        if (head >= sizeof(tr_palloc_hdr_t) && head <= ps - blk_sz) {
            tr_blk_hdr_t* b = (tr_blk_hdr_t*)(void*)(base + head);
            h->free_heads[cls] = b->user_len;
            b->size_and_flags = blk_sz;
            b->user_len = len;
            h->live_bytes += len;
            h->live_blocks++;
            return head + (uint32_t)sizeof(tr_blk_hdr_t);
        }
        need = blk_sz;
    } else {
        // 2. First-fit from coalesced large free list (bounded against corrupt cycles)
        uint32_t prev = 0u;
        uint32_t cur = h->large_free_head;
        uint32_t max_steps = ps / TR_BLK_ALIGN;
        for (uint32_t steps = 0u; steps < max_steps && cur >= sizeof(tr_palloc_hdr_t) && cur <= ps - sizeof(tr_blk_hdr_t);
             steps++) {
            tr_blk_hdr_t* b = (tr_blk_hdr_t*)(void*)(base + cur);
            uint32_t bsz = b->size_and_flags & TR_BLK_SIZE_MASK;
            uint32_t next = b->user_len;
            if (bsz < TR_BLK_ALIGN || bsz > ps - cur)
                break;
            if (bsz >= need) {
                uint32_t rem = bsz - need;
                if (rem >= 32u) {
                    uint32_t r_off = cur + need;
                    tr_blk_hdr_t* rb = (tr_blk_hdr_t*)(void*)(base + r_off);
                    rb->size_and_flags = rem | TR_BLK_FREE_BIT;
                    rb->user_len = next;
                    if (prev == 0u)
                        h->large_free_head = r_off;
                    else
                        ((tr_blk_hdr_t*)(void*)(base + prev))->user_len = r_off;
                    bsz = need;
                } else {
                    if (prev == 0u)
                        h->large_free_head = next;
                    else
                        ((tr_blk_hdr_t*)(void*)(base + prev))->user_len = next;
                }
                b->size_and_flags = bsz;
                b->user_len = len;
                h->live_bytes += len;
                h->live_blocks++;
                return cur + (uint32_t)sizeof(tr_blk_hdr_t);
            }
            prev = cur;
            cur = next;
        }
    }

    // 3. Bump allocate from fresh partition tail
    if (h->bump_off < sizeof(tr_palloc_hdr_t) || h->bump_off > ps || need > ps - h->bump_off)
        return 0u;
    uint32_t off = h->bump_off;
    h->bump_off += need;
    tr_blk_hdr_t* b = (tr_blk_hdr_t*)(void*)(base + off);
    b->size_and_flags = need;
    b->user_len = len;
    h->live_bytes += len;
    h->live_blocks++;
    return off + (uint32_t)sizeof(tr_blk_hdr_t);
}

void tr_palloc_free(void* part_base, uint32_t off)
{
    tr_palloc_hdr_t* h = (tr_palloc_hdr_t*)part_base;
    if (!tr_palloc_hdr_ok(h) || off < sizeof(tr_palloc_hdr_t) + sizeof(tr_blk_hdr_t) || off > h->part_size)
        return;
    uint32_t ps = h->part_size;
    uint32_t blk_off = off - (uint32_t)sizeof(tr_blk_hdr_t);
    uint8_t* base = (uint8_t*)part_base;
    tr_blk_hdr_t* b = (tr_blk_hdr_t*)(void*)(base + blk_off);
    if ((b->size_and_flags & TR_BLK_FREE_BIT) != 0)
        return;
    uint32_t bsz = b->size_and_flags & TR_BLK_SIZE_MASK;
    if (bsz < TR_BLK_ALIGN || bsz > ps - blk_off)
        return;
    uint32_t ulen = b->user_len;
    if (h->live_bytes >= ulen)
        h->live_bytes -= ulen;
    if (h->live_blocks > 0)
        h->live_blocks--;

    int cls = tr_class_index(bsz);
    if (cls >= 0 && bsz == tr_class_bytes(cls)) {
        b->size_and_flags = bsz | TR_BLK_FREE_BIT;
        b->user_len = h->free_heads[cls];
        h->free_heads[cls] = blk_off;
        return;
    }

    // Address-ordered insertion + adjacent coalescing for large blocks (bounded against corrupt cycles)
    uint32_t prev = 0u;
    uint32_t cur = h->large_free_head;
    uint32_t max_steps = ps / TR_BLK_ALIGN;
    for (uint32_t steps = 0u; steps < max_steps && cur >= sizeof(tr_palloc_hdr_t) && cur <= ps - sizeof(tr_blk_hdr_t)
         && cur < blk_off;
         steps++) {
        uint32_t next = ((tr_blk_hdr_t*)(void*)(base + cur))->user_len;
        if (next != 0u && next <= cur) {
            cur = 0u;
            break;
        }
        prev = cur;
        cur = next;
    }
    if (cur != 0u && (cur < sizeof(tr_palloc_hdr_t) || cur > ps - sizeof(tr_blk_hdr_t)))
        cur = 0u;
    b->size_and_flags = bsz | TR_BLK_FREE_BIT;
    b->user_len = cur;

    // Coalesce with next block if immediately adjacent
    if (cur != 0u && blk_off + bsz == cur) {
        tr_blk_hdr_t* nb = (tr_blk_hdr_t*)(void*)(base + cur);
        uint32_t nsz = nb->size_and_flags & TR_BLK_SIZE_MASK;
        if (nsz >= TR_BLK_ALIGN && nsz <= ps - cur) {
            bsz += nsz;
            b->size_and_flags = bsz | TR_BLK_FREE_BIT;
            b->user_len = nb->user_len;
        }
    }
    // Coalesce with prev block if immediately adjacent
    if (prev != 0u) {
        tr_blk_hdr_t* pb = (tr_blk_hdr_t*)(void*)(base + prev);
        uint32_t psz = pb->size_and_flags & TR_BLK_SIZE_MASK;
        if (psz >= TR_BLK_ALIGN && psz <= ps - prev && prev + psz == blk_off) {
            pb->size_and_flags = (psz + bsz) | TR_BLK_FREE_BIT;
            pb->user_len = b->user_len;
            return;
        }
        pb->user_len = blk_off;
    } else {
        h->large_free_head = blk_off;
    }
}

void* tr_palloc_ptr(void* part_base, uint32_t off, uint32_t* out_len)
{
    const tr_palloc_hdr_t* h = (const tr_palloc_hdr_t*)part_base;
    if (!tr_palloc_hdr_ok(h) || off < sizeof(tr_palloc_hdr_t) + sizeof(tr_blk_hdr_t) || off > h->part_size)
        return NULL;
    uint8_t* base = (uint8_t*)part_base;
    const tr_blk_hdr_t* b = (const tr_blk_hdr_t*)(const void*)(base + off - sizeof(tr_blk_hdr_t));
    if ((b->size_and_flags & TR_BLK_FREE_BIT) != 0)
        return NULL;
    if (b->user_len > h->part_size - off)
        return NULL;
    if (out_len)
        *out_len = b->user_len;
    return base + off;
}

const void* tr_palloc_ptr_const(const void* part_base, uint32_t off, uint32_t* out_len)
{
    const tr_palloc_hdr_t* h = (const tr_palloc_hdr_t*)part_base;
    if (!tr_palloc_hdr_ok(h) || off < sizeof(tr_palloc_hdr_t) + sizeof(tr_blk_hdr_t) || off > h->part_size)
        return NULL;
    const uint8_t* base = (const uint8_t*)part_base;
    const tr_blk_hdr_t* b = (const tr_blk_hdr_t*)(const void*)(base + off - sizeof(tr_blk_hdr_t));
    if ((b->size_and_flags & TR_BLK_FREE_BIT) != 0)
        return NULL;
    if (b->user_len > h->part_size - off)
        return NULL;
    if (out_len)
        *out_len = b->user_len;
    return base + off;
}

uint32_t tr_palloc_live_bytes(const void* part_base)
{
    const tr_palloc_hdr_t* h = (const tr_palloc_hdr_t*)part_base;
    return (h->magic == TR_ALLOC_MAGIC) ? h->live_bytes : 0u;
}

uint32_t tr_palloc_live_blocks(const void* part_base)
{
    const tr_palloc_hdr_t* h = (const tr_palloc_hdr_t*)part_base;
    return (h->magic == TR_ALLOC_MAGIC) ? h->live_blocks : 0u;
}
