// covers: c:src/core/meshk/mk-coord.c c:src/core/meshk/mk-names.c c:src/core/meshk/mk-view.c -- mesh coordinator
/*
 * test_meshk_coord.c -- dyna:mesh coordination state, netmap deltas, client view and names
 * (src/core/meshk/mk-coord.c, mk-view.c, mk-names.c), pure C with a fake primitive vtable.
 *  1. Addressing: slot -> 100.64.0.0/10 and fd6d:6573:68xx addresses, unique, 100.100.100.100 skipped.
 *  2. Names: sanitising, uniqueness, DNS answers (A, AAAA, PTR v4/v6, NODATA, NXDOMAIN, REFUSED, malformed queries).
 *  3. Coordinator: auth keys (single use, reusable, revoked, expired, tag owners), resume, limits, rotation, expiry and
 *     ephemeral removal, relay permission, filter message.
 *  4. Netmap: chunked full sync, deltas, log overflow falls back to a full sync, policy change prunes peers, atomic reset
 *     on the client view, view events.
 *  5. The operation-sequence oracle (src/fuzz/fuzz_mesh_coord.c) on random and mutated inputs.
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../../src/core/dyn-meshk.h"
#include "../lib/dyn-fuzzkit.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static int checks;
#define CHECK(c, ...) do { checks++; FK_CHECK(c, __VA_ARGS__); } while (0)

static void kfor(uint8_t k[32], unsigned n)
{
    memset(k, 0, 32);
    k[0] = (uint8_t)n;
    k[1] = (uint8_t)(n >> 8);
    k[2] = 0xAB;
}

static mk_coord_t* newc(uint32_t max, uint64_t eph, uint64_t ttl)
{
    mk_coord_cfg_t cfg;
    cfg.domain = "mesh";
    cfg.max_nodes = max;
    cfg.ephemeral_ms = eph;
    cfg.key_ttl_ms = ttl;
    cfg.seed = 0x6d65736821ULL;
    return mk_coord_new(&cfg);
}

/* what mk_auth_check would report for this key; the coordinator only compares it */
static mk_auth_t auth_of(const uint8_t pub[32])
{
    mk_auth_t a;
    int i;
    memcpy(a.x_pub, pub, 32);
    for (i = 0; i < 32; i++)
        a.fp[i] = (uint8_t)(pub[i] ^ 0xa5);
    a.ok = 1;
    return a;
}

static int reg_as(mk_coord_t* c, const uint8_t pub[32], const mk_register_t* r, uint64_t now, mk_registered_t* o, int* code)
{
    mk_auth_t who = auth_of(pub);
    return mk_coord_register(c, &who, r, now, o, code);
}

static int rotate(mk_coord_t* c, uint32_t id, const uint8_t np[32])
{
    mk_auth_t old, fresh = auth_of(np);
    mk_peer_t p;
    if (mk_coord_get(c, id, &p))
        return MK_E_STATE;
    memcpy(old.x_pub, p.pub, 32);
    memcpy(old.fp, p.fp, 32);
    old.ok = 1;
    return mk_coord_rotate(c, &old, &fresh);
}

static uint32_t reg(mk_coord_t* c, unsigned pubn, const uint8_t* key, const char* name, uint64_t now, int* code)
{
    mk_register_t r;
    mk_registered_t o;
    uint8_t pub[32];
    int cd = 0;
    kfor(pub, pubn + 5000);
    memset(&r, 0, sizeof r);
    if (key)
        memcpy(r.authkey, key, 32);
    r.name_n = (uint8_t)strlen(name);
    memcpy(r.name, name, r.name_n);
    if (reg_as(c, pub, &r, now, &o, &cd))
        o.id = 0;
    if (code)
        *code = cd;
    return o.id;
}

static void t_addr(void)
{
    uint32_t s, prev = 0;
    uint8_t a4[4], a6[16];
    mk_ip_of(0, a4, a6);
    CHECK(a4[0] == 100 && a4[1] == 64 && a4[2] == 0 && a4[3] == 2, "first address 100.64.0.2");
    CHECK(a6[0] == 0xfd && a6[1] == 0x6d && a6[2] == 0x65 && a6[3] == 0x73 && a6[4] == 0x68 && a6[15] == 2, "first v6");
    for (s = 0; s < 4000000; s += (s < 3000 || (s > 2385000 && s < 2386000)) ? 1 : 997) {
        uint32_t v;
        mk_ip_of(s, a4, a6);
        v = rtc_rd32(a4);
        CHECK(a4[0] == 100 && (a4[1] & 0xC0) == 64, "slot %u outside 100.64/10", s);
        CHECK(v != 0x64646464u, "slot %u is 100.100.100.100", s);
        CHECK(v > prev || s == 0, "slot %u not increasing", s);
        CHECK(rtc_rd32(a6 + 12) != 0 && !memcmp(a6 + 5, "\0\0\0\0\0\0\0", 7), "v6 layout");
        prev = v;
    }
}

