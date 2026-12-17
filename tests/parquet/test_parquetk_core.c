#include "parquetk/parquetk.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_thrift_primitives(void)
{
    static const int64_t vals64[] = {
        0, -1, 1, -2, 2, 127, -128, 32767, -32768,
        INT32_MAX, INT32_MIN, INT64_MAX, INT64_MIN,
        0x123456789abcdefLL, -0x123456789abcdefLL
    };
    size_t i;

    for (i = 0; i < sizeof(vals64) / sizeof(vals64[0]); i++) {
        uint64_t zz = parquetk_zigzag_enc64(vals64[i]);
        int64_t dec = parquetk_zigzag_dec64(zz);
        uint8_t buf[10];
        size_t n = 0, c = 0;
        uint64_t u = 0;
        assert(dec == vals64[i]);
        assert(parquetk_varint_enc(zz, buf, &n) == PARQUETK_OK);
        assert(n >= 1u && n <= 10u);
        assert(parquetk_varint_dec(buf, n, &u, &c) == PARQUETK_OK);
        assert(u == zz && c == n);
    }

    {
        uint8_t buf[10];
        size_t n = 0, c = 0;
        uint64_t u = 0;
        assert(parquetk_varint_enc(UINT64_MAX, buf, &n) == PARQUETK_OK);
        assert(n == 10u);
        assert(parquetk_varint_dec(buf, n, &u, &c) == PARQUETK_OK);
        assert(u == UINT64_MAX && c == 10u);
        assert(parquetk_varint_dec(buf, n - 1u, &u, &c) == PARQUETK_ERR_PROTO);
        buf[9] = 2u;
        assert(parquetk_varint_dec(buf, 10u, &u, &c) == PARQUETK_ERR_OVERFLOW);
    }

    {
        parquetk_twriter_t w;
        parquetk_treader_t r;
        int16_t fid = 0;
        uint8_t ft = 0;
        int got_bool_t = 0, got_bool_f = 0, got_i16 = 0, got_i32 = 0, got_i64 = 0;
        int got_dbl = 0, got_str = 0, got_list = 0;

        parquetk_twriter_init(&w);
        assert(parquetk_twriter_struct_begin(&w) == PARQUETK_OK);
        assert(parquetk_twriter_field_bool(&w, 1, 1) == PARQUETK_OK);
        assert(parquetk_twriter_field_bool(&w, 2, 0) == PARQUETK_OK);
        assert(parquetk_twriter_field_i16(&w, 3, -1234) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&w, 25, -987654321) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&w, 26, 123456789012345LL) == PARQUETK_OK);
        assert(parquetk_twriter_field_double(&w, 27, 3.141592653589793) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&w, 28, "hello-thrift") == PARQUETK_OK);
        assert(parquetk_twriter_field_struct_begin(&w, 29) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&w, 1, "skip-me") == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&w, 2, -42) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&w) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&w, 30, PARQUETK_THRIFT_I32, 20u) == PARQUETK_OK);
        for (i = 0; i < 20u; i++)
            assert(parquetk_twriter_write_i32(&w, (int32_t)(i * 3u - 10u)) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&w) == PARQUETK_OK);

        parquetk_treader_init(&r, w.buf.p, w.buf.len);
        assert(parquetk_treader_struct_begin(&r) == PARQUETK_OK);
        for (;;) {
            assert(parquetk_treader_next_field(&r, &fid, &ft) == PARQUETK_OK);
            if (ft == PARQUETK_THRIFT_STOP)
                break;
            if (fid == 1) {
                assert(ft == PARQUETK_THRIFT_BOOL_TRUE);
                got_bool_t = 1;
            } else if (fid == 2) {
                assert(ft == PARQUETK_THRIFT_BOOL_FALSE);
                got_bool_f = 1;
            } else if (fid == 3) {
                int16_t v = 0;
                assert(parquetk_treader_read_i16(&r, &v) == PARQUETK_OK && v == -1234);
                got_i16 = 1;
            } else if (fid == 25) {
                int32_t v = 0;
                assert(parquetk_treader_read_i32(&r, &v) == PARQUETK_OK && v == -987654321);
                got_i32 = 1;
            } else if (fid == 26) {
                int64_t v = 0;
                assert(parquetk_treader_read_i64(&r, &v) == PARQUETK_OK && v == 123456789012345LL);
                got_i64 = 1;
            } else if (fid == 27) {
                double v = 0.0;
                assert(parquetk_treader_read_double(&r, &v) == PARQUETK_OK && fabs(v - 3.141592653589793) < 1e-12);
                got_dbl = 1;
            } else if (fid == 28) {
                const uint8_t* p = NULL;
                size_t n = 0;
                assert(parquetk_treader_read_binary(&r, &p, &n) == PARQUETK_OK);
                assert(n == 12u && memcmp(p, "hello-thrift", 12u) == 0);
                got_str = 1;
            } else if (fid == 29) {
                assert(parquetk_treader_skip(&r, ft) == PARQUETK_OK);
            } else if (fid == 30) {
                uint8_t et = 0;
                uint32_t cnt = 0, k;
                assert(parquetk_treader_read_list_hdr(&r, &et, &cnt) == PARQUETK_OK);
                assert(et == PARQUETK_THRIFT_I32 && cnt == 20u);
                for (k = 0; k < cnt; k++) {
                    int32_t v = 0;
                    assert(parquetk_treader_read_i32(&r, &v) == PARQUETK_OK);
                    assert(v == (int32_t)(k * 3u - 10u));
                }
                got_list = 1;
            } else {
                assert(0);
            }
        }
        assert(parquetk_treader_struct_end(&r) == PARQUETK_OK);
        assert(got_bool_t && got_bool_f && got_i16 && got_i32 && got_i64 && got_dbl && got_str && got_list);
        parquetk_twriter_free(&w);
    }

    {
        uint8_t deep[80];
        parquetk_treader_t r;
        memset(deep, 0x1c, 40u);
        memset(deep + 40u, 0x00, 40u);
        parquetk_treader_init(&r, deep, sizeof(deep));
        assert(parquetk_treader_skip(&r, PARQUETK_THRIFT_STRUCT) == PARQUETK_ERR_LIMIT);
    }
}

