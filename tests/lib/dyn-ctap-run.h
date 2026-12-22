/* Oracles shared by test_ctapk_core.c and fuzz_ctap.c: framing, report descriptors, parsers, faulted ceremonies. */
#ifndef DYN_CTAP_RUN_H
#define DYN_CTAP_RUN_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-ctapk.h"

#define CR_CHECK(c) \
    do { \
        if (!(c)) { \
            fprintf(stderr, "ctap oracle failed at %s:%d: %s\n", __FILE__, __LINE__, #c); \
            abort(); \
        } \
    } while (0)

typedef struct {
    const uint8_t* p;
    size_t n, i;
} cr_in_t;

static unsigned cr_u8(cr_in_t* in) { return in->i < in->n ? in->p[in->i++] : 0; }

static unsigned cr_u16(cr_in_t* in)
{
    unsigned a = cr_u8(in);
    return a << 8 | cr_u8(in);
}

/* ---- framing ---- */

typedef struct {
    int active;
    unsigned cmd, seq;
    size_t total, got;
    uint8_t buf[CTAP_MSG_MAX + 64];
} cr_ref_t;

/* The reference reassembler, written from section 11.2 of CTAP 2.3. */
static int cr_ref_feed(cr_ref_t* r, uint32_t cid, const uint8_t* k)
{
    uint32_t got = (uint32_t)k[0] * 16777216u + (uint32_t)k[1] * 65536u + (uint32_t)k[2] * 256u + k[3];
    size_t take;
    if (got != cid)
        return 0;
    if (k[4] >= 0x80) {
        if (r->active)
            return k[4] == 0xBB ? 0 : -1;
        r->total = (size_t)k[5] * 256u + k[6];
        if (r->total > 7609)
            return -1;
        r->cmd = k[4] - 0x80u;
        r->seq = 0;
        r->got = 0;
        take = 57;
        memcpy(r->buf, k + 7, take);
    } else {
        if (!r->active)
            return 0;
        if (k[4] != r->seq) {
            r->active = 0;
            return -1;
        }
        r->seq++;
        take = 59;
        memcpy(r->buf + r->got, k + 5, take);
    }
    r->got = r->got + take > r->total ? r->total : r->got + take;
    r->active = r->got < r->total;
    return !r->active;
}

static void cr_round_trip(cr_in_t* in)
{
    static uint8_t msg[CTAP_MSG_MAX];
    static ctap_rx_t rx;
    static cr_ref_t ref;
    size_t n = cr_u16(in) % (CTAP_MSG_MAX + 1), i, np, need;
    uint32_t cid = 0x01020300u + cr_u8(in);
    uint8_t cmd = (uint8_t)(cr_u8(in) % 0x3A);
    unsigned seed = cr_u8(in);
    for (i = 0; i < n; i++)
        msg[i] = (uint8_t)(seed + i * 7 + (i >> 8));
    np = ctap_hid_npackets(n);
    need = n <= 57 ? 1 : 1 + (n - 57) / 59 + ((n - 57) % 59 != 0);
    CR_CHECK(np == need && np <= 129);
    ctap_rx_reset(&rx, cid);
    memset(&ref, 0, sizeof ref);
    for (i = 0; i < np; i++) {
        uint8_t pkt[CTAP_PKT], noise[CTAP_PKT];
        size_t off = i ? 57 + (i - 1) * 59 : 0, len = i ? 59 : 57, k;
        int a, b;
        ctap_hid_pack(pkt, cid, cmd, msg, n, i);
        for (k = 0; k < len; k++)
            CR_CHECK(pkt[(i ? 5 : 7) + k] == (off + k < n ? msg[off + k] : 0));
        ctap_hid_pack(noise, cid ^ 1u, 0x10, msg, n, i);
        CR_CHECK(ctap_rx_feed(&rx, noise) == 0);
        if (i && cr_u8(in) % 4 == 0) {
            ctap_hid_pack(noise, cid, CTAPHID_KEEPALIVE, msg, 0, 0);
            CR_CHECK(ctap_rx_feed(&rx, noise) == 0);
        }
        a = ctap_rx_feed(&rx, pkt);
        b = cr_ref_feed(&ref, cid, pkt);
        CR_CHECK(a == b && a == (i + 1 == np));
    }
    CR_CHECK(rx.total == n && rx.cmd == cmd && (!n || memcmp(rx.buf, msg, n) == 0));
}

static void cr_packets(cr_in_t* in)
{
    static ctap_rx_t rx;
    static cr_ref_t ref;
    ctap_rx_reset(&rx, 0x11111111u);
    memset(&ref, 0, sizeof ref);
    while (in->i < in->n) {
        uint8_t pkt[CTAP_PKT];
        unsigned kind = cr_u8(in);
        size_t i;
        int a, b;
        memset(pkt, (int)kind, sizeof pkt);
        memset(pkt, kind & 0x80 ? 0x22 : 0x11, 4);
        pkt[4] = (uint8_t)cr_u8(in);
        if (kind & 1)
            pkt[4] = (uint8_t)(ref.seq & 0x7Fu);
        if (pkt[4] & 0x80) {
            pkt[5] = (uint8_t)(cr_u8(in) % ((kind & 2) ? 32 : 2));
            pkt[6] = (uint8_t)cr_u8(in);
        }
        for (i = 7; i < 12; i++)
            pkt[i] = (uint8_t)cr_u8(in);
        a = ctap_rx_feed(&rx, pkt);
        b = cr_ref_feed(&ref, 0x11111111u, pkt);
        CR_CHECK(a == b);
        CR_CHECK(rx.got <= rx.total && rx.total <= CTAP_MSG_MAX);
        if (a == 1)
            CR_CHECK(rx.total == ref.total && memcmp(rx.buf, ref.buf, rx.total) == 0);
    }
}

/* ---- report descriptors ---- */

static size_t cr_item(uint8_t* o, unsigned prefix, uint32_t v, unsigned size)
{
    unsigned i;
    o[0] = (uint8_t)(prefix | (size == 4 ? 3u : size));
    for (i = 0; i < size; i++)
        o[1 + i] = (uint8_t)(v >> (8 * i));
    return 1 + size;
}

static void cr_rdesc(cr_in_t* in)
{
    uint8_t d[512];
    size_t n = 0;
    int want = 0;
    unsigned c, ncol = 1 + cr_u8(in) % 3;
    for (c = 0; c < ncol; c++) {
        unsigned fido = cr_u8(in) & 1, usage = (cr_u8(in) & 1) ? 1 : 6, app = (cr_u8(in) & 1) ? 1 : 0, ext = cr_u8(in) & 1;
        uint32_t page = fido ? 0xF1D0u : 0x0001u;
        if (ext) {
            n += cr_item(d + n, 0x04, 0x000C, 1);
            n += cr_item(d + n, 0x08, (page << 16) | usage, 4);
        } else {
            n += cr_item(d + n, 0x04, page, 2);
            n += cr_item(d + n, 0x08, usage, 1);
        }
        if (cr_u8(in) & 1) {
            d[n++] = 0xFE;
            d[n++] = 2;
            d[n++] = 0x10;
            d[n++] = 0xA1;
            d[n++] = 0x01;
        }
        n += cr_item(d + n, 0xA0, app, 1);
        n += cr_item(d + n, 0x04, 0xF1D0u, 2);
        n += cr_item(d + n, 0x08, 1, 1);
        n += cr_item(d + n, 0xA0, 1, 1);
        d[n++] = 0xC0;
        n += cr_item(d + n, 0x80, 2, 1);
        d[n++] = 0xC0;
        if (fido && usage == 1 && app == 1)
            want = 1;
    }
    CR_CHECK(ctap_rdesc_is_fido(d, n) == want);
    if (in->i < in->n) {
        size_t len = in->n - in->i;
        uint8_t* copy = (uint8_t*)malloc(len);
        if (!copy)
            abort();
        memcpy(copy, in->p + in->i, len);
        (void)ctap_rdesc_is_fido(copy, len);
        free(copy);
        in->i = in->n;
    }
}

/* ---- parsers ---- */

static int cr_inside(const uint8_t* p, size_t n, const uint8_t* base, size_t bn)
{
    return !p || (p >= base && n <= bn && (size_t)(p - base) <= bn - n);
}

static void cr_parse(const uint8_t* data, size_t n)
{
    uint8_t* p = (uint8_t*)malloc(n ? n : 1);
    ctap_info_t info;
    ctap_att_t att;
    ctap_assert_t as;
    ctap_iter_t it;
    uint8_t xy[64];
    if (!p)
        abort();
    memcpy(p, data, n);
    if (ctap_info_parse(p, n, &info) == CTAP_OK)
        CR_CHECK(cr_inside(info.aaguid, 16, p, n) && info.max_msg && info.aaguid);
    if (ctap_att_parse(p, n, &att) == CTAP_OK)
        CR_CHECK(cr_inside(att.auth_data, att.auth_data_n, p, n) && cr_inside(att.att_stmt, att.att_stmt_n, p, n)
            && cr_inside(att.ad.cred_id, att.ad.cred_id_n, p, n) && att.ad.cred_id_n && att.ad.cred_id_n <= WAK_CRED_ID_MAX);
    if (ctap_assert_parse(p, n, &as) == CTAP_OK)
        CR_CHECK(as.count && as.sig_n && cr_inside(as.sig, as.sig_n, p, n) && cr_inside(as.cred_id, as.cred_id_n, p, n)
            && cr_inside(as.user_id, as.user_id_n, p, n) && cr_inside(as.user_name, as.user_name_n, p, n)
            && cr_inside(as.display, as.display_n, p, n) && cr_inside(as.auth_data, as.auth_data_n, p, n));
    (void)ctap_ec2_parse(p, n, xy);
    if (ctap_iter_init(&it, p, n, 5) == 0) {
        const uint8_t *k, *v;
        size_t kn, vn, rounds = 0;
        while (ctap_iter_next(&it, &k, &kn, &v, &vn) == 1) {
            CR_CHECK(cr_inside(v, vn, p, n) && rounds++ < n);
        }
    }
    free(p);
}

/* ---- ceremonies against a scripted key ---- */

enum {
    CR_F_NONE,
    CR_F_STATUS,
    CR_F_GARBAGE,
    CR_F_SILENT,
    CR_F_HID_ERROR,
    CR_F_SEQ,
    CR_F_CANCEL,
    CR_F_SEND,
    CR_F_RECV,
    CR_F_CRYPTO,
    CR_F_FLIP,
    CR_F_N
};

typedef struct {
    int fault, fired;
    unsigned at, commands, crypto_calls;
    int cancelled, cancel_packets;
    int64_t now;
    ctap_rx_t rx;
    uint8_t out[256][CTAP_PKT];
    size_t head, tail;
    uint32_t cid;
    unsigned flip;
    const uint8_t* junk;
    size_t junk_n;
    int ncred, pin_protocol_seen;
} cr_key_t;

static void cr_fake_digest(const uint8_t* a, size_t an, const uint8_t* b, size_t bn, uint8_t out[32])
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < an; i++)
        h = (h ^ a[i]) * 16777619u;
    for (i = 0; i < bn; i++)
        h = (h ^ b[i]) * 16777619u;
    for (i = 0; i < 32; i++) {
        h = (h ^ (uint32_t)i) * 16777619u;
        out[i] = (uint8_t)((h >> 8) | 1u);
    }
}

