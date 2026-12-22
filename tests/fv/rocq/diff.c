// Runs the real C arithmetic kernels and prints "op inputs result" lines for driver.ml (tools/fv.js --rocq).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-sat.h"
#include "core/dyn-smppk.h"
#include "core/dyn-tokbucket.h"
#include "core/jobqk/jobqk.h"
#include "core/mysqlk/mysqlk.h"
#include "core/grpck/grpck.h"
#include "core/arrowk/arrowk.h"
#include "core/parquetk/parquetk.h"
#include "core/mqttk/mqttk.h"
#include "core/natsk/natsk.h"
#include "core/otelk/otelk.h"
#include "dyna-io.h"
#include "lib/dyn-fuzzkit.h"

_Static_assert(sizeof(size_t) == 8 && sizeof(long long) == 8 && sizeof(unsigned) == 4, "the driver models LP64");

static FILE* out;
static unsigned long nvec;

#define VEC(...)                  \
    do {                          \
        fprintf(out, __VA_ARGS__); \
        nvec++;                   \
    } while (0)

static uint64_t edge[96];
static unsigned nedge;

static void edges_init(void)
{
    static const unsigned bits[] = { 2, 8, 16, 31, 32, 33, 52, 53, 54, 61, 62, 63 };
    static const uint64_t plain[] = { 0, 1, 2, 3, 999, 1000, 1001, 100000, 600000, UINT64_MAX, UINT64_MAX - 1,
        SIZE_MAX / 2 - 1, SIZE_MAX / 2, SIZE_MAX / 2 + 1, UINT64_MAX / 1000, UINT64_MAX / 1000 * 2 + 2 };
    size_t i;
    for (i = 0; i < sizeof plain / sizeof *plain; i++)
        edge[nedge++] = plain[i];
    for (i = 0; i < sizeof bits / sizeof *bits; i++) {
        uint64_t p = (uint64_t)1 << bits[i];
        edge[nedge++] = p - 1;
        edge[nedge++] = p;
        edge[nedge++] = p + 1;
    }
}

/* Half edge values, half random with a random bit width so small and huge both occur. */
static uint64_t pick(fk_rng_t* r)
{
    uint64_t v;
    if (fk_chance(r, 40))
        return edge[fk_below(r, nedge)];
    v = fk_next(r);
    return v >> fk_below(r, 64);
}

static uint64_t upto(fk_rng_t* r, uint64_t max)
{
    uint64_t v = pick(r);
    return max == UINT64_MAX || v <= max ? v : fk_chance(r, 30) ? max : v % (max + 1);
}

static void v_mul_add(uint64_t a, uint64_t b)
{
    VEC("mul %llu %llu %llu\n", (unsigned long long)a, (unsigned long long)b, (unsigned long long)dyn_sat_mul(a, b));
    VEC("add %llu %llu %llu\n", (unsigned long long)a, (unsigned long long)b, (unsigned long long)dyn_sat_add(a, b));
}

