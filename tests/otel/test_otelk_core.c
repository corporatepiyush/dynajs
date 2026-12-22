#include "otelk/otelk.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    const uint8_t* p;
    size_t len;
    size_t pos;
} pb_reader_t;

typedef struct {
    uint32_t field;
    uint32_t wire;
    uint64_t u64;
    uint32_t u32;
    const uint8_t* bytes;
    size_t bytes_len;
} pb_field_t;

static int pb_read_varint(pb_reader_t* r, uint64_t* out)
{
    uint64_t v = 0;
    unsigned shift = 0;
    while (r->pos < r->len) {
        uint8_t b = r->p[r->pos++];
        if (shift >= 64u)
            return 0;
        v |= (uint64_t)(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0) {
            *out = v;
            return 1;
        }
        shift += 7u;
    }
    return 0;
}

static int pb_next(pb_reader_t* r, pb_field_t* f)
{
    uint64_t tag = 0;
    if (r->pos >= r->len)
        return 0;
    memset(f, 0, sizeof(*f));
    CHECK(pb_read_varint(r, &tag));
    f->field = (uint32_t)(tag >> 3);
    f->wire = (uint32_t)(tag & 7u);
    CHECK(f->field != 0);

    if (f->wire == 0u) {
        CHECK(pb_read_varint(r, &f->u64));
    } else if (f->wire == 1u) {
        CHECK(r->pos + 8u <= r->len);
        const uint8_t* q = r->p + r->pos;
        f->u64 = (uint64_t)q[0] | ((uint64_t)q[1] << 8) | ((uint64_t)q[2] << 16) |
                 ((uint64_t)q[3] << 24) | ((uint64_t)q[4] << 32) | ((uint64_t)q[5] << 40) |
                 ((uint64_t)q[6] << 48) | ((uint64_t)q[7] << 56);
        r->pos += 8u;
    } else if (f->wire == 2u) {
        uint64_t n = 0;
        CHECK(pb_read_varint(r, &n));
        CHECK(n <= r->len - r->pos);
        f->bytes = r->p + r->pos;
        f->bytes_len = (size_t)n;
        r->pos += (size_t)n;
    } else if (f->wire == 5u) {
        CHECK(r->pos + 4u <= r->len);
        const uint8_t* q = r->p + r->pos;
        f->u32 = (uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) |
                 ((uint32_t)q[3] << 24);
        r->pos += 4u;
    } else {
        CHECK(0);
    }
    return 1;
}

static double u64_to_double(uint64_t bits)
{
    double d = 0.0;
    memcpy(&d, &bits, sizeof(d));
    return d;
}

static void test_buf_ops(void)
{
    otelk_buf_t b;
    otelk_buf_init(&b);
    CHECK(otelk_buf_put_u8(&b, 0x2au) == OTELK_OK);
    CHECK(otelk_buf_put_bytes(&b, "abc", 3u) == OTELK_OK);
    CHECK(otelk_buf_put_varint(&b, 300u) == OTELK_OK);
    CHECK(otelk_buf_put_fixed64(&b, 0x0102030405060708ULL) == OTELK_OK);
    CHECK(otelk_buf_put_double(&b, 3.5) == OTELK_OK);
    CHECK(otelk_buf_put_tag(&b, 2u, 2u) == OTELK_OK);
    CHECK(otelk_buf_put_ld_str(&b, 1u, "hi", 2u) == OTELK_OK);
    CHECK(otelk_buf_put_ld_bytes(&b, 3u, "xy", 2u) == OTELK_OK);
    CHECK(b.len == 1u + 3u + 2u + 8u + 8u + 1u + 4u + 4u);
    CHECK(b.p[0] == 0x2au);
    CHECK(b.p[4] == 0xacu && b.p[5] == 0x02u);

    CHECK(otelk_buf_put_tag(&b, 0u, 0u) == OTELK_ERR_INVAL);
    CHECK(otelk_buf_put_tag(&b, 1u, 8u) == OTELK_ERR_INVAL);
    CHECK(otelk_buf_put_bytes(&b, NULL, 1u) == OTELK_ERR_INVAL);
    CHECK(otelk_buf_put_bytes(&b, NULL, 0u) == OTELK_OK);

    otelk_buf_reset(&b);
    CHECK(b.len == 0);
    otelk_buf_free(&b);
    CHECK(b.p == NULL && b.cap == 0);
}