static int cr_crypto_fails(cr_key_t* k)
{
    if (k->fault == CR_F_CRYPTO && k->crypto_calls++ == k->at) {
        k->fired = 1;
        return 1;
    }
    return 0;
}

static int cr_sha(void* u, const uint8_t* p, size_t n, uint8_t out[32])
{
    if (cr_crypto_fails((cr_key_t*)u))
        return -1;
    cr_fake_digest(p, n, NULL, 0, out);
    return 0;
}

static int cr_hmac(void* u, const uint8_t* key, size_t kn, const uint8_t* m, size_t mn, uint8_t out[32])
{
    if (cr_crypto_fails((cr_key_t*)u))
        return -1;
    cr_fake_digest(key, kn, m, mn, out);
    return 0;
}

static int cr_ecdh(void* u, const uint8_t peer[64], uint8_t own[64], uint8_t z[32])
{
    if (cr_crypto_fails((cr_key_t*)u))
        return -1;
    memset(own, 0x33, 64);
    memcpy(z, peer, 32);
    return 0;
}

static int cr_aes(void* u, int enc, const uint8_t key[32], const uint8_t iv[16], const uint8_t* in, size_t n, uint8_t* out)
{
    size_t i;
    (void)enc;
    if (cr_crypto_fails((cr_key_t*)u))
        return -1;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)(in[i] ^ key[i % 32] ^ iv[i % 16]);
    return 0;
}