static void test_rle_hybrid(void)
{
    static const unsigned bws[] = { 0u, 1u, 2u, 3u, 7u, 8u, 16u, 32u };
    size_t bi;

    for (bi = 0; bi < sizeof(bws) / sizeof(bws[0]); bi++) {
        unsigned bw = bws[bi];
        uint32_t mask = (bw == 32u) ? 0xffffffffu : (bw == 0u ? 0u : ((1u << bw) - 1u));
        uint32_t in[103];
        uint32_t out[103];
        parquetk_buf_t enc;
        size_t i, consumed = 0;

        for (i = 0; i < 103u; i++) {
            if (i >= 10u && i < 35u)
                in[i] = 0x55555555u & mask;
            else if (i >= 60u && i < 90u)
                in[i] = 0xaaaaaaaau & mask;
            else
                in[i] = ((uint32_t)(i * 2654435761u)) & mask;
        }

        parquetk_buf_init(&enc);
        assert(parquetk_rle_encode(in, 103u, bw, &enc) == PARQUETK_OK);
        memset(out, 0xcc, sizeof(out));
        assert(parquetk_rle_decode(enc.p, enc.len, bw, out, 103u, &consumed) == PARQUETK_OK);
        assert(consumed == enc.len);
        for (i = 0; i < 103u; i++)
            assert(out[i] == in[i]);
        parquetk_buf_free(&enc);
    }

    {
        uint8_t bad_rle[] = { 0xfe, 0xff, 0xff, 0x0f, 0x01 };
        uint32_t out[4];
        size_t consumed = 0;
        assert(parquetk_rle_decode(bad_rle, sizeof(bad_rle), 8u, out, 4u, &consumed) == PARQUETK_ERR_PROTO);
    }
    {
        uint8_t bad_bp[] = { 0xff, 0xff, 0xff, 0x0f, 0x00 };
        uint32_t out[4];
        size_t consumed = 0;
        assert(parquetk_rle_decode(bad_bp, sizeof(bad_bp), 8u, out, 4u, &consumed) == PARQUETK_ERR_PROTO);
    }
}

