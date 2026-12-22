#ifndef IVT_VAL_H
#define IVT_VAL_H

#include "ivt-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IVT_VAL_UNDEF = 0,
    IVT_VAL_NULL = 1,
    IVT_VAL_BOOL = 2,
    IVT_VAL_I64 = 3,
    IVT_VAL_F64 = 4,
    IVT_VAL_STR_INLINE = 5,
    IVT_VAL_STR_REF = 6,
    IVT_VAL_BYTES_REF = 7,
    IVT_VAL_BLOB_REF = 8
} ivt_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define IVT_VAL_META_CHUNKED (1u << 0)
#define IVT_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} ivt_dval_t;

_Static_assert(sizeof(ivt_dval_t) == 16, "ivt_dval_t must be 16 bytes");

static inline uint8_t ivt_dval_tag(ivt_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t ivt_dval_meta(ivt_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline ivt_dval_t ivt_dval_undef(void)
{
    ivt_dval_t v = { (uint64_t)IVT_VAL_UNDEF, 0u };
    return v;
}

static inline ivt_dval_t ivt_dval_null(void)
{
    ivt_dval_t v = { (uint64_t)IVT_VAL_NULL, 0u };
    return v;
}

static inline ivt_dval_t ivt_dval_bool(int b)
{
    ivt_dval_t v = { (uint64_t)IVT_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline ivt_dval_t ivt_dval_i64(int64_t x)
{
    ivt_dval_t v = { (uint64_t)IVT_VAL_I64, (uint64_t)x };
    return v;
}

static inline ivt_dval_t ivt_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    ivt_dval_t v = { (uint64_t)IVT_VAL_F64, bits };
    return v;
}

static inline int ivt_dval_as_bool(ivt_dval_t v)
{
    return ivt_dval_meta(v) != 0u;
}

static inline int64_t ivt_dval_as_i64(ivt_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double ivt_dval_as_f64(ivt_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int ivt_dval_is_ref(ivt_dval_t v)
{
    uint8_t t = ivt_dval_tag(v);
    return t == IVT_VAL_STR_REF || t == IVT_VAL_BYTES_REF || t == IVT_VAL_BLOB_REF;
}

static inline uint32_t ivt_dval_ref_part(ivt_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t ivt_dval_ref_off(ivt_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t ivt_dval_ref_len(ivt_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline ivt_dval_t ivt_dval_make_inline_str(const char* s, size_t len)
{
    ivt_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > IVT_VAL_INLINE_MAX)
        len = IVT_VAL_INLINE_MAX;
    raw[0] = (uint8_t)IVT_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        ivt_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t ivt_dval_inline_str_bytes(ivt_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > IVT_VAL_INLINE_MAX)
        len = IVT_VAL_INLINE_MAX;
    memcpy(out, raw + 2, IVT_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int ivt_dval_make_str(ivt_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, ivt_dval_t* out);
int ivt_dval_make_bytes(ivt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, ivt_dval_t* out);
int ivt_dval_make_blob(ivt_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, ivt_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void ivt_dval_release(ivt_store_t* st, ivt_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int ivt_dval_clone(ivt_store_t* st, uint32_t* active_blob_part, ivt_dval_t v, ivt_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int ivt_dval_read_payload(ivt_store_t* st, ivt_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked ivt_dval_t refs (returns IVT_OK + pointer + pid to pass to ivt_dval_unpin_ro)
int ivt_dval_pin_ro(ivt_store_t* st, ivt_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void ivt_dval_unpin_ro(ivt_store_t* st, uint32_t pid)
{
    ivt_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over ivt_dval_t
uint64_t ivt_dval_hash(ivt_store_t* st, ivt_dval_t v);
int ivt_dval_eq(ivt_store_t* st, ivt_dval_t a, ivt_dval_t b);
int ivt_dval_cmp(ivt_store_t* st, ivt_dval_t a, ivt_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