static int cr_random(void* u, uint8_t* out, size_t n)
{
    size_t i;
    if (cr_crypto_fails((cr_key_t*)u))
        return -1;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)(i * 29 + 3);
    return 0;
}

static void cr_queue(cr_key_t* k, uint32_t cid, uint8_t cmd, const uint8_t* m, size_t n)
{
    size_t i, np = ctap_hid_npackets(n);
    for (i = 0; i < np; i++) {
        CR_CHECK(k->tail - k->head < 256);
        ctap_hid_pack(k->out[k->tail++ % 256], cid, cmd, m, n, i);
    }
}

static void cr_cose(dyn_sb_t* b, int alg)
{
    uint8_t x[32];
    memset(x, 9, sizeof x);
    wak_w_head(b, 5, alg == -8 ? 4 : 5);
    wak_w_int(b, 1);
    wak_w_int(b, alg == -8 ? 1 : 2);
    wak_w_int(b, 3);
    wak_w_int(b, alg);
    wak_w_int(b, -1);
    wak_w_int(b, alg == -8 ? 6 : 1);
    wak_w_int(b, -2);
    wak_w_bytes(b, x, 32);
    if (alg != -8) {
        wak_w_int(b, -3);
        wak_w_bytes(b, x, 32);
    }
}

static void cr_authdata(dyn_sb_t* b, const char* rp, unsigned flags)
{
    uint8_t h[32], count[4] = { 0, 0, 0, 7 }, aaguid[16] = { 1 }, id[18];
    dyn_sb_t ad;
    cr_fake_digest((const uint8_t*)rp, strlen(rp), NULL, 0, h);
    dyn_sb_init(&ad);
    dyn_sb_put(&ad, (const char*)h, 32);
    dyn_sb_putc(&ad, (char)flags);
    dyn_sb_put(&ad, (const char*)count, 4);
    if (flags & WAK_FLAG_AT) {
        dyn_sb_put(&ad, (const char*)aaguid, 16);
        dyn_sb_putc(&ad, 0);
        dyn_sb_putc(&ad, 16);
        memset(id, 0x42, sizeof id);
        dyn_sb_put(&ad, (const char*)id, 16);
        cr_cose(&ad, -8);
    }
    wak_w_bytes(b, (const uint8_t*)ad.p, ad.n);
    dyn_sb_free(&ad);
}