static void v_three(uint64_t a, uint64_t b, uint64_t c)
{
    VEC("mul3 %llu %llu %llu %llu\n", (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
        (unsigned long long)dyn_sat_mul3(a, b, c));
    VEC("mla %llu %llu %llu %llu\n", (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
        (unsigned long long)dyn_sat_mla(a, b, c));
}

static void v_grow(uint64_t cap, uint64_t need, uint64_t first)
{
    VEC("grow %llu %llu %llu %llu\n", (unsigned long long)cap, (unsigned long long)need, (unsigned long long)first,
        (unsigned long long)dyn_sat_grow(cap, need, first));
}

static void v_snp(uint64_t o, uint64_t cap, int r)
{
    VEC("snp %llu %llu %d %llu\n", (unsigned long long)o, (unsigned long long)cap, r,
        (unsigned long long)dyn_snp_adv(o, cap, r));
}

/* With base 0 the C loop runs attempt times, so the harness keeps that attempt small. */
static void v_smpp(uint64_t base, uint64_t max, uint32_t attempt, uint32_t jitter)
{
    if (!base)
        attempt %= 4096u;
    VEC("smpp %llu %llu %u %u %llu\n", (unsigned long long)base, (unsigned long long)max, attempt, jitter,
        (unsigned long long)smppk_backoff(base, max, attempt, jitter));
}

static void v_jq(int64_t attempt, int64_t base, int64_t max, double jitter, uint64_t rnd)
{
    VEC("jq %lld %lld %lld %a %llu %lld\n", (long long)attempt, (long long)base, (long long)max, jitter,
        (unsigned long long)rnd, (long long)jq_backoff_ms(attempt, base, max, jitter, rnd));
}

static void v_refill(int64_t tokens, int64_t burst, uint32_t rate, uint64_t last, uint64_t now)
{
    VEC("refill %lld %lld %u %llu %llu %lld\n", (long long)tokens, (long long)burst, rate, (unsigned long long)last,
        (unsigned long long)now, (long long)dyn_tb_refill(tokens, burst, rate, last, now));
}

static void v_take(int64_t burst, int64_t cost, int64_t tokens)
{
    int64_t after = tokens;
    int ok = dyn_tb_take(&after, burst, cost);
    VEC("take %lld %lld %lld %d %lld\n", (long long)burst, (long long)cost, (long long)tokens, ok, (long long)after);
}

static void fmt_bytes_csv(char* dst, size_t cap, const uint8_t* p, size_t len)
{
    size_t pos = 0;
    if (len == 0) {
        dst[0] = '-';
        dst[1] = '\0';
        return;
    }
    for (size_t i = 0; i < len; i++) {
        int n = snprintf(dst + pos, cap - pos, i ? ",%u" : "%u", (unsigned)p[i]);
        if (n < 0 || (size_t)n >= cap - pos) {
            fprintf(stderr, "fmt_bytes_csv overflow\n");
            exit(2);
        }
        pos += (size_t)n;
    }
}

static void v_mlenenc_dec(const uint8_t* p, size_t len)
{
    char csv[128];
    uint8_t dummy = 0;
    size_t pos = 0;
    uint64_t val = 0;
    mysqlk_err_t rc = mysqlk_read_lenenc_int(p ? p : &dummy, len, &pos, &val);
    fmt_bytes_csv(csv, sizeof csv, p, len);
    if (rc == MYSQLK_OK)
        VEC("mlenenc_dec %s 1 %llu %zu\n", csv, (unsigned long long)val, pos);
    else
        VEC("mlenenc_dec %s 0 0 0\n", csv);
}

static void v_mlenenc_enc(uint64_t v)
{
    mysqlk_buf_t b;
    char csv[128];
    uint8_t with_tail[12];
    mysqlk_buf_init(&b);
    if (mysqlk_buf_put_lenenc_int(&b, v) != MYSQLK_OK) {
        fprintf(stderr, "mysqlk_buf_put_lenenc_int failed\n");
        exit(2);
    }
    fmt_bytes_csv(csv, sizeof csv, b.p, b.len);
    VEC("mlenenc_enc %llu %s\n", (unsigned long long)v, csv);
    v_mlenenc_dec(b.p, b.len);
    memcpy(with_tail, b.p, b.len);
    with_tail[b.len] = 0x5au;
    with_tail[b.len + 1] = 0xa5u;
    v_mlenenc_dec(with_tail, b.len + 2);
    mysqlk_buf_free(&b);
}

static void v_mpkt_split(const uint8_t* payload, size_t total_len)
{
    mysqlk_buf_t pkt;
    uint8_t seq = 0;
    size_t off = 0;
    char csv[128];
    size_t cpos = 0;
    unsigned nchunks = 0;

    mysqlk_buf_init(&pkt);
    if (mysqlk_pkt_write(&pkt, &seq, payload, total_len) != MYSQLK_OK) {
        fprintf(stderr, "mysqlk_pkt_write failed\n");
        exit(2);
    }
    while (off < pkt.len) {
        size_t consumed = 0, plen = 0;
        uint8_t pseq = 0;
        const uint8_t* pp = NULL;
        if (mysqlk_pkt_next(pkt.p + off, pkt.len - off, &consumed, &pseq, &pp, &plen) != MYSQLK_OK) {
            fprintf(stderr, "mysqlk_pkt_next failed\n");
            exit(2);
        }
        int n = snprintf(csv + cpos, sizeof csv - cpos, nchunks ? ",%zu" : "%zu", plen);
        if (n < 0 || (size_t)n >= sizeof csv - cpos) {
            fprintf(stderr, "mpkt_split csv overflow\n");
            exit(2);
        }
        cpos += (size_t)n;
        nchunks++;
        off += consumed;
    }
    VEC("mpkt_split %zu %s\n", total_len, csv);
    mysqlk_buf_free(&pkt);
}

static void v_mnull_bm(uint16_t ncols)
{
    mysqlk_col_t cols[128];
    mysqlk_cell_t cells[128];
    uint8_t pkt[256];
    size_t bmlen = 0;
    uint16_t col;

    memset(cols, 0, sizeof cols);
    for (col = 0; col < ncols; col++)
        cols[col].type = MYSQLK_TYPE_TINY;

    // Probe bitmap length from mysqlk_decode_bin_row with an all-NULL bitmap.
    pkt[0] = 0x00u;
    memset(pkt + 1, 0xffu, sizeof pkt - 1);
    for (size_t cand = 1; cand <= 64; cand++) {
        if (mysqlk_decode_bin_row(pkt, 1u + cand, cols, ncols, cells) == MYSQLK_OK) {
            bmlen = cand;
            break;
        }
    }
    if (!bmlen) {
        fprintf(stderr, "mnull_bm probe failed for ncols=%u\n", (unsigned)ncols);
        exit(2);
    }

    // Probe each (byte, bit) to observe which column mysqlk_decode_bin_row marks NULL.
    for (size_t bi = 0; bi < bmlen; bi++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            uint8_t mask = (uint8_t)(1u << bit);
            size_t plen = 1u + bmlen + (size_t)(ncols - 1u);
            memset(pkt, 0, sizeof pkt);
            pkt[0] = 0x00u;
            pkt[1u + bi] = mask;
            if (mysqlk_decode_bin_row(pkt, plen, cols, ncols, cells) == MYSQLK_OK) {
                for (col = 0; col < ncols; col++) {
                    if (cells[col].is_null)
                        VEC("mnull_bm %u %u %zu %zu %u\n", (unsigned)ncols, (unsigned)col, bmlen, bi, (unsigned)mask);
                }
            }
        }
    }
}

static void mysql_vectors(fk_rng_t* r)
{
    static const uint64_t lenenc_edges[] = {
        0, 1, 2, 127, 128, 249, 250, 251, 252, 253, 254, 255,
        256, 65534, 65535, 65536, 65537, 16777214, 16777215, 16777216, 16777217,
        0xffffffffull, 0x100000000ull, UINT64_MAX - 1, UINT64_MAX
    };
    static const size_t pkt_lens[] = {
        0, 1, 2, 250, 65535,
        MYSQLK_MAX_PKT_PAYLOAD - 2u, MYSQLK_MAX_PKT_PAYLOAD - 1u,
        MYSQLK_MAX_PKT_PAYLOAD, MYSQLK_MAX_PKT_PAYLOAD + 1u, MYSQLK_MAX_PKT_PAYLOAD + 2u,
        2u * MYSQLK_MAX_PKT_PAYLOAD - 1u, 2u * MYSQLK_MAX_PKT_PAYLOAD, 2u * MYSQLK_MAX_PKT_PAYLOAD + 1u
    };
    static const uint16_t bm_ncols[] = { 1, 2, 5, 6, 7, 8, 13, 14, 15, 16, 31, 32, 63, 64, 128 };
    uint8_t* scratch;

    for (size_t i = 0; i < sizeof lenenc_edges / sizeof *lenenc_edges; i++)
        v_mlenenc_enc(lenenc_edges[i]);
    for (unsigned i = 0; i < 500; i++)
        v_mlenenc_enc(pick(r));

    // Malformed, truncated, and non-canonical lenenc_int inputs.
    v_mlenenc_dec(NULL, 0);
    {
        uint8_t bad_fb[] = { 0xfbu };
        uint8_t bad_ff[] = { 0xffu };
        uint8_t noncan_fc[] = { 0xfcu, 0x05u, 0x00u };
        uint8_t noncan_fd[] = { 0xfdu, 0x05u, 0x00u, 0x00u };
        uint8_t noncan_fe[] = { 0xfeu, 0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
        v_mlenenc_dec(bad_fb, sizeof bad_fb);
        v_mlenenc_dec(bad_ff, sizeof bad_ff);
        v_mlenenc_dec(noncan_fc, sizeof noncan_fc);
        v_mlenenc_dec(noncan_fd, sizeof noncan_fd);
        v_mlenenc_dec(noncan_fe, sizeof noncan_fe);
        for (size_t n = 1; n < 3; n++)
            v_mlenenc_dec(noncan_fc, n);
        for (size_t n = 1; n < 4; n++)
            v_mlenenc_dec(noncan_fd, n);
        for (size_t n = 1; n < 9; n++)
            v_mlenenc_dec(noncan_fe, n);
    }

    scratch = (uint8_t*)calloc(1, 2u * MYSQLK_MAX_PKT_PAYLOAD + 1u);
    if (!scratch) {
        fprintf(stderr, "scratch alloc failed\n");
        exit(2);
    }
    for (size_t i = 0; i < sizeof pkt_lens / sizeof *pkt_lens; i++)
        v_mpkt_split(scratch, pkt_lens[i]);
    free(scratch);

    for (size_t i = 0; i < sizeof bm_ncols / sizeof *bm_ncols; i++)
        v_mnull_bm(bm_ncols[i]);
}

static void v_glpm_dec(const uint8_t* p, size_t len, uint32_t max_msg)
{
    char in_csv[512];
    char out_csv[512];
    uint8_t dummy = 0;
    uint8_t comp = 0;
    const uint8_t* payload = NULL;
    uint32_t plen = 0;
    size_t consumed = 0;
    grpck_err_t rc = grpck_lpm_decode_one(p ? p : &dummy, len, max_msg,
        &comp, &payload, &plen, &consumed);
    fmt_bytes_csv(in_csv, sizeof in_csv, p, len);
    if (rc == GRPCK_OK) {
        fmt_bytes_csv(out_csv, sizeof out_csv, payload, (size_t)plen);
        VEC("glpm_dec %s %u 1 %u %s %zu\n", in_csv, max_msg, (unsigned)comp, out_csv, consumed);
    } else {
        VEC("glpm_dec %s %u 0 0 - 0\n", in_csv, max_msg);
    }
}

static void v_glpm_enc(uint8_t comp, const uint8_t* payload, size_t len, uint32_t max_msg)
{
    grpck_buf_t b;
    char pay_csv[512];
    char out_csv[512];
    uint8_t with_tail[128];

    grpck_buf_init(&b);
    if (grpck_lpm_encode(&b, comp, payload, len, max_msg) != GRPCK_OK) {
        fprintf(stderr, "grpck_lpm_encode failed\n");
        exit(2);
    }
    fmt_bytes_csv(pay_csv, sizeof pay_csv, payload, len);
    fmt_bytes_csv(out_csv, sizeof out_csv, b.p, b.len);
    VEC("glpm_enc %u %s %s\n", (unsigned)comp, pay_csv, out_csv);
    v_glpm_dec(b.p, b.len, max_msg);
    if (b.len + 2u <= sizeof with_tail) {
        memcpy(with_tail, b.p, b.len);
        with_tail[b.len] = 0x5au;
        with_tail[b.len + 1u] = 0xa5u;
        v_glpm_dec(with_tail, b.len + 2u, max_msg);
    }
    if (len > 0u)
        v_glpm_dec(b.p, b.len - 1u, max_msg);
    if (len > 0u)
        v_glpm_dec(b.p, b.len, (uint32_t)(len - 1u));
    grpck_buf_free(&b);
}

static void v_gh2_hdr_pair(uint32_t flen, uint8_t ftype, uint8_t flags, uint32_t sid,
    const uint8_t* scratch)
{
    grpck_buf_t b;
    char hdr_csv[128];
    grpck_h2_frame_t frame;
    size_t consumed = 0;

    grpck_buf_init(&b);
    if (grpck_h2_write_frame(&b, ftype, flags, sid, flen ? scratch : NULL, flen) != GRPCK_OK) {
        fprintf(stderr, "grpck_h2_write_frame failed\n");
        exit(2);
    }
    fmt_bytes_csv(hdr_csv, sizeof hdr_csv, b.p, GRPCK_H2_FRAME_HDR_LEN);
    VEC("gh2_hdr_enc %u %u %u %u %s\n", flen, (unsigned)ftype, (unsigned)flags, sid, hdr_csv);

    memset(&frame, 0, sizeof frame);
    if (grpck_h2_frame_next(b.p, b.len, GRPCK_H2_MAX_FRAME_SIZE_LIMIT, &consumed, &frame) == GRPCK_OK) {
        VEC("gh2_hdr_dec %s 1 %u %u %u %u\n", hdr_csv, frame.length, (unsigned)frame.type,
            (unsigned)frame.flags, frame.stream_id);
    } else {
        VEC("gh2_hdr_dec %s 0 0 0 0 0\n", hdr_csv);
    }
    // Also test decode with reserved MSB set in stream_id byte.
    b.p[5] |= 0x80u;
    fmt_bytes_csv(hdr_csv, sizeof hdr_csv, b.p, GRPCK_H2_FRAME_HDR_LEN);
    memset(&frame, 0, sizeof frame);
    if (grpck_h2_frame_next(b.p, b.len, GRPCK_H2_MAX_FRAME_SIZE_LIMIT, &consumed, &frame) == GRPCK_OK) {
        VEC("gh2_hdr_dec %s 1 %u %u %u %u\n", hdr_csv, frame.length, (unsigned)frame.type,
            (unsigned)frame.flags, frame.stream_id);
    } else {
        VEC("gh2_hdr_dec %s 0 0 0 0 0\n", hdr_csv);
    }
    grpck_buf_free(&b);
}

static void v_gh2_win(int64_t win, uint32_t inc)
{
    int64_t after = win;
    grpck_err_t rc = grpck_h2_window_add(&after, inc);
    if (rc == GRPCK_OK)
        VEC("gh2_win %lld %u 1 %lld\n", (long long)win, inc, (long long)after);
    else
        VEC("gh2_win %lld %u 0 0\n", (long long)win, inc);
}

static void v_ghpack_dec(const uint8_t* p, size_t len, uint8_t prefix_bits)
{
    char csv[128];
    uint8_t dummy = 0;
    uint64_t val = 0;
    size_t consumed = 0;
    grpck_err_t rc = grpck_hpack_int_decode(p ? p : &dummy, len, prefix_bits, &val, &consumed);
    fmt_bytes_csv(csv, sizeof csv, p, len);
    if (rc == GRPCK_OK)
        VEC("ghpack_dec %s %u 1 %llu %zu\n", csv, (unsigned)prefix_bits,
            (unsigned long long)val, consumed);
    else
        VEC("ghpack_dec %s %u 0 0 0\n", csv, (unsigned)prefix_bits);
}

static void v_ghpack_enc(uint8_t mask, uint8_t bits, uint64_t val)
{
    grpck_buf_t b;
    char csv[128];
    uint8_t with_tail[32];

    grpck_buf_init(&b);
    if (grpck_hpack_int_encode(&b, mask, bits, val) != GRPCK_OK) {
        fprintf(stderr, "grpck_hpack_int_encode failed\n");
        exit(2);
    }
    fmt_bytes_csv(csv, sizeof csv, b.p, b.len);
    VEC("ghpack_enc %u %u %llu %s\n", (unsigned)mask, (unsigned)bits, (unsigned long long)val, csv);
    v_ghpack_dec(b.p, b.len, bits);
    memcpy(with_tail, b.p, b.len);
    with_tail[b.len] = 0x5au;
    with_tail[b.len + 1u] = 0xa5u;
    v_ghpack_dec(with_tail, b.len + 2u, bits);
    if (b.len > 1u)
        v_ghpack_dec(b.p, b.len - 1u, bits);
    grpck_buf_free(&b);
}

static void v_gto_enc(uint64_t ms)
{
    char buf[16];
    size_t len = 0;
    uint64_t val = 0;
    size_t i;

    if (grpck_timeout_encode_ms(ms, buf, &len) != GRPCK_OK || len < 2u) {
        fprintf(stderr, "grpck_timeout_encode_ms failed\n");
        exit(2);
    }
    for (i = 0; i < len - 1u; i++)
        val = val * 10ULL + (uint64_t)(buf[i] - '0');
    VEC("gto_enc %llu %llu %u\n", (unsigned long long)ms, (unsigned long long)val,
        (unsigned)(uint8_t)buf[len - 1u]);
}

static void v_gto_dec(uint64_t val, uint8_t unit_ch)
{
    char buf[32];
    int n = snprintf(buf, sizeof buf, "%llu%c", (unsigned long long)val, (char)unit_ch);
    uint64_t ns = 0;
    grpck_err_t rc = grpck_timeout_decode_ns(buf, (size_t)n, &ns);
    if (rc == GRPCK_OK)
        VEC("gto_dec %llu %u 1 %llu\n", (unsigned long long)val, (unsigned)unit_ch,
            (unsigned long long)ns);
    else
        VEC("gto_dec %llu %u 0 0\n", (unsigned long long)val, (unsigned)unit_ch);
}

static void grpc_vectors(fk_rng_t* r)
{
    static const uint32_t h2_lens[] = {
        0u, 1u, 7u, 255u, 256u, 16383u, 16384u, 65535u, 65536u, GRPCK_H2_MAX_FRAME_SIZE_LIMIT
    };
    static const uint32_t h2_sids[] = {
        0u, 1u, 2u, 3u, 0x7ffffffeu, 0x7fffffffu, 0x80000000u, 0x80000001u, 0xffffffffu
    };
    static const int64_t win_edges[] = {
        -2147483647LL, -65535LL, -1LL, 0LL, 1LL, 65535LL, 2147483646LL, 2147483647LL
    };
    static const uint32_t inc_edges[] = {
        0u, 1u, 2u, 65535u, 2147483646u, 2147483647u, 2147483648u, 0xffffffffu
    };
    static const uint64_t hpack_vals[] = {
        0ULL, 1ULL, 2ULL, 3ULL, 14ULL, 15ULL, 16ULL, 30ULL, 31ULL, 32ULL,
        62ULL, 63ULL, 64ULL, 126ULL, 127ULL, 128ULL, 254ULL, 255ULL, 256ULL,
        1337ULL, 16383ULL, 16384ULL, 0xffffffffULL, 0x100000000ULL,
        UINT64_MAX - 255ULL, UINT64_MAX - 1ULL, UINT64_MAX
    };
    static const uint8_t hpack_masks[] = { 0x00u, 0x20u, 0x40u, 0x80u, 0xe0u, 0xffu };
    static const uint64_t to_ms_edges[] = {
        0ULL, 1ULL, 999ULL, 1000ULL, 99999999ULL, 100000000ULL,
        99999999999ULL, 100000000000ULL,
        5999999940000ULL, 6000000000000ULL,
        359999996400000ULL, 360000000000000ULL,
        UINT64_MAX / 2ULL, UINT64_MAX - 1ULL, UINT64_MAX
    };
    static const uint8_t to_units[] = { 'n', 'u', 'm', 'S', 'M', 'H', 's', 'h', 'X', '0' };
    static const uint64_t to_vals[] = {
        0ULL, 1ULL, 42ULL, 5124095ULL, 5124096ULL, 99999998ULL, 99999999ULL, 100000000ULL
    };
    uint8_t* scratch;
    uint8_t pay[64];

    // LPM framing vectors.
    v_glpm_enc(0u, NULL, 0u, 0u);
    v_glpm_enc(1u, NULL, 0u, 1024u);
    for (unsigned i = 0; i < 64; i++)
        pay[i] = (uint8_t)(i * 3u + 1u);
    v_glpm_enc(0u, pay, 1u, 64u);
    v_glpm_enc(1u, pay, 16u, 64u);
    v_glpm_enc(0u, pay, 64u, 64u);
    for (unsigned i = 0; i < 200; i++) {
        size_t n = (size_t)fk_below(r, 48);
        for (size_t j = 0; j < n; j++)
            pay[j] = (uint8_t)(fk_next(r) & 0xffu);
        uint32_t lim = fk_chance(r, 30) ? 0u : (uint32_t)(n + fk_below(r, 32));
        v_glpm_enc((uint8_t)fk_below(r, 2), pay, n, lim);
    }
    // LPM bad comp and truncated headers.
    v_glpm_dec(NULL, 0u, 1024u);
    {
        uint8_t short4[] = { 0u, 0u, 0u, 0u };
        uint8_t bad_c2[] = { 2u, 0u, 0u, 0u, 0u };
        uint8_t bad_c255[] = { 255u, 0u, 0u, 0u, 1u, 0x41u };
        for (size_t n = 1; n <= 4; n++)
            v_glpm_dec(short4, n, 1024u);
        v_glpm_dec(bad_c2, sizeof bad_c2, 1024u);
        v_glpm_dec(bad_c255, sizeof bad_c255, 1024u);
    }

    // HTTP/2 9-byte frame header vectors.
    scratch = (uint8_t*)calloc(1, GRPCK_H2_MAX_FRAME_SIZE_LIMIT);
    if (!scratch) {
        fprintf(stderr, "grpc scratch alloc failed\n");
        exit(2);
    }
    for (size_t i = 0; i < sizeof h2_lens / sizeof *h2_lens; i++) {
        uint32_t sid = h2_sids[i % (sizeof h2_sids / sizeof *h2_sids)];
        v_gh2_hdr_pair(h2_lens[i], (uint8_t)(i % 10u), (uint8_t)((i * 37u) & 0xffu), sid, scratch);
    }
    for (size_t i = 0; i < sizeof h2_sids / sizeof *h2_sids; i++)
        v_gh2_hdr_pair(16u, (uint8_t)i, (uint8_t)(i * 17u), h2_sids[i], scratch);
    for (unsigned i = 0; i < 300; i++) {
        uint32_t flen = (uint32_t)fk_below(r, 256);
        uint8_t ftype = (uint8_t)(fk_next(r) & 0xffu);
        uint8_t flags = (uint8_t)(fk_next(r) & 0xffu);
        uint32_t sid = (uint32_t)fk_next(r);
        v_gh2_hdr_pair(flen, ftype, flags, sid, scratch);
    }
    // Truncated H2 frame headers (< 9 bytes).
    for (size_t n = 0; n < GRPCK_H2_FRAME_HDR_LEN; n++) {
        char csv[64];
        grpck_h2_frame_t frame;
        size_t consumed = 0;
        fmt_bytes_csv(csv, sizeof csv, scratch, n);
        if (grpck_h2_frame_next(scratch, n, GRPCK_H2_MAX_FRAME_SIZE_LIMIT, &consumed, &frame) == GRPCK_OK)
            VEC("gh2_hdr_dec %s 1 %u %u %u %u\n", csv, frame.length, (unsigned)frame.type,
                (unsigned)frame.flags, frame.stream_id);
        else
            VEC("gh2_hdr_dec %s 0 0 0 0 0\n", csv);
    }
    free(scratch);

    // HTTP/2 flow-control window_add vectors.
    for (size_t i = 0; i < sizeof win_edges / sizeof *win_edges; i++)
        for (size_t j = 0; j < sizeof inc_edges / sizeof *inc_edges; j++)
            v_gh2_win(win_edges[i], inc_edges[j]);
    for (unsigned i = 0; i < 400; i++) {
        int64_t win = (int64_t)(int32_t)fk_next(r);
        uint32_t inc = (uint32_t)fk_next(r);
        v_gh2_win(win, inc);
    }

    // RFC 7541 HPACK integer codec vectors.
    for (uint8_t bits = 1u; bits <= 8u; bits++) {
        for (size_t i = 0; i < sizeof hpack_vals / sizeof *hpack_vals; i++) {
            uint8_t mask = hpack_masks[(i + bits) % (sizeof hpack_masks / sizeof *hpack_masks)];
            v_ghpack_enc(mask, bits, hpack_vals[i]);
        }
    }
    for (unsigned i = 0; i < 400; i++) {
        uint8_t bits = (uint8_t)(1u + fk_below(r, 8));
        uint8_t mask = (uint8_t)(fk_next(r) & 0xffu);
        v_ghpack_enc(mask, bits, pick(r));
    }
    // Malformed HPACK integers: empty, bad prefix_bits, overflowed varint.
    v_ghpack_dec(NULL, 0u, 5u);
    {
        uint8_t one[] = { 0x05u };
        uint8_t ovf_shift63[] = { 0x1fu, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x02u };
        uint8_t ovf_add[] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x01u };
        uint8_t ovf_shift64[] = { 0x7fu, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x00u };
        v_ghpack_dec(one, sizeof one, 0u);
        v_ghpack_dec(one, sizeof one, 9u);
        v_ghpack_dec(ovf_shift63, sizeof ovf_shift63, 5u);
        v_ghpack_dec(ovf_add, sizeof ovf_add, 8u);
        v_ghpack_dec(ovf_shift64, sizeof ovf_shift64, 7u);
    }

    // grpc-timeout encode/decode vectors.
    for (size_t i = 0; i < sizeof to_ms_edges / sizeof *to_ms_edges; i++)
        v_gto_enc(to_ms_edges[i]);
    for (unsigned i = 0; i < 400; i++)
        v_gto_enc(pick(r));
    for (size_t i = 0; i < sizeof to_vals / sizeof *to_vals; i++)
        for (size_t j = 0; j < sizeof to_units / sizeof *to_units; j++)
            v_gto_dec(to_vals[i], to_units[j]);
    for (unsigned i = 0; i < 300; i++) {
        uint64_t val = upto(r, 100000005ULL);
        uint8_t unit = to_units[fk_below(r, (uint32_t)(sizeof to_units / sizeof *to_units))];
        v_gto_dec(val, unit);
    }
}

static void v_col_align8(size_t n)
{
    VEC("col_align8 %zu %zu\n", n, arrowk_align8(n));
}

static void v_col_bm_bytes(uint64_t n)
{
    VEC("col_bm_bytes %llu %zu\n", (unsigned long long)n, arrowk_bitmap_bytes(n));
}

static void v_col_bm_bits(uint64_t n)
{
    uint8_t bm[32];
    size_t nb = arrowk_bitmap_bytes(n);
    if (nb == 0u || nb > sizeof bm) {
        fprintf(stderr, "v_col_bm_bits out of range for n=%llu\n", (unsigned long long)n);
        exit(2);
    }
    for (uint64_t i = 0; i < n; i++) {
        size_t found_bi = nb;
        uint8_t found_mask = 0u;
        memset(bm, 0, nb);
        arrowk_bitmap_set(bm, i, 1);
        if (arrowk_bitmap_get(bm, i) != 1) {
            fprintf(stderr, "arrowk_bitmap_get mismatch after set\n");
            exit(2);
        }
        for (size_t bi = 0; bi < nb; bi++) {
            if (bm[bi] != 0u) {
                found_bi = bi;
                found_mask = bm[bi];
            }
        }
        arrowk_bitmap_set(bm, i, 0);
        if (arrowk_bitmap_get(bm, i) != 0) {
            fprintf(stderr, "arrowk_bitmap_get mismatch after clear\n");
            exit(2);
        }
        VEC("col_bm %llu %llu %zu %zu %u\n", (unsigned long long)n, (unsigned long long)i,
            nb, found_bi, (unsigned)found_mask);
    }
}

static void v_col_zz_enc(int64_t v)
{
    VEC("col_zz_enc %lld %llu\n", (long long)v, (unsigned long long)parquetk_zigzag_enc64(v));
}

static void v_col_zz_dec(uint64_t u)
{
    VEC("col_zz_dec %llu %lld\n", (unsigned long long)u, (long long)parquetk_zigzag_dec64(u));
}

static void v_col_varint_dec(const uint8_t* p, size_t len)
{
    char csv[128];
    uint8_t dummy = 0;
    uint64_t val = 0;
    size_t consumed = 0;
    parquetk_err_t rc = parquetk_varint_dec(p ? p : &dummy, len, &val, &consumed);
    fmt_bytes_csv(csv, sizeof csv, p, len);
    if (rc == PARQUETK_OK)
        VEC("col_varint_dec %s 1 %llu %zu\n", csv, (unsigned long long)val, consumed);
    else
        VEC("col_varint_dec %s 0 0 0\n", csv);
}

static void v_col_varint_enc(uint64_t u)
{
    uint8_t buf[10];
    uint8_t with_tail[12];
    size_t len = 0;
    char csv[128];
    if (parquetk_varint_enc(u, buf, &len) != PARQUETK_OK || len == 0u || len > 10u) {
        fprintf(stderr, "parquetk_varint_enc failed\n");
        exit(2);
    }
    fmt_bytes_csv(csv, sizeof csv, buf, len);
    VEC("col_varint_enc %llu %s\n", (unsigned long long)u, csv);
    v_col_varint_dec(buf, len);
    memcpy(with_tail, buf, len);
    with_tail[len] = 0x5au;
    with_tail[len + 1u] = 0xa5u;
    v_col_varint_dec(with_tail, len + 2u);
    if (len > 1u)
        v_col_varint_dec(buf, len - 1u);
}

static void columnar_vectors(fk_rng_t* r)
{
    static const size_t align_edges[] = {
        0u, 1u, 2u, 7u, 8u, 9u, 15u, 16u, 17u, 63u, 64u, 65u,
        255u, 256u, 4095u, 4096u, 65535u, 65536u,
        SIZE_MAX - 16u, SIZE_MAX - 15u, SIZE_MAX - 9u, SIZE_MAX - 8u, SIZE_MAX - 7u
    };
    static const uint64_t bm_byte_edges[] = {
        0ULL, 1ULL, 2ULL, 7ULL, 8ULL, 9ULL, 15ULL, 16ULL, 63ULL, 64ULL, 65ULL,
        UINT32_MAX, (uint64_t)UINT32_MAX + 1ULL,
        UINT64_MAX - 8ULL, UINT64_MAX - 7ULL, UINT64_MAX - 1ULL, UINT64_MAX
    };
    static const uint64_t bm_bit_ns[] = { 1, 2, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 128 };
    static const int64_t zz_s_edges[] = {
        INT64_MIN, INT64_MIN + 1, -1000000LL, -65536LL, -128LL, -2LL, -1LL,
        0LL, 1LL, 2LL, 127LL, 65535LL, 1000000LL, INT64_MAX - 1, INT64_MAX
    };
    static const uint64_t zz_u_edges[] = {
        0ULL, 1ULL, 2ULL, 3ULL, 127ULL, 128ULL, 255ULL, 65535ULL, UINT32_MAX,
        (uint64_t)INT64_MAX, (uint64_t)INT64_MAX + 1ULL,
        UINT64_MAX - 2ULL, UINT64_MAX - 1ULL, UINT64_MAX
    };
    static const uint64_t varint_edges[] = {
        0ULL, 1ULL, 127ULL, 128ULL, 255ULL, 16383ULL, 16384ULL,
        (1ULL << 21) - 1ULL, 1ULL << 21, (1ULL << 28) - 1ULL, 1ULL << 28,
        (1ULL << 35) - 1ULL, 1ULL << 35, (1ULL << 42) - 1ULL, 1ULL << 42,
        (1ULL << 49) - 1ULL, 1ULL << 49, (1ULL << 56) - 1ULL, 1ULL << 56,
        (1ULL << 63) - 1ULL, 1ULL << 63, UINT64_MAX - 1ULL, UINT64_MAX
    };

    for (size_t i = 0; i < sizeof align_edges / sizeof *align_edges; i++)
        v_col_align8(align_edges[i]);
    for (unsigned i = 0; i < 400; i++)
        v_col_align8((size_t)upto(r, SIZE_MAX - 7u));

    for (size_t i = 0; i < sizeof bm_byte_edges / sizeof *bm_byte_edges; i++)
        v_col_bm_bytes(bm_byte_edges[i]);
    for (unsigned i = 0; i < 400; i++)
        v_col_bm_bytes(pick(r));
    for (size_t i = 0; i < sizeof bm_bit_ns / sizeof *bm_bit_ns; i++)
        v_col_bm_bits(bm_bit_ns[i]);

    for (size_t i = 0; i < sizeof zz_s_edges / sizeof *zz_s_edges; i++)
        v_col_zz_enc(zz_s_edges[i]);
    for (unsigned i = 0; i < 500; i++)
        v_col_zz_enc((int64_t)pick(r));

    for (size_t i = 0; i < sizeof zz_u_edges / sizeof *zz_u_edges; i++)
        v_col_zz_dec(zz_u_edges[i]);
    for (unsigned i = 0; i < 500; i++)
        v_col_zz_dec(pick(r));

    for (size_t i = 0; i < sizeof varint_edges / sizeof *varint_edges; i++)
        v_col_varint_enc(varint_edges[i]);
    for (unsigned i = 0; i < 500; i++)
        v_col_varint_enc(pick(r));

    // Malformed, truncated, and overlong (>10-byte) ULEB128 varint inputs.
    v_col_varint_dec(NULL, 0u);
    {
        uint8_t trunc1[] = { 0x80u };
        uint8_t trunc9[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u };
        uint8_t ovf_b2[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x02u };
        uint8_t ovf_ff2[] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x02u };
        uint8_t ovf_cont10[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u };
        uint8_t overlong11[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x00u };
        uint8_t valid_zero10[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x00u };
        uint8_t valid_max10[] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x01u };
        v_col_varint_dec(trunc1, sizeof trunc1);
        v_col_varint_dec(trunc9, sizeof trunc9);
        v_col_varint_dec(ovf_b2, sizeof ovf_b2);
        v_col_varint_dec(ovf_ff2, sizeof ovf_ff2);
        v_col_varint_dec(ovf_cont10, sizeof ovf_cont10);
        v_col_varint_dec(overlong11, sizeof overlong11);
        v_col_varint_dec(valid_zero10, sizeof valid_zero10);
        v_col_varint_dec(valid_max10, sizeof valid_max10);
    }
}