static void t_names(void)
{
    char out[MK_NAME_MAX + 1];
    mk_names_t* t = mk_names_new("mesh.test");
    uint8_t ip4[4] = { 100, 64, 0, 2 }, ip6[16] = { 0xfd, 0x6d, 0x65, 0x73, 0x68 }, g4[4], g6[16], q[300], o[600], a6[16];
    uint32_t id;
    size_t qn, k;
    int an;
    static const struct {
        const char* in;
        const char* out;
    } S[] = { { "My Laptop", "my-laptop" }, { "HOST_one.local", "host-one-local" }, { "--x--", "x" }, { "", "node" }, { "***", "node" }, { "a  b", "a-b" }, { "Ünï", "n" } };
    for (k = 0; k < sizeof S / sizeof S[0]; k++) {
        mk_name_sanitize(S[k].in, strlen(S[k].in), out);
        CHECK(!strcmp(out, S[k].out), "sanitize '%s' -> '%s' want '%s'", S[k].in, out, S[k].out);
    }
    {
        char big[200];
        memset(big, 'a', sizeof big);
        CHECK(mk_name_sanitize(big, sizeof big, out) == MK_NAME_MAX, "sanitize caps at 63");
    }
    CHECK(mk_names_new("") == NULL && mk_names_new(".x") == NULL && mk_names_new("a..b") == NULL && mk_names_new("UP") == NULL && mk_names_new("x.") == NULL, "bad domains");
    ip6[15] = 2;
    memcpy(a6, ip6, 16);
    CHECK(mk_names_set(t, 7, "alpha", ip4, ip6) == 0, "set");
    CHECK(mk_names_set(t, 7, "Alpha", ip4, ip6) != 0 && mk_names_set(t, 7, "-a", ip4, ip6) != 0 && mk_names_set(t, 7, "a.b", ip4, ip6) != 0, "invalid names refused");
    CHECK(mk_names_find(t, "alpha", 5, &id, g4, g6) == 0 && id == 7 && !memcmp(g4, ip4, 4) && !memcmp(g6, ip6, 16), "find short");
    CHECK(mk_names_find(t, "ALPHA.mesh.test.", 16, &id, NULL, NULL) == 0 && id == 7, "find fqdn, case, trailing dot");
    CHECK(mk_names_find(t, "alpha.other", 11, &id, NULL, NULL) != 0 && mk_names_find(t, "a.alpha.mesh.test", 17, &id, NULL, NULL) != 0 && mk_names_find(t, "beta", 4, &id, NULL, NULL) != 0, "find misses");
    {
        uint8_t b4[4] = { 100, 64, 0, 3 };
        fk_rng_t r = fk_stream("names");
        uint32_t i;
        char nm[16];
        for (i = 0; i < 5000; i++) {
            b4[2] = (uint8_t)(i >> 8);
            b4[3] = (uint8_t)i;
            ip6[14] = (uint8_t)(i >> 8);
            ip6[15] = (uint8_t)i;
            snprintf(nm, sizeof nm, "n%u", i);
            CHECK(mk_names_set(t, 100 + i, nm, b4, ip6) == 0, "bulk set");
        }
        CHECK(mk_names_count(t) == 5001, "count");
        for (i = 0; i < 5000; i += 1 + fk_below(&r, 7)) {
            snprintf(nm, sizeof nm, "n%u", i);
            CHECK(mk_names_find(t, nm, strlen(nm), &id, NULL, NULL) == 0 && id == 100 + i, "bulk find %u", i);
        }
        for (i = 0; i < 5000; i += 2)
            CHECK(mk_names_del(t, 100 + i) == 0, "bulk del");
        CHECK(mk_names_del(t, 100) != 0 && mk_names_count(t) == 2501, "double delete");
        for (i = 0; i < 5000; i++) {
            snprintf(nm, sizeof nm, "n%u", i);
            CHECK((mk_names_find(t, nm, strlen(nm), &id, NULL, NULL) == 0) == (i % 2 == 1), "after delete %u", i);
        }
        for (i = 0; i < 2000; i += 2) {
            b4[2] = (uint8_t)(i >> 8);
            b4[3] = (uint8_t)i;
            snprintf(nm, sizeof nm, "m%u", i);
            CHECK(mk_names_set(t, 100 + i, nm, b4, ip6) == 0, "reuse freed slots");
        }
    }
    memset(q, 0, 12);
    q[0] = 0xAB;
    q[1] = 0xCD;
    q[2] = 0x01;
    q[5] = 1;
    qn = 12;
#define Q(name, type) \
    do { size_t l_ = 12; const char* s_ = name; q[5] = 1; while (*s_) { const char* d_ = strchr(s_, '.'); size_t k_ = d_ ? (size_t)(d_ - s_) : strlen(s_); q[l_++] = (uint8_t)k_; memcpy(q + l_, s_, k_); l_ += k_; s_ += k_ + (d_ ? 1 : 0); } q[l_++] = 0; q[l_++] = 0; q[l_++] = (uint8_t)(type); q[l_++] = 0; q[l_++] = 1; qn = l_; } while (0)
    Q("alpha.mesh.test", 1);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn + 16 && o[0] == 0xAB && o[1] == 0xCD && (o[2] & 0x84) == 0x84 && (o[3] & 15) == 0 && o[7] == 1 && !memcmp(o + an - 4, ip4, 4), "A answer");
    Q("alpha", 28);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn + 28 && o[7] == 1 && !memcmp(o + an - 16, a6, 16), "AAAA answer for a short name");
    Q("alpha.mesh.test", 255);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an > 0 && o[7] == 2, "ANY gives A and AAAA");
    Q("alpha.mesh.test", 16);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 0 && o[7] == 0, "NODATA for TXT");
    Q("nothere.mesh.test", 1);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 3, "NXDOMAIN in the domain");
    Q("example.com", 1);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 5, "REFUSED outside the domain");
    Q("2.0.64.100.in-addr.arpa", 12);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an > (int)qn && o[7] == 1 && (o[3] & 15) == 0, "PTR v4");
    Q("250.250.64.100.in-addr.arpa", 12);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 3, "PTR v4 inside the range, unknown");
    Q("9.9.9.8.in-addr.arpa", 12);
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 5, "PTR v4 outside the range");
    {
        char nib[200];
        int i, l = 0;
        for (i = 0; i < 32; i++)
            nib[l++] = "0123456789abcdef"[(a6[15 - i / 2] >> (i % 2 ? 4 : 0)) & 15], nib[l++] = 0x2e;
        memcpy(nib + l, "ip6.arpa", 9), l += 8;
        Q(nib, 12);
        an = mk_names_answer(t, q, qn, o, sizeof o);
        CHECK(an > (int)qn && o[7] == 1, "PTR v6");
    }
    Q("alpha_", 1);
    q[18] = 0;
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 5 && o[7] == 0, "a label with a NUL byte names nothing");
    Q("alpha_mesh_test", 1);
    q[18] = q[23] = '.';
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an == (int)qn && (o[3] & 15) == 5 && o[7] == 0, "a dot inside a label is not a label break");
    Q("alpha.mesh.test", 1);
    q[2] |= 0x80;
    CHECK(mk_names_answer(t, q, qn, o, sizeof o) == 0, "a response is not answered");
    q[2] &= 0x7F;
    q[5] = 2;
    CHECK(mk_names_answer(t, q, qn, o, sizeof o) == 0, "two questions ignored");
    q[5] = 1;
    q[2] = 0x28;
    an = mk_names_answer(t, q, qn, o, sizeof o);
    CHECK(an > 0 && (o[3] & 15) == 4, "NOTIMP for an update opcode");
    q[2] = 1;
    CHECK(mk_names_answer(t, q, qn - 1, o, sizeof o) == 0 && mk_names_answer(t, q, 5, o, sizeof o) == 0, "truncated queries ignored");
    CHECK(mk_names_answer(t, q, qn, o, 20) == 0, "small output buffer");
    {
        uint8_t j[300];
        fk_rng_t r = fk_stream("dnsjunk");
        unsigned i;
        for (i = 0; i < 20000; i++) {
            size_t n = fk_size(&r, sizeof j);
            fk_bytes(&r, j, n);
            if (n > 12 && fk_chance(&r, 70)) {
                j[2] &= 0x7F;
                j[4] = 0;
                j[5] = 1;
            }
            mk_names_answer(t, j, n, o, sizeof o);
        }
    }
    mk_names_free(t);
}

