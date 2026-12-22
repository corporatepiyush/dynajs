#ifndef LIN_VAL_H
#define LIN_VAL_H

#include "lin-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LIN_VAL_UNDEF = 0,
    LIN_VAL_NULL = 1,
    LIN_VAL_BOOL = 2,
    LIN_VAL_I64 = 3,
    LIN_VAL_F64 = 4,
    LIN_VAL_STR_INLINE = 5,
    LIN_VAL_STR_REF = 6,
    LIN_VAL_BYTES_REF = 7,
    LIN_VAL_BLOB_REF = 8
} lin_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define LIN_VAL_META_CHUNKED (1u << 0)
#define LIN_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} lin_dval_t;

_Static_assert(sizeof(lin_dval_t) == 16, "lin_dval_t must be 16 bytes");

static inline uint8_t lin_dval_tag(lin_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t lin_dval_meta(lin_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline lin_dval_t lin_dval_undef(void)
{
    lin_dval_t v = { (uint64_t)LIN_VAL_UNDEF, 0u };
    return v;
}

static inline lin_dval_t lin_dval_null(void)
{
    lin_dval_t v = { (uint64_t)LIN_VAL_NULL, 0u };
    return v;
}

static inline lin_dval_t lin_dval_bool(int b)
{
    lin_dval_t v = { (uint64_t)LIN_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline lin_dval_t lin_dval_i64(int64_t x)
{
    lin_dval_t v = { (uint64_t)LIN_VAL_I64, (uint64_t)x };
    return v;
}

static inline lin_dval_t lin_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    lin_dval_t v = { (uint64_t)LIN_VAL_F64, bits };
    return v;
}

static inline int lin_dval_as_bool(lin_dval_t v)
{
    return lin_dval_meta(v) != 0u;
}

static inline int64_t lin_dval_as_i64(lin_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double lin_dval_as_f64(lin_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int lin_dval_is_ref(lin_dval_t v)
{
    uint8_t t = lin_dval_tag(v);
    return t == LIN_VAL_STR_REF || t == LIN_VAL_BYTES_REF || t == LIN_VAL_BLOB_REF;
}

static inline uint32_t lin_dval_ref_part(lin_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t lin_dval_ref_off(lin_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t lin_dval_ref_len(lin_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline lin_dval_t lin_dval_make_inline_str(const char* s, size_t len)
{
    lin_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > LIN_VAL_INLINE_MAX)
        len = LIN_VAL_INLINE_MAX;
    raw[0] = (uint8_t)LIN_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        lin_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t lin_dval_inline_str_bytes(lin_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > LIN_VAL_INLINE_MAX)
        len = LIN_VAL_INLINE_MAX;
    memcpy(out, raw + 2, LIN_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int lin_dval_make_str(lin_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, lin_dval_t* out);
int lin_dval_make_bytes(lin_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lin_dval_t* out);
int lin_dval_make_blob(lin_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, lin_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void lin_dval_release(lin_store_t* st, lin_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int lin_dval_clone(lin_store_t* st, uint32_t* active_blob_part, lin_dval_t v, lin_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int lin_dval_read_payload(lin_store_t* st, lin_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked lin_dval_t refs (returns LIN_OK + pointer + pid to pass to lin_dval_unpin_ro)
int lin_dval_pin_ro(lin_store_t* st, lin_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void lin_dval_unpin_ro(lin_store_t* st, uint32_t pid)
{
    lin_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over lin_dval_t
uint64_t lin_dval_hash(lin_store_t* st, lin_dval_t v);
int lin_dval_eq(lin_store_t* st, lin_dval_t a, lin_dval_t b);
int lin_dval_cmp(lin_store_t* st, lin_dval_t a, lin_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
