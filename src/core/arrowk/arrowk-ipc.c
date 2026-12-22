#include "arrowk-internal.h"
#include "../dyn-compress.h"
#include <stdlib.h>

#if defined(CONFIG_ZSTD)
#include <zstd.h>
#endif

#define ARROWK_META_V5 4
#define ARROWK_ENDIAN_LITTLE 0

#define ARROWK_FB_TYPE_NULL 1u
#define ARROWK_FB_TYPE_INT 2u
#define ARROWK_FB_TYPE_FLOAT 3u
#define ARROWK_FB_TYPE_BINARY 4u
#define ARROWK_FB_TYPE_UTF8 5u
#define ARROWK_FB_TYPE_BOOL 6u
#define ARROWK_FB_TYPE_DATE 8u
#define ARROWK_FB_TYPE_TIMESTAMP 10u
#define ARROWK_FB_TYPE_LARGE_BINARY 19u
#define ARROWK_FB_TYPE_LARGE_UTF8 20u

#define ARROWK_FB_HDR_SCHEMA 1u
#define ARROWK_FB_HDR_DICTIONARY 2u
#define ARROWK_FB_HDR_RECORD_BATCH 3u

#define ARROWK_FB_COMP_LZ4_FRAME 0
#define ARROWK_FB_COMP_ZSTD 1

#define ARROWK_IPC_CONT 0xffffffffu

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} arrowk_obuf_t;

typedef struct {
    int64_t offset;
    int32_t meta_len;
    int32_t pad;
    int64_t body_len;
} arrowk_ipc_block_t;

static void obuf_free(arrowk_obuf_t* o)
{
    free(o->p);
    o->p = NULL;
    o->len = 0u;
    o->cap = 0u;
}

static arrowk_err_t obuf_reserve(arrowk_obuf_t* o, size_t extra)
{
    size_t need;
    size_t nc;
    uint8_t* np;

    if (extra > SIZE_MAX - o->len)
        return ARROWK_ERR_OVERFLOW;
    need = o->len + extra;
    if (need <= o->cap)
        return ARROWK_OK;
    nc = o->cap ? o->cap : 256u;
    while (nc < need) {
        if (nc > SIZE_MAX / 2u) {
            nc = need;
            break;
        }
        nc *= 2u;
    }
    np = (uint8_t*)realloc(o->p, nc);
    if (!np)
        return ARROWK_ERR_NOMEM;
    o->p = np;
    o->cap = nc;
    return ARROWK_OK;
}

static arrowk_err_t obuf_put(arrowk_obuf_t* o, const void* src, size_t n)
{
    arrowk_err_t err;

    if (n == 0u)
        return ARROWK_OK;
    err = obuf_reserve(o, n);
    if (err != ARROWK_OK)
        return err;
    memcpy(o->p + o->len, src, n);
    o->len += n;
    return ARROWK_OK;
}

static arrowk_err_t obuf_put_u32(arrowk_obuf_t* o, uint32_t v)
{
    uint8_t tmp[4];

    arrowk_wr32(tmp, v);
    return obuf_put(o, tmp, 4u);
}

static arrowk_err_t obuf_put_i32(arrowk_obuf_t* o, int32_t v)
{
    uint8_t tmp[4];

    arrowk_wri32(tmp, v);
    return obuf_put(o, tmp, 4u);
}

static arrowk_err_t obuf_put_i64(arrowk_obuf_t* o, int64_t v)
{
    uint8_t tmp[8];

    arrowk_wri64(tmp, v);
    return obuf_put(o, tmp, 8u);
}

static arrowk_err_t obuf_pad8(arrowk_obuf_t* o)
{
    static const uint8_t zeros[8] = { 0 };
    size_t rem = o->len & 7u;

    if (rem == 0u)
        return ARROWK_OK;
    return obuf_put(o, zeros, 8u - rem);
}

