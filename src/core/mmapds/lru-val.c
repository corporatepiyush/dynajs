#include "lru-val.h"
#include "lru-alloc.h"

#include <math.h>
#include <stdlib.h>

typedef struct {
    uint32_t next_part;
    uint32_t next_off;
    uint32_t chunk_len;
    uint32_t reserved;
} lru_chunk_hdr_t;

static lru_dval_t lru_dval_make_ref(lru_val_tag_t tag, uint8_t meta, uint32_t part_id, uint32_t off, uint32_t len)
{
    lru_dval_t v;
    v.lo = (uint64_t)tag | ((uint64_t)meta << 8) | ((uint64_t)part_id << 32);
    v.hi = (uint64_t)off | ((uint64_t)len << 32);
    return v;
}

static inline int lru_dval_meta_valid(lru_dval_t v)
{
    return (lru_dval_meta(v) & ~(uint8_t)LRU_VAL_META_CHUNKED) == 0u;
}

static inline const void* lru_dval_resolve_single_ptr(const void* pbase, uint32_t real_ps, lru_dval_t v)
{
    if (!lru_dval_meta_valid(v) || (lru_dval_meta(v) & LRU_VAL_META_CHUNKED) != 0u)
        return NULL;
    uint32_t total = lru_dval_ref_len(v);
    const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
    uint32_t ulen = 0u;
    const void* p = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == real_ps)
        ? lru_palloc_ptr_const(pbase, lru_dval_ref_off(v), &ulen)
        : NULL;
    return (p && ulen == total) ? p : NULL;
}

static int lru_blob_alloc_chunk(lru_store_t* st, uint32_t* active_part, const lru_chunk_hdr_t* hdr,
    const uint8_t* data, uint32_t len, uint32_t* out_part, uint32_t* out_off)
{
    uint32_t total = (hdr ? (uint32_t)sizeof(*hdr) : 0u) + len;
    uint32_t real_ps = lru_store_part_size(st);
    if (*active_part != LRU_INVALID_ID) {
        void* pbase = NULL;
        int rc = lru_part_acquire_rw(st, *active_part, &pbase);
        if (rc == LRU_OK) {
            const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
            uint32_t off = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == real_ps)
                ? lru_palloc_alloc(pbase, total)
                : 0u;
            if (off != 0u) {
                uint32_t ulen = 0;
                uint8_t* dst = (uint8_t*)lru_palloc_ptr(pbase, off, &ulen);
                if (dst) {
                    if (hdr) {
                        memcpy(dst, hdr, sizeof(*hdr));
                        dst += sizeof(*hdr);
                    }
                    if (len > 0u)
                        memcpy(dst, data, len);
                }
                uint32_t used = ph->bump_off;
                lru_part_release_rw(st, *active_part, 1);
                lru_part_set_used(st, *active_part, used);
                *out_part = *active_part;
                *out_off = off;
                return LRU_OK;
            }
            lru_part_release_rw(st, *active_part, 0);
        }
    }

    uint32_t npid = LRU_INVALID_ID;
    int rc = lru_part_alloc(st, LRU_PART_ACTIVE, &npid);
    if (rc != LRU_OK)
        return rc;
    void* pbase = NULL;
    rc = lru_part_acquire_rw(st, npid, &pbase);
    if (rc != LRU_OK) {
        (void)lru_part_free(st, npid);
        return rc;
    }
    lru_palloc_init(pbase, real_ps);
    uint32_t off = lru_palloc_alloc(pbase, total);
    if (off == 0u) {
        lru_part_release_rw(st, npid, 1);
        (void)lru_part_free(st, npid);
        return LRU_ERR_FULL;
    }
    uint32_t ulen = 0;
    uint8_t* dst = (uint8_t*)lru_palloc_ptr(pbase, off, &ulen);
    if (dst) {
        if (hdr) {
            memcpy(dst, hdr, sizeof(*hdr));
            dst += sizeof(*hdr);
        }
        if (len > 0u)
            memcpy(dst, data, len);
    }
    uint32_t used = ((const lru_palloc_hdr_t*)pbase)->bump_off;
    lru_part_release_rw(st, npid, 1);
    lru_part_set_used(st, npid, used);
    *active_part = npid;
    *out_part = npid;
    *out_off = off;
    return LRU_OK;
}

