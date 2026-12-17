#include "arrowk/arrowk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                             \
        }                                                                        \
    } while (0)

static void wr32(uint8_t* p, int32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static int32_t rd32(const uint8_t* p)
{
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void wr64(uint8_t* p, int64_t v)
{
    memcpy(p, &v, sizeof(v));
}

static int64_t rd64(const uint8_t* p)
{
    int64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void set_all_valid(arrowk_array_t* a)
{
    size_t vb = arrowk_bitmap_bytes(a->len);
    if (vb == 0u)
        return;
    a->validity = (uint8_t*)malloc(vb);
    CHECK(a->validity != NULL);
    memset(a->validity, 0xff, vb);
    a->validity_bytes = vb;
    a->null_count = 0u;
}

static void set_null(arrowk_array_t* a, uint64_t i)
{
    if (!a->validity)
        set_all_valid(a);
    arrowk_bitmap_set(a->validity, i, 0);
    a->null_count = arrowk_bitmap_count_nulls(a->validity, a->len);
}

static void fill_varlen32(arrowk_array_t* a, const char* const* strs, uint64_t n)
{
    size_t total = 0u;
    uint64_t i;

    a->offsets_bytes = (size_t)(n + 1u) * 4u;
    a->offsets = (uint8_t*)malloc(a->offsets_bytes);
    CHECK(a->offsets != NULL);
    wr32(a->offsets, 0);
    for (i = 0u; i < n; i++) {
        size_t slen = strs[i] ? strlen(strs[i]) : 0u;
        total += slen;
        wr32(a->offsets + (size_t)(i + 1u) * 4u, (int32_t)total);
    }
    a->values_bytes = total;
    if (total > 0u) {
        size_t pos = 0u;
        a->values = (uint8_t*)malloc(total);
        CHECK(a->values != NULL);
        for (i = 0u; i < n; i++) {
            size_t slen = strs[i] ? strlen(strs[i]) : 0u;
            if (slen > 0u) {
                memcpy(a->values + pos, strs[i], slen);
                pos += slen;
            }
        }
    }
}

static void fill_varlen64(arrowk_array_t* a, const char* const* strs, uint64_t n)
{
    size_t total = 0u;
    uint64_t i;

    a->offsets_bytes = (size_t)(n + 1u) * 8u;
    a->offsets = (uint8_t*)malloc(a->offsets_bytes);
    CHECK(a->offsets != NULL);
    wr64(a->offsets, 0);
    for (i = 0u; i < n; i++) {
        size_t slen = strs[i] ? strlen(strs[i]) : 0u;
        total += slen;
        wr64(a->offsets + (size_t)(i + 1u) * 8u, (int64_t)total);
    }
    a->values_bytes = total;
    if (total > 0u) {
        size_t pos = 0u;
        a->values = (uint8_t*)malloc(total);
        CHECK(a->values != NULL);
        for (i = 0u; i < n; i++) {
            size_t slen = strs[i] ? strlen(strs[i]) : 0u;
            if (slen > 0u) {
                memcpy(a->values + pos, strs[i], slen);
                pos += slen;
            }
        }
    }
}

static void test_helpers(void)
{
    uint8_t bm[4] = { 0 };
    uint64_t i;

    CHECK(arrowk_align8(0u) == 0u);
    CHECK(arrowk_align8(1u) == 8u);
    CHECK(arrowk_align8(7u) == 8u);
    CHECK(arrowk_align8(8u) == 8u);
    CHECK(arrowk_align8(9u) == 16u);
    CHECK(arrowk_align8(SIZE_MAX) == 0u);

    CHECK(arrowk_bitmap_bytes(0u) == 0u);
    CHECK(arrowk_bitmap_bytes(1u) == 1u);
    CHECK(arrowk_bitmap_bytes(8u) == 1u);
    CHECK(arrowk_bitmap_bytes(9u) == 2u);
    CHECK(arrowk_bitmap_bytes(25u) == 4u);

    CHECK(arrowk_bitmap_get(NULL, 5u) == 1);
    CHECK(arrowk_bitmap_count_nulls(NULL, 100u) == 0u);

    for (i = 0u; i < 19u; i++)
        arrowk_bitmap_set(bm, i, (i % 3u) != 0u);
    for (i = 0u; i < 19u; i++)
        CHECK(arrowk_bitmap_get(bm, i) == ((i % 3u) != 0u ? 1 : 0));
    /* Indices 0,3,6,9,12,15,18 are 0 => 7 nulls. */
    CHECK(arrowk_bitmap_count_nulls(bm, 19u) == 7u);
}

static void build_all_types_batch(arrowk_batch_t* b, uint64_t nrows, int seed)
{
    arrowk_schema_t sch;
    uint64_t r;
    const char** strs;
    arrowk_err_t err;

    arrowk_schema_init(&sch);
    CHECK(arrowk_schema_add(&sch, "c_null", ARROWK_NULL, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_bool", ARROWK_BOOL, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_i8", ARROWK_INT8, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_i16", ARROWK_INT16, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_i32", ARROWK_INT32, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_i64", ARROWK_INT64, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_u8", ARROWK_UINT8, 0, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_u16", ARROWK_UINT16, 0, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_u32", ARROWK_UINT32, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_u64", ARROWK_UINT64, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_f32", ARROWK_FLOAT32, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_f64", ARROWK_FLOAT64, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_utf8", ARROWK_UTF8, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_lutf8", ARROWK_LARGE_UTF8, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_bin", ARROWK_BINARY, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_lbin", ARROWK_LARGE_BINARY, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_d32", ARROWK_DATE32, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_d64", ARROWK_DATE64, 1, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_ts_us", ARROWK_TIMESTAMP, 1, ARROWK_UNIT_MICROSECOND, "UTC") == ARROWK_OK);
    CHECK(arrowk_schema_add(&sch, "c_ts_ns", ARROWK_TIMESTAMP, 1, ARROWK_UNIT_NANOSECOND, NULL) == ARROWK_OK);

    err = arrowk_batch_alloc(b, &sch, nrows);
    arrowk_schema_free(&sch);
    CHECK(err == ARROWK_OK);

    if (nrows == 0u) {
        static const char* const empty[1] = { NULL };
        fill_varlen32(&b->cols[12], empty, 0u);
        fill_varlen64(&b->cols[13], empty, 0u);
        fill_varlen32(&b->cols[14], empty, 0u);
        fill_varlen64(&b->cols[15], empty, 0u);
        return;
    }

    /* col 1: BOOL */
    b->cols[1].values_bytes = arrowk_bitmap_bytes(nrows);
    b->cols[1].values = (uint8_t*)calloc(1u, b->cols[1].values_bytes);
    CHECK(b->cols[1].values != NULL);
    for (r = 0u; r < nrows; r++)
        arrowk_bitmap_set(b->cols[1].values, r, ((r + (uint64_t)seed) & 1u) != 0u);
    set_null(&b->cols[1], 1u % nrows);

    /* col 2..11, 16..19: fixed-size numeric/date/timestamp */
    for (uint32_t c = 2u; c < 20u; c++) {
        size_t esz = arrowk_type_fixed_size(b->cols[c].type);
        if (esz == 0u)
            continue;
        b->cols[c].values_bytes = (size_t)nrows * esz;
        b->cols[c].values = (uint8_t*)calloc(1u, b->cols[c].values_bytes);
        CHECK(b->cols[c].values != NULL);
        for (r = 0u; r < nrows; r++) {
            int64_t v = (int64_t)(r * 13u + (uint64_t)seed * 7u) - 5;
            if (b->cols[c].type == ARROWK_INT8) {
                int8_t x = (int8_t)v;
                memcpy(b->cols[c].values + r, &x, 1u);
            } else if (b->cols[c].type == ARROWK_UINT8) {
                uint8_t x = (uint8_t)(r + (uint64_t)seed);
                memcpy(b->cols[c].values + r, &x, 1u);
            } else if (b->cols[c].type == ARROWK_INT16) {
                int16_t x = (int16_t)(v * 10);
                memcpy(b->cols[c].values + r * 2u, &x, 2u);
            } else if (b->cols[c].type == ARROWK_UINT16) {
                uint16_t x = (uint16_t)(r * 100u + (uint64_t)seed);
                memcpy(b->cols[c].values + r * 2u, &x, 2u);
            } else if (b->cols[c].type == ARROWK_INT32 || b->cols[c].type == ARROWK_DATE32) {
                int32_t x = (int32_t)(v * 1000);
                memcpy(b->cols[c].values + r * 4u, &x, 4u);
            } else if (b->cols[c].type == ARROWK_UINT32) {
                uint32_t x = (uint32_t)(r * 10000u + (uint64_t)seed);
                memcpy(b->cols[c].values + r * 4u, &x, 4u);
            } else if (b->cols[c].type == ARROWK_FLOAT32) {
                float x = (float)v * 0.25f;
                memcpy(b->cols[c].values + r * 4u, &x, 4u);
            } else if (b->cols[c].type == ARROWK_FLOAT64) {
                double x = (double)v * 0.125;
                memcpy(b->cols[c].values + r * 8u, &x, 8u);
            } else if (b->cols[c].type == ARROWK_UINT64) {
                uint64_t x = (uint64_t)r * 1000000000ull + (uint64_t)seed;
                memcpy(b->cols[c].values + r * 8u, &x, 8u);
            } else {
                int64_t x = v * 1000000ll;
                memcpy(b->cols[c].values + r * 8u, &x, 8u);
            }
        }
        if (b->schema.fields[c].nullable && nrows > 2u)
            set_null(&b->cols[c], (c + (uint32_t)seed) % nrows);
    }

    /* col 12..15: varlen */
    strs = (const char**)malloc((size_t)nrows * sizeof(char*));
    CHECK(strs != NULL);
    for (r = 0u; r < nrows; r++) {
        static const char* const pool[4] = {
            "alpha-repetitive-payload-0000000000",
            "",
            "beta-repetitive-payload-1111111111",
            "gamma-repetitive-payload-2222222222"
        };
        strs[r] = pool[(r + (uint64_t)seed) & 3u];
    }
    fill_varlen32(&b->cols[12], strs, nrows);
    fill_varlen64(&b->cols[13], strs, nrows);
    fill_varlen32(&b->cols[14], strs, nrows);
    fill_varlen64(&b->cols[15], strs, nrows);
    if (nrows > 1u) {
        set_null(&b->cols[12], 0u);
        set_null(&b->cols[13], nrows - 1u);
    }
    free(strs);
}

static void assert_array_equal(const arrowk_array_t* a, const arrowk_array_t* b)
{
    uint64_t i;

    CHECK(a->type == b->type);
    CHECK(a->len == b->len);
    CHECK(a->null_count == b->null_count);
    if (a->type == ARROWK_NULL)
        return;
    for (i = 0u; i < a->len; i++) {
        int va = arrowk_bitmap_get(a->validity, i);
        int vb = arrowk_bitmap_get(b->validity, i);
        CHECK(va == vb);
        if (!va)
            continue;
        if (a->type == ARROWK_BOOL) {
            CHECK(arrowk_bitmap_get(a->values, i) == arrowk_bitmap_get(b->values, i));
        } else if (arrowk_type_is_large_varlen(a->type)) {
            int64_t a0 = rd64(a->offsets + i * 8u);
            int64_t a1 = rd64(a->offsets + (i + 1u) * 8u);
            int64_t b0 = rd64(b->offsets + i * 8u);
            int64_t b1 = rd64(b->offsets + (i + 1u) * 8u);
            CHECK((a1 - a0) == (b1 - b0));
            if (a1 > a0)
                CHECK(memcmp(a->values + a0, b->values + b0, (size_t)(a1 - a0)) == 0);
        } else if (arrowk_type_is_varlen(a->type)) {
            int32_t a0 = rd32(a->offsets + i * 4u);
            int32_t a1 = rd32(a->offsets + (i + 1u) * 4u);
            int32_t b0 = rd32(b->offsets + i * 4u);
            int32_t b1 = rd32(b->offsets + (i + 1u) * 4u);
            CHECK((a1 - a0) == (b1 - b0));
            if (a1 > a0)
                CHECK(memcmp(a->values + a0, b->values + b0, (size_t)(a1 - a0)) == 0);
        } else {
            size_t esz = arrowk_type_fixed_size(a->type);
            CHECK(memcmp(a->values + i * esz, b->values + i * esz, esz) == 0);
        }
    }
}

static void assert_table_equal(const arrowk_table_t* a, const arrowk_table_t* b)
{
    uint32_t bi;
    uint32_t ci;

    CHECK(arrowk_schema_equal(&a->schema, &b->schema));
    CHECK(a->nbatches == b->nbatches);
    CHECK(a->total_rows == b->total_rows);
    for (bi = 0u; bi < a->nbatches; bi++) {
        CHECK(a->batches[bi].nrows == b->batches[bi].nrows);
        for (ci = 0u; ci < a->schema.nfields; ci++)
            assert_array_equal(&a->batches[bi].cols[ci], &b->batches[bi].cols[ci]);
    }
}

static void test_ipc_roundtrip(arrowk_comp_t comp)
{
    arrowk_table_t tbl;
    arrowk_table_t out;
    arrowk_batch_t b1;
    arrowk_batch_t b2;
    uint8_t* bytes = NULL;
    size_t blen = 0u;

    arrowk_table_init(&tbl);
    build_all_types_batch(&b1, 17u, 1);
    build_all_types_batch(&b2, 9u, 2);
    CHECK(arrowk_table_add_batch(&tbl, &b1) == ARROWK_OK);
    CHECK(arrowk_table_add_batch(&tbl, &b2) == ARROWK_OK);
    CHECK(tbl.nbatches == 2u);
    CHECK(tbl.total_rows == 26u);

    /* IPC Stream */
    CHECK(arrowk_ipc_write_stream(&tbl, comp, &bytes, &blen) == ARROWK_OK);
    CHECK(bytes != NULL && blen > 16u);
    CHECK(arrowk_ipc_read_stream(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);

    /* Exhaustive truncation check on stream (every prefix must fail cleanly). */
    for (size_t cut = 0u; cut < blen; cut++) {
        arrowk_table_t bad;
        arrowk_err_t r = arrowk_ipc_read_stream(bytes, cut, 0u, &bad);
        if (r == ARROWK_OK) {
            /* Only valid if cut happens to land cleanly between messages after schema. */
            CHECK(bad.nbatches < tbl.nbatches || bad.total_rows == tbl.total_rows);
            arrowk_table_free(&bad);
        }
    }
    free(bytes);

    /* IPC File */
    bytes = NULL;
    blen = 0u;
    CHECK(arrowk_ipc_write_file(&tbl, comp, &bytes, &blen) == ARROWK_OK);
    CHECK(bytes != NULL && blen > 24u);
    CHECK(memcmp(bytes, "ARROW1\0\0", 8u) == 0);
    CHECK(memcmp(bytes + blen - 6u, "ARROW1", 6u) == 0);
    CHECK(arrowk_ipc_read_file(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);

    /* Every truncated prefix of an IPC file must fail cleanly. */
    for (size_t cut = 0u; cut < blen; cut++) {
        arrowk_table_t bad;
        CHECK(arrowk_ipc_read_file(bytes, cut, 0u, &bad) != ARROWK_OK);
    }

    /* Tiny max_bytes limit must reject with ARROWK_ERR_LIMIT. */
    CHECK(arrowk_ipc_read_file(bytes, blen, 16u, &out) == ARROWK_ERR_LIMIT);
    free(bytes);

    arrowk_table_free(&tbl);
}

static void test_table_ops(void)
{
    arrowk_table_t t1;
    arrowk_table_t t2;
    arrowk_table_t cat;
    arrowk_table_t sl;
    arrowk_table_t proj;
    arrowk_batch_t b1;
    arrowk_batch_t b2;
    uint32_t cols[3] = { 12u, 1u, 5u };

    arrowk_table_init(&t1);
    arrowk_table_init(&t2);
    build_all_types_batch(&b1, 11u, 3);
    build_all_types_batch(&b2, 7u, 4);
    CHECK(arrowk_table_add_batch(&t1, &b1) == ARROWK_OK);
    CHECK(arrowk_table_add_batch(&t2, &b2) == ARROWK_OK);

    CHECK(arrowk_table_concat(&t1, &t2, &cat) == ARROWK_OK);
    CHECK(cat.nbatches == 2u);
    CHECK(cat.total_rows == 18u);

    /* Slice crossing batch boundary at non-byte-aligned offset 5..14 (len 9). */
    CHECK(arrowk_table_slice(&cat, 5u, 9u, &sl) == ARROWK_OK);
    CHECK(sl.total_rows == 9u);
    CHECK(sl.nbatches == 2u);
    CHECK(sl.batches[0].nrows == 6u);
    CHECK(sl.batches[1].nrows == 3u);
    /* Verify BOOL bit at sliced row 0 matches original batch 0 row 5. */
    CHECK(arrowk_bitmap_get(sl.batches[0].cols[1].values, 0u) ==
        arrowk_bitmap_get(cat.batches[0].cols[1].values, 5u));
    /* Verify UTF8 at sliced row 0 matches original batch 0 row 5. */
    {
        const arrowk_array_t* orig = &cat.batches[0].cols[12];
        const arrowk_array_t* sliced = &sl.batches[0].cols[12];
        int32_t o0 = rd32(orig->offsets + 5u * 4u);
        int32_t o1 = rd32(orig->offsets + 6u * 4u);
        int32_t s0 = rd32(sliced->offsets);
        int32_t s1 = rd32(sliced->offsets + 4u);
        CHECK(s0 == 0 && (s1 - s0) == (o1 - o0));
        CHECK(memcmp(sliced->values, orig->values + o0, (size_t)(s1 - s0)) == 0);
    }

    /* Project columns [12, 1, 5]. */
    CHECK(arrowk_table_select(&sl, cols, 3u, &proj) == ARROWK_OK);
    CHECK(proj.schema.nfields == 3u);
    CHECK(strcmp(proj.schema.fields[0].name, "c_utf8") == 0);
    CHECK(strcmp(proj.schema.fields[1].name, "c_bool") == 0);
    CHECK(strcmp(proj.schema.fields[2].name, "c_i64") == 0);
    CHECK(proj.total_rows == 9u);

    arrowk_table_free(&proj);
    arrowk_table_free(&sl);
    arrowk_table_free(&cat);
    arrowk_table_free(&t1);
    arrowk_table_free(&t2);
}

static void test_empty_and_zero_row(void)
{
    arrowk_table_t tbl;
    arrowk_table_t out;
    arrowk_batch_t b0;
    uint8_t* bytes = NULL;
    size_t blen = 0u;

    /* Empty table (0 batches, non-empty schema). */
    arrowk_table_init(&tbl);
    CHECK(arrowk_schema_add(&tbl.schema, "id", ARROWK_INT64, 0, ARROWK_UNIT_SECOND, NULL) == ARROWK_OK);
    CHECK(arrowk_ipc_write_stream(&tbl, ARROWK_COMP_NONE, &bytes, &blen) == ARROWK_OK);
    CHECK(arrowk_ipc_read_stream(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);
    free(bytes);

    CHECK(arrowk_ipc_write_file(&tbl, ARROWK_COMP_NONE, &bytes, &blen) == ARROWK_OK);
    CHECK(arrowk_ipc_read_file(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);
    free(bytes);
    arrowk_table_free(&tbl);

    /* Table with one 0-row batch across all 20 columns. */
    arrowk_table_init(&tbl);
    build_all_types_batch(&b0, 0u, 0);
    CHECK(arrowk_table_add_batch(&tbl, &b0) == ARROWK_OK);
    CHECK(arrowk_ipc_write_stream(&tbl, ARROWK_COMP_LZ4_FRAME, &bytes, &blen) == ARROWK_OK);
    CHECK(arrowk_ipc_read_stream(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);
    free(bytes);

    CHECK(arrowk_ipc_write_file(&tbl, ARROWK_COMP_LZ4_FRAME, &bytes, &blen) == ARROWK_OK);
    CHECK(arrowk_ipc_read_file(bytes, blen, 0u, &out) == ARROWK_OK);
    assert_table_equal(&tbl, &out);
    arrowk_table_free(&out);
    free(bytes);
    arrowk_table_free(&tbl);
}

static void test_malformed_inputs(void)
{
    arrowk_table_t out;
    uint8_t garbage[32];
    uint8_t bad_file[32];

    memset(garbage, 0xaa, sizeof(garbage));
    CHECK(arrowk_ipc_read_stream(garbage, 0u, 0u, &out) == ARROWK_ERR_PROTO);
    CHECK(arrowk_ipc_read_stream(garbage, sizeof(garbage), 0u, &out) != ARROWK_OK);
    CHECK(arrowk_ipc_read_file(garbage, sizeof(garbage), 0u, &out) == ARROWK_ERR_PROTO);

    /* Valid magic but negative / huge footer length. */
    memset(bad_file, 0, sizeof(bad_file));
    memcpy(bad_file, "ARROW1", 6u);
    memcpy(bad_file + sizeof(bad_file) - 6u, "ARROW1", 6u);
    wr32(bad_file + sizeof(bad_file) - 10u, -4);
    CHECK(arrowk_ipc_read_file(bad_file, sizeof(bad_file), 0u, &out) == ARROWK_ERR_PROTO);
    wr32(bad_file + sizeof(bad_file) - 10u, 9999);
    CHECK(arrowk_ipc_read_file(bad_file, sizeof(bad_file), 0u, &out) == ARROWK_ERR_PROTO);

    /* Invalid FlatBuffers root offset in stream. */
    {
        uint8_t bad_msg[16] = {
            0xff, 0xff, 0xff, 0xff, 8, 0, 0, 0,
            0xff, 0x00, 0x00, 0x00, 0, 0, 0, 0
        };
        CHECK(arrowk_ipc_read_stream(bad_msg, sizeof(bad_msg), 0u, &out) == ARROWK_ERR_PROTO);
    }

    /* LZ4_FRAME zip-bomb: patch uncompressed length header to 0 so o.limit must NOT become 1 GiB. */
    {
        arrowk_table_t tbl;
        arrowk_batch_t b0;
        uint8_t* bytes = NULL;
        size_t blen = 0u;
        size_t p;
        int patched = 0;

        arrowk_table_init(&tbl);
        build_all_types_batch(&b0, 8u, 0);
        CHECK(arrowk_table_add_batch(&tbl, &b0) == ARROWK_OK);
        CHECK(arrowk_ipc_write_stream(&tbl, ARROWK_COMP_LZ4_FRAME, &bytes, &blen) == ARROWK_OK);
        /* Find LZ4 frame magic 0x04 0x22 0x4D 0x18 preceded by 8-byte uncompressed length. */
        for (p = 8u; p + 4u <= blen; p++) {
            if (bytes[p] == 0x04u && bytes[p + 1u] == 0x22u && bytes[p + 2u] == 0x4du && bytes[p + 3u] == 0x18u) {
                memset(bytes + p - 8u, 0, 8u);
                patched = 1;
                break;
            }
        }
        CHECK(patched == 1);
        {
            arrowk_err_t rc = arrowk_ipc_read_stream(bytes, blen, 4096u, &out);
            CHECK(rc == ARROWK_ERR_LIMIT || rc == ARROWK_ERR_COMPRESS);
        }
        free(bytes);
        arrowk_table_free(&tbl);
    }
}

int main(void)
{
    test_helpers();
    test_ipc_roundtrip(ARROWK_COMP_NONE);
    test_ipc_roundtrip(ARROWK_COMP_LZ4_FRAME);
#if defined(CONFIG_ZSTD)
    test_ipc_roundtrip(ARROWK_COMP_ZSTD);
#endif
    test_table_ops();
    test_empty_and_zero_row();
    test_malformed_inputs();
    printf("test_arrowk_core: ALL PASSED\n");
    return 0;
}
