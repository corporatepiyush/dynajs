#ifndef DDID_VAL_H
#define DDID_VAL_H

#include "dd-id-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DDID_VAL_UNDEF = 0,
    DDID_VAL_NULL = 1,
    DDID_VAL_BOOL = 2,
    DDID_VAL_I64 = 3,
    DDID_VAL_F64 = 4,
    DDID_VAL_STR_INLINE = 5,
    DDID_VAL_STR_REF = 6,
    DDID_VAL_BYTES_REF = 7,
    DDID_VAL_BLOB_REF = 8
} ddid_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define DDID_VAL_META_CHUNKED (1u << 0)
#define DDID_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} ddid_dval_t;

_Static_assert(sizeof(ddid_dval_t) == 16, "ddid_dval_t must be 16 bytes");

static inline uint8_t ddid_dval_tag(ddid_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t ddid_dval_meta(ddid_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline ddid_dval_t ddid_dval_undef(void)
{
    ddid_dval_t v = { (uint64_t)DDID_VAL_UNDEF, 0u };
    return v;
}

static inline ddid_dval_t ddid_dval_null(void)
{
    ddid_dval_t v = { (uint64_t)DDID_VAL_NULL, 0u };
    return v;
}

static inline ddid_dval_t ddid_dval_bool(int b)
{
    ddid_dval_t v = { (uint64_t)DDID_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline ddid_dval_t ddid_dval_i64(int64_t x)
{
    ddid_dval_t v = { (uint64_t)DDID_VAL_I64, (uint64_t)x };
    return v;
}

static inline ddid_dval_t ddid_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    ddid_dval_t v = { (uint64_t)DDID_VAL_F64, bits };
    return v;
}

static inline int ddid_dval_as_bool(ddid_dval_t v)
{
    return ddid_dval_meta(v) != 0u;
}

static inline int64_t ddid_dval_as_i64(ddid_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double ddid_dval_as_f64(ddid_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int ddid_dval_is_ref(ddid_dval_t v)
{
    uint8_t t = ddid_dval_tag(v);
    return t == DDID_VAL_STR_REF || t == DDID_VAL_BYTES_REF || t == DDID_VAL_BLOB_REF;
}

static inline uint32_t ddid_dval_ref_part(ddid_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t ddid_dval_ref_off(ddid_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t ddid_dval_ref_len(ddid_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline ddid_dval_t ddid_dval_make_inline_str(const char* s, size_t len)
{
    ddid_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > DDID_VAL_INLINE_MAX)
        len = DDID_VAL_INLINE_MAX;
    raw[0] = (uint8_t)DDID_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        ddid_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t ddid_dval_inline_str_bytes(ddid_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > DDID_VAL_INLINE_MAX)
        len = DDID_VAL_INLINE_MAX;
    memcpy(out, raw + 2, DDID_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int ddid_dval_make_str(ddid_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, ddid_dval_t* out);
int ddid_dval_make_bytes(ddid_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, ddid_dval_t* out);
int ddid_dval_make_blob(ddid_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, ddid_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void ddid_dval_release(ddid_store_t* st, ddid_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int ddid_dval_clone(ddid_store_t* st, uint32_t* active_blob_part, ddid_dval_t v, ddid_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int ddid_dval_read_payload(ddid_store_t* st, ddid_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked ddid_dval_t refs (returns DDID_OK + pointer + pid to pass to ddid_dval_unpin_ro)
int ddid_dval_pin_ro(ddid_store_t* st, ddid_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void ddid_dval_unpin_ro(ddid_store_t* st, uint32_t pid)
{
    ddid_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over ddid_dval_t
uint64_t ddid_dval_hash(ddid_store_t* st, ddid_dval_t v);
int ddid_dval_eq(ddid_store_t* st, ddid_dval_t a, ddid_dval_t b);
int ddid_dval_cmp(ddid_store_t* st, ddid_dval_t a, ddid_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