static int lru_dval_store_ref(lru_store_t* st, uint32_t* active_part, lru_val_tag_t tag, const uint8_t* data, size_t len,
    lru_dval_t* out)
{
    if (!st || !active_part || !out || len > UINT32_MAX)
        return LRU_ERR_INVALID;
    uint32_t psize = lru_store_part_size(st);
    uint32_t max_single = psize - (uint32_t)sizeof(lru_palloc_hdr_t) - 64u;
    if (len <= max_single) {
        uint32_t pid = 0, off = 0;
        int rc = lru_blob_alloc_chunk(st, active_part, NULL, data, (uint32_t)len, &pid, &off);
        if (rc != LRU_OK)
            return rc;
        *out = lru_dval_make_ref(tag, 0u, pid, off, (uint32_t)len);
        return LRU_OK;
    }

    // Multi-chunk chain written directly into mapped partitions (zero temp heap allocation)
    uint32_t chunk_cap = max_single - (uint32_t)sizeof(lru_chunk_hdr_t);
    size_t pos = len;
    uint32_t next_p = LRU_INVALID_ID;
    uint32_t next_o = 0u;
    while (pos > 0) {
        size_t take = (pos > chunk_cap) ? chunk_cap : pos;
        pos -= take;
        lru_chunk_hdr_t ch = { next_p, next_o, (uint32_t)take, 0u };
        uint32_t pid = 0, off = 0;
        int rc = lru_blob_alloc_chunk(st, active_part, &ch, data + pos, (uint32_t)take, &pid, &off);
        if (rc != LRU_OK) {
            if (next_p != LRU_INVALID_ID)
                lru_dval_release(st, lru_dval_make_ref(tag, LRU_VAL_META_CHUNKED, next_p, next_o, (uint32_t)len));
            return rc;
        }
        next_p = pid;
        next_o = off;
    }
    *out = lru_dval_make_ref(tag, LRU_VAL_META_CHUNKED, next_p, next_o, (uint32_t)len);
    return LRU_OK;
}

int lru_dval_make_str(lru_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, lru_dval_t* out)
{
    if (!out || (len > 0 && !s))
        return LRU_ERR_INVALID;
    if (len <= LRU_VAL_INLINE_MAX) {
        *out = lru_dval_make_inline_str(s, len);
        return LRU_OK;
    }
    return lru_dval_store_ref(st, active_blob_part, LRU_VAL_STR_REF, (const uint8_t*)s, len, out);
}

int lru_dval_make_bytes(lru_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lru_dval_t* out)
{
    if (!out || (len > 0 && !data))
        return LRU_ERR_INVALID;
    return lru_dval_store_ref(st, active_blob_part, LRU_VAL_BYTES_REF, data, len, out);
}

int lru_dval_make_blob(lru_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lru_dval_t* out)
{
    if (!out || (len > 0 && !data))
        return LRU_ERR_INVALID;
    return lru_dval_store_ref(st, active_blob_part, LRU_VAL_BLOB_REF, data, len, out);
}