static void cr_reply(cr_key_t* k, const uint8_t* req, size_t n)
{
    static const uint8_t status_bytes[] = { 0x31 };
    dyn_sb_t b;
    unsigned cmd = n ? req[0] : 0;
    int sub = 0;
    uint8_t blob[64];
    unsigned here = k->commands++;
    const uint8_t* v;
    size_t vn;
    int64_t s;
    memset(blob, 0x5C, sizeof blob);
    dyn_sb_init(&b);
    dyn_sb_putc(&b, 0);
    if (cmd == 4) {
        uint8_t aaguid[16] = { 2 };
        wak_w_head(&b, 5, 4);
        wak_w_int(&b, 1);
        wak_w_head(&b, 4, 1);
        wak_w_text(&b, "FIDO_2_1", 8);
        wak_w_int(&b, 3);
        wak_w_bytes(&b, aaguid, 16);
        wak_w_int(&b, 4);
        wak_w_head(&b, 5, 2);
        wak_w_text(&b, "clientPin", 9);
        wak_w_bool(&b, 1);
        wak_w_text(&b, "pinUvAuthToken", 14);
        wak_w_bool(&b, 1);
        wak_w_int(&b, 6);
        wak_w_head(&b, 4, 1);
        wak_w_int(&b, 2);
    } else if (cmd == 6) {
        if (n > 1 && wak_cbor_map_find_int(req + 1, n - 1, 2, &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &s))
            sub = (int)s;
        wak_w_head(&b, 5, 1);
        if (sub == 2) {
            wak_w_int(&b, 1);
            cr_cose(&b, -25);
        } else {
            wak_w_int(&b, 2);
            wak_w_bytes(&b, blob, 48);
        }
    } else if (cmd == 1) {
        wak_w_head(&b, 5, 2);
        wak_w_int(&b, 1);
        wak_w_text(&b, "none", 4);
        wak_w_int(&b, 2);
        cr_authdata(&b, "example.com", WAK_FLAG_UP | WAK_FLAG_UV | WAK_FLAG_AT);
    } else if (cmd == 2 || cmd == 8) {
        wak_w_head(&b, 5, cmd == 2 ? 4 : 3);
        wak_w_int(&b, 1);
        wak_w_head(&b, 5, 2);
        wak_w_text(&b, "id", 2);
        wak_w_bytes(&b, blob, 16);
        wak_w_text(&b, "type", 4);
        wak_w_text(&b, "public-key", 10);
        wak_w_int(&b, 2);
        cr_authdata(&b, "example.com", WAK_FLAG_UP | WAK_FLAG_UV);
        wak_w_int(&b, 3);
        wak_w_bytes(&b, blob, 64);
        if (cmd == 2) {
            wak_w_int(&b, 5);
            wak_w_int(&b, k->ncred);
        }
    }
    CR_CHECK(!b.oom);
    if (k->fault > CR_F_NONE && here == k->at && k->fault != CR_F_CRYPTO && k->fault != CR_F_SEND && k->fault != CR_F_RECV) {
        k->fired = 1;
        switch (k->fault) {
        case CR_F_STATUS:
            cr_queue(k, k->cid, CTAPHID_CBOR, status_bytes, 1);
            break;
        case CR_F_GARBAGE:
            cr_queue(k, k->cid, CTAPHID_CBOR, k->junk, k->junk_n);
            break;
        case CR_F_HID_ERROR:
            cr_queue(k, k->cid, CTAPHID_ERROR, status_bytes, 1);
            break;
        case CR_F_SEQ:
            cr_queue(k, k->cid, CTAPHID_CBOR, (const uint8_t*)b.p, b.n > 200 ? b.n : 1);
            cr_queue(k, k->cid, CTAPHID_CBOR, (const uint8_t*)b.p, 0);
            k->out[k->head % 256][4] = 0x83;
            break;
        case CR_F_CANCEL:
            k->cancelled = 1;
            break;
        case CR_F_FLIP:
            b.p[1 + k->flip % (b.n - 1)] ^= (char)(1u << (k->flip % 8));
            cr_queue(k, k->cid, CTAPHID_CBOR, (const uint8_t*)b.p, b.n);
            break;
        default:
            break;
        }
    } else {
        cr_queue(k, k->cid, CTAPHID_CBOR, (const uint8_t*)b.p, b.n);
    }
    dyn_sb_free(&b);
}

