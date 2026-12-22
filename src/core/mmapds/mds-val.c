#include "mds-val.h"
#include "mds-alloc.h"

#include <math.h>
#include <stdlib.h>

typedef struct {
    uint32_t next_part;
    uint32_t next_off;
    uint32_t chunk_len;
    uint32_t reserved;
} mds_chunk_hdr_t;

static dval_t dval_make_ref(mds_val_tag_t tag, uint8_t meta, uint32_t part_id, uint32_t off, uint32_t len)
{
    dval_t v;
    v.lo = (uint64_t)tag | ((uint64_t)meta << 8) | ((uint64_t)part_id << 32);
    v.hi = (uint64_t)off | ((uint64_t)len << 32);
    return v;
}

static int mds_blob_alloc_chunk(mds_store_t* st, uint32_t* active_part, const mds_chunk_hdr_t* hdr,
    const uint8_t* data, uint32_t len, uint32_t* out_part, uint32_t* out_off)
{
    uint32_t total = (hdr ? (uint32_t)sizeof(*hdr) : 0u) + len;
    uint32_t real_ps = mds_store_part_size(st);
    if (*active_part != MDS_INVALID_ID) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, *active_part, &pbase);
        if (rc == MDS_OK) {
            const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
            uint32_t off = (ph->part_size == real_ps) ? mds_palloc_alloc(pbase, total) : 0u;
            if (off != 0u) {
                uint32_t ulen = 0;
                uint8_t* dst = (uint8_t*)mds_palloc_ptr(pbase, off, &ulen);
                if (dst) {
                    if (hdr) {
                        memcpy(dst, hdr, sizeof(*hdr));
                        dst += sizeof(*hdr);
                    }
                    if (len > 0u)
                        memcpy(dst, data, len);
                }
                mds_part_release_rw(st, *active_part, 1);
                *out_part = *active_part;
                *out_off = off;
                return MDS_OK;
            }
            mds_part_release_rw(st, *active_part, 0);
        }
    }

    uint32_t npid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &npid);
    if (rc != MDS_OK)
        return rc;
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, npid, &pbase);
    if (rc != MDS_OK) {
        (void)mds_part_free(st, npid);
        return rc;
    }
    mds_palloc_init(pbase, real_ps);
    uint32_t off = mds_palloc_alloc(pbase, total);
    if (off == 0u) {
        mds_part_release_rw(st, npid, 1);
        (void)mds_part_free(st, npid);
        return MDS_ERR_FULL;
    }
    uint32_t ulen = 0;
    uint8_t* dst = (uint8_t*)mds_palloc_ptr(pbase, off, &ulen);
    if (dst) {
        if (hdr) {
            memcpy(dst, hdr, sizeof(*hdr));
            dst += sizeof(*hdr);
        }
        if (len > 0u)
            memcpy(dst, data, len);
    }
    mds_part_release_rw(st, npid, 1);
    *active_part = npid;
    *out_part = npid;
    *out_off = off;
    return MDS_OK;
}

static int dval_store_ref(mds_store_t* st, uint32_t* active_part, mds_val_tag_t tag, const uint8_t* data, size_t len,
    dval_t* out)
{
    if (!st || !active_part || !out || len > UINT32_MAX)
        return MDS_ERR_INVALID;
    uint32_t psize = mds_store_part_size(st);
    uint32_t max_single = psize - (uint32_t)sizeof(mds_palloc_hdr_t) - 64u;
    if (len <= max_single) {
        uint32_t pid = 0, off = 0;
        int rc = mds_blob_alloc_chunk(st, active_part, NULL, data, (uint32_t)len, &pid, &off);
        if (rc != MDS_OK)
            return rc;
        *out = dval_make_ref(tag, 0u, pid, off, (uint32_t)len);
        return MDS_OK;
    }

    // Multi-chunk chain written directly into mapped partitions (zero temp heap allocation)
    uint32_t chunk_cap = max_single - (uint32_t)sizeof(mds_chunk_hdr_t);
    size_t pos = len;
    uint32_t next_p = MDS_INVALID_ID;
    uint32_t next_o = 0u;
    while (pos > 0) {
        size_t take = (pos > chunk_cap) ? chunk_cap : pos;
        pos -= take;
        mds_chunk_hdr_t ch = { next_p, next_o, (uint32_t)take, 0u };
        uint32_t pid = 0, off = 0;
        int rc = mds_blob_alloc_chunk(st, active_part, &ch, data + pos, (uint32_t)take, &pid, &off);
        if (rc != MDS_OK) {
            if (next_p != MDS_INVALID_ID)
                dval_release(st, dval_make_ref(tag, MDS_VAL_META_CHUNKED, next_p, next_o, (uint32_t)len));
            return rc;
        }
        next_p = pid;
        next_o = off;
    }
    *out = dval_make_ref(tag, MDS_VAL_META_CHUNKED, next_p, next_o, (uint32_t)len);
    return MDS_OK;
}