static void lru_dval_release_now(lru_store_t* st, lru_dval_t v)
{
    if (!st || !lru_dval_is_ref(v) || !lru_dval_meta_valid(v))
        return;
    uint32_t real_ps = lru_store_part_size(st);
    if ((lru_dval_meta(v) & LRU_VAL_META_CHUNKED) == 0u) {
        uint32_t pid = lru_dval_ref_part(v);
        uint32_t off = lru_dval_ref_off(v);
        void* pbase = NULL;
        if (lru_part_acquire_rw(st, pid, &pbase) == LRU_OK) {
            const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
            int valid = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == real_ps);
            int empty = 0;
            if (valid) {
                lru_palloc_free(pbase, off);
                empty = (lru_palloc_live_blocks(pbase) == 0u);
            }
            lru_part_release_rw(st, pid, valid);
            if (empty)
                (void)lru_part_free(st, pid);
        }
        return;
    }
    uint32_t pid = lru_dval_ref_part(v);
    uint32_t off = lru_dval_ref_off(v);
    uint32_t max_hops = lru_store_part_count(st) + 1u;
    for (uint32_t hops = 0u; pid != LRU_INVALID_ID && hops < max_hops; hops++) {
        void* pbase = NULL;
        if (lru_part_acquire_rw(st, pid, &pbase) != LRU_OK)
            break;
        const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
        uint32_t np = LRU_INVALID_ID, no = 0u;
        int valid = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == real_ps);
        int empty = 0;
        if (valid) {
            uint32_t ulen = 0;
            const void* ptr = lru_palloc_ptr_const(pbase, off, &ulen);
            if (ptr && ulen >= sizeof(lru_chunk_hdr_t)) {
                lru_chunk_hdr_t ch;
                memcpy(&ch, ptr, sizeof(ch));
                np = ch.next_part;
                no = ch.next_off;
            }
            lru_palloc_free(pbase, off);
            empty = (lru_palloc_live_blocks(pbase) == 0u);
        }
        lru_part_release_rw(st, pid, valid);
        if (empty)
            (void)lru_part_free(st, pid);
        pid = np;
        off = no;
    }
}

static void lru_dval_release_raw(lru_store_t* st, uint64_t lo, uint64_t hi)
{
    lru_dval_t v;
    v.lo = lo;
    v.hi = hi;
    lru_dval_release_now(st, v);
}

void lru_dval_release(lru_store_t* st, lru_dval_t v)
{
    if (!st || !lru_dval_is_ref(v) || !lru_dval_meta_valid(v))
        return;
    if (lru_store_val_defer(st, v.lo, v.hi, lru_dval_release_raw))
        return;
    lru_dval_release_now(st, v);
}

int lru_dval_pin_ro(lru_store_t* st, lru_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid)
{
    if (!st || !out_ptr || !out_len || !out_pid || !lru_dval_is_ref(v))
        return LRU_ERR_INVALID;
    if (!lru_dval_meta_valid(v))
        return LRU_ERR_CORRUPT;
    if ((lru_dval_meta(v) & LRU_VAL_META_CHUNKED) != 0u)
        return LRU_ERR_INVALID;
    uint32_t pid = lru_dval_ref_part(v);
    uint32_t total = lru_dval_ref_len(v);
    uint32_t real_ps = lru_store_part_size(st);
    const void* pbase = NULL;
    int rc = lru_part_acquire_ro(st, pid, &pbase);
    if (rc != LRU_OK)
        return rc;
    const void* ptr = lru_dval_resolve_single_ptr(pbase, real_ps, v);
    if (!ptr) {
        lru_part_release_ro(st, pid);
        return LRU_ERR_CORRUPT;
    }
    *out_ptr = (const uint8_t*)ptr;
    *out_len = (size_t)total;
    *out_pid = pid;
    return LRU_OK;
}

