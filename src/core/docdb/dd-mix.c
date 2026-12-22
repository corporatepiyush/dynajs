#include "dd-mix.h"
#include "dd-catalog.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint32_t magic;
    uint32_t nkeys;
    uint32_t prev_p1;
    uint32_t next_p1;
    uint32_t data_top;
    uint32_t dead_bytes;
    uint64_t total_postings;
} mix_leaf_hdr_t;

_Static_assert(sizeof(mix_leaf_hdr_t) == 32, "mix_leaf_hdr_t must be 32 bytes");

typedef struct {
    uint64_t prefix_be;
    // SINGLE: docno; SMALL: off; ROAR: off to mix_roar_ref_t
    uint32_t post_val;
    // exact cardinality for all 3 tiers
    uint32_t post_card;
    // 0 when klen <= 8 inline in prefix_be; supports up to 16 MiB partitions
    uint32_t key_off;
    // actual key length (or 12 when DD_MIX_FLAG_BLOB)
    uint16_t key_len;
    uint8_t post_tag;
    uint8_t flags;
} mix_lslot_t;

_Static_assert(sizeof(mix_lslot_t) == 24, "mix_lslot_t must be 24 bytes");

typedef struct {
    uint32_t magic;
    uint32_t nkeys;
    uint32_t data_top;
    uint32_t dead_bytes;
    uint32_t child0_p1;
    uint32_t pad0;
    uint64_t child0_postings;
    uint64_t total_postings;
} mix_int_hdr_t;

_Static_assert(sizeof(mix_int_hdr_t) == 40, "mix_int_hdr_t must be 40 bytes");

typedef struct {
    uint64_t prefix_be;
    uint64_t child_postings;
    uint32_t child_p1;
    uint32_t key_off;
    // bits 0..14 = len, bit 15 = DD_MIX_FLAG_BLOB
    uint16_t key_len_flags;
    uint16_t pad;
} mix_islot_t;

_Static_assert(sizeof(mix_islot_t) == 32, "mix_islot_t must be 32 bytes");

#define MIX_ISLOT_BLOB_BIT 0x8000u
#define MIX_ISLOT_LEN_MASK 0x7FFFu

typedef struct {
    uint32_t head_p1;
    uint32_t head_off;
    uint32_t total_bytes;
} mix_chunk_ref_t;

_Static_assert(sizeof(mix_chunk_ref_t) == 12, "mix_chunk_ref_t must be 12 bytes");

typedef struct {
    uint32_t magic;
    uint32_t used;
    uint32_t dead_bytes;
    uint32_t flags;
} mix_chunk_part_hdr_t;

_Static_assert(sizeof(mix_chunk_part_hdr_t) == 16, "mix_chunk_part_hdr_t must be 16 bytes");

typedef struct {
    uint32_t next_p1;
    uint32_t next_off;
    uint32_t chunk_len;
} mix_chunk_hdr_t;

_Static_assert(sizeof(mix_chunk_hdr_t) == 12, "mix_chunk_hdr_t must be 12 bytes");

typedef struct {
    uint64_t hash;
    uint64_t prefix_be;
    size_t koff;
    uint32_t klen;
    dyn_roar_t add;
    dyn_roar_t del;
} mix_l0_ent_t;

typedef struct {
    uint32_t pid;
    // -1 for child0, 0..nkeys-1 for islot[cidx]
    int32_t cidx;
} mix_path_step_t;

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t flags;
    uint32_t pad0;
} mix_fence_hdr_t;

_Static_assert(sizeof(mix_fence_hdr_t) == 16, "mix_fence_hdr_t must be 16 bytes");

typedef struct {
    uint64_t prefix_be;
    uint32_t leaf_pid;
    // bit 0 = klen > 8, bit 1 = leaf is empty
    uint32_t flags;
} mix_fence_ent_t;

_Static_assert(sizeof(mix_fence_ent_t) == 16, "mix_fence_ent_t must be 16 bytes");

struct dd_mix {
    ddmx_store_t* st;
    char* dir_path;
    char* parent_dir;
    mix_l0_ent_t* l0;
    // 0 = empty, else (idx + 1)
    uint32_t* l0_ht;
    // cached sorted L0 entry indices
    uint32_t* l0_ord;
    uint8_t* l0_pool;
    size_t l0_pool_n;
    size_t l0_pool_cap;
    int64_t l0_delta_entries;
    uint32_t part_size;
    uint32_t max_inline_key;
    uint32_t max_inline_varint;
    uint32_t l0_count;
    uint32_t l0_cap;
    uint32_t l0_ht_cap;
    uint32_t l0_ord_cap;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t unlink_on_close;
    uint8_t l0_sorted_valid;
    uint8_t fence_dirty;
    uint8_t pad0[3];
};

static inline uint32_t mix_align4(uint32_t x)
{
    return (x + 3u) & ~3u;
}

static inline dd_mix_smeta_t* mix_smeta(dd_mix_t* mx)
{
    return (dd_mix_smeta_t*)ddmx_store_smeta(mx->st);
}

static inline const dd_mix_smeta_t* mix_smeta_const(const dd_mix_t* mx)
{
    return (const dd_mix_smeta_t*)ddmx_store_smeta_const(mx->st);
}

static inline uint64_t mix_prefix_be(const uint8_t* k, uint32_t len)
{
    if (__builtin_expect(len >= 8u, 1)) {
        uint64_t w;
        memcpy(&w, k, 8u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        return w;
#else
        return __builtin_bswap64(w);
#endif
    }
    uint64_t r = 0u;
    if (len >= 4u) {
        uint32_t lo;
        memcpy(&lo, k, 4u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        r = (uint64_t)lo << 32;
#else
        r = (uint64_t)__builtin_bswap32(lo) << 32;
#endif
        if (len >= 6u) {
            r |= ((uint64_t)k[4] << 24) | ((uint64_t)k[5] << 16);
            if (len == 7u)
                r |= (uint64_t)k[6] << 8;
        } else if (len == 5u) {
            r |= (uint64_t)k[4] << 24;
        }
    } else if (len >= 2u) {
        r = ((uint64_t)k[0] << 56) | ((uint64_t)k[1] << 48);
        if (len == 3u)
            r |= (uint64_t)k[2] << 40;
    } else if (len == 1u) {
        r = (uint64_t)k[0] << 56;
    }
    return r;
}

static inline void mix_unpack_prefix(uint64_t p, uint8_t out[8])
{
    out[0] = (uint8_t)(p >> 56);
    out[1] = (uint8_t)(p >> 48);
    out[2] = (uint8_t)(p >> 40);
    out[3] = (uint8_t)(p >> 32);
    out[4] = (uint8_t)(p >> 24);
    out[5] = (uint8_t)(p >> 16);
    out[6] = (uint8_t)(p >> 8);
    out[7] = (uint8_t)p;
}

static inline uint64_t mix_hash_bytes(const uint8_t* p, uint32_t n)
{
    return ddmx_hash_bytes(p, (size_t)n);
}

static inline int mix_cmp_exact(const uint8_t* a, uint32_t na, const uint8_t* b, uint32_t nb)
{
    uint32_t m = na < nb ? na : nb;
    if (m) {
        int c = memcmp(a, b, m);
        if (c)
            return c;
    }
    return na < nb ? -1 : (na > nb ? 1 : 0);
}

// Prefix-bound compare matching dd-index.c ix_cmp_bound: key starting with bound compares 0
static inline int mix_cmp_bound(const uint8_t* a, uint32_t na, const uint8_t* b, uint32_t nb)
{
    uint32_t m = na < nb ? na : nb;
    if (m) {
        int c = memcmp(a, b, m);
        if (c)
            return c;
    }
    return na < nb ? -1 : 0;
}

// Chunked blob/posting storage inside MDS_PART_IX_POST / MDS_PART_IX_BLOB partitions
static int mix_chunk_write(dd_mix_t* mx, uint32_t* active_p1, uint32_t magic, const uint8_t* data, uint32_t len,
    mix_chunk_ref_t* out_ref)
{
    out_ref->head_p1 = 0u;
    out_ref->head_off = 0u;
    out_ref->total_bytes = len;
    if (len == 0u)
        return DDMX_OK;

    uint32_t max_chunk = mx->part_size - (uint32_t)sizeof(mix_chunk_part_hdr_t) - (uint32_t)sizeof(mix_chunk_hdr_t);
    max_chunk &= ~3u;
    // Write chunks in reverse order so each chunk knows (next_p1, next_off) immediately!
    uint32_t next_p1 = 0u, next_off = 0u;
    uint32_t rem = len;
    while (rem > 0u) {
        uint32_t take = rem > max_chunk ? max_chunk : rem;
        uint32_t start = rem - take;
        uint32_t need = (uint32_t)sizeof(mix_chunk_hdr_t) + mix_align4(take);

        uint32_t pid = 0u;
        void* ptr = NULL;
        if (*active_p1 != 0u) {
            pid = *active_p1 - 1u;
            if (ddmx_part_acquire_rw(mx->st, pid, &ptr) == DDMX_OK) {
                mix_chunk_part_hdr_t* ph = (mix_chunk_part_hdr_t*)ptr;
                if (ph->used + need > mx->part_size) {
                    ddmx_part_release_rw(mx->st, pid, 0);
                    ptr = NULL;
                }
            } else {
                ptr = NULL;
            }
        }
        if (!ptr) {
            int rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &pid);
            if (rc != DDMX_OK)
                return rc;
            rc = ddmx_part_acquire_rw(mx->st, pid, &ptr);
            if (rc != DDMX_OK) {
                (void)ddmx_part_free(mx->st, pid);
                return rc;
            }
            mix_chunk_part_hdr_t* ph = (mix_chunk_part_hdr_t*)ptr;
            ph->magic = magic;
            ph->used = (uint32_t)sizeof(mix_chunk_part_hdr_t);
            ph->dead_bytes = 0u;
            ph->flags = 0u;
            *active_p1 = pid + 1u;
            ddmx_store_mark_meta_dirty(mx->st);
        }

        mix_chunk_part_hdr_t* ph = (mix_chunk_part_hdr_t*)ptr;
        uint32_t off = ph->used;
        mix_chunk_hdr_t* ch = (mix_chunk_hdr_t*)(void*)((uint8_t*)ptr + off);
        ch->next_p1 = next_p1;
        ch->next_off = next_off;
        ch->chunk_len = take;
        memcpy((uint8_t*)ptr + off + sizeof(mix_chunk_hdr_t), data + start, take);
        ph->used = off + need;
        ddmx_part_set_used(mx->st, pid, ph->used);
        ddmx_part_release_rw(mx->st, pid, 1);

        next_p1 = pid + 1u;
        next_off = off;
        rem = start;
    }
    out_ref->head_p1 = next_p1;
    out_ref->head_off = next_off;
    return DDMX_OK;
}

static int mix_chunk_read(dd_mix_t* mx, uint32_t magic, mix_chunk_ref_t ref, uint8_t** out_buf)
{
    *out_buf = NULL;
    if (ref.total_bytes == 0u)
        return DDMX_OK;
    uint8_t* buf = (uint8_t*)malloc(ref.total_bytes);
    if (!buf)
        return DDMX_ERR_OOM;
    uint32_t cur_p1 = ref.head_p1, cur_off = ref.head_off;
    uint32_t got = 0u;
    uint32_t hops = 0u;
    uint32_t max_hops = ref.total_bytes + 1u;
    while (cur_p1 != 0u && got < ref.total_bytes) {
        if (++hops > max_hops) {
            free(buf);
            return DDMX_ERR_CORRUPT;
        }
        uint32_t pid = cur_p1 - 1u;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK) {
            free(buf);
            return rc;
        }
        const mix_chunk_part_hdr_t* ph = (const mix_chunk_part_hdr_t*)ptr;
        if (ph->magic != magic || cur_off < sizeof(*ph) || cur_off + sizeof(mix_chunk_hdr_t) > mx->part_size) {
            ddmx_part_release_ro(mx->st, pid);
            free(buf);
            return DDMX_ERR_CORRUPT;
        }
        const mix_chunk_hdr_t* ch = (const mix_chunk_hdr_t*)(const void*)((const uint8_t*)ptr + cur_off);
        if (ch->chunk_len == 0u || ch->chunk_len > ref.total_bytes - got
            || cur_off + sizeof(*ch) + ch->chunk_len > mx->part_size) {
            ddmx_part_release_ro(mx->st, pid);
            free(buf);
            return DDMX_ERR_CORRUPT;
        }
        memcpy(buf + got, (const uint8_t*)ptr + cur_off + sizeof(*ch), ch->chunk_len);
        got += ch->chunk_len;
        cur_p1 = ch->next_p1;
        cur_off = ch->next_off;
        ddmx_part_release_ro(mx->st, pid);
    }
    if (got != ref.total_bytes || cur_p1 != 0u) {
        free(buf);
        return DDMX_ERR_CORRUPT;
    }
    *out_buf = buf;
    return DDMX_OK;
}

static void mix_chunk_mark_dead(dd_mix_t* mx, mix_chunk_ref_t ref)
{
    uint32_t cur_p1 = ref.head_p1, cur_off = ref.head_off;
    while (cur_p1 != 0u) {
        uint32_t pid = cur_p1 - 1u;
        void* ptr = NULL;
        if (ddmx_part_acquire_rw(mx->st, pid, &ptr) != DDMX_OK)
            break;
        mix_chunk_part_hdr_t* ph = (mix_chunk_part_hdr_t*)ptr;
        const mix_chunk_hdr_t* ch = (const mix_chunk_hdr_t*)(const void*)((const uint8_t*)ptr + cur_off);
        uint32_t np1 = ch->next_p1, noff = ch->next_off;
        ph->dead_bytes += (uint32_t)sizeof(mix_chunk_hdr_t) + mix_align4(ch->chunk_len);
        ddmx_part_release_rw(mx->st, pid, 1);
        cur_p1 = np1;
        cur_off = noff;
    }
}

// Roaring encode/decode to/from flat byte buffer
typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
    int oom;
} mix_buf_t;