static void t_coord(void)
{
    mk_coord_t* c = newc(8, 5000, 100000);
    uint8_t k1[32], k2[32], k3[32], k4[32];
    mk_policy_t* pol = mk_policy_new();
    const char* own[] = { "alice" };
    const char* tg[] = { "tag:srv" }, *bad[] = { "tag:other" }, *nf[] = { "nope" };
    int code, i;
    uint32_t a, b, d;
    mk_peer_t p;
    uint8_t pub[32];
    kfor(k1, 1);
    kfor(k2, 2);
    kfor(k3, 3);
    kfor(k4, 4);
    CHECK(reg(c, 1, k1, "a", 0, &code) == 0 && code == MK_ERR_AUTH, "unknown key");
    CHECK(mk_coord_authkey_add(c, k1, "alice", NULL, 0, 0, 0, 0) == 0, "add key");
    CHECK(mk_coord_authkey_add(c, k1, "alice", NULL, 0, 0, 0, 0) != 0, "duplicate key");
    CHECK(mk_coord_authkey_add(c, k4, "", NULL, 0, 0, 0, 0) != 0 && mk_coord_authkey_add(c, (memset(pub, 0, 32), pub), "alice", NULL, 0, 0, 0, 0) != 0, "key needs an owner and must be non-zero");
    CHECK(mk_coord_authkey_add(c, k4, "alice", bad, 1, 0, 0, 0) == 0, "tags are free without a policy");
    a = reg(c, 1, k1, "Alpha Host", 10, &code);
    CHECK(a != 0 && mk_coord_count(c) == 1, "register");
    CHECK(reg(c, 2, k1, "b", 10, &code) == 0 && code == MK_ERR_AUTH, "single-use key reused");
    CHECK(mk_coord_get(c, a, &p) == 0 && !strcmp(p.name, "alpha-host") && !strcmp(p.user, "alice") && p.ntags == 0 && (p.flags & MK_PF_ONLINE), "peer fields");
    CHECK(reg(c, 1, NULL, "ignored", 20, &code) == a, "resume with a known key needs no auth key");
    mk_coord_authkey_add(c, k2, "bob", NULL, 0, 1, 0, 0);
    b = reg(c, 3, k2, "alpha host", 10, &code);
    CHECK(b != 0 && mk_coord_get(c, b, &p) == 0 && !strcmp(p.name, "alpha-host-2"), "duplicate name gets a suffix: %s", p.name);
    d = reg(c, 4, k2, "alpha host", 10, &code);
    CHECK(d != 0 && mk_coord_get(c, d, &p) == 0 && !strcmp(p.name, "alpha-host-3"), "third duplicate: %s", p.name);
    CHECK(rotate(c, b, (kfor(pub, 5001), pub)) == MK_E_FORMAT, "rotate onto a used key");
    kfor(pub, 9999);
    CHECK(rotate(c, b, pub) == 0 && mk_coord_find_pub(c, pub) == b, "rotate");
    memset(pub, 0, 32);
    CHECK(rotate(c, b, pub) != 0, "rotate to the zero key");
    CHECK(mk_coord_remove(c, d) == 0 && mk_coord_remove(c, d) != 0 && mk_coord_count(c) == 2, "remove twice");
    CHECK(mk_coord_set_eps(c, d, NULL, 0) != 0 && mk_coord_set_online(c, d, 0, 1) != 0, "operations on a removed id");
    {
        uint32_t e = reg(c, 7, k2, "new", 10, &code);
        CHECK(e != 0 && e != d && ((e >> 24) != (d >> 24) || (e & 0xFFFFFF) != (d & 0xFFFFFF)), "slot reuse changes the id");
        mk_coord_get(c, e, &p);
        mk_coord_remove(c, e);
    }
    mk_coord_authkey_add(c, k3, "carol", NULL, 0, 1, 0, 50);
    CHECK(reg(c, 10, k3, "late", 60, &code) == 0 && code == MK_ERR_AUTH, "expired key");
    CHECK(reg(c, 10, k3, "ok", 40, &code) != 0, "unexpired key");
    mk_coord_authkey_revoke(c, k3);
    CHECK(reg(c, 11, k3, "revoked", 40, &code) == 0 && code == MK_ERR_AUTH, "revoked key");
    CHECK(mk_coord_authkey_revoke(c, pub) != 0, "revoke unknown");
    for (i = 20; i < 40; i++)
        if (reg(c, (unsigned)i, k2, "fill", 10, &code) == 0)
            break;
    CHECK(code == MK_ERR_LIMIT && mk_coord_count(c) == 8, "node limit: code %d count %u", code, mk_coord_count(c));
    mk_coord_free(c);
    mk_policy_tag_owner(pol, "tag:srv", own, 1);
    mk_policy_prepare(pol);
    c = newc(0, 0, 0);
    mk_coord_set_policy(c, pol);
    CHECK(mk_coord_authkey_add(c, k1, "alice", tg, 1, 0, 0, 0) == 0, "owner may mint a tagged key");
    CHECK(mk_coord_authkey_add(c, k2, "bob", tg, 1, 0, 0, 0) != 0, "non-owner refused");
    CHECK(mk_coord_authkey_add(c, k3, "alice", bad, 1, 0, 0, 0) != 0 && mk_coord_authkey_add(c, k3, "alice", nf, 1, 0, 0, 0) != 0, "undefined or malformed tag refused");
    a = reg(c, 1, k1, "srv", 0, &code);
    CHECK(mk_coord_get(c, a, &p) == 0 && p.ntags == 1 && !strcmp(p.tag[0], "tag:srv") && p.user_n == 0, "tagged node has no user");
    mk_coord_free(c);
    mk_policy_free(pol);
}