int dval_make_str(mds_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, dval_t* out)
{
    if (!out || (len > 0 && !s))
        return MDS_ERR_INVALID;
    if (len <= MDS_VAL_INLINE_MAX) {
        *out = dval_make_inline_str(s, len);
        return MDS_OK;
    }
    return dval_store_ref(st, active_blob_part, MDS_VAL_STR_REF, (const uint8_t*)s, len, out);
}

int dval_make_bytes(mds_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, dval_t* out)
{
    if (!out || (len > 0 && !data))
        return MDS_ERR_INVALID;
    return dval_store_ref(st, active_blob_part, MDS_VAL_BYTES_REF, data, len, out);
}

int dval_make_blob(mds_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, dval_t* out)
{
    if (!out || (len > 0 && !data))
        return MDS_ERR_INVALID;
    return dval_store_ref(st, active_blob_part, MDS_VAL_BLOB_REF, data, len, out);
}

static void dval_release_now(mds_store_t* st, dval_t v)
{
    if (!st || !dval_is_ref(v))
        return;
    uint32_t real_ps = mds_store_part_size(st);
    if ((dval_meta(v) & MDS_VAL_META_CHUNKED) == 0u) {
        uint32_t pid = dval_ref_part(v);
        uint32_t off = dval_ref_off(v);
        void* pbase = NULL;
        if (mds_part_acquire_rw(st, pid, &pbase) == MDS_OK) {
            const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
            int empty = 0;
            if (ph->part_size == real_ps) {
                mds_palloc_free(pbase, off);
                empty = (mds_palloc_live_blocks(pbase) == 0u);
            }
            mds_part_release_rw(st, pid, 1);
            if (empty)
                (void)mds_part_free(st, pid);
        }
        return;
    }
    uint32_t pid = dval_ref_part(v);
    uint32_t off = dval_ref_off(v);
    uint32_t max_hops = mds_store_part_count(st) + 1u;
    for (uint32_t hops = 0u; pid != MDS_INVALID_ID && hops < max_hops; hops++) {
        void* pbase = NULL;
        if (mds_part_acquire_rw(st, pid, &pbase) != MDS_OK)
            break;
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t np = MDS_INVALID_ID, no = 0u;
        int empty = 0;
        if (ph->part_size == real_ps) {
            uint32_t ulen = 0;
            const void* ptr = mds_palloc_ptr_const(pbase, off, &ulen);
            if (ptr && ulen >= sizeof(mds_chunk_hdr_t)) {
                mds_chunk_hdr_t ch;
                memcpy(&ch, ptr, sizeof(ch));
                np = ch.next_part;
                no = ch.next_off;
            }
            mds_palloc_free(pbase, off);
            empty = (mds_palloc_live_blocks(pbase) == 0u);
        }
        mds_part_release_rw(st, pid, 1);
        if (empty)
            (void)mds_part_free(st, pid);
        pid = np;
        off = no;
    }
}

static void dval_release_raw(mds_store_t* st, uint64_t lo, uint64_t hi)
{
    dval_t v;
    v.lo = lo;
    v.hi = hi;
    dval_release_now(st, v);
}

void dval_release(mds_store_t* st, dval_t v)
{
    if (!st || !dval_is_ref(v))
        return;
    if (mds_store_val_defer(st, v.lo, v.hi, dval_release_raw))
        return;
    dval_release_now(st, v);
}

