// covers: c:src/core/meshk/mk-wire.c c:src/core/meshk/mk-view.c -- mesh wire codec, identity messages and netmap view
/*
 * test_meshk_wire.c -- dyna:mesh control and relay wire codec (src/core/meshk/mk-wire.c) and filter blob codec, pure C.
 *  1. Every message type: random model -> encode -> decode == model; every truncation fails; one extra byte fails
 *     for the fixed-layout types; hostile fields (bad flags, port 0, non printable, oversize counts) fail.
 *  2. Netmap: random peers and removed ids; counts match; iterator order; peers after removed ids refused.
 *  3. The fuzz entry (src/fuzz/fuzz_mesh_wire.c: decode ok => re-encode is byte-identical) on random and mutated input.
 */
#include <stdio.h>
#include <stdlib.h>

#include "../../src/core/dyn-meshk.h"
#include "../lib/dyn-fuzzkit.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static int checks;
#define CHECK(c, ...) do { checks++; FK_CHECK(c, __VA_ARGS__); } while (0)

static void rname(fk_rng_t* r, char* out, size_t* n, size_t max, size_t min)
{
    size_t k = min + fk_below(r, (uint32_t)(max - min + 1)), i;
    for (i = 0; i < k; i++)
        out[i] = (char)(0x21 + fk_below(r, 0x7e - 0x21 + 1));
    out[k] = 0;
    *n = k;
}

static void rep(fk_rng_t* r, rtc_addr* a)
{
    memset(a, 0, sizeof *a);
    a->fam = fk_chance(r, 50) ? 4 : 6;
    a->port = (uint16_t)(1 + fk_below(r, 65535));
    fk_bytes(r, a->ip, a->fam == 4 ? 4u : 16u);
}

static void rpeer(fk_rng_t* r, mk_peer_t* p)
{
    size_t n;
    unsigned i;
    memset(p, 0, sizeof *p);
    p->id = 1 + fk_below(r, 0xFFFFFFF0u);
    p->flags = (uint8_t)fk_below(r, 4);
    fk_bytes(r, p->pub, 32);
    fk_bytes(r, p->fp, 32);
    p->fp[0] |= 1;
    fk_bytes(r, p->ip4, 4);
    fk_bytes(r, p->ip6, 16);
    rname(r, p->name, &n, MK_NAME_MAX, 1);
    p->name_n = (uint8_t)n;
    rname(r, p->user, &n, MK_USER_MAX, 0);
    p->user_n = (uint8_t)n;
    p->ntags = (uint8_t)fk_below(r, MK_NODE_TAGS + 1);
    for (i = 0; i < p->ntags; i++)
        rname(r, p->tag[i], &n, MK_TAGNAME_MAX, 1);
    p->nep = (uint8_t)fk_below(r, MK_MAX_EPS + 1);
    for (i = 0; i < p->nep; i++)
        rep(r, &p->ep[i]);
}

static int peer_same(const mk_peer_t* a, const mk_peer_t* b)
{
    return mk_peer_eq(a, b);
}

static void trunc_all(const uint8_t* m, size_t n, int (*dec)(const uint8_t*, size_t, void*), void* o, int grow)
{
    size_t k;
    for (k = 0; k < n; k++)
        CHECK(dec(m, k, o) != 0, "truncated to %zu of %zu decoded", k, n);
    if (grow) {
        uint8_t big[MK_MSG_MAX];
        memcpy(big, m, n);
        big[n] = 0;
        CHECK(dec(big, n + 1, o) != 0, "trailing byte accepted");
    }
}

static int d_register(const uint8_t* m, size_t n, void* o) { return mk_dec_register(m, n, (mk_register_t*)o); }
static int d_registered(const uint8_t* m, size_t n, void* o) { return mk_dec_registered(m, n, (mk_registered_t*)o); }
static int d_error(const uint8_t* m, size_t n, void* o) { return mk_dec_error(m, n, (mk_error_t*)o); }
static int d_rotate(const uint8_t* m, size_t n, void* o) { return mk_dec_rotate(m, n, (mk_rotate_t*)o); }
static int d_rotated(const uint8_t* m, size_t n, void* o) { return mk_dec_rotated(m, n, (mk_rotated_t*)o); }