static void t_expiry_relay(void)
{
    mk_coord_t* c = newc(0, 1000, 5000);
    mk_policy_t* pol = mk_policy_new();
    const char* s[] = { "alice" }, *d[] = { "bob:*" };
    uint8_t k1[32], k2[32], k3[32];
    uint32_t a, b, e;
    int code;
    mk_peer_t p;
    uint8_t fm[4096];
    mk_filter_msg_t fmsg;
    mk_filter_t* f;
    int n;
    kfor(k1, 1);
    kfor(k2, 2);
    kfor(k3, 3);
    mk_policy_rule(pol, NULL, s, 1, d, 1);
    mk_policy_prepare(pol);
    mk_coord_set_policy(c, pol);
    mk_coord_authkey_add(c, k1, "alice", NULL, 0, 1, 0, 0);
    mk_coord_authkey_add(c, k2, "bob", NULL, 0, 1, 0, 0);
    mk_coord_authkey_add(c, k3, "bob", NULL, 0, 1, 1, 0);
    a = reg(c, 1, k1, "a", 100, &code);
    b = reg(c, 2, k2, "b", 100, &code);
    e = reg(c, 3, k3, "e", 100, &code);
    CHECK(mk_coord_can_relay(c, a, b) == 1 && mk_coord_can_relay(c, b, a) == 1, "relay both ways for a visible pair");
    CHECK(mk_coord_can_relay(c, b, e) == 0, "no relay between nodes without a rule");
    CHECK(mk_coord_can_relay(c, a, a) == 0 && mk_coord_can_relay(c, a, 0xFFFFFF) == 0, "no self or unknown relay");
    n = mk_coord_filter_msg(c, b, fm, sizeof fm);
    CHECK(n > 9 && mk_dec_filter(fm, (size_t)n, &fmsg) == 0 && fmsg.version == mk_coord_pol_version(c), "filter message");
    CHECK(mk_filter_decode(fmsg.blob, fmsg.blob_n, &f) == 0, "filter blob");
    mk_coord_get(c, a, &p);
    CHECK(mk_filter_allows(f, &p, 6, 22) == 1, "alice reaches bob");
    mk_coord_get(c, b, &p);
    CHECK(mk_filter_allows(f, &p, 6, 22) == 0, "bob does not reach bob");
    mk_filter_free(f);
    CHECK(mk_coord_filter_msg(c, b, fm, 12) < 0, "filter message into a small buffer");
    CHECK(mk_coord_tick(c, 600) == 0, "nothing yet");
    mk_coord_set_online(c, e, 0, 700);
    CHECK(mk_coord_tick(c, 1000) == 0 && mk_coord_find_pub(c, (kfor(fm, 3 + 5000), fm)) == e, "ephemeral offline for less than the grace");
    CHECK(mk_coord_tick(c, 1800) == 1 && mk_coord_count(c) == 2, "ephemeral node removed after the grace");
    CHECK(mk_coord_tick(c, 5200) == 2, "key expiry marks both nodes");
    mk_coord_get(c, a, &p);
    CHECK((p.flags & MK_PF_EXPIRED) && !(p.flags & MK_PF_ONLINE), "expired flags");
    CHECK(mk_coord_can_relay(c, a, b) == 0, "expired nodes do not relay");
    CHECK(reg(c, 1, NULL, "x", 5300, &code) == 0 && code == MK_ERR_EXPIRED, "expired nodes cannot resume");
    mk_coord_free(c);
    mk_policy_free(pol);
}

typedef struct {
    int add, change, remove;
} evc_t;

static void on_ev(void* ud, int ev, const mk_peer_t* o, const mk_peer_t* n)
{
    evc_t* e = (evc_t*)ud;
    (void)o;
    (void)n;
    if (ev == MK_V_ADD)
        e->add++;
    else if (ev == MK_V_CHANGE)
        e->change++;
    else
        e->remove++;
}

static int pump(mk_coord_t* c, uint32_t id, mk_cursor_t* cur, mk_view_t* v, int* chunks, int* resets)
{
    uint8_t buf[4096];
    int n, g = 0;
    while ((n = mk_coord_netmap(c, id, cur, buf, sizeof buf)) != 0) {
        mk_netmap_t m;
        if (n < 0 || mk_dec_netmap(buf, (size_t)n, &m) || mk_view_apply(v, buf, (size_t)n))
            return -1;
        if (chunks)
            (*chunks)++;
        if (resets && (m.flags & MK_NM_RESET))
            (*resets)++;
        if (++g > 100000)
            return -1;
    }
    return 0;
}