int lru_dval_read_payload(lru_store_t* st, lru_dval_t v, uint8_t** out_buf, size_t* out_len)
{
    if (!out_buf || !out_len)
        return LRU_ERR_INVALID;
    *out_buf = NULL;
    *out_len = 0;
    if (lru_dval_tag(v) == LRU_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = lru_dval_inline_str_bytes(v, tmp);
        uint8_t* b = (uint8_t*)malloc(len + 1u);
        if (!b)
            return LRU_ERR_OOM;
        if (len > 0)
            memcpy(b, tmp, len);
        b[len] = 0;
        *out_buf = b;
        *out_len = len;
        return LRU_OK;
    }
    if (!st || !lru_dval_is_ref(v))
        return LRU_ERR_INVALID;
    if (!lru_dval_meta_valid(v))
        return LRU_ERR_CORRUPT;

    uint32_t total = lru_dval_ref_len(v);
    uint32_t real_ps = lru_store_part_size(st);
    int chunked = ((lru_dval_meta(v) & LRU_VAL_META_CHUNKED) != 0u);
    // Bound payload length against store capacity BEFORE malloc to prevent 4 GiB DoS on crafted lru_dval_t
    if (!chunked) {
        if (total > real_ps)
            return LRU_ERR_CORRUPT;
    } else {
        uint64_t cap_bytes = (uint64_t)lru_store_part_count(st) * (uint64_t)real_ps;
        if ((uint64_t)total > cap_bytes)
            return LRU_ERR_CORRUPT;
    }

    uint8_t* buf = (uint8_t*)malloc((size_t)total + 1u);
    if (!buf)
        return LRU_ERR_OOM;

    if (!chunked) {
        uint32_t pid = lru_dval_ref_part(v);
        const void* pbase = NULL;
        int rc = lru_part_acquire_ro(st, pid, &pbase);
        if (rc != LRU_OK) {
            free(buf);
            return rc;
        }
        const void* ptr = lru_dval_resolve_single_ptr(pbase, real_ps, v);
        if (!ptr) {
            lru_part_release_ro(st, pid);
            free(buf);
            return LRU_ERR_CORRUPT;
        }
        if (total > 0)
            memcpy(buf, ptr, total);
        buf[total] = 0;
        lru_part_release_ro(st, pid);
        *out_buf = buf;
        *out_len = total;
        return LRU_OK;
    }

    size_t written = 0;
    uint32_t pid = lru_dval_ref_part(v);
    uint32_t off = lru_dval_ref_off(v);
    while (pid != LRU_INVALID_ID) {
        const void* pbase = NULL;
        int rc = lru_part_acquire_ro(st, pid, &pbase);
        if (rc != LRU_OK) {
            free(buf);
            return rc;
        }
        const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
        uint32_t ulen = 0;
        const void* ptr = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == real_ps)
            ? lru_palloc_ptr_const(pbase, off, &ulen)
            : NULL;
        if (!ptr || ulen < sizeof(lru_chunk_hdr_t)) {
            lru_part_release_ro(st, pid);
            free(buf);
            return LRU_ERR_CORRUPT;
        }
        lru_chunk_hdr_t ch;
        memcpy(&ch, ptr, sizeof(ch));
        if (ch.chunk_len == 0u || ch.chunk_len > ulen - sizeof(ch) || ch.chunk_len > total - written) {
            lru_part_release_ro(st, pid);
            free(buf);
            return LRU_ERR_CORRUPT;
        }
        memcpy(buf + written, (const uint8_t*)ptr + sizeof(ch), ch.chunk_len);
        written += ch.chunk_len;
        lru_part_release_ro(st, pid);
        pid = ch.next_part;
        off = ch.next_off;
    }
    if (written != total) {
        free(buf);
        return LRU_ERR_CORRUPT;
    }
    buf[total] = 0;
    *out_buf = buf;
    *out_len = total;
    return LRU_OK;
}

