#ifndef HD_VAL_H
#define HD_VAL_H

#include "hd-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HD_VAL_UNDEF = 0,
    HD_VAL_NULL = 1,
    HD_VAL_BOOL = 2,
    HD_VAL_I64 = 3,
    HD_VAL_F64 = 4,
    HD_VAL_STR_INLINE = 5,
    HD_VAL_STR_REF = 6,
    HD_VAL_BYTES_REF = 7,
    HD_VAL_BLOB_REF = 8
} hd_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define HD_VAL_META_CHUNKED (1u << 0)
#define HD_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} hd_dval_t;

_Static_assert(sizeof(hd_dval_t) == 16, "hd_dval_t must be 16 bytes");

static inline uint8_t hd_dval_tag(hd_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t hd_dval_meta(hd_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline hd_dval_t hd_dval_undef(void)
{
    hd_dval_t v = { (uint64_t)HD_VAL_UNDEF, 0u };
    return v;
}

static inline hd_dval_t hd_dval_null(void)
{
    hd_dval_t v = { (uint64_t)HD_VAL_NULL, 0u };
    return v;
}

static inline hd_dval_t hd_dval_bool(int b)
{
    hd_dval_t v = { (uint64_t)HD_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline hd_dval_t hd_dval_i64(int64_t x)
{
    hd_dval_t v = { (uint64_t)HD_VAL_I64, (uint64_t)x };
    return v;
}

static inline hd_dval_t hd_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    hd_dval_t v = { (uint64_t)HD_VAL_F64, bits };
    return v;
}

static inline int hd_dval_as_bool(hd_dval_t v)
{
    return hd_dval_meta(v) != 0u;
}

static inline int64_t hd_dval_as_i64(hd_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double hd_dval_as_f64(hd_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int hd_dval_is_ref(hd_dval_t v)
{
    uint8_t t = hd_dval_tag(v);
    return t == HD_VAL_STR_REF || t == HD_VAL_BYTES_REF || t == HD_VAL_BLOB_REF;
}

static inline uint32_t hd_dval_ref_part(hd_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t hd_dval_ref_off(hd_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t hd_dval_ref_len(hd_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline hd_dval_t hd_dval_make_inline_str(const char* s, size_t len)
{
    hd_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > HD_VAL_INLINE_MAX)
        len = HD_VAL_INLINE_MAX;
    raw[0] = (uint8_t)HD_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        hd_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t hd_dval_inline_str_bytes(hd_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > HD_VAL_INLINE_MAX)
        len = HD_VAL_INLINE_MAX;
    memcpy(out, raw + 2, HD_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int hd_dval_make_str(hd_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, hd_dval_t* out);
int hd_dval_make_bytes(hd_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, hd_dval_t* out);
int hd_dval_make_blob(hd_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, hd_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void hd_dval_release(hd_store_t* st, hd_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int hd_dval_clone(hd_store_t* st, uint32_t* active_blob_part, hd_dval_t v, hd_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int hd_dval_read_payload(hd_store_t* st, hd_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked hd_dval_t refs (returns HD_OK + pointer + pid to pass to hd_dval_unpin_ro)
int hd_dval_pin_ro(hd_store_t* st, hd_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void hd_dval_unpin_ro(hd_store_t* st, uint32_t pid)
{
    hd_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over hd_dval_t
uint64_t hd_dval_hash(hd_store_t* st, hd_dval_t v);
int hd_dval_eq(hd_store_t* st, hd_dval_t a, hd_dval_t b);
int hd_dval_cmp(hd_store_t* st, hd_dval_t a, hd_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