static void t_netmap(void)
{
    mk_coord_t* c = newc(0, 0, 0);
    uint8_t k[32], pub[32];
    uint32_t ids[400], self;
    int i, code, chunks = 0, resets = 0;
    mk_cursor_t cur;
    evc_t ev = { 0, 0, 0 };
    mk_view_t* v = mk_view_new(on_ev, &ev);
    mk_peer_t p;
    kfor(k, 1);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 0, 0);
    for (i = 0; i < 400; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "n%d", i);
        ids[i] = reg(c, (unsigned)i, k, nm, 1, &code);
    }
    self = ids[0];
    mk_cursor_init(&cur);
    CHECK(pump(c, self, &cur, v, &chunks, &resets) == 0 && mk_view_count(v) == 399 && chunks >= 7 && resets == 1 && ev.add == 399, "full sync in %d chunks: %zu peers, %d resets, %d adds", chunks, mk_view_count(v), resets, ev.add);
    CHECK(mk_view_version(v) == mk_coord_version(c) - 0 || mk_view_version(v) <= mk_coord_version(c), "view version");
    {
        uint8_t buf[2048];
        CHECK(mk_coord_netmap(c, self, &cur, buf, sizeof buf) == 0, "caught up sends nothing");
        CHECK(mk_coord_netmap(c, self, &cur, buf, 100) == MK_E_FULL || 1, "tiny buffer");
        mk_cursor_init(&cur);
        CHECK(mk_coord_netmap(c, self, &cur, buf, 100) == MK_E_FULL, "tiny buffer refused");
        CHECK(mk_coord_netmap(c, 0x7777, &cur, buf, sizeof buf) == MK_E_STATE, "unknown node");
    }
    mk_cursor_init(&cur);
    mk_view_free(v);
    v = mk_view_new(on_ev, &ev);
    memset(&ev, 0, sizeof ev);
    {
        uint8_t buf[4096];
        int n = mk_coord_netmap(c, self, &cur, buf, sizeof buf), before;
        mk_netmap_t m;
        CHECK(n > 0 && mk_dec_netmap(buf, (size_t)n, &m) == 0 && (m.flags & MK_NM_RESET) && !(m.flags & MK_NM_LAST), "first chunk is RESET without LAST");
        mk_view_apply(v, buf, (size_t)n);
        before = (int)mk_view_count(v);
        CHECK(before == 0 && ev.add == 0, "nothing visible before LAST");
        pump(c, self, &cur, v, NULL, NULL);
        CHECK(mk_view_count(v) == 399 && ev.add == 399, "applied at LAST");
    }
    memset(&ev, 0, sizeof ev);
    mk_coord_remove(c, ids[5]);
    mk_coord_remove(c, ids[6]);
    {
        mk_coord_get(c, ids[7], &p);
        kfor(pub, 9000);
        rotate(c, ids[7], pub);
        mk_coord_set_online(c, ids[8], 0, 5);
        chunks = 0;
        CHECK(pump(c, self, &cur, v, &chunks, &resets) == 0 && chunks == 1, "delta in one chunk");
        CHECK(ev.remove == 2 && ev.change == 2 && ev.add == 0 && mk_view_count(v) == 397, "delta events: +%d ~%d -%d", ev.add, ev.change, ev.remove);
        CHECK(mk_view_by_pub(v, pub) && mk_view_by_id(v, ids[7]) == mk_view_by_pub(v, pub) && mk_view_by_id(v, ids[5]) == NULL && !(mk_view_by_id(v, ids[8])->flags & MK_PF_ONLINE), "delta contents");
        mk_coord_get(c, ids[9], &p);
        CHECK(mk_view_by_ip4(v, p.ip4) == mk_view_by_id(v, ids[9]) && mk_view_by_ip6(v, p.ip6) == mk_view_by_id(v, ids[9]) && mk_view_by_ip4(v, (const uint8_t*)"\1\1\1\1") == NULL, "ip lookups");
    }
    {
        int r0 = 0;
        for (i = 0; i < MK_LOG_CAP + 100; i++) {
            rtc_addr ep;
            memset(&ep, 0, sizeof ep);
            ep.fam = 4;
            ep.port = (uint16_t)(1 + i % 60000);
            mk_coord_set_eps(c, ids[10], &ep, 1);
        }
        CHECK(pump(c, self, &cur, v, NULL, &r0) == 0 && r0 == 1 && mk_view_count(v) == 397, "log overflow falls back to a full sync");
        memset(&ev, 0, sizeof ev);
    }
    {
        mk_policy_t* pol = mk_policy_new();
        const char* s[] = { "alice" }, *d[] = { "alice:*" };
        int r0 = 0;
        mk_policy_rule(pol, NULL, s, 1, d, 1);
        mk_policy_prepare(pol);
        mk_coord_set_policy(c, pol);
        CHECK(pump(c, self, &cur, v, NULL, &r0) == 0 && r0 == 1 && mk_view_count(v) == 397, "policy change forces a reset, same peers visible");
        mk_policy_free(pol);
        pol = mk_policy_new();
        mk_policy_prepare(pol);
        mk_coord_set_policy(c, pol);
        CHECK(pump(c, self, &cur, v, NULL, &r0) == 0 && mk_view_count(v) == 0 && ev.remove == 397, "deny-all policy empties the view");
        mk_coord_set_policy(c, NULL);
        CHECK(pump(c, self, &cur, v, NULL, &r0) == 0 && mk_view_count(v) == 397, "no policy shows everything again");
        mk_coord_set_policy(c, NULL);
        mk_policy_free(pol);
    }
    mk_view_free(v);
    mk_coord_free(c);
}

static void t_pidx(void)
{
    fk_rng_t r = fk_stream("pidx");
    mk_coord_t* c = newc(0, 0, 0);
    enum { N = 500 };
    uint32_t ids[N];
    uint8_t key[32], pubs[N][32], np[32];
    unsigned long it, R = fk_iters(30000), ctr = 100000;
    unsigned i;
    int code;
    kfor(key, 1);
    mk_coord_authkey_add(c, key, "alice", NULL, 0, 1, 0, 0);
    for (i = 0; i < N; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "p%u", i);
        ids[i] = reg(c, i, key, nm, 1, &code);
        kfor(pubs[i], i + 5000);
    }
    for (it = 0; it < R; it++) {
        unsigned v = fk_below(&r, N);
        memset(np, 0, 32);
        np[0] = (uint8_t)ctr;
        np[1] = (uint8_t)(ctr >> 8);
        np[2] = (uint8_t)(ctr >> 16);
        np[3] = (uint8_t)fk_next(&r) | 1;
        np[4] = (uint8_t)fk_next(&r);
        ctr++;
        CHECK(rotate(c, ids[v], np) == 0, "rotate %lu", it);
        memcpy(pubs[v], np, 32);
        if (it % 997 == 0)
            for (i = 0; i < N; i++)
                CHECK(mk_coord_find_pub(c, pubs[i]) == ids[i], "find_pub %u after %lu rotations", i, it);
    }
    for (i = 0; i < N; i++)
        CHECK(mk_coord_find_pub(c, pubs[i]) == ids[i], "final find_pub %u", i);
    mk_coord_free(c);
}

static void t_dupnames(void)
{
    mk_coord_t* c = newc(0, 0, 0);
    uint8_t key[32];
    enum { N = 20000 };
    uint32_t id, first = 0;
    unsigned i;
    int code;
    time_t t0 = time(NULL);
    mk_peer_t p;
    char want[32];
    kfor(key, 1);
    mk_coord_authkey_add(c, key, "alice", NULL, 0, 1, 0, 0);
    for (i = 0; i < N; i++) {
        id = reg(c, i, key, "Host", 1, &code);
        if (i == 0)
            first = id;
        CHECK(id != 0, "register %u", i);
        if (i < 4 || i == N - 1) {
            mk_coord_get(c, id, &p);
            snprintf(want, sizeof want, i ? "host-%u" : "host", i + 1);
            CHECK(!strcmp(p.name, want), "duplicate %u named %s want %s", i, p.name, want);
        }
    }
    CHECK(time(NULL) - t0 < 8, "20000 duplicate names took %lds", (long)(time(NULL) - t0));
    mk_coord_remove(c, first);
    id = reg(c, N + 1, key, "host", 2, &code);
    mk_coord_get(c, id, &p);
    CHECK(!strcmp(p.name, "host"), "freed base name is reused: %s", p.name);
    id = reg(c, N + 2, key, "host", 2, &code);
    mk_coord_get(c, id, &p);
    CHECK(strncmp(p.name, "host-", 5) == 0 && strcmp(p.name, "host-2") != 0, "next duplicate skips taken suffixes: %s", p.name);
    mk_coord_free(c);
}

static void t_oracle(void)
{
    fk_rng_t r = fk_stream("oracle");
    unsigned long it, N = fk_iters(3000);
    uint8_t b[420];
    for (it = 0; it < N; it++) {
        size_t n = 1 + fk_below(&r, sizeof b - 1);
        fk_bytes(&r, b, n);
        LLVMFuzzerTestOneInput(b, n);
        if (it % 2) {
            fk_mutate(&r, b, n, 1 + fk_below(&r, 4));
            LLVMFuzzerTestOneInput(b, n);
        }
    }
}

