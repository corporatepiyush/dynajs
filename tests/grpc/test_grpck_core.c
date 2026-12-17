#include "grpck/grpck.h"
#include "dyn-simdk.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_status_helpers(void)
{
    assert(strcmp(grpck_status_name(GRPCK_STATUS_OK), "OK") == 0);
    assert(strcmp(grpck_status_name(GRPCK_STATUS_UNAUTHENTICATED), "UNAUTHENTICATED") == 0);
    assert(strcmp(grpck_status_name(-1), "UNKNOWN") == 0);
    assert(strcmp(grpck_status_name(99), "UNKNOWN") == 0);

    assert(grpck_http_to_status(400) == GRPCK_STATUS_INTERNAL);
    assert(grpck_http_to_status(401) == GRPCK_STATUS_UNAUTHENTICATED);
    assert(grpck_http_to_status(403) == GRPCK_STATUS_PERMISSION_DENIED);
    assert(grpck_http_to_status(404) == GRPCK_STATUS_UNIMPLEMENTED);
    assert(grpck_http_to_status(429) == GRPCK_STATUS_UNAVAILABLE);
    assert(grpck_http_to_status(502) == GRPCK_STATUS_UNAVAILABLE);
    assert(grpck_http_to_status(503) == GRPCK_STATUS_UNAVAILABLE);
    assert(grpck_http_to_status(504) == GRPCK_STATUS_UNAVAILABLE);
    assert(grpck_http_to_status(500) == GRPCK_STATUS_UNKNOWN);

    assert(grpck_rst_to_status(GRPCK_H2_REFUSED_STREAM) == GRPCK_STATUS_UNAVAILABLE);
    assert(grpck_rst_to_status(GRPCK_H2_CANCEL) == GRPCK_STATUS_CANCELLED);
    assert(grpck_rst_to_status(GRPCK_H2_ENHANCE_YOUR_CALM) == GRPCK_STATUS_RESOURCE_EXHAUSTED);
    assert(grpck_rst_to_status(GRPCK_H2_INADEQUATE_SECURITY) == GRPCK_STATUS_PERMISSION_DENIED);
    assert(grpck_rst_to_status(GRPCK_H2_PROTOCOL_ERROR) == GRPCK_STATUS_INTERNAL);
    assert(grpck_rst_to_status(GRPCK_H2_NO_ERROR) == GRPCK_STATUS_INTERNAL);
}

static void test_hpack_integers(void)
{
    grpck_buf_t b;
    uint64_t val = 0;
    size_t consumed = 0;

    grpck_buf_init(&b);

    /* RFC 7541 C.1.1: 10 with 5-bit prefix */
    assert(grpck_hpack_int_encode(&b, 0x00u, 5u, 10u) == GRPCK_OK);
    assert(b.len == 1u && b.p[0] == 10u);
    assert(grpck_hpack_int_decode(b.p, b.len, 5u, &val, &consumed) == GRPCK_OK);
    assert(val == 10u && consumed == 1u);

    /* RFC 7541 C.1.2: 1337 with 5-bit prefix -> 0x1f 0x9a 0x0a */
    grpck_buf_reset(&b);
    assert(grpck_hpack_int_encode(&b, 0x00u, 5u, 1337u) == GRPCK_OK);
    assert(b.len == 3u && b.p[0] == 0x1fu && b.p[1] == 0x9au && b.p[2] == 0x0au);
    assert(grpck_hpack_int_decode(b.p, b.len, 5u, &val, &consumed) == GRPCK_OK);
    assert(val == 1337u && consumed == 3u);

    /* RFC 7541 C.1.3: 42 with 8-bit prefix */
    grpck_buf_reset(&b);
    assert(grpck_hpack_int_encode(&b, 0x00u, 8u, 42u) == GRPCK_OK);
    assert(b.len == 1u && b.p[0] == 42u);
    assert(grpck_hpack_int_decode(b.p, b.len, 8u, &val, &consumed) == GRPCK_OK);
    assert(val == 42u && consumed == 1u);

    /* Truncated continuation */
    {
        const uint8_t trunc[2] = { 0x1fu, 0x80u };
        assert(grpck_hpack_int_decode(trunc, 2u, 5u, &val, &consumed) == GRPCK_ERR_HPACK);
    }

    /* Overflow */
    {
        const uint8_t ovf[12] = {
            0x1fu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x02u, 0x00u
        };
        assert(grpck_hpack_int_decode(ovf, sizeof(ovf), 5u, &val, &consumed) == GRPCK_ERR_OVERFLOW);
    }

    grpck_buf_free(&b);
}