static int mix_sink_write(void* ctx, const uint8_t* data, size_t n)
{
    mix_buf_t* b = (mix_buf_t*)ctx;
    if (n > SIZE_MAX - b->n) {
        b->oom = 1;
        return -1;
    }
    size_t need = b->n + n;
    if (need > b->cap) {
        size_t nc = b->cap ? b->cap : 128u;
        while (nc < need) {
            if (nc > SIZE_MAX / 2u) {
                nc = need;
                break;
            }
            nc <<= 1;
        }
        uint8_t* np = (uint8_t*)realloc(b->p, nc);
        if (!np) {
            b->oom = 1;
            return -1;
        }
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
    return 0;
}

typedef struct {
    const uint8_t* p;
    size_t pos;
    size_t len;
} mix_src_t;

static int mix_src_read(void* ctx, uint8_t* out, size_t n)
{
    mix_src_t* s = (mix_src_t*)ctx;
    if (n > s->len - s->pos)
        return -1;
    memcpy(out, s->p + s->pos, n);
    s->pos += n;
    return 0;
}

static size_t mix_src_left(void* ctx)
{
    const mix_src_t* s = (const mix_src_t*)ctx;
    return s->len - s->pos;
}

static int mix_src_charge(void* ctx, uint64_t n)
{
    (void)ctx;
    return n <= (512ull * 1024ull * 1024ull) ? 0 : -1;
}

static int mix_roar_to_buf(const dyn_roar_t* r, mix_buf_t* out)
{
    out->p = NULL;
    out->n = 0u;
    out->cap = 0u;
    out->oom = 0;
    dyn_ds_sink sink = { out, mix_sink_write };
    if (dyn_roar_encode(r, &sink) < 0) {
        free(out->p);
        out->p = NULL;
        out->n = 0u;
        return out->oom ? DDMX_ERR_OOM : DDMX_ERR_IO;
    }
    return DDMX_OK;
}

static int mix_roar_from_buf(const uint8_t* buf, size_t len, dyn_roar_t* out)
{
    memset(out, 0, sizeof(*out));
    mix_src_t src = { buf, 0u, len };
    dyn_ds_source s = { &src, mix_src_read, mix_src_left, mix_src_charge };
    int rc = dyn_roar_decode(out, &s);
    if (rc == -2)
        return DDMX_ERR_OOM;
    if (rc < 0)
        return DDMX_ERR_CORRUPT;
    return DDMX_OK;
}

static uint16_t mix_rd16le(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t mix_rd32le(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Zero-allocation membership test directly on encoded dyn_roar wire bytes
static int mix_roar_buf_has(const uint8_t* buf, size_t len, uint32_t docno)
{
    if (len < 4u)
        return 0;
    uint32_t n = mix_rd32le(buf);
    uint16_t hi = (uint16_t)(docno >> 16);
    uint16_t lo = (uint16_t)(docno & 0xFFFFu);
    size_t pos = 4u;
    for (uint32_t i = 0u; i < n; i++) {
        if (pos + 7u > len)
            return 0;
        uint16_t key = mix_rd16le(buf + pos);
        uint8_t tp = buf[pos + 2u];
        uint32_t card = mix_rd32le(buf + pos + 3u);
        pos += 7u;
        size_t pay = 0u;
        if (tp == DYN_ROAR_ARR) {
            if (card == 0u || card > DYN_ROAR_ARR_MAX)
                return 0;
            pay = (size_t)card * 2u;
        } else if (tp == DYN_ROAR_BMP)
            pay = (size_t)DYN_ROAR_WORDS * 8u;
        else if (tp == DYN_ROAR_FULL)
            pay = 0u;
        else
            return 0;
        if (pay > len - pos)
            return 0;
        if (key > hi)
            return 0;
        if (key == hi) {
            if (tp == DYN_ROAR_FULL)
                return 1;
            if (tp == DYN_ROAR_BMP) {
                uint32_t widx = (uint32_t)(lo >> 6);
                uint32_t bit = (uint32_t)(lo & 63u);
                const uint8_t* wp = buf + pos + (size_t)widx * 8u;
                uint64_t word = (uint64_t)mix_rd32le(wp) | ((uint64_t)mix_rd32le(wp + 4u) << 32);
                return (word & (1ull << bit)) != 0ull ? 1 : 0;
            }
            const uint8_t* arr = buf + pos;
            uint32_t l = 0u, r = card;
            while (l < r) {
                uint32_t m = l + ((r - l) >> 1);
                uint16_t v = mix_rd16le(arr + (size_t)m * 2u);
                if (v < lo)
                    l = m + 1u;
                else if (v > lo)
                    r = m;
                else
                    return 1;
            }
            return 0;
        }
        pos += pay;
    }
    return 0;
}

// LEB128 delta-packed inline postings for medium cardinality (17..256 docs)
static inline int mix_leb128_put(uint32_t v, uint8_t* dst, uint32_t cap, uint32_t* pos)
{
    do {
        if (*pos >= cap)
            return 0;
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v != 0u)
            b |= 0x80u;
        dst[(*pos)++] = b;
    } while (v != 0u);
    return 1;
}

static inline int mix_leb128_get(const uint8_t* src, uint32_t len, uint32_t* pos, uint32_t* out)
{
    uint32_t res = 0u;
    uint32_t shift = 0u;
    for (;;) {
        if (*pos >= len || shift >= 35u)
            return 0;
        uint8_t b = src[(*pos)++];
        if (shift == 28u && (b & 0xF0u) != 0u)
            return 0;
        res |= (uint32_t)(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0u) {
            *out = res;
            return 1;
        }
        shift += 7u;
    }
}

static int mix_varint_encode(const dyn_roar_t* post, uint32_t card, uint8_t* dst, uint32_t cap, uint16_t* out_len)
{
    if (card == 0u || card > DD_MIX_VARINT_MAX)
        return 0;
    uint32_t docs[DD_MIX_VARINT_MAX];
    dyn_roar_fill(post, docs);
    uint32_t pos = 0u;
    if (!mix_leb128_put(docs[0], dst, cap, &pos))
        return 0;
    uint32_t prev = docs[0];
    for (uint32_t i = 1u; i < card; i++) {
        if (docs[i] <= prev)
            return 0;
        uint32_t delta = docs[i] - prev - 1u;
        if (!mix_leb128_put(delta, dst, cap, &pos))
            return 0;
        prev = docs[i];
    }
    if (pos == 0u || pos > UINT16_MAX)
        return 0;
    *out_len = (uint16_t)pos;
    return 1;
}

static int mix_varint_or_into(const uint8_t* p, uint32_t avail, uint32_t card, dyn_roar_t* out)
{
    if (card == 0u || card > DD_MIX_VARINT_MAX || avail < 2u)
        return DDMX_ERR_CORRUPT;
    uint16_t blen = 0u;
    memcpy(&blen, p, 2u);
    if (blen == 0u || (uint32_t)blen > avail - 2u)
        return DDMX_ERR_CORRUPT;
    const uint8_t* data = p + 2u;
    uint32_t pos = 0u;
    uint32_t cur = 0u;
    if (!mix_leb128_get(data, blen, &pos, &cur))
        return DDMX_ERR_CORRUPT;
    if (dyn_roar_add(out, cur) < 0)
        return DDMX_ERR_OOM;
    for (uint32_t i = 1u; i < card; i++) {
        uint32_t delta = 0u;
        if (!mix_leb128_get(data, blen, &pos, &delta))
            return DDMX_ERR_CORRUPT;
        if (cur == UINT32_MAX || delta > UINT32_MAX - 1u - cur)
            return DDMX_ERR_CORRUPT;
        cur += delta + 1u;
        if (dyn_roar_add(out, cur) < 0)
            return DDMX_ERR_OOM;
    }
    return pos == blen ? DDMX_OK : DDMX_ERR_CORRUPT;
}

static int mix_varint_has_doc(const uint8_t* p, uint32_t avail, uint32_t card, uint32_t docno)
{
    if (card == 0u || card > DD_MIX_VARINT_MAX || avail < 2u)
        return 0;
    uint16_t blen = 0u;
    memcpy(&blen, p, 2u);
    if (blen == 0u || (uint32_t)blen > avail - 2u)
        return 0;
    const uint8_t* data = p + 2u;
    uint32_t pos = 0u;
    uint32_t cur = 0u;
    if (!mix_leb128_get(data, blen, &pos, &cur))
        return 0;
    if (cur == docno)
        return 1;
    if (cur > docno)
        return 0;
    for (uint32_t i = 1u; i < card; i++) {
        uint32_t delta = 0u;
        if (!mix_leb128_get(data, blen, &pos, &delta))
            return 0;
        if (cur == UINT32_MAX || delta > UINT32_MAX - 1u - cur)
            return 0;
        cur += delta + 1u;
        if (cur == docno)
            return 1;
        if (cur > docno)
            return 0;
    }
    return 0;
}

static int mix_varint_validate(const uint8_t* p, uint32_t avail, uint32_t card)
{
    if (card <= DD_MIX_SMALL_MAX || card > DD_MIX_VARINT_MAX || avail < 2u)
        return 0;
    uint16_t blen = 0u;
    memcpy(&blen, p, 2u);
    if (blen == 0u || (uint32_t)blen > avail - 2u)
        return 0;
    const uint8_t* data = p + 2u;
    uint32_t pos = 0u;
    uint32_t cur = 0u;
    if (!mix_leb128_get(data, blen, &pos, &cur))
        return 0;
    for (uint32_t i = 1u; i < card; i++) {
        uint32_t delta = 0u;
        if (!mix_leb128_get(data, blen, &pos, &delta))
            return 0;
        if (cur == UINT32_MAX || delta > UINT32_MAX - 1u - cur)
            return 0;
        cur += delta + 1u;
    }
    return pos == blen ? 1 : 0;
}

// Read key bytes of a leaf/internal slot (uses stack buffer when <= 8 B, else pinned pointer or heap blob)
static int mix_slot_get_key(dd_mix_t* mx, const uint8_t* page, uint64_t prefix_be, uint32_t key_off,
    uint16_t key_len, int is_blob, uint8_t stk[8], const uint8_t** out_ptr, uint32_t* out_len, uint8_t** out_heap)
{
    *out_heap = NULL;
    if (!is_blob) {
        if (key_len <= 8u) {
            mix_unpack_prefix(prefix_be, stk);
            *out_ptr = stk;
            *out_len = key_len;
            return DDMX_OK;
        }
        if (key_off > mx->part_size || (uint32_t)key_len > mx->part_size - key_off)
            return DDMX_ERR_CORRUPT;
        *out_ptr = page + key_off;
        *out_len = key_len;
        return DDMX_OK;
    }
    if (key_off > mx->part_size || sizeof(mix_chunk_ref_t) > mx->part_size - key_off)
        return DDMX_ERR_CORRUPT;
    mix_chunk_ref_t ref;
    memcpy(&ref, page + key_off, sizeof(ref));
    uint8_t* heap = NULL;
    int rc = mix_chunk_read(mx, DD_MIX_BLOB_MAGIC, ref, &heap);
    if (rc != DDMX_OK)
        return rc;
    *out_ptr = heap;
    *out_len = ref.total_bytes;
    *out_heap = heap;
    return DDMX_OK;
}

static int mix_cmp_slot_key(dd_mix_t* mx, const uint8_t* page, uint64_t prefix_be, uint32_t key_off,
    uint16_t key_len, int is_blob, const uint8_t* q, uint32_t qlen, uint64_t qpre, int bound_mode)
{
    if (!bound_mode) {
        if (prefix_be != qpre)
            return prefix_be < qpre ? -1 : 1;
        if (!is_blob && key_len <= 8u && qlen <= 8u)
            return key_len < qlen ? -1 : (key_len > qlen ? 1 : 0);
    } else if (qlen >= 8u && prefix_be != qpre) {
        return prefix_be < qpre ? -1 : 1;
    }
    uint8_t stk[8];
    const uint8_t* kp = NULL;
    uint32_t kl = 0u;
    uint8_t* heap = NULL;
    if (mix_slot_get_key(mx, page, prefix_be, key_off, key_len, is_blob, stk, &kp, &kl, &heap) != DDMX_OK)
        return -1;
    int c = bound_mode ? mix_cmp_bound(kp, kl, q, qlen) : mix_cmp_exact(kp, kl, q, qlen);
    free(heap);
    return c;
}

// Read postings of a leaf slot into a dyn_roar_t (caller owns out)
static int mix_lslot_read_post(dd_mix_t* mx, const uint8_t* page, const mix_lslot_t* sl, dyn_roar_t* out)
{
    memset(out, 0, sizeof(*out));
    if (sl->post_tag == DD_MIX_POST_SINGLE)
        return dyn_roar_add(out, sl->post_val) < 0 ? DDMX_ERR_OOM : DDMX_OK;
    if (sl->post_tag == DD_MIX_POST_SMALL) {
        if (sl->post_card > DD_MIX_SMALL_MAX || sl->post_val > mx->part_size
            || sl->post_card * 4u > mx->part_size - sl->post_val)
            return DDMX_ERR_CORRUPT;
        const uint32_t* arr = (const uint32_t*)(const void*)(page + sl->post_val);
        for (uint32_t i = 0u; i < sl->post_card; i++)
            if (dyn_roar_add(out, arr[i]) < 0) {
                dyn_roar_clear(out);
                return DDMX_ERR_OOM;
            }
        return DDMX_OK;
    }
    if (sl->post_tag == DD_MIX_POST_VARINT) {
        if (sl->post_val > mx->part_size)
            return DDMX_ERR_CORRUPT;
        int rc = mix_varint_or_into(page + sl->post_val, mx->part_size - sl->post_val, sl->post_card, out);
        if (rc != DDMX_OK)
            dyn_roar_clear(out);
        return rc;
    }
    if (sl->post_tag != DD_MIX_POST_ROAR || sl->post_val > mx->part_size
        || sizeof(mix_chunk_ref_t) > mx->part_size - sl->post_val)
        return DDMX_ERR_CORRUPT;
    mix_chunk_ref_t ref;
    memcpy(&ref, page + sl->post_val, sizeof(ref));
    // Fast path: 1-chunk roaring blob avoids malloc copy when single chunk fits in one partition
    if (ref.head_p1 != 0u) {
        uint32_t pid = ref.head_p1 - 1u;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const mix_chunk_part_hdr_t* ph = (const mix_chunk_part_hdr_t*)ptr;
        if (ph->magic != DD_MIX_POST_MAGIC || ref.head_off < sizeof(*ph)
            || ref.head_off + sizeof(mix_chunk_hdr_t) > mx->part_size) {
            ddmx_part_release_ro(mx->st, pid);
            return DDMX_ERR_CORRUPT;
        }
        const mix_chunk_hdr_t* ch = (const mix_chunk_hdr_t*)(const void*)((const uint8_t*)ptr + ref.head_off);
        if (ch->next_p1 == 0u && ch->chunk_len == ref.total_bytes
            && ref.head_off + sizeof(*ch) + ch->chunk_len <= mx->part_size) {
            rc = mix_roar_from_buf((const uint8_t*)ptr + ref.head_off + sizeof(*ch), ch->chunk_len, out);
            ddmx_part_release_ro(mx->st, pid);
            return rc;
        }
        ddmx_part_release_ro(mx->st, pid);
    }
    uint8_t* buf = NULL;
    int rc = mix_chunk_read(mx, DD_MIX_POST_MAGIC, ref, &buf);
    if (rc != DDMX_OK)
        return rc;
    rc = mix_roar_from_buf(buf, ref.total_bytes, out);
    free(buf);
    return rc;
}

static int mix_lslot_or_into(dd_mix_t* mx, const uint8_t* page, const mix_lslot_t* sl, dyn_roar_t* out)
{
    if (sl->post_tag == DD_MIX_POST_SINGLE)
        return dyn_roar_add(out, sl->post_val) < 0 ? DDMX_ERR_OOM : DDMX_OK;
    if (sl->post_tag == DD_MIX_POST_SMALL) {
        if (sl->post_card > DD_MIX_SMALL_MAX || sl->post_val > mx->part_size
            || sl->post_card * 4u > mx->part_size - sl->post_val)
            return DDMX_ERR_CORRUPT;
        const uint32_t* arr = (const uint32_t*)(const void*)(page + sl->post_val);
        for (uint32_t i = 0u; i < sl->post_card; i++)
            if (dyn_roar_add(out, arr[i]) < 0)
                return DDMX_ERR_OOM;
        return DDMX_OK;
    }
    if (sl->post_tag == DD_MIX_POST_VARINT) {
        if (sl->post_val > mx->part_size)
            return DDMX_ERR_CORRUPT;
        return mix_varint_or_into(page + sl->post_val, mx->part_size - sl->post_val, sl->post_card, out);
    }
    dyn_roar_t tmp;
    int rc = mix_lslot_read_post(mx, page, sl, &tmp);
    if (rc != DDMX_OK)
        return rc;
    rc = dyn_roar_op(out, &tmp, DYN_ROAR_OR) < 0 ? DDMX_ERR_OOM : DDMX_OK;
    dyn_roar_clear(&tmp);
    return rc;
}

static int mix_lslot_has_doc(dd_mix_t* mx, const uint8_t* page, const mix_lslot_t* sl, uint32_t docno)
{
    if (sl->post_tag == DD_MIX_POST_SINGLE)
        return sl->post_val == docno ? 1 : 0;
    if (sl->post_tag == DD_MIX_POST_SMALL) {
        if (sl->post_card > DD_MIX_SMALL_MAX || sl->post_val > mx->part_size
            || sl->post_card * 4u > mx->part_size - sl->post_val)
            return 0;
        const uint32_t* arr = (const uint32_t*)(const void*)(page + sl->post_val);
        uint32_t lo = 0u, hi = sl->post_card;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            if (arr[mid] < docno)
                lo = mid + 1u;
            else if (arr[mid] > docno)
                hi = mid;
            else
                return 1;
        }
        return 0;
    }
    if (sl->post_tag == DD_MIX_POST_VARINT) {
        if (sl->post_val > mx->part_size)
            return 0;
        return mix_varint_has_doc(page + sl->post_val, mx->part_size - sl->post_val, sl->post_card, docno);
    }
    if (sl->post_tag == DD_MIX_POST_ROAR && sl->post_val <= mx->part_size
        && sizeof(mix_chunk_ref_t) <= mx->part_size - sl->post_val) {
        mix_chunk_ref_t ref;
        memcpy(&ref, page + sl->post_val, sizeof(ref));
        if (ref.head_p1 != 0u) {
            uint32_t pid = ref.head_p1 - 1u;
            const void* ptr = NULL;
            if (ddmx_part_acquire_ro(mx->st, pid, &ptr) == DDMX_OK) {
                const mix_chunk_part_hdr_t* ph = (const mix_chunk_part_hdr_t*)ptr;
                if (ph->magic == DD_MIX_POST_MAGIC && ref.head_off >= sizeof(*ph)
                    && ref.head_off + sizeof(mix_chunk_hdr_t) <= mx->part_size) {
                    const mix_chunk_hdr_t* ch
                        = (const mix_chunk_hdr_t*)(const void*)((const uint8_t*)ptr + ref.head_off);
                    if (ch->next_p1 == 0u && ch->chunk_len == ref.total_bytes
                        && ref.head_off + sizeof(*ch) + ch->chunk_len <= mx->part_size) {
                        int has = mix_roar_buf_has(
                            (const uint8_t*)ptr + ref.head_off + sizeof(*ch), ch->chunk_len, docno);
                        ddmx_part_release_ro(mx->st, pid);
                        return has;
                    }
                }
                ddmx_part_release_ro(mx->st, pid);
            }
        }
    }
    dyn_roar_t tmp;
    if (mix_lslot_read_post(mx, page, sl, &tmp) != DDMX_OK)
        return 0;
    int has = dyn_roar_has(&tmp, docno);
    dyn_roar_clear(&tmp);
    return has;
}

// Leaf & internal binary search helpers
static uint32_t mix_leaf_search(dd_mix_t* mx, const uint8_t* page, const uint8_t* k, uint32_t klen, uint64_t kpre,
    int bound_mode, int upper_incl, int* out_exact)
{
    const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)(const void*)page;
    const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(*h));
    uint32_t lo = 0u, hi = h->nkeys;
    if (out_exact)
        *out_exact = 0;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int c = mix_cmp_slot_key(mx, page, sl[mid].prefix_be, sl[mid].key_off, sl[mid].key_len,
            (sl[mid].flags & DD_MIX_FLAG_BLOB) != 0u, k, klen, kpre, bound_mode);
        if (!bound_mode) {
            if (c < 0)
                lo = mid + 1u;
            else if (c > 0)
                hi = mid;
            else {
                if (out_exact)
                    *out_exact = 1;
                return mid;
            }
        } else {
            if (c < 0 || (c == 0 && upper_incl))
                lo = mid + 1u;
            else
                hi = mid;
        }
    }
    return lo;
}

static int32_t mix_int_child_idx(dd_mix_t* mx, const uint8_t* page, const uint8_t* k, uint32_t klen, uint64_t kpre,
    int bound_mode, int upper_incl)
{
    const mix_int_hdr_t* h = (const mix_int_hdr_t*)(const void*)page;
    const mix_islot_t* sl = (const mix_islot_t*)(const void*)(page + sizeof(*h));
    uint32_t lo = 0u, hi = h->nkeys;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int c = mix_cmp_slot_key(mx, page, sl[mid].prefix_be, sl[mid].key_off,
            (uint16_t)(sl[mid].key_len_flags & MIX_ISLOT_LEN_MASK),
            (sl[mid].key_len_flags & MIX_ISLOT_BLOB_BIT) != 0u, k, klen, kpre, bound_mode);
        // For exact/lower_bound: key >= sep[mid] goes right (child_p1 of mid)
        // Wait: for bound_mode with lower_incl=1 (upper_incl=0), if sep starts with k (c==0),
        // keys starting with k could exist in left child too! So go left on c==0 when upper_incl==0.
        if (!bound_mode) {
            if (c <= 0)
                lo = mid + 1u;
            else
                hi = mid;
        } else {
            if (c < 0 || (c == 0 && upper_incl))
                lo = mid + 1u;
            else
                hi = mid;
        }
    }
    return (int32_t)lo - 1;
}

static uint32_t mix_int_child_p1(const uint8_t* page, int32_t cidx)
{
    const mix_int_hdr_t* h = (const mix_int_hdr_t*)(const void*)page;
    if (cidx < 0)
        return h->child0_p1;
    const mix_islot_t* sl = (const mix_islot_t*)(const void*)(page + sizeof(*h));
    return sl[cidx].child_p1;
}

// Descend from root to leaf for exact/bound key, recording full path
static int mix_descend(dd_mix_t* mx, const uint8_t* k, uint32_t klen, int bound_mode, int upper_incl,
    mix_path_step_t path[DD_MIX_MAX_HEIGHT], uint32_t* out_depth, uint32_t* out_leaf_pid)
{
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->root_p1 == 0u || sm->height == 0u) {
        *out_depth = 0u;
        *out_leaf_pid = DDMX_INVALID_ID;
        return DDMX_OK;
    }
    uint64_t kpre = mix_prefix_be(k, klen);
    uint32_t cur_p1 = sm->root_p1;
    uint32_t depth = 0u;
    for (uint32_t lvl = sm->height; lvl > 1u; lvl--) {
        uint32_t pid = cur_p1 - 1u;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        int32_t cidx = mix_int_child_idx(mx, (const uint8_t*)ptr, k, klen, kpre, bound_mode, upper_incl);
        uint32_t next_p1 = mix_int_child_p1((const uint8_t*)ptr, cidx);
        ddmx_part_release_ro(mx->st, pid);
        if (depth >= DD_MIX_MAX_HEIGHT || next_p1 == 0u)
            return DDMX_ERR_CORRUPT;
        path[depth].pid = pid;
        path[depth].cidx = cidx;
        depth++;
        cur_p1 = next_p1;
    }
    *out_depth = depth;
    *out_leaf_pid = cur_p1 - 1u;
    return DDMX_OK;
}

// Meta-resident 8-byte prefix fence directory stored in idx.mds (0 internal-node faults on lookup)
static uint32_t mix_fence_lookup(const dd_mix_t* mx, uint32_t klen, uint64_t kpre, int bound_mode)
{
    size_t rbytes = 0u;
    const void* rptr = ddmx_store_routing_ptr_const(mx->st, &rbytes);
    if (!rptr || rbytes < sizeof(mix_fence_hdr_t))
        return DDMX_INVALID_ID;
    const mix_fence_hdr_t* fh = (const mix_fence_hdr_t*)rptr;
    if (fh->magic != DD_MIX_FENCE_MAGIC || (fh->flags & 1u) == 0u || (fh->flags & 2u) != 0u || fh->count == 0u)
        return DDMX_INVALID_ID;
    uint32_t m = fh->count;
    if (rbytes < sizeof(mix_fence_hdr_t) + (size_t)m * sizeof(mix_fence_ent_t))
        return DDMX_INVALID_ID;
    const mix_fence_ent_t* fe = (const mix_fence_ent_t*)(const void*)((const uint8_t*)rptr + sizeof(*fh));
    if (m == 1u)
        return (fe[0].flags & 2u) == 0u ? fe[0].leaf_pid : DDMX_INVALID_ID;
    if (bound_mode && klen == 0u)
        return DDMX_INVALID_ID;

    uint32_t lo = 1u, hi = m;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (fe[mid].prefix_be <= kpre)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint32_t idx = lo - 1u;
    if ((fe[idx].flags & 2u) != 0u)
        return DDMX_INVALID_ID;

    uint64_t kpre_lo = kpre;
    uint64_t kpre_hi = kpre;
    if (bound_mode && klen < 8u)
        kpre_hi = kpre | ((1ull << (64u - 8u * klen)) - 1ull);

    if (idx > 0u && !(fe[idx].prefix_be < kpre_lo))
        return DDMX_INVALID_ID;
    if (idx + 1u < m && !(kpre_hi < fe[idx + 1u].prefix_be))
        return DDMX_INVALID_ID;
    return fe[idx].leaf_pid;
}

static void mix_fence_invalidate(dd_mix_t* mx)
{
    mx->fence_dirty = 1u;
    size_t rbytes = 0u;
    void* rptr = ddmx_store_routing_ptr(mx->st, &rbytes);
    if (rptr && rbytes >= sizeof(mix_fence_hdr_t)) {
        mix_fence_hdr_t* fh = (mix_fence_hdr_t*)rptr;
        fh->flags = 0u;
        ddmx_store_mark_routing_dirty(mx->st, 0u, sizeof(*fh));
    }
}

static int mix_fence_clear(dd_mix_t* mx)
{
    int rc = ddmx_store_routing_resize(mx->st, 0u);
    if (rc == DDMX_OK) {
        mx->fence_dirty = 0u;
        ddmx_store_mark_meta_dirty(mx->st);
    } else {
        mix_fence_invalidate(mx);
    }
    return rc;
}

static int mix_fence_rebuild(dd_mix_t* mx)
{
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->root_p1 == 0u || sm->leaf_count == 0u)
        return mix_fence_clear(mx);
    mix_fence_invalidate(mx);
    uint32_t nleaves = sm->leaf_count;
    size_t need = sizeof(mix_fence_hdr_t) + (size_t)nleaves * sizeof(mix_fence_ent_t);
    int rc = ddmx_store_routing_resize(mx->st, need);
    if (rc != DDMX_OK)
        return rc;
    size_t rbytes = 0u;
    void* rptr = ddmx_store_routing_ptr(mx->st, &rbytes);
    if (!rptr || rbytes < need)
        return DDMX_ERR_IO;
    mix_fence_hdr_t* fh = (mix_fence_hdr_t*)rptr;
    mix_fence_ent_t* fe = (mix_fence_ent_t*)(void*)((uint8_t*)rptr + sizeof(*fh));
    uint32_t cur = sm->first_leaf_p1;
    uint32_t got = 0u;
    uint32_t any_empty = 0u;
    uint64_t prev_pre = 0ull;
    while (cur != 0u && got < nleaves) {
        uint32_t pid = cur - 1u;
        const void* ptr = NULL;
        rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK) {
            fh->magic = DD_MIX_FENCE_MAGIC;
            fh->count = 0u;
            fh->flags = 0u;
            fh->pad0 = 0u;
            ddmx_store_mark_routing_dirty(mx->st, 0u, sizeof(*fh));
            return rc;
        }
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        fe[got].leaf_pid = pid;
        if (h->nkeys > 0u) {
            const mix_lslot_t* sl0 = (const mix_lslot_t*)(const void*)((const uint8_t*)ptr + sizeof(*h));
            fe[got].prefix_be = sl0->prefix_be;
            fe[got].flags = ((sl0->flags & DD_MIX_FLAG_BLOB) != 0u || sl0->key_len > 8u) ? 1u : 0u;
            prev_pre = sl0->prefix_be;
        } else {
            fe[got].prefix_be = prev_pre;
            fe[got].flags = 2u;
            any_empty = 1u;
        }
        cur = h->next_p1;
        ddmx_part_release_ro(mx->st, pid);
        got++;
    }
    fh->magic = DD_MIX_FENCE_MAGIC;
    fh->count = got;
    fh->flags = 1u | (any_empty ? 2u : 0u);
    fh->pad0 = 0u;
    mx->fence_dirty = 0u;
    ddmx_store_mark_routing_dirty(mx->st, 0u, need);
    return DDMX_OK;
}