static int cr_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    cr_key_t* k = (cr_key_t*)u;
    uint32_t cid = (uint32_t)pkt[0] << 24 | (uint32_t)pkt[1] << 16 | (uint32_t)pkt[2] << 8 | pkt[3];
    if (k->fault == CR_F_SEND && k->commands == k->at) {
        k->fired = 1;
        return -CTAP_E_TRANSPORT;
    }
    if (pkt[4] == (0x80 | CTAPHID_CANCEL)) {
        static const uint8_t cancelled[] = { 0x2D };
        k->cancel_packets++;
        cr_queue(k, cid, CTAPHID_CBOR, cancelled, 1);
        return 0;
    }
    if (pkt[4] & 0x80)
        ctap_rx_reset(&k->rx, cid);
    if (ctap_rx_feed(&k->rx, pkt) != 1)
        return 0;
    if (k->rx.cmd == CTAPHID_INIT) {
        uint8_t r[17] = { 0 };
        memcpy(r, k->rx.buf, 8);
        r[11] = 0x2A;
        r[12] = 2;
        r[16] = 0x04;
        k->cid = 0x2A;
        cr_queue(k, CTAP_BROADCAST, CTAPHID_INIT, r, sizeof r);
    } else {
        cr_reply(k, k->rx.buf, k->rx.total);
    }
    return 0;
}

static int cr_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    cr_key_t* k = (cr_key_t*)u;
    CR_CHECK(timeout_ms >= 0 && timeout_ms <= CTAP_SLICE_MS);
    if (k->fault == CR_F_RECV && k->commands == k->at + 1) {
        k->fired = 1;
        return -CTAP_E_TRANSPORT;
    }
    if (k->head < k->tail) {
        memcpy(pkt, k->out[k->head++ % 256], CTAP_PKT);
        k->now += 1;
        return 1;
    }
    k->now += timeout_ms ? timeout_ms : 1;
    return 0;
}

static int cr_cancelled(void* u) { return ((cr_key_t*)u)->cancelled; }
static int64_t cr_now(void* u) { return ((cr_key_t*)u)->now; }

