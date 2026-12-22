#include "natsk/natsk.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int str_eq(natsk_str_t s, const char* lit)
{
    size_t n = strlen(lit);
    return s.len == n && (n == 0 || (s.p && memcmp(s.p, lit, n) == 0));
}

static int buf_eq(const natsk_buf_t* b, const char* lit)
{
    size_t n = strlen(lit);
    return b->len == n && (n == 0 || (b->p && memcmp(b->p, lit, n) == 0));
}

static void test_buf(void)
{
    natsk_buf_t b;
    natsk_buf_init(&b);
    assert(b.p == NULL && b.len == 0 && b.cap == 0);

    assert(natsk_buf_put_cstr(&b, "hello ") == NATSK_OK);
    assert(natsk_buf_put_u64(&b, 0u) == NATSK_OK);
    assert(natsk_buf_put_bytes(&b, " ", 1u) == NATSK_OK);
    assert(natsk_buf_put_u64(&b, 18446744073709551615ULL) == NATSK_OK);
    assert(buf_eq(&b, "hello 0 18446744073709551615"));

    assert(natsk_buf_put_bytes(&b, NULL, 0u) == NATSK_OK);
    assert(natsk_buf_put_bytes(&b, NULL, 1u) == NATSK_ERR_INVAL);
    assert(natsk_buf_reserve(&b, SIZE_MAX) == NATSK_ERR_OVERFLOW);

    natsk_buf_reset(&b);
    assert(b.len == 0 && b.cap > 0);
    natsk_buf_free(&b);
    assert(b.p == NULL && b.len == 0 && b.cap == 0);
}

static void test_subjects_and_matching(void)
{
    /* Valid concrete subjects */
    assert(natsk_subject_valid("foo", 3u) == 1);
    assert(natsk_subject_valid("foo.bar", 7u) == 1);
    assert(natsk_subject_valid("a.b.c.d", 7u) == 1);
    assert(natsk_subject_valid("_INBOX.abc-123", 14u) == 1);

    /* Invalid concrete subjects */
    assert(natsk_subject_valid(NULL, 0u) == 0);
    assert(natsk_subject_valid("", 0u) == 0);
    assert(natsk_subject_valid(".foo", 4u) == 0);
    assert(natsk_subject_valid("foo.", 4u) == 0);
    assert(natsk_subject_valid("foo..bar", 8u) == 0);
    assert(natsk_subject_valid("foo bar", 7u) == 0);
    assert(natsk_subject_valid("foo\tbar", 7u) == 0);
    assert(natsk_subject_valid("foo\rbar", 7u) == 0);
    assert(natsk_subject_valid("foo\nbar", 7u) == 0);
    assert(natsk_subject_valid("foo\0bar", 7u) == 0);
    assert(natsk_subject_valid("*", 1u) == 0);
    assert(natsk_subject_valid(">", 1u) == 0);
    assert(natsk_subject_valid("foo.*", 5u) == 0);
    assert(natsk_subject_valid("foo.>", 5u) == 0);
    assert(natsk_subject_valid("foo.*bar", 8u) == 0);

    /* Valid patterns */
    assert(natsk_pattern_valid("foo", 3u) == 1);
    assert(natsk_pattern_valid("foo.bar", 7u) == 1);
    assert(natsk_pattern_valid("*", 1u) == 1);
    assert(natsk_pattern_valid(">", 1u) == 1);
    assert(natsk_pattern_valid("foo.*", 5u) == 1);
    assert(natsk_pattern_valid("*.bar", 5u) == 1);
    assert(natsk_pattern_valid("foo.*.baz", 9u) == 1);
    assert(natsk_pattern_valid("foo.>", 5u) == 1);
    assert(natsk_pattern_valid("foo.*.>", 7u) == 1);

    /* Invalid patterns */
    assert(natsk_pattern_valid(NULL, 0u) == 0);
    assert(natsk_pattern_valid("", 0u) == 0);
    assert(natsk_pattern_valid(".foo", 4u) == 0);
    assert(natsk_pattern_valid("foo.", 4u) == 0);
    assert(natsk_pattern_valid("foo..bar", 8u) == 0);
    assert(natsk_pattern_valid("foo.>.bar", 9u) == 0);
    assert(natsk_pattern_valid("foo.*bar", 8u) == 0);
    assert(natsk_pattern_valid("foo.bar*", 8u) == 0);
    assert(natsk_pattern_valid("foo.>bar", 8u) == 0);
    assert(natsk_pattern_valid("foo.>>", 6u) == 0);
    assert(natsk_pattern_valid("foo bar", 7u) == 0);
    assert(natsk_pattern_valid("foo\0bar", 7u) == 0);
    assert(natsk_pattern_valid("foo\r\n", 5u) == 0);

    /* Wildcard matching */
    assert(natsk_subject_match("foo.bar", 7u, "foo.bar", 7u) == 1);
    assert(natsk_subject_match("foo.bar", 7u, "foo.baz", 7u) == 0);
    assert(natsk_subject_match("foo.*", 5u, "foo.bar", 7u) == 1);
    assert(natsk_subject_match("foo.*", 5u, "foo", 3u) == 0);
    assert(natsk_subject_match("foo.*", 5u, "foo.bar.baz", 11u) == 0);
    assert(natsk_subject_match("*.bar", 5u, "foo.bar", 7u) == 1);
    assert(natsk_subject_match("*", 1u, "foo", 3u) == 1);
    assert(natsk_subject_match("*", 1u, "foo.bar", 7u) == 0);
    assert(natsk_subject_match("foo.>", 5u, "foo.bar", 7u) == 1);
    assert(natsk_subject_match("foo.>", 5u, "foo.bar.baz", 11u) == 1);
    assert(natsk_subject_match("foo.>", 5u, "foo", 3u) == 0);
    assert(natsk_subject_match(">", 1u, "foo", 3u) == 1);
    assert(natsk_subject_match(">", 1u, "foo.bar.baz", 11u) == 1);
    assert(natsk_subject_match("foo.*.>", 7u, "foo.a.b", 7u) == 1);
    assert(natsk_subject_match("foo.*.>", 7u, "foo.a", 5u) == 0);
    assert(natsk_subject_match("foo.>.bar", 9u, "foo.x.bar", 9u) == 0);
    assert(natsk_subject_match("foo.*", 5u, "foo..bar", 8u) == 0);
}