static int mix_fence_verify(dd_mix_t* mx)
{
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    size_t rbytes = 0u;
    const void* rptr = ddmx_store_routing_ptr_const(mx->st, &rbytes);
    if (sm->root_p1 == 0u) {
        if (rbytes == 0u)
            return DDMX_OK;
        if (rbytes < sizeof(mix_fence_hdr_t))
            return DDMX_ERR_CORRUPT;
        const mix_fence_hdr_t* fh = (const mix_fence_hdr_t*)rptr;
        return (fh->magic == DD_MIX_FENCE_MAGIC && fh->count == 0u) ? DDMX_OK : DDMX_ERR_CORRUPT;
    }
    if (!rptr || rbytes < sizeof(mix_fence_hdr_t))
        return DDMX_ERR_CORRUPT;
    const mix_fence_hdr_t* fh = (const mix_fence_hdr_t*)rptr;
    if (fh->magic != DD_MIX_FENCE_MAGIC || (fh->flags & 1u) == 0u || fh->count != sm->leaf_count)
        return DDMX_ERR_CORRUPT;
    size_t expect = sizeof(mix_fence_hdr_t) + (size_t)fh->count * sizeof(mix_fence_ent_t);
    if (rbytes < expect)
        return DDMX_ERR_CORRUPT;
    const mix_fence_ent_t* fe = (const mix_fence_ent_t*)(const void*)((const uint8_t*)rptr + sizeof(*fh));
    uint32_t cur = sm->first_leaf_p1;
    uint32_t prev_p1 = 0u;
    uint32_t seen_empty = 0u;
    uint64_t prev_pre = 0ull;
    for (uint32_t i = 0u; i < fh->count; i++) {
        if (cur == 0u || cur - 1u != fe[i].leaf_pid)
            return DDMX_ERR_CORRUPT;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, fe[i].leaf_pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        if (h->magic != DD_MIX_LEAF_MAGIC || h->prev_p1 != prev_p1) {
            ddmx_part_release_ro(mx->st, fe[i].leaf_pid);
            return DDMX_ERR_CORRUPT;
        }
        if (h->nkeys > 0u) {
            const mix_lslot_t* sl0 = (const mix_lslot_t*)(const void*)((const uint8_t*)ptr + sizeof(*h));
            if (fe[i].prefix_be != sl0->prefix_be || (fe[i].flags & 2u) != 0u) {
                ddmx_part_release_ro(mx->st, fe[i].leaf_pid);
                return DDMX_ERR_CORRUPT;
            }
            if (i > 0u && fe[i].prefix_be < prev_pre) {
                ddmx_part_release_ro(mx->st, fe[i].leaf_pid);
                return DDMX_ERR_CORRUPT;
            }
            prev_pre = fe[i].prefix_be;
        } else {
            if ((fe[i].flags & 2u) == 0u) {
                ddmx_part_release_ro(mx->st, fe[i].leaf_pid);
                return DDMX_ERR_CORRUPT;
            }
            seen_empty = 1u;
        }
        prev_p1 = cur;
        cur = h->next_p1;
        ddmx_part_release_ro(mx->st, fe[i].leaf_pid);
    }
    if (cur != 0u || prev_p1 != sm->last_leaf_p1)
        return DDMX_ERR_CORRUPT;
    if (seen_empty && (fh->flags & 2u) == 0u)
        return DDMX_ERR_CORRUPT;
    return DDMX_OK;
}

// Point lookup directly in B+Tree (ignores L0; uses RAM fence directory to skip internal partitions)
static int mix_btree_point(dd_mix_t* mx, const uint8_t* k, uint32_t klen, int want_post, dyn_roar_t* out_post,
    uint32_t* out_card, uint32_t check_docno, int* out_has_doc)
{
    if (out_card)
        *out_card = 0u;
    if (out_has_doc)
        *out_has_doc = 0;
    if (want_post)
        memset(out_post, 0, sizeof(*out_post));
    if (mix_smeta_const(mx)->root_p1 == 0u)
        return DDMX_OK;
    uint64_t kpre = mix_prefix_be(k, klen);
    uint32_t lpid = mix_fence_lookup(mx, klen, kpre, 0);
    if (lpid == DDMX_INVALID_ID) {
        mix_path_step_t path[DD_MIX_MAX_HEIGHT];
        uint32_t depth = 0u;
        int rc = mix_descend(mx, k, klen, 0, 0, path, &depth, &lpid);
        if (rc != DDMX_OK || lpid == DDMX_INVALID_ID)
            return rc;
    }
    const void* ptr = NULL;
    int rc = ddmx_part_acquire_ro(mx->st, lpid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    const uint8_t* page = (const uint8_t*)ptr;
    int found = 0;
    uint32_t pos = mix_leaf_search(mx, page, k, klen, kpre, 0, 0, &found);
    if (found) {
        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(mix_leaf_hdr_t)) + pos;
        if (out_card)
            *out_card = sl->post_card;
        if (out_has_doc && check_docno != UINT32_MAX)
            *out_has_doc = mix_lslot_has_doc(mx, page, sl, check_docno);
        if (want_post)
            rc = mix_lslot_read_post(mx, page, sl, out_post);
    }
    ddmx_part_release_ro(mx->st, lpid);
    return rc;
}

// ==================== L0 Delta Buffer ====================

static void mix_l0_clear(dd_mix_t* mx)
{
    for (uint32_t i = 0u; i < mx->l0_count; i++) {
        dyn_roar_clear(&mx->l0[i].add);
        dyn_roar_clear(&mx->l0[i].del);
    }
    mx->l0_count = 0u;
    mx->l0_pool_n = 0u;
    mx->l0_delta_entries = 0;
    mx->l0_sorted_valid = 0u;
    if (mx->l0_ht && mx->l0_ht_cap)
        memset(mx->l0_ht, 0, (size_t)mx->l0_ht_cap * sizeof(*mx->l0_ht));
}

static void mix_l0_free(dd_mix_t* mx)
{
    mix_l0_clear(mx);
    free(mx->l0);
    free(mx->l0_ht);
    free(mx->l0_ord);
    free(mx->l0_pool);
    mx->l0 = NULL;
    mx->l0_ht = NULL;
    mx->l0_ord = NULL;
    mx->l0_pool = NULL;
    mx->l0_cap = mx->l0_ht_cap = mx->l0_ord_cap = 0u;
    mx->l0_pool_cap = 0u;
}

static int mix_l0_rehash(dd_mix_t* mx, uint32_t ncap)
{
    uint32_t* nht = (uint32_t*)calloc(ncap, sizeof(*nht));
    if (!nht)
        return DDMX_ERR_OOM;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0u; i < mx->l0_count; i++) {
        uint32_t s = (uint32_t)mx->l0[i].hash & mask;
        while (nht[s] != 0u)
            s = (s + 1u) & mask;
        nht[s] = i + 1u;
    }
    free(mx->l0_ht);
    mx->l0_ht = nht;
    mx->l0_ht_cap = ncap;
    return DDMX_OK;
}

static mix_l0_ent_t* mix_l0_find(const dd_mix_t* mx, const uint8_t* k, uint32_t klen, uint64_t h)
{
    if (mx->l0_count == 0u || mx->l0_ht_cap == 0u)
        return NULL;
    uint32_t mask = mx->l0_ht_cap - 1u;
    uint32_t s = (uint32_t)h & mask;
    while (mx->l0_ht[s] != 0u) {
        mix_l0_ent_t* e = &mx->l0[mx->l0_ht[s] - 1u];
        if (e->hash == h && e->klen == klen && (klen == 0u || memcmp(mx->l0_pool + e->koff, k, klen) == 0))
            return e;
        s = (s + 1u) & mask;
    }
    return NULL;
}

static int mix_l0_get_or_create(dd_mix_t* mx, const uint8_t* k, uint32_t klen, uint64_t h, mix_l0_ent_t** out)
{
    mix_l0_ent_t* e = mix_l0_find(mx, k, klen, h);
    if (e) {
        *out = e;
        return DDMX_OK;
    }
    if (mx->l0_count == mx->l0_cap) {
        if (mx->l0_cap > (UINT32_MAX >> 1) || (size_t)(mx->l0_cap ? mx->l0_cap : 64u) > SIZE_MAX / (2u * sizeof(*mx->l0)))
            return DDMX_ERR_OOM;
        uint32_t nc = mx->l0_cap ? (mx->l0_cap << 1) : 64u;
        mix_l0_ent_t* np = (mix_l0_ent_t*)realloc(mx->l0, (size_t)nc * sizeof(*np));
        if (!np)
            return DDMX_ERR_OOM;
        mx->l0 = np;
        mx->l0_cap = nc;
    }
    if (mx->l0_ht_cap == 0u || (mx->l0_count + 1u) * 10u >= mx->l0_ht_cap * 7u) {
        if (mx->l0_ht_cap > (UINT32_MAX >> 1))
            return DDMX_ERR_OOM;
        uint32_t nh = mx->l0_ht_cap ? (mx->l0_ht_cap << 1) : 128u;
        int rc = mix_l0_rehash(mx, nh);
        if (rc != DDMX_OK)
            return rc;
    }
    if ((size_t)klen > SIZE_MAX - mx->l0_pool_n)
        return DDMX_ERR_OOM;
    size_t need_pool = mx->l0_pool_n + (size_t)klen;
    if (need_pool > mx->l0_pool_cap) {
        size_t nc = mx->l0_pool_cap ? mx->l0_pool_cap : 1024u;
        while (nc < need_pool) {
            if (nc > SIZE_MAX / 2u) {
                nc = need_pool;
                break;
            }
            nc <<= 1;
        }
        uint8_t* np = (uint8_t*)realloc(mx->l0_pool, nc);
        if (!np)
            return DDMX_ERR_OOM;
        mx->l0_pool = np;
        mx->l0_pool_cap = nc;
    }
    uint32_t idx = mx->l0_count++;
    e = &mx->l0[idx];
    memset(e, 0, sizeof(*e));
    e->hash = h;
    e->prefix_be = mix_prefix_be(k, klen);
    e->koff = mx->l0_pool_n;
    e->klen = klen;
    if (klen) {
        memcpy(mx->l0_pool + mx->l0_pool_n, k, klen);
        mx->l0_pool_n += klen;
    }
    uint32_t mask = mx->l0_ht_cap - 1u;
    uint32_t s = (uint32_t)h & mask;
    while (mx->l0_ht[s] != 0u)
        s = (s + 1u) & mask;
    mx->l0_ht[s] = idx + 1u;
    mx->l0_sorted_valid = 0u;
    *out = e;
    return DDMX_OK;
}

static int mix_l0_cmp(const dd_mix_t* mx, uint32_t ia, uint32_t ib)
{
    const mix_l0_ent_t* a = &mx->l0[ia];
    const mix_l0_ent_t* b = &mx->l0[ib];
    if (a->prefix_be != b->prefix_be)
        return a->prefix_be < b->prefix_be ? -1 : 1;
    return mix_cmp_exact(mx->l0_pool + a->koff, a->klen, mx->l0_pool + b->koff, b->klen);
}

static int mix_l0_ensure_sorted(dd_mix_t* mx)
{
    if (mx->l0_sorted_valid || mx->l0_count == 0u)
        return DDMX_OK;
    if (mx->l0_count > mx->l0_ord_cap) {
        uint32_t nc = mx->l0_ord_cap ? mx->l0_ord_cap : 64u;
        while (nc < mx->l0_count)
            nc *= 2u;
        uint32_t* np = (uint32_t*)realloc(mx->l0_ord, (size_t)nc * sizeof(*np));
        if (!np)
            return DDMX_ERR_OOM;
        mx->l0_ord = np;
        mx->l0_ord_cap = nc;
    }
    uint32_t n = mx->l0_count;
    uint32_t* tmp = (uint32_t*)malloc((size_t)n * sizeof(*tmp));
    if (!tmp)
        return DDMX_ERR_OOM;
    for (uint32_t i = 0u; i < n; i++)
        mx->l0_ord[i] = i;
    for (uint32_t w = 1u; w < n; w *= 2u) {
        for (uint32_t i = 0u; i < n; i += 2u * w) {
            uint32_t lo = i, mid = i + w < n ? i + w : n, hi = i + 2u * w < n ? i + 2u * w : n;
            uint32_t a = lo, b = mid, o = lo;
            while (a < mid && b < hi) {
                if (mix_l0_cmp(mx, mx->l0_ord[a], mx->l0_ord[b]) <= 0)
                    tmp[o++] = mx->l0_ord[a++];
                else
                    tmp[o++] = mx->l0_ord[b++];
            }
            while (a < mid)
                tmp[o++] = mx->l0_ord[a++];
            while (b < hi)
                tmp[o++] = mx->l0_ord[b++];
        }
        memcpy(mx->l0_ord, tmp, (size_t)n * sizeof(*tmp));
    }
    free(tmp);
    mx->l0_sorted_valid = 1u;
    return DDMX_OK;
}

