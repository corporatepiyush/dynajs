#ifndef SBPT_VAL_H
#define SBPT_VAL_H

#include "sbpt-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SBPT_VAL_UNDEF = 0,
    SBPT_VAL_NULL = 1,
    SBPT_VAL_BOOL = 2,
    SBPT_VAL_I64 = 3,
    SBPT_VAL_F64 = 4,
    SBPT_VAL_STR_INLINE = 5,
    SBPT_VAL_STR_REF = 6,
    SBPT_VAL_BYTES_REF = 7,
    SBPT_VAL_BLOB_REF = 8
} sbpt_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define SBPT_VAL_META_CHUNKED (1u << 0)
#define SBPT_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} sbpt_dval_t;

_Static_assert(sizeof(sbpt_dval_t) == 16, "sbpt_dval_t must be 16 bytes");

static inline uint8_t sbpt_dval_tag(sbpt_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t sbpt_dval_meta(sbpt_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline sbpt_dval_t sbpt_dval_undef(void)
{
    sbpt_dval_t v = { (uint64_t)SBPT_VAL_UNDEF, 0u };
    return v;
}

static inline sbpt_dval_t sbpt_dval_null(void)
{
    sbpt_dval_t v = { (uint64_t)SBPT_VAL_NULL, 0u };
    return v;
}

static inline sbpt_dval_t sbpt_dval_bool(int b)
{
    sbpt_dval_t v = { (uint64_t)SBPT_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline sbpt_dval_t sbpt_dval_i64(int64_t x)
{
    sbpt_dval_t v = { (uint64_t)SBPT_VAL_I64, (uint64_t)x };
    return v;
}

static inline sbpt_dval_t sbpt_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    sbpt_dval_t v = { (uint64_t)SBPT_VAL_F64, bits };
    return v;
}

static inline int sbpt_dval_as_bool(sbpt_dval_t v)
{
    return sbpt_dval_meta(v) != 0u;
}

static inline int64_t sbpt_dval_as_i64(sbpt_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double sbpt_dval_as_f64(sbpt_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int sbpt_dval_is_ref(sbpt_dval_t v)
{
    uint8_t t = sbpt_dval_tag(v);
    return t == SBPT_VAL_STR_REF || t == SBPT_VAL_BYTES_REF || t == SBPT_VAL_BLOB_REF;
}

static inline uint32_t sbpt_dval_ref_part(sbpt_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t sbpt_dval_ref_off(sbpt_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t sbpt_dval_ref_len(sbpt_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline sbpt_dval_t sbpt_dval_make_inline_str(const char* s, size_t len)
{
    sbpt_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > SBPT_VAL_INLINE_MAX)
        len = SBPT_VAL_INLINE_MAX;
    raw[0] = (uint8_t)SBPT_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        sbpt_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t sbpt_dval_inline_str_bytes(sbpt_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > SBPT_VAL_INLINE_MAX)
        len = SBPT_VAL_INLINE_MAX;
    memcpy(out, raw + 2, SBPT_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int sbpt_dval_make_str(sbpt_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, sbpt_dval_t* out);
int sbpt_dval_make_bytes(sbpt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, sbpt_dval_t* out);
int sbpt_dval_make_blob(sbpt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, sbpt_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void sbpt_dval_release(sbpt_store_t* st, sbpt_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int sbpt_dval_clone(sbpt_store_t* st, uint32_t* active_blob_part, sbpt_dval_t v, sbpt_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int sbpt_dval_read_payload(sbpt_store_t* st, sbpt_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked sbpt_dval_t refs (returns SBPT_OK + pointer + pid to pass to sbpt_dval_unpin_ro)
int sbpt_dval_pin_ro(sbpt_store_t* st, sbpt_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void sbpt_dval_unpin_ro(sbpt_store_t* st, uint32_t pid)
{
    sbpt_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over sbpt_dval_t
uint64_t sbpt_dval_hash(sbpt_store_t* st, sbpt_dval_t v);
int sbpt_dval_eq(sbpt_store_t* st, sbpt_dval_t a, sbpt_dval_t b);
int sbpt_dval_cmp(sbpt_store_t* st, sbpt_dval_t a, sbpt_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