static void put_varint(parquetk_buf_t* b, uint64_t u)
{
    uint8_t tmp[10];
    size_t n = 0;
    assert(parquetk_varint_enc(u, tmp, &n) == PARQUETK_OK);
    assert(parquetk_buf_put_bytes(b, tmp, n) == PARQUETK_OK);
}

static void test_delta_binary_packed(void)
{
    parquetk_buf_t b;
    int32_t out32[5];
    int64_t out64[5];
    size_t consumed = 0;
    uint8_t mb[4];

    parquetk_buf_init(&b);
    put_varint(&b, 128u);
    put_varint(&b, 4u);
    put_varint(&b, 5u);
    put_varint(&b, parquetk_zigzag_enc64(100));
    put_varint(&b, parquetk_zigzag_enc64(-5));
    assert(parquetk_buf_put_u8(&b, 1u) == PARQUETK_OK);
    assert(parquetk_buf_put_u8(&b, 0u) == PARQUETK_OK);
    assert(parquetk_buf_put_u8(&b, 0u) == PARQUETK_OK);
    assert(parquetk_buf_put_u8(&b, 0u) == PARQUETK_OK);
    memset(mb, 0, sizeof(mb));
    mb[0] = 0x0bu;
    assert(parquetk_buf_put_bytes(&b, mb, 4u) == PARQUETK_OK);

    assert(parquetk_delta_bp_decode_i32(b.p, b.len, out32, 5u, &consumed) == PARQUETK_OK);
    assert(consumed == b.len);
    assert(out32[0] == 100);
    assert(out32[1] == 96);
    assert(out32[2] == 92);
    assert(out32[3] == 87);
    assert(out32[4] == 83);

    assert(parquetk_delta_bp_decode_i64(b.p, b.len, out64, 5u, &consumed) == PARQUETK_OK);
    assert(out64[0] == 100 && out64[1] == 96 && out64[2] == 92 && out64[3] == 87 && out64[4] == 83);

    assert(parquetk_delta_bp_decode_i32(b.p, b.len - 1u, out32, 5u, &consumed) == PARQUETK_ERR_PROTO);
    assert(parquetk_delta_bp_decode_i32(b.p, b.len, out32, 6u, &consumed) == PARQUETK_ERR_PROTO);
    parquetk_buf_free(&b);
}