static void t_messages(void)
{
    fk_rng_t r = fk_stream("messages");
    unsigned long it, N = fk_iters(400);
    for (it = 0; it < N; it++) {
        uint8_t buf[MK_MSG_MAX];
        mk_w_t w;
        int n;
        unsigned i;
        {
            mk_register_t a, b;
            size_t k;
            memset(&a, 0, sizeof a);
            fk_bytes(&r, a.authkey, 32);
            fk_bytes(&r, a.dsa_pub, DYN_DSA_PUB);
            fk_bytes(&r, a.sig, DYN_DSA_SIG);
            rname(&r, a.name, &k, MK_NAME_MAX, 0);
            a.name_n = (uint8_t)k;
            a.nep = (uint8_t)fk_below(&r, MK_MAX_EPS + 1);
            for (i = 0; i < a.nep; i++)
                rep(&r, &a.ep[i]);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_register(&w, &a);
            CHECK(n > 0 && mk_dec_register(buf, (size_t)n, &b) == 0, "register roundtrip");
            CHECK(!memcmp(a.dsa_pub, b.dsa_pub, DYN_DSA_PUB) && !memcmp(a.sig, b.sig, DYN_DSA_SIG), "register proof");
            CHECK(memcmp(a.authkey, b.authkey, 32) == 0 && a.name_n == b.name_n && strcmp(a.name, b.name) == 0 && a.nep == b.nep, "register fields");
            for (i = 0; i < a.nep; i++)
                CHECK(rtc_addr_eq(&a.ep[i], &b.ep[i]), "register ep %u", i);
            if (it % 16 == 0)
                trunc_all(buf, (size_t)n, d_register, &b, 1);
        }
        {
            mk_registered_t a, b;
            size_t k;
            memset(&a, 0, sizeof a);
            a.id = 1 + fk_below(&r, 0xFFFFFFF0u);
            fk_bytes(&r, a.ip4, 4);
            fk_bytes(&r, a.ip6, 16);
            rname(&r, a.domain, &k, MK_NAME_MAX, 1);
            a.domain_n = (uint8_t)k;
            a.version = fk_next(&r);
            a.expiry_ms = fk_next(&r);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_registered(&w, &a);
            CHECK(n > 0 && mk_dec_registered(buf, (size_t)n, &b) == 0, "registered roundtrip");
            CHECK(a.id == b.id && !memcmp(a.ip4, b.ip4, 4) && !memcmp(a.ip6, b.ip6, 16) && !strcmp(a.domain, b.domain) && a.version == b.version && a.expiry_ms == b.expiry_ms, "registered fields");
            if (it % 16 == 0)
                trunc_all(buf, (size_t)n, d_registered, &b, 1);
        }
        {
            mk_error_t b;
            char msg[MK_ERRMSG_MAX + 1];
            size_t k;
            uint16_t code = (uint16_t)fk_below(&r, 65536);
            rname(&r, msg, &k, MK_ERRMSG_MAX, 0);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_error(&w, code, msg);
            CHECK(n > 0 && mk_dec_error(buf, (size_t)n, &b) == 0 && b.code == code && !strcmp(b.msg, msg), "error roundtrip");
            if (it % 16 == 0)
                trunc_all(buf, (size_t)n, d_error, &b, 1);
        }
        {
            mk_rotated_t c, d;
            uint64_t v, v2;
            c.status = (uint8_t)fk_below(&r, 256);
            c.version = fk_next(&r);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_rotated(&w, c.status, c.version);
            CHECK(n == 10 && mk_dec_rotated(buf, (size_t)n, &d) == 0 && c.status == d.status && c.version == d.version, "rotated roundtrip");
            if (it % 16 == 0)
                trunc_all(buf, (size_t)n, d_rotated, &d, 1);
            v = fk_next(&r);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_u64(&w, MK_M_PING, v);
            CHECK(n == 9 && mk_dec_u64(buf, (size_t)n, MK_M_PING, &v2) == 0 && v == v2 && mk_dec_u64(buf, (size_t)n, MK_M_PONG, &v2) != 0, "ping");
        }
        {
            static uint8_t pl[MK_SIGNAL_MAX + 1];
            mk_relay_t m;
            mk_signal_t sg;
            size_t len = 1 + fk_below(&r, MK_RELAY_MAX);
            uint32_t peer = 1 + fk_below(&r, 0xFFFFFFF0u);
            int t = fk_chance(&r, 50) ? MK_M_RELAY_SEND : MK_M_RELAY_RECV;
            fk_bytes(&r, pl, len);
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_relay(&w, t, peer, pl, len);
            CHECK(n > 0 && mk_dec_relay(buf, (size_t)n, t, &m) == 0 && m.peer == peer && m.n == len && !memcmp(m.data, pl, len), "relay roundtrip");
            CHECK(mk_dec_relay(buf, (size_t)n, t == MK_M_RELAY_SEND ? MK_M_RELAY_RECV : MK_M_RELAY_SEND, &m) != 0, "relay type confusion");
            mk_w_init(&w, buf, sizeof buf);
            n = mk_enc_relay(&w, MK_M_RELAY_GONE, peer, NULL, 0);
            CHECK(n == 5 && mk_dec_relay(buf, (size_t)n, MK_M_RELAY_GONE, &m) == 0 && m.n == 0, "gone");
            mk_w_init(&w, buf, sizeof buf);
            CHECK(mk_enc_relay(&w, MK_M_RELAY_SEND, peer, pl, MK_RELAY_MAX + 1) < 0, "relay oversize encode");
            mk_w_init(&w, buf, sizeof buf);
            CHECK(mk_enc_relay(&w, MK_M_RELAY_SEND, 0, pl, 1) < 0, "relay peer 0");
            mk_w_init(&w, buf, sizeof buf);
            CHECK(mk_enc_relay(&w, MK_M_RELAY_SEND, peer, pl, 0) < 0, "relay empty send");
            mk_w_init(&w, buf, sizeof buf);
            len = it % 8 ? 1 + fk_below(&r, MK_SIGNAL_MAX) : MK_SIGNAL_MAX;
            fk_bytes(&r, pl, len);
            n = mk_enc_signal(&w, peer, pl, len);
            CHECK(n > 0 && mk_dec_signal(buf, (size_t)n, &sg) == 0 && sg.peer == peer && sg.blob_n == len && !memcmp(sg.blob, pl, len), "signal roundtrip");
            mk_w_init(&w, buf, sizeof buf);
            CHECK(mk_enc_signal(&w, peer, pl, MK_SIGNAL_MAX + 1) < 0, "signal oversize");
        }
    }
}