static arrowk_err_t fb_build_type(arrowk_fb_builder_t* b, const arrowk_field_t* f,
    uint8_t* out_tag, uint32_t* out_off)
{
    arrowk_err_t err;
    uint32_t tz_off = 0u;

    switch (f->type) {
    case ARROWK_NULL:
        *out_tag = ARROWK_FB_TYPE_NULL;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_BOOL:
        *out_tag = ARROWK_FB_TYPE_BOOL;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_UTF8:
        *out_tag = ARROWK_FB_TYPE_UTF8;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_LARGE_UTF8:
        *out_tag = ARROWK_FB_TYPE_LARGE_UTF8;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_BINARY:
        *out_tag = ARROWK_FB_TYPE_BINARY;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_LARGE_BINARY:
        *out_tag = ARROWK_FB_TYPE_LARGE_BINARY;
        err = arrowk_fb_start_table(b, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    case ARROWK_INT8:
    case ARROWK_INT16:
    case ARROWK_INT32:
    case ARROWK_INT64:
    case ARROWK_UINT8:
    case ARROWK_UINT16:
    case ARROWK_UINT32:
    case ARROWK_UINT64: {
        int32_t bw = (int32_t)(arrowk_type_fixed_size(f->type) * 8u);
        uint8_t is_signed = (f->type == ARROWK_INT8 || f->type == ARROWK_INT16 ||
            f->type == ARROWK_INT32 || f->type == ARROWK_INT64) ? 1u : 0u;
        *out_tag = ARROWK_FB_TYPE_INT;
        err = arrowk_fb_start_table(b, 2u);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_i32(b, 0u, bw, 0);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_u8(b, 1u, is_signed, 0u);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    }
    case ARROWK_FLOAT32:
    case ARROWK_FLOAT64: {
        int16_t prec = (f->type == ARROWK_FLOAT32) ? 1 : 2;
        *out_tag = ARROWK_FB_TYPE_FLOAT;
        err = arrowk_fb_start_table(b, 1u);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_i16(b, 0u, prec, 0);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    }
    case ARROWK_DATE32:
    case ARROWK_DATE64: {
        int16_t unit = (f->type == ARROWK_DATE32) ? 0 : 1;
        *out_tag = ARROWK_FB_TYPE_DATE;
        err = arrowk_fb_start_table(b, 1u);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_i16(b, 0u, unit, 1);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    }
    case ARROWK_TIMESTAMP:
        *out_tag = ARROWK_FB_TYPE_TIMESTAMP;
        if (f->timezone) {
            err = arrowk_fb_create_string(b, f->timezone, strlen(f->timezone), &tz_off);
            if (err != ARROWK_OK)
                return err;
        }
        err = arrowk_fb_start_table(b, 2u);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_i16(b, 0u, (int16_t)f->unit, 0);
        if (err != ARROWK_OK)
            return err;
        err = arrowk_fb_add_uoffset(b, 1u, tz_off);
        if (err != ARROWK_OK)
            return err;
        return arrowk_fb_end_table(b, out_off);
    default:
        return ARROWK_ERR_UNSUP;
    }
}

static arrowk_err_t fb_build_schema(arrowk_fb_builder_t* b, const arrowk_schema_t* s, uint32_t* out_off)
{
    uint32_t* field_offs = NULL;
    uint32_t fields_vec = 0u;
    arrowk_err_t err = ARROWK_OK;
    uint32_t i;

    if (s->nfields > 0u) {
        field_offs = (uint32_t*)malloc((size_t)s->nfields * sizeof(uint32_t));
        if (!field_offs)
            return ARROWK_ERR_NOMEM;
        for (i = 0u; i < s->nfields; i++) {
            const arrowk_field_t* f = &s->fields[i];
            uint8_t ttag = 0u;
            uint32_t toff = 0u;
            uint32_t noff = 0u;
            err = fb_build_type(b, f, &ttag, &toff);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_create_string(b, f->name, strlen(f->name), &noff);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_start_table(b, 7u);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_add_uoffset(b, 0u, noff);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_add_u8(b, 1u, f->nullable ? 1u : 0u, 0u);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_add_u8(b, 2u, ttag, 0u);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_add_uoffset(b, 3u, toff);
            if (err != ARROWK_OK)
                goto done;
            err = arrowk_fb_end_table(b, &field_offs[i]);
            if (err != ARROWK_OK)
                goto done;
        }
    }
    err = arrowk_fb_create_uoffset_vec(b, field_offs, s->nfields, &fields_vec);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_start_table(b, 4u);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_i16(b, 0u, ARROWK_ENDIAN_LITTLE, 0);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_uoffset(b, 1u, fields_vec);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_end_table(b, out_off);
done:
    free(field_offs);
    return err;
}

static arrowk_err_t fb_build_message(arrowk_fb_builder_t* b, uint8_t hdr_type,
    uint32_t hdr_off, int64_t body_len)
{
    arrowk_err_t err;
    uint32_t msg_off = 0u;

    err = arrowk_fb_start_table(b, 5u);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_add_i16(b, 0u, ARROWK_META_V5, 0);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_add_u8(b, 1u, hdr_type, 0u);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_add_uoffset(b, 2u, hdr_off);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_add_i64(b, 3u, body_len, 0);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_end_table(b, &msg_off);
    if (err != ARROWK_OK)
        return err;
    return arrowk_fb_finish(b, msg_off);
}

static arrowk_err_t write_encap_msg(arrowk_obuf_t* out, const arrowk_fb_builder_t* fb,
    const uint8_t* body, size_t body_len, int32_t* out_meta_total)
{
    size_t fb_len = fb->cap - fb->head;
    size_t padded_fb = arrowk_align8(fb_len);
    arrowk_err_t err;

    if (padded_fb == 0u && fb_len > 0u)
        return ARROWK_ERR_OVERFLOW;
    if (padded_fb > (size_t)INT32_MAX - 8u)
        return ARROWK_ERR_OVERFLOW;
    err = obuf_put_u32(out, ARROWK_IPC_CONT);
    if (err != ARROWK_OK)
        return err;
    err = obuf_put_i32(out, (int32_t)padded_fb);
    if (err != ARROWK_OK)
        return err;
    err = obuf_put(out, fb->buf + fb->head, fb_len);
    if (err != ARROWK_OK)
        return err;
    err = obuf_pad8(out);
    if (err != ARROWK_OK)
        return err;
    if (out_meta_total)
        *out_meta_total = (int32_t)(8u + padded_fb);
    if (body_len > 0u) {
        err = obuf_put(out, body, body_len);
        if (err != ARROWK_OK)
            return err;
    }
    return ARROWK_OK;
}

static arrowk_err_t append_ipc_buffer(arrowk_obuf_t* body, const uint8_t* src, size_t len,
    arrowk_comp_t comp, int64_t* out_off, int64_t* out_len)
{
    size_t start = body->len;
    arrowk_err_t err;

    if (len == 0u) {
        *out_off = (int64_t)start;
        *out_len = 0;
        return ARROWK_OK;
    }
    if (comp == ARROWK_COMP_NONE) {
        err = obuf_put(body, src, len);
        if (err != ARROWK_OK)
            return err;
        err = obuf_pad8(body);
        if (err != ARROWK_OK)
            return err;
        *out_off = (int64_t)start;
        *out_len = (int64_t)len;
        return ARROWK_OK;
    }
    if (comp == ARROWK_COMP_LZ4_FRAME) {
        uint8_t* cbuf = NULL;
        size_t clen = 0u;
        if (dyn_lz4_frame_build(src, len, 1, 1, NULL, &cbuf, &clen) != 0) {
            free(cbuf);
            return ARROWK_ERR_COMPRESS;
        }
        if (clen < len) {
            err = obuf_put_i64(body, (int64_t)len);
            if (err == ARROWK_OK)
                err = obuf_put(body, cbuf, clen);
            *out_len = (int64_t)(8u + clen);
        } else {
            err = obuf_put_i64(body, -1);
            if (err == ARROWK_OK)
                err = obuf_put(body, src, len);
            *out_len = (int64_t)(8u + len);
        }
        free(cbuf);
        if (err != ARROWK_OK)
            return err;
        err = obuf_pad8(body);
        if (err != ARROWK_OK)
            return err;
        *out_off = (int64_t)start;
        return ARROWK_OK;
    }
    if (comp == ARROWK_COMP_ZSTD) {
#if defined(CONFIG_ZSTD)
        size_t bound = ZSTD_compressBound(len);
        uint8_t* cbuf = (uint8_t*)malloc(bound);
        size_t clen;
        if (!cbuf)
            return ARROWK_ERR_NOMEM;
        clen = ZSTD_compress(cbuf, bound, src, len, 1);
        if (ZSTD_isError(clen)) {
            free(cbuf);
            return ARROWK_ERR_COMPRESS;
        }
        if (clen < len) {
            err = obuf_put_i64(body, (int64_t)len);
            if (err == ARROWK_OK)
                err = obuf_put(body, cbuf, clen);
            *out_len = (int64_t)(8u + clen);
        } else {
            err = obuf_put_i64(body, -1);
            if (err == ARROWK_OK)
                err = obuf_put(body, src, len);
            *out_len = (int64_t)(8u + len);
        }
        free(cbuf);
        if (err != ARROWK_OK)
            return err;
        err = obuf_pad8(body);
        if (err != ARROWK_OK)
            return err;
        *out_off = (int64_t)start;
        return ARROWK_OK;
#else
        return ARROWK_ERR_UNSUP;
#endif
    }
    return ARROWK_ERR_UNSUP;
}

static size_t count_batch_buffers(const arrowk_schema_t* s)
{
    size_t total = 0u;
    uint32_t i;

    for (i = 0u; i < s->nfields; i++) {
        arrowk_type_t t = s->fields[i].type;
        if (t == ARROWK_NULL)
            continue;
        total += arrowk_type_is_varlen(t) ? 3u : 2u;
    }
    return total;
}

static arrowk_err_t write_record_batch_msg(arrowk_obuf_t* out, const arrowk_batch_t* batch,
    arrowk_comp_t comp, arrowk_ipc_block_t* out_blk)
{
    static const uint8_t zero8[8] = { 0 };
    arrowk_obuf_t body = { NULL, 0u, 0u };
    arrowk_fb_builder_t fb;
    uint8_t* nodes = NULL;
    uint8_t* bufs = NULL;
    size_t nbufs_cap;
    size_t bidx = 0u;
    uint32_t nodes_off = 0u;
    uint32_t bufs_off = 0u;
    uint32_t comp_off = 0u;
    uint32_t rb_off = 0u;
    int32_t meta_total = 0;
    size_t msg_start = out->len;
    arrowk_err_t err = ARROWK_OK;
    uint32_t i;

    arrowk_fb_init(&fb);
    nbufs_cap = count_batch_buffers(&batch->schema);
    if (batch->schema.nfields > 0u) {
        nodes = (uint8_t*)calloc((size_t)batch->schema.nfields, 16u);
        if (!nodes) {
            err = ARROWK_ERR_NOMEM;
            goto done;
        }
    }
    if (nbufs_cap > 0u) {
        bufs = (uint8_t*)calloc(nbufs_cap, 16u);
        if (!bufs) {
            err = ARROWK_ERR_NOMEM;
            goto done;
        }
    }
    for (i = 0u; i < batch->schema.nfields; i++) {
        const arrowk_array_t* col = &batch->cols[i];
        int64_t boff = 0;
        int64_t blen = 0;
        size_t vbytes;

        if (col->len != batch->nrows || col->type != batch->schema.fields[i].type) {
            err = ARROWK_ERR_INVAL;
            goto done;
        }
        arrowk_wri64(nodes + (size_t)i * 16u, (int64_t)col->len);
        arrowk_wri64(nodes + (size_t)i * 16u + 8u, (int64_t)col->null_count);
        if (col->type == ARROWK_NULL)
            continue;
        vbytes = (col->validity && col->null_count > 0u) ? arrowk_bitmap_bytes(col->len) : 0u;
        if (vbytes > col->validity_bytes) {
            err = ARROWK_ERR_INVAL;
            goto done;
        }
        err = append_ipc_buffer(&body, vbytes ? col->validity : NULL, vbytes, comp, &boff, &blen);
        if (err != ARROWK_OK)
            goto done;
        arrowk_wri64(bufs + bidx * 16u, boff);
        arrowk_wri64(bufs + bidx * 16u + 8u, blen);
        bidx++;
        if (arrowk_type_is_varlen(col->type)) {
            int large = arrowk_type_is_large_varlen(col->type);
            size_t osz = large ? 8u : 4u;
            size_t off_need;
            const uint8_t* off_ptr;
            size_t val_need = 0u;

            if (col->len > (uint64_t)(SIZE_MAX / osz - 1u)) {
                err = ARROWK_ERR_OVERFLOW;
                goto done;
            }
            off_need = (size_t)(col->len + 1u) * osz;
            if (col->offsets && col->offsets_bytes >= off_need) {
                off_ptr = col->offsets;
                if (large) {
                    int64_t last = arrowk_rdi64(col->offsets + (size_t)col->len * 8u);
                    if (last < 0 || (uint64_t)last > (uint64_t)col->values_bytes) {
                        err = ARROWK_ERR_INVAL;
                        goto done;
                    }
                    val_need = (size_t)last;
                } else {
                    int32_t last = arrowk_rdi32(col->offsets + (size_t)col->len * 4u);
                    if (last < 0 || (size_t)last > col->values_bytes) {
                        err = ARROWK_ERR_INVAL;
                        goto done;
                    }
                    val_need = (size_t)last;
                }
            } else if (col->len == 0u) {
                off_ptr = zero8;
                val_need = 0u;
            } else {
                err = ARROWK_ERR_INVAL;
                goto done;
            }
            err = append_ipc_buffer(&body, off_ptr, off_need, comp, &boff, &blen);
            if (err != ARROWK_OK)
                goto done;
            arrowk_wri64(bufs + bidx * 16u, boff);
            arrowk_wri64(bufs + bidx * 16u + 8u, blen);
            bidx++;
            err = append_ipc_buffer(&body, val_need ? col->values : NULL, val_need, comp, &boff, &blen);
            if (err != ARROWK_OK)
                goto done;
            arrowk_wri64(bufs + bidx * 16u, boff);
            arrowk_wri64(bufs + bidx * 16u + 8u, blen);
            bidx++;
        } else {
            size_t need;
            if (col->type == ARROWK_BOOL) {
                need = arrowk_bitmap_bytes(col->len);
            } else {
                size_t esz = arrowk_type_fixed_size(col->type);
                if (esz == 0u || col->len > (uint64_t)(SIZE_MAX / esz)) {
                    err = ARROWK_ERR_OVERFLOW;
                    goto done;
                }
                need = (size_t)col->len * esz;
            }
            if (need > col->values_bytes || (need > 0u && !col->values)) {
                err = ARROWK_ERR_INVAL;
                goto done;
            }
            err = append_ipc_buffer(&body, need ? col->values : NULL, need, comp, &boff, &blen);
            if (err != ARROWK_OK)
                goto done;
            arrowk_wri64(bufs + bidx * 16u, boff);
            arrowk_wri64(bufs + bidx * 16u + 8u, blen);
            bidx++;
        }
    }
    if (comp != ARROWK_COMP_NONE) {
        int8_t codec = (comp == ARROWK_COMP_LZ4_FRAME) ? ARROWK_FB_COMP_LZ4_FRAME : ARROWK_FB_COMP_ZSTD;
        err = arrowk_fb_start_table(&fb, 2u);
        if (err != ARROWK_OK)
            goto done;
        err = arrowk_fb_add_i8(&fb, 0u, codec, 0);
        if (err != ARROWK_OK)
            goto done;
        err = arrowk_fb_add_i8(&fb, 1u, 0, 0);
        if (err != ARROWK_OK)
            goto done;
        err = arrowk_fb_end_table(&fb, &comp_off);
        if (err != ARROWK_OK)
            goto done;
    }
    err = arrowk_fb_create_struct_vec(&fb, bufs, (uint32_t)bidx, 16u, 8u, &bufs_off);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_create_struct_vec(&fb, nodes, batch->schema.nfields, 16u, 8u, &nodes_off);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_start_table(&fb, 5u);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_i64(&fb, 0u, (int64_t)batch->nrows, 0);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_uoffset(&fb, 1u, nodes_off);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_uoffset(&fb, 2u, bufs_off);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_add_uoffset(&fb, 3u, comp_off);
    if (err != ARROWK_OK)
        goto done;
    err = arrowk_fb_end_table(&fb, &rb_off);
    if (err != ARROWK_OK)
        goto done;
    err = fb_build_message(&fb, ARROWK_FB_HDR_RECORD_BATCH, rb_off, (int64_t)body.len);
    if (err != ARROWK_OK)
        goto done;
    err = write_encap_msg(out, &fb, body.p, body.len, &meta_total);
    if (err != ARROWK_OK)
        goto done;
    if (out_blk) {
        out_blk->offset = (int64_t)msg_start;
        out_blk->meta_len = meta_total;
        out_blk->pad = 0;
        out_blk->body_len = (int64_t)body.len;
    }
done:
    free(nodes);
    free(bufs);
    obuf_free(&body);
    arrowk_fb_free(&fb);
    return err;
}

static arrowk_err_t write_schema_msg(arrowk_obuf_t* out, const arrowk_schema_t* schema)
{
    arrowk_fb_builder_t fb;
    uint32_t sch_off = 0u;
    arrowk_err_t err;

    arrowk_fb_init(&fb);
    err = fb_build_schema(&fb, schema, &sch_off);
    if (err == ARROWK_OK)
        err = fb_build_message(&fb, ARROWK_FB_HDR_SCHEMA, sch_off, 0);
    if (err == ARROWK_OK)
        err = write_encap_msg(out, &fb, NULL, 0u, NULL);
    arrowk_fb_free(&fb);
    return err;
}

arrowk_err_t arrowk_ipc_write_stream(const arrowk_table_t* tbl, arrowk_comp_t comp,
    uint8_t** out, size_t* out_len)
{
    arrowk_obuf_t ob = { NULL, 0u, 0u };
    arrowk_err_t err;
    uint32_t i;

    if (!tbl || !out || !out_len)
        return ARROWK_ERR_INVAL;
    *out = NULL;
    *out_len = 0u;
    if (comp != ARROWK_COMP_NONE && comp != ARROWK_COMP_LZ4_FRAME && comp != ARROWK_COMP_ZSTD)
        return ARROWK_ERR_UNSUP;
#if !defined(CONFIG_ZSTD)
    if (comp == ARROWK_COMP_ZSTD)
        return ARROWK_ERR_UNSUP;
#endif
    err = write_schema_msg(&ob, &tbl->schema);
    if (err != ARROWK_OK)
        goto fail;
    for (i = 0u; i < tbl->nbatches; i++) {
        err = write_record_batch_msg(&ob, &tbl->batches[i], comp, NULL);
        if (err != ARROWK_OK)
            goto fail;
    }
    err = obuf_put_u32(&ob, ARROWK_IPC_CONT);
    if (err != ARROWK_OK)
        goto fail;
    err = obuf_put_u32(&ob, 0u);
    if (err != ARROWK_OK)
        goto fail;
    *out = ob.p;
    *out_len = ob.len;
    return ARROWK_OK;
fail:
    obuf_free(&ob);
    return err;
}

arrowk_err_t arrowk_ipc_write_file(const arrowk_table_t* tbl, arrowk_comp_t comp,
    uint8_t** out, size_t* out_len)
{
    static const uint8_t hdr_magic[8] = { 'A', 'R', 'R', 'O', 'W', '1', 0, 0 };
    static const uint8_t trl_magic[6] = { 'A', 'R', 'R', 'O', 'W', '1' };
    arrowk_obuf_t ob = { NULL, 0u, 0u };
    arrowk_fb_builder_t ffb;
    uint8_t* blocks = NULL;
    uint32_t sch_off = 0u;
    uint32_t blks_off = 0u;
    uint32_t ftr_off = 0u;
    size_t ftr_len;
    arrowk_err_t err;
    uint32_t i;

    if (!tbl || !out || !out_len)
        return ARROWK_ERR_INVAL;
    *out = NULL;
    *out_len = 0u;
    if (comp != ARROWK_COMP_NONE && comp != ARROWK_COMP_LZ4_FRAME && comp != ARROWK_COMP_ZSTD)
        return ARROWK_ERR_UNSUP;
#if !defined(CONFIG_ZSTD)
    if (comp == ARROWK_COMP_ZSTD)
        return ARROWK_ERR_UNSUP;
#endif
    arrowk_fb_init(&ffb);
    err = obuf_put(&ob, hdr_magic, 8u);
    if (err != ARROWK_OK)
        goto fail;
    err = write_schema_msg(&ob, &tbl->schema);
    if (err != ARROWK_OK)
        goto fail;
    if (tbl->nbatches > 0u) {
        blocks = (uint8_t*)calloc((size_t)tbl->nbatches, 24u);
        if (!blocks) {
            err = ARROWK_ERR_NOMEM;
            goto fail;
        }
    }
    for (i = 0u; i < tbl->nbatches; i++) {
        arrowk_ipc_block_t blk;
        err = write_record_batch_msg(&ob, &tbl->batches[i], comp, &blk);
        if (err != ARROWK_OK)
            goto fail;
        arrowk_wri64(blocks + (size_t)i * 24u, blk.offset);
        arrowk_wri32(blocks + (size_t)i * 24u + 8u, blk.meta_len);
        arrowk_wri32(blocks + (size_t)i * 24u + 12u, 0);
        arrowk_wri64(blocks + (size_t)i * 24u + 16u, blk.body_len);
    }
    err = obuf_put_u32(&ob, ARROWK_IPC_CONT);
    if (err != ARROWK_OK)
        goto fail;
    err = obuf_put_u32(&ob, 0u);
    if (err != ARROWK_OK)
        goto fail;
    err = fb_build_schema(&ffb, &tbl->schema, &sch_off);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_create_struct_vec(&ffb, blocks, tbl->nbatches, 24u, 8u, &blks_off);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_start_table(&ffb, 5u);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_add_i16(&ffb, 0u, ARROWK_META_V5, 0);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_add_uoffset(&ffb, 1u, sch_off);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_add_uoffset(&ffb, 3u, blks_off);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_end_table(&ffb, &ftr_off);
    if (err != ARROWK_OK)
        goto fail;
    err = arrowk_fb_finish(&ffb, ftr_off);
    if (err != ARROWK_OK)
        goto fail;
    ftr_len = ffb.cap - ffb.head;
    if (ftr_len > (size_t)INT32_MAX) {
        err = ARROWK_ERR_OVERFLOW;
        goto fail;
    }
    err = obuf_put(&ob, ffb.buf + ffb.head, ftr_len);
    if (err != ARROWK_OK)
        goto fail;
    err = obuf_put_i32(&ob, (int32_t)ftr_len);
    if (err != ARROWK_OK)
        goto fail;
    err = obuf_put(&ob, trl_magic, 6u);
    if (err != ARROWK_OK)
        goto fail;
    free(blocks);
    arrowk_fb_free(&ffb);
    *out = ob.p;
    *out_len = ob.len;
    return ARROWK_OK;
fail:
    free(blocks);
    arrowk_fb_free(&ffb);
    obuf_free(&ob);
    return err;
}

static arrowk_err_t fb_read_schema(const arrowk_fb_table_t* sch_tbl, arrowk_schema_t* out)
{
    int16_t endian = 0;
    size_t vec_pos = 0u;
    uint32_t nfields = 0u;
    int has_fields = 0;
    arrowk_err_t err;
    uint32_t i;

    err = arrowk_fb_get_i16(sch_tbl, 0u, 0, &endian);
    if (err != ARROWK_OK)
        return err;
    if (endian != ARROWK_ENDIAN_LITTLE)
        return ARROWK_ERR_UNSUP;
    err = arrowk_fb_get_vector(sch_tbl, 1u, 4u, &vec_pos, &nfields, &has_fields);
    if (err != ARROWK_OK)
        return err;
    if (nfields > ARROWK_MAX_FIELDS)
        return ARROWK_ERR_LIMIT;
    arrowk_schema_init(out);
    for (i = 0u; i < nfields; i++) {
        arrowk_fb_table_t ft;
        arrowk_fb_table_t tt;
        const char* name_p = NULL;
        size_t name_len = 0u;
        int has_name = 0;
        uint8_t nullable = 0u;
        uint8_t type_tag = 0u;
        int has_type = 0;
        arrowk_type_t atype = ARROWK_NULL;
        arrowk_time_unit_t unit = ARROWK_UNIT_SECOND;
        char* name_buf = NULL;
        char* tz_buf = NULL;

        err = arrowk_fb_vec_table_at(sch_tbl->buf, sch_tbl->len, vec_pos, i, &ft);
        if (err != ARROWK_OK)
            goto fail;
        err = arrowk_fb_get_string(&ft, 0u, &name_p, &name_len, &has_name);
        if (err != ARROWK_OK)
            goto fail;
        err = arrowk_fb_get_u8(&ft, 1u, 0u, &nullable);
        if (err != ARROWK_OK)
            goto fail;
        err = arrowk_fb_get_u8(&ft, 2u, 0u, &type_tag);
        if (err != ARROWK_OK)
            goto fail;
        err = arrowk_fb_get_table(&ft, 3u, &tt, &has_type);
        if (err != ARROWK_OK)
            goto fail;
        if (!has_type) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        switch (type_tag) {
        case ARROWK_FB_TYPE_NULL:
            atype = ARROWK_NULL;
            break;
        case ARROWK_FB_TYPE_BOOL:
            atype = ARROWK_BOOL;
            break;
        case ARROWK_FB_TYPE_UTF8:
            atype = ARROWK_UTF8;
            break;
        case ARROWK_FB_TYPE_LARGE_UTF8:
            atype = ARROWK_LARGE_UTF8;
            break;
        case ARROWK_FB_TYPE_BINARY:
            atype = ARROWK_BINARY;
            break;
        case ARROWK_FB_TYPE_LARGE_BINARY:
            atype = ARROWK_LARGE_BINARY;
            break;
        case ARROWK_FB_TYPE_INT: {
            int32_t bw = 0;
            uint8_t is_signed = 0u;
            err = arrowk_fb_get_i32(&tt, 0u, 0, &bw);
            if (err == ARROWK_OK)
                err = arrowk_fb_get_u8(&tt, 1u, 0u, &is_signed);
            if (err != ARROWK_OK)
                goto fail;
            if (bw == 8)
                atype = is_signed ? ARROWK_INT8 : ARROWK_UINT8;
            else if (bw == 16)
                atype = is_signed ? ARROWK_INT16 : ARROWK_UINT16;
            else if (bw == 32)
                atype = is_signed ? ARROWK_INT32 : ARROWK_UINT32;
            else if (bw == 64)
                atype = is_signed ? ARROWK_INT64 : ARROWK_UINT64;
            else {
                err = ARROWK_ERR_UNSUP;
                goto fail;
            }
            break;
        }
        case ARROWK_FB_TYPE_FLOAT: {
            int16_t prec = 0;
            err = arrowk_fb_get_i16(&tt, 0u, 0, &prec);
            if (err != ARROWK_OK)
                goto fail;
            if (prec == 1)
                atype = ARROWK_FLOAT32;
            else if (prec == 2)
                atype = ARROWK_FLOAT64;
            else {
                err = ARROWK_ERR_UNSUP;
                goto fail;
            }
            break;
        }
        case ARROWK_FB_TYPE_DATE: {
            int16_t dunit = 1;
            err = arrowk_fb_get_i16(&tt, 0u, 1, &dunit);
            if (err != ARROWK_OK)
                goto fail;
            if (dunit == 0)
                atype = ARROWK_DATE32;
            else if (dunit == 1)
                atype = ARROWK_DATE64;
            else {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            break;
        }
        case ARROWK_FB_TYPE_TIMESTAMP: {
            int16_t tunit = 0;
            const char* tz_p = NULL;
            size_t tz_len = 0u;
            int has_tz = 0;
            err = arrowk_fb_get_i16(&tt, 0u, 0, &tunit);
            if (err == ARROWK_OK)
                err = arrowk_fb_get_string(&tt, 1u, &tz_p, &tz_len, &has_tz);
            if (err != ARROWK_OK)
                goto fail;
            if (tunit < 0 || tunit > 3) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            atype = ARROWK_TIMESTAMP;
            unit = (arrowk_time_unit_t)tunit;
            if (has_tz && tz_len > 0u) {
                if (memchr(tz_p, 0, tz_len)) {
                    err = ARROWK_ERR_PROTO;
                    goto fail;
                }
                tz_buf = (char*)malloc(tz_len + 1u);
                if (!tz_buf) {
                    err = ARROWK_ERR_NOMEM;
                    goto fail;
                }
                memcpy(tz_buf, tz_p, tz_len);
                tz_buf[tz_len] = '\0';
            }
            break;
        }
        default:
            err = ARROWK_ERR_UNSUP;
            goto fail;
        }
        if (has_name && name_len > 0u && memchr(name_p, 0, name_len)) {
            free(tz_buf);
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        name_buf = (char*)malloc(name_len + 1u);
        if (!name_buf) {
            free(tz_buf);
            err = ARROWK_ERR_NOMEM;
            goto fail;
        }
        if (name_len > 0u)
            memcpy(name_buf, name_p, name_len);
        name_buf[name_len] = '\0';
        err = arrowk_schema_add(out, name_buf, atype, nullable ? 1 : 0, unit, tz_buf);
        free(name_buf);
        free(tz_buf);
        if (err != ARROWK_OK)
            goto fail;
    }
    return ARROWK_OK;
fail:
    arrowk_schema_free(out);
    return err;
}

static arrowk_err_t decode_ipc_buffer(const uint8_t* body, size_t body_len,
    int64_t boff, int64_t blen, arrowk_comp_t comp, size_t* budget,
    uint8_t** out_p, size_t* out_len)
{
    const uint8_t* src;

    *out_p = NULL;
    *out_len = 0u;
    if (boff < 0 || blen < 0)
        return ARROWK_ERR_PROTO;
    if ((uint64_t)boff > (uint64_t)body_len || (uint64_t)blen > (uint64_t)body_len - (uint64_t)boff)
        return ARROWK_ERR_PROTO;
    if (blen == 0)
        return ARROWK_OK;
    src = body + (size_t)boff;
    if (comp == ARROWK_COMP_NONE) {
        uint8_t* dst;
        if ((uint64_t)blen > (uint64_t)*budget)
            return ARROWK_ERR_LIMIT;
        dst = (uint8_t*)malloc((size_t)blen);
        if (!dst)
            return ARROWK_ERR_NOMEM;
        memcpy(dst, src, (size_t)blen);
        *budget -= (size_t)blen;
        *out_p = dst;
        *out_len = (size_t)blen;
        return ARROWK_OK;
    }
    if (blen < 8)
        return ARROWK_ERR_PROTO;
    {
        int64_t ulen = arrowk_rdi64(src);
        size_t clen = (size_t)(blen - 8);
        if (ulen == -1) {
            uint8_t* dst;
            if (clen == 0u)
                return ARROWK_OK;
            if (clen > *budget)
                return ARROWK_ERR_LIMIT;
            dst = (uint8_t*)malloc(clen);
            if (!dst)
                return ARROWK_ERR_NOMEM;
            memcpy(dst, src + 8, clen);
            *budget -= clen;
            *out_p = dst;
            *out_len = clen;
            return ARROWK_OK;
        }
        if (ulen < 0)
            return ARROWK_ERR_PROTO;
        if ((uint64_t)ulen > (uint64_t)*budget)
            return ARROWK_ERR_LIMIT;
        if (comp == ARROWK_COMP_LZ4_FRAME) {
            dyn_outbuf_t o;
            int rc;
            memset(&o, 0, sizeof(o));
            o.limit = ulen == 0 ? 1u : (size_t)ulen;
            rc = dyn_lz4_frame_decode(src + 8, clen, &o);
            if (o.exceeded) {
                free(o.buf);
                return ARROWK_ERR_LIMIT;
            }
            if (rc != DYN_LZ4F_OK || o.len != (size_t)ulen) {
                free(o.buf);
                return ARROWK_ERR_COMPRESS;
            }
            if (ulen == 0) {
                free(o.buf);
                return ARROWK_OK;
            }
            *budget -= o.len;
            *out_p = o.buf;
            *out_len = o.len;
            return ARROWK_OK;
        }
        if (comp == ARROWK_COMP_ZSTD) {
#if defined(CONFIG_ZSTD)
            uint8_t* dst = NULL;
            size_t got;
            if (ulen == 0)
                return ARROWK_OK;
            dst = (uint8_t*)malloc((size_t)ulen);
            if (!dst)
                return ARROWK_ERR_NOMEM;
            got = ZSTD_decompress(dst, (size_t)ulen, src + 8, clen);
            if (ZSTD_isError(got) || got != (size_t)ulen) {
                free(dst);
                return ARROWK_ERR_COMPRESS;
            }
            *budget -= (size_t)ulen;
            *out_p = dst;
            *out_len = (size_t)ulen;
            return ARROWK_OK;
#else
            return ARROWK_ERR_UNSUP;
#endif
        }
    }
    return ARROWK_ERR_UNSUP;
}

static arrowk_err_t validate_varlen32(const uint8_t* offsets, size_t offsets_bytes,
    uint64_t nrows, size_t values_bytes)
{
    int32_t prev = 0;
    uint64_t i;

    if (nrows == 0u)
        return ARROWK_OK;
    if (!offsets || nrows > (uint64_t)(SIZE_MAX / 4u - 1u) ||
        offsets_bytes < (size_t)(nrows + 1u) * 4u)
        return ARROWK_ERR_PROTO;
    prev = arrowk_rdi32(offsets);
    if (prev < 0 || (size_t)prev > values_bytes)
        return ARROWK_ERR_PROTO;
    for (i = 1u; i <= nrows; i++) {
        int32_t cur = arrowk_rdi32(offsets + (size_t)i * 4u);
        if (cur < prev || (size_t)cur > values_bytes)
            return ARROWK_ERR_PROTO;
        prev = cur;
    }
    return ARROWK_OK;
}

static arrowk_err_t validate_varlen64(const uint8_t* offsets, size_t offsets_bytes,
    uint64_t nrows, size_t values_bytes)
{
    int64_t prev = 0;
    uint64_t i;

    if (nrows == 0u)
        return ARROWK_OK;
    if (!offsets || nrows > (uint64_t)(SIZE_MAX / 8u - 1u) ||
        offsets_bytes < (size_t)(nrows + 1u) * 8u)
        return ARROWK_ERR_PROTO;
    prev = arrowk_rdi64(offsets);
    if (prev < 0 || (uint64_t)prev > (uint64_t)values_bytes)
        return ARROWK_ERR_PROTO;
    for (i = 1u; i <= nrows; i++) {
        int64_t cur = arrowk_rdi64(offsets + (size_t)i * 8u);
        if (cur < prev || (uint64_t)cur > (uint64_t)values_bytes)
            return ARROWK_ERR_PROTO;
        prev = cur;
    }
    return ARROWK_OK;
}

static arrowk_err_t fb_read_record_batch(const arrowk_fb_table_t* rb_tbl,
    const arrowk_schema_t* schema, const uint8_t* body, size_t body_len,
    size_t* budget, arrowk_batch_t* out)
{
    int64_t nrows = 0;
    size_t nodes_pos = 0u;
    uint32_t nnodes = 0u;
    int has_nodes = 0;
    size_t bufs_pos = 0u;
    uint32_t nbufs = 0u;
    int has_bufs = 0;
    arrowk_fb_table_t comp_tbl;
    int has_comp = 0;
    arrowk_comp_t comp = ARROWK_COMP_NONE;
    uint32_t bidx = 0u;
    uint32_t i;
    arrowk_err_t err;

    err = arrowk_fb_get_i64(rb_tbl, 0u, 0, &nrows);
    if (err != ARROWK_OK)
        return err;
    if (nrows < 0)
        return ARROWK_ERR_PROTO;
    err = arrowk_fb_get_vector(rb_tbl, 1u, 16u, &nodes_pos, &nnodes, &has_nodes);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_get_vector(rb_tbl, 2u, 16u, &bufs_pos, &nbufs, &has_bufs);
    if (err != ARROWK_OK)
        return err;
    if (nnodes != schema->nfields)
        return ARROWK_ERR_PROTO;
    err = arrowk_fb_get_table(rb_tbl, 3u, &comp_tbl, &has_comp);
    if (err != ARROWK_OK)
        return err;
    if (has_comp) {
        int8_t codec = 0;
        int8_t method = 0;
        err = arrowk_fb_get_i8(&comp_tbl, 0u, 0, &codec);
        if (err == ARROWK_OK)
            err = arrowk_fb_get_i8(&comp_tbl, 1u, 0, &method);
        if (err != ARROWK_OK)
            return err;
        if (method != 0)
            return ARROWK_ERR_UNSUP;
        if (codec == ARROWK_FB_COMP_LZ4_FRAME)
            comp = ARROWK_COMP_LZ4_FRAME;
        else if (codec == ARROWK_FB_COMP_ZSTD)
            comp = ARROWK_COMP_ZSTD;
        else
            return ARROWK_ERR_UNSUP;
    }
    err = arrowk_batch_alloc(out, schema, (uint64_t)nrows);
    if (err != ARROWK_OK)
        return err;
    for (i = 0u; i < schema->nfields; i++) {
        arrowk_array_t* col = &out->cols[i];
        int64_t nlen = arrowk_rdi64(rb_tbl->buf + nodes_pos + (size_t)i * 16u);
        int64_t nnull = arrowk_rdi64(rb_tbl->buf + nodes_pos + (size_t)i * 16u + 8u);
        int64_t boff;
        int64_t blen;

        if (nlen != nrows || nnull < 0 || nnull > nrows) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        col->len = (uint64_t)nlen;
        col->null_count = (uint64_t)nnull;
        if (col->type == ARROWK_NULL)
            continue;
        if (bidx >= nbufs) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        boff = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u);
        blen = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u + 8u);
        bidx++;
        err = decode_ipc_buffer(body, body_len, boff, blen, comp, budget,
            &col->validity, &col->validity_bytes);
        if (err != ARROWK_OK)
            goto fail;
        if (col->validity) {
            if (col->validity_bytes < arrowk_bitmap_bytes(col->len)) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            col->null_count = arrowk_bitmap_count_nulls(col->validity, col->len);
        } else if (col->null_count > 0u) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        if (arrowk_type_is_varlen(col->type)) {
            if (bidx + 2u > nbufs) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            boff = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u);
            blen = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u + 8u);
            bidx++;
            err = decode_ipc_buffer(body, body_len, boff, blen, comp, budget,
                &col->offsets, &col->offsets_bytes);
            if (err != ARROWK_OK)
                goto fail;
            boff = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u);
            blen = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u + 8u);
            bidx++;
            err = decode_ipc_buffer(body, body_len, boff, blen, comp, budget,
                &col->values, &col->values_bytes);
            if (err != ARROWK_OK)
                goto fail;
            if (arrowk_type_is_large_varlen(col->type))
                err = validate_varlen64(col->offsets, col->offsets_bytes, col->len, col->values_bytes);
            else
                err = validate_varlen32(col->offsets, col->offsets_bytes, col->len, col->values_bytes);
            if (err != ARROWK_OK)
                goto fail;
        } else {
            size_t need;
            if (bidx >= nbufs) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            boff = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u);
            blen = arrowk_rdi64(rb_tbl->buf + bufs_pos + (size_t)bidx * 16u + 8u);
            bidx++;
            err = decode_ipc_buffer(body, body_len, boff, blen, comp, budget,
                &col->values, &col->values_bytes);
            if (err != ARROWK_OK)
                goto fail;
            if (col->type == ARROWK_BOOL) {
                need = arrowk_bitmap_bytes(col->len);
            } else {
                size_t esz = arrowk_type_fixed_size(col->type);
                if (esz == 0u || col->len > (uint64_t)(SIZE_MAX / esz)) {
                    err = ARROWK_ERR_OVERFLOW;
                    goto fail;
                }
                need = (size_t)col->len * esz;
            }
            if (col->values_bytes < need) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
        }
    }
    if (bidx != nbufs) {
        err = ARROWK_ERR_PROTO;
        goto fail;
    }
    return ARROWK_OK;
