#include "mysqlk/mysqlk.h"
#include "dyn-hash.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) {                                                              \
            g_pass++;                                                            \
        } else {                                                                 \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

static void test_lenenc(void)
{
    static const uint64_t vals[] = {
        0u, 1u, 250u, 251u, 252u, 65535u, 65536u, 0xffffffu, 0x1000000u, UINT64_MAX
    };
    mysqlk_buf_t b;
    mysqlk_buf_init(&b);

    for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++)
        CHECK(mysqlk_buf_put_lenenc_int(&b, vals[i]) == MYSQLK_OK);

    size_t pos = 0;
    for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++) {
        uint64_t v = 0;
        CHECK(mysqlk_read_lenenc_int(b.p, b.len, &pos, &v) == MYSQLK_OK);
        CHECK(v == vals[i]);
    }
    CHECK(pos == b.len);

    uint64_t dummy = 0;
    size_t p0 = 0;
    const uint8_t bad_null[1] = { 0xfbu };
    const uint8_t bad_ff[1] = { 0xffu };
    const uint8_t trunc_fc[2] = { 0xfcu, 0x01u };
    const uint8_t trunc_fd[3] = { 0xfdu, 0x01u, 0x02u };
    const uint8_t trunc_fe[8] = { 0xfeu, 1, 2, 3, 4, 5, 6, 7 };
    CHECK(mysqlk_read_lenenc_int(bad_null, 1, &p0, &dummy) == MYSQLK_ERR_PROTO);
    p0 = 0;
    CHECK(mysqlk_read_lenenc_int(bad_ff, 1, &p0, &dummy) == MYSQLK_ERR_PROTO);
    p0 = 0;
    CHECK(mysqlk_read_lenenc_int(trunc_fc, 2, &p0, &dummy) == MYSQLK_ERR_PROTO);
    p0 = 0;
    CHECK(mysqlk_read_lenenc_int(trunc_fd, 3, &p0, &dummy) == MYSQLK_ERR_PROTO);
    p0 = 0;
    CHECK(mysqlk_read_lenenc_int(trunc_fe, 8, &p0, &dummy) == MYSQLK_ERR_PROTO);

    mysqlk_str_t s = { NULL, 0 };
    int is_null = 0;
    p0 = 0;
    CHECK(mysqlk_read_lenenc_str(bad_null, 1, &p0, &s, &is_null) == MYSQLK_OK);
    CHECK(is_null == 1 && s.p == NULL && s.len == 0 && p0 == 1);
    p0 = 0;
    CHECK(mysqlk_read_lenenc_str(bad_null, 1, &p0, &s, NULL) == MYSQLK_ERR_PROTO);

    const uint8_t trunc_str[3] = { 0x05u, 'a', 'b' };
    p0 = 0;
    CHECK(mysqlk_read_lenenc_str(trunc_str, 3, &p0, &s, &is_null) == MYSQLK_ERR_PROTO);

    mysqlk_buf_free(&b);
}