static void v_mqtt_vbi_dec(const uint8_t* p, size_t len)
{
    char csv[128];
    uint8_t dummy = 0;
    uint32_t val = 0;
    size_t consumed = 0;
    mqttk_err_t rc = mqttk_vbi_decode(p ? p : &dummy, len, &val, &consumed);
    fmt_bytes_csv(csv, sizeof csv, p, len);
    if (rc == MQTTK_OK)
        VEC("mqtt_vbi_dec %s 1 %u %zu\n", csv, val, consumed);
    else
        VEC("mqtt_vbi_dec %s 0 0 0\n", csv);
}

static void v_mqtt_vbi_enc(uint32_t v)
{
    uint8_t buf[4];
    uint8_t with_tail[6];
    size_t len = 0;
    char csv[128];
    if (mqttk_vbi_encode(v, buf, &len) != MQTTK_OK || len == 0u || len > 4u) {
        fprintf(stderr, "mqttk_vbi_encode failed\n");
        exit(2);
    }
    fmt_bytes_csv(csv, sizeof csv, buf, len);
    VEC("mqtt_vbi_enc %u %s\n", v, csv);
    v_mqtt_vbi_dec(buf, len);
    memcpy(with_tail, buf, len);
    with_tail[len] = 0x5au;
    with_tail[len + 1u] = 0xa5u;
    v_mqtt_vbi_dec(with_tail, len + 2u);
    if (len > 1u)
        v_mqtt_vbi_dec(buf, len - 1u);
}