static int d_keyreq(const uint8_t* m, size_t n, void* o) { return mk_dec_keyreq(m, n, (uint32_t*)o); }
static int d_key(const uint8_t* m, size_t n, void* o) { return mk_dec_key(m, n, (mk_key_msg_t*)o); }

static void count_change(void* ud, int ev, const mk_peer_t* old, const mk_peer_t* cur)
{
    (void)old;
    (void)cur;
    if (ev == MK_V_CHANGE)
        ++*(int*)ud;
}

/* a peer that changed nothing but its identity keys must still be updated and reported, in a delta and in a resync */
static void t_view_identity(void)
{
    static const uint8_t flags[] = { MK_NM_RESET | MK_NM_LAST, MK_NM_LAST, MK_NM_RESET | MK_NM_LAST };
    int changes = 0, i;
    mk_view_t* v = mk_view_new(count_change, &changes);
    mk_peer_t p;
    uint8_t buf[256];
    memset(&p, 0, sizeof p);
    p.id = 3;
    p.pub[0] = 1;
    p.name_n = 1;
    p.name[0] = 97;
    for (i = 0; i < 3 && v; i++) {
        mk_w_t w;
        const mk_peer_t* q;
        int n;
        p.fp[5] = (uint8_t)(i + 1);
        mk_w_init(&w, buf, sizeof buf);
        mk_netmap_begin(&w, flags[i], (uint64_t)i + 1);
        CHECK(mk_netmap_add_peer(&w, &p) == 0, "add");
        n = mk_netmap_end(&w);
        CHECK(mk_view_apply(v, buf, (size_t)n) == 0, "apply %d", i);
        q = mk_view_by_id(v, 3);
        CHECK(q && q->fp[5] == i + 1 && changes == i, "fingerprint change %d: %d events", i, changes);
    }
    mk_view_free(v);
}

