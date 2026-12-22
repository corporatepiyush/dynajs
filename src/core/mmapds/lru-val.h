#ifndef LRU_VAL_H
#define LRU_VAL_H

#include "lru-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LRU_VAL_UNDEF = 0,
    LRU_VAL_NULL = 1,
    LRU_VAL_BOOL = 2,
    LRU_VAL_I64 = 3,
    LRU_VAL_F64 = 4,
    LRU_VAL_STR_INLINE = 5,
    LRU_VAL_STR_REF = 6,
    LRU_VAL_BYTES_REF = 7,
    LRU_VAL_BLOB_REF = 8
} lru_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define LRU_VAL_META_CHUNKED (1u << 0)
#define LRU_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} lru_dval_t;

_Static_assert(sizeof(lru_dval_t) == 16, "lru_dval_t must be 16 bytes");

static inline uint8_t lru_dval_tag(lru_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t lru_dval_meta(lru_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline lru_dval_t lru_dval_undef(void)
{
    lru_dval_t v = { (uint64_t)LRU_VAL_UNDEF, 0u };
    return v;
}

static inline lru_dval_t lru_dval_null(void)
{
    lru_dval_t v = { (uint64_t)LRU_VAL_NULL, 0u };
    return v;
}

static inline lru_dval_t lru_dval_bool(int b)
{
    lru_dval_t v = { (uint64_t)LRU_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline lru_dval_t lru_dval_i64(int64_t x)
{
    lru_dval_t v = { (uint64_t)LRU_VAL_I64, (uint64_t)x };
    return v;
}

static inline lru_dval_t lru_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    lru_dval_t v = { (uint64_t)LRU_VAL_F64, bits };
    return v;
}

static inline int lru_dval_as_bool(lru_dval_t v)
{
    return lru_dval_meta(v) != 0u;
}

static inline int64_t lru_dval_as_i64(lru_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double lru_dval_as_f64(lru_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int lru_dval_is_ref(lru_dval_t v)
{
    uint8_t t = lru_dval_tag(v);
    return t == LRU_VAL_STR_REF || t == LRU_VAL_BYTES_REF || t == LRU_VAL_BLOB_REF;
}

static inline uint32_t lru_dval_ref_part(lru_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t lru_dval_ref_off(lru_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t lru_dval_ref_len(lru_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline lru_dval_t lru_dval_make_inline_str(const char* s, size_t len)
{
    lru_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > LRU_VAL_INLINE_MAX)
        len = LRU_VAL_INLINE_MAX;
    raw[0] = (uint8_t)LRU_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        lru_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t lru_dval_inline_str_bytes(lru_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > LRU_VAL_INLINE_MAX)
        len = LRU_VAL_INLINE_MAX;
    memcpy(out, raw + 2, LRU_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int lru_dval_make_str(lru_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, lru_dval_t* out);
int lru_dval_make_bytes(lru_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lru_dval_t* out);
int lru_dval_make_blob(lru_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lru_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void lru_dval_release(lru_store_t* st, lru_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int lru_dval_clone(lru_store_t* st, uint32_t* active_blob_part, lru_dval_t v, lru_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int lru_dval_read_payload(lru_store_t* st, lru_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked lru_dval_t refs (returns LRU_OK + pointer + pid to pass to lru_dval_unpin_ro)
int lru_dval_pin_ro(lru_store_t* st, lru_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void lru_dval_unpin_ro(lru_store_t* st, uint32_t pid)
{
    lru_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over lru_dval_t
uint64_t lru_dval_hash(lru_store_t* st, lru_dval_t v);
int lru_dval_eq(lru_store_t* st, lru_dval_t a, lru_dval_t b);
int lru_dval_cmp(lru_store_t* st, lru_dval_t a, lru_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