static void test_hpack_huffman(void)
{
    grpck_buf_t enc;
    grpck_buf_t dec;
    uint8_t all_bytes[256];
    size_t i;

    grpck_buf_init(&enc);
    grpck_buf_init(&dec);

    /* RFC 7541 C.4.1: "www.example.com" */
    {
        const uint8_t wire[] = {
            0xf1u, 0xe3u, 0xc2u, 0xe5u, 0xf2u, 0x3au, 0x6bu, 0xa0u,
            0xabu, 0x90u, 0xf4u, 0xffu
        };
        assert(grpck_hpack_huffman_decode(wire, sizeof(wire), &dec) == GRPCK_OK);
        assert(dec.len == 15u && memcmp(dec.p, "www.example.com", 15u) == 0);

        assert(grpck_hpack_huffman_encode((const uint8_t*)"www.example.com", 15u, &enc) == GRPCK_OK);
        assert(enc.len == sizeof(wire) && memcmp(enc.p, wire, sizeof(wire)) == 0);
    }

    /* RFC 7541 C.4.2: "no-cache" */
    {
        const uint8_t wire[] = { 0xa8u, 0xebu, 0x10u, 0x64u, 0x9cu, 0xbfu };
        grpck_buf_reset(&dec);
        assert(grpck_hpack_huffman_decode(wire, sizeof(wire), &dec) == GRPCK_OK);
        assert(dec.len == 8u && memcmp(dec.p, "no-cache", 8u) == 0);
    }

    /* Roundtrip all 256 byte values */
    for (i = 0; i < 256u; i++)
        all_bytes[i] = (uint8_t)i;
    grpck_buf_reset(&enc);
    grpck_buf_reset(&dec);
    assert(grpck_hpack_huffman_encode(all_bytes, 256u, &enc) == GRPCK_OK);
    assert(grpck_hpack_huffman_decode(enc.p, enc.len, &dec) == GRPCK_OK);
    assert(dec.len == 256u && memcmp(dec.p, all_bytes, 256u) == 0);

    /* Reject > 7-bit EOS padding (0xff alone = 8 bits of 1s) */
    {
        const uint8_t bad_pad1[] = { 0xffu };
        grpck_buf_reset(&dec);
        assert(grpck_hpack_huffman_decode(bad_pad1, sizeof(bad_pad1), &dec) == GRPCK_ERR_HPACK);
    }

    /* Reject non-all-1s padding */
    {
        const uint8_t bad_pad2[] = {
            0xf1u, 0xe3u, 0xc2u, 0xe5u, 0xf2u, 0x3au, 0x6bu, 0xa0u,
            0xabu, 0x90u, 0xf4u, 0xfeu
        };
        grpck_buf_reset(&dec);
        assert(grpck_hpack_huffman_decode(bad_pad2, sizeof(bad_pad2), &dec) == GRPCK_ERR_HPACK);
    }

    /* Reject explicit EOS symbol 256 (30 ones) */
    {
        const uint8_t bad_eos[] = { 0xffu, 0xffu, 0xffu, 0xffu };
        grpck_buf_reset(&dec);
        assert(grpck_hpack_huffman_decode(bad_eos, sizeof(bad_eos), &dec) == GRPCK_ERR_HPACK);
    }

    grpck_buf_free(&enc);
    grpck_buf_free(&dec);
}