uint64_t lru_dval_hash(lru_store_t* st, lru_dval_t v)
{
    uint8_t t = lru_dval_tag(v);
    switch (t) {
    case LRU_VAL_UNDEF:
        return 0x1000000000000001ull;
    case LRU_VAL_NULL:
        return 0x2000000000000002ull;
    case LRU_VAL_BOOL:
        return lru_dval_as_bool(v) ? 0x3000000000000003ull : 0x3000000000000000ull;
    case LRU_VAL_I64: {
        // Hash numerically identical i64 and f64 consistently whenever i64 is exact in IEEE-754 double
        int64_t x = lru_dval_as_i64(v);
        double dx = (double)x;
        if (dx >= -9223372036854775808.0 && dx < 9223372036854775808.0 && (int64_t)dx == x)
            return lru_mix64(lru_f64_to_ord(dx) ^ 0x4000000000000004ull);
        return lru_mix64((uint64_t)x ^ 0x4100000000000004ull);
    }
    case LRU_VAL_F64:
        return lru_mix64(lru_f64_to_ord(lru_dval_as_f64(v)) ^ 0x4000000000000004ull);
    case LRU_VAL_STR_INLINE: {
        char tmp[15];
        size_t len = lru_dval_inline_str_bytes(v, tmp);
        return lru_hash_bytes(tmp, len) ^ 0x5000000000000005ull;
    }
    case LRU_VAL_STR_REF:
    case LRU_VAL_BYTES_REF:
    case LRU_VAL_BLOB_REF: {
        uint64_t salt = (t == LRU_VAL_STR_REF)
            ? 0x5000000000000005ull
            : ((t == LRU_VAL_BYTES_REF) ? 0x6000000000000006ull : 0x7000000000000007ull);
        // Zero-malloc fast path for non-chunked blobs (>99.9% of refs)
        if (st && lru_dval_meta_valid(v) && (lru_dval_meta(v) & LRU_VAL_META_CHUNKED) == 0u) {
            uint32_t pid = lru_dval_ref_part(v);
            uint32_t total = lru_dval_ref_len(v);
            uint32_t real_ps = lru_store_part_size(st);
            const void* pbase = NULL;
            if (lru_part_acquire_ro(st, pid, &pbase) != LRU_OK)
                return 0u;
            const void* ptr = lru_dval_resolve_single_ptr(pbase, real_ps, v);
            uint64_t h = ptr ? (lru_hash_bytes(ptr, total) ^ salt) : 0u;
            lru_part_release_ro(st, pid);
            return h;
        }
        uint8_t* buf = NULL;
        size_t len = 0;
        if (lru_dval_read_payload(st, v, &buf, &len) != LRU_OK)
            return 0u;
        uint64_t h = lru_hash_bytes(buf, len) ^ salt;
        free(buf);
        return h;
    }
    default:
        return 0u;
    }
}

static int lru_dval_is_num(lru_dval_t v)
{
    uint8_t t = lru_dval_tag(v);
    return t == LRU_VAL_I64 || t == LRU_VAL_F64;
}

static int lru_dval_is_str(lru_dval_t v)
{
    uint8_t t = lru_dval_tag(v);
    return t == LRU_VAL_STR_INLINE || t == LRU_VAL_STR_REF;
}

static int lru_dval_cmp_i64_f64(int64_t x, double y)
{
    if (isnan(y))
        return -1;
    if (y < -9223372036854775808.0)
        return 1;
    if (y >= 9223372036854775808.0)
        return -1;
    double fy = floor(y);
    int64_t iy = (int64_t)fy;
    if (x < iy)
        return -1;
    if (x > iy)
        return 1;
    return (y > fy) ? -1 : 0;
}

static int lru_dval_cmp_num(lru_dval_t a, lru_dval_t b)
{
    uint8_t ta = lru_dval_tag(a), tb = lru_dval_tag(b);
    if (ta == LRU_VAL_I64 && tb == LRU_VAL_I64) {
        int64_t x = lru_dval_as_i64(a), y = lru_dval_as_i64(b);
        return (x < y) ? -1 : ((x > y) ? 1 : 0);
    }
    if (ta == LRU_VAL_F64 && tb == LRU_VAL_F64) {
        double da = lru_dval_as_f64(a), db = lru_dval_as_f64(b);
        int na = isnan(da), nb = isnan(db);
        if (na || nb)
            return na == nb ? 0 : (na ? 1 : -1);
        return (da < db) ? -1 : ((da > db) ? 1 : 0);
    }
    if (ta == LRU_VAL_I64)
        return lru_dval_cmp_i64_f64(lru_dval_as_i64(a), lru_dval_as_f64(b));
    return -lru_dval_cmp_i64_f64(lru_dval_as_i64(b), lru_dval_as_f64(a));
}

static inline int lru_dval_cmp_raw_fallback(lru_dval_t a, lru_dval_t b)
{
    if (a.lo != b.lo)
        return a.lo < b.lo ? -1 : 1;
    if (a.hi != b.hi)
        return a.hi < b.hi ? -1 : 1;
    return 0;
}