static void t_identity_messages(void)
{
    static const size_t len[] = { 0, MK_HS1_LEN, MK_HS2_LEN, MK_ROT_PROOF_LEN, 100 };
    fk_rng_t r = fk_stream("ident");
    static uint8_t blob[MK_ROT_PROOF_LEN + MK_HS1_LEN + 8], buf[MK_MSG_MAX];
    static mk_keys_t keys, out;
    mk_rotate_t ro;
    mk_key_msg_t km;
    mk_peer_t p, max;
    mk_w_t w;
    uint32_t peer = 0;
    unsigned step, i;
    int n;
    fk_bytes(&r, blob, sizeof blob);
    for (step = 0; step <= 4; step++) {
        size_t l = len[step];
        mk_w_init(&w, buf, sizeof buf);
        n = mk_enc_rotate(&w, step, blob, l);
        if (step == 0 || step == 4) {
            CHECK(n < 0, "rotate step %u encoded", step);
            continue;
        }
        CHECK(n == (int)l + 2 && mk_dec_rotate(buf, (size_t)n, &ro) == 0 && ro.step == step && ro.n == l && !memcmp(ro.data, blob, l), "rotate step %u", step);
        trunc_all(buf, (size_t)n, d_rotate, &ro, 1);
        buf[1] = (uint8_t)(step % 3 + 1);
        CHECK(mk_dec_rotate(buf, (size_t)n, &ro) != 0, "step %u body under another step", step);
        buf[1] = 4;
        CHECK(mk_dec_rotate(buf, (size_t)n, &ro) != 0, "unknown step");
        mk_w_init(&w, buf, sizeof buf);
        CHECK(mk_enc_rotate(&w, step, blob, l - 1) < 0, "short blob for step %u", step);
        mk_w_init(&w, buf, sizeof buf);
        CHECK(mk_enc_rotate(&w, step, blob, l + 1) < 0, "long blob for step %u", step);
    }
    mk_w_init(&w, buf, sizeof buf);
    n = mk_enc_keyreq(&w, 7);
    CHECK(n == 5 && mk_dec_keyreq(buf, 5, &peer) == 0 && peer == 7, "keyreq");
    trunc_all(buf, 5, d_keyreq, &peer, 1);
    mk_w_init(&w, buf, sizeof buf);
    CHECK(mk_enc_keyreq(&w, 0) < 0, "keyreq peer 0");
    fk_bytes(&r, keys.x_pub, sizeof keys.x_pub);
    fk_bytes(&r, keys.kem_pub, sizeof keys.kem_pub);
    fk_bytes(&r, keys.dsa_pub, sizeof keys.dsa_pub);
    mk_w_init(&w, buf, sizeof buf);
    n = mk_enc_key(&w, 9, keys.kem_pub, keys.dsa_pub);
    CHECK(n == 5 + DYN_KEM_PUB + DYN_DSA_PUB && mk_dec_key(buf, (size_t)n, &km) == 0 && km.peer == 9, "key");
    CHECK(!memcmp(km.kem_pub, keys.kem_pub, DYN_KEM_PUB) && !memcmp(km.dsa_pub, keys.dsa_pub, DYN_DSA_PUB), "key bytes");
    trunc_all(buf, (size_t)n, d_key, &km, 1);
    mk_w_init(&w, buf, sizeof buf);
    CHECK(mk_enc_key(&w, 0, keys.kem_pub, keys.dsa_pub) < 0, "key peer 0");
    for (i = 0; i < 2; i++) {
        static uint8_t sig_msg[5 + MK_SIGNAL_MAX + 1] = { MK_M_SIGNAL, 0, 0, 0, 7 };
        mk_signal_t sg;
        CHECK((mk_dec_signal(sig_msg, 5 + MK_SIGNAL_MAX + i, &sg) == 0) == !i, "signal of the limit plus %u decoded wrongly", i);
    }
    memset(&p, 0, sizeof p);
    memcpy(p.pub, keys.x_pub, 32);
    mk_keys_fp(&keys, p.fp);
    CHECK(mk_peer_keys(&p, keys.kem_pub, keys.dsa_pub, &out) == 0 && !memcmp(&out, &keys, sizeof out), "genuine keys");
    for (i = 0; i < 4; i++) {
        uint8_t* at = i == 0 ? p.pub : i == 1 ? keys.kem_pub + 700 : i == 2 ? keys.dsa_pub + 1951 : p.fp + 31;
        *at ^= 1;
        CHECK(mk_peer_keys(&p, keys.kem_pub, keys.dsa_pub, &out) != 0 && mk_key_zero(out.x_pub), "keys that do not match the netmap fingerprint, case %u", i);
        *at ^= 1;
    }
    memset(&max, 0, sizeof max);
    max.id = 1;
    max.fp[0] = 1;
    max.name_n = MK_NAME_MAX;
    memset(max.name, 97, MK_NAME_MAX);
    max.user_n = MK_USER_MAX;
    memset(max.user, 97, MK_USER_MAX);
    max.ntags = MK_NODE_TAGS;
    for (i = 0; i < MK_NODE_TAGS; i++)
        memset(max.tag[i], 97, MK_TAGNAME_MAX);
    max.nep = MK_MAX_EPS;
    for (i = 0; i < MK_MAX_EPS; i++) {
        max.ep[i].fam = 6;
        max.ep[i].port = 1;
    }
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &max) == 0 && w.n - 14 <= MK_NM_RESERVE, "the largest peer (%zu bytes) exceeds the chunk reserve", w.n - 14);
}