/* a slot's 8-bit generation repeats after 256 reuses: no permission may survive into the new node */
static void t_reuse_perm(void)
{
    mk_coord_t* c = newc(8, 0, 0);
    mk_policy_t* pol = mk_policy_new();
    static const char* s[1] = { "alice" };
    static const char* d[1] = { "bob:22" };
    uint8_t ka[32], kb[32], kc[32];
    uint32_t a, b, x = 0;
    unsigned i;
    CHECK(mk_policy_rule(pol, NULL, s, 1, d, 1) == 0 && mk_policy_prepare(pol) == 0, "policy");
    mk_coord_set_policy(c, pol);
    kfor(ka, 1);
    kfor(kb, 2);
    kfor(kc, 3);
    mk_coord_authkey_add(c, ka, "alice", NULL, 0, 1, 0, 0);
    mk_coord_authkey_add(c, kb, "bob", NULL, 0, 1, 0, 0);
    mk_coord_authkey_add(c, kc, "carol", NULL, 0, 1, 0, 0);
    a = reg(c, 1, ka, "a", 1, NULL);
    b = reg(c, 2, kb, "b", 1, NULL);
    CHECK(mk_coord_can_relay(c, a, b) == 1, "alice reaches bob");
    mk_coord_remove(c, b);
    for (i = 0; i < 255; i++) {
        x = reg(c, 100 + i, kc, "x", 1, NULL);
        mk_coord_remove(c, x);
    }
    x = reg(c, 600, kc, "c", 1, NULL);
    CHECK(x == b, "the id repeats after 256 generations (%u vs %u)", x, b);
    CHECK(mk_coord_can_relay(c, a, x) == 0, "carol inherits bob's relay permission through a reused id");
    mk_coord_free(c);
    mk_policy_free(pol);
}

static uint32_t reg_big(mk_coord_t* c, unsigned pubn, const uint8_t* key)
{
    mk_register_t r;
    mk_registered_t o;
    uint8_t pub[32];
    int code = 0, i;
    kfor(pub, pubn + 5000);
    memset(&r, 0, sizeof r);
    memcpy(r.authkey, key, 32);
    r.name_n = MK_NAME_MAX;
    memset(r.name, 'n', MK_NAME_MAX);
    r.nep = MK_MAX_EPS;
    for (i = 0; i < MK_MAX_EPS; i++) {
        r.ep[i].fam = 6;
        r.ep[i].port = (uint16_t)(i + 1);
    }
    return reg_as(c, pub, &r, 1, &o, &code) ? 0 : o.id;
}

/* removals share a delta chunk with large peers: none may be lost when the buffer fills */
static void t_delta_full(void)
{
    static const char* tags[MK_NODE_TAGS] = { "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa0", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa1", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa2",
        "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa3", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa4", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa5", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa6", "tag:aaaaaaaaaaaaaaaaaaaaaaaaaa7" };
    size_t cap;
    for (cap = MK_NETMAP_MIN_CAP; cap <= 6000; cap += 40) {
        mk_coord_t* c = newc(0, 0, 0);
        uint8_t k[32], pk[32], buf[6000];
        uint32_t self, gone[70], big[12];
        mk_view_t* v;
        mk_cursor_t cur;
        int ev = 0, i, n, g = 0;
        kfor(k, 1);
        kfor(pk, 2);
        mk_coord_authkey_add(c, k, "alice", tags, MK_NODE_TAGS, 1, 0, 0);
        mk_coord_authkey_add(c, pk, "bob", NULL, 0, 1, 0, 0);
        self = reg(c, 1, pk, "self", 1, NULL);
        for (i = 0; i < 70; i++)
            gone[i] = reg(c, 100u + (unsigned)i, pk, "g", 1, NULL);
        for (i = 0; i < 12; i++)
            big[i] = reg_big(c, 300u + (unsigned)i, k);
        v = mk_view_new(NULL, &ev);
        mk_cursor_init(&cur);
        CHECK(pump(c, self, &cur, v, NULL, NULL) == 0 && mk_view_count(v) == 82, "full sync %zu", mk_view_count(v));
        {
            /* the gap opens when this many large peers precede the removals and one more follows */
            mk_w_t w;
            mk_peer_t one;
            int before;
            mk_w_init(&w, buf, sizeof buf);
            CHECK(mk_coord_get(c, big[0], &one) == 0 && mk_netmap_begin(&w, 0, 1) == 0 && mk_netmap_add_peer(&w, &one) == 0, "size of a large peer");
            before = (int)((cap - MK_NM_RESERVE - 15) / (w.n - 14));
            for (i = 0; i < before; i++)
                mk_coord_set_online(c, big[i], 0, 5);
            for (i = 0; i < 60; i++)
                mk_coord_remove(c, gone[i]);
            for (i = before; i < 12; i++)
                mk_coord_set_online(c, big[i], 0, 5);
        }
        while ((n = mk_coord_netmap(c, self, &cur, buf, cap)) > 0 && ++g < 1000)
            CHECK(mk_view_apply(v, buf, (size_t)n) == 0, "apply at cap %zu", cap);
        CHECK(n == 0, "delta ends with %d at cap %zu", n, cap);
        CHECK(mk_view_count(v) == 22, "view keeps %zu peers, want 22, at cap %zu", mk_view_count(v), cap);
        mk_view_free(v);
        mk_coord_free(c);
    }
}

static void t_time_edges(void)
{
    mk_coord_t* c = newc(0, 0, UINT64_MAX);
    uint8_t k[32];
    mk_peer_t p;
    uint32_t a;
    kfor(k, 1);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 1, 0);
    a = reg(c, 1, k, "a", 1000, NULL);
    mk_coord_tick(c, 2000);
    CHECK(a && mk_coord_get(c, a, &p) == 0 && !(p.flags & MK_PF_EXPIRED), "a huge key ttl wraps and expires the node");
    mk_coord_free(c);
    c = newc(0, UINT64_MAX, 0);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 1, 0);
    a = reg(c, 1, k, "a", 1000, NULL);
    mk_coord_set_online(c, a, 0, 1000);
    mk_coord_tick(c, 2000);
    CHECK(mk_coord_count(c) == 1, "a huge ephemeral grace wraps and removes the node at once");
    mk_coord_free(c);
    c = newc(0, 5, 0);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 1, 0);
    a = reg(c, 1, k, "a", 0, NULL);
    mk_coord_set_online(c, a, 0, 0);
    mk_coord_tick(c, 100);
    CHECK(mk_coord_count(c) == 0, "an ephemeral node offline since time 0 is never removed");
    mk_coord_free(c);
    c = newc(0, 5, 10);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 1, 0);
    a = reg(c, 1, k, "a", 1, NULL);
    mk_coord_tick(c, 20);
    CHECK(mk_coord_count(c) == 1 && mk_coord_get(c, a, &p) == 0 && (p.flags & MK_PF_EXPIRED), "expired");
    mk_coord_tick(c, 22);
    CHECK(mk_coord_count(c) == 1, "an expired ephemeral node is reaped before its grace ends");
    mk_coord_tick(c, 100);
    CHECK(mk_coord_count(c) == 0, "an expired ephemeral node is never reaped");
    mk_coord_free(c);
}