static void test_hpack_rfc_vectors_and_limits(void)
{
    grpck_hpack_t dec_tbl;
    grpck_hpack_t enc_tbl;
    grpck_hlist_t hl;
    grpck_buf_t wire;

    grpck_hpack_init(&dec_tbl, 4096u);
    grpck_hpack_init(&enc_tbl, 4096u);
    grpck_hlist_init(&hl);
    grpck_buf_init(&wire);

    /* RFC 7541 C.4.1 (Huffman) */
    {
        const uint8_t req1[] = {
            0x82u, 0x86u, 0x84u, 0x41u, 0x8cu, 0xf1u, 0xe3u, 0xc2u,
            0xe5u, 0xf2u, 0x3au, 0x6bu, 0xa0u, 0xabu, 0x90u, 0xf4u, 0xffu
        };
        assert(grpck_hpack_decode(&dec_tbl, req1, sizeof(req1), 8192u, &hl) == GRPCK_OK);
        assert(hl.len == 4u);
        assert(strcmp(hl.items[0].name, ":method") == 0 && strcmp(hl.items[0].value, "GET") == 0);
        assert(strcmp(hl.items[1].name, ":scheme") == 0 && strcmp(hl.items[1].value, "http") == 0);
        assert(strcmp(hl.items[2].name, ":path") == 0 && strcmp(hl.items[2].value, "/") == 0);
        assert(strcmp(hl.items[3].name, ":authority") == 0
            && strcmp(hl.items[3].value, "www.example.com") == 0);
        assert(dec_tbl.count == 1u && dec_tbl.size == 57u);
    }

    /* RFC 7541 C.4.2 (uses dynamic index 62 + adds cache-control: no-cache) */
    {
        const uint8_t req2[] = {
            0x82u, 0x86u, 0x84u, 0xbeu, 0x58u, 0x86u, 0xa8u, 0xebu,
            0x10u, 0x64u, 0x9cu, 0xbfu
        };
        grpck_hlist_free(&hl);
        grpck_hlist_init(&hl);
        assert(grpck_hpack_decode(&dec_tbl, req2, sizeof(req2), 8192u, &hl) == GRPCK_OK);
        assert(hl.len == 5u);
        assert(strcmp(hl.items[3].name, ":authority") == 0
            && strcmp(hl.items[3].value, "www.example.com") == 0);
        assert(strcmp(hl.items[4].name, "cache-control") == 0
            && strcmp(hl.items[4].value, "no-cache") == 0);
        assert(dec_tbl.count == 2u && dec_tbl.size == 110u);
    }

    /* Dynamic table size update at start of block evicts oldest entry */
    {
        const uint8_t resize_blk[] = { 0x3fu, 0x20u }; /* 31 + 32 = 63 bytes */
        grpck_hlist_free(&hl);
        grpck_hlist_init(&hl);
        assert(grpck_hpack_decode(&dec_tbl, resize_blk, sizeof(resize_blk), 8192u, &hl) == GRPCK_OK);
        assert(dec_tbl.max_size == 63u);
        assert(dec_tbl.count == 1u && dec_tbl.size == 53u);
    }

    /* Reject dynamic table size update > settings_max_size */
    {
        const uint8_t too_big[] = { 0x3fu, 0xe2u, 0x1fu }; /* 31 + 98 + 3968 = 4097 */
        assert(grpck_hpack_decode(&dec_tbl, too_big, sizeof(too_big), 8192u, &hl) == GRPCK_ERR_HPACK);
    }

    /* Reject dynamic table size update AFTER a header field */
    {
        const uint8_t late_upd[] = { 0x82u, 0x20u };
        assert(grpck_hpack_decode(&dec_tbl, late_upd, sizeof(late_upd), 8192u, &hl) == GRPCK_ERR_HPACK);
    }

    /* HPACK bomb limit check */
    {
        const uint8_t bomb[] = { 0x82u, 0x82u, 0x82u, 0x82u }; /* 4 * (7+3+32) = 168 */
        grpck_hlist_free(&hl);
        grpck_hlist_init(&hl);
        assert(grpck_hpack_decode(&dec_tbl, bomb, sizeof(bomb), 100u, &hl) == GRPCK_ERR_LIMIT);
    }

    /* Encode + decode roundtrip for gRPC headers */
    {
        grpck_header_t hdrs[5] = {
            { ":method", 7, "POST", 4 },
            { ":scheme", 7, "https", 5 },
            { ":path", 5, "/echo.Echo/Say", 14 },
            { "content-type", 12, "application/grpc", 16 },
            { "x-custom", 8, "hello", 5 }
        };
        grpck_hpack_t d2;
        grpck_hpack_init(&d2, 4096u);
        grpck_buf_reset(&wire);
        grpck_hlist_free(&hl);
        grpck_hlist_init(&hl);
        assert(grpck_hpack_encode(&enc_tbl, hdrs, 5u, &wire) == GRPCK_OK);
        assert(grpck_hpack_decode(&d2, wire.p, wire.len, 8192u, &hl) == GRPCK_OK);
        assert(hl.len == 5u);
        assert(strcmp(hl.items[0].value, "POST") == 0);
        assert(strcmp(hl.items[2].value, "/echo.Echo/Say") == 0);
        assert(strcmp(hl.items[3].value, "application/grpc") == 0);
        assert(strcmp(hl.items[4].name, "x-custom") == 0 && strcmp(hl.items[4].value, "hello") == 0);
        grpck_hpack_free(&d2);
    }

    grpck_buf_free(&wire);
    grpck_hlist_free(&hl);
    grpck_hpack_free(&enc_tbl);
    grpck_hpack_free(&dec_tbl);
}