static uint32_t mix_l0_bound(const dd_mix_t* mx, const uint8_t* k, uint32_t klen, int upper_incl)
{
    uint32_t lo = 0u, hi = mx->l0_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        const mix_l0_ent_t* e = &mx->l0[mx->l0_ord[mid]];
        int c = mix_cmp_bound(mx->l0_pool + e->koff, e->klen, k, klen);
        if (c < 0 || (c == 0 && upper_incl))
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

// ==================== Slotted Page Packing & Split Engine ====================

typedef struct {
    uint8_t* key;
    uint8_t* varint_buf;
    uint64_t prefix_be;
    mix_chunk_ref_t blob_ref;
    mix_chunk_ref_t roar_ref;
    uint32_t klen;
    uint32_t post_card;
    uint32_t single_docno;
    uint32_t small_docs[DD_MIX_SMALL_MAX];
    uint16_t varint_len;
    uint8_t owns_key;
    uint8_t owns_varint;
    uint8_t is_blob;
    uint8_t post_tag;
    uint8_t pad[6];
} mix_leaf_item_t;

static void mix_leaf_item_free(mix_leaf_item_t* it)
{
    if (it->owns_key)
        free(it->key);
    if (it->owns_varint)
        free(it->varint_buf);
    it->key = NULL;
    it->varint_buf = NULL;
    it->owns_key = 0u;
    it->owns_varint = 0u;
}

static uint32_t mix_leaf_item_body_bytes(const mix_leaf_item_t* it)
{
    uint32_t b = 0u;
    if (it->is_blob)
        b += (uint32_t)sizeof(mix_chunk_ref_t);
    else if (it->klen > 8u)
        b += mix_align4(it->klen);
    if (it->post_tag == DD_MIX_POST_SMALL)
        b += it->post_card * 4u;
    else if (it->post_tag == DD_MIX_POST_VARINT)
        b += mix_align4(2u + (uint32_t)it->varint_len);
    else if (it->post_tag == DD_MIX_POST_ROAR)
        b += (uint32_t)sizeof(mix_chunk_ref_t);
    return b;
}

static uint32_t mix_leaf_item_total_bytes(const mix_leaf_item_t* it)
{
    return (uint32_t)sizeof(mix_lslot_t) + mix_leaf_item_body_bytes(it);
}

static int mix_leaf_item_build_post(dd_mix_t* mx, const dyn_roar_t* post, uint64_t card, mix_leaf_item_t* out)
{
    out->post_card = (uint32_t)card;
    if (card == 1u) {
        out->post_tag = DD_MIX_POST_SINGLE;
        (void)dyn_roar_select(post, 0u, &out->single_docno);
        return DDMX_OK;
    }
    if (card <= DD_MIX_SMALL_MAX) {
        out->post_tag = DD_MIX_POST_SMALL;
        dyn_roar_fill(post, out->small_docs);
        return DDMX_OK;
    }
    if (card <= DD_MIX_VARINT_MAX) {
        uint8_t vstk[1024];
        uint32_t cap = mx->max_inline_varint < sizeof(vstk) ? mx->max_inline_varint : (uint32_t)sizeof(vstk);
        uint16_t vlen = 0u;
        if (mix_varint_encode(post, (uint32_t)card, vstk, cap, &vlen)) {
            uint8_t* vb = (uint8_t*)malloc(vlen);
            if (!vb)
                return DDMX_ERR_OOM;
            memcpy(vb, vstk, vlen);
            out->varint_buf = vb;
            out->varint_len = vlen;
            out->owns_varint = 1u;
            out->post_tag = DD_MIX_POST_VARINT;
            return DDMX_OK;
        }
    }
    mix_buf_t mb;
    int rc = mix_roar_to_buf(post, &mb);
    if (rc != DDMX_OK)
        return rc;
    rc = mix_chunk_write(mx, &mix_smeta(mx)->post_part_p1, DD_MIX_POST_MAGIC, mb.p, (uint32_t)mb.n, &out->roar_ref);
    free(mb.p);
    if (rc != DDMX_OK)
        return rc;
    out->post_tag = DD_MIX_POST_ROAR;
    return DDMX_OK;
}

static int mix_leaf_item_from_roar(dd_mix_t* mx, const uint8_t* key, uint32_t klen, const dyn_roar_t* post,
    int borrow_key, const mix_chunk_ref_t* reuse_blob, mix_leaf_item_t* out)
{
    memset(out, 0, sizeof(*out));
    uint64_t card = dyn_roar_card(post);
    if (card == 0u)
        return DDMX_OK;
    out->prefix_be = mix_prefix_be(key, klen);
    out->klen = klen;

    if (reuse_blob) {
        out->blob_ref = *reuse_blob;
        out->is_blob = 1u;
    } else if (klen > mx->max_inline_key) {
        int rc = mix_chunk_write(mx, &mix_smeta(mx)->blob_part_p1, DD_MIX_BLOB_MAGIC, key, klen, &out->blob_ref);
        if (rc != DDMX_OK)
            return rc;
        out->is_blob = 1u;
    } else if (klen > 8u) {
        if (borrow_key) {
            out->key = (uint8_t*)(uintptr_t)key;
            out->owns_key = 0u;
        } else {
            out->key = (uint8_t*)malloc(klen);
            if (!out->key)
                return DDMX_ERR_OOM;
            memcpy(out->key, key, klen);
            out->owns_key = 1u;
        }
    }

    int rc = mix_leaf_item_build_post(mx, post, card, out);
    if (rc != DDMX_OK)
        mix_leaf_item_free(out);
    return rc;
}

// Borrow unmodified leaf slot directly from page_copy (zero malloc!)
static int mix_leaf_item_borrow_slot(const uint8_t* page, uint32_t part_size, const mix_lslot_t* sl,
    mix_leaf_item_t* it)
{
    memset(it, 0, sizeof(*it));
    it->prefix_be = sl->prefix_be;
    it->klen = sl->key_len;
    it->is_blob = (sl->flags & DD_MIX_FLAG_BLOB) != 0u ? 1u : 0u;
    if (it->is_blob) {
        if (sl->key_off > part_size || sizeof(it->blob_ref) > part_size - sl->key_off)
            return DDMX_ERR_CORRUPT;
        memcpy(&it->blob_ref, page + sl->key_off, sizeof(it->blob_ref));
        it->klen = it->blob_ref.total_bytes;
    } else if (it->klen > 8u) {
        if (sl->key_off > part_size || it->klen > part_size - sl->key_off)
            return DDMX_ERR_CORRUPT;
        it->key = (uint8_t*)(uintptr_t)(page + sl->key_off);
        it->owns_key = 0u;
    }
    it->post_tag = sl->post_tag;
    it->post_card = sl->post_card;
    if (it->post_tag == DD_MIX_POST_SINGLE) {
        it->single_docno = sl->post_val;
    } else if (it->post_tag == DD_MIX_POST_SMALL) {
        if (it->post_card > DD_MIX_SMALL_MAX || sl->post_val > part_size
            || it->post_card * 4u > part_size - sl->post_val)
            return DDMX_ERR_CORRUPT;
        memcpy(it->small_docs, page + sl->post_val, (size_t)it->post_card * 4u);
    } else if (it->post_tag == DD_MIX_POST_VARINT) {
        if (sl->post_val > part_size || 2u > part_size - sl->post_val)
            return DDMX_ERR_CORRUPT;
        uint16_t vlen = 0u;
        memcpy(&vlen, page + sl->post_val, 2u);
        if (vlen == 0u || (uint32_t)vlen > part_size - sl->post_val - 2u)
            return DDMX_ERR_CORRUPT;
        it->varint_len = vlen;
        it->varint_buf = (uint8_t*)(uintptr_t)(page + sl->post_val + 2u);
        it->owns_varint = 0u;
    } else if (it->post_tag == DD_MIX_POST_ROAR) {
        if (sl->post_val > part_size || sizeof(it->roar_ref) > part_size - sl->post_val)
            return DDMX_ERR_CORRUPT;
        memcpy(&it->roar_ref, page + sl->post_val, sizeof(it->roar_ref));
    } else {
        return DDMX_ERR_CORRUPT;
    }
    return DDMX_OK;
}

// Upward-packed leaf page: [0..hdr) -> [hdr..slots_end) -> [slots_end..used_end) (zero 64 MiB page faults!)
static uint64_t mix_leaf_pack_page(dd_mix_t* mx, uint32_t pid, uint8_t* page, uint32_t prev_p1, uint32_t next_p1,
    const mix_leaf_item_t* items, uint32_t n)
{
    mix_leaf_hdr_t* h = (mix_leaf_hdr_t*)(void*)page;
    uint32_t old_used = (h->magic == DD_MIX_LEAF_MAGIC && h->data_top <= mx->part_size) ? h->data_top : 0u;
    h->magic = DD_MIX_LEAF_MAGIC;
    h->nkeys = n;
    h->prev_p1 = prev_p1;
    h->next_p1 = next_p1;
    uint32_t body_off = (uint32_t)sizeof(*h) + n * (uint32_t)sizeof(mix_lslot_t);
    uint64_t tot = 0u;
    mix_lslot_t* sl = (mix_lslot_t*)(void*)(page + sizeof(*h));

    for (uint32_t i = 0u; i < n; i++) {
        const mix_leaf_item_t* it = &items[i];
        sl[i].prefix_be = it->prefix_be;
        sl[i].post_tag = it->post_tag;
        sl[i].post_card = it->post_card;
        sl[i].flags = it->is_blob ? DD_MIX_FLAG_BLOB : 0u;
        if (it->is_blob) {
            memcpy(page + body_off, &it->blob_ref, sizeof(it->blob_ref));
            sl[i].key_off = body_off;
            sl[i].key_len = (uint16_t)sizeof(mix_chunk_ref_t);
            body_off += (uint32_t)sizeof(mix_chunk_ref_t);
        } else if (it->klen > 8u) {
            uint32_t ak = mix_align4(it->klen);
            memcpy(page + body_off, it->key, it->klen);
            if (ak > it->klen)
                memset(page + body_off + it->klen, 0, ak - it->klen);
            sl[i].key_off = body_off;
            sl[i].key_len = (uint16_t)it->klen;
            body_off += ak;
        } else {
            sl[i].key_off = 0u;
            sl[i].key_len = (uint16_t)it->klen;
        }
        if (it->post_tag == DD_MIX_POST_SINGLE) {
            sl[i].post_val = it->single_docno;
        } else if (it->post_tag == DD_MIX_POST_SMALL) {
            uint32_t nb = it->post_card * 4u;
            memcpy(page + body_off, it->small_docs, nb);
            sl[i].post_val = body_off;
            body_off += nb;
        } else if (it->post_tag == DD_MIX_POST_VARINT) {
            uint32_t raw = 2u + (uint32_t)it->varint_len;
            uint32_t ab = mix_align4(raw);
            memcpy(page + body_off, &it->varint_len, 2u);
            memcpy(page + body_off + 2u, it->varint_buf, it->varint_len);
            if (ab > raw)
                memset(page + body_off + raw, 0, ab - raw);
            sl[i].post_val = body_off;
            body_off += ab;
        } else {
            memcpy(page + body_off, &it->roar_ref, sizeof(it->roar_ref));
            sl[i].post_val = body_off;
            body_off += (uint32_t)sizeof(mix_chunk_ref_t);
        }
        tot += it->post_card;
    }
    if (old_used > body_off)
        memset(page + body_off, 0, old_used - body_off);
    h->data_top = body_off;
    h->dead_bytes = 0u;
    h->total_postings = tot;
    ddmx_part_set_used(mx->st, pid, body_off);
    return tot;
}

// Internal node item packing / splitting
typedef struct {
    uint8_t* key;
    uint64_t prefix_be;
    uint64_t child_postings;
    mix_chunk_ref_t blob_ref;
    uint32_t klen;
    uint32_t child_p1;
    int owns_key;
    uint8_t is_blob;
} mix_int_item_t;

static void mix_int_item_free(mix_int_item_t* it)
{
    if (it->owns_key)
        free(it->key);
    it->key = NULL;
    it->owns_key = 0;
}

static uint32_t mix_int_item_total_bytes(const mix_int_item_t* it)
{
    uint32_t b = (uint32_t)sizeof(mix_islot_t);
    if (it->is_blob)
        b += (uint32_t)sizeof(mix_chunk_ref_t);
    else if (it->klen > 8u)
        b += mix_align4(it->klen);
    return b;
}

static int mix_int_extract_items(const uint8_t* page, mix_int_item_t* out, uint32_t* out_n)
{
    const mix_int_hdr_t* h = (const mix_int_hdr_t*)(const void*)page;
    const mix_islot_t* sl = (const mix_islot_t*)(const void*)(page + sizeof(*h));
    *out_n = h->nkeys;
    for (uint32_t i = 0u; i < h->nkeys; i++) {
        mix_int_item_t* it = &out[i];
        memset(it, 0, sizeof(*it));
        it->prefix_be = sl[i].prefix_be;
        it->child_p1 = sl[i].child_p1;
        it->child_postings = sl[i].child_postings;
        it->is_blob = (sl[i].key_len_flags & MIX_ISLOT_BLOB_BIT) != 0u ? 1u : 0u;
        it->klen = sl[i].key_len_flags & MIX_ISLOT_LEN_MASK;
        if (it->is_blob) {
            memcpy(&it->blob_ref, page + sl[i].key_off, sizeof(it->blob_ref));
            it->klen = it->blob_ref.total_bytes;
        } else if (it->klen > 8u) {
            it->key = (uint8_t*)malloc(it->klen);
            if (!it->key) {
                for (uint32_t j = 0u; j < i; j++)
                    mix_int_item_free(&out[j]);
                return DDMX_ERR_OOM;
            }
            memcpy(it->key, page + sl[i].key_off, it->klen);
            it->owns_key = 1;
        }
    }
    return DDMX_OK;
}

static uint64_t mix_int_pack_page(dd_mix_t* mx, uint32_t pid, uint8_t* page, uint32_t child0_p1, uint64_t child0_post,
    const mix_int_item_t* items, uint32_t n)
{
    mix_int_hdr_t* h = (mix_int_hdr_t*)(void*)page;
    uint32_t old_used = (h->magic == DD_MIX_INT_MAGIC && h->data_top <= mx->part_size) ? h->data_top : 0u;
    h->magic = DD_MIX_INT_MAGIC;
    h->nkeys = n;
    h->child0_p1 = child0_p1;
    h->pad0 = 0u;
    h->child0_postings = child0_post;
    uint32_t body_off = (uint32_t)sizeof(*h) + n * (uint32_t)sizeof(mix_islot_t);
    uint64_t tot = child0_post;
    mix_islot_t* sl = (mix_islot_t*)(void*)(page + sizeof(*h));
    for (uint32_t i = 0u; i < n; i++) {
        const mix_int_item_t* it = &items[i];
        sl[i].prefix_be = it->prefix_be;
        sl[i].child_p1 = it->child_p1;
        sl[i].child_postings = it->child_postings;
        sl[i].pad = 0u;
        if (it->is_blob) {
            memcpy(page + body_off, &it->blob_ref, sizeof(it->blob_ref));
            sl[i].key_off = body_off;
            sl[i].key_len_flags = (uint16_t)(sizeof(mix_chunk_ref_t) | MIX_ISLOT_BLOB_BIT);
            body_off += (uint32_t)sizeof(mix_chunk_ref_t);
        } else if (it->klen > 8u && it->key) {
            uint32_t ak = mix_align4(it->klen);
            memcpy(page + body_off, it->key, it->klen);
            if (ak > it->klen)
                memset(page + body_off + it->klen, 0, ak - it->klen);
            sl[i].key_off = body_off;
            sl[i].key_len_flags = (uint16_t)it->klen;
            body_off += ak;
        } else {
            sl[i].key_off = 0u;
            sl[i].key_len_flags = (uint16_t)it->klen;
        }
        tot += it->child_postings;
    }
    if (old_used > body_off)
        memset(page + body_off, 0, old_used - body_off);
    h->data_top = body_off;
    h->dead_bytes = 0u;
    h->total_postings = tot;
    ddmx_part_set_used(mx->st, pid, body_off);
    return tot;
}

static int mix_sep_from_leaf_item(const mix_leaf_item_t* li, uint32_t child_p1, uint64_t child_post,
    mix_int_item_t* out)
{
    memset(out, 0, sizeof(*out));
    out->prefix_be = li->prefix_be;
    out->klen = li->klen;
    out->is_blob = li->is_blob;
    out->blob_ref = li->blob_ref;
    out->child_p1 = child_p1;
    out->child_postings = child_post;
    if (!li->is_blob && li->klen > 8u) {
        out->key = (uint8_t*)malloc(li->klen);
        if (!out->key)
            return DDMX_ERR_OOM;
        memcpy(out->key, li->key, li->klen);
        out->owns_key = 1;
    }
    return DDMX_OK;
}

static void mix_propagate_delta(dd_mix_t* mx, const mix_path_step_t* path, uint32_t depth, int64_t delta_post)
{
    if (delta_post == 0)
        return;
    for (int i = (int)depth - 1; i >= 0; i--) {
        void* ptr = NULL;
        if (ddmx_part_acquire_rw(mx->st, path[i].pid, &ptr) != DDMX_OK)
            return;
        mix_int_hdr_t* h = (mix_int_hdr_t*)ptr;
        if (path[i].cidx < 0)
            h->child0_postings = (uint64_t)((int64_t)h->child0_postings + delta_post);
        else {
            mix_islot_t* sl = (mix_islot_t*)(void*)((uint8_t*)ptr + sizeof(*h));
            sl[path[i].cidx].child_postings = (uint64_t)((int64_t)sl[path[i].cidx].child_postings + delta_post);
        }
        h->total_postings = (uint64_t)((int64_t)h->total_postings + delta_post);
        ddmx_part_release_rw(mx->st, path[i].pid, 1);
    }
}

// Insert (sep_item) into parent at path[lvl], updating left child's postings to left_post and splitting up if needed
static int mix_insert_into_parent(dd_mix_t* mx, const mix_path_step_t* path, uint32_t depth, uint32_t left_p1,
    uint64_t left_post, mix_int_item_t* promo, int64_t delta_post)
{
    int lvl = (int)depth - 1;
    while (lvl >= 0) {
        uint32_t ppid = path[lvl].pid;
        int32_t cidx = path[lvl].cidx;
        void* ptr = NULL;
        int rc = ddmx_part_acquire_rw(mx->st, ppid, &ptr);
        if (rc != DDMX_OK) {
            mix_int_item_free(promo);
            return rc;
        }
        mix_int_hdr_t* h = (mix_int_hdr_t*)ptr;
        uint32_t n = h->nkeys;
        mix_int_item_t* arr = (mix_int_item_t*)calloc((size_t)n + 1u, sizeof(*arr));
        if (!arr) {
            ddmx_part_release_rw(mx->st, ppid, 0);
            mix_int_item_free(promo);
            return DDMX_ERR_OOM;
        }
        uint32_t extracted = 0u;
        rc = mix_int_extract_items((const uint8_t*)ptr, arr, &extracted);
        if (rc != DDMX_OK) {
            free(arr);
            ddmx_part_release_rw(mx->st, ppid, 0);
            mix_int_item_free(promo);
            return rc;
        }
        uint32_t c0_p1 = h->child0_p1;
        uint64_t c0_post = h->child0_postings;
        if (cidx < 0)
            c0_post = left_post;
        else
            arr[cidx].child_postings = left_post;

        uint32_t ins_at = (uint32_t)(cidx + 1);
        memmove(arr + ins_at + 1u, arr + ins_at, (size_t)(n - ins_at) * sizeof(*arr));
        arr[ins_at] = *promo;
        memset(promo, 0, sizeof(*promo));
        uint32_t total_n = n + 1u;

        uint32_t need = (uint32_t)sizeof(mix_int_hdr_t);
        for (uint32_t i = 0u; i < total_n; i++)
            need += mix_int_item_total_bytes(&arr[i]);

        if (need <= mx->part_size) {
            (void)mix_int_pack_page(mx, ppid, (uint8_t*)ptr, c0_p1, c0_post, arr, total_n);
            ddmx_part_release_rw(mx->st, ppid, 1);
            for (uint32_t i = 0u; i < total_n; i++)
                mix_int_item_free(&arr[i]);
            free(arr);
            mix_propagate_delta(mx, path, (uint32_t)lvl, delta_post);
            return DDMX_OK;
        }

        // Split internal node at byte-balanced midpoint so BOTH halves strictly fit in part_size
        uint32_t half_b = (need - (uint32_t)sizeof(mix_int_hdr_t)) / 2u;
        uint32_t acc_b = 0u, mid = 1u;
        for (uint32_t i = 0u; i + 1u < total_n; i++) {
            uint32_t ib = mix_int_item_total_bytes(&arr[i]);
            if (i > 0u && (uint32_t)sizeof(mix_int_hdr_t) + acc_b + ib > mx->part_size) {
                mid = i;
                break;
            }
            acc_b += ib;
            mid = i + 1u;
            if (acc_b >= half_b)
                break;
        }
        if (mid >= total_n)
            mid = total_n - 1u;
        uint32_t rpid = 0u;
        rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &rpid);
        if (rc != DDMX_OK) {
            ddmx_part_release_rw(mx->st, ppid, 0);
            for (uint32_t i = 0u; i < total_n; i++)
                mix_int_item_free(&arr[i]);
            free(arr);
            return rc;
        }
        void* rptr = NULL;
        rc = ddmx_part_acquire_rw(mx->st, rpid, &rptr);
        if (rc != DDMX_OK) {
            (void)ddmx_part_free(mx->st, rpid);
            ddmx_part_release_rw(mx->st, ppid, 0);
            for (uint32_t i = 0u; i < total_n; i++)
                mix_int_item_free(&arr[i]);
            free(arr);
            return rc;
        }
        uint64_t ltot = mix_int_pack_page(mx, ppid, (uint8_t*)ptr, c0_p1, c0_post, arr, mid);
        uint64_t rtot = mix_int_pack_page(mx, rpid, (uint8_t*)rptr, arr[mid].child_p1, arr[mid].child_postings,
            arr + mid + 1u, total_n - mid - 1u);
        ddmx_part_release_rw(mx->st, rpid, 1);
        ddmx_part_release_rw(mx->st, ppid, 1);

        // Promote arr[mid] key pointing to right sibling rpid
        *promo = arr[mid];
        promo->child_p1 = rpid + 1u;
        promo->child_postings = rtot;
        arr[mid].owns_key = 0;
        for (uint32_t i = 0u; i < total_n; i++)
            mix_int_item_free(&arr[i]);
        free(arr);

        mix_smeta(mx)->int_count++;
        left_p1 = ppid + 1u;
        left_post = ltot;
        lvl--;
    }

    // Root split -> create a brand-new root internal node
    uint32_t npid = 0u;
    int rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &npid);
    if (rc != DDMX_OK) {
        mix_int_item_free(promo);
        return rc;
    }
    void* nptr = NULL;
    rc = ddmx_part_acquire_rw(mx->st, npid, &nptr);
    if (rc != DDMX_OK) {
        (void)ddmx_part_free(mx->st, npid);
        mix_int_item_free(promo);
        return rc;
    }
    (void)mix_int_pack_page(mx, npid, (uint8_t*)nptr, left_p1, left_post, promo, 1u);
    ddmx_part_release_rw(mx->st, npid, 1);
    mix_int_item_free(promo);

    dd_mix_smeta_t* sm = mix_smeta(mx);
    sm->root_p1 = npid + 1u;
    sm->height++;
    sm->int_count++;
    ddmx_store_mark_meta_dirty(mx->st);
    return DDMX_OK;
}

// Resolve exact exclusive upper-bound separator key for the leaf reached by path[0..depth-1]
static int mix_path_upper_sep(dd_mix_t* mx, const mix_path_step_t* path, uint32_t depth, int* out_has_upper,
    uint64_t* out_pre, uint8_t** out_buf, uint32_t* out_len)
{
    *out_has_upper = 0;
    *out_pre = 0ull;
    *out_buf = NULL;
    *out_len = 0u;
    for (int lvl = (int)depth - 1; lvl >= 0; lvl--) {
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, path[lvl].pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_int_hdr_t* h = (const mix_int_hdr_t*)ptr;
        int32_t next_slot = path[lvl].cidx + 1;
        if (next_slot < (int32_t)h->nkeys) {
            const mix_islot_t* sl = (const mix_islot_t*)(const void*)(page + sizeof(*h)) + next_slot;
            uint8_t stk[8];
            const uint8_t* kp = NULL;
            uint32_t kl = 0u;
            uint8_t* heap = NULL;
            rc = mix_slot_get_key(mx, page, sl->prefix_be, sl->key_off,
                (uint16_t)(sl->key_len_flags & MIX_ISLOT_LEN_MASK),
                (sl->key_len_flags & MIX_ISLOT_BLOB_BIT) != 0u, stk, &kp, &kl, &heap);
            if (rc != DDMX_OK) {
                ddmx_part_release_ro(mx->st, path[lvl].pid);
                return rc;
            }
            if (!heap && kl > 0u && kp) {
                heap = (uint8_t*)malloc(kl);
                if (!heap) {
                    ddmx_part_release_ro(mx->st, path[lvl].pid);
                    return DDMX_ERR_OOM;
                }
                memcpy(heap, kp, kl);
            }
            *out_has_upper = 1;
            *out_pre = sl->prefix_be;
            *out_buf = heap;
            *out_len = kl;
            ddmx_part_release_ro(mx->st, path[lvl].pid);
            return DDMX_OK;
        }
        ddmx_part_release_ro(mx->st, path[lvl].pid);
    }
    return DDMX_OK;
}