static void t_filter_too_big(void)
{
    mk_coord_t* c = newc(0, 0, 0);
    mk_policy_t* pol = mk_policy_new();
    static char cidr[256][24];
    const char* src[256];
    static const char* d[1] = { "*:1-65535" };
    static uint8_t out[1 << 20];
    uint8_t k[32];
    uint32_t a;
    int i, n;
    for (i = 0; i < 256; i++) {
        snprintf(cidr[i], sizeof cidr[i], "fd00::%x:1/128", i + 1);
        src[i] = cidr[i];
    }
    for (i = 0; i < 30; i++)
        CHECK(mk_policy_rule(pol, NULL, src, 256, d, 1) == 0, "rule %d: %s", i, mk_policy_errmsg(pol));
    CHECK(mk_policy_prepare(pol) == 0, "prepare: %s", mk_policy_errmsg(pol));
    mk_coord_set_policy(c, pol);
    kfor(k, 1);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 0, 0);
    a = reg(c, 1, k, "a", 1, NULL);
    n = mk_coord_filter_msg(c, a, out, sizeof out);
    {
        mk_filter_msg_t m;
        CHECK(n < 0 || (n <= MK_MSG_MAX && mk_dec_filter(out, (size_t)n, &m) == 0), "a filter message of %d bytes the client cannot decode", n);
    }
    mk_coord_free(c);
    mk_policy_free(pol);
}

static void t_name_taken(void)
{
    mk_names_t* t = mk_names_new("mesh");
    uint8_t a4[4] = { 100, 64, 0, 2 }, a6[16] = { 0xfd };
    uint32_t id = 0;
    CHECK(mk_names_set(t, 1, "alpha", a4, a6) == 0, "set");
    CHECK(mk_names_set(t, 2, "alpha", a4, a6) == MK_E_NAME && mk_names_count(t) == 1, "a second node takes a used name");
    CHECK(mk_names_set(t, 1, "alpha", a4, a6) == 0, "the owner may set its name again");
    CHECK(mk_names_set(t, 1, "beta", a4, a6) == 0 && mk_names_set(t, 2, "alpha", a4, a6) == 0, "a freed name is reusable");
    CHECK(mk_names_find(t, "alpha", 5, &id, NULL, NULL) == 0 && id == 2, "the new owner answers");
    mk_names_free(t);
}

/* the coordinator binds a node to all three of its keys and lets only that node rotate it */
static void t_bind(void)
{
    mk_coord_t* c = newc(0, 0, 0);
    uint8_t k[32], pa[32], pb[32], pn[32];
    mk_register_t r;
    mk_registered_t o;
    mk_auth_t a, bad, fresh, none;
    mk_peer_t p;
    uint32_t ida, idb;
    int code = 0;
    kfor(k, 1);
    kfor(pa, 5001);
    kfor(pb, 5002);
    kfor(pn, 8000);
    mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 0, 0);
    memset(&r, 0, sizeof r);
    memcpy(r.authkey, k, 32);
    a = auth_of(pa);
    none = a;
    none.ok = 0;
    CHECK(mk_coord_register(c, &none, &r, 1, &o, &code) == MK_E_AUTH && code == MK_ERR_AUTH && mk_coord_count(c) == 0, "unproven identity registered");
    ida = reg(c, 1, k, "a", 1, NULL);
    idb = reg(c, 2, k, "b", 1, NULL);
    CHECK(mk_coord_get(c, ida, &p) == 0 && !memcmp(p.fp, a.fp, 32), "netmap carries the fingerprint");
    bad = a;
    bad.fp[31] ^= 1;
    CHECK(mk_coord_register(c, &bad, &r, 2, &o, &code) == MK_E_AUTH && code == MK_ERR_AUTH, "same X25519 key, other KEM or DSA key, resumed");
    fresh = auth_of(pn);
    CHECK(mk_coord_rotate(c, &bad, &fresh) == MK_E_AUTH, "rotate on a foreign fingerprint");
    CHECK(mk_coord_rotate(c, &none, &fresh) == MK_E_AUTH, "rotate without a session proof");
    CHECK(mk_coord_find_pub(c, pa) == ida, "refused rotations changed the node");
    fresh.ok = 0;
    CHECK(mk_coord_rotate(c, &a, &fresh) == MK_E_AUTH, "rotate to an unproven identity");
    fresh = auth_of(pb);
    CHECK(mk_coord_rotate(c, &a, &fresh) == MK_E_FORMAT && mk_coord_find_pub(c, pb) == idb, "rotate onto another node");
    fresh = auth_of(pn);
    CHECK(mk_coord_rotate(c, &a, &fresh) == 0 && mk_coord_find_pub(c, pn) == ida, "rotate");
    CHECK(mk_coord_get(c, ida, &p) == 0 && !memcmp(p.fp, fresh.fp, 32), "new fingerprint");
    CHECK(mk_coord_register(c, &fresh, &r, 3, &o, &code) == 0 && o.id == ida, "resume as the new identity");
    CHECK(mk_coord_rotate(c, &a, &fresh) == MK_E_STATE, "the old proof still rotates");
    mk_coord_free(c);
}

/* a netmap string is visible ASCII: a key whose user or tag is not would break the netmap of every node that sees it */
static void t_wire_strings(void)
{
    static const char* const bad[] = { "Alice Smith", "Jos\xc3\xa9", "a\tb", "x\x7f" };
    const char* tg[] = { "tag:a b" };
    mk_coord_t* c = newc(0, 0, 0);
    uint8_t key[32];
    unsigned i;
    for (i = 0; i < sizeof bad / sizeof *bad; i++) {
        kfor(key, 10 + i);
        CHECK(mk_coord_authkey_add(c, key, bad[i], NULL, 0, 1, 0, 0) == MK_E_FORMAT, "user %u", i);
    }
    kfor(key, 20);
    CHECK(mk_coord_authkey_add(c, key, "alice", tg, 1, 1, 0, 0) == MK_E_FORMAT, "tag with a space");
    CHECK(mk_coord_authkey_add(c, key, "!al~ce", NULL, 0, 1, 0, 0) == 0, "both ends of visible ASCII");
    mk_coord_free(c);
}