static void test_headers(void)
{
    natsk_buf_t b;
    natsk_buf_init(&b);

    /* Empty headers */
    assert(natsk_encode_headers(&b, NULL, 0u) == NATSK_OK);
    assert(buf_eq(&b, "NATS/1.0\r\n\r\n"));

    int status = -1;
    natsk_str_t desc = { NULL, 0 };
    natsk_hdr_t out[4];
    size_t nhdrs = 99u;
    assert(natsk_parse_headers(b.p, b.len, &status, &desc, out, 4u, &nhdrs) == NATSK_OK);
    assert(status == 0 && desc.len == 0 && nhdrs == 0u);

    /* Round-trip headers */
    natsk_buf_reset(&b);
    natsk_hdr_t in[2] = {
        { { "X-Trace", 7u }, { "abc-123", 7u } },
        { { "X-Empty", 7u }, { "", 0u } }
    };
    assert(natsk_encode_headers(&b, in, 2u) == NATSK_OK);
    assert(buf_eq(&b, "NATS/1.0\r\nX-Trace: abc-123\r\nX-Empty: \r\n\r\n"));

    assert(natsk_parse_headers(b.p, b.len, &status, &desc, out, 4u, &nhdrs) == NATSK_OK);
    assert(status == 0 && nhdrs == 2u);
    assert(str_eq(out[0].key, "X-Trace") && str_eq(out[0].val, "abc-123"));
    assert(str_eq(out[1].key, "X-Empty") && str_eq(out[1].val, ""));

    /* Limit check */
    assert(natsk_parse_headers(b.p, b.len, &status, &desc, out, 1u, &nhdrs) == NATSK_ERR_LIMIT);
    assert(nhdrs == 1u);

    /* Status line: 503 No Responders */
    const char* nr = "NATS/1.0 503 No Responders\r\n\r\n";
    assert(natsk_parse_headers((const uint8_t*)nr, strlen(nr), &status, &desc, out, 4u, &nhdrs) == NATSK_OK);
    assert(status == 503 && str_eq(desc, "No Responders") && nhdrs == 0u);

    /* Status line with headers */
    const char* hb = "NATS/1.0 100 Idle Heartbeat\r\nNats-Last-Consumer: 42\r\n\r\n";
    assert(natsk_parse_headers((const uint8_t*)hb, strlen(hb), &status, &desc, out, 4u, &nhdrs) == NATSK_OK);
    assert(status == 100 && str_eq(desc, "Idle Heartbeat") && nhdrs == 1u);
    assert(str_eq(out[0].key, "Nats-Last-Consumer") && str_eq(out[0].val, "42"));

    /* Header injection rejections */
    natsk_hdr_t bad_k_cr = { { "Bad\rKey", 7u }, { "v", 1u } };
    natsk_hdr_t bad_k_lf = { { "Bad\nKey", 7u }, { "v", 1u } };
    natsk_hdr_t bad_k_nul = { { "Bad\0Key", 7u }, { "v", 1u } };
    natsk_hdr_t bad_k_col = { { "Bad:Key", 7u }, { "v", 1u } };
    natsk_hdr_t bad_v_cr = { { "Key", 3u }, { "v\r\nInject: 1", 12u } };
    natsk_hdr_t bad_v_lf = { { "Key", 3u }, { "v\n2", 3u } };
    natsk_hdr_t bad_v_nul = { { "Key", 3u }, { "v\0x", 3u } };
    natsk_hdr_t empty_k = { { "", 0u }, { "v", 1u } };

    assert(natsk_encode_headers(&b, &bad_k_cr, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_k_lf, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_k_nul, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_k_col, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_v_cr, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_v_lf, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &bad_v_nul, 1u) == NATSK_ERR_INVAL);
    assert(natsk_encode_headers(&b, &empty_k, 1u) == NATSK_ERR_INVAL);

    /* Malformed header block rejections */
    const char* bad1 = "HTTP/1.1\r\n\r\n";
    const char* bad2 = "NATS/1.0\r\nNoColon\r\n\r\n";
    const char* bad3 = "NATS/1.0\r\n\r\nextra";
    const char* bad4 = "NATS/1.0 abc\r\n\r\n";
    assert(natsk_parse_headers((const uint8_t*)bad1, strlen(bad1), NULL, NULL, NULL, 0u, NULL) == NATSK_ERR_PROTO);
    assert(natsk_parse_headers((const uint8_t*)bad2, strlen(bad2), NULL, NULL, out, 4u, NULL) == NATSK_ERR_PROTO);
    assert(natsk_parse_headers((const uint8_t*)bad3, strlen(bad3), NULL, NULL, NULL, 0u, NULL) == NATSK_ERR_PROTO);
    assert(natsk_parse_headers((const uint8_t*)bad4, strlen(bad4), NULL, NULL, NULL, 0u, NULL) == NATSK_ERR_PROTO);

    natsk_buf_free(&b);
}