static int mix_flush_leaf_batch(dd_mix_t* mx, uint32_t lpid, const mix_path_step_t* path, uint32_t depth,
    uint32_t batch_start, uint32_t batch_end, uint8_t** pcopy, size_t* pcopy_cap, int* fence_dirty)
{
    dd_mix_smeta_t* sm = mix_smeta(mx);
    void* ptr = NULL;
    int rc = ddmx_part_acquire_rw(mx->st, lpid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    uint8_t* page = (uint8_t*)ptr;
    mix_leaf_hdr_t* h = (mix_leaf_hdr_t*)ptr;
    uint32_t old_n = h->nkeys;
    uint32_t prev_p1 = h->prev_p1;
    uint32_t next_p1 = h->next_p1;
    uint64_t old_ltot = h->total_postings;
    uint32_t used_bytes = h->data_top <= mx->part_size ? h->data_top : mx->part_size;
    if (used_bytes < (uint32_t)sizeof(*h) || (size_t)old_n * sizeof(mix_lslot_t) > (size_t)(used_bytes - sizeof(*h))) {
        ddmx_part_release_rw(mx->st, lpid, 0);
        return DDMX_ERR_CORRUPT;
    }

    // Fast path for a single L0 entry: in-place delete or SINGLE->SINGLE overwrite without copying the leaf
    if (batch_end - batch_start == 1u) {
        mix_l0_ent_t* e = &mx->l0[mx->l0_ord[batch_start]];
        const uint8_t* key = mx->l0_pool + e->koff;
        uint32_t klen = e->klen;
        int found = 0;
        uint32_t pos = mix_leaf_search(mx, page, key, klen, e->prefix_be, 0, 0, &found);
        if (found) {
            mix_lslot_t* sl = (mix_lslot_t*)(void*)(page + sizeof(*h)) + pos;
            if (sl->post_tag == DD_MIX_POST_SINGLE) {
                uint64_t na = dyn_roar_card(&e->add), nd = dyn_roar_card(&e->del);
                int del_hit = nd > 0u && dyn_roar_has(&e->del, sl->post_val);
                if (del_hit && na == 0u) {
                    mix_chunk_ref_t old_blob = { 0u, 0u, 0u };
                    int had_blob = (sl->flags & DD_MIX_FLAG_BLOB) != 0u;
                    if (had_blob)
                        memcpy(&old_blob, page + sl->key_off, sizeof(old_blob));
                    if (pos + 1u < h->nkeys)
                        memmove(sl, sl + 1u, (size_t)(h->nkeys - pos - 1u) * sizeof(*sl));
                    h->nkeys--;
                    h->dead_bytes += (uint32_t)sizeof(mix_lslot_t);
                    h->total_postings--;
                    ddmx_part_release_rw(mx->st, lpid, 1);
                    if (had_blob)
                        mix_chunk_mark_dead(mx, old_blob);
                    if (pos == 0u)
                        *fence_dirty = 1;
                    mix_propagate_delta(mx, path, depth, -1);
                    sm->total_keys--;
                    sm->total_entries--;
                    ddmx_store_mark_meta_dirty(mx->st);
                    dyn_roar_clear(&e->add);
                    dyn_roar_clear(&e->del);
                    mx->l0_delta_entries -= (int64_t)na - (int64_t)nd;
                    return DDMX_OK;
                }
                if (del_hit && na == 1u) {
                    uint32_t new_doc = 0u;
                    (void)dyn_roar_select(&e->add, 0u, &new_doc);
                    sl->post_val = new_doc;
                    ddmx_part_release_rw(mx->st, lpid, 1);
                    dyn_roar_clear(&e->add);
                    dyn_roar_clear(&e->del);
                    mx->l0_delta_entries -= (int64_t)na - (int64_t)nd;
                    return DDMX_OK;
                }
            }
        }
    }

    if (!*pcopy || used_bytes > *pcopy_cap) {
        size_t nc = *pcopy_cap ? *pcopy_cap : 4096u;
        while (nc < used_bytes)
            nc <<= 1;
        if (nc > mx->part_size)
            nc = mx->part_size;
        uint8_t* np = *pcopy ? (uint8_t*)realloc(*pcopy, nc) : (uint8_t*)malloc(nc);
        if (!np) {
            ddmx_part_release_rw(mx->st, lpid, 0);
            return DDMX_ERR_OOM;
        }
        *pcopy = np;
        *pcopy_cap = nc;
    }
    memcpy(*pcopy, page, used_bytes);

    const uint8_t* snap = *pcopy;
    const mix_lslot_t* old_sl = (const mix_lslot_t*)(const void*)(snap + sizeof(*h));
    uint64_t old_first_pre = old_n > 0u ? old_sl[0].prefix_be : 0ull;
    uint32_t old_first_klen = old_n > 0u ? old_sl[0].key_len : 0u;

    uint32_t max_out = old_n + (batch_end - batch_start);
    uint32_t max_dead = old_n < (batch_end - batch_start) ? old_n : (batch_end - batch_start);
    mix_leaf_item_t* arr = (mix_leaf_item_t*)calloc(max_out ? max_out : 1u, sizeof(*arr));
    mix_chunk_ref_t* dead_roars = max_dead ? (mix_chunk_ref_t*)malloc((size_t)max_dead * sizeof(*dead_roars)) : NULL;
    mix_chunk_ref_t* dead_blobs = max_dead ? (mix_chunk_ref_t*)malloc((size_t)max_dead * sizeof(*dead_blobs)) : NULL;
    uint32_t ndead_r = 0u, ndead_b = 0u;
    if (!arr || (max_dead && (!dead_roars || !dead_blobs))) {
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        ddmx_part_release_rw(mx->st, lpid, 0);
        return DDMX_ERR_OOM;
    }

    uint32_t li = 0u, bi = batch_start, out_n = 0u;
    int64_t delta_keys = 0, delta_post = 0;
    rc = DDMX_OK;

    while ((li < old_n || bi < batch_end) && rc == DDMX_OK) {
        if (bi < batch_end) {
            const mix_l0_ent_t* pe = &mx->l0[mx->l0_ord[bi]];
            if (dyn_roar_card(&pe->add) == 0u && dyn_roar_card(&pe->del) == 0u) {
                bi++;
                continue;
            }
        }
        int cmp;
        if (li >= old_n) {
            cmp = 1;
        } else if (bi >= batch_end) {
            cmp = -1;
        } else {
            const mix_l0_ent_t* e = &mx->l0[mx->l0_ord[bi]];
            cmp = mix_cmp_slot_key(mx, snap, old_sl[li].prefix_be, old_sl[li].key_off, old_sl[li].key_len,
                (old_sl[li].flags & DD_MIX_FLAG_BLOB) != 0u, mx->l0_pool + e->koff, e->klen, e->prefix_be, 0);
        }

        if (cmp < 0) {
            rc = mix_leaf_item_borrow_slot(snap, used_bytes, &old_sl[li], &arr[out_n]);
            if (rc == DDMX_OK)
                out_n++;
            li++;
        } else if (cmp > 0) {
            const mix_l0_ent_t* e = &mx->l0[mx->l0_ord[bi++]];
            uint64_t na = dyn_roar_card(&e->add);
            if (na > 0u) {
                rc = mix_leaf_item_from_roar(mx, mx->l0_pool + e->koff, e->klen, &e->add, 1, NULL, &arr[out_n]);
                if (rc == DDMX_OK) {
                    out_n++;
                    delta_keys += 1;
                    delta_post += (int64_t)na;
                }
            }
        } else {
            const mix_lslot_t* sl = &old_sl[li++];
            const mix_l0_ent_t* e = &mx->l0[mx->l0_ord[bi++]];
            uint64_t old_card = sl->post_card;
            int had_roar = sl->post_tag == DD_MIX_POST_ROAR;
            mix_chunk_ref_t old_roar = { 0u, 0u, 0u };
            if (had_roar)
                memcpy(&old_roar, snap + sl->post_val, sizeof(old_roar));
            int had_blob = (sl->flags & DD_MIX_FLAG_BLOB) != 0u;
            mix_chunk_ref_t old_blob = { 0u, 0u, 0u };
            if (had_blob)
                memcpy(&old_blob, snap + sl->key_off, sizeof(old_blob));

            dyn_roar_t merged;
            rc = mix_lslot_read_post(mx, snap, sl, &merged);
            if (rc == DDMX_OK && dyn_roar_card(&e->del) > 0u && dyn_roar_op(&merged, &e->del, DYN_ROAR_ANDNOT) < 0)
                rc = DDMX_ERR_OOM;
            if (rc == DDMX_OK && dyn_roar_card(&e->add) > 0u && dyn_roar_op(&merged, &e->add, DYN_ROAR_OR) < 0)
                rc = DDMX_ERR_OOM;
            if (rc != DDMX_OK) {
                dyn_roar_clear(&merged);
                break;
            }
            uint64_t new_card = dyn_roar_card(&merged);
            delta_post += (int64_t)new_card - (int64_t)old_card;
            if (had_roar && ndead_r < max_dead)
                dead_roars[ndead_r++] = old_roar;
            if (new_card == 0u) {
                dyn_roar_clear(&merged);
                delta_keys -= 1;
                if (had_blob && ndead_b < max_dead)
                    dead_blobs[ndead_b++] = old_blob;
            } else {
                rc = mix_leaf_item_from_roar(mx, mx->l0_pool + e->koff, e->klen, &merged, 1,
                    had_blob ? &old_blob : NULL, &arr[out_n]);
                dyn_roar_clear(&merged);
                if (rc == DDMX_OK)
                    out_n++;
            }
        }
    }

    if (rc != DDMX_OK) {
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return rc;
    }

    if ((old_n == 0u) != (out_n == 0u)
        || (out_n > 0u && (arr[0].prefix_be != old_first_pre || arr[0].klen != old_first_klen)))
        *fence_dirty = 1;

    uint64_t need = (uint64_t)sizeof(mix_leaf_hdr_t);
    for (uint32_t i = 0u; i < out_n; i++)
        need += (uint64_t)mix_leaf_item_total_bytes(&arr[i]);

    if (need <= (uint64_t)mx->part_size) {
        (void)mix_leaf_pack_page(mx, lpid, page, prev_p1, next_p1, arr, out_n);
        ddmx_part_release_rw(mx->st, lpid, 1);
        for (uint32_t i = 0u; i < ndead_r; i++)
            mix_chunk_mark_dead(mx, dead_roars[i]);
        for (uint32_t i = 0u; i < ndead_b; i++)
            mix_chunk_mark_dead(mx, dead_blobs[i]);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        mix_propagate_delta(mx, path, depth, delta_post);
        sm->total_keys = (uint64_t)((int64_t)sm->total_keys + delta_keys);
        sm->total_entries = (uint64_t)((int64_t)sm->total_entries + delta_post);
        ddmx_store_mark_meta_dirty(mx->st);
        for (uint32_t j = batch_start; j < batch_end; j++) {
            mix_l0_ent_t* e = &mx->l0[mx->l0_ord[j]];
            uint64_t na = dyn_roar_card(&e->add), nd = dyn_roar_card(&e->del);
            dyn_roar_clear(&e->add);
            dyn_roar_clear(&e->del);
            mx->l0_delta_entries -= (int64_t)na - (int64_t)nd;
        }
        return DDMX_OK;
    }

    // Partition out[0..out_n) into K >= 2 leaves that each strictly fit in mx->part_size
    uint32_t kcap = 8u, nchunks = 0u;
    uint32_t* cstarts = (uint32_t*)malloc((size_t)(kcap + 1u) * sizeof(*cstarts));
    if (!cstarts) {
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return DDMX_ERR_OOM;
    }
    int did_two_way = 0;
    if (need <= (uint64_t)mx->part_size * 2u - (uint64_t)sizeof(mix_leaf_hdr_t)) {
        // Balanced 2-way split ONLY when BOTH left and right halves strictly fit in mx->part_size
        uint64_t total_items_b = need - (uint64_t)sizeof(mix_leaf_hdr_t);
        uint64_t half_b = total_items_b / 2u;
        uint64_t acc = 0u;
        uint32_t mid = 0u;
        for (uint32_t i = 0u; i + 1u < out_n; i++) {
            uint32_t ib = mix_leaf_item_total_bytes(&arr[i]);
            if (i > 0u && (uint64_t)sizeof(mix_leaf_hdr_t) + acc + (uint64_t)ib > (uint64_t)mx->part_size) {
                mid = i;
                break;
            }
            acc += (uint64_t)ib;
            mid = i + 1u;
            if (acc >= half_b)
                break;
        }
        uint64_t right_b = total_items_b - acc;
        if (mid > 0u && mid < out_n && (uint64_t)sizeof(mix_leaf_hdr_t) + acc <= (uint64_t)mx->part_size
            && (uint64_t)sizeof(mix_leaf_hdr_t) + right_b <= (uint64_t)mx->part_size) {
            cstarts[0] = 0u;
            cstarts[1] = mid;
            cstarts[2] = out_n;
            nchunks = 2u;
            did_two_way = 1;
        }
    }
    if (!did_two_way) {
        uint32_t target = (uint32_t)(((uint64_t)mx->part_size * 85u) / 100u);
        if (target < (uint32_t)sizeof(mix_leaf_hdr_t) + 128u)
            target = mx->part_size;
        uint32_t pos = 0u;
        while (pos < out_n) {
            if (nchunks >= kcap) {
                if (kcap > (UINT32_MAX >> 2)) {
                    free(cstarts);
                    ddmx_part_release_rw(mx->st, lpid, 0);
                    for (uint32_t i = 0u; i < out_n; i++)
                        mix_leaf_item_free(&arr[i]);
                    free(arr);
                    free(dead_roars);
                    free(dead_blobs);
                    return DDMX_ERR_OOM;
                }
                uint32_t nk = kcap << 1;
                uint32_t* ns = (uint32_t*)realloc(cstarts, (size_t)(nk + 1u) * sizeof(*ns));
                if (!ns) {
                    free(cstarts);
                    ddmx_part_release_rw(mx->st, lpid, 0);
                    for (uint32_t i = 0u; i < out_n; i++)
                        mix_leaf_item_free(&arr[i]);
                    free(arr);
                    free(dead_roars);
                    free(dead_blobs);
                    return DDMX_ERR_OOM;
                }
                cstarts = ns;
                kcap = nk;
            }
            cstarts[nchunks++] = pos;
            uint32_t cb = (uint32_t)sizeof(mix_leaf_hdr_t);
            uint32_t cnt = 0u;
            while (pos < out_n) {
                uint32_t ib = mix_leaf_item_total_bytes(&arr[pos]);
                if (cnt > 0u && (cb + ib > target || cb + ib > mx->part_size))
                    break;
                cb += ib;
                cnt++;
                pos++;
            }
        }
        cstarts[nchunks] = out_n;
    }

    if (nchunks < 2u) {
        free(cstarts);
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return DDMX_ERR_CORRUPT;
    }

    uint32_t nnew = nchunks - 1u;
    uint32_t* rpids = (uint32_t*)calloc(nnew, sizeof(*rpids));
    uint64_t* ctots = (uint64_t*)calloc(nchunks, sizeof(*ctots));
    mix_int_item_t* promos = (mix_int_item_t*)calloc(nnew, sizeof(*promos));
    // Pre-clone left-sibling lookup keys for c = 1..nnew-1 before mutating lpid (0 alloc/acquire during parent inserts)
    uint32_t nlook = nnew > 1u ? (nnew - 1u) : 0u;
    uint8_t** look_keys = nlook ? (uint8_t**)calloc(nlook, sizeof(*look_keys)) : NULL;
    uint32_t* look_klens = nlook ? (uint32_t*)calloc(nlook, sizeof(*look_klens)) : NULL;
    uint64_t* look_pres = nlook ? (uint64_t*)calloc(nlook, sizeof(*look_pres)) : NULL;
    if (!rpids || !ctots || !promos || (nlook && (!look_keys || !look_klens || !look_pres))) {
        free(cstarts);
        free(rpids);
        free(ctots);
        free(promos);
        free(look_keys);
        free(look_klens);
        free(look_pres);
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return DDMX_ERR_OOM;
    }

    uint32_t alloced = 0u;
    for (uint32_t c = 0u; c < nnew && rc == DDMX_OK; c++) {
        const mix_leaf_item_t* sli = &arr[cstarts[c + 1u]];
        rc = mix_sep_from_leaf_item(sli, 0u, 0u, &promos[c]);
        if (rc == DDMX_OK && c + 1u < nnew) {
            look_pres[c] = sli->prefix_be;
            if (sli->is_blob) {
                rc = mix_chunk_read(mx, DD_MIX_BLOB_MAGIC, sli->blob_ref, &look_keys[c]);
                if (rc == DDMX_OK)
                    look_klens[c] = sli->blob_ref.total_bytes;
            } else if (sli->klen > 8u) {
                look_keys[c] = (uint8_t*)malloc(sli->klen);
                if (!look_keys[c])
                    rc = DDMX_ERR_OOM;
                else {
                    memcpy(look_keys[c], sli->key, sli->klen);
                    look_klens[c] = sli->klen;
                }
            } else {
                look_klens[c] = sli->klen;
            }
        }
        if (rc == DDMX_OK)
            rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &rpids[c]);
        if (rc == DDMX_OK)
            alloced++;
    }
    if (rc != DDMX_OK) {
        for (uint32_t c = 0u; c < alloced; c++)
            (void)ddmx_part_free(mx->st, rpids[c]);
        for (uint32_t c = 0u; c < nnew; c++)
            mix_int_item_free(&promos[c]);
        for (uint32_t c = 0u; c < nlook; c++)
            free(look_keys[c]);
        free(look_keys);
        free(look_klens);
        free(look_pres);
        free(cstarts);
        free(rpids);
        free(ctots);
        free(promos);
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return rc;
    }

    // Pack all right leaves first; abort cleanly if any acquire fails
    for (uint32_t c = 0u; c < nnew && rc == DDMX_OK; c++) {
        void* rptr = NULL;
        rc = ddmx_part_acquire_rw(mx->st, rpids[c], &rptr);
        if (rc != DDMX_OK)
            break;
        uint32_t lp1 = (c == 0u) ? (lpid + 1u) : (rpids[c - 1u] + 1u);
        uint32_t np1 = (c + 1u < nnew) ? (rpids[c + 1u] + 1u) : next_p1;
        ctots[c + 1u] = mix_leaf_pack_page(mx, rpids[c], (uint8_t*)rptr, lp1, np1, arr + cstarts[c + 1u],
            cstarts[c + 2u] - cstarts[c + 1u]);
        ddmx_part_release_rw(mx->st, rpids[c], 1);
        promos[c].child_p1 = rpids[c] + 1u;
        promos[c].child_postings = ctots[c + 1u];
    }
    if (rc != DDMX_OK) {
        for (uint32_t c = 0u; c < nnew; c++) {
            (void)ddmx_part_free(mx->st, rpids[c]);
            mix_int_item_free(&promos[c]);
        }
        for (uint32_t c = 0u; c < nlook; c++)
            free(look_keys[c]);
        free(look_keys);
        free(look_klens);
        free(look_pres);
        free(cstarts);
        free(rpids);
        free(ctots);
        free(promos);
        ddmx_part_release_rw(mx->st, lpid, 0);
        for (uint32_t i = 0u; i < out_n; i++)
            mix_leaf_item_free(&arr[i]);
        free(arr);
        free(dead_roars);
        free(dead_blobs);
        return rc;
    }

    ctots[0] = mix_leaf_pack_page(mx, lpid, page, prev_p1, rpids[0] + 1u, arr, cstarts[1]);
    ddmx_part_release_rw(mx->st, lpid, 1);

    uint32_t last_rpid = rpids[nnew - 1u];
    if (next_p1 != 0u) {
        void* nptr = NULL;
        if (ddmx_part_acquire_rw(mx->st, next_p1 - 1u, &nptr) == DDMX_OK) {
            ((mix_leaf_hdr_t*)nptr)->prev_p1 = last_rpid + 1u;
            ddmx_part_release_rw(mx->st, next_p1 - 1u, 1);
        }
    } else {
        sm->last_leaf_p1 = last_rpid + 1u;
    }

    for (uint32_t i = 0u; i < out_n; i++)
        mix_leaf_item_free(&arr[i]);
    free(arr);

    sm->leaf_count += nnew;
    sm->total_keys = (uint64_t)((int64_t)sm->total_keys + delta_keys);
    sm->total_entries = (uint64_t)((int64_t)sm->total_entries + delta_post);
    ddmx_store_mark_meta_dirty(mx->st);
    *fence_dirty = 1;

    // Insert all K - 1 promoted separators into parent with exact telescoping posting deltas
    int64_t first_delta = (int64_t)(ctots[0] + ctots[1]) - (int64_t)old_ltot;
    rc = mix_insert_into_parent(mx, path, depth, lpid + 1u, ctots[0], &promos[0], first_delta);
    for (uint32_t c = 1u; c < nnew && rc == DDMX_OK; c++) {
        uint8_t stk[8];
        const uint8_t* kp = look_keys[c - 1u];
        uint32_t kl = look_klens[c - 1u];
        if (!kp) {
            mix_unpack_prefix(look_pres[c - 1u], stk);
            kp = stk;
        }
        mix_path_step_t rpath[DD_MIX_MAX_HEIGHT];
        uint32_t rdepth = 0u, rlpid = DDMX_INVALID_ID;
        rc = mix_descend(mx, kp, kl, 0, 0, rpath, &rdepth, &rlpid);
        if (rc == DDMX_OK)
            rc = mix_insert_into_parent(mx, rpath, rdepth, rpids[c - 1u] + 1u, ctots[c], &promos[c],
                (int64_t)ctots[c + 1u]);
    }
    if (rc == DDMX_OK) {
        for (uint32_t i = 0u; i < ndead_r; i++)
            mix_chunk_mark_dead(mx, dead_roars[i]);
        for (uint32_t i = 0u; i < ndead_b; i++)
            mix_chunk_mark_dead(mx, dead_blobs[i]);
        for (uint32_t j = batch_start; j < batch_end; j++) {
            mix_l0_ent_t* e = &mx->l0[mx->l0_ord[j]];
            uint64_t na = dyn_roar_card(&e->add), nd = dyn_roar_card(&e->del);
            dyn_roar_clear(&e->add);
            dyn_roar_clear(&e->del);
            mx->l0_delta_entries -= (int64_t)na - (int64_t)nd;
        }
    } else {
        mix_fence_invalidate(mx);
    }
    free(dead_roars);
    free(dead_blobs);
    for (uint32_t c = 0u; c < nnew; c++)
        mix_int_item_free(&promos[c]);
    for (uint32_t c = 0u; c < nlook; c++)
        free(look_keys[c]);
    free(look_keys);
    free(look_klens);
    free(look_pres);
    free(cstarts);
    free(rpids);
    free(ctots);
    free(promos);
    return rc;
}

static int mix_bulk_load_impl(dd_mix_t* mx, const dd_mix_bulk_ent_t* ents, size_t n);