static void test_packet_framing_and_multipkt(void)
{
    mysqlk_buf_t wire;
    mysqlk_buf_init(&wire);
    uint8_t seq = 0;
    const uint8_t msg[5] = { 'h', 'e', 'l', 'l', 'o' };

    CHECK(mysqlk_pkt_write(&wire, &seq, msg, sizeof msg) == MYSQLK_OK);
    CHECK(seq == 1);
    CHECK(wire.len == 9);

    size_t consumed = 0;
    uint8_t rseq = 99;
    const uint8_t* pl = NULL;
    size_t plen = 0;
    CHECK(mysqlk_pkt_next(wire.p, 3, &consumed, &rseq, &pl, &plen) == MYSQLK_MORE);
    CHECK(mysqlk_pkt_next(wire.p, 8, &consumed, &rseq, &pl, &plen) == MYSQLK_MORE);
    CHECK(mysqlk_pkt_next(wire.p, wire.len, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(consumed == 9 && rseq == 0 && plen == 5 && memcmp(pl, msg, 5) == 0);

    size_t big_len = (size_t)MYSQLK_MAX_PKT_PAYLOAD + 17u;
    uint8_t* big = (uint8_t*)malloc(big_len);
    CHECK(big != NULL);
    memset(big, 0x5au, big_len);
    big[0] = 0x11u;
    big[big_len - 1u] = 0x22u;

    mysqlk_buf_reset(&wire);
    seq = 7;
    CHECK(mysqlk_pkt_write(&wire, &seq, big, big_len) == MYSQLK_OK);
    CHECK(seq == 9);
    CHECK(wire.len == (4u + MYSQLK_MAX_PKT_PAYLOAD) + (4u + 17u));

    mysqlk_reasm_t reasm;
    mysqlk_reasm_init(&reasm, big_len + 1024u);

    size_t off = 0;
    const uint8_t* full = NULL;
    size_t full_len = 0;
    CHECK(mysqlk_pkt_next(wire.p + off, wire.len - off, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(rseq == 7 && plen == MYSQLK_MAX_PKT_PAYLOAD);
    CHECK(mysqlk_reasm_feed(&reasm, rseq, pl, plen, &full, &full_len) == MYSQLK_MORE);
    off += consumed;

    CHECK(mysqlk_pkt_next(wire.p + off, wire.len - off, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(rseq == 8 && plen == 17u);
    CHECK(mysqlk_reasm_feed(&reasm, rseq, pl, plen, &full, &full_len) == MYSQLK_OK);
    CHECK(full_len == big_len && full[0] == 0x11u && full[big_len - 1u] == 0x22u);

    mysqlk_buf_reset(&wire);
    seq = 0;
    CHECK(mysqlk_pkt_write(&wire, &seq, big, MYSQLK_MAX_PKT_PAYLOAD) == MYSQLK_OK);
    CHECK(seq == 2);
    CHECK(wire.len == (4u + MYSQLK_MAX_PKT_PAYLOAD) + 4u);

    off = 0;
    CHECK(mysqlk_pkt_next(wire.p + off, wire.len - off, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(mysqlk_reasm_feed(&reasm, rseq, pl, plen, &full, &full_len) == MYSQLK_MORE);
    off += consumed;
    CHECK(mysqlk_pkt_next(wire.p + off, wire.len - off, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(plen == 0 && rseq == 1);
    CHECK(mysqlk_reasm_feed(&reasm, rseq, pl, plen, &full, &full_len) == MYSQLK_OK);
    CHECK(full_len == MYSQLK_MAX_PKT_PAYLOAD);

    mysqlk_reasm_t lim;
    mysqlk_reasm_init(&lim, 100u);
    CHECK(mysqlk_reasm_feed(&lim, 0, big, 101u, &full, &full_len) == MYSQLK_ERR_LIMIT);
    mysqlk_reasm_free(&lim);

    CHECK(mysqlk_reasm_feed(&reasm, 0, big, MYSQLK_MAX_PKT_PAYLOAD, &full, &full_len) == MYSQLK_MORE);
    CHECK(mysqlk_reasm_feed(&reasm, 5, msg, 5, &full, &full_len) == MYSQLK_ERR_PROTO);

    mysqlk_reasm_free(&reasm);
    free(big);
    mysqlk_buf_free(&wire);
}

static void test_handshake_and_auth(void)
{
    mysqlk_buf_t hs;
    mysqlk_buf_init(&hs);
    const uint8_t s1[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t s2[13] = { 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 0 };
    uint32_t caps = MYSQLK_CAP_LONG_PASSWORD | MYSQLK_CAP_PROTOCOL_41 | MYSQLK_CAP_SECURE_CONN
        | MYSQLK_CAP_PLUGIN_AUTH | MYSQLK_CAP_DEPRECATE_EOF | MYSQLK_CAP_TRANSACTIONS;
    static const uint8_t z10[10] = { 0 };

    CHECK(mysqlk_buf_put_u8(&hs, 10u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&hs, "8.4.3", 6) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&hs, 42u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&hs, s1, 8) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&hs, 0u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&hs, (uint16_t)(caps & 0xffffu)) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&hs, MYSQLK_CHARSET_UTF8MB4_0900_AI_CI) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&hs, MYSQLK_STATUS_AUTOCOMMIT) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&hs, (uint16_t)(caps >> 16)) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&hs, 21u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&hs, z10, 10) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&hs, s2, 13) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&hs, "caching_sha2_password", 22) == MYSQLK_OK);

    mysqlk_handshake_t parsed;
    CHECK(mysqlk_parse_handshake(hs.p, hs.len, &parsed) == MYSQLK_OK);
    CHECK(parsed.protocol_version == 10u);
    CHECK(parsed.server_version.len == 5 && memcmp(parsed.server_version.p, "8.4.3", 5) == 0);
    CHECK(parsed.connection_id == 42u);
    CHECK(parsed.capabilities == caps);
    CHECK(parsed.charset == MYSQLK_CHARSET_UTF8MB4_0900_AI_CI);
    CHECK(parsed.status_flags == MYSQLK_STATUS_AUTOCOMMIT);
    CHECK(parsed.scramble_len == 20u);
    for (size_t i = 0; i < 20u; i++)
        CHECK(parsed.scramble[i] == (uint8_t)(i + 1u));
    CHECK(parsed.auth_plugin.len == 21u
        && memcmp(parsed.auth_plugin.p, "caching_sha2_password", 21) == 0);

    CHECK(mysqlk_parse_handshake(hs.p, 3, &parsed) == MYSQLK_ERR_PROTO);
    hs.p[0] = 9u;
    CHECK(mysqlk_parse_handshake(hs.p, hs.len, &parsed) == MYSQLK_ERR_PROTO);
    mysqlk_buf_free(&hs);

    const uint8_t pass[] = "secret";
    const uint8_t nonce[20] = {
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
        'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j'
    };

    uint8_t sha2_out[32];
    mysqlk_caching_sha2_scramble(pass, 6, nonce, sha2_out);
    uint8_t h1[32], h2[32], h3[32], c52[52], expect_sha2[32];
    dyn_sha256(pass, 6, h1);
    dyn_sha256(h1, 32, h2);
    memcpy(c52, h2, 32);
    memcpy(c52 + 32, nonce, 20);
    dyn_sha256(c52, 52, h3);
    for (size_t i = 0; i < 32; i++)
        expect_sha2[i] = (uint8_t)(h1[i] ^ h3[i]);
    CHECK(memcmp(sha2_out, expect_sha2, 32) == 0);

    uint8_t nat_out[20];
    mysqlk_native_scramble(pass, 6, nonce, nat_out);
    uint8_t n1[20], n2[20], n3[20], c40[40], expect_nat[20];
    dyn_sha1(pass, 6, n1);
    dyn_sha1(n1, 20, n2);
    memcpy(c40, nonce, 20);
    memcpy(c40 + 20, n2, 20);
    dyn_sha1(c40, 40, n3);
    for (size_t i = 0; i < 20; i++)
        expect_nat[i] = (uint8_t)(n1[i] ^ n3[i]);
    CHECK(memcmp(nat_out, expect_nat, 20) == 0);

    mysqlk_buf_t out;
    mysqlk_buf_init(&out);
    uint8_t seq = 1;
    CHECK(mysqlk_build_ssl_request(&out, &seq, caps, 0x01000000u, 255u) == MYSQLK_OK);
    CHECK(seq == 2 && out.len == 36);
    CHECK((out.p[4] | (out.p[5] << 8)) & MYSQLK_CAP_SSL);

    mysqlk_buf_reset(&out);
    seq = 1;
    CHECK(mysqlk_build_handshake_resp(&out, &seq, caps | MYSQLK_CAP_PLUGIN_AUTH_LENENC,
              0x01000000u, 255u, "root", sha2_out, 32, "mydb", "caching_sha2_password") == MYSQLK_OK);
    CHECK(seq == 2 && out.len > 40);

    mysqlk_buf_t sw;
    mysqlk_buf_init(&sw);
    CHECK(mysqlk_buf_put_u8(&sw, 0xfeu) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&sw, "mysql_native_password", 22) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&sw, nonce, 20) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&sw, 0u) == MYSQLK_OK);

    mysqlk_str_t pname = { NULL, 0 };
    uint8_t sw_scr[20];
    size_t sw_len = 0;
    CHECK(mysqlk_parse_auth_switch(sw.p, sw.len, &pname, sw_scr, &sw_len) == MYSQLK_OK);
    CHECK(pname.len == 21 && memcmp(pname.p, "mysql_native_password", 21) == 0);
    CHECK(sw_len == 20 && memcmp(sw_scr, nonce, 20) == 0);
    CHECK(mysqlk_parse_auth_switch(sw.p, 1, &pname, sw_scr, &sw_len) == MYSQLK_ERR_PROTO);

    mysqlk_buf_free(&sw);
    mysqlk_buf_free(&out);
}

