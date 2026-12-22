#ifndef RTK_VAL_H
#define RTK_VAL_H

#include "rtk-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RTK_VAL_UNDEF = 0,
    RTK_VAL_NULL = 1,
    RTK_VAL_BOOL = 2,
    RTK_VAL_I64 = 3,
    RTK_VAL_F64 = 4,
    RTK_VAL_STR_INLINE = 5,
    RTK_VAL_STR_REF = 6,
    RTK_VAL_BYTES_REF = 7,
    RTK_VAL_BLOB_REF = 8
} rtk_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define RTK_VAL_META_CHUNKED (1u << 0)
#define RTK_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} rtk_dval_t;

_Static_assert(sizeof(rtk_dval_t) == 16, "rtk_dval_t must be 16 bytes");

static inline uint8_t rtk_dval_tag(rtk_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t rtk_dval_meta(rtk_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline rtk_dval_t rtk_dval_undef(void)
{
    rtk_dval_t v = { (uint64_t)RTK_VAL_UNDEF, 0u };
    return v;
}

static inline rtk_dval_t rtk_dval_null(void)
{
    rtk_dval_t v = { (uint64_t)RTK_VAL_NULL, 0u };
    return v;
}

static inline rtk_dval_t rtk_dval_bool(int b)
{
    rtk_dval_t v = { (uint64_t)RTK_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline rtk_dval_t rtk_dval_i64(int64_t x)
{
    rtk_dval_t v = { (uint64_t)RTK_VAL_I64, (uint64_t)x };
    return v;
}

static inline rtk_dval_t rtk_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    rtk_dval_t v = { (uint64_t)RTK_VAL_F64, bits };
    return v;
}

static inline int rtk_dval_as_bool(rtk_dval_t v)
{
    return rtk_dval_meta(v) != 0u;
}

static inline int64_t rtk_dval_as_i64(rtk_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double rtk_dval_as_f64(rtk_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int rtk_dval_is_ref(rtk_dval_t v)
{
    uint8_t t = rtk_dval_tag(v);
    return t == RTK_VAL_STR_REF || t == RTK_VAL_BYTES_REF || t == RTK_VAL_BLOB_REF;
}

static inline uint32_t rtk_dval_ref_part(rtk_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t rtk_dval_ref_off(rtk_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t rtk_dval_ref_len(rtk_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline rtk_dval_t rtk_dval_make_inline_str(const char* s, size_t len)
{
    rtk_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > RTK_VAL_INLINE_MAX)
        len = RTK_VAL_INLINE_MAX;
    raw[0] = (uint8_t)RTK_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        rtk_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t rtk_dval_inline_str_bytes(rtk_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > RTK_VAL_INLINE_MAX)
        len = RTK_VAL_INLINE_MAX;
    memcpy(out, raw + 2, RTK_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int rtk_dval_make_str(rtk_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, rtk_dval_t* out);
int rtk_dval_make_bytes(rtk_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, rtk_dval_t* out);
int rtk_dval_make_blob(rtk_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, rtk_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void rtk_dval_release(rtk_store_t* st, rtk_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int rtk_dval_clone(rtk_store_t* st, uint32_t* active_blob_part, rtk_dval_t v, rtk_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int rtk_dval_read_payload(rtk_store_t* st, rtk_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked rtk_dval_t refs (returns RTK_OK + pointer + pid to pass to rtk_dval_unpin_ro)
int rtk_dval_pin_ro(rtk_store_t* st, rtk_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void rtk_dval_unpin_ro(rtk_store_t* st, uint32_t pid)
{
    rtk_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over rtk_dval_t
uint64_t rtk_dval_hash(rtk_store_t* st, rtk_dval_t v);
int rtk_dval_eq(rtk_store_t* st, rtk_dval_t a, rtk_dval_t b);
int rtk_dval_cmp(rtk_store_t* st, rtk_dval_t a, rtk_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
