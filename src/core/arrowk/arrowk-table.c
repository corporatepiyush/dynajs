#include "arrowk-internal.h"
#include <stdlib.h>

size_t arrowk_align8(size_t n)
{
    if (n > SIZE_MAX - 7u)
        return 0u;
    return (n + 7u) & ~(size_t)7u;
}

size_t arrowk_bitmap_bytes(uint64_t n)
{
    uint64_t bytes;

    if (n == 0u)
        return 0u;
    bytes = (n >> 3u) + ((n & 7u) != 0u ? 1u : 0u);
    if (bytes > (uint64_t)SIZE_MAX)
        return 0u;
    return (size_t)bytes;
}

int arrowk_bitmap_get(const uint8_t* bm, uint64_t i)
{
    if (!bm)
        return 1;
    return (bm[i >> 3u] >> (i & 7u)) & 1u;
}

void arrowk_bitmap_set(uint8_t* bm, uint64_t i, int valid)
{
    uint8_t mask = (uint8_t)(1u << (i & 7u));

    if (!bm)
        return;
    if (valid)
        bm[i >> 3u] |= mask;
    else
        bm[i >> 3u] &= (uint8_t)~mask;
}

uint64_t arrowk_bitmap_count_nulls(const uint8_t* bm, uint64_t n)
{
    uint64_t full_bytes;
    uint64_t rem_bits;
    uint64_t valid = 0u;
    uint64_t i;

    if (!bm || n == 0u)
        return 0u;
    full_bytes = n >> 3u;
    rem_bits = n & 7u;
    for (i = 0u; i < full_bytes; i++)
        valid += (uint64_t)__builtin_popcount((unsigned)bm[i]);
    if (rem_bits > 0u) {
        uint8_t mask = (uint8_t)((1u << rem_bits) - 1u);
        valid += (uint64_t)__builtin_popcount((unsigned)(bm[full_bytes] & mask));
    }
    return n - valid;
}

size_t arrowk_type_fixed_size(arrowk_type_t type)
{
    switch (type) {
    case ARROWK_INT8:
    case ARROWK_UINT8:
        return 1u;
    case ARROWK_INT16:
    case ARROWK_UINT16:
        return 2u;
    case ARROWK_INT32:
    case ARROWK_UINT32:
    case ARROWK_FLOAT32:
    case ARROWK_DATE32:
        return 4u;
    case ARROWK_INT64:
    case ARROWK_UINT64:
    case ARROWK_FLOAT64:
    case ARROWK_DATE64:
    case ARROWK_TIMESTAMP:
        return 8u;
    case ARROWK_NULL:
    case ARROWK_BOOL:
    case ARROWK_UTF8:
    case ARROWK_LARGE_UTF8:
    case ARROWK_BINARY:
    case ARROWK_LARGE_BINARY:
    default:
        return 0u;
    }
}

int arrowk_type_is_varlen(arrowk_type_t type)
{
    return type == ARROWK_UTF8 || type == ARROWK_LARGE_UTF8 ||
        type == ARROWK_BINARY || type == ARROWK_LARGE_BINARY;
}

int arrowk_type_is_large_varlen(arrowk_type_t type)
{
    return type == ARROWK_LARGE_UTF8 || type == ARROWK_LARGE_BINARY;
}

static char* dup_cstr(const char* s)
{
    size_t len;
    char* copy;

    if (!s)
        return NULL;
    len = strlen(s);
    copy = (char*)malloc(len + 1u);
    if (!copy)
        return NULL;
    memcpy(copy, s, len + 1u);
    return copy;
}

static uint8_t* dup_bytes(const uint8_t* src, size_t n)
{
    uint8_t* dst;

    if (!src || n == 0u)
        return NULL;
    dst = (uint8_t*)malloc(n);
    if (!dst)
        return NULL;
    memcpy(dst, src, n);
    return dst;
}