int lru_dval_cmp(lru_store_t* st, lru_dval_t a, lru_dval_t b)
{
    if (lru_dval_is_num(a) && lru_dval_is_num(b))
        return lru_dval_cmp_num(a, b);
    if (lru_dval_is_str(a) && lru_dval_is_str(b)) {
        uint8_t ta = lru_dval_tag(a), tb = lru_dval_tag(b);
        if (ta == LRU_VAL_STR_INLINE && tb == LRU_VAL_STR_INLINE) {
            char sa[15], sb[15];
            size_t la = lru_dval_inline_str_bytes(a, sa);
            size_t lb = lru_dval_inline_str_bytes(b, sb);
            size_t mn = la < lb ? la : lb;
            int c = mn ? memcmp(sa, sb, mn) : 0;
            if (c != 0)
                return c < 0 ? -1 : 1;
            return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
        }
        // Zero-malloc fast path when one is inline and the other is a single-chunk ref
        if (st && ((ta == LRU_VAL_STR_INLINE && lru_dval_meta_valid(b) && (lru_dval_meta(b) & LRU_VAL_META_CHUNKED) == 0u)
                || (tb == LRU_VAL_STR_INLINE && lru_dval_meta_valid(a) && (lru_dval_meta(a) & LRU_VAL_META_CHUNKED) == 0u))) {
            int flip = (tb == LRU_VAL_STR_INLINE);
            lru_dval_t inl = flip ? b : a;
            lru_dval_t ref = flip ? a : b;
            char si[15];
            size_t li = lru_dval_inline_str_bytes(inl, si);
            uint32_t pid = lru_dval_ref_part(ref);
            uint32_t lr = lru_dval_ref_len(ref);
            uint32_t real_ps = lru_store_part_size(st);
            const void* pbase = NULL;
            if (lru_part_acquire_ro(st, pid, &pbase) == LRU_OK) {
                const void* ptr = lru_dval_resolve_single_ptr(pbase, real_ps, ref);
                int res = ptr ? 0 : lru_dval_cmp_raw_fallback(inl, ref);
                if (ptr) {
                    size_t mn = li < lr ? li : lr;
                    int c = mn ? memcmp(si, ptr, mn) : 0;
                    res = (c != 0) ? (c < 0 ? -1 : 1) : ((li < lr) ? -1 : ((li > lr) ? 1 : 0));
                }
                lru_part_release_ro(st, pid);
                return flip ? -res : res;
            }
            return lru_dval_cmp_raw_fallback(a, b);
        }
        // Zero-malloc fast path when both are single-chunk refs in the same partition
        if (st && ta == LRU_VAL_STR_REF && tb == LRU_VAL_STR_REF
            && lru_dval_meta_valid(a) && lru_dval_meta_valid(b)
            && (lru_dval_meta(a) & LRU_VAL_META_CHUNKED) == 0u && (lru_dval_meta(b) & LRU_VAL_META_CHUNKED) == 0u
            && lru_dval_ref_part(a) == lru_dval_ref_part(b)) {
            uint32_t pid = lru_dval_ref_part(a);
            uint32_t real_ps = lru_store_part_size(st);
            const void* pbase = NULL;
            if (lru_part_acquire_ro(st, pid, &pbase) == LRU_OK) {
                const void* pa = lru_dval_resolve_single_ptr(pbase, real_ps, a);
                const void* pb = lru_dval_resolve_single_ptr(pbase, real_ps, b);
                uint32_t la = lru_dval_ref_len(a), lb = lru_dval_ref_len(b);
                int res = (pa && pb) ? 0 : lru_dval_cmp_raw_fallback(a, b);
                if (pa && pb) {
                    size_t mn = la < lb ? la : lb;
                    int c = mn ? memcmp(pa, pb, mn) : 0;
                    res = (c != 0) ? (c < 0 ? -1 : 1) : ((la < lb) ? -1 : ((la > lb) ? 1 : 0));
                }
                lru_part_release_ro(st, pid);
                return res;
            }
            return lru_dval_cmp_raw_fallback(a, b);
        }
        uint8_t* ba = NULL;
        uint8_t* bb = NULL;
        size_t la = 0, lb = 0;
        if (lru_dval_read_payload(st, a, &ba, &la) != LRU_OK || lru_dval_read_payload(st, b, &bb, &lb) != LRU_OK) {
            free(ba);
            free(bb);
            return lru_dval_cmp_raw_fallback(a, b);
        }
        size_t mn = la < lb ? la : lb;
        int c = mn ? memcmp(ba, bb, mn) : 0;
        free(ba);
        free(bb);
        if (c != 0)
            return c < 0 ? -1 : 1;
        return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
    }
    uint8_t ta = lru_dval_tag(a), tb = lru_dval_tag(b);
    if (ta != tb)
        return ta < tb ? -1 : 1;
    if (ta == LRU_VAL_UNDEF || ta == LRU_VAL_NULL)
        return 0;
    if (ta == LRU_VAL_BOOL)
        return lru_dval_as_bool(a) - lru_dval_as_bool(b);
    uint8_t* ba = NULL;
    uint8_t* bb = NULL;
    size_t la = 0, lb = 0;
    if (lru_dval_read_payload(st, a, &ba, &la) != LRU_OK || lru_dval_read_payload(st, b, &bb, &lb) != LRU_OK) {
        free(ba);
        free(bb);
        return lru_dval_cmp_raw_fallback(a, b);
    }
    // Numeric ordering for serialized BigInt blobs: [tag=9][u32_le slen][ascii decimal]
    if (ta == LRU_VAL_BLOB_REF && la >= 5u && lb >= 5u && ba[0] == 9u && bb[0] == 9u) {
        uint32_t sa_len = 0u, sb_len = 0u;
        memcpy(&sa_len, ba + 1u, 4u);
        memcpy(&sb_len, bb + 1u, 4u);
        if ((size_t)sa_len <= la - 5u && (size_t)sb_len <= lb - 5u && sa_len > 0u && sb_len > 0u) {
            const char* sa = (const char*)(ba + 5u);
            const char* sb = (const char*)(bb + 5u);
            int neg_a = (sa[0] == '-');
            int neg_b = (sb[0] == '-');
            int res = 0;
            if (neg_a != neg_b) {
                res = neg_a ? -1 : 1;
            } else {
                const char* da = neg_a ? (sa + 1) : sa;
                const char* db = neg_b ? (sb + 1) : sb;
                size_t dla = neg_a ? (sa_len - 1u) : sa_len;
                size_t dlb = neg_b ? (sb_len - 1u) : sb_len;
                if (dla != dlb)
                    res = (dla < dlb) ? -1 : 1;
                else {
                    int mc = dla ? memcmp(da, db, dla) : 0;
                    res = (mc < 0) ? -1 : ((mc > 0) ? 1 : 0);
                }
                if (neg_a)
                    res = -res;
            }
            free(ba);
            free(bb);
            return res;
        }
    }
    size_t mn = la < lb ? la : lb;
    int c = mn ? memcmp(ba, bb, mn) : 0;
    free(ba);
    free(bb);
    if (c != 0)
        return c < 0 ? -1 : 1;
    return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
}