int dval_read_payload(mds_store_t* st, dval_t v, uint8_t** out_buf, size_t* out_len)
{
    if (!out_buf || !out_len)
        return MDS_ERR_INVALID;
    *out_buf = NULL;
    *out_len = 0;
    if (dval_tag(v) == MDS_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = dval_inline_str_bytes(v, tmp);
        uint8_t* b = (uint8_t*)malloc(len + 1u);
        if (!b)
            return MDS_ERR_OOM;
        if (len > 0)
            memcpy(b, tmp, len);
        b[len] = 0;
        *out_buf = b;
        *out_len = len;
        return MDS_OK;
    }
    if (!st || !dval_is_ref(v))
        return MDS_ERR_INVALID;

    uint32_t total = dval_ref_len(v);
    uint8_t* buf = (uint8_t*)malloc((size_t)total + 1u);
    if (!buf)
        return MDS_ERR_OOM;

    uint32_t real_ps = mds_store_part_size(st);
    if ((dval_meta(v) & MDS_VAL_META_CHUNKED) == 0u) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, dval_ref_part(v), &pbase);
        if (rc != MDS_OK) {
            free(buf);
            return rc;
        }
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t ulen = 0;
        const void* ptr = (ph->part_size == real_ps) ? mds_palloc_ptr_const(pbase, dval_ref_off(v), &ulen) : NULL;
        if (!ptr || ulen != total) {
            mds_part_release_ro(st, dval_ref_part(v));
            free(buf);
            return MDS_ERR_CORRUPT;
        }
        if (total > 0)
            memcpy(buf, ptr, total);
        buf[total] = 0;
        mds_part_release_ro(st, dval_ref_part(v));
        *out_buf = buf;
        *out_len = total;
        return MDS_OK;
    }

    size_t written = 0;
    uint32_t pid = dval_ref_part(v);
    uint32_t off = dval_ref_off(v);
    while (pid != MDS_INVALID_ID) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK) {
            free(buf);
            return rc;
        }
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t ulen = 0;
        const void* ptr = (ph->part_size == real_ps) ? mds_palloc_ptr_const(pbase, off, &ulen) : NULL;
        if (!ptr || ulen < sizeof(mds_chunk_hdr_t)) {
            mds_part_release_ro(st, pid);
            free(buf);
            return MDS_ERR_CORRUPT;
        }
        mds_chunk_hdr_t ch;
        memcpy(&ch, ptr, sizeof(ch));
        if (ch.chunk_len == 0u || ch.chunk_len > ulen - sizeof(ch) || ch.chunk_len > total - written) {
            mds_part_release_ro(st, pid);
            free(buf);
            return MDS_ERR_CORRUPT;
        }
        memcpy(buf + written, (const uint8_t*)ptr + sizeof(ch), ch.chunk_len);
        written += ch.chunk_len;
        mds_part_release_ro(st, pid);
        pid = ch.next_part;
        off = ch.next_off;
    }
    if (written != total) {
        free(buf);
        return MDS_ERR_CORRUPT;
    }
    buf[total] = 0;
    *out_buf = buf;
    *out_len = total;
    return MDS_OK;
}

uint64_t dval_hash(mds_store_t* st, dval_t v)
{
    uint8_t t = dval_tag(v);
    switch (t) {
    case MDS_VAL_UNDEF:
        return 0x1000000000000001ull;
    case MDS_VAL_NULL:
        return 0x2000000000000002ull;
    case MDS_VAL_BOOL:
        return dval_as_bool(v) ? 0x3000000000000003ull : 0x3000000000000000ull;
    case MDS_VAL_I64: {
        // Hash numerically identical i64 and f64 consistently whenever i64 is exact in IEEE-754 double
        int64_t x = dval_as_i64(v);
        double dx = (double)x;
        if (dx >= -9223372036854775808.0 && dx < 9223372036854775808.0 && (int64_t)dx == x)
            return mds_mix64(mds_f64_to_ord(dx) ^ 0x4000000000000004ull);
        return mds_mix64((uint64_t)x ^ 0x4100000000000004ull);
    }
    case MDS_VAL_F64:
        return mds_mix64(mds_f64_to_ord(dval_as_f64(v)) ^ 0x4000000000000004ull);
    case MDS_VAL_STR_INLINE: {
        char tmp[15];
        size_t len = dval_inline_str_bytes(v, tmp);
        return mds_hash_bytes(tmp, len) ^ 0x5000000000000005ull;
    }
    case MDS_VAL_STR_REF:
    case MDS_VAL_BYTES_REF:
    case MDS_VAL_BLOB_REF: {
        uint64_t salt = (t == MDS_VAL_STR_REF)
            ? 0x5000000000000005ull
            : ((t == MDS_VAL_BYTES_REF) ? 0x6000000000000006ull : 0x7000000000000007ull);
        // Zero-malloc fast path for non-chunked blobs (>99.9% of refs)
        if (st && (dval_meta(v) & MDS_VAL_META_CHUNKED) == 0u) {
            uint32_t pid = dval_ref_part(v);
            uint32_t total = dval_ref_len(v);
            const void* pbase = NULL;
            if (mds_part_acquire_ro(st, pid, &pbase) != MDS_OK)
                return 0u;
            const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
            uint32_t ulen = 0;
            const void* ptr = (ph->part_size == mds_store_part_size(st))
                ? mds_palloc_ptr_const(pbase, dval_ref_off(v), &ulen)
                : NULL;
            uint64_t h = (ptr && ulen == total) ? (mds_hash_bytes(ptr, total) ^ salt) : 0u;
            mds_part_release_ro(st, pid);
            return h;
        }
        uint8_t* buf = NULL;
        size_t len = 0;
        if (dval_read_payload(st, v, &buf, &len) != MDS_OK)
            return 0u;
        uint64_t h = mds_hash_bytes(buf, len) ^ salt;
        free(buf);
        return h;
    }
    default:
        return 0u;
    }
}