static void copy_bit_slice(const uint8_t* src, uint64_t src_off, uint8_t* dst, uint64_t len)
{
    uint64_t i;

    if (len == 0u)
        return;
    if ((src_off & 7u) == 0u) {
        size_t nb = arrowk_bitmap_bytes(len);
        memcpy(dst, src + (src_off >> 3u), nb);
        if ((len & 7u) != 0u)
            dst[nb - 1u] &= (uint8_t)((1u << (len & 7u)) - 1u);
        return;
    }
    memset(dst, 0, arrowk_bitmap_bytes(len));
    for (i = 0u; i < len; i++) {
        uint64_t sidx = src_off + i;
        uint8_t bit = (uint8_t)((src[sidx >> 3u] >> (sidx & 7u)) & 1u);
        dst[i >> 3u] |= (uint8_t)(bit << (i & 7u));
    }
}

void arrowk_schema_init(arrowk_schema_t* s)
{
    if (!s)
        return;
    s->fields = NULL;
    s->nfields = 0u;
    s->cap = 0u;
}

void arrowk_schema_free(arrowk_schema_t* s)
{
    uint32_t i;

    if (!s)
        return;
    for (i = 0u; i < s->nfields; i++) {
        free(s->fields[i].name);
        free(s->fields[i].timezone);
    }
    free(s->fields);
    s->fields = NULL;
    s->nfields = 0u;
    s->cap = 0u;
}

arrowk_err_t arrowk_schema_add(arrowk_schema_t* s, const char* name,
    arrowk_type_t type, int nullable, arrowk_time_unit_t unit, const char* timezone)
{
    char* name_copy;
    char* tz_copy = NULL;

    if (!s || !name)
        return ARROWK_ERR_INVAL;
    if (s->nfields >= ARROWK_MAX_FIELDS)
        return ARROWK_ERR_LIMIT;
    if ((int)type < (int)ARROWK_NULL || (int)type > (int)ARROWK_TIMESTAMP)
        return ARROWK_ERR_INVAL;
    if ((int)unit < (int)ARROWK_UNIT_SECOND || (int)unit > (int)ARROWK_UNIT_NANOSECOND)
        return ARROWK_ERR_INVAL;
    name_copy = dup_cstr(name);
    if (!name_copy)
        return ARROWK_ERR_NOMEM;
    if (timezone) {
        tz_copy = dup_cstr(timezone);
        if (!tz_copy) {
            free(name_copy);
            return ARROWK_ERR_NOMEM;
        }
    }
    if (s->nfields == s->cap) {
        uint32_t ncap = s->cap ? (s->cap > ARROWK_MAX_FIELDS / 2u ? ARROWK_MAX_FIELDS : s->cap * 2u) : 8u;
        arrowk_field_t* nf = (arrowk_field_t*)realloc(s->fields, (size_t)ncap * sizeof(arrowk_field_t));
        if (!nf) {
            free(name_copy);
            free(tz_copy);
            return ARROWK_ERR_NOMEM;
        }
        s->fields = nf;
        s->cap = ncap;
    }
    s->fields[s->nfields].name = name_copy;
    s->fields[s->nfields].type = type;
    s->fields[s->nfields].nullable = nullable ? 1 : 0;
    s->fields[s->nfields].unit = unit;
    s->fields[s->nfields].timezone = tz_copy;
    s->nfields++;
    return ARROWK_OK;
}

arrowk_err_t arrowk_schema_clone(const arrowk_schema_t* src, arrowk_schema_t* dst)
{
    uint32_t i;

    if (!src || !dst)
        return ARROWK_ERR_INVAL;
    arrowk_schema_init(dst);
    for (i = 0u; i < src->nfields; i++) {
        arrowk_err_t err = arrowk_schema_add(dst, src->fields[i].name, src->fields[i].type,
            src->fields[i].nullable, src->fields[i].unit, src->fields[i].timezone);
        if (err != ARROWK_OK) {
            arrowk_schema_free(dst);
            return err;
        }
    }
    return ARROWK_OK;
}