static void t_netmap(void)
{
    fk_rng_t r = fk_stream("netmap");
    unsigned long it, N = fk_iters(200);
    for (it = 0; it < N; it++) {
        static uint8_t buf[MK_MSG_MAX];
        static mk_peer_t ps[40];
        uint32_t rm[40];
        unsigned np = fk_below(&r, 40), nr = fk_below(&r, 40), i;
        uint8_t flags = (uint8_t)fk_below(&r, 4);
        uint64_t ver = fk_next(&r);
        mk_w_t w;
        mk_netmap_t m;
        mk_peer_t p;
        uint32_t id;
        int rc = 0;
        mk_w_init(&w, buf, sizeof buf);
        mk_netmap_begin(&w, flags, ver);
        for (i = 0; i < np; i++) {
            rpeer(&r, &ps[i]);
            rc |= mk_netmap_add_peer(&w, &ps[i]);
        }
        for (i = 0; i < nr; i++) {
            rm[i] = 1 + fk_below(&r, 0xFFFFFFF0u);
            rc |= mk_netmap_add_removed(&w, rm[i]);
        }
        CHECK(rc == 0 && mk_netmap_end(&w) > 0, "netmap encode");
        if (np) {
            mk_w_t w2;
            uint8_t b2[MK_MSG_MAX];
            mk_w_init(&w2, b2, sizeof b2);
            mk_netmap_begin(&w2, 0, 1);
            mk_netmap_add_removed(&w2, 5);
            CHECK(mk_netmap_add_peer(&w2, &ps[0]) != 0, "peer after removed accepted");
        }
        CHECK(mk_dec_netmap(buf, w.n, &m) == 0 && m.flags == flags && m.version == ver && m.nup == np && m.nrm == nr, "netmap header");
        for (i = 0; i < np; i++)
            CHECK(mk_netmap_next_peer(&m, &p) == 0 && peer_same(&p, &ps[i]), "netmap peer %u", i);
        CHECK(mk_netmap_next_removed(&m, &id) == (nr ? 0 : MK_E_STATE), "removed after peers");
        for (i = 1; i < nr; i++)
            CHECK(mk_netmap_next_removed(&m, &id) == 0 && id == rm[i], "removed %u", i);
        CHECK(mk_netmap_done(&m), "netmap done");
        if (it % 8 == 0) {
            size_t k;
            for (k = 0; k < w.n; k += 1 + k / 8)
                CHECK(mk_dec_netmap(buf, k, &m) != 0, "netmap truncated %zu", k);
            buf[w.n] = 0;
            CHECK(mk_dec_netmap(buf, w.n + 1, &m) != 0, "netmap trailing");
        }
    }
}

static void t_hostile(void)
{
    uint8_t buf[MK_MSG_MAX];
    mk_w_t w;
    mk_peer_t p;
    mk_register_t reg;
    mk_netmap_t m;
    rtc_addr ep[MK_MAX_EPS + 1];
    uint8_t ne;
    int n;
    memset(&p, 0, sizeof p);
    p.id = 1;
    memcpy(p.name, "a", 2);
    p.name_n = 1;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) != 0, "peer without a fingerprint encoded");
    p.fp[31] = 1;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) == 0, "base peer");
    n = mk_netmap_end(&w);
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) == 0, "base decodes");
    buf[18] = 4;
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) != 0, "unknown peer flag decoded");
    buf[18] = 0;
    CHECK(buf[82] == 1 && mk_dec_netmap(buf, (size_t)n, &m) == 0, "fingerprint offset");
    buf[82] = 0;
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) != 0, "zero fingerprint decoded");
    buf[82] = 1;
    memset(buf + 14, 0, 4);
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) != 0, "peer id 0 decoded");
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    mk_netmap_add_peer(&w, &p);
    n = mk_netmap_end(&w);
    buf[1] = 4;
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) != 0, "unknown netmap flag");
    buf[1] = 0;
    buf[10] = 0xFF;
    buf[11] = 0xFF;
    CHECK(mk_dec_netmap(buf, (size_t)n, &m) != 0, "huge nup with short body");
    p.flags = 4;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) != 0, "unknown peer flag");
    p.flags = 0;
    p.id = 0;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) != 0, "peer id 0");
    p.id = 1;
    p.name[0] = ' ';
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) != 0, "space in name");
    p.name[0] = 'a';
    p.nep = 1;
    p.ep[0].fam = 4;
    p.ep[0].port = 0;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, 0, 1);
    CHECK(mk_netmap_add_peer(&w, &p) != 0, "endpoint port 0");
    memset(&reg, 0, sizeof reg);
    reg.nep = MK_MAX_EPS + 1;
    mk_w_init(&w, buf, sizeof buf);
    CHECK(mk_enc_register(&w, &reg) < 0, "too many endpoints");
    memset(ep, 0, sizeof ep);
    mk_w_init(&w, buf, sizeof buf);
    CHECK(mk_enc_endpoints(&w, ep, 1) < 0, "endpoint family 0");
    buf[0] = MK_M_ENDPOINTS;
    buf[1] = 17;
    CHECK(mk_dec_endpoints(buf, 2, ep, &ne) != 0, "17 endpoints");
    mk_w_init(&w, buf, 8);
    CHECK(mk_enc_u64(&w, MK_M_PING, 1) < 0, "output buffer too small");
    CHECK(mk_msg_type(buf, 0) == -1 && mk_msg_type(buf, 1) == buf[0], "msg type");
}