static void v_mqtt_match(const char* filter, size_t flen, const char* topic, size_t tlen)
{
    char fcsv[256];
    char tcsv[256];
    int m = mqttk_topic_match(filter, flen, topic, tlen);
    fmt_bytes_csv(fcsv, sizeof fcsv, (const uint8_t*)filter, flen);
    fmt_bytes_csv(tcsv, sizeof tcsv, (const uint8_t*)topic, tlen);
    VEC("mqtt_match %s %s %d\n", fcsv, tcsv, m ? 1 : 0);
}

static void v_nats_match(const char* pat, size_t plen, const char* subj, size_t slen)
{
    char pcsv[256];
    char scsv[256];
    int m = natsk_subject_match(pat, plen, subj, slen);
    fmt_bytes_csv(pcsv, sizeof pcsv, (const uint8_t*)pat, plen);
    fmt_bytes_csv(scsv, sizeof scsv, (const uint8_t*)subj, slen);
    VEC("nats_match %s %s %d\n", pcsv, scsv, m ? 1 : 0);
}

static void pubsub_vectors(fk_rng_t* r)
{
    static const uint32_t vbi_edges[] = {
        0u, 1u, 2u, 126u, 127u, 128u, 129u, 255u,
        16382u, 16383u, 16384u, 16385u,
        2097150u, 2097151u, 2097152u, 2097153u,
        MQTTK_VBI_MAX - 1u, MQTTK_VBI_MAX
    };
    static const char* mqtt_filters[] = {
        "#", "+", "+/+", "/", "/+", "+/", "/#",
        "a", "a/b", "a/b/c", "a/+", "+/b", "a/+/c", "a/#", "a/b/#",
        "$SYS/#", "$SYS/+", "$SYS/broker/clients",
        "", "a/#/b", "a#", "a+", "+a", "a/b+/c"
    };
    static const char* mqtt_topics[] = {
        "a", "b", "/", "/a", "a/", "a/b", "a/b/c", "a/x/c", "a/b/c/d",
        "$SYS", "$SYS/broker", "$SYS/broker/clients", "$a/b",
        "", "a+b", "a#b", "+", "#"
    };
    static const char* nats_pats[] = {
        ">", "*", "*.*", "a", "a.b", "a.b.c", "a.*", "*.b", "a.*.c", "a.>", "a.b.>",
        "", ".", ".a", "a.", "a..b", "a.>.b", "a*", "*a", "a>", ">a", "a b", "a\tb"
    };
    static const char* nats_subjs[] = {
        "a", "b", "a.b", "a.b.c", "a.x.c", "a.b.c.d", "x.b",
        "", ".", ".a", "a.", "a..b", "a.*", "a.>", "*", ">", "a b", "a\rb"
    };

    for (size_t i = 0; i < sizeof vbi_edges / sizeof *vbi_edges; i++)
        v_mqtt_vbi_enc(vbi_edges[i]);
    for (unsigned i = 0; i < 500; i++)
        v_mqtt_vbi_enc((uint32_t)upto(r, MQTTK_VBI_MAX));

    // Malformed, truncated, non-canonical, and overlong (>4-byte) MQTT VBI inputs.
    v_mqtt_vbi_dec(NULL, 0u);
    {
        uint8_t t1[] = { 0x80u };
        uint8_t t2[] = { 0x80u, 0x80u };
        uint8_t t3[] = { 0x80u, 0x80u, 0x80u };
        uint8_t t4[] = { 0x80u, 0x80u, 0x80u, 0x80u };
        uint8_t o5[] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x01u };
        uint8_t nc2[] = { 0x80u, 0x00u };
        uint8_t nc2b[] = { 0x81u, 0x00u };
        uint8_t nc3[] = { 0x80u, 0x80u, 0x00u };
        uint8_t nc4[] = { 0x80u, 0x80u, 0x80u, 0x00u };
        uint8_t ok4[] = { 0xffu, 0xffu, 0xffu, 0x7fu };
        v_mqtt_vbi_dec(t1, sizeof t1);
        v_mqtt_vbi_dec(t2, sizeof t2);
        v_mqtt_vbi_dec(t3, sizeof t3);
        v_mqtt_vbi_dec(t4, sizeof t4);
        v_mqtt_vbi_dec(o5, sizeof o5);
        v_mqtt_vbi_dec(nc2, sizeof nc2);
        v_mqtt_vbi_dec(nc2b, sizeof nc2b);
        v_mqtt_vbi_dec(nc3, sizeof nc3);
        v_mqtt_vbi_dec(nc4, sizeof nc4);
        v_mqtt_vbi_dec(ok4, sizeof ok4);
    }
    for (unsigned i = 0; i < 200; i++) {
        uint8_t raw[5];
        size_t n = 1u + (size_t)fk_below(r, 5);
        for (size_t j = 0; j < n; j++)
            raw[j] = (uint8_t)(fk_next(r) & 0xffu);
        v_mqtt_vbi_dec(raw, n);
    }

    // MQTT topic wildcard matching cross-product plus NUL-byte and randomized pairs.
    for (size_t i = 0; i < sizeof mqtt_filters / sizeof *mqtt_filters; i++)
        for (size_t j = 0; j < sizeof mqtt_topics / sizeof *mqtt_topics; j++)
            v_mqtt_match(mqtt_filters[i], strlen(mqtt_filters[i]), mqtt_topics[j], strlen(mqtt_topics[j]));
    {
        static const char nul_f[] = { 'a', '\0', 'b' };
        static const char nul_t[] = { 'a', '/', '\0' };
        v_mqtt_match(nul_f, sizeof nul_f, "a/b", 3u);
        v_mqtt_match("#", 1u, nul_t, sizeof nul_t);
    }
    {
        static const char mqtt_alpha[] = "ab/$+#";
        char fbuf[16];
        char tbuf[16];
        for (unsigned i = 0; i < 300; i++) {
            size_t fl = (size_t)fk_below(r, 10);
            size_t tl = (size_t)fk_below(r, 10);
            for (size_t j = 0; j < fl; j++)
                fbuf[j] = mqtt_alpha[fk_below(r, 6)];
            for (size_t j = 0; j < tl; j++)
                tbuf[j] = mqtt_alpha[fk_below(r, 4)];
            v_mqtt_match(fbuf, fl, tbuf, tl);
        }
    }

    // NATS subject wildcard matching cross-product plus NUL-byte and randomized pairs.
    for (size_t i = 0; i < sizeof nats_pats / sizeof *nats_pats; i++)
        for (size_t j = 0; j < sizeof nats_subjs / sizeof *nats_subjs; j++)
            v_nats_match(nats_pats[i], strlen(nats_pats[i]), nats_subjs[j], strlen(nats_subjs[j]));
    {
        static const char nul_p[] = { 'a', '\0', 'b' };
        static const char nul_s[] = { 'a', '.', '\0' };
        v_nats_match(nul_p, sizeof nul_p, "a.b", 3u);
        v_nats_match(">", 1u, nul_s, sizeof nul_s);
    }
    {
        static const char nats_alpha[] = "ab.*> ";
        char pbuf[16];
        char sbuf[16];
        for (unsigned i = 0; i < 300; i++) {
            size_t pl = (size_t)fk_below(r, 10);
            size_t sl = (size_t)fk_below(r, 10);
            for (size_t j = 0; j < pl; j++)
                pbuf[j] = nats_alpha[fk_below(r, 6)];
            for (size_t j = 0; j < sl; j++)
                sbuf[j] = nats_alpha[fk_below(r, 4)];
            v_nats_match(pbuf, pl, sbuf, sl);
        }
    }
}