static void test_traceparent(void)
{
    otelk_traceparent_t tp;
    char fmt[56];

    const char* valid = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
    CHECK(otelk_parse_traceparent(valid, strlen(valid), &tp) == OTELK_OK);
    CHECK(tp.version == 0x00u);
    CHECK(tp.trace_id[0] == 0x4bu && tp.trace_id[15] == 0x36u);
    CHECK(tp.span_id[0] == 0x00u && tp.span_id[7] == 0xb7u);
    CHECK(tp.flags == OTELK_FLAG_SAMPLED);

    CHECK(otelk_format_traceparent(&tp, fmt) == OTELK_OK);
    CHECK(strcmp(fmt, valid) == 0);

    const char* v01_exact = "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00";
    CHECK(otelk_parse_traceparent(v01_exact, strlen(v01_exact), &tp) == OTELK_OK);
    CHECK(tp.version == 0x01u && tp.flags == 0x00u);

    const char* v01_suffix = "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-extra-data";
    CHECK(otelk_parse_traceparent(v01_suffix, strlen(v01_suffix), &tp) == OTELK_OK);
    CHECK(tp.version == 0x01u && tp.flags == 0x01u);

    const char* vfe_suffix = "fe-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-ff-future";
    CHECK(otelk_parse_traceparent(vfe_suffix, strlen(vfe_suffix), &tp) == OTELK_OK);
    CHECK(tp.version == 0xfeu && tp.flags == 0xffu);

    const char* bad_cases[] = {
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-extra",
        "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01x",
        "ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
        "00-4BF92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00F067aa0ba902b7-01",
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0A",
        "0A-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
        "00-00000000000000000000000000000000-00f067aa0ba902b7-01",
        "00-4bf92f3577b34da6a3ce929d0e0e4736-0000000000000000-01",
        "00_4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0",
        ""
    };
    for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
        CHECK(otelk_parse_traceparent(bad_cases[i], strlen(bad_cases[i]), &tp) == OTELK_ERR_PROTO);
    }

    CHECK(otelk_parse_traceparent(NULL, 55u, &tp) == OTELK_ERR_INVAL);
    CHECK(otelk_parse_traceparent(valid, 55u, NULL) == OTELK_ERR_INVAL);

    otelk_traceparent_t bad_tp = tp;
    bad_tp.version = 0xffu;
    CHECK(otelk_format_traceparent(&bad_tp, fmt) == OTELK_ERR_INVAL);
    bad_tp = tp;
    memset(bad_tp.trace_id, 0, sizeof(bad_tp.trace_id));
    CHECK(otelk_format_traceparent(&bad_tp, fmt) == OTELK_ERR_INVAL);
    bad_tp = tp;
    memset(bad_tp.span_id, 0, sizeof(bad_tp.span_id));
    CHECK(otelk_format_traceparent(&bad_tp, fmt) == OTELK_ERR_INVAL);
}