static void verify_roundtrip_all_types(parquetk_codec_t codec, int use_dict, uint32_t rg_size)
{
    enum { NROWS = 25, NCOLS = 8 };
    parquetk_col_schema_t schema[NCOLS];
    parquetk_col_data_t cols[NCOLS];
    uint8_t c_bool[NROWS];
    int32_t c_i32[NROWS];
    int64_t c_i64[NROWS];
    float c_f32[NROWS];
    double c_f64[NROWS];
    uint32_t c_str_off[NROWS + 1];
    parquetk_buf_t c_str_bytes;
    uint8_t c_uuid[NROWS * 16];
    int32_t c_req_i32[NROWS];
    uint8_t val_null[4];
    uint8_t* pq = NULL;
    size_t pq_len = 0;
    parquetk_write_opts_t wopts;
    parquetk_meta_t meta;
    parquetk_col_schema_t* r_schema = NULL;
    parquetk_col_data_t* r_cols = NULL;
    uint32_t r_ncols = 0;
    uint64_t r_nrows = 0;
    int i;

    memset(schema, 0, sizeof(schema));
    memset(cols, 0, sizeof(cols));
    memset(val_null, 0, sizeof(val_null));
    parquetk_buf_init(&c_str_bytes);
    c_str_off[0] = 0;

    for (i = 0; i < NROWS; i++) {
        int valid = (i % 4 != 0);
        parquetk_validity_set(val_null, (size_t)i, valid);
        c_bool[i] = (uint8_t)(i & 1);
        c_i32[i] = (i % 3 == 0) ? 42 : (i * 100 - 500);
        c_i64[i] = (i % 5 == 0) ? 9000000000000LL : ((int64_t)i * -1000000000LL);
        c_f32[i] = (float)i * 1.25f - 10.5f;
        c_f64[i] = (double)i * 3.14159 - 100.0;
        c_req_i32[i] = i * 7 - 3;
        memset(c_uuid + i * 16, (uint8_t)(i + 1), 16u);
        if (valid) {
            const char* s = (i % 2 == 0) ? "alpha" : ((i % 3 == 0) ? "" : "beta-gamma");
            size_t slen = strlen(s);
            assert(parquetk_buf_put_bytes(&c_str_bytes, s, slen) == PARQUETK_OK);
        }
        c_str_off[i + 1] = (uint32_t)c_str_bytes.len;
    }

    schema[0] = (parquetk_col_schema_t){ "b", PARQUETK_BOOL, PARQUETK_LOG_NONE, 0, 1 };
    schema[1] = (parquetk_col_schema_t){ "i32", PARQUETK_INT32, PARQUETK_LOG_DATE, 0, 1 };
    schema[2] = (parquetk_col_schema_t){ "i64", PARQUETK_INT64, PARQUETK_LOG_TIMESTAMP_US, 0, 1 };
    schema[3] = (parquetk_col_schema_t){ "f32", PARQUETK_FLOAT, PARQUETK_LOG_NONE, 0, 1 };
    schema[4] = (parquetk_col_schema_t){ "f64", PARQUETK_DOUBLE, PARQUETK_LOG_NONE, 0, 1 };
    schema[5] = (parquetk_col_schema_t){ "s", PARQUETK_BYTE_ARRAY, PARQUETK_LOG_UTF8, 0, 1 };
    schema[6] = (parquetk_col_schema_t){ "u", PARQUETK_FIXED_LEN_BYTE_ARRAY, PARQUETK_LOG_UUID, 16, 1 };
    schema[7] = (parquetk_col_schema_t){ "req", PARQUETK_INT32, PARQUETK_LOG_INT32, 0, 0 };

    cols[0].v.bools = c_bool; cols[0].validity = val_null; cols[0].nrows = NROWS;
    cols[1].v.i32 = c_i32; cols[1].validity = val_null; cols[1].nrows = NROWS;
    cols[2].v.i64 = c_i64; cols[2].validity = val_null; cols[2].nrows = NROWS;
    cols[3].v.f32 = c_f32; cols[3].validity = val_null; cols[3].nrows = NROWS;
    cols[4].v.f64 = c_f64; cols[4].validity = val_null; cols[4].nrows = NROWS;
    cols[5].offsets = c_str_off; cols[5].bytes = c_str_bytes.p; cols[5].bytes_len = c_str_bytes.len;
    cols[5].validity = val_null; cols[5].nrows = NROWS;
    cols[6].v.fixed = c_uuid; cols[6].validity = val_null; cols[6].nrows = NROWS;
    cols[7].v.i32 = c_req_i32; cols[7].nrows = NROWS;

    wopts.codec = codec;
    wopts.row_group_size = rg_size;
    wopts.use_dictionary = use_dict;

    assert(parquetk_write(schema, cols, NCOLS, NROWS, &wopts, &pq, &pq_len) == PARQUETK_OK);
    assert(pq_len >= 12u && memcmp(pq, "PAR1", 4u) == 0 && memcmp(pq + pq_len - 4u, "PAR1", 4u) == 0);

    assert(parquetk_read_metadata(pq, pq_len, &meta) == PARQUETK_OK);
    assert(meta.num_rows == NROWS);
    assert(meta.num_cols == NCOLS);
    assert(meta.schema[1].logical == PARQUETK_LOG_DATE);
    assert(meta.schema[2].logical == PARQUETK_LOG_TIMESTAMP_US);
    assert(meta.schema[5].logical == PARQUETK_LOG_UTF8);
    assert(meta.schema[6].logical == PARQUETK_LOG_UUID && meta.schema[6].fixed_len == 16);
    assert(meta.schema[7].nullable == 0);
    if (use_dict) {
        assert(meta.row_groups[0].cols[1].has_dict_page == 1);
        assert(meta.row_groups[0].cols[2].has_dict_page == 1);
        assert(meta.row_groups[0].cols[5].has_dict_page == 1);
    }
    parquetk_meta_free(&meta);

    assert(parquetk_read(pq, pq_len, NULL, &r_schema, &r_cols, &r_ncols, &r_nrows) == PARQUETK_OK);
    assert(r_ncols == NCOLS && r_nrows == NROWS);
    for (i = 0; i < NROWS; i++) {
        int valid = (i % 4 != 0);
        assert(parquetk_validity_get(r_cols[0].validity, (size_t)i) == valid);
        assert(r_cols[7].v.i32[i] == c_req_i32[i]);
        if (valid) {
            uint32_t s0 = c_str_off[i], e0 = c_str_off[i + 1];
            uint32_t s1 = r_cols[5].offsets[i], e1 = r_cols[5].offsets[i + 1];
            assert(r_cols[0].v.bools[i] == c_bool[i]);
            assert(r_cols[1].v.i32[i] == c_i32[i]);
            assert(r_cols[2].v.i64[i] == c_i64[i]);
            assert(r_cols[3].v.f32[i] == c_f32[i]);
            assert(r_cols[4].v.f64[i] == c_f64[i]);
            assert(e1 - s1 == e0 - s0);
            if (e0 > s0)
                assert(memcmp(r_cols[5].bytes + s1, c_str_bytes.p + s0, e0 - s0) == 0);
            assert(memcmp(r_cols[6].v.fixed + i * 16, c_uuid + i * 16, 16u) == 0);
        }
    }
    parquetk_table_free(r_schema, r_cols, r_ncols);

    if (rg_size == 7u) {
        const char* proj_cols[] = { "s", "req" };
        uint32_t rgs[] = { 1u, 3u };
        parquetk_read_opts_t ropts;
        memset(&ropts, 0, sizeof(ropts));
        ropts.columns = proj_cols;
        ropts.ncolumns = 2u;
        ropts.row_groups = rgs;
        ropts.nrow_groups = 2u;

        assert(parquetk_read(pq, pq_len, &ropts, &r_schema, &r_cols, &r_ncols, &r_nrows) == PARQUETK_OK);
        assert(r_ncols == 2u);
        assert(r_nrows == 11u);
        assert(strcmp(r_schema[0].name, "s") == 0);
        assert(strcmp(r_schema[1].name, "req") == 0);
        for (i = 0; i < 7; i++)
            assert(r_cols[1].v.i32[i] == c_req_i32[7 + i]);
        for (i = 0; i < 4; i++)
            assert(r_cols[1].v.i32[7 + i] == c_req_i32[21 + i]);
        parquetk_table_free(r_schema, r_cols, r_ncols);
    }

    {
        parquetk_read_opts_t ropts;
        memset(&ropts, 0, sizeof(ropts));
        ropts.max_bytes = 16u;
        assert(parquetk_read(pq, pq_len, &ropts, &r_schema, &r_cols, &r_ncols, &r_nrows) == PARQUETK_ERR_LIMIT);
    }

    free(pq);
    parquetk_buf_free(&c_str_bytes);
}