int lru_dval_eq(lru_store_t* st, lru_dval_t a, lru_dval_t b)
{
    if (a.lo == b.lo && a.hi == b.hi && !lru_dval_is_ref(a))
        return 1;
    if (lru_dval_tag(a) == LRU_VAL_F64 && isnan(lru_dval_as_f64(a)))
        return (lru_dval_tag(b) == LRU_VAL_F64 && isnan(lru_dval_as_f64(b))) ? 1 : 0;
    return lru_dval_cmp(st, a, b) == 0;
}

int lru_dval_clone(lru_store_t* st, uint32_t* active_blob_part, lru_dval_t v, lru_dval_t* out)
{
    if (!lru_dval_is_ref(v)) {
        *out = v;
        return LRU_OK;
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = lru_dval_read_payload(st, v, &buf, &len);
    if (rc != LRU_OK)
        return rc;
    uint8_t t = lru_dval_tag(v);
    if (t == (uint8_t)LRU_VAL_STR_REF)
        rc = lru_dval_make_str(st, active_blob_part, (const char*)buf, len, out);
    else if (t == (uint8_t)LRU_VAL_BYTES_REF)
        rc = lru_dval_make_bytes(st, active_blob_part, buf, len, out);
    else
        rc = lru_dval_make_blob(st, active_blob_part, buf, len, out);
    free(buf);
    return rc;
}