static void test_frame_parser(void)
{
    size_t consumed = 0;
    natsk_frame_t f;

    /* INFO */
    const char* info = "INFO {\"server_id\":\"S1\",\"max_payload\":1048576}\r\n";
    assert(natsk_parse_frame((const uint8_t*)info, strlen(info), 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_INFO);
    assert(consumed == strlen(info));
    assert(str_eq(f.info_json, "{\"server_id\":\"S1\",\"max_payload\":1048576}"));

    /* PING / PONG / +OK / -ERR (case-insensitive) */
    const char* ctrl = "ping\r\nPoNg\r\n+ok\r\n-err 'Authorization Violation'\r\n";
    size_t off = 0;
    size_t clen = strlen(ctrl);

    assert(natsk_parse_frame((const uint8_t*)ctrl + off, clen - off, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_PING);
    off += consumed;

    assert(natsk_parse_frame((const uint8_t*)ctrl + off, clen - off, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_PONG);
    off += consumed;

    assert(natsk_parse_frame((const uint8_t*)ctrl + off, clen - off, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_OK);
    off += consumed;

    assert(natsk_parse_frame((const uint8_t*)ctrl + off, clen - off, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_ERR && str_eq(f.err_msg, "'Authorization Violation'"));
    off += consumed;
    assert(off == clen);

    /* MSG without reply, byte-by-byte partial chunking */
    const char* msg1 = "MSG foo.bar 9 11\r\nhello\r\n\0xyz\r\n";
    size_t msg1_len = 18u + 11u + 2u;
    for (size_t i = 0; i < msg1_len; i++) {
        assert(natsk_parse_frame((const uint8_t*)msg1, i, 1024u, &consumed, &f) == NATSK_MORE);
        assert(consumed == 0u);
    }
    assert(natsk_parse_frame((const uint8_t*)msg1, msg1_len, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_MSG);
    assert(consumed == msg1_len);
    assert(str_eq(f.subject, "foo.bar") && str_eq(f.sid, "9") && f.reply_to.len == 0u);
    assert(f.payload_len == 11u && memcmp(f.payload, "hello\r\n\0xyz", 11u) == 0);

    /* MSG with reply */
    const char* msg2 = "msg orders.new 42 _INBOX.99 5\r\nworld\r\n";
    assert(natsk_parse_frame((const uint8_t*)msg2, strlen(msg2), 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_MSG);
    assert(str_eq(f.subject, "orders.new") && str_eq(f.sid, "42") && str_eq(f.reply_to, "_INBOX.99"));
    assert(f.payload_len == 5u && memcmp(f.payload, "world", 5u) == 0);

    /* HMSG with 503 No Responders + payload */
    const char* hdr_blk = "NATS/1.0 503 No Responders\r\nX-A: 1\r\n\r\n";
    size_t hlen = strlen(hdr_blk);
    char hmsg[256];
    int n = snprintf(hmsg, sizeof(hmsg), "HMSG svc.req 7 _INBOX.1 %zu %zu\r\n%sbody\r\n",
        hlen, hlen + 4u, hdr_blk);
    assert(n > 0);
    for (size_t i = 0; i < (size_t)n; i++) {
        assert(natsk_parse_frame((const uint8_t*)hmsg, i, 1024u, &consumed, &f) == NATSK_MORE);
    }
    assert(natsk_parse_frame((const uint8_t*)hmsg, (size_t)n, 1024u, &consumed, &f) == NATSK_OK);
    assert(f.op == NATSK_OP_HMSG && consumed == (size_t)n);
    assert(str_eq(f.subject, "svc.req") && str_eq(f.sid, "7") && str_eq(f.reply_to, "_INBOX.1"));
    assert(f.hdr_len == hlen && f.payload_len == 4u && memcmp(f.payload, "body", 4u) == 0);

    int status = 0;
    natsk_str_t desc = { NULL, 0 };
    natsk_hdr_t parsed_hdrs[4];
    size_t nhdrs = 0;
    assert(natsk_parse_headers(f.hdr_bytes, f.hdr_len, &status, &desc, parsed_hdrs, 4u, &nhdrs) == NATSK_OK);
    assert(status == 503 && str_eq(desc, "No Responders") && nhdrs == 1u);
    assert(str_eq(parsed_hdrs[0].key, "X-A") && str_eq(parsed_hdrs[0].val, "1"));

    /* Reject hdr_bytes > total_bytes */
    const char* bad_hmsg = "HMSG foo 1 20 10\r\n0123456789\r\n";
    assert(natsk_parse_frame((const uint8_t*)bad_hmsg, strlen(bad_hmsg), 1024u, &consumed, &f) == NATSK_ERR_PROTO);

    /* Reject max_payload exceeded */
    const char* big_msg = "MSG foo 1 1025\r\n";
    assert(natsk_parse_frame((const uint8_t*)big_msg, strlen(big_msg), 1024u, &consumed, &f) == NATSK_ERR_LIMIT);
    const char* big_hmsg = "HMSG foo 1 12 1025\r\n";
    assert(natsk_parse_frame((const uint8_t*)big_hmsg, strlen(big_hmsg), 1024u, &consumed, &f) == NATSK_ERR_LIMIT);

    /* Reject bad trailing CRLF and bare LF */
    const char* bad_crlf = "MSG foo 1 3\r\nabcXX";
    assert(natsk_parse_frame((const uint8_t*)bad_crlf, strlen(bad_crlf), 1024u, &consumed, &f) == NATSK_ERR_PROTO);
    const char* bare_lf = "PING\n";
    assert(natsk_parse_frame((const uint8_t*)bare_lf, strlen(bare_lf), 1024u, &consumed, &f) == NATSK_ERR_PROTO);
    const char* huge_num = "MSG foo 1 99999999999999999999999999\r\n";
    assert(natsk_parse_frame((const uint8_t*)huge_num, strlen(huge_num), 0u, &consumed, &f) == NATSK_ERR_PROTO);
}

static void test_encoders(void)
{
    natsk_buf_t b;
    natsk_buf_init(&b);

    /* CONNECT with JSON/CRLF injection attempt */
    natsk_connect_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.headers = 1;
    opts.no_responders = 1;
    opts.echo = 1;
    opts.name = "cli\"ent\r\nPING\r\n\\x\x01";
    opts.user = "alice";
    opts.pass = "s\"ec\\ret";
    assert(natsk_encode_connect(&b, &opts) == NATSK_OK);
    assert(b.len > 10u);
    assert(memcmp(b.p, "CONNECT {", 9u) == 0);
    assert(memcmp(b.p + b.len - 3u, "}\r\n", 3u) == 0);
    /* Ensure no raw CR or LF inside JSON body */
    for (size_t i = 0; i < b.len - 2u; i++) {
        assert(b.p[i] != '\r' && b.p[i] != '\n');
    }
    assert(natsk_buf_put_bytes(&b, "", 1u) == NATSK_OK);
    assert(strstr((const char*)b.p, "\"name\":\"cli\\\"ent\\r\\nPING\\r\\n\\\\x\\u0001\"") != NULL);
    assert(strstr((const char*)b.p, "\"pass\":\"s\\\"ec\\\\ret\"") != NULL);

    /* PUB */
    natsk_buf_reset(&b);
    assert(natsk_encode_pub(&b, "a.b", 3u, NULL, 0u, (const uint8_t*)"hi", 2u) == NATSK_OK);
    assert(buf_eq(&b, "PUB a.b 2\r\nhi\r\n"));

    natsk_buf_reset(&b);
    assert(natsk_encode_pub(&b, "a.b", 3u, "_INBOX.1", 8u, NULL, 0u) == NATSK_OK);
    assert(buf_eq(&b, "PUB a.b _INBOX.1 0\r\n\r\n"));

    /* PUB injection rejection */
    assert(natsk_encode_pub(&b, "a.b\r\nPING", 9u, NULL, 0u, NULL, 0u) == NATSK_ERR_INVAL);
    assert(natsk_encode_pub(&b, "a.*", 3u, NULL, 0u, NULL, 0u) == NATSK_ERR_INVAL);
    assert(natsk_encode_pub(&b, "a.b", 3u, "bad reply", 9u, NULL, 0u) == NATSK_ERR_INVAL);

    /* HPUB */
    natsk_buf_reset(&b);
    natsk_hdr_t hdrs[1] = { { { "K", 1u }, { "V", 1u } } };
    assert(natsk_encode_hpub(&b, "a.b", 3u, "_INBOX.2", 8u, hdrs, 1u, (const uint8_t*)"ok", 2u) == NATSK_OK);
    assert(buf_eq(&b, "HPUB a.b _INBOX.2 18 20\r\nNATS/1.0\r\nK: V\r\n\r\nok\r\n"));

    /* SUB & UNSUB */
    natsk_buf_reset(&b);
    assert(natsk_encode_sub(&b, "foo.>", 5u, "workers", 7u, 12u) == NATSK_OK);
    assert(buf_eq(&b, "SUB foo.> workers 12\r\n"));

    natsk_buf_reset(&b);
    assert(natsk_encode_sub(&b, "foo.*", 5u, NULL, 0u, 13u) == NATSK_OK);
    assert(buf_eq(&b, "SUB foo.* 13\r\n"));

    assert(natsk_encode_sub(&b, "foo.>.bar", 9u, NULL, 0u, 14u) == NATSK_ERR_INVAL);
    assert(natsk_encode_sub(&b, "foo.*", 5u, "q\r\nPING", 7u, 14u) == NATSK_ERR_INVAL);

    natsk_buf_reset(&b);
    assert(natsk_encode_unsub(&b, 12u, 0u) == NATSK_OK);
    assert(buf_eq(&b, "UNSUB 12\r\n"));

    natsk_buf_reset(&b);
    assert(natsk_encode_unsub(&b, 12u, 5u) == NATSK_OK);
    assert(buf_eq(&b, "UNSUB 12 5\r\n"));

    /* PING & PONG */
    natsk_buf_reset(&b);
    assert(natsk_encode_ping(&b) == NATSK_OK);
    assert(natsk_encode_pong(&b) == NATSK_OK);
    assert(buf_eq(&b, "PING\r\nPONG\r\n"));

    natsk_buf_free(&b);
}

int main(void)
{
    test_buf();
    test_subjects_and_matching();
    test_headers();
    test_frame_parser();
    test_encoders();
    printf("test_natsk_core: ALL PASS\n");
    return 0;
}