static void test_datapage_v2_read(void)
{
    parquetk_buf_t file, def_rle, vals;
    parquetk_twriter_t ph, fw;
    uint32_t defs[4] = { 1u, 0u, 1u, 1u };
    int32_t raw_vals[3] = { 10, 20, 30 };
    int64_t page_off;
    parquetk_col_schema_t* r_schema = NULL;
    parquetk_col_data_t* r_cols = NULL;
    uint32_t r_ncols = 0;
    uint64_t r_nrows = 0;

    parquetk_buf_init(&file);
    parquetk_buf_init(&def_rle);
    parquetk_buf_init(&vals);
    parquetk_twriter_init(&ph);
    parquetk_twriter_init(&fw);

    assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);
    page_off = (int64_t)file.len;

    assert(parquetk_rle_encode(defs, 4u, 1u, &def_rle) == PARQUETK_OK);
    assert(parquetk_plain_encode_i32(raw_vals, 3u, &vals) == PARQUETK_OK);

    assert(parquetk_twriter_struct_begin(&ph) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 1, 3) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 2, (int32_t)(def_rle.len + vals.len)) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 3, (int32_t)(def_rle.len + vals.len)) == PARQUETK_OK);
    assert(parquetk_twriter_field_struct_begin(&ph, 8) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 1, 4) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 2, 1) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 3, 4) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 4, PARQUETK_ENC_PLAIN) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 5, (int32_t)def_rle.len) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&ph, 6, 0) == PARQUETK_OK);
    assert(parquetk_twriter_field_bool(&ph, 7, 0) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);

    assert(parquetk_buf_put_bytes(&file, ph.buf.p, ph.buf.len) == PARQUETK_OK);
    assert(parquetk_buf_put_bytes(&file, def_rle.p, def_rle.len) == PARQUETK_OK);
    assert(parquetk_buf_put_bytes(&file, vals.p, vals.len) == PARQUETK_OK);

    assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 1, 2) == PARQUETK_OK);
    assert(parquetk_twriter_field_list_begin(&fw, 2, PARQUETK_THRIFT_STRUCT, 2u) == PARQUETK_OK);
    assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_str(&fw, 4, "schema") == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 5, 1) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 3, 1) == PARQUETK_OK);
    assert(parquetk_twriter_field_str(&fw, 4, "x") == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 3, 4) == PARQUETK_OK);
    assert(parquetk_twriter_field_list_begin(&fw, 4, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
    assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_list_begin(&fw, 1, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
    assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 2, page_off) == PARQUETK_OK);
    assert(parquetk_twriter_field_struct_begin(&fw, 3) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
    assert(parquetk_twriter_field_i32(&fw, 4, PARQUETK_CODEC_UNCOMPRESSED) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 5, 4) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 6, (int64_t)(file.len - 4u)) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 7, (int64_t)(file.len - 4u)) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 9, page_off) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 2, (int64_t)(file.len - 4u)) == PARQUETK_OK);
    assert(parquetk_twriter_field_i64(&fw, 3, 4) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
    assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);

    assert(parquetk_buf_put_bytes(&file, fw.buf.p, fw.buf.len) == PARQUETK_OK);
    assert(parquetk_buf_put_u32_le(&file, (uint32_t)fw.buf.len) == PARQUETK_OK);
    assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);

    assert(parquetk_read(file.p, file.len, NULL, &r_schema, &r_cols, &r_ncols, &r_nrows) == PARQUETK_OK);
    assert(r_ncols == 1u && r_nrows == 4u);
    assert(parquetk_validity_get(r_cols[0].validity, 0) == 1 && r_cols[0].v.i32[0] == 10);
    assert(parquetk_validity_get(r_cols[0].validity, 1) == 0);
    assert(parquetk_validity_get(r_cols[0].validity, 2) == 1 && r_cols[0].v.i32[2] == 20);
    assert(parquetk_validity_get(r_cols[0].validity, 3) == 1 && r_cols[0].v.i32[3] == 30);
    assert(r_cols[0].null_count == 1u);

    parquetk_table_free(r_schema, r_cols, r_ncols);
    parquetk_twriter_free(&fw);
    parquetk_twriter_free(&ph);
    parquetk_buf_free(&vals);
    parquetk_buf_free(&def_rle);
    parquetk_buf_free(&file);
}

