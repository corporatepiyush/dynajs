#include "mqttk/mqttk.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_buf(void)
{
    mqttk_buf_t b;
    char big[65536];

    mqttk_buf_init(&b);
    assert(mqttk_buf_put_u8(&b, 0x12u) == MQTTK_OK);
    assert(mqttk_buf_put_u16be(&b, 0x3456u) == MQTTK_OK);
    assert(mqttk_buf_put_u32be(&b, 0x789abcdeu) == MQTTK_OK);
    assert(mqttk_buf_put_bytes(&b, "hi", 2u) == MQTTK_OK);
    assert(mqttk_buf_put_utf8(&b, "ok", 2u) == MQTTK_OK);
    assert(b.len == 13u);
    assert(b.p[0] == 0x12u);
    assert(b.p[1] == 0x34u && b.p[2] == 0x56u);
    assert(b.p[3] == 0x78u && b.p[4] == 0x9au && b.p[5] == 0xbcu && b.p[6] == 0xdeu);
    assert(memcmp(b.p + 7, "hi", 2u) == 0);
    assert(b.p[9] == 0x00u && b.p[10] == 0x02u && memcmp(b.p + 11, "ok", 2u) == 0);

    assert(mqttk_buf_put_utf8(&b, "a\0b", 3u) == MQTTK_ERR_INVAL);
    memset(big, 'x', sizeof(big));
    assert(mqttk_buf_put_utf8(&b, big, sizeof(big)) == MQTTK_ERR_INVAL);

    mqttk_buf_reset(&b);
    assert(b.len == 0u);
    mqttk_buf_free(&b);
    assert(b.p == NULL && b.cap == 0u);
}

static void test_vbi(void)
{
    static const struct {
        uint32_t v;
        size_t len;
        uint8_t bytes[4];
    } cases[] = {
        { 0u, 1u, { 0x00u, 0u, 0u, 0u } },
        { 127u, 1u, { 0x7fu, 0u, 0u, 0u } },
        { 128u, 2u, { 0x80u, 0x01u, 0u, 0u } },
        { 16383u, 2u, { 0xffu, 0x7fu, 0u, 0u } },
        { 16384u, 3u, { 0x80u, 0x80u, 0x01u, 0u } },
        { 2097151u, 3u, { 0xffu, 0xffu, 0x7fu, 0u } },
        { 2097152u, 4u, { 0x80u, 0x80u, 0x80u, 0x01u } },
        { 268435455u, 4u, { 0xffu, 0xffu, 0xffu, 0x7fu } }
    };
    size_t i;
    uint8_t enc[4];
    size_t enc_len = 0u;
    uint32_t dec_v = 0u;
    size_t consumed = 0u;
    static const uint8_t five_bytes[5] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x01u };
    static const uint8_t non_canon[2] = { 0x80u, 0x00u };
    static const uint8_t partial[3] = { 0x80u, 0x80u, 0x80u };

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert(mqttk_vbi_encode(cases[i].v, enc, &enc_len) == MQTTK_OK);
        assert(enc_len == cases[i].len);
        assert(memcmp(enc, cases[i].bytes, enc_len) == 0);

        assert(mqttk_vbi_decode(enc, enc_len, &dec_v, &consumed) == MQTTK_OK);
        assert(dec_v == cases[i].v);
        assert(consumed == enc_len);
    }

    assert(mqttk_vbi_encode(268435456u, enc, &enc_len) == MQTTK_ERR_OVERFLOW);
    assert(mqttk_vbi_encode(UINT32_MAX, enc, &enc_len) == MQTTK_ERR_OVERFLOW);
    assert(mqttk_vbi_decode(five_bytes, 5u, &dec_v, &consumed) == MQTTK_ERR_PROTO);
    assert(mqttk_vbi_decode(non_canon, 2u, &dec_v, &consumed) == MQTTK_ERR_PROTO);
    assert(mqttk_vbi_decode(NULL, 0u, &dec_v, &consumed) == MQTTK_MORE);
    assert(mqttk_vbi_decode(partial, 1u, &dec_v, &consumed) == MQTTK_MORE);
    assert(mqttk_vbi_decode(partial, 3u, &dec_v, &consumed) == MQTTK_MORE);
}

