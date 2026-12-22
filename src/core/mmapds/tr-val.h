#ifndef TR_VAL_H
#define TR_VAL_H

#include "tr-store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_VAL_UNDEF = 0,
    TR_VAL_NULL = 1,
    TR_VAL_BOOL = 2,
    TR_VAL_I64 = 3,
    TR_VAL_F64 = 4,
    TR_VAL_STR_INLINE = 5,
    TR_VAL_STR_REF = 6,
    TR_VAL_BYTES_REF = 7,
    TR_VAL_BLOB_REF = 8
} tr_val_tag_t;

// Blob reference flags in meta byte: bit 0 = multi-chunk chain
#define TR_VAL_META_CHUNKED (1u << 0)
#define TR_VAL_INLINE_MAX 14u

// Compact 16-byte value slot (zero padding UB, 14-byte Small String Optimization)
typedef struct {
    uint64_t lo;
    uint64_t hi;
} tr_dval_t;

_Static_assert(sizeof(tr_dval_t) == 16, "tr_dval_t must be 16 bytes");

static inline uint8_t tr_dval_tag(tr_dval_t v)
{
    return (uint8_t)(v.lo & 0xFFu);
}

static inline uint8_t tr_dval_meta(tr_dval_t v)
{
    return (uint8_t)((v.lo >> 8) & 0xFFu);
}

static inline tr_dval_t tr_dval_undef(void)
{
    tr_dval_t v = { (uint64_t)TR_VAL_UNDEF, 0u };
    return v;
}

static inline tr_dval_t tr_dval_null(void)
{
    tr_dval_t v = { (uint64_t)TR_VAL_NULL, 0u };
    return v;
}

static inline tr_dval_t tr_dval_bool(int b)
{
    tr_dval_t v = { (uint64_t)TR_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u };
    return v;
}

static inline tr_dval_t tr_dval_i64(int64_t x)
{
    tr_dval_t v = { (uint64_t)TR_VAL_I64, (uint64_t)x };
    return v;
}

static inline tr_dval_t tr_dval_f64(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    tr_dval_t v = { (uint64_t)TR_VAL_F64, bits };
    return v;
}

static inline int tr_dval_as_bool(tr_dval_t v)
{
    return tr_dval_meta(v) != 0u;
}

static inline int64_t tr_dval_as_i64(tr_dval_t v)
{
    return (int64_t)v.hi;
}

static inline double tr_dval_as_f64(tr_dval_t v)
{
    double d;
    memcpy(&d, &v.hi, 8);
    return d;
}

static inline int tr_dval_is_ref(tr_dval_t v)
{
    uint8_t t = tr_dval_tag(v);
    return t == TR_VAL_STR_REF || t == TR_VAL_BYTES_REF || t == TR_VAL_BLOB_REF;
}

static inline uint32_t tr_dval_ref_part(tr_dval_t v)
{
    return (uint32_t)(v.lo >> 32);
}

static inline uint32_t tr_dval_ref_off(tr_dval_t v)
{
    return (uint32_t)(v.hi & 0xFFFFFFFFu);
}

static inline uint32_t tr_dval_ref_len(tr_dval_t v)
{
    return (uint32_t)(v.hi >> 32);
}

static inline tr_dval_t tr_dval_make_inline_str(const char* s, size_t len)
{
    tr_dval_t v = { 0u, 0u };
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (len > TR_VAL_INLINE_MAX)
        len = TR_VAL_INLINE_MAX;
    raw[0] = (uint8_t)TR_VAL_STR_INLINE;
    raw[1] = (uint8_t)len;
    if (len > 0u)
        tr_copy_small_le16(raw + 2, s, len);
    memcpy(&v, raw, 16u);
    return v;
}

static inline size_t tr_dval_inline_str_bytes(tr_dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > TR_VAL_INLINE_MAX)
        len = TR_VAL_INLINE_MAX;
    memcpy(out, raw + 2, TR_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

// Allocate a string, raw bytes, or structured blob in the store's blob partition pool
int tr_dval_make_str(tr_store_t* st, uint32_t* active_blob_part, const char* s, size_t len, tr_dval_t* out);
int tr_dval_make_bytes(tr_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, tr_dval_t* out);
int tr_dval_make_blob(tr_store_t* st, uint32_t* active_blob_part, const uint8_t* data, size_t len, tr_dval_t* out);

// Free any out-of-line blob storage referenced by v (O(1) segregated recycling)
void tr_dval_release(tr_store_t* st, tr_dval_t v);

// Deep-clone any out-of-line blob referenced by v so split ranges own independent storage
int tr_dval_clone(tr_store_t* st, uint32_t* active_blob_part, tr_dval_t v, tr_dval_t* out);

// Read referenced payload into caller-allocated buffer (caller frees *out_buf if *out_owned != 0)
int tr_dval_read_payload(tr_store_t* st, tr_dval_t v, uint8_t** out_buf, size_t* out_len);

// Zero-malloc RO pin for non-chunked tr_dval_t refs (returns TR_OK + pointer + pid to pass to tr_dval_unpin_ro)
int tr_dval_pin_ro(tr_store_t* st, tr_dval_t v, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
static inline void tr_dval_unpin_ro(tr_store_t* st, uint32_t pid)
{
    tr_part_release_ro(st, pid);
}

// Pure-C worker-thread-safe hash, equality, and total ordering over tr_dval_t
uint64_t tr_dval_hash(tr_store_t* st, tr_dval_t v);
int tr_dval_eq(tr_store_t* st, tr_dval_t a, tr_dval_t b);
int tr_dval_cmp(tr_store_t* st, tr_dval_t a, tr_dval_t b);

#ifdef __cplusplus
}
#endif

#endif