static void test_ok_err_eof_col_stmt(void)
{
    uint32_t caps = MYSQLK_CAP_PROTOCOL_41 | MYSQLK_CAP_DEPRECATE_EOF | MYSQLK_CAP_TRANSACTIONS;

    const uint8_t ok_pkt[] = { 0x00, 0x03, 0x09, 0x02, 0x00, 0x01, 0x00, 'O', 'K' };
    mysqlk_ok_t ok;
    CHECK(mysqlk_parse_ok(ok_pkt, sizeof ok_pkt, caps, &ok) == MYSQLK_OK);
    CHECK(ok.affected_rows == 3 && ok.last_insert_id == 9 && ok.status_flags == 2 && ok.warnings == 1);
    CHECK(ok.info.len == 2 && memcmp(ok.info.p, "OK", 2) == 0);

    const uint8_t ok_fe[] = { 0xfe, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00 };
    CHECK(mysqlk_parse_ok(ok_fe, sizeof ok_fe, caps, &ok) == MYSQLK_OK);
    CHECK(mysqlk_parse_ok(ok_fe, sizeof ok_fe, MYSQLK_CAP_PROTOCOL_41, &ok) == MYSQLK_ERR_PROTO);

    const uint8_t err_pkt[] = { 0xff, 0x15, 0x04, '#', '2', '8', '0', '0', '0', 'A', 'c', 'c', 'e', 's', 's' };
    mysqlk_server_err_t serr;
    CHECK(mysqlk_parse_err(err_pkt, sizeof err_pkt, &serr) == MYSQLK_OK);
    CHECK(serr.code == 1045u);
    CHECK(strcmp(serr.sqlstate, "28000") == 0);
    CHECK(serr.message.len == 6 && memcmp(serr.message.p, "Access", 6) == 0);
    CHECK(mysqlk_parse_err(err_pkt, 2, &serr) == MYSQLK_ERR_PROTO);

    const uint8_t eof_pkt[] = { 0xfe, 0x02, 0x00, 0x0a, 0x00 };
    mysqlk_eof_t eof;
    CHECK(mysqlk_parse_eof(eof_pkt, sizeof eof_pkt, &eof) == MYSQLK_OK);
    CHECK(eof.warnings == 2 && eof.status_flags == 0x000a);
    CHECK(mysqlk_parse_eof(eof_pkt, 4, &eof) == MYSQLK_ERR_PROTO);

    mysqlk_buf_t colb;
    mysqlk_buf_init(&colb);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "def", 3) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "testdb", 6) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "users", 5) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "users", 5) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "id", 2) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&colb, "id", 2) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_int(&colb, 0x0cu) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&colb, 63u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&colb, 20u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&colb, MYSQLK_TYPE_LONGLONG) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&colb, MYSQLK_FLAG_UNSIGNED | MYSQLK_FLAG_PRI_KEY) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&colb, 0u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&colb, 0u) == MYSQLK_OK);

    mysqlk_col_t col;
    CHECK(mysqlk_parse_col_def(colb.p, colb.len, &col) == MYSQLK_OK);
    CHECK(col.schema.len == 6 && memcmp(col.schema.p, "testdb", 6) == 0);
    CHECK(col.name.len == 2 && memcmp(col.name.p, "id", 2) == 0);
    CHECK(col.charset == 63u && col.col_len == 20u && col.type == MYSQLK_TYPE_LONGLONG);
    CHECK(col.flags == (MYSQLK_FLAG_UNSIGNED | MYSQLK_FLAG_PRI_KEY));
    CHECK(mysqlk_parse_col_def(colb.p, colb.len - 1, &col) == MYSQLK_ERR_PROTO);
    mysqlk_buf_free(&colb);

    const uint8_t stmt_pkt[12] = { 0x00, 0x07, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x01, 0x00 };
    mysqlk_stmt_ok_t sok;
    CHECK(mysqlk_parse_stmt_prepare_ok(stmt_pkt, sizeof stmt_pkt, &sok) == MYSQLK_OK);
    CHECK(sok.stmt_id == 7u && sok.num_cols == 3u && sok.num_params == 2u && sok.warning_count == 1u);
    CHECK(mysqlk_parse_stmt_prepare_ok(stmt_pkt, 11, &sok) == MYSQLK_ERR_PROTO);
}