static int dval_is_num(dval_t v)
{
    uint8_t t = dval_tag(v);
    return t == MDS_VAL_I64 || t == MDS_VAL_F64;
}

static int dval_is_str(dval_t v)
{
    uint8_t t = dval_tag(v);
    return t == MDS_VAL_STR_INLINE || t == MDS_VAL_STR_REF;
}

static int dval_cmp_i64_f64(int64_t x, double y)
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

static int dval_cmp_num(dval_t a, dval_t b)
{
    uint8_t ta = dval_tag(a), tb = dval_tag(b);
    if (ta == MDS_VAL_I64 && tb == MDS_VAL_I64) {
        int64_t x = dval_as_i64(a), y = dval_as_i64(b);
        return (x < y) ? -1 : ((x > y) ? 1 : 0);
    }
    if (ta == MDS_VAL_F64 && tb == MDS_VAL_F64) {
        double da = dval_as_f64(a), db = dval_as_f64(b);
        int na = isnan(da), nb = isnan(db);
        if (na || nb)
            return na == nb ? 0 : (na ? 1 : -1);
        return (da < db) ? -1 : ((da > db) ? 1 : 0);
    }
    if (ta == MDS_VAL_I64)
        return dval_cmp_i64_f64(dval_as_i64(a), dval_as_f64(b));
    return -dval_cmp_i64_f64(dval_as_i64(b), dval_as_f64(a));
}