static void test_malformed_files(void)
{
    parquetk_meta_t meta;
    parquetk_col_schema_t* sc = NULL;
    parquetk_col_data_t* cols = NULL;
    uint32_t nc = 0;
    uint64_t nr = 0;

    static const uint8_t bad_short[] = "PAR1";
    static const uint8_t bad_magic[] = "NOPE\0\0\0\0PAR1";
    static const uint8_t bad_flen[] = { 'P', 'A', 'R', '1', 0xff, 0xff, 0xff, 0x7f, 'P', 'A', 'R', '1' };

    assert(parquetk_read_metadata(bad_short, sizeof(bad_short) - 1u, &meta) == PARQUETK_ERR_PROTO);
    assert(parquetk_read_metadata(bad_magic, sizeof(bad_magic) - 1u, &meta) == PARQUETK_ERR_PROTO);
    assert(parquetk_read_metadata(bad_flen, sizeof(bad_flen), &meta) == PARQUETK_ERR_PROTO);
    assert(parquetk_read(bad_flen, sizeof(bad_flen), NULL, &sc, &cols, &nc, &nr) == PARQUETK_ERR_PROTO);

    /* Dictionary page claiming bogus num_values = 2000000000 with tiny payload must be rejected before malloc. */
    {
        parquetk_buf_t file;
        parquetk_twriter_t ph, fw;
        uint8_t dict_payload[8] = { 1, 0, 0, 0, 2, 0, 0, 0 };
        int64_t dict_off;
        parquetk_read_opts_t ropts;
        parquetk_err_t rc;

        parquetk_buf_init(&file);
        parquetk_twriter_init(&ph);
        parquetk_twriter_init(&fw);
        memset(&ropts, 0, sizeof(ropts));
        ropts.max_bytes = 65536u;

        assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);
        dict_off = (int64_t)file.len;
        /* PageHeader: type=DICTIONARY_PAGE(2), uncompressed=8, compressed=8, dictionary_page_header.num_values=2000000000 */
        assert(parquetk_twriter_struct_begin(&ph) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 1, 2) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 2, 8) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 3, 8) == PARQUETK_OK);
        assert(parquetk_twriter_field_struct_begin(&ph, 7) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 1, 2000000000) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 2, PARQUETK_ENC_PLAIN) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, ph.buf.p, ph.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, dict_payload, sizeof(dict_payload)) == PARQUETK_OK);

        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, 2) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 2, PARQUETK_THRIFT_STRUCT, 2u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&fw, 4, "schema") == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 5, 1) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 3, 0) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&fw, 4, "x") == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 3, 2) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 4, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 1, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 2, dict_off) == PARQUETK_OK);
        assert(parquetk_twriter_field_struct_begin(&fw, 3) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 4, PARQUETK_CODEC_UNCOMPRESSED) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 5, 2) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 6, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 7, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 9, dict_off) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 11, dict_off) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 2, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 3, 2) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);

        assert(parquetk_buf_put_bytes(&file, fw.buf.p, fw.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_u32_le(&file, (uint32_t)fw.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);

        rc = parquetk_read(file.p, file.len, &ropts, &sc, &cols, &nc, &nr);
        assert(rc == PARQUETK_ERR_PROTO || rc == PARQUETK_ERR_LIMIT);

        parquetk_twriter_free(&fw);
        parquetk_twriter_free(&ph);
        parquetk_buf_free(&file);
    }

    /* GZIP zip-bomb: page header claims uncompressed_size=0 while gzip expands to >0 bytes. */
    {
        parquetk_buf_t file;
        parquetk_twriter_t ph, fw;
        /* Valid gzip stream for 16 zero bytes. */
        static const uint8_t gz16[] = {
            0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
            0x63, 0x60, 0x18, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00
        };
        int64_t page_off;
        parquetk_read_opts_t ropts;
        parquetk_err_t rc;

        parquetk_buf_init(&file);
        parquetk_twriter_init(&ph);
        parquetk_twriter_init(&fw);
        memset(&ropts, 0, sizeof(ropts));
        ropts.max_bytes = 65536u;

        assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);
        page_off = (int64_t)file.len;
        assert(parquetk_twriter_struct_begin(&ph) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 1, 0) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 2, 0) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 3, (int32_t)sizeof(gz16)) == PARQUETK_OK);
        assert(parquetk_twriter_field_struct_begin(&ph, 5) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 1, 1) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 2, PARQUETK_ENC_PLAIN) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 3, PARQUETK_ENC_RLE) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&ph, 4, PARQUETK_ENC_RLE) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&ph) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, ph.buf.p, ph.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, gz16, sizeof(gz16)) == PARQUETK_OK);

        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, 2) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 2, PARQUETK_THRIFT_STRUCT, 2u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&fw, 4, "schema") == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 5, 1) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 3, 0) == PARQUETK_OK);
        assert(parquetk_twriter_field_str(&fw, 4, "x") == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 3, 1) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 4, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_list_begin(&fw, 1, PARQUETK_THRIFT_STRUCT, 1u) == PARQUETK_OK);
        assert(parquetk_twriter_struct_begin(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 2, page_off) == PARQUETK_OK);
        assert(parquetk_twriter_field_struct_begin(&fw, 3) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 1, PARQUETK_INT32) == PARQUETK_OK);
        assert(parquetk_twriter_field_i32(&fw, 4, PARQUETK_CODEC_GZIP) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 5, 1) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 6, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 7, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 9, page_off) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 2, (int64_t)(file.len - 4u)) == PARQUETK_OK);
        assert(parquetk_twriter_field_i64(&fw, 3, 1) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);
        assert(parquetk_twriter_struct_end(&fw) == PARQUETK_OK);

        assert(parquetk_buf_put_bytes(&file, fw.buf.p, fw.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_u32_le(&file, (uint32_t)fw.buf.len) == PARQUETK_OK);
        assert(parquetk_buf_put_bytes(&file, "PAR1", 4u) == PARQUETK_OK);

        rc = parquetk_read(file.p, file.len, &ropts, &sc, &cols, &nc, &nr);
        assert(rc == PARQUETK_ERR_LIMIT || rc == PARQUETK_ERR_PROTO || rc == PARQUETK_ERR_COMPRESS);

        parquetk_twriter_free(&fw);
        parquetk_twriter_free(&ph);
        parquetk_buf_free(&file);
    }
}

int main(void)
{
    test_thrift_primitives();
    test_rle_hybrid();
    test_delta_binary_packed();

    verify_roundtrip_all_types(PARQUETK_CODEC_UNCOMPRESSED, 0, 7u);
    verify_roundtrip_all_types(PARQUETK_CODEC_SNAPPY, 0, 7u);
    verify_roundtrip_all_types(PARQUETK_CODEC_GZIP, 0, 10u);
    verify_roundtrip_all_types(PARQUETK_CODEC_LZ4_RAW, 0, 7u);
    verify_roundtrip_all_types(PARQUETK_CODEC_SNAPPY, 1, 7u);
    verify_roundtrip_all_types(PARQUETK_CODEC_UNCOMPRESSED, 1, 64u);
#if defined(CONFIG_ZSTD)
    verify_roundtrip_all_types(PARQUETK_CODEC_ZSTD, 1, 7u);
#endif

    test_datapage_v2_read();
    test_malformed_files();

    printf("test_parquetk_core: ALL PASSED\n");
    return 0;
}