static void test_h2_framing_and_flow(void)
{
    grpck_buf_t b;
    grpck_h2_frame_t f;
    size_t consumed = 0;

    assert(strlen(GRPCK_H2_PREFACE) == GRPCK_H2_PREFACE_LEN);

    grpck_buf_init(&b);

    /* SETTINGS + ACK + PING + WINDOW_UPDATE + RST_STREAM + GOAWAY */
    {
        grpck_h2_setting_t sets[2] = {
            { GRPCK_H2_SET_ENABLE_PUSH, 0u },
            { GRPCK_H2_SET_MAX_FRAME_SIZE, 32768u }
        };
        const uint8_t ping_data[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        size_t off = 0u;

        assert(grpck_h2_write_settings(&b, sets, 2u) == GRPCK_OK);
        assert(grpck_h2_write_settings_ack(&b) == GRPCK_OK);
        assert(grpck_h2_write_ping(&b, 0u, ping_data) == GRPCK_OK);
        assert(grpck_h2_write_window_update(&b, 1u, 65536u) == GRPCK_OK);
        assert(grpck_h2_write_rst_stream(&b, 1u, GRPCK_H2_CANCEL) == GRPCK_OK);
        assert(grpck_h2_write_goaway(&b, 3u, GRPCK_H2_NO_ERROR,
            (const uint8_t*)"bye", 3u) == GRPCK_OK);

        /* Partial header returns GRPCK_MORE */
        assert(grpck_h2_frame_next(b.p, 4u, 16384u, &consumed, &f) == GRPCK_MORE);

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_SETTINGS && f.length == 12u && f.stream_id == 0u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_SETTINGS && f.flags == GRPCK_H2_FLAG_ACK && f.length == 0u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_PING && f.length == 8u && memcmp(f.payload, ping_data, 8u) == 0);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_WINDOW_UPDATE && f.stream_id == 1u && f.length == 4u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_RST_STREAM && f.stream_id == 1u && f.length == 4u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_GOAWAY && f.length == 11u && memcmp(f.payload + 8, "bye", 3u) == 0);
        off += consumed;
        assert(off == b.len);
    }

    /* Reserved MSB masking + max_frame_size enforcement */
    {
        uint8_t raw[11] = { 0, 0, 2, GRPCK_H2_DATA, 0, 0x80u, 0, 0, 5, 'a', 'b' };
        assert(grpck_h2_frame_next(raw, sizeof(raw), 1u, &consumed, &f) == GRPCK_ERR_FRAME_SIZE);
        assert(grpck_h2_frame_next(raw, sizeof(raw), 16384u, &consumed, &f) == GRPCK_OK);
        assert(f.stream_id == 5u && f.length == 2u);
    }

    /* HEADERS + CONTINUATION splitting */
    {
        uint8_t blk[25];
        size_t off = 0u;
        memset(blk, 'H', sizeof(blk));
        grpck_buf_reset(&b);
        assert(grpck_h2_write_headers(&b, 3u, 1u, blk, sizeof(blk), 10u) == GRPCK_OK);

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_HEADERS && f.flags == GRPCK_H2_FLAG_END_STREAM && f.length == 10u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_CONTINUATION && f.flags == 0u && f.length == 10u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_CONTINUATION && f.flags == GRPCK_H2_FLAG_END_HEADERS && f.length == 5u);
        off += consumed;
        assert(off == b.len);
    }

    /* DATA splitting */
    {
        uint8_t data[22];
        size_t off = 0u;
        memset(data, 'D', sizeof(data));
        grpck_buf_reset(&b);
        assert(grpck_h2_write_data(&b, 7u, 1u, data, sizeof(data), 10u) == GRPCK_OK);

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_DATA && f.flags == 0u && f.length == 10u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_DATA && f.flags == 0u && f.length == 10u);
        off += consumed;

        assert(grpck_h2_frame_next(b.p + off, b.len - off, 10u, &consumed, &f) == GRPCK_OK);
        assert(f.type == GRPCK_H2_DATA && f.flags == GRPCK_H2_FLAG_END_STREAM && f.length == 2u);
        off += consumed;
        assert(off == b.len);
    }

    /* Padding & PRIORITY stripping */
    {
        const uint8_t* stripped = NULL;
        size_t stripped_len = 0u;
        const uint8_t hdr_p[10] = { 2, 0, 0, 0, 1, 16, 'X', 'Y', 0, 0 };
        f.type = GRPCK_H2_HEADERS;
        f.flags = GRPCK_H2_FLAG_PADDED | GRPCK_H2_FLAG_PRIORITY;
        f.length = 10u;
        f.stream_id = 1u;
        f.payload = hdr_p;
        assert(grpck_h2_strip_padding(&f, &stripped, &stripped_len) == GRPCK_OK);
        assert(stripped_len == 2u && stripped[0] == 'X' && stripped[1] == 'Y');

        /* pad_len >= payload_len rejected */
        {
            const uint8_t bad_p[4] = { 4, 'a', 'b', 'c' };
            f.type = GRPCK_H2_DATA;
            f.flags = GRPCK_H2_FLAG_PADDED;
            f.length = 4u;
            f.payload = bad_p;
            assert(grpck_h2_strip_padding(&f, &stripped, &stripped_len) == GRPCK_ERR_PROTO);
        }
    }

    /* Flow-control window */
    {
        int64_t win = GRPCK_H2_DEFAULT_WINDOW_SIZE;
        assert(grpck_h2_window_add(&win, 0u) == GRPCK_ERR_FLOW);
        assert(grpck_h2_window_add(&win, 1000u) == GRPCK_OK);
        assert(win == 66535);
        assert(grpck_h2_window_add(&win, GRPCK_H2_MAX_WINDOW_SIZE) == GRPCK_ERR_FLOW);
        win = -100;
        assert(grpck_h2_window_add(&win, 100u) == GRPCK_OK && win == 0);
    }

    grpck_buf_free(&b);
}