int dval_cmp(mds_store_t* st, dval_t a, dval_t b)
{
    if (dval_is_num(a) && dval_is_num(b))
        return dval_cmp_num(a, b);
    if (dval_is_str(a) && dval_is_str(b)) {
        uint8_t ta = dval_tag(a), tb = dval_tag(b);
        if (ta == MDS_VAL_STR_INLINE && tb == MDS_VAL_STR_INLINE) {
            char sa[15], sb[15];
            size_t la = dval_inline_str_bytes(a, sa);
            size_t lb = dval_inline_str_bytes(b, sb);
            size_t mn = la < lb ? la : lb;
            int c = mn ? memcmp(sa, sb, mn) : 0;
            if (c != 0)
                return c < 0 ? -1 : 1;
            return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
        }
        // Zero-malloc fast path when one is inline and the other is a single-chunk ref
        if (st && ((ta == MDS_VAL_STR_INLINE && (dval_meta(b) & MDS_VAL_META_CHUNKED) == 0u)
                || (tb == MDS_VAL_STR_INLINE && (dval_meta(a) & MDS_VAL_META_CHUNKED) == 0u))) {
            int flip = (tb == MDS_VAL_STR_INLINE);
            dval_t inl = flip ? b : a;
            dval_t ref = flip ? a : b;
            char si[15];
            size_t li = dval_inline_str_bytes(inl, si);
            uint32_t pid = dval_ref_part(ref);
            uint32_t lr = dval_ref_len(ref);
            const void* pbase = NULL;
            if (mds_part_acquire_ro(st, pid, &pbase) == MDS_OK) {
                const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
                uint32_t ulen = 0;
                const void* ptr = (ph->part_size == mds_store_part_size(st))
                    ? mds_palloc_ptr_const(pbase, dval_ref_off(ref), &ulen)
                    : NULL;
                int res = 0;
                if (ptr && ulen == lr) {
                    size_t mn = li < lr ? li : lr;
                    int c = mn ? memcmp(si, ptr, mn) : 0;
                    res = (c != 0) ? (c < 0 ? -1 : 1) : ((li < lr) ? -1 : ((li > lr) ? 1 : 0));
                }
                mds_part_release_ro(st, pid);
                return flip ? -res : res;
            }
            return 0;
        }
        // Zero-malloc fast path when both are single-chunk refs in the same partition
        if (st && ta == MDS_VAL_STR_REF && tb == MDS_VAL_STR_REF
            && (dval_meta(a) & MDS_VAL_META_CHUNKED) == 0u && (dval_meta(b) & MDS_VAL_META_CHUNKED) == 0u
            && dval_ref_part(a) == dval_ref_part(b)) {
            uint32_t pid = dval_ref_part(a);
            const void* pbase = NULL;
            if (mds_part_acquire_ro(st, pid, &pbase) == MDS_OK) {
                const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
                uint32_t ula = 0, ulb = 0;
                const void* pa = (ph->part_size == mds_store_part_size(st))
                    ? mds_palloc_ptr_const(pbase, dval_ref_off(a), &ula)
                    : NULL;
                const void* pb = (ph->part_size == mds_store_part_size(st))
                    ? mds_palloc_ptr_const(pbase, dval_ref_off(b), &ulb)
                    : NULL;
                int res = 0;
                if (pa && pb && ula == dval_ref_len(a) && ulb == dval_ref_len(b)) {
                    size_t mn = ula < ulb ? ula : ulb;
                    int c = mn ? memcmp(pa, pb, mn) : 0;
                    res = (c != 0) ? (c < 0 ? -1 : 1) : ((ula < ulb) ? -1 : ((ula > ulb) ? 1 : 0));
                }
                mds_part_release_ro(st, pid);
                return res;
            }
            return 0;
        }
        uint8_t* ba = NULL;
        uint8_t* bb = NULL;
        size_t la = 0, lb = 0;
        if (dval_read_payload(st, a, &ba, &la) != MDS_OK || dval_read_payload(st, b, &bb, &lb) != MDS_OK) {
            free(ba);
            free(bb);
            return 0;
        }
        size_t mn = la < lb ? la : lb;
        int c = mn ? memcmp(ba, bb, mn) : 0;
        free(ba);
        free(bb);
        if (c != 0)
            return c < 0 ? -1 : 1;
        return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
    }
    uint8_t ta = dval_tag(a), tb = dval_tag(b);
    if (ta != tb)
        return ta < tb ? -1 : 1;
    if (ta == MDS_VAL_UNDEF || ta == MDS_VAL_NULL)
        return 0;
    if (ta == MDS_VAL_BOOL)
        return dval_as_bool(a) - dval_as_bool(b);
    uint8_t* ba = NULL;
    uint8_t* bb = NULL;
    size_t la = 0, lb = 0;
    if (dval_read_payload(st, a, &ba, &la) != MDS_OK || dval_read_payload(st, b, &bb, &lb) != MDS_OK) {
        free(ba);
        free(bb);
        return 0;
    }
    // Numeric ordering for serialized BigInt blobs: [tag=9][u32_le slen][ascii decimal]
    if (ta == MDS_VAL_BLOB_REF && la >= 5u && lb >= 5u && ba[0] == 9u && bb[0] == 9u) {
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

int dval_eq(mds_store_t* st, dval_t a, dval_t b)
{
    if (a.lo == b.lo && a.hi == b.hi && !dval_is_ref(a))
        return 1;
    if (dval_tag(a) == MDS_VAL_F64 && isnan(dval_as_f64(a)))
        return (dval_tag(b) == MDS_VAL_F64 && isnan(dval_as_f64(b))) ? 1 : 0;
    return dval_cmp(st, a, b) == 0;
}

int dval_clone(mds_store_t* st, uint32_t* active_blob_part, dval_t v, dval_t* out)
{
    if (!dval_is_ref(v)) {
        *out = v;
        return MDS_OK;
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = dval_read_payload(st, v, &buf, &len);
    if (rc != MDS_OK)
        return rc;
    uint8_t t = dval_tag(v);
    if (t == (uint8_t)MDS_VAL_STR_REF)
        rc = dval_make_str(st, active_blob_part, (const char*)buf, len, out);
    else if (t == (uint8_t)MDS_VAL_BYTES_REF)
        rc = dval_make_bytes(st, active_blob_part, buf, len, out);
    else
        rc = dval_make_blob(st, active_blob_part, buf, len, out);
    free(buf);
    return rc;
}