fail:
    arrowk_batch_free(out);
    return err;
}

static arrowk_err_t read_encap_msg(const uint8_t* data, size_t len, size_t* pos,
    const uint8_t** out_meta, size_t* out_meta_len,
    const uint8_t** out_body, size_t* out_body_len,
    uint8_t* out_hdr_type, arrowk_fb_table_t* out_hdr, int* is_eos)
{
    uint32_t w;
    int32_t mlen;
    arrowk_fb_table_t msg_tbl;
    int64_t body_len = 0;
    uint8_t htype = 0u;
    int has_hdr = 0;
    arrowk_err_t err;

    *is_eos = 0;
    if (*pos == len) {
        *is_eos = 1;
        return ARROWK_OK;
    }
    if (len - *pos < 4u)
        return ARROWK_ERR_PROTO;
    w = arrowk_rd32(data + *pos);
    *pos += 4u;
    if (w == ARROWK_IPC_CONT) {
        if (len - *pos < 4u)
            return ARROWK_ERR_PROTO;
        mlen = arrowk_rdi32(data + *pos);
        *pos += 4u;
    } else {
        mlen = (int32_t)w;
    }
    if (mlen == 0) {
        *is_eos = 1;
        return ARROWK_OK;
    }
    if (mlen < 0 || (size_t)mlen > len - *pos)
        return ARROWK_ERR_PROTO;
    *out_meta = data + *pos;
    *out_meta_len = (size_t)mlen;
    *pos += (size_t)mlen;
    err = arrowk_fb_root_table(*out_meta, *out_meta_len, &msg_tbl);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_get_u8(&msg_tbl, 1u, 0u, &htype);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_get_table(&msg_tbl, 2u, out_hdr, &has_hdr);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_get_i64(&msg_tbl, 3u, 0, &body_len);
    if (err != ARROWK_OK)
        return err;
    if (!has_hdr || body_len < 0 || (uint64_t)body_len > (uint64_t)(len - *pos))
        return ARROWK_ERR_PROTO;
    *out_body = data + *pos;
    *out_body_len = (size_t)body_len;
    *pos += (size_t)body_len;
    *out_hdr_type = htype;
    return ARROWK_OK;
}

