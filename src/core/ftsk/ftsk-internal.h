#ifndef FTSK_INTERNAL_H
#define FTSK_INTERNAL_H

#include "../dyn-ftsk.h"
#include "../dyn-hash.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FTSK_SEG_MAGIC "DYNAFTS1"
#define FTSK_IDX_MAGIC "DYNAFTI1"
#define FTSK_SEG_HDR 48u
#define FTSK_IDX_HDR 32u
#define FTSK_FIELD_REC 40u
#define FTSK_BLK_HDR 16u
#define FTSK_VERSION 1u
#define FTSK_EPS 1e-12

typedef struct {
    char* name;
    size_t name_len;
    double weight;
    uint64_t total_len;
    uint64_t live_len;
    uint32_t fst_off;
    uint32_t fst_len;
    uint32_t post_off;
    uint32_t post_len;
    fstk_t fst;
} ftsk_seg_field_t;

struct ftsk_seg {
    /* owned: image bytes and live_bits copy, freed by ftsk_seg_free */
    uint8_t* image;
    size_t image_len;
    uint32_t n_fields;
    uint32_t n_docs;
    uint32_t live_docs;
    uint32_t doc_id_off_pos;
    uint32_t doc_id_blob_pos;
    uint32_t doc_id_blob_len;
    uint32_t field_lens_pos;
    uint32_t live_bits_pos;
    uint32_t live_bits_len;
    uint8_t* live_bits;
    ftsk_seg_field_t* fields;
    /* open-addressing hash table mapping external doc id -> local doc_id + 1 */
    uint32_t* id_ht;
    uint32_t id_ht_mask;
};

typedef struct {
    char* id;
    size_t id_len;
    char** texts;
    size_t* text_lens;
} ftsk_pending_doc_t;

typedef struct {
    char* name;
    size_t name_len;
    double weight;
} ftsk_schema_field_t;

struct ftsk_index {
    ftsk_schema_field_t* fields;
    uint32_t n_fields;
    double k1;
    double b;
    ftsk_seg_t** segs;
    uint32_t n_segs;
    uint32_t seg_cap;
    ftsk_pending_doc_t* pending;
    uint32_t n_pending;
    uint32_t pending_cap;
};

static inline uint32_t ftsk_rd32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t ftsk_rd64(const uint8_t* p)
{
    return (uint64_t)ftsk_rd32(p) | ((uint64_t)ftsk_rd32(p + 4) << 32);
}

static inline void ftsk_wr32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void ftsk_wr64(uint8_t* p, uint64_t v)
{
    ftsk_wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    ftsk_wr32(p + 4, (uint32_t)(v >> 32));
}

static inline double ftsk_u64_to_f64(uint64_t u)
{
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static inline uint64_t ftsk_f64_to_u64(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static inline uint32_t ftsk_seg_field_len(const ftsk_seg_t* seg, uint32_t f, uint32_t d)
{
    size_t idx = (size_t)f * (size_t)seg->n_docs + (size_t)d;
    return ftsk_rd32(seg->image + seg->field_lens_pos + idx * 4u);
}

static inline int ftsk_seg_is_live(const ftsk_seg_t* seg, uint32_t d)
{
    return (seg->live_bits[d >> 3] >> (d & 7u)) & 1u;
}

static inline const char* ftsk_seg_doc_id(const ftsk_seg_t* seg, uint32_t d, size_t* out_len)
{
    uint32_t a = ftsk_rd32(seg->image + seg->doc_id_off_pos + (size_t)d * 4u);
    uint32_t b = ftsk_rd32(seg->image + seg->doc_id_off_pos + ((size_t)d + 1u) * 4u);
    *out_len = (size_t)(b - a);
    return (const char*)(seg->image + seg->doc_id_blob_pos + a);
}

static inline int ftsk_varint_dec(const uint8_t* p, size_t len, size_t* pos, uint32_t* out)
{
    uint32_t v = 0;
    unsigned shift = 0;
    while (*pos < len) {
        uint8_t byte = p[(*pos)++];
        if (shift == 28u && (byte & 0xF0u))
            return -1;
        v |= (uint32_t)(byte & 0x7Fu) << shift;
        if (!(byte & 0x80u)) {
            *out = v;
            return 0;
        }
        shift += 7u;
        if (shift >= 35u)
            return -1;
    }
    return -1;
}

static inline size_t ftsk_varint_enc(uint32_t v, uint8_t out[5])
{
    size_t n = 0;
    while (v >= 0x80u) {
        out[n++] = (uint8_t)((v & 0x7Fu) | 0x80u);
        v >>= 7u;
    }
    out[n++] = (uint8_t)v;
    return n;
}

uint32_t ftsk_seg_crc32c(const uint8_t* image, size_t len);
int ftsk_seg_find_doc(const ftsk_seg_t* seg, const char* id, size_t id_len, uint32_t* out_doc);
int ftsk_seg_delete_doc(ftsk_seg_t* seg, uint32_t doc_id);
int ftsk_seg_decode_block(const uint8_t* data, size_t data_len, uint32_t count,
    uint32_t base_doc, uint32_t docs_out[FTSK_BLOCK_DOCS], uint32_t tfs_out[FTSK_BLOCK_DOCS]);
int ftsk_seg_merge_build(ftsk_seg_t* const* segs, uint32_t n_segs,
    const ftsk_schema_field_t* fields, uint32_t n_fields,
    uint8_t** out_image, size_t* out_len);

#endif
