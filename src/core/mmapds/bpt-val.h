#ifndef BPT_VAL_H
#define BPT_VAL_H

#include "bpt-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BPT_VAL_UNDEF = 0,
    BPT_VAL_NULL = 1,
    BPT_VAL_BOOL = 2,
    BPT_VAL_I64 = 3,
    BPT_VAL_F64 = 4,
    BPT_VAL_STR_INLINE = 5,
    BPT_VAL_STR_REF = 6,
    BPT_VAL_BYTES_REF = 7,
    BPT_VAL_BLOB_REF = 8
} bpt_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define BPT_VAL_META_CHUNKED (1u << 0)
#define BPT_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} bpt_dval_t;

_Static_assert(sizeof(bpt_dval_t) == 16, "bpt_dval_t must be 16 bytes");

static inline uint8_t bpt_dval_tag(bpt_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t bpt_dval_meta(bpt_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline bpt_dval_t bpt_dval_undef(void)
{
    bpt_dval_t v = { (uint64_t)BPT_VAL_UNDEF, 0u };
    return v;
}

static inline bpt_dval_t bpt_dval_null(void)
{
    bpt_dval_t v = { (uint64_t)BPT_VAL_NULL, 0u };
    return v;
}

static inline bpt_dval_t bpt_dval_bool(int b)
{
    bpt_dval_t v = { (uint64_t)BPT_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline bpt_dval_t bpt_dval_i64(int64_t x)
{
    bpt_dval_t v = { (uint64_t)BPT_VAL_I64, (uint64_t)x };
    return v;
}

static inline bpt_dval_t bpt_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    bpt_dval_t v = { (uint64_t)BPT_VAL_F64, bits };
    return v;
}

static inline int bpt_dval_as_bool(bpt_dval_t v)
{
    return bpt_dval_meta(v) != 0u;
}

static inline int64_t bpt_dval_as_i64(bpt_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double bpt_dval_as_f64(bpt_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int bpt_dval_is_ref(bpt_dval_t v)
{
    uint8_t t = bpt_dval_tag(v);
    return t == BPT_VAL_STR_REF || t == BPT_VAL_BYTES_REF || t == BPT_VAL_BLOB_REF;
}

static inline uint32_t bpt_dval_ref_part(bpt_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t bpt_dval_ref_off(bpt_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t bpt_dval_ref_len(bpt_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline bpt_dval_t bpt_dval_make_inline_str(const char* s, size_t len)
{
    bpt_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > BPT_VAL_INLINE_MAX)
        len = BPT_VAL_INLINE_MAX;
    raw[0] = (uint8_t)BPT_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        bpt_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t bpt_dval_inline_str_bytes(bpt_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > BPT_VAL_INLINE_MAX)
        len = BPT_VAL_INLINE_MAX;
    memcpy(out, raw + 2, BPT_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int bpt_dval_make_str(bpt_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, bpt_dval_t* out);
int bpt_dval_make_bytes(bpt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, bpt_dval_t* out);
int bpt_dval_make_blob(bpt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, bpt_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void bpt_dval_release(bpt_store_t* st, bpt_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int bpt_dval_clone(bpt_store_t* st, uint32_t* active_blob_part, bpt_dval_t v, bpt_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int bpt_dval_read_payload(bpt_store_t* st, bpt_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked bpt_dval_t refs (returns BPT_OK + pointer + pid to pass to bpt_dval_unpin_ro)
int bpt_dval_pin_ro(bpt_store_t* st, bpt_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void bpt_dval_unpin_ro(bpt_store_t* st, uint32_t pid)
{
    bpt_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over bpt_dval_t
uint64_t bpt_dval_hash(bpt_store_t* st, bpt_dval_t v);
int bpt_dval_eq(bpt_store_t* st, bpt_dval_t a, bpt_dval_t b);
int bpt_dval_cmp(bpt_store_t* st, bpt_dval_t a, bpt_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