static void t_fuzz_entry(void)
{
    fk_rng_t r = fk_stream("entry");
    unsigned long it, N = fk_iters(30000);
    uint8_t b[4096];
    static const uint8_t types[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0x40, 0x41, 0x42, 0xF0 };
    for (it = 0; it < N; it++) {
        size_t n = fk_size(&r, sizeof b);
        fk_bytes(&r, b, n);
        if (n)
            b[0] = types[fk_below(&r, sizeof types)];
        LLVMFuzzerTestOneInput(b, n);
    }
    for (it = 0; it < N; it++) {
        mk_peer_t p;
        mk_w_t w;
        size_t n;
        uint8_t* q = b;
        rpeer(&r, &p);
        mk_w_init(&w, b, sizeof b);
        mk_netmap_begin(&w, 3, it);
        mk_netmap_add_peer(&w, &p);
        mk_netmap_add_removed(&w, 7);
        n = (size_t)mk_netmap_end(&w);
        LLVMFuzzerTestOneInput(q, n);
        fk_mutate(&r, b, n, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(q, n);
    }
}

/* a record that does not fit leaves the message as it was, so the chunk can still be sent */
static void t_netmap_full(void)
{
    mk_peer_t p;
    size_t cap;
    memset(&p, 0, sizeof p);
    p.id = 5;
    p.fp[0] = 9;
    p.name_n = 2;
    memcpy(p.name, "ab", 2);
    p.user_n = 1;
    p.user[0] = 'u';
    for (cap = 14; cap < 600; cap++) {
        uint8_t* buf = (uint8_t*)malloc(cap);
        mk_w_t w;
        mk_netmap_t m;
        mk_peer_t q;
        uint32_t id;
        int added = 0, rmd = 0, cp = 0, cr = 0, n;
        mk_w_init(&w, buf, cap);
        CHECK(buf && mk_netmap_begin(&w, MK_NM_LAST, 7) == 0, "begin %zu", cap);
        while (added < 5 && mk_netmap_add_peer(&w, &p) == 0)
            added++;
        while (rmd < 200 && mk_netmap_add_removed(&w, 9) == 0)
            rmd++;
        n = mk_netmap_end(&w);
        CHECK(n > 0 && mk_dec_netmap(buf, (size_t)n, &m) == 0, "a full netmap is lost: cap %zu added %d removed %d", cap, added, rmd);
        while (n > 0 && !mk_netmap_next_peer(&m, &q))
            cp++;
        while (n > 0 && !mk_netmap_next_removed(&m, &id))
            cr++;
        CHECK(n <= 0 || (cp == added && cr == rmd), "cap %zu: %d/%d peers %d/%d removed", cap, cp, added, cr, rmd);
        free(buf);
    }
}

int main(void)
{
    fk_init("test_meshk_wire");
    if (fk_only("messages"))
        t_messages();
    if (fk_only("ident"))
        t_identity_messages();
    if (fk_only("viewid"))
        t_view_identity();
    if (fk_only("netmap"))
        t_netmap();
    if (fk_only("hostile"))
        t_hostile();
    if (fk_only("entry"))
        t_fuzz_entry();
    if (fk_only("full"))
        t_netmap_full();
    printf("test_meshk_wire: %d checks\n", checks);
    return fk_done("test_meshk_wire");
}