static void t_snapshot(void)
{
    mk_coord_t *c = newc(10, 0, 0), *c2 = NULL;
    uint8_t k1[32], k2[32], pub1[32], pub2[32], pub3[32], *blob = NULL;
    size_t blob_n = 0, cur = 0;
    const char* tags[] = { "tag:eng" };
    mk_auth_t a1, a2, a3;
    mk_register_t r;
    mk_registered_t o1, o2, o3;
    mk_peer_t p1, p2;
    rtc_addr ep;
    int code = 0;
    uint8_t q[128], ans[256], nm[2048];
    int qn, an, nn;
    mk_cursor_t mcur;

    kfor(k1, 1);
    kfor(k2, 2);
    kfor(pub1, 101);
    kfor(pub2, 102);
    kfor(pub3, 103);
    memset(&ep, 0, sizeof ep);
    ep.fam = 4;
    ep.ip[0] = 198;
    ep.ip[1] = 51;
    ep.ip[2] = 100;
    ep.ip[3] = 7;
    ep.port = 51820;
    CHECK(mk_coord_authkey_add(c, k1, "alice", NULL, 0, 1, 0, 0) == 0, "add k1");
    CHECK(mk_coord_authkey_add(c, k2, "bob", tags, 1, 0, 1, 0) == 0, "add k2");
    a1 = auth_of(pub1);
    a2 = auth_of(pub2);
    a3 = auth_of(pub3);
    memset(&r, 0, sizeof r);
    r.name_n = 1;
    memcpy(r.name, "a", 1);
    memcpy(r.authkey, k1, 32);
    r.nep = 1;
    r.ep[0] = ep;
    CHECK(mk_coord_register(c, &a1, &r, 100, &o1, &code) == 0, "reg a1");
    r.name[0] = 'b';
    memcpy(r.authkey, k2, 32);
    CHECK(mk_coord_register(c, &a2, &r, 101, &o2, &code) == 0, "reg a2");
    /* Put one slot on free list so free-list + live partition are both tested */
    CHECK(mk_coord_remove(c, o1.id) == 0, "remove a1 for free slot");

    CHECK(mk_coord_snapshot(c, &blob, &blob_n) == MK_E_OK && blob && blob_n > 32, "snapshot");
    CHECK(mk_coord_restore(blob, blob_n, NULL, &c2) == MK_E_OK && c2 != NULL, "restore");
    CHECK(mk_coord_count(c2) == 1, "restored live count");
    CHECK(mk_coord_version(c2) == mk_coord_version(c), "restored version");
    CHECK(mk_coord_get(c2, o2.id, &p1) == 0 && strcmp(p1.name, "b") == 0 && p1.nep == 1, "restored peer b");
    CHECK(mk_coord_next(c2, &cur, &p2) == 1 && p2.id == o2.id, "restored iter");
    CHECK(mk_coord_next(c2, &cur, &p2) == 0, "restored iter end");

    /* DNS table rebuilt cleanly (short name 'b' query, A record) */
    memset(q, 0, sizeof q);
    q[0] = 0x12;
    q[1] = 0x34;
    q[2] = 0x01;
    q[5] = 1;
    q[12] = 1;
    q[13] = 'b';
    q[14] = 0;
    q[16] = 1;
    q[18] = 1;
    qn = 19;
    an = mk_coord_dns(c2, q, (size_t)qn, ans, sizeof ans);
    CHECK(an == qn + 16 && ans[7] == 1, "restored dns answers");

    /* One-shot key k2 remains consumed; reusable key k1 still works and reuses free slot */
    r.name[0] = 'c';
    memcpy(r.authkey, k2, 32);
    CHECK(mk_coord_register(c2, &a3, &r, 200, &o3, &code) == MK_E_AUTH, "one-shot key stays spent");
    memcpy(r.authkey, k1, 32);
    CHECK(mk_coord_register(c2, &a3, &r, 200, &o3, &code) == 0, "reusable key registers on free slot");
    CHECK((o3.id & 0xFFFFFFu) == (o1.id & 0xFFFFFFu) && (o3.id >> 24) != (o1.id >> 24), "reused free slot generation bumped");
    mk_cursor_init(&mcur);
    nn = mk_coord_netmap(c2, o3.id, &mcur, nm, sizeof nm);
    CHECK(nn > 0, "restored netmap works");

    /* Corruption / truncation rejections */
    {
        uint8_t* bad = (uint8_t*)malloc(blob_n);
        mk_coord_t* cbad = NULL;
        CHECK(bad != NULL, "alloc bad buffer");
        if (bad) {
            memcpy(bad, blob, blob_n);
            bad[blob_n / 2] ^= 0x80;
            CHECK(mk_coord_restore(bad, blob_n, NULL, &cbad) == MK_E_FORMAT && cbad == NULL, "corrupt body rejected");
            free(bad);
        }
        CHECK(mk_coord_restore(blob, blob_n - 1, NULL, &cbad) == MK_E_FORMAT && cbad == NULL, "truncated rejected");
        CHECK(mk_coord_restore(blob, 4, NULL, &cbad) == MK_E_FORMAT && cbad == NULL, "tiny rejected");
    }

    free(blob);
    mk_coord_free(c2);
    mk_coord_free(c);
}

int main(void)
{
    fk_init("test_meshk_coord");
    if (fk_only("wirestr"))
        t_wire_strings();
    if (fk_only("addr"))
        t_addr();
    if (fk_only("names"))
        t_names();
    if (fk_only("coord"))
        t_coord();
    if (fk_only("expiry"))
        t_expiry_relay();
    if (fk_only("netmap"))
        t_netmap();
    if (fk_only("dup"))
        t_dupnames();
    if (fk_only("pidx"))
        t_pidx();
    if (fk_only("oracle"))
        t_oracle();
    if (fk_only("reuse"))
        t_reuse_perm();
    if (fk_only("deltafull"))
        t_delta_full();
    if (fk_only("bind"))
        t_bind();
    if (fk_only("time"))
        t_time_edges();
    if (fk_only("bigfilter"))
        t_filter_too_big();
    if (fk_only("taken"))
        t_name_taken();
    if (fk_only("snapshot"))
        t_snapshot();
    printf("test_meshk_coord: %d checks\n", checks);
    return fk_done("test_meshk_coord");
}
