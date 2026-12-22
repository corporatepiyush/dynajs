#ifndef MDS_VAL_H
#define MDS_VAL_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MDS_VAL_UNDEF = 0,
    MDS_VAL_NULL = 1,
    MDS_VAL_BOOL = 2,
    MDS_VAL_I64 = 3,
    MDS_VAL_F64 = 4,
    MDS_VAL_STR_INLINE = 5,
    MDS_VAL_STR_REF = 6,
    MDS_VAL_BYTES_REF = 7,
    MDS_VAL_BLOB_REF = 8
} mds_val_tag_t;

// Blob reference flag in meta byte: bit 0 indicates multi-chunk chain across partitions
#define MDS_VAL_META_CHUNKED 1u
#define MDS_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} dval_t;

_Static_assert(sizeof(dval_t) == 16, "dval_t must be 16 bytes");

static inline uint8_t dval_tag(dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t dval_meta(dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline dval_t dval_undef(void)
{
    dval_t v = { (uint64_t)MDS_VAL_UNDEF, 0u };
    return v;
}

static inline dval_t dval_null(void)
{
    dval_t v = { (uint64_t)MDS_VAL_NULL, 0u };
    return v;
}

static inline dval_t dval_bool(int b)
{
    dval_t v = { (uint64_t)MDS_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline dval_t dval_i64(int64_t x)
{
    dval_t v = { (uint64_t)MDS_VAL_I64, (uint64_t)x };
    return v;
}

static inline dval_t dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    dval_t v = { (uint64_t)MDS_VAL_F64, bits };
    return v;
}

static inline int dval_as_bool(dval_t v)
{
    return dval_meta(v) != 0u;
}

static inline int64_t dval_as_i64(dval_t v)
{
    return (int64_t)v.hi;
}

static inline double dval_as_f64(dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int dval_is_ref(dval_t v)
{
    uint8_t t = dval_tag(v);
    return t == MDS_VAL_STR_REF || t == MDS_VAL_BYTES_REF || t == MDS_VAL_BLOB_REF;
}

static inline uint32_t dval_ref_part(dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t dval_ref_off(dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t dval_ref_len(dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline dval_t dval_make_inline_str(const char* s, size_t len)
{
    dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > MDS_VAL_INLINE_MAX)
        len = MDS_VAL_INLINE_MAX;
    raw[0] = (uint8_t)MDS_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        mds_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t dval_inline_str_bytes(dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > MDS_VAL_INLINE_MAX)
        len = MDS_VAL_INLINE_MAX;
    memcpy(out, raw + 2, MDS_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int dval_make_str(mds_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, dval_t* out);
int dval_make_bytes(mds_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, dval_t* out);
int dval_make_blob(mds_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void dval_release(mds_store_t* st, dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int dval_clone(mds_store_t* st, uint32_t* active_blob_part, dval_t v, dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int dval_read_payload(mds_store_t* st, dval_t v, uint8_t** out_buf, size_t* out_len);

// Pure-C worker-thread-safe hash, equality, and total ordering over dval_t
uint64_t dval_hash(mds_store_t* st, dval_t v);
int dval_eq(mds_store_t* st, dval_t a, dval_t b);
int dval_cmp(mds_store_t* st, dval_t a, dval_t b);

#ifdef __cplusplus
}
#endif

#endif