arrowk_err_t arrowk_ipc_read_stream(const uint8_t* data, size_t len,
    size_t max_bytes, arrowk_table_t* out)
{
    size_t pos = 0u;
    size_t budget;
    int got_schema = 0;
    arrowk_err_t err = ARROWK_OK;

    if (!data || !out)
        return ARROWK_ERR_INVAL;
    budget = max_bytes ? max_bytes : ARROWK_DEFAULT_MAX_BYTES;
    arrowk_table_init(out);
    while (pos < len) {
        const uint8_t* meta = NULL;
        size_t meta_len = 0u;
        const uint8_t* body = NULL;
        size_t body_len = 0u;
        uint8_t htype = 0u;
        arrowk_fb_table_t hdr;
        int is_eos = 0;

        err = read_encap_msg(data, len, &pos, &meta, &meta_len, &body, &body_len,
            &htype, &hdr, &is_eos);
        if (err != ARROWK_OK)
            goto fail;
        if (is_eos)
            break;
        if (htype == ARROWK_FB_HDR_SCHEMA) {
            if (got_schema) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            err = fb_read_schema(&hdr, &out->schema);
            if (err != ARROWK_OK)
                goto fail;
            got_schema = 1;
        } else if (htype == ARROWK_FB_HDR_RECORD_BATCH) {
            arrowk_batch_t batch;
            if (!got_schema) {
                err = ARROWK_ERR_PROTO;
                goto fail;
            }
            err = fb_read_record_batch(&hdr, &out->schema, body, body_len, &budget, &batch);
            if (err != ARROWK_OK)
                goto fail;
            err = arrowk_table_add_batch(out, &batch);
            if (err != ARROWK_OK) {
                arrowk_batch_free(&batch);
                goto fail;
            }
        } else {
            err = ARROWK_ERR_UNSUP;
            goto fail;
        }
    }
    if (!got_schema) {
        err = ARROWK_ERR_PROTO;
        goto fail;
    }
    return ARROWK_OK;
fail:
    arrowk_table_free(out);
    return err;
}