static void fmt_i64_csv(char* dst, size_t cap, const int64_t* p, size_t len)
{
    size_t pos = 0;
    if (len == 0) {
        dst[0] = '-';
        dst[1] = '\0';
        return;
    }
    for (size_t i = 0; i < len; i++) {
        int n = snprintf(dst + pos, cap - pos, i ? ",%lld" : "%lld", (long long)p[i]);
        if (n < 0 || (size_t)n >= cap - pos) {
            fprintf(stderr, "fmt_i64_csv overflow\n");
            exit(2);
        }
        pos += (size_t)n;
    }
}

static void v_otel_tp_parse(const char* s, size_t len)
{
    char in_csv[512];
    char tid_csv[128];
    char sid_csv[64];
    otelk_traceparent_t tp;
    char dummy = 0;
    otelk_err_t rc = otelk_parse_traceparent(s ? s : &dummy, len, &tp);
    fmt_bytes_csv(in_csv, sizeof in_csv, (const uint8_t*)s, len);
    if (rc == OTELK_OK) {
        fmt_bytes_csv(tid_csv, sizeof tid_csv, tp.trace_id, 16u);
        fmt_bytes_csv(sid_csv, sizeof sid_csv, tp.span_id, 8u);
        VEC("otel_tp_parse %s 1 %u %s %s %u\n", in_csv, (unsigned)tp.version, tid_csv, sid_csv, (unsigned)tp.flags);
    } else {
        VEC("otel_tp_parse %s 0 0 - - 0\n", in_csv);
    }
}

static void v_otel_tp_fmt(const otelk_traceparent_t* tp)
{
    char out_buf[56];
    char tid_csv[128];
    char sid_csv[64];
    char out_csv[512];
    if (otelk_format_traceparent(tp, out_buf) != OTELK_OK) {
        fprintf(stderr, "otelk_format_traceparent failed\n");
        exit(2);
    }
    fmt_bytes_csv(tid_csv, sizeof tid_csv, tp->trace_id, 16u);
    fmt_bytes_csv(sid_csv, sizeof sid_csv, tp->span_id, 8u);
    fmt_bytes_csv(out_csv, sizeof out_csv, (const uint8_t*)out_buf, OTELK_TRACEPARENT_LEN);
    VEC("otel_tp_fmt %u %s %s %u %s\n", (unsigned)tp->version, tid_csv, sid_csv, (unsigned)tp->flags, out_csv);
    v_otel_tp_parse(out_buf, OTELK_TRACEPARENT_LEN);
}

static void v_otel_sample(const uint8_t tid[16], double ratio, uint64_t thresh)
{
    char tid_csv[128];
    int dec = otelk_sample_ratio_decision(tid, ratio);
    fmt_bytes_csv(tid_csv, sizeof tid_csv, tid, 16u);
    VEC("otel_sample %s %llu %d\n", tid_csv, (unsigned long long)thresh, dec ? 1 : 0);
}

static void v_otel_hist(int64_t val, const int64_t* bounds, size_t nbounds)
{
    double dbounds[32];
    char bcsv[512];
    if (nbounds > 32u) {
        fprintf(stderr, "v_otel_hist nbounds > 32\n");
        exit(2);
    }
    for (size_t i = 0; i < nbounds; i++)
        dbounds[i] = (double)bounds[i];
    size_t b = otelk_histogram_bucket((double)val, nbounds ? dbounds : NULL, nbounds);
    fmt_i64_csv(bcsv, sizeof bcsv, bounds, nbounds);
    VEC("otel_hist %lld %s %zu\n", (long long)val, bcsv, b);
}