static void test_text_and_binary_rows(void)
{
    mysqlk_col_t tcols[3];
    memset(tcols, 0, sizeof tcols);
    tcols[0].type = MYSQLK_TYPE_LONG;
    tcols[1].type = MYSQLK_TYPE_VAR_STRING;
    tcols[2].type = MYSQLK_TYPE_BLOB;

    mysqlk_buf_t trow;
    mysqlk_buf_init(&trow);
    CHECK(mysqlk_buf_put_lenenc_bytes(&trow, "123", 3) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&trow, 0xfbu) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&trow, "xyz", 3) == MYSQLK_OK);

    mysqlk_cell_t tcells[3];
    CHECK(mysqlk_decode_text_row(trow.p, trow.len, tcols, 3, tcells) == MYSQLK_OK);
    CHECK(!tcells[0].is_null && tcells[0].v.str.len == 3 && memcmp(tcells[0].v.str.p, "123", 3) == 0);
    CHECK(tcells[1].is_null == 1);
    CHECK(!tcells[2].is_null && tcells[2].v.str.len == 3 && memcmp(tcells[2].v.str.p, "xyz", 3) == 0);

    CHECK(mysqlk_buf_put_u8(&trow, 0x00u) == MYSQLK_OK);
    CHECK(mysqlk_decode_text_row(trow.p, trow.len, tcols, 3, tcells) == MYSQLK_ERR_PROTO);
    mysqlk_buf_free(&trow);

    mysqlk_col_t bcols[18];
    memset(bcols, 0, sizeof bcols);
    bcols[0].type = MYSQLK_TYPE_TINY;
    bcols[1].type = MYSQLK_TYPE_TINY;
    bcols[1].flags = MYSQLK_FLAG_UNSIGNED;
    bcols[2].type = MYSQLK_TYPE_SHORT;
    bcols[3].type = MYSQLK_TYPE_SHORT;
    bcols[3].flags = MYSQLK_FLAG_UNSIGNED;
    bcols[4].type = MYSQLK_TYPE_LONG;
    bcols[5].type = MYSQLK_TYPE_LONG;
    bcols[5].flags = MYSQLK_FLAG_UNSIGNED;
    bcols[6].type = MYSQLK_TYPE_LONGLONG;
    bcols[7].type = MYSQLK_TYPE_LONGLONG;
    bcols[7].flags = MYSQLK_FLAG_UNSIGNED;
    bcols[8].type = MYSQLK_TYPE_FLOAT;
    bcols[9].type = MYSQLK_TYPE_DOUBLE;
    bcols[10].type = MYSQLK_TYPE_NEWDECIMAL;
    bcols[11].type = MYSQLK_TYPE_DATE;
    bcols[12].type = MYSQLK_TYPE_DATETIME;
    bcols[13].type = MYSQLK_TYPE_TIME;
    bcols[14].type = MYSQLK_TYPE_YEAR;
    bcols[15].type = MYSQLK_TYPE_JSON;
    bcols[16].type = MYSQLK_TYPE_BIT;
    bcols[17].type = MYSQLK_TYPE_BLOB;

    mysqlk_buf_t brow;
    mysqlk_buf_init(&brow);
    CHECK(mysqlk_buf_put_u8(&brow, 0x00u) == MYSQLK_OK);
    uint8_t bm[3] = { 0, 0, 0 };
    bm[(17u + 2u) >> 3] |= (uint8_t)(1u << ((17u + 2u) & 7u));
    CHECK(mysqlk_buf_put_bytes(&brow, bm, 3) == MYSQLK_OK);

    CHECK(mysqlk_buf_put_u8(&brow, (uint8_t)(int8_t)-5) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 250u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&brow, (uint16_t)(int16_t)-1000) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&brow, 60000u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&brow, (uint32_t)(int32_t)-100000) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&brow, 4000000000u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u64(&brow, (uint64_t)(int64_t)-9000000000000LL) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u64(&brow, 18000000000000000000ULL) == MYSQLK_OK);

    float f32 = 3.25f;
    double f64 = -123.456789;
    CHECK(mysqlk_buf_put_bytes(&brow, &f32, 4) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_bytes(&brow, &f64, 8) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&brow, "99.95", 5) == MYSQLK_OK);

    CHECK(mysqlk_buf_put_u8(&brow, 4u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&brow, 2026u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 12u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 16u) == MYSQLK_OK);

    CHECK(mysqlk_buf_put_u8(&brow, 11u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u16(&brow, 2026u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 12u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 16u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 15u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 30u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 45u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&brow, 123456u) == MYSQLK_OK);

    CHECK(mysqlk_buf_put_u8(&brow, 12u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 1u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&brow, 2u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 3u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 4u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u8(&brow, 5u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_u32(&brow, 789u) == MYSQLK_OK);

    CHECK(mysqlk_buf_put_u16(&brow, 2026u) == MYSQLK_OK);
    CHECK(mysqlk_buf_put_lenenc_bytes(&brow, "{\"a\":1}", 7) == MYSQLK_OK);
    const uint8_t bitval[1] = { 0x05u };
    CHECK(mysqlk_buf_put_lenenc_bytes(&brow, bitval, 1) == MYSQLK_OK);

    mysqlk_cell_t bcells[18];
    CHECK(mysqlk_decode_bin_row(brow.p, brow.len, bcols, 18, bcells) == MYSQLK_OK);
    CHECK(bcells[0].v.i64 == -5);
    CHECK(bcells[1].v.u64 == 250u);
    CHECK(bcells[2].v.i64 == -1000);
    CHECK(bcells[3].v.u64 == 60000u);
    CHECK(bcells[4].v.i64 == -100000);
    CHECK(bcells[5].v.u64 == 4000000000u);
    CHECK(bcells[6].v.i64 == -9000000000000LL);
    CHECK(bcells[7].v.u64 == 18000000000000000000ULL);
    CHECK(fabsf(bcells[8].v.f32 - 3.25f) < 1e-6f);
    CHECK(fabs(bcells[9].v.f64 - (-123.456789)) < 1e-9);
    CHECK(bcells[10].v.str.len == 5 && memcmp(bcells[10].v.str.p, "99.95", 5) == 0);
    CHECK(bcells[14].v.u64 == 2026u);
    CHECK(bcells[15].v.str.len == 7 && memcmp(bcells[15].v.str.p, "{\"a\":1}", 7) == 0);
    CHECK(bcells[16].v.str.len == 1 && bcells[16].v.str.p[0] == 0x05u);
    CHECK(bcells[17].is_null == 1);

    char dtbuf[64];
    CHECK(mysqlk_format_datetime(&bcells[11].v.dt, MYSQLK_TYPE_DATE, dtbuf, sizeof dtbuf) == 10);
    CHECK(strcmp(dtbuf, "2026-12-16") == 0);
    CHECK(mysqlk_format_datetime(&bcells[12].v.dt, MYSQLK_TYPE_DATETIME, dtbuf, sizeof dtbuf) == 26);
    CHECK(strcmp(dtbuf, "2026-12-16T15:30:45.123456") == 0);
    CHECK(mysqlk_format_datetime(&bcells[13].v.dt, MYSQLK_TYPE_TIME, dtbuf, sizeof dtbuf) == 16);
    CHECK(strcmp(dtbuf, "-51:04:05.000789") == 0);
    CHECK(mysqlk_format_datetime(&bcells[12].v.dt, MYSQLK_TYPE_DATETIME, dtbuf, 5) == 0);

    CHECK(mysqlk_decode_bin_row(brow.p, brow.len - 1, bcols, 18, bcells) == MYSQLK_ERR_PROTO);
    mysqlk_buf_free(&brow);
}

static void test_stmt_execute(void)
{
    mysqlk_param_t params[7];
    memset(params, 0, sizeof params);
    params[0].kind = MYSQLK_PARAM_NULL;
    params[1].kind = MYSQLK_PARAM_INT64;
    params[1].v.i64 = -42;
    params[2].kind = MYSQLK_PARAM_UINT64;
    params[2].v.u64 = 18000000000000000000ULL;
    params[3].kind = MYSQLK_PARAM_DOUBLE;
    params[3].v.f64 = 2.5;
    params[4].kind = MYSQLK_PARAM_STRING;
    params[4].v.str.p = (const uint8_t*)"hi";
    params[4].v.str.len = 2;
    params[5].kind = MYSQLK_PARAM_BLOB;
    params[5].v.str.p = (const uint8_t*)"\x00\xff";
    params[5].v.str.len = 2;
    params[6].kind = MYSQLK_PARAM_DATETIME;
    params[6].v.dt.year = 2026;
    params[6].v.dt.month = 12;
    params[6].v.dt.day = 16;
    params[6].v.dt.hour = 9;
    params[6].v.dt.min = 8;
    params[6].v.dt.sec = 7;

    mysqlk_buf_t out;
    mysqlk_buf_init(&out);
    uint8_t seq = 0;
    CHECK(mysqlk_build_stmt_execute(&out, &seq, 99u, 0u, params, 7u) == MYSQLK_OK);
    CHECK(seq == 1);

    size_t consumed = 0;
    uint8_t rseq = 9;
    const uint8_t* pl = NULL;
    size_t plen = 0;
    CHECK(mysqlk_pkt_next(out.p, out.len, &consumed, &rseq, &pl, &plen) == MYSQLK_OK);
    CHECK(rseq == 0 && pl[0] == MYSQLK_COM_STMT_EXECUTE);
    CHECK(pl[1] == 99u && pl[10] == 0x01u && pl[11] == 0x01u);
    CHECK(pl[12] == MYSQLK_TYPE_NULL && pl[13] == 0x00u);
    CHECK(pl[14] == MYSQLK_TYPE_LONGLONG && pl[15] == 0x00u);
    CHECK(pl[16] == MYSQLK_TYPE_LONGLONG && pl[17] == 0x80u);

    mysqlk_buf_reset(&out);
    seq = 0;
    CHECK(mysqlk_build_stmt_execute(&out, &seq, 1u, 0u, NULL, 0u) == MYSQLK_OK);
    CHECK(out.len == 14u);
    mysqlk_buf_free(&out);
}

static void test_uri_parser(void)
{
    mysqlk_uri_t u;

    CHECK(mysqlk_parse_uri("mysql://alice:p%40ss%3A1@db.example.com:3307/appdb?charset=utf8mb4&connectTimeout=5000", &u) == MYSQLK_OK);
    CHECK(strcmp(u.user, "alice") == 0);
    CHECK(strcmp(u.password, "p@ss:1") == 0);
    CHECK(strcmp(u.host, "db.example.com") == 0);
    CHECK(u.port == 3307u);
    CHECK(strcmp(u.database, "appdb") == 0);
    CHECK(strcmp(u.charset, "utf8mb4") == 0);
    CHECK(u.connect_timeout_ms == 5000u);
    CHECK(u.tls == 0);
    mysqlk_uri_free(&u);

    CHECK(mysqlk_parse_uri("mysqls://[::1]:3308/test?ssl=verify_identity", &u) == MYSQLK_OK);
    CHECK(strcmp(u.host, "::1") == 0 && u.port == 3308u && u.tls == 1 && u.tls_verify == 1);
    mysqlk_uri_free(&u);

    CHECK(mysqlk_parse_uri("mysql://root@/?socket=%2Ftmp%2Fmysql.sock", &u) == MYSQLK_OK);
    CHECK(u.host == NULL && strcmp(u.user, "root") == 0 && strcmp(u.socket_path, "/tmp/mysql.sock") == 0);
    mysqlk_uri_free(&u);

    CHECK(mysqlk_parse_uri("postgres://localhost/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://localhost:0/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://localhost:70000/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://[::1/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://[]/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://user%00@localhost/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql://user%ZZ@localhost/db", &u) == MYSQLK_ERR_INVAL);
    CHECK(mysqlk_parse_uri("mysql:///db", &u) == MYSQLK_ERR_INVAL);
}

int main(void)
{
    test_lenenc();
    test_packet_framing_and_multipkt();
    test_handshake_and_auth();
    test_ok_err_eof_col_stmt();
    test_text_and_binary_rows();
    test_stmt_execute();
    test_uri_parser();

    printf("mysqlk_core: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