int dd_mix_flush(dd_mix_t* mx)
{
    if (!mx)
        return DDMX_OK;
    if (mx->l0_count == 0u) {
        if (!mx->fence_dirty)
            return DDMX_OK;
        if (mx->read_only)
            return DDMX_ERR_RDONLY;
        return mix_fence_rebuild(mx);
    }
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    int rc = mix_l0_ensure_sorted(mx);
    if (rc != DDMX_OK)
        return rc;

    dd_mix_smeta_t* sm = mix_smeta(mx);
    // Empty-tree fast path: build the entire sorted L0 via bottom-up bulk loader in one pass
    if (sm->root_p1 == 0u) {
        uint32_t nlive = 0u;
        for (uint32_t i = 0u; i < mx->l0_count; i++) {
            if (dyn_roar_card(&mx->l0[mx->l0_ord[i]].add) > 0u)
                nlive++;
        }
        if (nlive == 0u) {
            mix_l0_clear(mx);
            return mx->fence_dirty ? mix_fence_clear(mx) : DDMX_OK;
        }
        dd_mix_bulk_ent_t* ents = (dd_mix_bulk_ent_t*)malloc((size_t)nlive * sizeof(*ents));
        if (!ents)
            return DDMX_ERR_OOM;
        uint32_t w = 0u;
        for (uint32_t i = 0u; i < mx->l0_count; i++) {
            const mix_l0_ent_t* e = &mx->l0[mx->l0_ord[i]];
            if (dyn_roar_card(&e->add) > 0u) {
                ents[w].key = mx->l0_pool + e->koff;
                ents[w].klen = e->klen;
                ents[w].post = &e->add;
                w++;
            }
        }
        rc = mix_bulk_load_impl(mx, ents, (size_t)w);
        free(ents);
        if (rc == DDMX_OK)
            mix_l0_clear(mx);
        return rc;
    }

    uint8_t* pcopy = NULL;
    size_t pcopy_cap = 0u;
    int fence_dirty = (int)mx->fence_dirty;
    uint32_t i = 0u;
    while (i < mx->l0_count) {
        const mix_l0_ent_t* e0 = &mx->l0[mx->l0_ord[i]];
        if (dyn_roar_card(&e0->add) == 0u && dyn_roar_card(&e0->del) == 0u) {
            i++;
            continue;
        }
        mix_path_step_t path[DD_MIX_MAX_HEIGHT];
        uint32_t depth = 0u, lpid = DDMX_INVALID_ID;
        rc = mix_descend(mx, mx->l0_pool + e0->koff, e0->klen, 0, 0, path, &depth, &lpid);
        if (rc != DDMX_OK || lpid == DDMX_INVALID_ID)
            break;

        int has_upper = 0;
        uint64_t up_pre = 0ull;
        uint8_t* up_buf = NULL;
        uint32_t up_len = 0u;
        rc = mix_path_upper_sep(mx, path, depth, &has_upper, &up_pre, &up_buf, &up_len);
        if (rc != DDMX_OK)
            break;

        uint32_t batch_end = i + 1u;
        if (!has_upper) {
            batch_end = mx->l0_count;
        } else {
            while (batch_end < mx->l0_count) {
                const mix_l0_ent_t* ej = &mx->l0[mx->l0_ord[batch_end]];
                int cmp;
                if (ej->prefix_be != up_pre)
                    cmp = ej->prefix_be < up_pre ? -1 : 1;
                else
                    cmp = mix_cmp_exact(mx->l0_pool + ej->koff, ej->klen, up_buf, up_len);
                if (cmp >= 0)
                    break;
                batch_end++;
            }
        }
        free(up_buf);

        rc = mix_flush_leaf_batch(mx, lpid, path, depth, i, batch_end, &pcopy, &pcopy_cap, &fence_dirty);
        if (rc != DDMX_OK)
            break;
        i = batch_end;
    }
    free(pcopy);
    if (fence_dirty) {
        int frc = mix_fence_rebuild(mx);
        if (rc == DDMX_OK)
            rc = frc;
    }
    if (rc == DDMX_OK)
        mix_l0_clear(mx);
    return rc;
}

// ==================== Bottom-Up Bulk Loader ====================

static int mix_bulk_build_levels(dd_mix_t* mx, uint32_t* child_p1s, uint64_t* child_posts,
    mix_int_item_t* seps, uint32_t nchildren, uint32_t height)
{
    dd_mix_smeta_t* sm = mix_smeta(mx);
    if (nchildren == 1u) {
        sm->root_p1 = child_p1s[0];
        sm->height = height;
        ddmx_store_mark_meta_dirty(mx->st);
        return DDMX_OK;
    }
    uint32_t fill_limit = (uint32_t)(((uint64_t)mx->part_size * 9u) / 10u);
    if (fill_limit < sizeof(mix_int_hdr_t) + 128u)
        fill_limit = mx->part_size;

    uint32_t ncap = (nchildren / 2u) + 2u;
    uint32_t* next_p1s = (uint32_t*)malloc((size_t)ncap * sizeof(*next_p1s));
    uint64_t* next_posts = (uint64_t*)malloc((size_t)ncap * sizeof(*next_posts));
    mix_int_item_t* next_seps = (mix_int_item_t*)calloc(ncap, sizeof(*next_seps));
    if (!next_p1s || !next_posts || !next_seps) {
        free(next_p1s);
        free(next_posts);
        free(next_seps);
        return DDMX_ERR_OOM;
    }

    uint32_t nnext = 0u, ci = 0u;
    int rc = DDMX_OK;
    while (ci < nchildren) {
        uint32_t c0_p1 = child_p1s[ci];
        uint64_t c0_post = child_posts[ci];
        uint32_t start_sep = ci;
        uint32_t bytes = (uint32_t)sizeof(mix_int_hdr_t);
        uint32_t cnt = 0u;
        ci++;
        while (ci < nchildren) {
            uint32_t addb = mix_int_item_total_bytes(&seps[ci - 1u]);
            if (cnt > 0u && bytes + addb > fill_limit)
                break;
            bytes += addb;
            cnt++;
            ci++;
        }
        // Avoid leaving a trailing lone child without any separator in a separate parent
        if (ci + 1u == nchildren && cnt > 1u) {
            ci--;
            cnt--;
        }

        uint32_t pid = 0u;
        rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &pid);
        if (rc != DDMX_OK)
            break;
        void* ptr = NULL;
        rc = ddmx_part_acquire_rw(mx->st, pid, &ptr);
        if (rc != DDMX_OK) {
            (void)ddmx_part_free(mx->st, pid);
            break;
        }
        uint64_t tot = mix_int_pack_page(mx, pid, (uint8_t*)ptr, c0_p1, c0_post, seps + start_sep, cnt);
        ddmx_part_release_rw(mx->st, pid, 1);
        sm->int_count++;

        if (nnext > 0u) {
            // Separator between previous internal node and this one is seps[start_sep - 1]
            next_seps[nnext - 1u] = seps[start_sep - 1u];
            next_seps[nnext - 1u].child_p1 = pid + 1u;
            next_seps[nnext - 1u].child_postings = tot;
            seps[start_sep - 1u].owns_key = 0;
        }
        next_p1s[nnext] = pid + 1u;
        next_posts[nnext] = tot;
        nnext++;
    }

    if (rc == DDMX_OK)
        rc = mix_bulk_build_levels(mx, next_p1s, next_posts, next_seps, nnext, height + 1u);

    for (uint32_t i = 0u; i + 1u < nnext; i++)
        mix_int_item_free(&next_seps[i]);
    free(next_p1s);
    free(next_posts);
    free(next_seps);
    return rc;
}

static int mix_bulk_load_impl(dd_mix_t* mx, const dd_mix_bulk_ent_t* ents, size_t n)
{
    if (n == 0u)
        return DDMX_OK;

    uint32_t fill_limit = (uint32_t)(((uint64_t)mx->part_size * 9u) / 10u);
    if (fill_limit < sizeof(mix_leaf_hdr_t) + 128u)
        fill_limit = mx->part_size;

    uint32_t lcap = 16u, nleaves = 0u;
    uint32_t* leaf_p1s = (uint32_t*)malloc((size_t)lcap * sizeof(*leaf_p1s));
    uint64_t* leaf_posts = (uint64_t*)malloc((size_t)lcap * sizeof(*leaf_posts));
    mix_int_item_t* seps = (mix_int_item_t*)calloc(lcap, sizeof(*seps));
    uint32_t cur_cap = 256u;
    mix_leaf_item_t* cur = (mix_leaf_item_t*)calloc(cur_cap, sizeof(*cur));
    if (!leaf_p1s || !leaf_posts || !seps || !cur) {
        free(leaf_p1s);
        free(leaf_posts);
        free(seps);
        free(cur);
        return DDMX_ERR_OOM;
    }

    uint32_t cur_n = 0u, cur_bytes = (uint32_t)sizeof(mix_leaf_hdr_t);
    uint64_t total_keys = 0u, total_entries = 0u;
    int rc = DDMX_OK;

    for (size_t i = 0u; i <= n; i++) {
        mix_leaf_item_t item;
        int has_item = 0;
        if (i < n) {
            if (dyn_roar_card(ents[i].post) == 0u)
                continue;
            rc = mix_leaf_item_from_roar(mx, ents[i].key, ents[i].klen, ents[i].post, 1, NULL, &item);
            if (rc != DDMX_OK)
                break;
            has_item = 1;
        }
        uint32_t item_b = has_item ? mix_leaf_item_total_bytes(&item) : 0u;
        int flush_leaf = (cur_n > 0u) && (!has_item || cur_bytes + item_b > fill_limit);
        if (flush_leaf) {
            uint32_t pid = 0u;
            rc = ddmx_part_alloc(mx->st, DDMX_PART_ACTIVE, &pid);
            if (rc != DDMX_OK) {
                if (has_item)
                    mix_leaf_item_free(&item);
                break;
            }
            if (nleaves == lcap) {
                uint32_t nlc = lcap * 2u;
                uint32_t* np1 = (uint32_t*)realloc(leaf_p1s, (size_t)nlc * sizeof(*np1));
                uint64_t* npo = (uint64_t*)realloc(leaf_posts, (size_t)nlc * sizeof(*npo));
                mix_int_item_t* nsp = (mix_int_item_t*)realloc(seps, (size_t)nlc * sizeof(*nsp));
                if (!np1 || !npo || !nsp) {
                    if (np1)
                        leaf_p1s = np1;
                    if (npo)
                        leaf_posts = npo;
                    if (nsp)
                        seps = nsp;
                    (void)ddmx_part_free(mx->st, pid);
                    if (has_item)
                        mix_leaf_item_free(&item);
                    rc = DDMX_ERR_OOM;
                    break;
                }
                leaf_p1s = np1;
                leaf_posts = npo;
                seps = nsp;
                memset(seps + lcap, 0, (size_t)(nlc - lcap) * sizeof(*seps));
                lcap = nlc;
            }
            uint32_t prev_p1 = nleaves > 0u ? leaf_p1s[nleaves - 1u] : 0u;
            void* ptr = NULL;
            rc = ddmx_part_acquire_rw(mx->st, pid, &ptr);
            if (rc != DDMX_OK) {
                (void)ddmx_part_free(mx->st, pid);
                if (has_item)
                    mix_leaf_item_free(&item);
                break;
            }
            uint64_t ltot = mix_leaf_pack_page(mx, pid, (uint8_t*)ptr, prev_p1, 0u, cur, cur_n);
            ddmx_part_release_rw(mx->st, pid, 1);

            if (prev_p1 != 0u) {
                void* pptr = NULL;
                if (ddmx_part_acquire_rw(mx->st, prev_p1 - 1u, &pptr) == DDMX_OK) {
                    ((mix_leaf_hdr_t*)pptr)->next_p1 = pid + 1u;
                    ddmx_part_release_rw(mx->st, prev_p1 - 1u, 1);
                }
                rc = mix_sep_from_leaf_item(&cur[0], pid + 1u, ltot, &seps[nleaves - 1u]);
                if (rc != DDMX_OK) {
                    if (has_item)
                        mix_leaf_item_free(&item);
                    break;
                }
            }
            leaf_p1s[nleaves] = pid + 1u;
            leaf_posts[nleaves] = ltot;
            nleaves++;
            total_keys += cur_n;
            total_entries += ltot;

            for (uint32_t k = 0u; k < cur_n; k++)
                mix_leaf_item_free(&cur[k]);
            cur_n = 0u;
            cur_bytes = (uint32_t)sizeof(mix_leaf_hdr_t);
        }
        if (has_item) {
            if (cur_n == cur_cap) {
                uint32_t ncc = cur_cap * 2u;
                mix_leaf_item_t* nc = (mix_leaf_item_t*)realloc(cur, (size_t)ncc * sizeof(*nc));
                if (!nc) {
                    mix_leaf_item_free(&item);
                    rc = DDMX_ERR_OOM;
                    break;
                }
                cur = nc;
                cur_cap = ncc;
            }
            cur[cur_n++] = item;
            cur_bytes += item_b;
        }
    }

    for (uint32_t k = 0u; k < cur_n; k++)
        mix_leaf_item_free(&cur[k]);
    free(cur);

    if (rc == DDMX_OK && nleaves > 0u) {
        dd_mix_smeta_t* sm = mix_smeta(mx);
        sm->first_leaf_p1 = leaf_p1s[0];
        sm->last_leaf_p1 = leaf_p1s[nleaves - 1u];
        sm->leaf_count = nleaves;
        sm->int_count = 0u;
        sm->total_keys = total_keys;
        sm->total_entries = total_entries;
        rc = mix_bulk_build_levels(mx, leaf_p1s, leaf_posts, seps, nleaves, 1u);
        if (rc == DDMX_OK)
            rc = mix_fence_rebuild(mx);
    }

    for (uint32_t i = 0u; i + 1u < nleaves; i++)
        mix_int_item_free(&seps[i]);
    free(leaf_p1s);
    free(leaf_posts);
    free(seps);
    return rc;
}

int dd_mix_bulk_load(dd_mix_t* mx, const dd_mix_bulk_ent_t* ents, size_t n)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    mix_l0_clear(mx);
    return mix_bulk_load_impl(mx, ents, n);
}

// ==================== Public Write / Unique API ====================

int dd_mix_add(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t docno)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    uint64_t h = mix_hash_bytes(key, klen);
    mix_l0_ent_t* e = NULL;
    int rc = mix_l0_get_or_create(mx, key, klen, h, &e);
    if (rc != DDMX_OK)
        return rc;
    if (dyn_roar_has(&e->del, docno)) {
        dyn_roar_remove(&e->del, docno);
        mx->l0_delta_entries++;
        return DDMX_OK;
    }
    if (!dyn_roar_has(&e->add, docno)) {
        if (dyn_roar_add(&e->add, docno) < 0)
            return DDMX_ERR_OOM;
        mx->l0_delta_entries++;
    }
    if (mx->l0_count >= DD_MIX_L0_FLUSH_KEYS || mx->l0_pool_n >= (16u * 1024u * 1024u))
        return dd_mix_flush(mx);
    return DDMX_OK;
}

int dd_mix_remove(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t docno)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    uint64_t h = mix_hash_bytes(key, klen);
    mix_l0_ent_t* e = mix_l0_find(mx, key, klen, h);
    if (e) {
        if (dyn_roar_has(&e->add, docno)) {
            dyn_roar_remove(&e->add, docno);
            mx->l0_delta_entries--;
            return DDMX_OK;
        }
        if (dyn_roar_has(&e->del, docno))
            return DDMX_OK;
    }
    // Check if (key, docno) actually exists in base B+Tree before recording removal
    int has_base = 0;
    int rc = mix_btree_point(mx, key, klen, 0, NULL, NULL, docno, &has_base);
    if (rc != DDMX_OK || !has_base)
        return rc;
    if (!e) {
        rc = mix_l0_get_or_create(mx, key, klen, h, &e);
        if (rc != DDMX_OK)
            return rc;
    }
    if (dyn_roar_add(&e->del, docno) < 0)
        return DDMX_ERR_OOM;
    mx->l0_delta_entries--;
    if (mx->l0_count >= DD_MIX_L0_FLUSH_KEYS || mx->l0_pool_n >= (16u * 1024u * 1024u))
        return dd_mix_flush(mx);
    return DDMX_OK;
}

int dd_mix_has_other(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t self_docno)
{
    uint64_t h = mix_hash_bytes(key, klen);
    const mix_l0_ent_t* e = mix_l0_find(mx, key, klen, h);
    if (!e) {
        uint32_t card = 0u;
        int has_self = 0;
        int rc = mix_btree_point(mx, key, klen, 0, NULL, &card, self_docno, &has_self);
        if (rc != DDMX_OK)
            return rc;
        if (card == 0u)
            return 0;
        if (card == 1u && self_docno != UINT32_MAX && has_self)
            return 0;
        return 1;
    }
    dyn_roar_t post;
    int rc = mix_btree_point(mx, key, klen, 1, &post, NULL, UINT32_MAX, NULL);
    if (rc != DDMX_OK)
        return rc;
    if (dyn_roar_card(&e->del) > 0u && dyn_roar_op(&post, &e->del, DYN_ROAR_ANDNOT) < 0) {
        dyn_roar_clear(&post);
        return DDMX_ERR_OOM;
    }
    if (dyn_roar_card(&e->add) > 0u && dyn_roar_op(&post, &e->add, DYN_ROAR_OR) < 0) {
        dyn_roar_clear(&post);
        return DDMX_ERR_OOM;
    }
    uint64_t card = dyn_roar_card(&post);
    int hit = 1;
    if (card == 0u || (card == 1u && self_docno != UINT32_MAX && dyn_roar_has(&post, self_docno)))
        hit = 0;
    dyn_roar_clear(&post);
    return hit;
}

// ==================== Query / Scan / Walk / Card ====================

static int mix_point_effective(dd_mix_t* mx, const uint8_t* k, uint32_t klen, dyn_roar_t* out, int* out_found)
{
    memset(out, 0, sizeof(*out));
    *out_found = 0;
    int rc = mix_btree_point(mx, k, klen, 1, out, NULL, UINT32_MAX, NULL);
    if (rc != DDMX_OK)
        return rc;
    const mix_l0_ent_t* e = mix_l0_find(mx, k, klen, mix_hash_bytes(k, klen));
    if (e) {
        if (dyn_roar_card(&e->del) > 0u && dyn_roar_op(out, &e->del, DYN_ROAR_ANDNOT) < 0) {
            dyn_roar_clear(out);
            return DDMX_ERR_OOM;
        }
        if (dyn_roar_card(&e->add) > 0u && dyn_roar_op(out, &e->add, DYN_ROAR_OR) < 0) {
            dyn_roar_clear(out);
            return DDMX_ERR_OOM;
        }
    }
    if (dyn_roar_card(out) > 0u)
        *out_found = 1;
    return DDMX_OK;
}

// Forward B+Tree leaf cursor
typedef struct {
    dd_mix_t* mx;
    const uint8_t* page;
    uint32_t lpid;
    uint32_t idx;
    uint32_t nkeys;
    uint32_t end_lpid;
    // exclusive when lpid == end_lpid
    uint32_t end_idx;
    int valid;
} mix_cur_t;

static void mix_cur_close(mix_cur_t* c)
{
    if (c->lpid != DDMX_INVALID_ID) {
        ddmx_part_release_ro(c->mx->st, c->lpid);
        c->lpid = DDMX_INVALID_ID;
        c->page = NULL;
    }
    c->valid = 0;
}

static int mix_cur_seek_lower(dd_mix_t* mx, const uint8_t* k, uint32_t klen, int incl, uint32_t* out_lpid,
    uint32_t* out_idx)
{
    *out_lpid = DDMX_INVALID_ID;
    *out_idx = 0u;
    if (mix_smeta_const(mx)->root_p1 == 0u)
        return DDMX_OK;
    uint64_t kpre = mix_prefix_be(k, klen);
    uint32_t lpid = mix_fence_lookup(mx, klen, kpre, 1);
    if (lpid == DDMX_INVALID_ID) {
        mix_path_step_t path[DD_MIX_MAX_HEIGHT];
        uint32_t depth = 0u;
        // incl=1 -> lower_bound (upper_incl=0); incl=0 -> upper_bound (upper_incl=1)
        int rc = mix_descend(mx, k, klen, 1, incl ? 0 : 1, path, &depth, &lpid);
        if (rc != DDMX_OK || lpid == DDMX_INVALID_ID)
            return rc;
    }
    while (lpid != DDMX_INVALID_ID) {
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, lpid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        uint32_t pos = mix_leaf_search(mx, page, k, klen, kpre, 1, incl ? 0 : 1, NULL);
        uint32_t next_p1 = h->next_p1;
        uint32_t nk = h->nkeys;
        ddmx_part_release_ro(mx->st, lpid);
        if (pos < nk) {
            *out_lpid = lpid;
            *out_idx = pos;
            return DDMX_OK;
        }
        lpid = next_p1 ? next_p1 - 1u : DDMX_INVALID_ID;
    }
    return DDMX_OK;
}