static void otel_vectors(fk_rng_t* r)
{
    static const uint8_t vers[] = { 0u, 1u, 2u, 15u, 16u, 127u, 253u, 254u };
    static const uint8_t flags_edges[] = { 0u, 1u, 2u, 15u, 16u, 127u, 254u, 255u };
    static const uint32_t ratio_ks[] = { 0u, 1u, 2u, 128u, 1024u, 16384u, 32768u, 49152u, 65535u, 65536u };
    static const int64_t otel_std_bounds[] = { 0, 5, 10, 25, 50, 75, 100, 250, 500, 1000 };
    static const int64_t neg_bounds[] = { -100, -10, -1, 0, 1, 10, 100 };
    static const int64_t dup_bounds[] = { 0, 0, 5, 5, 10 };
    static const int64_t single_bound[] = { 42 };
    otelk_traceparent_t tp;
    char ext_buf[72];

    // Valid traceparent format + parse roundtrips across versions and flags.
    for (size_t vi = 0; vi < sizeof vers / sizeof *vers; vi++) {
        memset(&tp, 0, sizeof tp);
        tp.version = vers[vi];
        tp.trace_id[15] = 1u;
        tp.span_id[7] = 1u;
        tp.flags = flags_edges[vi % (sizeof flags_edges / sizeof *flags_edges)];
        v_otel_tp_fmt(&tp);

        // Test future-version extension rules (-extra vs xextra).
        if (otelk_format_traceparent(&tp, ext_buf) == OTELK_OK) {
            memcpy(ext_buf + 55, "-ext123", 7u);
            v_otel_tp_parse(ext_buf, 62u);
            ext_buf[55] = 'x';
            v_otel_tp_parse(ext_buf, 62u);
        }
    }
    for (unsigned i = 0; i < 200; i++) {
        tp.version = (uint8_t)fk_below(r, 255);
        for (size_t j = 0; j < 16u; j++)
            tp.trace_id[j] = (uint8_t)(fk_next(r) & 0xffu);
        for (size_t j = 0; j < 8u; j++)
            tp.span_id[j] = (uint8_t)(fk_next(r) & 0xffu);
        tp.trace_id[i % 16u] |= 1u;
        tp.span_id[i % 8u] |= 1u;
        tp.flags = (uint8_t)(fk_next(r) & 0xffu);
        v_otel_tp_fmt(&tp);
    }

    // Invalid traceparent strings: ff version, uppercase hex, zero IDs, bad dashes, truncated.
    {
        static const char* bad_tps[] = {
            "",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0",
            "ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
            "00-00000000000000000000000000000000-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-0000000000000000-01",
            "00-4BF92F3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00F067aa0ba902b7-01",
            "0A-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0A",
            "00_4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736_00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7_01",
            "00-4bf92f3577b34da6a3ce929d0e0e473g-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e473/-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e473:-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e473`-00f067aa0ba902b7-01",
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-extra",
            "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01xextra",
            "01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-extra",
            "fe-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-ff-"
        };
        for (size_t i = 0; i < sizeof bad_tps / sizeof *bad_tps; i++)
            v_otel_tp_parse(bad_tps[i], strlen(bad_tps[i]));
    }

    // TraceIdRatio sampler vectors using exact dyadic ratios k / 2^16 (thresh = k << 40).
    for (size_t ki = 0; ki < sizeof ratio_ks / sizeof *ratio_ks; ki++) {
        uint32_t k = ratio_ks[ki];
        double ratio = (double)k / 65536.0;
        uint64_t thresh = (uint64_t)k << 40;
        uint8_t tid[16];
        memset(tid, 0, sizeof tid);
        // Probe boundary values: low56 = 0, thresh - 1, thresh, thresh + 1, max56.
        uint64_t probes[5] = {
            0ULL,
            thresh > 0ULL ? thresh - 1ULL : 0ULL,
            thresh < (1ULL << 56) ? thresh : (1ULL << 56) - 1ULL,
            thresh + 1ULL < (1ULL << 56) ? thresh + 1ULL : (1ULL << 56) - 1ULL,
            (1ULL << 56) - 1ULL
        };
        for (size_t pi = 0; pi < 5u; pi++) {
            uint64_t lo56 = probes[pi];
            tid[0] = (uint8_t)(ki + 1u);
            for (size_t b = 0; b < 7u; b++)
                tid[9u + b] = (uint8_t)((lo56 >> (48u - b * 8u)) & 0xffu);
            v_otel_sample(tid, ratio, thresh);
        }
    }
    // Out-of-range ratios: negative, NaN -> thresh=0; >1, +Inf -> thresh=2^56.
    {
        uint8_t tid[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 0x80, 0, 0, 0, 0, 0, 1 };
        v_otel_sample(tid, -0.5, 0ULL);
        v_otel_sample(tid, NAN, 0ULL);
        v_otel_sample(tid, 1.5, 1ULL << 56);
        v_otel_sample(tid, INFINITY, 1ULL << 56);
    }
    for (unsigned i = 0; i < 300; i++) {
        uint8_t tid[16];
        uint32_t k = (uint32_t)fk_below(r, 65537u);
        for (size_t j = 0; j < 16u; j++)
            tid[j] = (uint8_t)(fk_next(r) & 0xffu);
        v_otel_sample(tid, (double)k / 65536.0, (uint64_t)k << 40);
    }

    // Explicit histogram bucket search vectors (empty, single, standard, negative, duplicate, random).
    v_otel_hist(0, NULL, 0u);
    v_otel_hist(-5, NULL, 0u);
    v_otel_hist(41, single_bound, 1u);
    v_otel_hist(42, single_bound, 1u);
    v_otel_hist(43, single_bound, 1u);
    for (size_t i = 0; i < sizeof otel_std_bounds / sizeof *otel_std_bounds; i++) {
        v_otel_hist(otel_std_bounds[i] - 1, otel_std_bounds, sizeof otel_std_bounds / sizeof *otel_std_bounds);
        v_otel_hist(otel_std_bounds[i], otel_std_bounds, sizeof otel_std_bounds / sizeof *otel_std_bounds);
        v_otel_hist(otel_std_bounds[i] + 1, otel_std_bounds, sizeof otel_std_bounds / sizeof *otel_std_bounds);
    }
    for (size_t i = 0; i < sizeof neg_bounds / sizeof *neg_bounds; i++) {
        v_otel_hist(neg_bounds[i] - 1, neg_bounds, sizeof neg_bounds / sizeof *neg_bounds);
        v_otel_hist(neg_bounds[i], neg_bounds, sizeof neg_bounds / sizeof *neg_bounds);
        v_otel_hist(neg_bounds[i] + 1, neg_bounds, sizeof neg_bounds / sizeof *neg_bounds);
    }
    for (int64_t v = -1; v <= 11; v++)
        v_otel_hist(v, dup_bounds, sizeof dup_bounds / sizeof *dup_bounds);
    for (unsigned i = 0; i < 300; i++) {
        int64_t b[16];
        size_t nb = (size_t)fk_below(r, 17u);
        int64_t cur = (int64_t)fk_below(r, 2001u) - 1000;
        for (size_t j = 0; j < nb; j++) {
            cur += (int64_t)fk_below(r, 50u);
            b[j] = cur;
        }
        int64_t val = (int64_t)fk_below(r, 3001u) - 1200;
        v_otel_hist(val, b, nb);
    }
}

static void fmt_u64_csv(char* dst, size_t cap, const uint64_t* p, size_t len)
{
    size_t pos = 0;
    if (len == 0) {
        dst[0] = '-';
        dst[1] = '\0';
        return;
    }
    for (size_t i = 0; i < len; i++) {
        int n = snprintf(dst + pos, cap - pos, i ? ",%llu" : "%llu", (unsigned long long)p[i]);
        if (n < 0 || (size_t)n >= cap - pos) {
            fprintf(stderr, "fmt_u64_csv overflow\n");
            exit(2);
        }
        pos += (size_t)n;
    }
}

static void v_iobuf_consume(size_t cap, size_t len, size_t rpos, size_t n)
{
    dyn_iobuf_t b;
    uint8_t snap[4096];
    size_t unread_before = len - rpos;
    size_t expected_unread = n >= unread_before ? 0u : unread_before - n;

    dyn_iobuf_init(&b);
    if (cap > b.cap && dyn_iobuf_reserve(&b, cap) < 0) {
        fprintf(stderr, "dyn_iobuf_reserve failed\n");
        exit(2);
    }
    for (size_t i = 0; i < len; i++) {
        b.data[i] = (uint8_t)((i * 31u + 7u) & 0xffu);
        snap[i] = b.data[i];
    }
    b.len = len;
    b.rpos = rpos;
    dyn_iobuf_consume(&b, n);
    if (b.rpos > b.len || b.len - b.rpos != expected_unread) {
        fprintf(stderr, "dyn_iobuf_consume invariant broken\n");
        exit(2);
    }
    if (expected_unread > 0u && memcmp(b.data + b.rpos, snap + rpos + n, expected_unread) != 0) {
        fprintf(stderr, "dyn_iobuf_consume unread bytes corrupted\n");
        exit(2);
    }
    VEC("iobuf_consume %zu %zu %zu %zu %zu\n", rpos, len, n, b.rpos, b.len);
    dyn_iobuf_free(&b);
}