int arrowk_schema_equal(const arrowk_schema_t* a, const arrowk_schema_t* b)
{
    uint32_t i;

    if (!a || !b || a->nfields != b->nfields)
        return 0;
    for (i = 0u; i < a->nfields; i++) {
        const arrowk_field_t* fa = &a->fields[i];
        const arrowk_field_t* fb = &b->fields[i];
        if (fa->type != fb->type || fa->nullable != fb->nullable)
            return 0;
        if (fa->type == ARROWK_TIMESTAMP) {
            if (fa->unit != fb->unit)
                return 0;
            if ((fa->timezone == NULL) != (fb->timezone == NULL))
                return 0;
            if (fa->timezone && strcmp(fa->timezone, fb->timezone) != 0)
                return 0;
        }
        if (strcmp(fa->name, fb->name) != 0)
            return 0;
    }
    return 1;
}

void arrowk_array_init(arrowk_array_t* a, arrowk_type_t type)
{
    if (!a)
        return;
    memset(a, 0, sizeof(*a));
    a->type = type;
}

void arrowk_array_free(arrowk_array_t* a)
{
    if (!a)
        return;
    free(a->validity);
    free(a->values);
    free(a->offsets);
    memset(a, 0, sizeof(*a));
}

arrowk_err_t arrowk_array_clone(const arrowk_array_t* src, arrowk_array_t* dst)
{
    if (!src || !dst)
        return ARROWK_ERR_INVAL;
    arrowk_array_init(dst, src->type);
    dst->len = src->len;
    dst->null_count = src->null_count;
    if (src->validity && src->validity_bytes > 0u) {
        dst->validity = dup_bytes(src->validity, src->validity_bytes);
        if (!dst->validity) {
            arrowk_array_free(dst);
            return ARROWK_ERR_NOMEM;
        }
        dst->validity_bytes = src->validity_bytes;
    }
    if (src->values && src->values_bytes > 0u) {
        dst->values = dup_bytes(src->values, src->values_bytes);
        if (!dst->values) {
            arrowk_array_free(dst);
            return ARROWK_ERR_NOMEM;
        }
        dst->values_bytes = src->values_bytes;
    }
    if (src->offsets && src->offsets_bytes > 0u) {
        dst->offsets = dup_bytes(src->offsets, src->offsets_bytes);
        if (!dst->offsets) {
            arrowk_array_free(dst);
            return ARROWK_ERR_NOMEM;
        }
        dst->offsets_bytes = src->offsets_bytes;
    }
    return ARROWK_OK;
}

static arrowk_err_t slice_varlen32(const arrowk_array_t* src, uint64_t offset,
    uint64_t length, arrowk_array_t* dst)
{
    size_t off_bytes;
    int32_t base;
    int32_t end;
    uint64_t i;
    size_t val_bytes;

    if (length > (uint64_t)(SIZE_MAX / 4u - 1u))
        return ARROWK_ERR_OVERFLOW;
    off_bytes = (size_t)(length + 1u) * 4u;
    dst->offsets = (uint8_t*)malloc(off_bytes);
    if (!dst->offsets)
        return ARROWK_ERR_NOMEM;
    dst->offsets_bytes = off_bytes;
    if (length == 0u) {
        arrowk_wri32(dst->offsets, 0);
        return ARROWK_OK;
    }
    if (!src->offsets || src->offsets_bytes < (size_t)(offset + length + 1u) * 4u)
        return ARROWK_ERR_INVAL;
    base = arrowk_rdi32(src->offsets + (size_t)offset * 4u);
    end = arrowk_rdi32(src->offsets + (size_t)(offset + length) * 4u);
    if (base < 0 || end < base || (size_t)end > src->values_bytes)
        return ARROWK_ERR_INVAL;
    for (i = 0u; i <= length; i++) {
        int32_t v = arrowk_rdi32(src->offsets + (size_t)(offset + i) * 4u);
        if (v < base || v > end)
            return ARROWK_ERR_INVAL;
        arrowk_wri32(dst->offsets + (size_t)i * 4u, v - base);
    }
    val_bytes = (size_t)(end - base);
    if (val_bytes > 0u) {
        dst->values = dup_bytes(src->values + (size_t)base, val_bytes);
        if (!dst->values)
            return ARROWK_ERR_NOMEM;
        dst->values_bytes = val_bytes;
    }
    return ARROWK_OK;
}