static void test_lpm_and_compression(void)
{
    grpck_buf_t wire;
    grpck_lpm_stream_t st;
    uint8_t comp = 0;
    const uint8_t* payload = NULL;
    uint32_t mlen = 0;
    size_t consumed = 0;
    size_t i;

    grpck_buf_init(&wire);

    /* LPM encode/decode + limits + bad flag */
    assert(grpck_lpm_encode(&wire, 0u, (const uint8_t*)"hello", 5u, 1024u) == GRPCK_OK);
    assert(grpck_lpm_encode(&wire, 1u, (const uint8_t*)"world!", 6u, 1024u) == GRPCK_OK);
    assert(grpck_lpm_encode(&wire, 0u, (const uint8_t*)"too-long", 8u, 4u) == GRPCK_ERR_LIMIT);

    assert(grpck_lpm_decode_one(wire.p, 3u, 1024u, &comp, &payload, &mlen, &consumed) == GRPCK_MORE);
    assert(grpck_lpm_decode_one(wire.p, wire.len, 3u, &comp, &payload, &mlen, &consumed) == GRPCK_ERR_LIMIT);
    assert(grpck_lpm_decode_one(wire.p, wire.len, 1024u, &comp, &payload, &mlen, &consumed) == GRPCK_OK);
    assert(comp == 0u && mlen == 5u && memcmp(payload, "hello", 5u) == 0 && consumed == 10u);

    {
        const uint8_t bad_flag[5] = { 2u, 0, 0, 0, 0 };
        assert(grpck_lpm_decode_one(bad_flag, 5u, 1024u, &comp, &payload, &mlen, &consumed) == GRPCK_ERR_PROTO);
    }

    /* Incremental 1-byte-at-a-time stream reassembly */
    grpck_lpm_stream_init(&st, 1024u);
    {
        int got = 0;
        for (i = 0; i < wire.len; i++) {
            grpck_err_t r;
            assert(grpck_lpm_stream_push(&st, wire.p + i, 1u) == GRPCK_OK);
            r = grpck_lpm_stream_next(&st, &comp, &payload, &mlen);
            if (r == GRPCK_OK) {
                if (got == 0) {
                    assert(comp == 0u && mlen == 5u && memcmp(payload, "hello", 5u) == 0);
                } else {
                    assert(comp == 1u && mlen == 6u && memcmp(payload, "world!", 6u) == 0);
                }
                got++;
            } else {
                assert(r == GRPCK_MORE);
            }
        }
        assert(got == 2);
    }
    grpck_lpm_stream_free(&st);
    grpck_buf_free(&wire);

    /* Compression: identity, gzip, deflate + zip-bomb cap */
    {
        grpck_enc_t enc;
        uint8_t* raw = (uint8_t*)malloc(32768u);
        uint8_t* z = NULL;
        uint8_t* out = NULL;
        size_t zlen = 0u;
        size_t out_len = 0u;

        assert(raw != NULL);
        memset(raw, 'A', 32768u);

        assert(grpck_parse_encoding("identity", 8u, &enc) == GRPCK_OK && enc == GRPCK_ENC_IDENTITY);
        assert(grpck_parse_encoding("gzip", 4u, &enc) == GRPCK_OK && enc == GRPCK_ENC_GZIP);
        assert(grpck_parse_encoding("deflate", 7u, &enc) == GRPCK_OK && enc == GRPCK_ENC_DEFLATE);
        assert(grpck_parse_encoding("snappy", 6u, &enc) == GRPCK_ERR_UNIMPL);
        assert(grpck_parse_encoding("", 0u, &enc) == GRPCK_ERR_INVAL);

        /* gzip roundtrip + zip-bomb cap */
        assert(grpck_compress(GRPCK_ENC_GZIP, raw, 32768u, &z, &zlen) == GRPCK_OK);
        assert(zlen < 1024u);
        assert(grpck_decompress(GRPCK_ENC_GZIP, z, zlen, 1024u, &out, &out_len) == GRPCK_ERR_LIMIT);
        assert(grpck_decompress(GRPCK_ENC_GZIP, z, zlen, 65536u, &out, &out_len) == GRPCK_OK);
        assert(out_len == 32768u && memcmp(out, raw, 32768u) == 0);
        free(z);
        free(out);

        /* deflate roundtrip + zip-bomb cap */
        assert(grpck_compress(GRPCK_ENC_DEFLATE, raw, 32768u, &z, &zlen) == GRPCK_OK);
        assert(zlen < 1024u);
        assert(grpck_decompress(GRPCK_ENC_DEFLATE, z, zlen, 1024u, &out, &out_len) == GRPCK_ERR_LIMIT);
        assert(grpck_decompress(GRPCK_ENC_DEFLATE, z, zlen, 65536u, &out, &out_len) == GRPCK_OK);
        assert(out_len == 32768u && memcmp(out, raw, 32768u) == 0);
        free(z);
        free(out);

        /* corrupt data */
        {
            const uint8_t junk[4] = { 0x00u, 0x01u, 0x02u, 0x03u };
            assert(grpck_decompress(GRPCK_ENC_GZIP, junk, 4u, 1024u, &out, &out_len) == GRPCK_ERR_COMPRESS);
            assert(grpck_decompress(GRPCK_ENC_DEFLATE, junk, 4u, 1024u, &out, &out_len) == GRPCK_ERR_COMPRESS);
        }

        free(raw);
    }
}