static void v_iobuf_compact(size_t cap, size_t len, size_t rpos)
{
    dyn_iobuf_t b;
    uint8_t snap[4096];
    size_t unread_before = len >= rpos ? len - rpos : 0u;
    int moved;

    dyn_iobuf_init(&b);
    if (cap > b.cap && dyn_iobuf_reserve(&b, cap) < 0) {
        fprintf(stderr, "dyn_iobuf_reserve failed\n");
        exit(2);
    }
    b.cap = cap;
    for (size_t i = 0; i < len; i++) {
        b.data[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
        snap[i] = b.data[i];
    }
    b.len = len;
    b.rpos = rpos;
    dyn_iobuf_compact(&b);
    moved = (rpos > 0u && rpos < len && b.rpos == 0u) ? 1 : 0;
    if (b.rpos > b.len || b.len - b.rpos != unread_before) {
        fprintf(stderr, "dyn_iobuf_compact invariant broken\n");
        exit(2);
    }
    if (unread_before > 0u && memcmp(b.data + b.rpos, snap + rpos, unread_before) != 0) {
        fprintf(stderr, "dyn_iobuf_compact unread bytes corrupted\n");
        exit(2);
    }
    VEC("iobuf_compact %zu %zu %zu %zu %zu %d\n", rpos, len, cap, b.rpos, b.len, moved);
    dyn_iobuf_free(&b);
}

static void v_wq_advance(const uint64_t* q, size_t qlen, uint64_t n)
{
    uint64_t rem[32];
    size_t rlen = 0;
    size_t cbs = 0;
    uint64_t left = n;
    char qcsv[512];
    char rcsv[512];

    for (size_t i = 0; i < qlen; i++) {
        if (left == 0ULL) {
            rem[rlen++] = q[i];
            continue;
        }
        if (left < q[i]) {
            rem[rlen++] = q[i] - left;
            left = 0ULL;
        } else {
            left -= q[i];
            cbs++;
        }
    }
    fmt_u64_csv(qcsv, sizeof qcsv, q, qlen);
    fmt_u64_csv(rcsv, sizeof rcsv, rem, rlen);
    VEC("wq_advance %s %llu %s %zu\n", qcsv, (unsigned long long)n, rcsv, cbs);
}

static void io_core_vectors(fk_rng_t* r)
{
    static const size_t caps[] = { 1u, 2u, 3u, 88u, 255u, 256u, 257u, 512u, 1024u };

    // Edge cases for dyn_iobuf_consume and dyn_iobuf_compact.
    for (size_t ci = 0; ci < sizeof caps / sizeof *caps; ci++) {
        size_t cap = caps[ci];
        size_t half = cap / 2u;
        size_t lens[6] = { 0u, 1u, half, half + 1u, cap - 1u, cap };
        for (size_t li = 0; li < 6u; li++) {
            size_t len = lens[li] <= cap ? lens[li] : cap;
            size_t rposs[6] = { 0u, 1u, half > 0u ? half - 1u : 0u, half, half + 1u, len };
            for (size_t ri = 0; ri < 6u; ri++) {
                size_t rpos = rposs[ri] <= len ? rposs[ri] : len;
                v_iobuf_compact(cap, len, rpos);
                v_iobuf_consume(cap, len, rpos, 0u);
                v_iobuf_consume(cap, len, rpos, 1u);
                if (len > rpos)
                    v_iobuf_consume(cap, len, rpos, len - rpos - 1u);
                v_iobuf_consume(cap, len, rpos, len - rpos);
                v_iobuf_consume(cap, len, rpos, len - rpos + 5u);
            }
        }
    }
    // Randomized dyn_iobuf_consume and dyn_iobuf_compact vectors.
    for (unsigned i = 0; i < 400; i++) {
        size_t cap = 1u + (size_t)fk_below(r, 1024u);
        size_t len = (size_t)fk_below(r, (uint32_t)(cap + 1u));
        size_t rpos = (size_t)fk_below(r, (uint32_t)(len + 1u));
        size_t n = (size_t)fk_below(r, (uint32_t)(len - rpos + 16u));
        v_iobuf_consume(cap, len, rpos, n);
        v_iobuf_compact(cap, len, rpos);
    }
    // Vectored sendmsg w_queued partial-advance vectors.
    v_wq_advance(NULL, 0u, 0ULL);
    v_wq_advance(NULL, 0u, 10ULL);
    {
        uint64_t one[] = { 100ULL };
        uint64_t two[] = { 64ULL, 128ULL };
        uint64_t three[] = { 10ULL, 20ULL, 30ULL };
        v_wq_advance(one, 1u, 0ULL);
        v_wq_advance(one, 1u, 1ULL);
        v_wq_advance(one, 1u, 99ULL);
        v_wq_advance(one, 1u, 100ULL);
        v_wq_advance(two, 2u, 63ULL);
        v_wq_advance(two, 2u, 64ULL);
        v_wq_advance(two, 2u, 65ULL);
        v_wq_advance(two, 2u, 192ULL);
        v_wq_advance(three, 3u, 10ULL);
        v_wq_advance(three, 3u, 30ULL);
        v_wq_advance(three, 3u, 59ULL);
        v_wq_advance(three, 3u, 60ULL);
    }
    for (unsigned i = 0; i < 300; i++) {
        uint64_t q[16];
        size_t qlen = (size_t)fk_below(r, 16u);
        uint64_t total = 0ULL;
        for (size_t j = 0; j < qlen; j++) {
            q[j] = 1ULL + (uint64_t)fk_below(r, 4096u);
            total += q[j];
        }
        uint64_t n = total > 0ULL ? (uint64_t)fk_below(r, (uint32_t)(total + 1u)) : 0ULL;
        v_wq_advance(q, qlen, n);
    }
}

/* Phase 4 gRPC flow-control & CVE-2023-44487 rapid-reset sliding window vectors. */
enum {
    GFLOW_CONN_WIN = 1048576u,
    GFLOW_STREAM_WIN = 524288u,
    GFLOW_CONN_HALF = 524288u,
    GFLOW_STREAM_HALF = 262144u,
    GFLOW_RST_WIN_SEC = 10u,
    GFLOW_RST_MAX = 100u
};

static uint32_t gflow_credit_c(uint32_t* win, uint32_t* unacked, uint32_t bytes)
{
    if (bytes == 0u)
        return 0u;
    *unacked += bytes;
    if (*unacked >= GFLOW_CONN_HALF) {
        uint32_t wu = *unacked;
        *win += wu;
        *unacked = 0u;
        return wu;
    }
    return 0u;
}

static uint32_t gflow_release_c(uint32_t* cwin, uint32_t* cun, uint32_t* swin,
    uint32_t* sun, uint32_t* sheld, uint32_t bytes)
{
    if (bytes == 0u || *sheld == 0u)
        return 0u;
    if (bytes > *sheld)
        bytes = *sheld;
    *sheld -= bytes;
    (void)gflow_credit_c(cwin, cun, bytes);
    *sun += bytes;
    if (*sun >= GFLOW_STREAM_HALF) {
        uint32_t wu = *sun;
        *swin += wu;
        *sun = 0u;
        return wu;
    }
    return 0u;
}

static void v_gflow_credit(uint32_t win, uint32_t unacked, uint32_t bytes)
{
    uint32_t w = win, u = unacked;
    uint32_t wu = gflow_credit_c(&w, &u, bytes);
    VEC("gflow_credit %u %u %u %u %u %u\n", win, unacked, bytes, w, u, wu);
}

static void v_gflow_drain(uint32_t cwin, uint32_t cun, uint32_t swin, uint32_t sun,
    uint32_t slpm, uint32_t smsgs, uint32_t item, int next_ne)
{
    uint32_t sheld = slpm + smsgs;
    uint32_t cw = cwin, cu = cun, sw = swin, su = sun, sh = sheld, lp = slpm, mb = smsgs;
    uint32_t wu = 0u;

    if (item <= mb && (next_ne || item == mb)) {
        mb -= item;
        wu += gflow_release_c(&cw, &cu, &sw, &su, &sh, item);
        if (!next_ne && lp > 0u && (uint64_t)su + (uint64_t)lp >= GFLOW_STREAM_HALF) {
            uint32_t rel = lp;
            lp = 0u;
            wu += gflow_release_c(&cw, &cu, &sw, &su, &sh, rel);
        }
    }
    if (sh != lp + mb || sw + su + sh != GFLOW_STREAM_WIN || cw + cu + sh != GFLOW_CONN_WIN) {
        fprintf(stderr, "gflow_drain conservation broken\n");
        exit(2);
    }
    VEC("gflow_drain %u %u %u %u %u %u %u %u %d %u %u %u %u %u %u %u %u\n",
        cwin, cun, swin, sun, sheld, slpm, smsgs, item, next_ne,
        cw, cu, sw, su, sh, lp, mb, wu);
}

static int gflow_rst_step_c(uint64_t buckets[GFLOW_RST_WIN_SEC], uint64_t* total,
    uint64_t* last_sec, uint64_t now_sec)
{
    if (*total == 0ULL) {
        *last_sec = now_sec;
    } else if (now_sec > *last_sec) {
        uint64_t diff = now_sec - *last_sec;
        if (diff >= (uint64_t)GFLOW_RST_WIN_SEC) {
            memset(buckets, 0, GFLOW_RST_WIN_SEC * sizeof(uint64_t));
            *total = 0ULL;
        } else {
            for (uint64_t k = 1ULL; k <= diff; k++) {
                size_t idx = (size_t)((*last_sec + k) % (uint64_t)GFLOW_RST_WIN_SEC);
                *total -= buckets[idx];
                buckets[idx] = 0ULL;
            }
        }
        *last_sec = now_sec;
    }
    size_t cur = (size_t)(now_sec % (uint64_t)GFLOW_RST_WIN_SEC);
    buckets[cur]++;
    (*total)++;
    return *total > (uint64_t)GFLOW_RST_MAX ? 1 : 0;
}

static void v_gflow_rst(uint64_t buckets[GFLOW_RST_WIN_SEC], uint64_t* total,
    uint64_t* last_sec, uint64_t now_sec)
{
    uint64_t b0[GFLOW_RST_WIN_SEC];
    uint64_t t0 = *total, l0 = *last_sec;
    char csv0[256], csv1[256];

    memcpy(b0, buckets, sizeof b0);
    int ex = gflow_rst_step_c(buckets, total, last_sec, now_sec);
    uint64_t sum = 0ULL;
    for (size_t i = 0; i < GFLOW_RST_WIN_SEC; i++)
        sum += buckets[i];
    if (sum != *total) {
        fprintf(stderr, "gflow_rst sum invariant broken\n");
        exit(2);
    }
    fmt_u64_csv(csv0, sizeof csv0, b0, GFLOW_RST_WIN_SEC);
    fmt_u64_csv(csv1, sizeof csv1, buckets, GFLOW_RST_WIN_SEC);
    VEC("gflow_rst %s %llu %llu %llu %s %llu %llu %d\n",
        csv0, (unsigned long long)t0, (unsigned long long)l0, (unsigned long long)now_sec,
        csv1, (unsigned long long)*total, (unsigned long long)*last_sec, ex);
}

static void grpc_flow_vectors(fk_rng_t* r)
{
    // Connection credit edge cases around GRPC_CONN_HALF (524288).
    v_gflow_credit(524288u, 0u, 0u);
    v_gflow_credit(524288u, 0u, 524287u);
    v_gflow_credit(524288u, 0u, 524288u);
    v_gflow_credit(0u, 524287u, 1u);
    v_gflow_credit(0u, 524287u, 2u);
    v_gflow_credit(100000u, 200000u, 324288u);
    for (unsigned i = 0; i < 200; i++) {
        uint32_t win = fk_below(r, GFLOW_CONN_WIN + 1u);
        uint32_t un = fk_below(r, GFLOW_CONN_HALF);
        uint32_t bytes = fk_below(r, GFLOW_CONN_WIN - win + 1u);
        v_gflow_credit(win, un, bytes);
    }

    // Drain-next deadlock-freedom edge cases (last msg drained, partial LPM >= half).
    v_gflow_drain(GFLOW_CONN_WIN - 300000u, 0u, GFLOW_STREAM_WIN - 300000u, 0u, 290000u, 10000u, 10000u, 0);
    v_gflow_drain(GFLOW_CONN_WIN - 262144u, 0u, GFLOW_STREAM_WIN - 262144u, 0u, 262143u, 1u, 1u, 0);
    v_gflow_drain(GFLOW_CONN_WIN - 262143u, 0u, GFLOW_STREAM_WIN - 262143u, 0u, 262142u, 1u, 1u, 0);
    v_gflow_drain(GFLOW_CONN_WIN - 300000u, 0u, GFLOW_STREAM_WIN - 300000u, 0u, 290000u, 10000u, 5000u, 1);
    for (unsigned i = 0; i < 300; i++) {
        uint32_t sheld = fk_below(r, GFLOW_STREAM_WIN + 1u);
        uint32_t slpm = fk_below(r, sheld + 1u);
        uint32_t smsgs = sheld - slpm;
        uint32_t sun = fk_below(r, (GFLOW_STREAM_WIN - sheld) + 1u);
        if (sun >= GFLOW_STREAM_HALF)
            sun %= GFLOW_STREAM_HALF;
        uint32_t swin = GFLOW_STREAM_WIN - sheld - sun;
        uint32_t cun = fk_below(r, (GFLOW_CONN_WIN - sheld) + 1u);
        if (cun >= GFLOW_CONN_HALF)
            cun %= GFLOW_CONN_HALF;
        uint32_t cwin = GFLOW_CONN_WIN - sheld - cun;
        int next_ne = fk_chance(r, 40) ? 1 : 0;
        uint32_t item = next_ne ? fk_below(r, smsgs + 1u) : smsgs;
        v_gflow_drain(cwin, cun, swin, sun, slpm, smsgs, item, next_ne);
    }

    // CVE-2023-44487 10-bucket sliding window traces: burst to 101, ring evictions, full clear.
    {
        uint64_t b[GFLOW_RST_WIN_SEC] = { 0 };
        uint64_t tot = 0ULL, last = 0ULL;
        // 102 resets in same second -> 100 ok, 101 & 102 exceeded.
        for (unsigned k = 0; k < 102; k++)
            v_gflow_rst(b, &tot, &last, 1000ULL);
        // Advance 1..9 seconds (ring eviction).
        v_gflow_rst(b, &tot, &last, 1001ULL);
        v_gflow_rst(b, &tot, &last, 1005ULL);
        v_gflow_rst(b, &tot, &last, 1009ULL);
        v_gflow_rst(b, &tot, &last, 1010ULL);
        // Full clear (diff == 10 and diff > 10).
        v_gflow_rst(b, &tot, &last, 1020ULL);
        v_gflow_rst(b, &tot, &last, 2000ULL);
    }
    // Randomized monotonic + occasional non-monotonic timestamp traces.
    for (unsigned t = 0; t < 15; t++) {
        uint64_t b[GFLOW_RST_WIN_SEC] = { 0 };
        uint64_t tot = 0ULL, last = 0ULL;
        uint64_t now = (uint64_t)fk_below(r, 1000u);
        for (unsigned step = 0; step < 30; step++) {
            unsigned mode = fk_below(r, 10u);
            if (mode < 4u) {
                /* diff == 0 */
            } else if (mode < 8u) {
                now += 1ULL + (uint64_t)fk_below(r, 9u);
            } else if (mode == 8u) {
                now += 10ULL + (uint64_t)fk_below(r, 50u);
            } else if (now > 0ULL) {
                now -= (uint64_t)fk_below(r, (uint32_t)(now < 5ULL ? now : 5ULL));
            }
            v_gflow_rst(b, &tot, &last, now);
        }
    }
}

/* One bucket around the shortcut boundary: elapsed time near burst / rate, tokens near a whole cost. */
static void bucket(fk_rng_t* r)
{
    int64_t burst = fk_chance(r, 70) ? (int64_t)(1 + upto(r, 999999999)) * 1000 : (int64_t)upto(r, (uint64_t)1 << 61);
    uint32_t rate = (uint32_t)(1 + upto(r, fk_chance(r, 70) ? 999999999 : UINT32_MAX - 1));
    int64_t tokens = fk_chance(r, 25) ? 0 : (int64_t)upto(r, (uint64_t)burst);
    uint64_t last = upto(r, UINT64_MAX), q = (uint64_t)(burst / rate), dt, now;
    int64_t cost;
    switch (fk_below(r, 4)) {
    case 0:
        dt = q + fk_below(r, 6);
        break;
    case 1:
        dt = q > 3 ? q - fk_below(r, 4) : fk_below(r, 4);
        break;
    case 2:
        dt = upto(r, q + 3);
        break;
    default:
        dt = pick(r);
        break;
    }
    now = fk_chance(r, 10) ? last - (dt < last ? dt : last) : dt > UINT64_MAX - last ? UINT64_MAX : last + dt;
    v_refill(tokens, burst, rate, last, now);
    switch (fk_below(r, 3)) {
    case 0:
        cost = tokens / 1000 + (int64_t)fk_below(r, 3) - 1;
        break;
    case 1:
        cost = burst / 1000 + (int64_t)fk_below(r, 3) - 1;
        break;
    default:
        cost = (int64_t)upto(r, INT64_MAX);
        break;
    }
    v_take(burst, cost < 0 ? 0 : cost, tokens);
}

int main(int argc, char** argv)
{
    static const double jit[] = { -1.0, -0.0, 0.0, 1e-300, 0.25, 0.5, 0.9999999999999999, 1.0, 1.5, INFINITY, NAN };
    unsigned i, j, k;
    unsigned long n, iters;
    fk_rng_t r;

    if (argc != 2 || !(out = fopen(argv[1], "w"))) {
        fprintf(stderr, "usage: diff VECTORS\n");
        return 2;
    }
    fk_init("rocq-diff");
    edges_init();
    for (i = 0; i < nedge; i++) {
        for (j = 0; j < nedge; j++) {
            v_mul_add(edge[i], edge[j]);
            v_grow(edge[i], edge[j], 1);
            v_grow(0, edge[i], edge[j]);
            v_snp(edge[i], edge[j], (int)(int32_t)edge[(i * 7 + j) % nedge]);
        }
    }
    for (i = 0; i < nedge; i += 3)
        for (j = 0; j < nedge; j += 3)
            for (k = 0; k < nedge; k += 3) {
                v_three(edge[i], edge[j], edge[k]);
                v_smpp(edge[i], edge[j], (uint32_t)edge[k], (uint32_t)edge[(i + j + k) % nedge]);
                v_jq((int64_t)edge[k], (int64_t)edge[i], (int64_t)edge[j], jit[(i + j + k) % 11], edge[(i * 5 + k) % nedge]);
            }
    /* every doubling count of both loops, and the exact halves the doubling test turns on */
    for (i = 0; i <= 66; i++)
        for (j = 0; j < 64; j += 7) {
            uint64_t top = ((uint64_t)3 << j), b = 1 + (j & 3);
            v_smpp(b, top, i, 1000);
            v_smpp(top / 2, top - 1, i, 999);
            v_smpp(top / 2 + 1, top + 1, i, 500);
            v_jq(i, (int64_t)b, (int64_t)(top >> 1), 0.0, 0);
            v_jq(i, (int64_t)(top >> 2), (int64_t)(top >> 1) - 1, 1.0, i);
        }
    r = fk_stream("random");
    iters = fk_iters(6000);
    for (n = 0; n < iters; n++) {
        uint64_t a = pick(&r), b = pick(&r), c = pick(&r);
        v_mul_add(a, b);
        v_mul_add(a, b ? SIZE_MAX / 2 / b + fk_below(&r, 3) - 1 : 0);
        v_three(a, b, c);
        v_grow(a, b, c);
        v_grow(0, c, a);
        v_snp(a, b, (int)(int32_t)c);
        v_snp(b > 3 ? b - fk_below(&r, 4) : b, b, (int)fk_below(&r, 6) - 1);
        v_smpp(a, b, (uint32_t)upto(&r, 70), (uint32_t)c);
        v_smpp(a, b, (uint32_t)upto(&r, UINT32_MAX), (uint32_t)pick(&r));
        v_jq((int64_t)upto(&r, 70), (int64_t)a, (int64_t)b, fk_chance(&r, 50) ? jit[fk_below(&r, 11)] : (double)(fk_next(&r) >> 11) / 9007199254740992.0, c);
        v_jq((int64_t)a, (int64_t)(b >> 1), (int64_t)(c >> 1), jit[fk_below(&r, 11)], pick(&r));
        bucket(&r);
    }
    mysql_vectors(&r);
    grpc_vectors(&r);
    columnar_vectors(&r);
    pubsub_vectors(&r);
    otel_vectors(&r);
    io_core_vectors(&r);
    grpc_flow_vectors(&r);
    fprintf(out, "end %lu\n", nvec);
    if (ferror(out) || fclose(out)) {
        fprintf(stderr, "cannot write %s\n", argv[1]);
        return 2;
    }
    printf("rocq-diff: %lu vectors written\n", nvec);
    return 0;
}