static arrowk_err_t slice_varlen64(const arrowk_array_t* src, uint64_t offset,
    uint64_t length, arrowk_array_t* dst)
{
    size_t off_bytes;
    int64_t base;
    int64_t end;
    uint64_t i;
    uint64_t span;

    if (length > (uint64_t)(SIZE_MAX / 8u - 1u))
        return ARROWK_ERR_OVERFLOW;
    off_bytes = (size_t)(length + 1u) * 8u;
    dst->offsets = (uint8_t*)malloc(off_bytes);
    if (!dst->offsets)
        return ARROWK_ERR_NOMEM;
    dst->offsets_bytes = off_bytes;
    if (length == 0u) {
        arrowk_wri64(dst->offsets, 0);
        return ARROWK_OK;
    }
    if (!src->offsets || src->offsets_bytes < (size_t)(offset + length + 1u) * 8u)
        return ARROWK_ERR_INVAL;
    base = arrowk_rdi64(src->offsets + (size_t)offset * 8u);
    end = arrowk_rdi64(src->offsets + (size_t)(offset + length) * 8u);
    if (base < 0 || end < base || (uint64_t)end > (uint64_t)src->values_bytes)
        return ARROWK_ERR_INVAL;
    for (i = 0u; i <= length; i++) {
        int64_t v = arrowk_rdi64(src->offsets + (size_t)(offset + i) * 8u);
        if (v < base || v > end)
            return ARROWK_ERR_INVAL;
        arrowk_wri64(dst->offsets + (size_t)i * 8u, v - base);
    }
    span = (uint64_t)(end - base);
    if (span > 0u) {
        dst->values = dup_bytes(src->values + (size_t)base, (size_t)span);
        if (!dst->values)
            return ARROWK_ERR_NOMEM;
        dst->values_bytes = (size_t)span;
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_array_slice(const arrowk_array_t* src, uint64_t offset,
    uint64_t length, arrowk_array_t* dst)
{
    arrowk_err_t err = ARROWK_OK;

    if (!src || !dst)
        return ARROWK_ERR_INVAL;
    if (offset > src->len || length > src->len - offset)
        return ARROWK_ERR_INVAL;
    arrowk_array_init(dst, src->type);
    dst->len = length;
    if (src->type == ARROWK_NULL) {
        dst->null_count = length;
        return ARROWK_OK;
    }
    if (src->validity && length > 0u) {
        size_t vb = arrowk_bitmap_bytes(length);
        if (vb == 0u) {
            arrowk_array_free(dst);
            return ARROWK_ERR_OVERFLOW;
        }
        dst->validity = (uint8_t*)malloc(vb);
        if (!dst->validity) {
            arrowk_array_free(dst);
            return ARROWK_ERR_NOMEM;
        }
        dst->validity_bytes = vb;
        copy_bit_slice(src->validity, offset, dst->validity, length);
        dst->null_count = arrowk_bitmap_count_nulls(dst->validity, length);
    }
    if (src->type == ARROWK_BOOL) {
        if (length > 0u) {
            size_t bb = arrowk_bitmap_bytes(length);
            if (!src->values || bb == 0u) {
                arrowk_array_free(dst);
                return ARROWK_ERR_INVAL;
            }
            dst->values = (uint8_t*)malloc(bb);
            if (!dst->values) {
                arrowk_array_free(dst);
                return ARROWK_ERR_NOMEM;
            }
            dst->values_bytes = bb;
            copy_bit_slice(src->values, offset, dst->values, length);
        }
    } else if (arrowk_type_is_large_varlen(src->type)) {
        err = slice_varlen64(src, offset, length, dst);
    } else if (arrowk_type_is_varlen(src->type)) {
        err = slice_varlen32(src, offset, length, dst);
    } else {
        size_t esz = arrowk_type_fixed_size(src->type);
        if (esz == 0u) {
            err = ARROWK_ERR_INVAL;
        } else if (length > 0u) {
            size_t nb;
            if (length > (uint64_t)(SIZE_MAX / esz)) {
                err = ARROWK_ERR_OVERFLOW;
            } else {
                nb = (size_t)length * esz;
                if (!src->values || (size_t)offset > src->values_bytes / esz ||
                    nb > src->values_bytes - (size_t)offset * esz) {
                    err = ARROWK_ERR_INVAL;
                } else {
                    dst->values = dup_bytes(src->values + (size_t)offset * esz, nb);
                    if (!dst->values)
                        err = ARROWK_ERR_NOMEM;
                    else
                        dst->values_bytes = nb;
                }
            }
        }
    }
    if (err != ARROWK_OK)
        arrowk_array_free(dst);
    return err;
}

void arrowk_batch_init(arrowk_batch_t* b)
{
    if (!b)
        return;
    arrowk_schema_init(&b->schema);
    b->cols = NULL;
    b->nrows = 0u;
}

void arrowk_batch_free(arrowk_batch_t* b)
{
    uint32_t i;

    if (!b)
        return;
    if (b->cols) {
        for (i = 0u; i < b->schema.nfields; i++)
            arrowk_array_free(&b->cols[i]);
        free(b->cols);
    }
    arrowk_schema_free(&b->schema);
    b->cols = NULL;
    b->nrows = 0u;
}

arrowk_err_t arrowk_batch_alloc(arrowk_batch_t* b, const arrowk_schema_t* schema, uint64_t nrows)
{
    arrowk_err_t err;
    uint32_t i;

    if (!b || !schema)
        return ARROWK_ERR_INVAL;
    arrowk_batch_init(b);
    err = arrowk_schema_clone(schema, &b->schema);
    if (err != ARROWK_OK)
        return err;
    b->nrows = nrows;
    if (schema->nfields > 0u) {
        b->cols = (arrowk_array_t*)calloc(schema->nfields, sizeof(arrowk_array_t));
        if (!b->cols) {
            arrowk_batch_free(b);
            return ARROWK_ERR_NOMEM;
        }
        for (i = 0u; i < schema->nfields; i++) {
            arrowk_array_init(&b->cols[i], schema->fields[i].type);
            b->cols[i].len = nrows;
            if (schema->fields[i].type == ARROWK_NULL)
                b->cols[i].null_count = nrows;
        }
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_batch_clone(const arrowk_batch_t* src, arrowk_batch_t* dst)
{
    arrowk_err_t err;
    uint32_t i;

    if (!src || !dst)
        return ARROWK_ERR_INVAL;
    err = arrowk_batch_alloc(dst, &src->schema, src->nrows);
    if (err != ARROWK_OK)
        return err;
    for (i = 0u; i < src->schema.nfields; i++) {
        err = arrowk_array_clone(&src->cols[i], &dst->cols[i]);
        if (err != ARROWK_OK) {
            arrowk_batch_free(dst);
            return err;
        }
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_batch_slice(const arrowk_batch_t* src, uint64_t offset,
    uint64_t length, arrowk_batch_t* dst)
{
    arrowk_err_t err;
    uint32_t i;

    if (!src || !dst)
        return ARROWK_ERR_INVAL;
    if (offset > src->nrows || length > src->nrows - offset)
        return ARROWK_ERR_INVAL;
    err = arrowk_batch_alloc(dst, &src->schema, length);
    if (err != ARROWK_OK)
        return err;
    for (i = 0u; i < src->schema.nfields; i++) {
        err = arrowk_array_slice(&src->cols[i], offset, length, &dst->cols[i]);
        if (err != ARROWK_OK) {
            arrowk_batch_free(dst);
            return err;
        }
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_batch_select(const arrowk_batch_t* src, const uint32_t* col_indices,
    uint32_t ncols, arrowk_batch_t* dst)
{
    arrowk_schema_t sub;
    arrowk_err_t err;
    uint32_t i;

    if (!src || !dst || (ncols > 0u && !col_indices))
        return ARROWK_ERR_INVAL;
    arrowk_schema_init(&sub);
    for (i = 0u; i < ncols; i++) {
        uint32_t idx = col_indices[i];
        const arrowk_field_t* f;
        if (idx >= src->schema.nfields) {
            arrowk_schema_free(&sub);
            return ARROWK_ERR_INVAL;
        }
        f = &src->schema.fields[idx];
        err = arrowk_schema_add(&sub, f->name, f->type, f->nullable, f->unit, f->timezone);
        if (err != ARROWK_OK) {
            arrowk_schema_free(&sub);
            return err;
        }
    }
    err = arrowk_batch_alloc(dst, &sub, src->nrows);
    arrowk_schema_free(&sub);
    if (err != ARROWK_OK)
        return err;
    for (i = 0u; i < ncols; i++) {
        err = arrowk_array_clone(&src->cols[col_indices[i]], &dst->cols[i]);
        if (err != ARROWK_OK) {
            arrowk_batch_free(dst);
            return err;
        }
    }
    return ARROWK_OK;
}

void arrowk_table_init(arrowk_table_t* t)
{
    if (!t)
        return;
    arrowk_schema_init(&t->schema);
    t->batches = NULL;
    t->nbatches = 0u;
    t->cap = 0u;
    t->total_rows = 0u;
}

void arrowk_table_free(arrowk_table_t* t)
{
    uint32_t i;

    if (!t)
        return;
    for (i = 0u; i < t->nbatches; i++)
        arrowk_batch_free(&t->batches[i]);
    free(t->batches);
    arrowk_schema_free(&t->schema);
    t->batches = NULL;
    t->nbatches = 0u;
    t->cap = 0u;
    t->total_rows = 0u;
}

arrowk_err_t arrowk_table_add_batch(arrowk_table_t* t, arrowk_batch_t* batch)
{
    if (!t || !batch)
        return ARROWK_ERR_INVAL;
    if (t->nbatches >= ARROWK_MAX_BATCHES)
        return ARROWK_ERR_LIMIT;
    if (t->total_rows > UINT64_MAX - batch->nrows)
        return ARROWK_ERR_OVERFLOW;
    if (t->schema.nfields == 0u && t->nbatches == 0u && batch->schema.nfields > 0u) {
        arrowk_err_t err = arrowk_schema_clone(&batch->schema, &t->schema);
        if (err != ARROWK_OK)
            return err;
    } else if (!arrowk_schema_equal(&t->schema, &batch->schema)) {
        return ARROWK_ERR_INVAL;
    }
    if (t->nbatches == t->cap) {
        uint32_t ncap = t->cap ? (t->cap > ARROWK_MAX_BATCHES / 2u ? ARROWK_MAX_BATCHES : t->cap * 2u) : 8u;
        arrowk_batch_t* nb = (arrowk_batch_t*)realloc(t->batches, (size_t)ncap * sizeof(arrowk_batch_t));
        if (!nb)
            return ARROWK_ERR_NOMEM;
        t->batches = nb;
        t->cap = ncap;
    }
    t->batches[t->nbatches] = *batch;
    t->nbatches++;
    t->total_rows += batch->nrows;
    arrowk_batch_init(batch);
    return ARROWK_OK;
}

arrowk_err_t arrowk_table_concat(const arrowk_table_t* a, const arrowk_table_t* b,
    arrowk_table_t* out)
{
    arrowk_err_t err;
    uint32_t i;

    if (!a || !b || !out)
        return ARROWK_ERR_INVAL;
    if (!arrowk_schema_equal(&a->schema, &b->schema))
        return ARROWK_ERR_INVAL;
    arrowk_table_init(out);
    err = arrowk_schema_clone(&a->schema, &out->schema);
    if (err != ARROWK_OK)
        return err;
    for (i = 0u; i < a->nbatches; i++) {
        arrowk_batch_t copy;
        err = arrowk_batch_clone(&a->batches[i], &copy);
        if (err != ARROWK_OK) {
            arrowk_table_free(out);
            return err;
        }
        err = arrowk_table_add_batch(out, &copy);
        if (err != ARROWK_OK) {
            arrowk_batch_free(&copy);
            arrowk_table_free(out);
            return err;
        }
    }
    for (i = 0u; i < b->nbatches; i++) {
        arrowk_batch_t copy;
        err = arrowk_batch_clone(&b->batches[i], &copy);
        if (err != ARROWK_OK) {
            arrowk_table_free(out);
            return err;
        }
        err = arrowk_table_add_batch(out, &copy);
        if (err != ARROWK_OK) {
            arrowk_batch_free(&copy);
            arrowk_table_free(out);
            return err;
        }
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_table_slice(const arrowk_table_t* src, uint64_t offset,
    uint64_t length, arrowk_table_t* out)
{
    arrowk_err_t err;
    uint32_t i;
    uint64_t skip;
    uint64_t rem;

    if (!src || !out)
        return ARROWK_ERR_INVAL;
    if (offset > src->total_rows || length > src->total_rows - offset)
        return ARROWK_ERR_INVAL;
    arrowk_table_init(out);
    err = arrowk_schema_clone(&src->schema, &out->schema);
    if (err != ARROWK_OK)
        return err;
    skip = offset;
    rem = length;
    for (i = 0u; i < src->nbatches && rem > 0u; i++) {
        const arrowk_batch_t* b = &src->batches[i];
        uint64_t take;
        arrowk_batch_t sl;
        if (skip >= b->nrows) {
            skip -= b->nrows;
            continue;
        }
        take = b->nrows - skip;
        if (take > rem)
            take = rem;
        err = arrowk_batch_slice(b, skip, take, &sl);
        if (err != ARROWK_OK) {
            arrowk_table_free(out);
            return err;
        }
        err = arrowk_table_add_batch(out, &sl);
        if (err != ARROWK_OK) {
            arrowk_batch_free(&sl);
            arrowk_table_free(out);
            return err;
        }
        skip = 0u;
        rem -= take;
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_table_select(const arrowk_table_t* src, const uint32_t* col_indices,
    uint32_t ncols, arrowk_table_t* out)
{
    arrowk_err_t err;
    uint32_t i;

    if (!src || !out || (ncols > 0u && !col_indices))
        return ARROWK_ERR_INVAL;
    arrowk_table_init(out);
    for (i = 0u; i < ncols; i++) {
        uint32_t idx = col_indices[i];
        const arrowk_field_t* f;
        if (idx >= src->schema.nfields) {
            arrowk_table_free(out);
            return ARROWK_ERR_INVAL;
        }
        f = &src->schema.fields[idx];
        err = arrowk_schema_add(&out->schema, f->name, f->type, f->nullable, f->unit, f->timezone);
        if (err != ARROWK_OK) {
            arrowk_table_free(out);
            return err;
        }
    }
    for (i = 0u; i < src->nbatches; i++) {
        arrowk_batch_t sel;
        err = arrowk_batch_select(&src->batches[i], col_indices, ncols, &sel);
        if (err != ARROWK_OK) {
            arrowk_table_free(out);
            return err;
        }
        err = arrowk_table_add_batch(out, &sel);
        if (err != ARROWK_OK) {
            arrowk_batch_free(&sel);
            arrowk_table_free(out);
            return err;
        }
    }
    return ARROWK_OK;
}