/* One ceremony with fault `fault` at step `at`; returns its result and reports whether the fault was reached. */
static int cr_ceremony(int kind, int fault, unsigned at, unsigned flip, const uint8_t* junk, size_t junk_n, int ncred, int* fired)
{
    cr_key_t* k = (cr_key_t*)calloc(1, sizeof *k);
    ctap_op_t* op = (ctap_op_t*)calloc(1, sizeof *op);
    ctap_io_t io = { NULL, cr_send, cr_recv, cr_cancelled, cr_now };
    ctap_crypto_t c = { NULL, cr_sha, cr_hmac, cr_ecdh, cr_aes, cr_random };
    static const uint8_t cdh[32] = { 7 }, uid[4] = { 1 }, zero[sizeof(ctap_secrets_t)];
    static const int32_t algs[] = { -8 };
    int rc;
    CR_CHECK(k && op);
    k->fault = fault;
    k->at = at;
    k->flip = flip;
    k->junk = junk;
    k->junk_n = junk_n;
    k->ncred = ncred;
    io.u = k;
    c.u = k;
    op->io = &io;
    op->crypto = &c;
    op->pin = (const uint8_t*)"123456";
    op->pin_n = 6;
    op->pin_points = 6;
    op->timeout_ms = 1000;
    if (kind == 0) {
        rc = ctap_op_get_info(op);
    } else if (kind == 1) {
        ctap_mc_params_t p;
        memset(&p, 0, sizeof p);
        p.cdh = cdh;
        p.rp_id = "example.com";
        p.user_id = uid;
        p.user_id_n = sizeof uid;
        p.user_name = "n";
        p.algs = algs;
        p.nalgs = 1;
        rc = ctap_op_make_credential(op, &p);
    } else {
        ctap_ga_params_t p;
        memset(&p, 0, sizeof p);
        p.cdh = cdh;
        p.rp_id = "example.com";
        p.up = 1;
        rc = ctap_op_get_assertion(op, &p);
    }
    CR_CHECK(rc >= CTAP_OK && rc < CTAP_E_COUNT);
    CR_CHECK(memcmp(&op->sec, zero, sizeof zero) == 0);
    CR_CHECK(k->now <= 1000 + CTAP_CANCEL_GRACE_MS + 200);
    if (rc == CTAP_E_TIMEOUT || (rc == CTAP_E_CANCELLED && k->commands > at))
        CR_CHECK(k->cancel_packets <= 1);
    if (fired)
        *fired = k->fired;
    ctap_op_free(op);
    free(op);
    free(k);
    return rc;
}

/* The error each injected fault must surface as; CTAP_OK marks the ones where any failure will do. */
static const int cr_expect[CR_F_N] = { CTAP_OK, CTAP_E_STATUS, CTAP_OK, CTAP_E_TIMEOUT, CTAP_E_HID, CTAP_E_PROTOCOL, CTAP_E_CANCELLED,
    CTAP_E_TRANSPORT, CTAP_E_TRANSPORT, CTAP_OK, CTAP_OK };

static void cr_fault(cr_in_t* in)
{
    int kind = (int)(cr_u8(in) % 3), fault = (int)(cr_u8(in) % CR_F_N), ncred = 1 + (int)(cr_u8(in) % 4), fired = 0, rc;
    unsigned at = cr_u8(in) % 16, flip = cr_u16(in);
    rc = cr_ceremony(kind, fault, at, flip, in->p + in->i, in->n - in->i > CTAP_MSG_MAX ? CTAP_MSG_MAX : in->n - in->i, ncred, &fired);
    if (!fired)
        CR_CHECK(rc == CTAP_OK);
    else if (fault != CR_F_GARBAGE && fault != CR_F_FLIP)
        CR_CHECK(rc != CTAP_OK);
    if (fired && cr_expect[fault] != CTAP_OK)
        CR_CHECK(rc == cr_expect[fault]);
    in->i = in->n;
}

static void ct_run(const uint8_t* data, size_t size)
{
    cr_in_t in = { data, size, 0 };
    switch (cr_u8(&in) % 5) {
    case 0:
        cr_round_trip(&in);
        break;
    case 1:
        cr_packets(&in);
        break;
    case 2:
        cr_rdesc(&in);
        break;
    case 3:
        cr_parse(data + in.i, size - in.i);
        break;
    default:
        cr_fault(&in);
        break;
    }
}

#endif