static void test_timeout_msg_and_validators(void)
{
    char tbuf[16];
    size_t tlen = 0u;
    uint64_t ns = 0ULL;
    grpck_buf_t b1;
    grpck_buf_t b2;

    /* Timeout encode */
    assert(grpck_timeout_encode_ms(0ULL, tbuf, &tlen) == GRPCK_OK);
    assert(tlen == 2u && strcmp(tbuf, "0m") == 0);
    assert(grpck_timeout_encode_ms(5000ULL, tbuf, &tlen) == GRPCK_OK);
    assert(strcmp(tbuf, "5000m") == 0);
    assert(grpck_timeout_encode_ms(99999999ULL, tbuf, &tlen) == GRPCK_OK);
    assert(strcmp(tbuf, "99999999m") == 0);
    assert(grpck_timeout_encode_ms(100000000ULL, tbuf, &tlen) == GRPCK_OK);
    assert(strcmp(tbuf, "100000S") == 0);
    assert(grpck_timeout_encode_ms(UINT64_MAX, tbuf, &tlen) == GRPCK_OK);
    assert(strcmp(tbuf, "99999999H") == 0);

    /* Timeout decode + saturation + errors */
    assert(grpck_timeout_decode_ns("500n", 4u, &ns) == GRPCK_OK && ns == 500ULL);
    assert(grpck_timeout_decode_ns("10u", 3u, &ns) == GRPCK_OK && ns == 10000ULL);
    assert(grpck_timeout_decode_ns("250m", 4u, &ns) == GRPCK_OK && ns == 250000000ULL);
    assert(grpck_timeout_decode_ns("2S", 2u, &ns) == GRPCK_OK && ns == 2000000000ULL);
    assert(grpck_timeout_decode_ns("1M", 2u, &ns) == GRPCK_OK && ns == 60000000000ULL);
    assert(grpck_timeout_decode_ns("1H", 2u, &ns) == GRPCK_OK && ns == 3600000000000ULL);
    assert(grpck_timeout_decode_ns("99999999H", 9u, &ns) == GRPCK_OK && ns == UINT64_MAX);
    assert(grpck_timeout_decode_ns("", 0u, &ns) == GRPCK_ERR_PROTO);
    assert(grpck_timeout_decode_ns("5", 1u, &ns) == GRPCK_ERR_PROTO);
    assert(grpck_timeout_decode_ns("123456789S", 10u, &ns) == GRPCK_ERR_PROTO);
    assert(grpck_timeout_decode_ns("10X", 3u, &ns) == GRPCK_ERR_PROTO);
    assert(grpck_timeout_decode_ns("-5S", 3u, &ns) == GRPCK_ERR_PROTO);

    /* grpc-message percent-encoding */
    grpck_buf_init(&b1);
    grpck_buf_init(&b2);
    {
        const uint8_t msg[] = "err 100%\n\xc3\xa9";
        assert(grpck_msg_encode(msg, sizeof(msg) - 1u, &b1) == GRPCK_OK);
        assert(b1.len == 19u && memcmp(b1.p, "err 100%25%0A%C3%A9", 19u) == 0);
        assert(grpck_msg_decode(b1.p, b1.len, &b2) == GRPCK_OK);
        assert(b2.len == sizeof(msg) - 1u && memcmp(b2.p, msg, b2.len) == 0);

        /* Invalid % passes through literally */
        grpck_buf_reset(&b2);
        assert(grpck_msg_decode((const uint8_t*)"100% %ZZ %2", 11u, &b2) == GRPCK_OK);
        assert(b2.len == 11u && memcmp(b2.p, "100% %ZZ %2", 11u) == 0);
    }

    /* Path & metadata validators */
    assert(grpck_path_valid("/pkg.Svc/Method", 15u) == 1);
    assert(grpck_path_valid("pkg.Svc/Method", 14u) == 0);
    assert(grpck_path_valid("//Method", 8u) == 0);
    assert(grpck_path_valid("/Svc/", 5u) == 0);
    assert(grpck_path_valid("/Svc/M/Extra", 12u) == 0);
    assert(grpck_path_valid("/Svc/Met hod", 12u) == 0);
    assert(grpck_path_valid("/Svc/Met\0hod", 12u) == 0);

    assert(grpck_meta_key_valid("x-req_id.1", 10u) == 1);
    assert(grpck_meta_key_valid("X-Upper", 7u) == 0);
    assert(grpck_meta_key_valid("grpc-timeout", 12u) == 0);
    assert(grpck_meta_key_valid("", 0u) == 0);

    assert(grpck_meta_is_bin("trace-bin", 9u) == 1);
    assert(grpck_meta_is_bin("-bin", 4u) == 0);
    assert(grpck_meta_is_bin("trace", 5u) == 0);

    assert(grpck_meta_val_ascii_valid("hello world ~!", 14u) == 1);
    assert(grpck_meta_val_ascii_valid("bad\nval", 7u) == 0);
    assert(grpck_meta_val_ascii_valid("bad\x7f", 4u) == 0);

    /* Base64 padded and unpadded */
    {
        const uint8_t bin[5] = { 0xdeu, 0xadu, 0xbeu, 0xefu, 0x42u };
        grpck_buf_reset(&b1);
        grpck_buf_reset(&b2);
        assert(grpck_meta_b64_encode(bin, 5u, &b1) == GRPCK_OK);
        assert(b1.len == 8u && memcmp(b1.p, "3q2+70I=", 8u) == 0);
        assert(grpck_meta_b64_decode((const char*)b1.p, b1.len, &b2) == GRPCK_OK);
        assert(b2.len == 5u && memcmp(b2.p, bin, 5u) == 0);

        /* Unpadded */
        grpck_buf_reset(&b2);
        assert(grpck_meta_b64_decode("3q2+70I", 7u, &b2) == GRPCK_OK);
        assert(b2.len == 5u && memcmp(b2.p, bin, 5u) == 0);

        /* Reject bad length mod 4 == 1 */
        grpck_buf_reset(&b2);
        assert(grpck_meta_b64_decode("abcde", 5u, &b2) == GRPCK_ERR_PROTO);
    }

    grpck_buf_free(&b1);
    grpck_buf_free(&b2);
}

int main(void)
{
    simd_init();
    test_status_helpers();
    test_hpack_integers();
    test_hpack_huffman();
    test_hpack_rfc_vectors_and_limits();
    test_h2_framing_and_flow();
    test_lpm_and_compression();
    test_timeout_msg_and_validators();
    printf("test_grpck_core: all tests passed\n");
    return 0;
}