arrowk_err_t arrowk_ipc_read_file(const uint8_t* data, size_t len,
    size_t max_bytes, arrowk_table_t* out)
{
    int32_t ftr_len;
    size_t ftr_pos;
    arrowk_fb_table_t ftr_tbl;
    arrowk_fb_table_t sch_tbl;
    int has_sch = 0;
    size_t dicts_pos = 0u;
    uint32_t ndicts = 0u;
    int has_dicts = 0;
    size_t blks_pos = 0u;
    uint32_t nblks = 0u;
    int has_blks = 0;
    size_t budget;
    arrowk_err_t err;
    uint32_t i;

    if (!data || !out)
        return ARROWK_ERR_INVAL;
    if (len < 18u)
        return ARROWK_ERR_PROTO;
    if (memcmp(data, "ARROW1", 6u) != 0 || memcmp(data + len - 6u, "ARROW1", 6u) != 0)
        return ARROWK_ERR_PROTO;
    ftr_len = arrowk_rdi32(data + len - 10u);
    if (ftr_len <= 0 || (size_t)ftr_len > len - 18u)
        return ARROWK_ERR_PROTO;
    ftr_pos = len - 10u - (size_t)ftr_len;
    err = arrowk_fb_root_table(data + ftr_pos, (size_t)ftr_len, &ftr_tbl);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_get_table(&ftr_tbl, 1u, &sch_tbl, &has_sch);
    if (err != ARROWK_OK)
        return err;
    if (!has_sch)
        return ARROWK_ERR_PROTO;
    err = arrowk_fb_get_vector(&ftr_tbl, 2u, 24u, &dicts_pos, &ndicts, &has_dicts);
    if (err != ARROWK_OK)
        return err;
    if (has_dicts && ndicts > 0u)
        return ARROWK_ERR_UNSUP;
    err = arrowk_fb_get_vector(&ftr_tbl, 3u, 24u, &blks_pos, &nblks, &has_blks);
    if (err != ARROWK_OK)
        return err;
    if (nblks > ARROWK_MAX_BATCHES)
        return ARROWK_ERR_LIMIT;
    budget = max_bytes ? max_bytes : ARROWK_DEFAULT_MAX_BYTES;
    arrowk_table_init(out);
    err = fb_read_schema(&sch_tbl, &out->schema);
    if (err != ARROWK_OK)
        goto fail;
    for (i = 0u; i < nblks; i++) {
        const uint8_t* bp = ftr_tbl.buf + blks_pos + (size_t)i * 24u;
        int64_t boff = arrowk_rdi64(bp);
        int32_t mlen = arrowk_rdi32(bp + 8u);
        int64_t blen = arrowk_rdi64(bp + 16u);
        size_t pos;
        size_t end;
        const uint8_t* meta = NULL;
        size_t meta_len = 0u;
        const uint8_t* body = NULL;
        size_t body_len = 0u;
        uint8_t htype = 0u;
        arrowk_fb_table_t hdr;
        int is_eos = 0;
        arrowk_batch_t batch;

        if (boff < 8 || mlen <= 0 || blen < 0) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        if ((uint64_t)boff > (uint64_t)ftr_pos ||
            (uint64_t)mlen > (uint64_t)ftr_pos - (uint64_t)boff ||
            (uint64_t)blen > (uint64_t)ftr_pos - (uint64_t)boff - (uint64_t)mlen) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        pos = (size_t)boff;
        end = pos + (size_t)mlen + (size_t)blen;
        err = read_encap_msg(data, end, &pos, &meta, &meta_len, &body, &body_len,
            &htype, &hdr, &is_eos);
        if (err != ARROWK_OK)
            goto fail;
        if (is_eos || htype != ARROWK_FB_HDR_RECORD_BATCH || body_len != (size_t)blen) {
            err = ARROWK_ERR_PROTO;
            goto fail;
        }
        err = fb_read_record_batch(&hdr, &out->schema, body, body_len, &budget, &batch);
        if (err != ARROWK_OK)
            goto fail;
        err = arrowk_table_add_batch(out, &batch);
        if (err != ARROWK_OK) {
            arrowk_batch_free(&batch);
            goto fail;
        }
    }
    return ARROWK_OK;
fail:
    arrowk_table_free(out);
    return err;
}