static int mix_cur_open_range(dd_mix_t* mx, const dd_mix_interval_t* iv, mix_cur_t* c)
{
    memset(c, 0, sizeof(*c));
    c->mx = mx;
    c->lpid = DDMX_INVALID_ID;
    c->end_lpid = DDMX_INVALID_ID;
    if (mix_smeta_const(mx)->root_p1 == 0u)
        return DDMX_OK;
    uint32_t s_lpid = DDMX_INVALID_ID, s_idx = 0u;
    int rc = mix_cur_seek_lower(mx, iv->lo, iv->lo_n, iv->lo_incl, &s_lpid, &s_idx);
    if (rc != DDMX_OK || s_lpid == DDMX_INVALID_ID)
        return rc;
    uint32_t e_lpid = DDMX_INVALID_ID, e_idx = 0u;
    rc = mix_cur_seek_lower(mx, iv->hi, iv->hi_n, iv->hi_incl ? 0 : 1, &e_lpid, &e_idx);
    if (rc != DDMX_OK)
        return rc;
    if (s_lpid == e_lpid && s_idx >= e_idx)
        return DDMX_OK;
    const void* ptr = NULL;
    rc = ddmx_part_acquire_ro(mx->st, s_lpid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
    c->lpid = s_lpid;
    c->page = (const uint8_t*)ptr;
    c->idx = s_idx;
    c->nkeys = h->nkeys;
    c->end_lpid = e_lpid;
    c->end_idx = e_idx;
    c->valid = 1;
    // Check upper bound on first element in case lo > hi across different leaves
    if (e_lpid != DDMX_INVALID_ID) {
        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(c->page + sizeof(*h)) + c->idx;
        int cmp = mix_cmp_slot_key(mx, c->page, sl->prefix_be, sl->key_off, sl->key_len,
            (sl->flags & DD_MIX_FLAG_BLOB) != 0u, iv->hi, iv->hi_n, mix_prefix_be(iv->hi, iv->hi_n), 1);
        if (cmp > 0 || (cmp == 0 && !iv->hi_incl))
            mix_cur_close(c);
    }
    return DDMX_OK;
}

static int mix_cur_next(mix_cur_t* c)
{
    if (!c->valid)
        return DDMX_OK;
    c->idx++;
    for (;;) {
        uint32_t lim = (c->lpid == c->end_lpid) ? c->end_idx : c->nkeys;
        if (c->idx < lim)
            return DDMX_OK;
        if (c->lpid == c->end_lpid) {
            mix_cur_close(c);
            return DDMX_OK;
        }
        uint32_t next_p1 = ((const mix_leaf_hdr_t*)(const void*)c->page)->next_p1;
        ddmx_part_release_ro(c->mx->st, c->lpid);
        c->lpid = DDMX_INVALID_ID;
        c->page = NULL;
        if (next_p1 == 0u) {
            c->valid = 0;
            return DDMX_OK;
        }
        uint32_t npid = next_p1 - 1u;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(c->mx->st, npid, &ptr);
        if (rc != DDMX_OK) {
            c->valid = 0;
            return rc;
        }
        c->lpid = npid;
        c->page = (const uint8_t*)ptr;
        c->nkeys = ((const mix_leaf_hdr_t*)ptr)->nkeys;
        c->idx = 0u;
    }
}

int dd_mix_scan(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, dyn_roar_t* out, uint64_t* keys_examined)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    // Check if any interval requires range scan (exact lookups use O(1) L0 hash table without sorting/flushing!)
    int has_range = 0;
    for (int i = 0; i < niv; i++) {
        if (!iv[i].exact) {
            has_range = 1;
            break;
        }
    }
    if (has_range && mx->l0_count > 0u) {
        if (mx->l0_count > DD_MIX_L0_SCAN_MERGE_MAX && !mx->read_only) {
            int rc = dd_mix_flush(mx);
            if (rc != DDMX_OK)
                return rc;
        } else {
            int rc = mix_l0_ensure_sorted(mx);
            if (rc != DDMX_OK)
                return rc;
        }
    }

    for (int i = 0; i < niv; i++) {
        if (iv[i].exact) {
            // Fast exact path: skip L0 hash completely when L0 is empty
            const mix_l0_ent_t* e = mx->l0_count > 0u
                ? mix_l0_find(mx, iv[i].lo, iv[i].lo_n, mix_hash_bytes(iv[i].lo, iv[i].lo_n))
                : NULL;
            if (!e) {
                uint64_t kpre = mix_prefix_be(iv[i].lo, iv[i].lo_n);
                uint32_t lpid = mix_fence_lookup(mx, iv[i].lo_n, kpre, 0);
                int rc = DDMX_OK;
                if (lpid == DDMX_INVALID_ID) {
                    mix_path_step_t path[DD_MIX_MAX_HEIGHT];
                    uint32_t depth = 0u;
                    rc = mix_descend(mx, iv[i].lo, iv[i].lo_n, 0, 0, path, &depth, &lpid);
                    if (rc != DDMX_OK)
                        return rc;
                }
                if (lpid != DDMX_INVALID_ID) {
                    const void* ptr = NULL;
                    rc = ddmx_part_acquire_ro(mx->st, lpid, &ptr);
                    if (rc != DDMX_OK)
                        return rc;
                    int found = 0;
                    uint32_t pos = mix_leaf_search(mx, (const uint8_t*)ptr, iv[i].lo, iv[i].lo_n, kpre, 0, 0, &found);
                    if (found) {
                        if (keys_examined)
                            (*keys_examined)++;
                        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)((const uint8_t*)ptr + sizeof(mix_leaf_hdr_t)) + pos;
                        rc = mix_lslot_or_into(mx, (const uint8_t*)ptr, sl, out);
                    }
                    ddmx_part_release_ro(mx->st, lpid);
                    if (rc != DDMX_OK)
                        return rc;
                }
            } else {
                dyn_roar_t eff;
                int found = 0;
                int rc = mix_point_effective(mx, iv[i].lo, iv[i].lo_n, &eff, &found);
                if (rc != DDMX_OK)
                    return rc;
                if (found) {
                    if (keys_examined)
                        (*keys_examined)++;
                    rc = dyn_roar_op(out, &eff, DYN_ROAR_OR) < 0 ? DDMX_ERR_OOM : DDMX_OK;
                }
                dyn_roar_clear(&eff);
                if (rc != DDMX_OK)
                    return rc;
            }
            continue;
        }

        // Range scan with optional 2-way merge against tiny sorted L0!
        mix_cur_t cur;
        int rc = mix_cur_open_range(mx, &iv[i], &cur);
        if (rc != DDMX_OK)
            return rc;
        uint32_t l0_lo = 0u, l0_hi = 0u;
        if (mx->l0_count > 0u) {
            l0_lo = mix_l0_bound(mx, iv[i].lo, iv[i].lo_n, iv[i].lo_incl ? 0 : 1);
            l0_hi = mix_l0_bound(mx, iv[i].hi, iv[i].hi_n, iv[i].hi_incl ? 1 : 0);
        }
        uint32_t li = l0_lo;
        uint64_t ke = 0u;
        while (cur.valid || li < l0_hi) {
            int cmp;
            if (!cur.valid) {
                cmp = 1;
            } else if (li >= l0_hi) {
                cmp = -1;
            } else {
                const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(cur.page + sizeof(mix_leaf_hdr_t)) + cur.idx;
                const mix_l0_ent_t* le = &mx->l0[mx->l0_ord[li]];
                cmp = mix_cmp_slot_key(mx, cur.page, sl->prefix_be, sl->key_off, sl->key_len,
                    (sl->flags & DD_MIX_FLAG_BLOB) != 0u, mx->l0_pool + le->koff, le->klen, le->prefix_be, 0);
            }
            if (cmp < 0) {
                const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(cur.page + sizeof(mix_leaf_hdr_t)) + cur.idx;
                ke++;
                rc = mix_lslot_or_into(mx, cur.page, sl, out);
                if (rc == DDMX_OK)
                    rc = mix_cur_next(&cur);
            } else if (cmp > 0) {
                const mix_l0_ent_t* le = &mx->l0[mx->l0_ord[li++]];
                if (dyn_roar_card(&le->add) > 0u) {
                    ke++;
                    rc = dyn_roar_op(out, &le->add, DYN_ROAR_OR) < 0 ? DDMX_ERR_OOM : DDMX_OK;
                }
            } else {
                // Key exists in both B+Tree and L0 -> merge (base \ del) U add
                const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(cur.page + sizeof(mix_leaf_hdr_t)) + cur.idx;
                const mix_l0_ent_t* le = &mx->l0[mx->l0_ord[li++]];
                dyn_roar_t tmp;
                rc = mix_lslot_read_post(mx, cur.page, sl, &tmp);
                if (rc == DDMX_OK && dyn_roar_card(&le->del) > 0u && dyn_roar_op(&tmp, &le->del, DYN_ROAR_ANDNOT) < 0)
                    rc = DDMX_ERR_OOM;
                if (rc == DDMX_OK && dyn_roar_card(&le->add) > 0u && dyn_roar_op(&tmp, &le->add, DYN_ROAR_OR) < 0)
                    rc = DDMX_ERR_OOM;
                if (rc == DDMX_OK && dyn_roar_card(&tmp) > 0u) {
                    ke++;
                    if (dyn_roar_op(out, &tmp, DYN_ROAR_OR) < 0)
                        rc = DDMX_ERR_OOM;
                }
                dyn_roar_clear(&tmp);
                if (rc == DDMX_OK)
                    rc = mix_cur_next(&cur);
            }
            if (rc != DDMX_OK) {
                if (keys_examined)
                    *keys_examined += ke;
                mix_cur_close(&cur);
                return rc;
            }
        }
        if (keys_examined)
            *keys_examined += ke;
        mix_cur_close(&cur);
    }
    return DDMX_OK;
}

// Helper for reverse walk: seek the last key <= bound (or < bound)
static int mix_cur_seek_last(dd_mix_t* mx, const uint8_t* hi, uint32_t hi_n, int hi_incl, uint32_t* out_lpid,
    uint32_t* out_idx)
{
    *out_lpid = DDMX_INVALID_ID;
    *out_idx = 0u;
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->root_p1 == 0u)
        return DDMX_OK;
    // Find first key strictly past upper bound, then step back 1
    uint32_t u_lpid = DDMX_INVALID_ID, u_idx = 0u;
    int rc = mix_cur_seek_lower(mx, hi, hi_n, hi_incl ? 0 : 1, &u_lpid, &u_idx);
    if (rc != DDMX_OK)
        return rc;
    if (u_lpid == DDMX_INVALID_ID) {
        // Past the very last leaf -> start from last_leaf_p1
        uint32_t cur = sm->last_leaf_p1;
        while (cur != 0u) {
            uint32_t pid = cur - 1u;
            const void* ptr = NULL;
            rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
            if (rc != DDMX_OK)
                return rc;
            const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
            uint32_t nk = h->nkeys, prev = h->prev_p1;
            ddmx_part_release_ro(mx->st, pid);
            if (nk > 0u) {
                *out_lpid = pid;
                *out_idx = nk - 1u;
                return DDMX_OK;
            }
            cur = prev;
        }
        return DDMX_OK;
    }
    if (u_idx > 0u) {
        *out_lpid = u_lpid;
        *out_idx = u_idx - 1u;
        return DDMX_OK;
    }
    // Step to prev non-empty leaf
    const void* ptr = NULL;
    rc = ddmx_part_acquire_ro(mx->st, u_lpid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    uint32_t cur = ((const mix_leaf_hdr_t*)ptr)->prev_p1;
    ddmx_part_release_ro(mx->st, u_lpid);
    while (cur != 0u) {
        uint32_t pid = cur - 1u;
        rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        uint32_t nk = h->nkeys, prev = h->prev_p1;
        ddmx_part_release_ro(mx->st, pid);
        if (nk > 0u) {
            *out_lpid = pid;
            *out_idx = nk - 1u;
            return DDMX_OK;
        }
        cur = prev;
    }
    return DDMX_OK;
}

int dd_mix_walk(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, int rev, dd_mix_take_fn take, void* arg,
    uint64_t* keys_examined)
{
    if (!mx)
        return -1;
    if (niv > 64)
        return 1;
    // Flush L0 if non-empty to keep multi-interval overlap check & reverse walk clean and exact
    if (mx->l0_count > 0u) {
        if (!mx->read_only) {
            if (dd_mix_flush(mx) != DDMX_OK)
                return -1;
        }
    }
    if (mix_smeta_const(mx)->root_p1 == 0u)
        return 0;

    // Verify intervals are monotonically non-overlapping (matching dd-index.c contract: return 1 if overlapping)
    for (int i = 1; i < niv; i++) {
        int c = mix_cmp_bound(iv[i].lo, iv[i].lo_n, iv[i - 1].hi, iv[i - 1].hi_n);
        if (c < 0 || (c == 0 && iv[i].lo_incl && iv[i - 1].hi_incl))
            return 1;
    }

    for (int ii = 0; ii < niv; ii++) {
        int k = rev ? (niv - 1 - ii) : ii;
        if (!rev) {
            mix_cur_t cur;
            int rc = mix_cur_open_range(mx, &iv[k], &cur);
            if (rc != DDMX_OK)
                return -1;
            while (cur.valid) {
                const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(cur.page + sizeof(mix_leaf_hdr_t)) + cur.idx;
                if (keys_examined)
                    (*keys_examined)++;
                dyn_roar_t post;
                rc = mix_lslot_read_post(mx, cur.page, sl, &post);
                if (rc != DDMX_OK) {
                    mix_cur_close(&cur);
                    return -1;
                }
                int tr = take(arg, &post);
                dyn_roar_clear(&post);
                if (tr != 0) {
                    mix_cur_close(&cur);
                    return tr < 0 ? -1 : tr - 1;
                }
                if (mix_cur_next(&cur) != DDMX_OK) {
                    mix_cur_close(&cur);
                    return -1;
                }
            }
            mix_cur_close(&cur);
        } else {
            uint32_t lpid = DDMX_INVALID_ID, idx = 0u;
            if (mix_cur_seek_last(mx, iv[k].hi, iv[k].hi_n, iv[k].hi_incl, &lpid, &idx) != DDMX_OK)
                return -1;
            uint64_t lo_pre = mix_prefix_be(iv[k].lo, iv[k].lo_n);
            while (lpid != DDMX_INVALID_ID) {
                const void* ptr = NULL;
                if (ddmx_part_acquire_ro(mx->st, lpid, &ptr) != DDMX_OK)
                    return -1;
                const uint8_t* page = (const uint8_t*)ptr;
                const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
                const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(*h));
                uint32_t prev_p1 = h->prev_p1;
                int done = 0;
                for (int32_t j = (int32_t)idx; j >= 0; j--) {
                    int cmp = mix_cmp_slot_key(mx, page, sl[j].prefix_be, sl[j].key_off, sl[j].key_len,
                        (sl[j].flags & DD_MIX_FLAG_BLOB) != 0u, iv[k].lo, iv[k].lo_n, lo_pre, 1);
                    if (cmp < 0 || (cmp == 0 && !iv[k].lo_incl)) {
                        done = 1;
                        break;
                    }
                    if (keys_examined)
                        (*keys_examined)++;
                    dyn_roar_t post;
                    if (mix_lslot_read_post(mx, page, &sl[j], &post) != DDMX_OK) {
                        ddmx_part_release_ro(mx->st, lpid);
                        return -1;
                    }
                    int tr = take(arg, &post);
                    dyn_roar_clear(&post);
                    if (tr != 0) {
                        ddmx_part_release_ro(mx->st, lpid);
                        return tr < 0 ? -1 : tr - 1;
                    }
                }
                ddmx_part_release_ro(mx->st, lpid);
                if (done || prev_p1 == 0u)
                    break;
                // Advance to prev non-empty leaf
                uint32_t cur_p1 = prev_p1;
                lpid = DDMX_INVALID_ID;
                while (cur_p1 != 0u) {
                    uint32_t np = cur_p1 - 1u;
                    if (ddmx_part_acquire_ro(mx->st, np, &ptr) != DDMX_OK)
                        return -1;
                    const mix_leaf_hdr_t* nh = (const mix_leaf_hdr_t*)ptr;
                    uint32_t nk = nh->nkeys, np_prev = nh->prev_p1;
                    ddmx_part_release_ro(mx->st, np);
                    if (nk > 0u) {
                        lpid = np;
                        idx = nk - 1u;
                        break;
                    }
                    cur_p1 = np_prev;
                }
            }
        }
    }
    return 0;
}

int dd_mix_walk_all(dd_mix_t* mx, int rev, dd_mix_take_fn take, void* arg, uint64_t* keys_examined)
{
    if (!mx || !take)
        return -1;
    if (mx->l0_count > 0u && !mx->read_only) {
        if (dd_mix_flush(mx) != DDMX_OK)
            return -1;
    }
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->root_p1 == 0u)
        return 0;
    uint32_t cur_p1 = rev ? sm->last_leaf_p1 : sm->first_leaf_p1;
    while (cur_p1 != 0u) {
        uint32_t pid = cur_p1 - 1u;
        const void* ptr = NULL;
        if (ddmx_part_acquire_ro(mx->st, pid, &ptr) != DDMX_OK)
            return -1;
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(*h));
        uint32_t nkeys = h->nkeys;
        uint32_t next_p1 = rev ? h->prev_p1 : h->next_p1;
        for (uint32_t k = 0u; k < nkeys; k++) {
            uint32_t j = rev ? (nkeys - 1u - k) : k;
            if (keys_examined)
                (*keys_examined)++;
            if (sl[j].post_card == 0u)
                continue;
            dyn_roar_t post;
            if (mix_lslot_read_post(mx, page, &sl[j], &post) != DDMX_OK) {
                ddmx_part_release_ro(mx->st, pid);
                return -1;
            }
            int tr = take(arg, &post);
            dyn_roar_clear(&post);
            if (tr != 0) {
                ddmx_part_release_ro(mx->st, pid);
                return tr < 0 ? -1 : tr - 1;
            }
        }
        ddmx_part_release_ro(mx->st, pid);
        cur_p1 = next_p1;
    }
    return 0;
}

// O(log N) prefix-posting rank: total postings strictly before (bound, upper_incl) in B+Tree!
static int mix_btree_postings_before(dd_mix_t* mx, const uint8_t* k, uint32_t klen, int upper_incl, uint64_t* out_sum)
{
    *out_sum = 0u;
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->root_p1 == 0u || sm->height == 0u)
        return DDMX_OK;
    uint64_t kpre = mix_prefix_be(k, klen);
    uint32_t cur_p1 = sm->root_p1;
    uint64_t sum = 0u;

    for (uint32_t lvl = sm->height; lvl > 1u; lvl--) {
        uint32_t pid = cur_p1 - 1u;
        const void* ptr = NULL;
        int rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK)
            return rc;
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_int_hdr_t* h = (const mix_int_hdr_t*)ptr;
        const mix_islot_t* sl = (const mix_islot_t*)(const void*)(page + sizeof(*h));
        int32_t cidx = mix_int_child_idx(mx, page, k, klen, kpre, 1, upper_incl);
        if (cidx >= 0) {
            sum += h->child0_postings;
            for (int32_t j = 0; j < cidx; j++)
                sum += sl[j].child_postings;
        }
        uint32_t next_p1 = cidx < 0 ? h->child0_p1 : sl[cidx].child_p1;
        ddmx_part_release_ro(mx->st, pid);
        cur_p1 = next_p1;
    }

    uint32_t lpid = cur_p1 - 1u;
    const void* ptr = NULL;
    int rc = ddmx_part_acquire_ro(mx->st, lpid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    const uint8_t* page = (const uint8_t*)ptr;
    const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(mix_leaf_hdr_t));
    uint32_t pos = mix_leaf_search(mx, page, k, klen, kpre, 1, upper_incl, NULL);
    for (uint32_t j = 0u; j < pos; j++)
        sum += sl[j].post_card;
    ddmx_part_release_ro(mx->st, lpid);
    *out_sum = sum;
    return DDMX_OK;
}

uint64_t dd_mix_scan_card(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, uint64_t* keys_examined, uint64_t cap)
{
    (void)cap;
    if (!mx)
        return UINT64_MAX;
    uint64_t total = 0u;
    int l0_sorted = 0;

    for (int i = 0; i < niv; i++) {
        if (iv[i].exact) {
            const mix_l0_ent_t* e = mx->l0_count > 0u
                ? mix_l0_find(mx, iv[i].lo, iv[i].lo_n, mix_hash_bytes(iv[i].lo, iv[i].lo_n))
                : NULL;
            if (!e) {
                uint32_t card = 0u;
                if (mix_btree_point(mx, iv[i].lo, iv[i].lo_n, 0, NULL, &card, UINT32_MAX, NULL) != DDMX_OK)
                    return UINT64_MAX;
                if (card > 0u && keys_examined)
                    (*keys_examined)++;
                total += card;
            } else {
                dyn_roar_t eff;
                int found = 0;
                if (mix_point_effective(mx, iv[i].lo, iv[i].lo_n, &eff, &found) != DDMX_OK)
                    return UINT64_MAX;
                if (found) {
                    if (keys_examined)
                        (*keys_examined)++;
                    total += dyn_roar_card(&eff);
                }
                dyn_roar_clear(&eff);
            }
            continue;
        }

        // O(log N) range cardinality via subtree_postings + exact tiny-L0 delta!
        if (mx->l0_count > 0u && !l0_sorted) {
            if (mix_l0_ensure_sorted(mx) != DDMX_OK)
                return UINT64_MAX;
            l0_sorted = 1;
        }
        uint64_t pre_lo = 0u, pre_hi = 0u;
        if (mix_btree_postings_before(mx, iv[i].lo, iv[i].lo_n, iv[i].lo_incl ? 0 : 1, &pre_lo) != DDMX_OK
            || mix_btree_postings_before(mx, iv[i].hi, iv[i].hi_n, iv[i].hi_incl ? 1 : 0, &pre_hi) != DDMX_OK)
            return UINT64_MAX;
        int64_t cnt = pre_hi >= pre_lo ? (int64_t)(pre_hi - pre_lo) : 0;

        if (mx->l0_count > 0u) {
            uint32_t l0_lo = mix_l0_bound(mx, iv[i].lo, iv[i].lo_n, iv[i].lo_incl ? 0 : 1);
            uint32_t l0_hi = mix_l0_bound(mx, iv[i].hi, iv[i].hi_n, iv[i].hi_incl ? 1 : 0);
            for (uint32_t li = l0_lo; li < l0_hi; li++) {
                const mix_l0_ent_t* le = &mx->l0[mx->l0_ord[li]];
                cnt += (int64_t)dyn_roar_card(&le->add);
                cnt -= (int64_t)dyn_roar_card(&le->del);
            }
        }
        if (cnt > 0) {
            total += (uint64_t)cnt;
            if (keys_examined)
                *keys_examined += (uint64_t)cnt;
        }
    }
    return total;
}