static void test_framing(void)
{
    mqttk_pkt_t pkt;
    size_t consumed = 0u;
    uint8_t bad_type[2] = { 0x00u, 0x00u };
    uint8_t bad_pubrel[2] = { (uint8_t)(MQTTK_PKT_PUBREL << 4), 0x00u };
    uint8_t bad_sub[2] = { (uint8_t)(MQTTK_PKT_SUBSCRIBE << 4), 0x00u };
    uint8_t bad_unsub[2] = { (uint8_t)(MQTTK_PKT_UNSUBSCRIBE << 4), 0x00u };
    uint8_t bad_ping[2] = { (uint8_t)((MQTTK_PKT_PINGREQ << 4) | 0x01u), 0x00u };
    uint8_t bad_qos3[2] = { (uint8_t)((MQTTK_PKT_PUBLISH << 4) | 0x06u), 0x00u };
    uint8_t bad_dup0[2] = { (uint8_t)((MQTTK_PKT_PUBLISH << 4) | 0x08u), 0x00u };
    uint8_t two_pings[4] = { 0xc0u, 0x00u, 0xd0u, 0x00u };

    assert(mqttk_pkt_next(bad_type, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_pubrel, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_sub, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_unsub, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_ping, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_qos3, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);
    assert(mqttk_pkt_next(bad_dup0, 2u, 0u, &consumed, &pkt) == MQTTK_ERR_PROTO);

    assert(mqttk_pkt_next(two_pings, 1u, 0u, &consumed, &pkt) == MQTTK_MORE);
    assert(mqttk_pkt_next(two_pings, 4u, 1u, &consumed, &pkt) == MQTTK_ERR_LIMIT);

    assert(mqttk_pkt_next(two_pings, 4u, 16u, &consumed, &pkt) == MQTTK_OK);
    assert(consumed == 2u && pkt.type == MQTTK_PKT_PINGREQ && pkt.body_len == 0u);
    assert(mqttk_pkt_next(two_pings + 2u, 2u, 16u, &consumed, &pkt) == MQTTK_OK);
    assert(consumed == 2u && pkt.type == MQTTK_PKT_PINGRESP && pkt.body_len == 0u);
}

static void test_topics(void)
{
    assert(mqttk_topic_name_valid("a/b/c", 5u) == 1);
    assert(mqttk_topic_name_valid("/", 1u) == 1);
    assert(mqttk_topic_name_valid("$SYS/broker", 11u) == 1);
    assert(mqttk_topic_name_valid("", 0u) == 0);
    assert(mqttk_topic_name_valid("a/+/c", 5u) == 0);
    assert(mqttk_topic_name_valid("a/#", 3u) == 0);
    assert(mqttk_topic_name_valid("a\0b", 3u) == 0);

    assert(mqttk_topic_filter_valid("#", 1u) == 1);
    assert(mqttk_topic_filter_valid("/#", 2u) == 1);
    assert(mqttk_topic_filter_valid("a/b/#", 5u) == 1);
    assert(mqttk_topic_filter_valid("+", 1u) == 1);
    assert(mqttk_topic_filter_valid("+/+", 3u) == 1);
    assert(mqttk_topic_filter_valid("/+", 2u) == 1);
    assert(mqttk_topic_filter_valid("a/+/b", 5u) == 1);
    assert(mqttk_topic_filter_valid("a/+/#", 5u) == 1);
    assert(mqttk_topic_filter_valid("", 0u) == 0);
    assert(mqttk_topic_filter_valid("#/a", 3u) == 0);
    assert(mqttk_topic_filter_valid("a#", 2u) == 0);
    assert(mqttk_topic_filter_valid("a/#/", 4u) == 0);
    assert(mqttk_topic_filter_valid("a+", 2u) == 0);
    assert(mqttk_topic_filter_valid("+a", 2u) == 0);
    assert(mqttk_topic_filter_valid("a/b+c", 5u) == 0);
    assert(mqttk_topic_filter_valid("a\0/#", 4u) == 0);

    assert(mqttk_topic_match("a/b", 3u, "a/b", 3u) == 1);
    assert(mqttk_topic_match("a/b", 3u, "a/B", 3u) == 0);
    assert(mqttk_topic_match("#", 1u, "a/b/c", 5u) == 1);
    assert(mqttk_topic_match("#", 1u, "/", 1u) == 1);

    assert(mqttk_topic_match("sport/tennis/player1/#", 22u, "sport/tennis/player1", 20u) == 1);
    assert(mqttk_topic_match("sport/tennis/player1/#", 22u, "sport/tennis/player1/", 21u) == 1);
    assert(mqttk_topic_match("sport/tennis/player1/#", 22u, "sport/tennis/player1/ranking", 28u) == 1);
    assert(mqttk_topic_match("sport/tennis/player1/#", 22u, "sport/tennis/player1/score/wimbledon", 36u) == 1);
    assert(mqttk_topic_match("sport/tennis/player1/#", 22u, "sport/tennis/player10", 21u) == 0);

    assert(mqttk_topic_match("sport/tennis/+", 14u, "sport/tennis/player1", 20u) == 1);
    assert(mqttk_topic_match("sport/tennis/+", 14u, "sport/tennis/", 13u) == 1);
    assert(mqttk_topic_match("sport/tennis/+", 14u, "sport/tennis", 12u) == 0);
    assert(mqttk_topic_match("sport/tennis/+", 14u, "sport/tennis/player1/ranking", 28u) == 0);

    assert(mqttk_topic_match("+/+", 3u, "/finance", 8u) == 1);
    assert(mqttk_topic_match("+/+", 3u, "/", 1u) == 1);
    assert(mqttk_topic_match("+/+", 3u, "finance", 7u) == 0);
    assert(mqttk_topic_match("/+", 2u, "/finance", 8u) == 1);
    assert(mqttk_topic_match("/+", 2u, "/", 1u) == 1);
    assert(mqttk_topic_match("/+", 2u, "finance", 7u) == 0);
    assert(mqttk_topic_match("+", 1u, "finance", 7u) == 1);
    assert(mqttk_topic_match("+", 1u, "/finance", 8u) == 0);

    assert(mqttk_topic_match("a/+/#", 5u, "a/", 2u) == 1);
    assert(mqttk_topic_match("a/+/#", 5u, "a/b", 3u) == 1);
    assert(mqttk_topic_match("a/+/#", 5u, "a/b/c", 5u) == 1);
    assert(mqttk_topic_match("a/+/#", 5u, "a", 1u) == 0);

    assert(mqttk_topic_match("#", 1u, "$SYS/monitor/Clients", 20u) == 0);
    assert(mqttk_topic_match("+/monitor/Clients", 17u, "$SYS/monitor/Clients", 20u) == 0);
    assert(mqttk_topic_match("+/#", 3u, "$SYS/monitor/Clients", 20u) == 0);
    assert(mqttk_topic_match("$SYS/#", 6u, "$SYS/monitor/Clients", 20u) == 1);
    assert(mqttk_topic_match("$SYS/monitor/+", 14u, "$SYS/monitor/Clients", 20u) == 1);
}

static void test_connect_connack(void)
{
    mqttk_buf_t b;
    mqttk_connect_opts_t opts;
    mqttk_pkt_t pkt;
    mqttk_connack_t ca;
    size_t consumed = 0u;
    uint8_t ca311[4] = { 0x20u, 0x02u, 0x01u, 0x00u };
    uint8_t ca311_bad[4] = { 0x20u, 0x02u, 0x02u, 0x00u };
    uint8_t ca50[] = {
        0x20u, 16u,
        0x01u, 0x00u,
        13u,
        0x13u, 0x00u, 0x3cu,
        0x27u, 0x00u, 0x01u, 0x00u, 0x00u,
        0x22u, 0x00u, 0x0au,
        0x24u, 0x01u
    };
    uint8_t ca50_zero_max[] = {
        0x20u, 8u,
        0x00u, 0x00u,
        5u,
        0x27u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    mqttk_buf_init(&b);
    memset(&opts, 0, sizeof(opts));
    opts.version = MQTTK_VER_311;
    opts.clean_session = 1u;
    opts.keep_alive = 60u;
    opts.client_id = "cid1";
    opts.client_id_len = 4u;
    opts.username = "usr";
    opts.username_len = 3u;
    opts.password = (const uint8_t*)"pw\0!";
    opts.password_len = 4u;
    opts.will_topic = "will/t";
    opts.will_topic_len = 6u;
    opts.will_payload = (const uint8_t*)"bye";
    opts.will_payload_len = 3u;
    opts.will_qos = 1u;
    opts.will_retain = 1u;

    assert(mqttk_encode_connect(&b, &opts) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(consumed == b.len && pkt.type == MQTTK_PKT_CONNECT && pkt.flags == 0u);
    assert(pkt.body[6] == 4u && pkt.body[7] == 0xeeu);

    opts.username = NULL;
    opts.username_len = 0u;
    assert(mqttk_encode_connect(&b, &opts) == MQTTK_ERR_INVAL);

    mqttk_buf_reset(&b);
    opts.version = MQTTK_VER_50;
    opts.session_expiry = 300u;
    opts.has_session_expiry = 1u;
    assert(mqttk_encode_connect(&b, &opts) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(consumed == b.len && pkt.body[6] == 5u);

    assert(mqttk_pkt_next(ca311, sizeof(ca311), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_connack(&pkt, MQTTK_VER_311, &ca) == MQTTK_OK);
    assert(ca.session_present == 1u && ca.reason_code == 0u);

    assert(mqttk_pkt_next(ca311_bad, sizeof(ca311_bad), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_connack(&pkt, MQTTK_VER_311, &ca) == MQTTK_ERR_PROTO);

    assert(mqttk_pkt_next(ca50, sizeof(ca50), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_connack(&pkt, MQTTK_VER_50, &ca) == MQTTK_OK);
    assert(ca.session_present == 1u && ca.reason_code == 0u);
    assert(ca.has_keep_alive == 1u && ca.keep_alive == 60u);
    assert(ca.has_max_pkt_size == 1u && ca.max_pkt_size == 65536u);
    assert(ca.has_topic_alias_max == 1u && ca.topic_alias_max == 10u);

    assert(mqttk_pkt_next(ca50_zero_max, sizeof(ca50_zero_max), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_connack(&pkt, MQTTK_VER_50, &ca) == MQTTK_ERR_PROTO);

    mqttk_buf_free(&b);
}

static void test_publish_roundtrip(void)
{
    static const uint8_t versions[2] = { MQTTK_VER_311, MQTTK_VER_50 };
    static const uint8_t payload[5] = { 'h', 'e', '\0', 'l', 'o' };
    size_t vi;
    uint8_t qos;
    mqttk_buf_t b;

    mqttk_buf_init(&b);
    for (vi = 0u; vi < 2u; vi++) {
        uint8_t ver = versions[vi];
        for (qos = 0u; qos <= 2u; qos++) {
            mqttk_publish_t in;
            mqttk_publish_t out;
            mqttk_pkt_t pkt;
            size_t consumed = 0u;

            memset(&in, 0, sizeof(in));
            in.topic = "sensors/temp";
            in.topic_len = 12u;
            in.payload = payload;
            in.payload_len = sizeof(payload);
            in.qos = qos;
            in.retain = (uint8_t)(qos == 1u ? 1u : 0u);
            in.dup = (uint8_t)(qos == 2u ? 1u : 0u);
            in.packet_id = (uint16_t)(qos > 0u ? (100u + qos) : 0u);
            if (ver == MQTTK_VER_50) {
                in.response_topic = "reply/1";
                in.response_topic_len = 7u;
                in.content_type = "application/octet-stream";
                in.content_type_len = 24u;
                in.message_expiry = 42u;
                in.has_message_expiry = 1u;
            }

            mqttk_buf_reset(&b);
            assert(mqttk_encode_publish(&b, ver, &in) == MQTTK_OK);
            assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
            assert(consumed == b.len && pkt.type == MQTTK_PKT_PUBLISH);
            assert(mqttk_decode_publish(&pkt, ver, &out) == MQTTK_OK);

            assert(out.topic_len == in.topic_len);
            assert(memcmp(out.topic, in.topic, in.topic_len) == 0);
            assert(out.payload_len == in.payload_len);
            assert(memcmp(out.payload, in.payload, in.payload_len) == 0);
            assert(out.qos == in.qos && out.retain == in.retain && out.dup == in.dup);
            assert(out.packet_id == in.packet_id);
            if (ver == MQTTK_VER_50) {
                assert(out.has_message_expiry == 1u && out.message_expiry == 42u);
                assert(out.response_topic_len == 7u && memcmp(out.response_topic, "reply/1", 7u) == 0);
                assert(out.content_type_len == 24u
                    && memcmp(out.content_type, "application/octet-stream", 24u) == 0);
            }
        }
    }
    mqttk_buf_free(&b);
}

static void test_acks_sub_unsub_ctrl(void)
{
    mqttk_buf_t b;
    mqttk_pkt_t pkt;
    mqttk_ack_t ack;
    mqttk_suback_t suback;
    mqttk_unsuback_t unsuback;
    size_t consumed = 0u;
    mqttk_sub_t subs[2] = {
        { "a/+", 3u, 1u },
        { "b/#", 3u, 2u }
    };
    mqttk_str_t unsubs[2] = {
        { "a/+", 3u },
        { "b/#", 3u }
    };
    uint8_t sa311[] = { 0x90u, 4u, 0x00u, 0x07u, 0x01u, 0x80u };
    uint8_t sa50[] = { 0x90u, 5u, 0x00u, 0x07u, 0x00u, 0x01u, 0x02u };
    uint8_t ua311[] = { 0xb0u, 2u, 0x00u, 0x08u };
    uint8_t ua50[] = { 0xb0u, 5u, 0x00u, 0x08u, 0x00u, 0x00u, 0x11u };

    mqttk_buf_init(&b);

    assert(mqttk_encode_puback(&b, MQTTK_VER_311, 11u, 0u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_ack(&pkt, MQTTK_VER_311, &ack) == MQTTK_OK);
    assert(ack.packet_id == 11u && ack.reason_code == 0u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_pubrec(&b, MQTTK_VER_50, 12u, 0x10u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_ack(&pkt, MQTTK_VER_50, &ack) == MQTTK_OK);
    assert(ack.packet_id == 12u && ack.reason_code == 0x10u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_pubrel(&b, MQTTK_VER_50, 13u, 0x92u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(pkt.flags == 0x02u);
    assert(mqttk_decode_ack(&pkt, MQTTK_VER_50, &ack) == MQTTK_OK);
    assert(ack.packet_id == 13u && ack.reason_code == 0x92u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_pubcomp(&b, MQTTK_VER_50, 14u, 0u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_ack(&pkt, MQTTK_VER_50, &ack) == MQTTK_OK);
    assert(ack.packet_id == 14u && ack.reason_code == 0u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_subscribe(&b, MQTTK_VER_311, 7u, subs, 2u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(pkt.type == MQTTK_PKT_SUBSCRIBE && pkt.flags == 0x02u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_subscribe(&b, MQTTK_VER_50, 7u, subs, 2u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(pkt.type == MQTTK_PKT_SUBSCRIBE && pkt.flags == 0x02u);

    assert(mqttk_pkt_next(sa311, sizeof(sa311), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_suback(&pkt, MQTTK_VER_311, &suback) == MQTTK_OK);
    assert(suback.packet_id == 7u && suback.count == 2u
        && suback.reason_codes[0] == 0x01u && suback.reason_codes[1] == 0x80u);

    assert(mqttk_pkt_next(sa50, sizeof(sa50), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_suback(&pkt, MQTTK_VER_50, &suback) == MQTTK_OK);
    assert(suback.packet_id == 7u && suback.count == 2u
        && suback.reason_codes[0] == 0x01u && suback.reason_codes[1] == 0x02u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_unsubscribe(&b, MQTTK_VER_311, 8u, unsubs, 2u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(pkt.type == MQTTK_PKT_UNSUBSCRIBE && pkt.flags == 0x02u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_unsubscribe(&b, MQTTK_VER_50, 8u, unsubs, 2u) == MQTTK_OK);
    assert(mqttk_pkt_next(b.p, b.len, 0u, &consumed, &pkt) == MQTTK_OK);
    assert(pkt.type == MQTTK_PKT_UNSUBSCRIBE && pkt.flags == 0x02u);

    assert(mqttk_pkt_next(ua311, sizeof(ua311), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_unsuback(&pkt, MQTTK_VER_311, &unsuback) == MQTTK_OK);
    assert(unsuback.packet_id == 8u && unsuback.count == 0u && unsuback.reason_codes == NULL);

    assert(mqttk_pkt_next(ua50, sizeof(ua50), 0u, &consumed, &pkt) == MQTTK_OK);
    assert(mqttk_decode_unsuback(&pkt, MQTTK_VER_50, &unsuback) == MQTTK_OK);
    assert(unsuback.packet_id == 8u && unsuback.count == 2u
        && unsuback.reason_codes[0] == 0x00u && unsuback.reason_codes[1] == 0x11u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_pingreq(&b) == MQTTK_OK);
    assert(b.len == 2u && b.p[0] == 0xc0u && b.p[1] == 0x00u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_pingresp(&b) == MQTTK_OK);
    assert(b.len == 2u && b.p[0] == 0xd0u && b.p[1] == 0x00u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_disconnect(&b, MQTTK_VER_311, 0u) == MQTTK_OK);
    assert(b.len == 2u && b.p[0] == 0xe0u && b.p[1] == 0x00u);

    mqttk_buf_reset(&b);
    assert(mqttk_encode_disconnect(&b, MQTTK_VER_50, 0x04u) == MQTTK_OK);
    assert(b.len == 3u && b.p[0] == 0xe0u && b.p[1] == 0x01u && b.p[2] == 0x04u);

    mqttk_buf_free(&b);
}

int main(void)
{
    test_buf();
    test_vbi();
    test_framing();
    test_topics();
    test_connect_connack();
    test_publish_roundtrip();
    test_acks_sub_unsub_ctrl();
    printf("mqttk core tests passed\n");
    return 0;
}