static void test_tracestate(void)
{
    otelk_tracestate_entry_t entries[OTELK_TRACESTATE_MAX_ENTRIES];
    size_t count = 0;
    otelk_buf_t out;
    otelk_buf_init(&out);

    const char* ts = " rojo=00f067aa0ba902b7 , , congo=t61rcWkgMzE , 123tenant@vendor_1=a b/c ";
    CHECK(otelk_parse_tracestate(ts, strlen(ts), entries, OTELK_TRACESTATE_MAX_ENTRIES, &count) == OTELK_OK);
    CHECK(count == 3u);
    CHECK(entries[0].key_len == 4u && memcmp(entries[0].key, "rojo", 4u) == 0);
    CHECK(entries[0].val_len == 16u && memcmp(entries[0].val, "00f067aa0ba902b7", 16u) == 0);
    CHECK(entries[1].key_len == 5u && memcmp(entries[1].key, "congo", 5u) == 0);
    CHECK(entries[2].key_len == 18u && memcmp(entries[2].key, "123tenant@vendor_1", 18u) == 0);
    CHECK(entries[2].val_len == 5u && memcmp(entries[2].val, "a b/c", 5u) == 0);

    CHECK(otelk_format_tracestate(entries, count, &out) == OTELK_OK);
    const char* expected = "rojo=00f067aa0ba902b7,congo=t61rcWkgMzE,123tenant@vendor_1=a b/c";
    CHECK(out.len == strlen(expected) && memcmp(out.p, expected, out.len) == 0);

    size_t count2 = 0;
    CHECK(otelk_parse_tracestate((const char*)out.p, out.len, NULL, 0u, &count2) == OTELK_OK);
    CHECK(count2 == 3u);

    CHECK(otelk_parse_tracestate("a=1,a=2", 7u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("A=1", 3u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("1abc=1", 6u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a@b@c=1", 7u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a@1sys=1", 8u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a@toolongsystemid=1", 19u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a=", 2u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a=b=c", 5u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a=bad\x1fval", 9u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("a=bad\x7fval", 9u, entries, 32u, &count) == OTELK_ERR_PROTO);
    CHECK(otelk_parse_tracestate("noequals", 8u, entries, 32u, &count) == OTELK_ERR_PROTO);

    otelk_tracestate_entry_t bad_trail = { "k", 1u, "val ", 4u };
    otelk_buf_reset(&out);
    CHECK(otelk_format_tracestate(&bad_trail, 1u, &out) == OTELK_ERR_PROTO);

    char big[512];
    size_t pos = 0;
    for (int i = 0; i < 32; i++) {
        int wn = snprintf(big + pos, sizeof(big) - pos, "%sk%d=v%d", i ? "," : "", i, i);
        CHECK(wn > 0 && (size_t)wn < sizeof(big) - pos);
        pos += (size_t)wn;
    }
    CHECK(otelk_parse_tracestate(big, pos, entries, 32u, &count) == OTELK_OK);
    CHECK(count == 32u);

    int wn2 = snprintf(big + pos, sizeof(big) - pos, ",k32=v32");
    CHECK(wn2 > 0 && (size_t)wn2 < sizeof(big) - pos);
    pos += (size_t)wn2;
    CHECK(otelk_parse_tracestate(big, pos, entries, 32u, &count) == OTELK_ERR_LIMIT);

    otelk_buf_free(&out);
}

static void test_id_gen(void)
{
    uint8_t prev_t[16] = { 0 };
    uint8_t prev_s[8] = { 0 };
    for (int i = 0; i < 64; i++) {
        otelk_traceparent_t tp;
        char fmt[56];
        tp.version = 0x00u;
        tp.flags = OTELK_FLAG_SAMPLED;
        CHECK(otelk_gen_trace_id(tp.trace_id) == OTELK_OK);
        CHECK(otelk_gen_span_id(tp.span_id) == OTELK_OK);
        CHECK(otelk_format_traceparent(&tp, fmt) == OTELK_OK);
        otelk_traceparent_t parsed;
        CHECK(otelk_parse_traceparent(fmt, 55u, &parsed) == OTELK_OK);
        CHECK(memcmp(parsed.trace_id, tp.trace_id, 16u) == 0);
        CHECK(memcmp(parsed.span_id, tp.span_id, 8u) == 0);
        if (i > 0) {
            CHECK(memcmp(prev_t, tp.trace_id, 16u) != 0);
            CHECK(memcmp(prev_s, tp.span_id, 8u) != 0);
        }
        memcpy(prev_t, tp.trace_id, 16u);
        memcpy(prev_s, tp.span_id, 8u);
    }
}

static void test_sampler(void)
{
    uint8_t low_mid[16] = {
        0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x11, 0x22, 0x33,
        0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };
    uint8_t high_mid[16] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    uint8_t min_id[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t max_id[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                           0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    CHECK(otelk_sample_ratio_decision(min_id, 0.0) == 0);
    CHECK(otelk_sample_ratio_decision(min_id, -0.1) == 0);
    CHECK(otelk_sample_ratio_decision(min_id, -INFINITY) == 0);
    CHECK(otelk_sample_ratio_decision(min_id, NAN) == 0);
    CHECK(otelk_sample_ratio_decision(max_id, 1.0) == 1);
    CHECK(otelk_sample_ratio_decision(max_id, 1.5) == 1);
    CHECK(otelk_sample_ratio_decision(max_id, INFINITY) == 1);
    CHECK(otelk_sample_ratio_decision(low_mid, 0.5) == 1);
    CHECK(otelk_sample_ratio_decision(high_mid, 0.5) == 0);
    CHECK(otelk_sample_ratio_decision(NULL, 0.5) == 0);
}

static void test_histogram_bucket(void)
{
    const double bounds[] = { 0.0, 5.0, 10.0, 25.0, 100.0 };
    const size_t n = sizeof(bounds) / sizeof(bounds[0]);

    CHECK(otelk_histogram_bucket(-INFINITY, bounds, n) == 0u);
    CHECK(otelk_histogram_bucket(-1.0, bounds, n) == 0u);
    CHECK(otelk_histogram_bucket(0.0, bounds, n) == 0u);
    CHECK(otelk_histogram_bucket(0.0001, bounds, n) == 1u);
    CHECK(otelk_histogram_bucket(5.0, bounds, n) == 1u);
    CHECK(otelk_histogram_bucket(9.99, bounds, n) == 2u);
    CHECK(otelk_histogram_bucket(10.0, bounds, n) == 2u);
    CHECK(otelk_histogram_bucket(25.0, bounds, n) == 3u);
    CHECK(otelk_histogram_bucket(100.0, bounds, n) == 4u);
    CHECK(otelk_histogram_bucket(100.0001, bounds, n) == 5u);
    CHECK(otelk_histogram_bucket(INFINITY, bounds, n) == 5u);
    CHECK(otelk_histogram_bucket(NAN, bounds, n) == 5u);
    CHECK(otelk_histogram_bucket(42.0, NULL, 0u) == 0u);

    const double dup[] = { 1.0, 1.0, 2.0 };
    CHECK(otelk_histogram_bucket(1.0, dup, 3u) == 0u);
    CHECK(otelk_histogram_bucket(1.5, dup, 3u) == 2u);
}

static void check_kv(const uint8_t* data, size_t len, const char* exp_key, otelk_attr_kind_t kind)
{
    pb_reader_t r = { data, len, 0 };
    pb_field_t f;
    int got_key = 0;
    int got_val = 0;
    while (pb_next(&r, &f)) {
        if (f.field == 1u) {
            CHECK(f.wire == 2u);
            CHECK(f.bytes_len == strlen(exp_key) && memcmp(f.bytes, exp_key, f.bytes_len) == 0);
            got_key = 1;
        } else if (f.field == 2u) {
            CHECK(f.wire == 2u);
            pb_reader_t vr = { f.bytes, f.bytes_len, 0 };
            pb_field_t vf;
            CHECK(pb_next(&vr, &vf));
            if (kind == OTELK_ATTR_STR)
                CHECK(vf.field == 1u && vf.wire == 2u);
            else if (kind == OTELK_ATTR_BOOL)
                CHECK(vf.field == 2u && vf.wire == 0u);
            else if (kind == OTELK_ATTR_INT)
                CHECK(vf.field == 3u && vf.wire == 0u);
            else if (kind == OTELK_ATTR_DOUBLE)
                CHECK(vf.field == 4u && vf.wire == 1u);
            CHECK(!pb_next(&vr, &vf));
            got_val = 1;
        } else {
            CHECK(0);
        }
    }
    CHECK(got_key && got_val);
}

static void test_otlp_traces(void)
{
    otelk_attr_t res_attrs[4] = {
        { "service.name", 12u, OTELK_ATTR_STR, .v.str = { "dynajs", 6u } },
        { "debug", 5u, OTELK_ATTR_BOOL, .v.b = 1 },
        { "pid", 3u, OTELK_ATTR_INT, .v.i64 = -42 },
        { "sample.rate", 11u, OTELK_ATTR_DOUBLE, .v.f64 = 0.25 }
    };
    otelk_attr_t ev_attr = { "reason", 6u, OTELK_ATTR_STR, .v.str = { "timeout", 7u } };
    otelk_event_t ev = { "retry", 5u, 1700000000500ULL, &ev_attr, 1u };
    otelk_span_t sp;
    memset(&sp, 0, sizeof(sp));
    for (int i = 0; i < 16; i++) sp.trace_id[i] = (uint8_t)(i + 1);
    for (int i = 0; i < 8; i++) sp.span_id[i] = (uint8_t)(0x10 + i);
    for (int i = 0; i < 8; i++) sp.parent_span_id[i] = (uint8_t)(0x20 + i);
    sp.has_parent = 1u;
    sp.kind = OTELK_SPAN_KIND_SERVER;
    sp.status_code = OTELK_STATUS_ERROR;
    sp.name = "GET /api";
    sp.name_len = 8u;
    sp.start_time_unix_nano = 1700000000000ULL;
    sp.end_time_unix_nano = 1700000001000ULL;
    sp.status_msg = "boom";
    sp.status_msg_len = 4u;
    sp.attrs = &ev_attr;
    sp.nattrs = 1u;
    sp.events = &ev;
    sp.nevents = 1u;

    otelk_buf_t out;
    otelk_buf_init(&out);
    CHECK(otelk_encode_otlp_traces(res_attrs, 4u, "dyna:otel", "1.0.0", &sp, 1u, &out) == OTELK_OK);
    CHECK(out.len > 0);

    pb_reader_t req = { out.p, out.len, 0 };
    pb_field_t f;
    CHECK(pb_next(&req, &f) && f.field == 1u && f.wire == 2u);
    CHECK(!pb_next(&req, &f));

    pb_reader_t rs = { f.bytes, f.bytes_len, 0 };
    pb_field_t rsf;
    int got_res = 0, got_ss = 0;
    while (pb_next(&rs, &rsf)) {
        if (rsf.field == 1u) {
            pb_reader_t res = { rsf.bytes, rsf.bytes_len, 0 };
            pb_field_t rf;
            size_t idx = 0;
            while (pb_next(&res, &rf)) {
                CHECK(rf.field == 1u && rf.wire == 2u && idx < 4u);
                check_kv(rf.bytes, rf.bytes_len, res_attrs[idx].key, res_attrs[idx].kind);
                idx++;
            }
            CHECK(idx == 4u);
            got_res = 1;
        } else if (rsf.field == 2u) {
            pb_reader_t ss = { rsf.bytes, rsf.bytes_len, 0 };
            pb_field_t ssf;
            int got_scope = 0, got_span = 0;
            while (pb_next(&ss, &ssf)) {
                if (ssf.field == 1u) {
                    pb_reader_t sc = { ssf.bytes, ssf.bytes_len, 0 };
                    pb_field_t scf;
                    int gn = 0, gv = 0;
                    while (pb_next(&sc, &scf)) {
                        if (scf.field == 1u) {
                            CHECK(scf.bytes_len == 9u && memcmp(scf.bytes, "dyna:otel", 9u) == 0);
                            gn = 1;
                        } else if (scf.field == 2u) {
                            CHECK(scf.bytes_len == 5u && memcmp(scf.bytes, "1.0.0", 5u) == 0);
                            gv = 1;
                        } else {
                            CHECK(0);
                        }
                    }
                    CHECK(gn && gv);
                    got_scope = 1;
                } else if (ssf.field == 2u) {
                    pb_reader_t spr = { ssf.bytes, ssf.bytes_len, 0 };
                    pb_field_t spf;
                    uint32_t seen = 0;
                    while (pb_next(&spr, &spf)) {
                        seen |= (1u << spf.field);
                        if (spf.field == 1u) CHECK(spf.bytes_len == 16u && memcmp(spf.bytes, sp.trace_id, 16u) == 0);
                        else if (spf.field == 2u) CHECK(spf.bytes_len == 8u && memcmp(spf.bytes, sp.span_id, 8u) == 0);
                        else if (spf.field == 4u) CHECK(spf.bytes_len == 8u && memcmp(spf.bytes, sp.parent_span_id, 8u) == 0);
                        else if (spf.field == 5u) CHECK(spf.bytes_len == 8u && memcmp(spf.bytes, "GET /api", 8u) == 0);
                        else if (spf.field == 6u) CHECK(spf.u64 == OTELK_SPAN_KIND_SERVER);
                        else if (spf.field == 7u) CHECK(spf.wire == 1u && spf.u64 == 1700000000000ULL);
                        else if (spf.field == 8u) CHECK(spf.wire == 1u && spf.u64 == 1700000001000ULL);
                        else if (spf.field == 9u) check_kv(spf.bytes, spf.bytes_len, "reason", OTELK_ATTR_STR);
                        else if (spf.field == 11u) {
                            pb_reader_t evr = { spf.bytes, spf.bytes_len, 0 };
                            pb_field_t evf;
                            uint32_t eseen = 0;
                            while (pb_next(&evr, &evf)) {
                                eseen |= (1u << evf.field);
                                if (evf.field == 1u) CHECK(evf.wire == 1u && evf.u64 == 1700000000500ULL);
                                else if (evf.field == 2u) CHECK(evf.bytes_len == 5u && memcmp(evf.bytes, "retry", 5u) == 0);
                                else if (evf.field == 3u) check_kv(evf.bytes, evf.bytes_len, "reason", OTELK_ATTR_STR);
                                else CHECK(0);
                            }
                            CHECK(eseen == ((1u << 1) | (1u << 2) | (1u << 3)));
                        } else if (spf.field == 15u) {
                            pb_reader_t str = { spf.bytes, spf.bytes_len, 0 };
                            pb_field_t stf;
                            uint32_t sseen = 0;
                            while (pb_next(&str, &stf)) {
                                sseen |= (1u << stf.field);
                                if (stf.field == 2u) CHECK(stf.bytes_len == 4u && memcmp(stf.bytes, "boom", 4u) == 0);
                                else if (stf.field == 3u) CHECK(stf.u64 == OTELK_STATUS_ERROR);
                                else CHECK(0);
                            }
                            CHECK(sseen == ((1u << 2) | (1u << 3)));
                        } else {
                            CHECK(0);
                        }
                    }
                    CHECK(seen == ((1u << 1) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) |
                                   (1u << 7) | (1u << 8) | (1u << 9) | (1u << 11) | (1u << 15)));
                    got_span = 1;
                } else {
                    CHECK(0);
                }
            }
            CHECK(got_scope && got_span);
            got_ss = 1;
        } else {
            CHECK(0);
        }
    }
    CHECK(got_res && got_ss);

    sp.kind = 99u;
    CHECK(otelk_encode_otlp_traces(NULL, 0u, NULL, NULL, &sp, 1u, &out) == OTELK_ERR_INVAL);
    otelk_buf_free(&out);
}

static void test_otlp_metrics(void)
{
    const double bounds[2] = { 10.0, 50.0 };
    const uint64_t counts[3] = { 1u, 2u, 1u };
    otelk_attr_t attr = { "env", 3u, OTELK_ATTR_STR, .v.str = { "prod", 4u } };
    otelk_metric_t metrics[3];
    memset(metrics, 0, sizeof(metrics));

    metrics[0].name = "cpu.load";
    metrics[0].name_len = 8u;
    metrics[0].description = "CPU load";
    metrics[0].description_len = 8u;
    metrics[0].unit = "1";
    metrics[0].unit_len = 1u;
    metrics[0].kind = OTELK_METRIC_GAUGE;
    metrics[0].time_unix_nano = 2000ULL;
    metrics[0].value = 0.75;
    metrics[0].attrs = &attr;
    metrics[0].nattrs = 1u;

    metrics[1].name = "req.total";
    metrics[1].name_len = 9u;
    metrics[1].kind = OTELK_METRIC_SUM;
    metrics[1].start_time_unix_nano = 1000ULL;
    metrics[1].time_unix_nano = 2000ULL;
    metrics[1].is_monotonic = 1u;
    metrics[1].value = 42.0;

    metrics[2].name = "req.dur";
    metrics[2].name_len = 7u;
    metrics[2].unit = "ms";
    metrics[2].unit_len = 2u;
    metrics[2].kind = OTELK_METRIC_HISTOGRAM;
    metrics[2].start_time_unix_nano = 1000ULL;
    metrics[2].time_unix_nano = 2000ULL;
    metrics[2].bounds = bounds;
    metrics[2].nbounds = 2u;
    metrics[2].counts = counts;
    metrics[2].ncounts = 3u;
    metrics[2].count = 4u;
    metrics[2].sum = 123.5;
    metrics[2].attrs = &attr;
    metrics[2].nattrs = 1u;

    otelk_buf_t out;
    otelk_buf_init(&out);
    CHECK(otelk_encode_otlp_metrics(NULL, 0u, "mscope", "2.0", metrics, 3u, &out) == OTELK_OK);

    pb_reader_t req = { out.p, out.len, 0 };
    pb_field_t f;
    CHECK(pb_next(&req, &f) && f.field == 1u && f.wire == 2u);
    CHECK(!pb_next(&req, &f));

    pb_reader_t rm = { f.bytes, f.bytes_len, 0 };
    pb_field_t rmf;
    CHECK(pb_next(&rm, &rmf) && rmf.field == 2u && rmf.wire == 2u);
    CHECK(!pb_next(&rm, &rmf));

    pb_reader_t sm = { rmf.bytes, rmf.bytes_len, 0 };
    pb_field_t smf;
    size_t midx = 0;
    while (pb_next(&sm, &smf)) {
        if (smf.field == 1u)
            continue;
        CHECK(smf.field == 2u && smf.wire == 2u && midx < 3u);
        pb_reader_t mr = { smf.bytes, smf.bytes_len, 0 };
        pb_field_t mf;
        int got_data = 0;
        while (pb_next(&mr, &mf)) {
            if (midx == 0 && mf.field == 5u) {
                pb_reader_t gr = { mf.bytes, mf.bytes_len, 0 };
                pb_field_t gf;
                CHECK(pb_next(&gr, &gf) && gf.field == 1u && gf.wire == 2u);
                pb_reader_t dpr = { gf.bytes, gf.bytes_len, 0 };
                pb_field_t dpf;
                int got_v = 0, got_a = 0;
                while (pb_next(&dpr, &dpf)) {
                    if (dpf.field == 4u) {
                        CHECK(dpf.wire == 1u && u64_to_double(dpf.u64) == 0.75);
                        got_v = 1;
                    } else if (dpf.field == 7u) {
                        check_kv(dpf.bytes, dpf.bytes_len, "env", OTELK_ATTR_STR);
                        got_a = 1;
                    }
                }
                CHECK(got_v && got_a);
                got_data = 1;
            } else if (midx == 1 && mf.field == 7u) {
                pb_reader_t sr = { mf.bytes, mf.bytes_len, 0 };
                pb_field_t sf;
                int got_dp = 0, got_temp = 0, got_mono = 0;
                while (pb_next(&sr, &sf)) {
                    if (sf.field == 1u) got_dp = 1;
                    else if (sf.field == 2u) { CHECK(sf.u64 == OTELK_AGG_TEMPORALITY_CUMULATIVE); got_temp = 1; }
                    else if (sf.field == 3u) { CHECK(sf.u64 == 1u); got_mono = 1; }
                }
                CHECK(got_dp && got_temp && got_mono);
                got_data = 1;
            } else if (midx == 2 && mf.field == 9u) {
                pb_reader_t hr = { mf.bytes, mf.bytes_len, 0 };
                pb_field_t hf;
                int got_dp = 0, got_temp = 0;
                while (pb_next(&hr, &hf)) {
                    if (hf.field == 1u) {
                        pb_reader_t hdpr = { hf.bytes, hf.bytes_len, 0 };
                        pb_field_t hdpf;
                        uint32_t seen = 0;
                        while (pb_next(&hdpr, &hdpf)) {
                            seen |= (1u << hdpf.field);
                            if (hdpf.field == 4u) CHECK(hdpf.wire == 1u && hdpf.u64 == 4u);
                            else if (hdpf.field == 5u) CHECK(hdpf.wire == 1u && u64_to_double(hdpf.u64) == 123.5);
                            else if (hdpf.field == 6u) CHECK(hdpf.wire == 2u && hdpf.bytes_len == 24u);
                            else if (hdpf.field == 7u) CHECK(hdpf.wire == 2u && hdpf.bytes_len == 16u);
                            else if (hdpf.field == 9u) check_kv(hdpf.bytes, hdpf.bytes_len, "env", OTELK_ATTR_STR);
                        }
                        CHECK((seen & ((1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 9))) ==
                              ((1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 9)));
                        got_dp = 1;
                    } else if (hf.field == 2u) {
                        CHECK(hf.u64 == OTELK_AGG_TEMPORALITY_CUMULATIVE);
                        got_temp = 1;
                    }
                }
                CHECK(got_dp && got_temp);
                got_data = 1;
            }
        }
        CHECK(got_data);
        midx++;
    }
    CHECK(midx == 3u);
    otelk_buf_free(&out);
}

static void test_otlp_logs(void)
{
    otelk_attr_t attr = { "component", 9u, OTELK_ATTR_STR, .v.str = { "http", 4u } };
    otelk_log_t logs[2];
    memset(logs, 0, sizeof(logs));

    logs[0].time_unix_nano = 3000ULL;
    logs[0].severity_number = 17u;
    logs[0].severity_text = "ERROR";
    logs[0].severity_text_len = 5u;
    logs[0].body = "request failed";
    logs[0].body_len = 14u;
    logs[0].has_trace = 1u;
    logs[0].trace_flags = OTELK_FLAG_SAMPLED;
    for (int i = 0; i < 16; i++) logs[0].trace_id[i] = (uint8_t)(0xa0 + i);
    for (int i = 0; i < 8; i++) logs[0].span_id[i] = (uint8_t)(0xb0 + i);
    logs[0].attrs = &attr;
    logs[0].nattrs = 1u;

    logs[1].time_unix_nano = 4000ULL;
    logs[1].severity_number = 9u;
    logs[1].body = "ok";
    logs[1].body_len = 2u;
    logs[1].has_trace = 0u;

    otelk_buf_t out;
    otelk_buf_init(&out);
    CHECK(otelk_encode_otlp_logs(NULL, 0u, "lscope", NULL, logs, 2u, &out) == OTELK_OK);

    pb_reader_t req = { out.p, out.len, 0 };
    pb_field_t f;
    CHECK(pb_next(&req, &f) && f.field == 1u && f.wire == 2u);
    pb_reader_t rl = { f.bytes, f.bytes_len, 0 };
    pb_field_t rlf;
    CHECK(pb_next(&rl, &rlf) && rlf.field == 2u && rlf.wire == 2u);
    pb_reader_t sl = { rlf.bytes, rlf.bytes_len, 0 };
    pb_field_t slf;
    size_t lidx = 0;
    while (pb_next(&sl, &slf)) {
        if (slf.field == 1u)
            continue;
        CHECK(slf.field == 2u && slf.wire == 2u && lidx < 2u);
        pb_reader_t lr = { slf.bytes, slf.bytes_len, 0 };
        pb_field_t lf;
        uint32_t seen = 0;
        while (pb_next(&lr, &lf)) {
            seen |= (1u << lf.field);
            if (lidx == 0) {
                if (lf.field == 1u) CHECK(lf.wire == 1u && lf.u64 == 3000ULL);
                else if (lf.field == 2u) CHECK(lf.u64 == 17u);
                else if (lf.field == 3u) CHECK(lf.bytes_len == 5u && memcmp(lf.bytes, "ERROR", 5u) == 0);
                else if (lf.field == 5u) {
                    pb_reader_t br = { lf.bytes, lf.bytes_len, 0 };
                    pb_field_t bf;
                    CHECK(pb_next(&br, &bf) && bf.field == 1u && bf.wire == 2u);
                    CHECK(bf.bytes_len == 14u && memcmp(bf.bytes, "request failed", 14u) == 0);
                } else if (lf.field == 6u) check_kv(lf.bytes, lf.bytes_len, "component", OTELK_ATTR_STR);
                else if (lf.field == 8u) CHECK(lf.wire == 5u && lf.u32 == 1u);
                else if (lf.field == 9u) CHECK(lf.bytes_len == 16u && memcmp(lf.bytes, logs[0].trace_id, 16u) == 0);
                else if (lf.field == 10u) CHECK(lf.bytes_len == 8u && memcmp(lf.bytes, logs[0].span_id, 8u) == 0);
                else CHECK(0);
            }
        }
        if (lidx == 0) {
            CHECK(seen == ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 5) |
                           (1u << 6) | (1u << 8) | (1u << 9) | (1u << 10)));
        } else {
            CHECK(seen == ((1u << 1) | (1u << 2) | (1u << 5)));
        }
        lidx++;
    }
    CHECK(lidx == 2u);

    logs[0].severity_number = 25u;
    CHECK(otelk_encode_otlp_logs(NULL, 0u, NULL, NULL, logs, 1u, &out) == OTELK_ERR_INVAL);
    otelk_buf_free(&out);
}

int main(void)
{
    test_buf_ops();
    test_traceparent();
    test_tracestate();
    test_id_gen();
    test_sampler();
    test_histogram_bucket();
    test_otlp_traces();
    test_otlp_metrics();
    test_otlp_logs();
    printf("test_otelk_core: OK (%d checks)\n", g_checks);
    return 0;
}