// ==================== Lifecycle, Compact, Persist, Verify ====================

int dd_mix_create(dd_mix_t** out, const char* dir_path, const ddmx_opts_t* opts)
{
    *out = NULL;
    dd_mix_t* mx = (dd_mix_t*)calloc(1, sizeof(*mx));
    if (!mx)
        return DDMX_ERR_OOM;
    if (dir_path) {
        mx->dir_path = strdup(dir_path);
        if (!mx->dir_path) {
            free(mx);
            return DDMX_ERR_OOM;
        }
    }
    ddmx_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    int rc = ddmx_store_create(DDMX_KIND_DOC_INDEX, &mopts, &mx->st);
    if (rc != DDMX_OK) {
        free(mx->dir_path);
        free(mx);
        return rc;
    }
    mx->part_size = ddmx_store_part_size(mx->st);
    mx->max_inline_key = mx->part_size / 8u;
    if (mx->max_inline_key > 2048u)
        mx->max_inline_key = 2048u;
    mx->max_inline_varint = mx->part_size / 16u;
    if (mx->max_inline_varint > 1024u)
        mx->max_inline_varint = 1024u;
    mx->is_disk = ddmx_store_is_disk(mx->st) ? 1u : 0u;
    mx->read_only = ddmx_store_is_readonly(mx->st) ? 1u : 0u;

    dd_mix_smeta_t* sm = mix_smeta(mx);
    memset(sm, 0, sizeof(*sm));
    sm->magic = DD_MIX_MAGIC;
    sm->version = DD_MIX_VERSION;
    ddmx_store_mark_meta_dirty(mx->st);
    *out = mx;
    return DDMX_OK;
}

int dd_mix_open(dd_mix_t** out, const char* dir_path, const ddmx_opts_t* opts)
{
    *out = NULL;
    if (!dir_path)
        return DDMX_ERR_INVALID;
    dd_mix_t* mx = (dd_mix_t*)calloc(1, sizeof(*mx));
    if (!mx)
        return DDMX_ERR_OOM;
    mx->dir_path = strdup(dir_path);
    if (!mx->dir_path) {
        free(mx);
        return DDMX_ERR_OOM;
    }
    ddmx_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    int rc = ddmx_store_open(DDMX_KIND_DOC_INDEX, &mopts, &mx->st);
    if (rc != DDMX_OK) {
        free(mx->dir_path);
        free(mx);
        return rc;
    }
    mx->part_size = ddmx_store_part_size(mx->st);
    mx->max_inline_key = mx->part_size / 8u;
    if (mx->max_inline_key > 2048u)
        mx->max_inline_key = 2048u;
    mx->max_inline_varint = mx->part_size / 16u;
    if (mx->max_inline_varint > 1024u)
        mx->max_inline_varint = 1024u;
    mx->is_disk = 1u;
    mx->read_only = ddmx_store_is_readonly(mx->st) ? 1u : 0u;

    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->magic != DD_MIX_MAGIC || sm->version != DD_MIX_VERSION || sm->height > DD_MIX_MAX_HEIGHT) {
        ddmx_store_close(mx->st);
        free(mx->dir_path);
        free(mx);
        return DDMX_ERR_CORRUPT;
    }
    // Structural tree validation on open prevents OOB/cycles on crafted valid-CRC files
    rc = dd_mix_verify(mx);
    if (rc != DDMX_OK) {
        ddmx_store_close(mx->st);
        free(mx->dir_path);
        free(mx);
        return rc;
    }
    *out = mx;
    return DDMX_OK;
}

void dd_mix_mark_unlink(dd_mix_t* mx)
{
    if (mx)
        mx->unlink_on_close = 1u;
}

void dd_mix_set_parent_dir(dd_mix_t* mx, const char* parent_dir)
{
    if (!mx || !parent_dir)
        return;
    free(mx->parent_dir);
    mx->parent_dir = strdup(parent_dir);
}

void dd_mix_close(dd_mix_t* mx)
{
    if (!mx)
        return;
    if (mx->is_disk && !mx->read_only && !mx->unlink_on_close && mx->l0_count > 0u)
        (void)dd_mix_flush(mx);
    mix_l0_free(mx);
    if (mx->st)
        ddmx_store_close(mx->st);
    if (mx->unlink_on_close && mx->dir_path) {
        (void)dd_rmdir_rf(mx->dir_path);
        if (mx->parent_dir)
            (void)rmdir(mx->parent_dir);
    }
    free(mx->parent_dir);
    free(mx->dir_path);
    free(mx);
}

uint64_t dd_mix_entries(const dd_mix_t* mx)
{
    if (!mx)
        return 0u;
    int64_t v = (int64_t)mix_smeta_const(mx)->total_entries + mx->l0_delta_entries;
    return v > 0 ? (uint64_t)v : 0u;
}

int dd_mix_multikey(const dd_mix_t* mx)
{
    return mx ? (int)mix_smeta_const(mx)->multikey : 0;
}

void dd_mix_set_multikey(dd_mix_t* mx, int mk)
{
    if (mx && !mx->read_only && mix_smeta(mx)->multikey != (uint32_t)(mk ? 1u : 0u)) {
        mix_smeta(mx)->multikey = mk ? 1u : 0u;
        ddmx_store_mark_meta_dirty(mx->st);
    }
}

int dd_mix_compact(dd_mix_t* mx)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    int rc = dd_mix_flush(mx);
    if (rc != DDMX_OK)
        return rc;
    dd_mix_smeta_t* sm = mix_smeta(mx);
    uint64_t nkeys = sm->total_keys;
    if (nkeys == 0u) {
        // Reclaim all now-empty tree, posting, and blob partitions + clear fence directory
        uint32_t pc = ddmx_store_part_count(mx->st);
        for (uint32_t pid = 0u; pid < pc; pid++) {
            const ddmx_part_entry_t* pe = ddmx_store_part_entry_const(mx->st, pid);
            if (pe && (pe->flags & DDMX_PART_FREE) == 0u)
                (void)ddmx_part_free(mx->st, pid);
        }
        sm->root_p1 = 0u;
        sm->height = 0u;
        sm->first_leaf_p1 = 0u;
        sm->last_leaf_p1 = 0u;
        sm->leaf_count = 0u;
        sm->int_count = 0u;
        sm->post_part_p1 = 0u;
        sm->blob_part_p1 = 0u;
        sm->total_keys = 0u;
        sm->total_entries = 0u;
        (void)mix_fence_clear(mx);
        ddmx_store_mark_meta_dirty(mx->st);
        return ddmx_store_compact(mx->st);
    }

    // Snapshot all live (key, roaring) entries in sorted order, rebuild cleanly, free old tree partitions
    dd_mix_bulk_ent_t* ents = (dd_mix_bulk_ent_t*)calloc((size_t)nkeys, sizeof(*ents));
    uint8_t** owned_keys = (uint8_t**)calloc((size_t)nkeys, sizeof(*owned_keys));
    dyn_roar_t* roars = (dyn_roar_t*)calloc((size_t)nkeys, sizeof(*roars));
    if (!ents || !owned_keys || !roars) {
        free(ents);
        free(owned_keys);
        free(roars);
        return DDMX_ERR_OOM;
    }

    uint64_t got = 0u;
    uint32_t cur = sm->first_leaf_p1;
    while (cur != 0u && rc == DDMX_OK) {
        uint32_t pid = cur - 1u;
        const void* ptr = NULL;
        rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
        if (rc != DDMX_OK)
            break;
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(*h));
        uint32_t next_p1 = h->next_p1;
        for (uint32_t i = 0u; i < h->nkeys && got < nkeys; i++) {
            uint8_t stk[8];
            const uint8_t* kp = NULL;
            uint32_t kl = 0u;
            uint8_t* heap = NULL;
            rc = mix_slot_get_key(mx, page, sl[i].prefix_be, sl[i].key_off, sl[i].key_len,
                (sl[i].flags & DD_MIX_FLAG_BLOB) != 0u, stk, &kp, &kl, &heap);
            if (rc != DDMX_OK)
                break;
            if (!heap) {
                heap = (uint8_t*)malloc(kl ? kl : 1u);
                if (!heap) {
                    rc = DDMX_ERR_OOM;
                    break;
                }
                if (kl && kp)
                    memcpy(heap, kp, kl);
            }
            rc = mix_lslot_read_post(mx, page, &sl[i], &roars[got]);
            if (rc != DDMX_OK) {
                free(heap);
                break;
            }
            owned_keys[got] = heap;
            ents[got].key = heap;
            ents[got].klen = kl;
            ents[got].post = &roars[got];
            got++;
        }
        ddmx_part_release_ro(mx->st, pid);
        cur = next_p1;
    }

    if (rc == DDMX_OK) {
        // Snapshot ALL currently live partition IDs (tree + posting + blob chunks) so zero chunks leak!
        uint32_t old_pc = ddmx_store_part_count(mx->st);
        uint8_t* was_live = old_pc ? (uint8_t*)calloc(old_pc, 1u) : NULL;
        if (old_pc && !was_live) {
            rc = DDMX_ERR_OOM;
        } else {
            for (uint32_t pid = 0u; pid < old_pc; pid++) {
                const ddmx_part_entry_t* pe = ddmx_store_part_entry_const(mx->st, pid);
                if (pe && (pe->flags & DDMX_PART_FREE) == 0u)
                    was_live[pid] = 1u;
            }
            dd_mix_smeta_t saved_sm = *sm;
            sm->root_p1 = 0u;
            sm->height = 0u;
            sm->first_leaf_p1 = 0u;
            sm->last_leaf_p1 = 0u;
            sm->leaf_count = 0u;
            sm->int_count = 0u;
            sm->post_part_p1 = 0u;
            sm->blob_part_p1 = 0u;
            sm->total_keys = 0u;
            sm->total_entries = 0u;
            rc = dd_mix_bulk_load(mx, ents, (size_t)got);
            if (rc == DDMX_OK) {
                for (uint32_t pid = 0u; pid < old_pc; pid++) {
                    if (was_live[pid])
                        (void)ddmx_part_free(mx->st, pid);
                }
            } else {
                // Roll back newly allocated partitions and restore old B+Tree metadata intact
                uint32_t new_pc = ddmx_store_part_count(mx->st);
                for (uint32_t pid = 0u; pid < new_pc; pid++) {
                    if (pid < old_pc && was_live[pid])
                        continue;
                    const ddmx_part_entry_t* pe = ddmx_store_part_entry_const(mx->st, pid);
                    if (pe && (pe->flags & DDMX_PART_FREE) == 0u)
                        (void)ddmx_part_free(mx->st, pid);
                }
                *sm = saved_sm;
                (void)mix_fence_rebuild(mx);
                ddmx_store_mark_meta_dirty(mx->st);
            }
            free(was_live);
        }
    }

    for (uint64_t i = 0u; i < got; i++) {
        free(owned_keys[i]);
        dyn_roar_clear(&roars[i]);
    }
    free(ents);
    free(owned_keys);
    free(roars);
    if (rc != DDMX_OK)
        return rc;
    return ddmx_store_compact(mx->st);
}

int dd_mix_persist(dd_mix_t* mx, int full)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    if (!mx->is_disk)
        return DDMX_OK;
    if (mx->read_only)
        return DDMX_ERR_RDONLY;
    int rc = dd_mix_flush(mx);
    if (rc != DDMX_OK)
        return rc;
    return ddmx_store_persist(mx->st, full);
}

ddmx_store_t* dd_mix_store_ptr(const dd_mix_t* mx)
{
    return mx ? mx->st : NULL;
}

ddmx_store_t* dd_mix_store_flushed(dd_mix_t* mx, int* out_rc)
{
    if (out_rc)
        *out_rc = DDMX_OK;
    if (!mx)
        return NULL;
    int rc = dd_mix_flush(mx);
    if (out_rc)
        *out_rc = rc;
    return rc == DDMX_OK ? mx->st : NULL;
}

static int mix_verify_subtree(dd_mix_t* mx, uint32_t p1, uint32_t height, uint64_t* out_posts, uint64_t* out_keys)
{
    *out_posts = 0u;
    *out_keys = 0u;
    if (p1 == 0u || height == 0u)
        return DDMX_ERR_CORRUPT;
    uint32_t pid = p1 - 1u;
    const void* ptr = NULL;
    int rc = ddmx_part_acquire_ro(mx->st, pid, &ptr);
    if (rc != DDMX_OK)
        return rc;
    if (height == 1u) {
        const mix_leaf_hdr_t* h = (const mix_leaf_hdr_t*)ptr;
        uint32_t max_slots = (mx->part_size - (uint32_t)sizeof(*h)) / (uint32_t)sizeof(mix_lslot_t);
        uint32_t slots_end = (uint32_t)sizeof(*h) + h->nkeys * (uint32_t)sizeof(mix_lslot_t);
        if (h->magic != DD_MIX_LEAF_MAGIC || h->nkeys > max_slots || h->data_top > mx->part_size
            || h->data_top < slots_end) {
            ddmx_part_release_ro(mx->st, pid);
            return DDMX_ERR_CORRUPT;
        }
        const uint8_t* page = (const uint8_t*)ptr;
        const mix_lslot_t* sl = (const mix_lslot_t*)(const void*)(page + sizeof(*h));
        uint64_t sum = 0u;
        int ok = 1;
        for (uint32_t i = 0u; i < h->nkeys; i++) {
            int is_blob = (sl[i].flags & DD_MIX_FLAG_BLOB) != 0u;
            if (is_blob) {
                if (sl[i].key_off < slots_end || sl[i].key_off > h->data_top
                    || sizeof(mix_chunk_ref_t) > h->data_top - sl[i].key_off) {
                    ok = 0;
                    break;
                }
            } else if (sl[i].key_len > 8u) {
                if (sl[i].key_off < slots_end || sl[i].key_off > h->data_top
                    || sl[i].key_len > h->data_top - sl[i].key_off) {
                    ok = 0;
                    break;
                }
            }
            if (sl[i].post_tag == DD_MIX_POST_SMALL) {
                if (sl[i].post_card < 2u || sl[i].post_card > DD_MIX_SMALL_MAX || sl[i].post_val < slots_end
                    || sl[i].post_val > h->data_top || sl[i].post_card * 4u > h->data_top - sl[i].post_val) {
                    ok = 0;
                    break;
                }
            } else if (sl[i].post_tag == DD_MIX_POST_VARINT) {
                if (sl[i].post_val < slots_end || sl[i].post_val > h->data_top
                    || !mix_varint_validate(page + sl[i].post_val, h->data_top - sl[i].post_val, sl[i].post_card)) {
                    ok = 0;
                    break;
                }
            } else if (sl[i].post_tag == DD_MIX_POST_ROAR) {
                if (sl[i].post_card == 0u || sl[i].post_val < slots_end || sl[i].post_val > h->data_top
                    || sizeof(mix_chunk_ref_t) > h->data_top - sl[i].post_val) {
                    ok = 0;
                    break;
                }
            } else if (sl[i].post_tag == DD_MIX_POST_SINGLE) {
                if (sl[i].post_card != 1u) {
                    ok = 0;
                    break;
                }
            } else {
                ok = 0;
                break;
            }
            sum += sl[i].post_card;
        }
        if (sum != h->total_postings)
            ok = 0;
        uint32_t nk_out = h->nkeys;
        ddmx_part_release_ro(mx->st, pid);
        if (!ok)
            return DDMX_ERR_CORRUPT;
        *out_posts = sum;
        *out_keys = nk_out;
        return DDMX_OK;
    }
    const mix_int_hdr_t* h = (const mix_int_hdr_t*)ptr;
    uint32_t max_islots = (mx->part_size - (uint32_t)sizeof(*h)) / (uint32_t)sizeof(mix_islot_t);
    uint32_t islots_end = (uint32_t)sizeof(*h) + h->nkeys * (uint32_t)sizeof(mix_islot_t);
    if (h->magic != DD_MIX_INT_MAGIC || h->nkeys > max_islots || h->data_top > mx->part_size
        || h->data_top < islots_end) {
        ddmx_part_release_ro(mx->st, pid);
        return DDMX_ERR_CORRUPT;
    }
    const mix_islot_t* sl = (const mix_islot_t*)(const void*)((const uint8_t*)ptr + sizeof(*h));
    uint32_t nk = h->nkeys;
    for (uint32_t i = 0u; i < nk; i++) {
        int is_blob = (sl[i].key_len_flags & MIX_ISLOT_BLOB_BIT) != 0u;
        uint32_t kl = sl[i].key_len_flags & MIX_ISLOT_LEN_MASK;
        if (is_blob) {
            if (sl[i].key_off < islots_end || sl[i].key_off > h->data_top
                || sizeof(mix_chunk_ref_t) > h->data_top - sl[i].key_off) {
                ddmx_part_release_ro(mx->st, pid);
                return DDMX_ERR_CORRUPT;
            }
        } else if (kl > 8u) {
            if (sl[i].key_off < islots_end || sl[i].key_off > h->data_top || kl > h->data_top - sl[i].key_off) {
                ddmx_part_release_ro(mx->st, pid);
                return DDMX_ERR_CORRUPT;
            }
        }
    }
    uint32_t* cp1 = (uint32_t*)malloc((size_t)(nk + 1u) * sizeof(*cp1));
    uint64_t* cpost = (uint64_t*)malloc((size_t)(nk + 1u) * sizeof(*cpost));
    uint64_t expect_tot = h->total_postings;
    if (!cp1 || !cpost) {
        free(cp1);
        free(cpost);
        ddmx_part_release_ro(mx->st, pid);
        return DDMX_ERR_OOM;
    }
    cp1[0] = h->child0_p1;
    cpost[0] = h->child0_postings;
    for (uint32_t i = 0u; i < nk; i++) {
        cp1[i + 1u] = sl[i].child_p1;
        cpost[i + 1u] = sl[i].child_postings;
    }
    ddmx_part_release_ro(mx->st, pid);

    uint64_t sum = 0u;
    uint64_t ksum = 0u;
    for (uint32_t i = 0u; i <= nk && rc == DDMX_OK; i++) {
        uint64_t sub = 0u, sk = 0u;
        rc = mix_verify_subtree(mx, cp1[i], height - 1u, &sub, &sk);
        if (rc == DDMX_OK && sub != cpost[i])
            rc = DDMX_ERR_CORRUPT;
        sum += sub;
        ksum += sk;
    }
    free(cp1);
    free(cpost);
    if (rc == DDMX_OK && sum != expect_tot)
        return DDMX_ERR_CORRUPT;
    *out_posts = sum;
    *out_keys = ksum;
    return rc;
}

int dd_mix_verify(dd_mix_t* mx)
{
    if (!mx)
        return DDMX_ERR_INVALID;
    int rc = ddmx_store_verify(mx->st);
    if (rc != DDMX_OK)
        return rc;
    const dd_mix_smeta_t* sm = mix_smeta_const(mx);
    if (sm->magic != DD_MIX_MAGIC || sm->version != DD_MIX_VERSION || sm->height > DD_MIX_MAX_HEIGHT)
        return DDMX_ERR_CORRUPT;
    if (sm->root_p1 == 0u) {
        if (sm->total_entries != 0u || sm->total_keys != 0u)
            return DDMX_ERR_CORRUPT;
        return mix_fence_verify(mx);
    }
    uint64_t tot = 0u, keys = 0u;
    rc = mix_verify_subtree(mx, sm->root_p1, sm->height, &tot, &keys);
    if (rc != DDMX_OK)
        return rc;
    if (tot != sm->total_entries || keys != sm->total_keys)
        return DDMX_ERR_CORRUPT;
    return mix_fence_verify(mx);
}

void dd_mix_evict_cold(dd_mix_t* mx)
{
    if (mx && mx->st)
        ddmx_store_evict_cold(mx->st);
}

void dd_mix_stats(dd_mix_t* mx, ddmx_stats_t* out)
{
    if (mx && mx->st && out)
        ddmx_store_stats(mx->st, out);
}
