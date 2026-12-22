// covers: c:src/core/meshk/mk-coord.c c:src/core/meshk/mk-noise.c c:src/core/dyn-pqk.c -- forced allocation failure
/*
 * test_meshk_oom.c -- forced allocation failure over the whole meshk surface: allocation N of one fixed scenario fails, for
 * every N. The call that hit it must report it and leave its object unchanged (the same call succeeds when repeated), and the
 * live-allocation count must return to zero.
 * The control plane crypto then gets the same treatment inside OpenSSL's own allocator: a step that reports success under a
 * fault must produce what the next step accepts, a step that fails must leave nothing behind and succeed when repeated.
 */
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/dyn-meshk.h"

#undef malloc
#undef calloc
#undef realloc
#undef free

static long fail_at, attempts, live, hit;
static int fails;
#define OK(c, ...) do { if (!(c) && fails++ < 20) { printf("FAIL "); printf(__VA_ARGS__); printf(" [fail_at %ld]\n", fail_at); } } while (0)
/* a call that failed under the injected fault must succeed when repeated */
#define TRY(expr, what) do { long h0 = hit; if (!(expr)) { OK(!h0 && hit, what " failed without a fault"); OK((expr), what " does not succeed on retry"); } } while (0)

static int boom(void)
{
    if (++attempts != fail_at)
        return 0;
    hit = 1;
    return 1;
}

void* mo_malloc(size_t n)
{
    void* p = boom() ? NULL : malloc(n);
    live += p != NULL;
    return p;
}

void* mo_calloc(size_t n, size_t m)
{
    void* p = boom() ? NULL : calloc(n, m);
    live += p != NULL;
    return p;
}

void* mo_realloc(void* q, size_t n)
{
    int fresh = q == NULL;
    void* p = boom() ? NULL : realloc(q, n);
    live += p != NULL && fresh;
    return p;
}

void mo_free(void* p)
{
    live -= p != NULL;
    free(p);
}

static void key32(uint8_t k[32], unsigned n)
{
    memset(k, 0, 32);
    k[0] = (uint8_t)n;
    k[1] = (uint8_t)(n >> 8);
    k[31] = 0x40;
}

static void on_ev(void* ud, int ev, const mk_peer_t* old, const mk_peer_t* cur)
{
    (void)ev;
    (void)old;
    (void)cur;
    ++*(int*)ud;
}

static mk_policy_t* pol_new(void)
{
    static const char* mem[2] = { "alice", "bob" };
    static const char* own[1] = { "alice" };
    static const char* src[2] = { "group:dev", "db" };
    static const char* dst[2] = { "tag:srv:22", "*:80" };
    mk_policy_t* p = mk_policy_new();
    if (!p) {
        OK(hit, "policy_new");
        p = mk_policy_new();
    }
    TRY(mk_policy_group(p, "group:dev", mem, 2) == 0, "group");
    TRY(mk_policy_tag_owner(p, "tag:srv", own, 1) == 0, "tag_owner");
    TRY(mk_policy_host(p, "db", "100.64.0.7") == 0, "host");
    TRY(mk_policy_rule(p, "tcp", src, 2, dst, 2) == 0, "rule");
    TRY(mk_policy_rule(p, "udp", src, 1, dst, 1) == 0, "rule2");
    TRY(mk_policy_prepare(p) == 0, "prepare");
    return p;
}

static void scenario(void)
{
    mk_coord_cfg_t cfg = { "mesh", 0, 100, 0, 7 };
    mk_coord_t* c;
    mk_view_t* v;
    mk_policy_t* p;
    mk_names_t* nm;
    int ev = 0, i, n, code;
    uint32_t ids[80];
    uint8_t k[32], pub[32], buf[4096], fb[4096];
    mk_cursor_t cur;
    static const char* tg[1] = { "tag:srv" };

    c = mk_coord_new(&cfg);
    if (!c) {
        OK(hit, "coord_new");
        c = mk_coord_new(&cfg);
    }
    v = mk_view_new(on_ev, &ev);
    if (!v) {
        OK(hit, "view_new");
        v = mk_view_new(on_ev, &ev);
    }
    nm = mk_names_new("mesh");
    if (!nm) {
        OK(hit, "names_new");
        nm = mk_names_new("mesh");
    }
    for (i = 0; i < 100; i++) {
        uint8_t a4[4] = { 100, 64, 0, 1 }, a6[16] = { 0xfd };
        char name[16];
        snprintf(name, sizeof name, "h%d", i);
        a4[3] = (uint8_t)i;
        a6[15] = (uint8_t)i;
        TRY(mk_names_set(nm, (uint32_t)i + 1, name, a4, a6) == 0, "names_set");
    }
    OK(mk_names_count(nm) == 100, "names count %zu", mk_names_count(nm));
    p = pol_new();
    {
        int rc = mk_coord_set_policy(c, p);
        if (rc) {
            OK(hit, "set_policy");
            TRY(mk_coord_set_policy(c, p) == 0, "set_policy again");
        }
    }
    key32(k, 500);
    TRY(mk_coord_authkey_add(c, k, "alice", NULL, 0, 1, 0, 0) == 0, "key alice");
    key32(k, 501);
    TRY(mk_coord_authkey_add(c, k, "alice", tg, 1, 1, 0, 0) == 0, "key srv");
    for (i = 0; i < 80; i++) {
        mk_register_t r;
        mk_registered_t out;
        mk_auth_t who;
        memset(&r, 0, sizeof r);
        key32(r.authkey, 500u + (unsigned)(i & 1));
        key32(pub, 1000u + (unsigned)i);
        memcpy(who.x_pub, pub, 32);
        memcpy(who.fp, pub, 32);
        who.fp[0] ^= 0xa5;
        who.ok = 1;
        r.name_n = 1;
        r.name[0] = 'n';
        r.nep = 1;
        r.ep[0].fam = 4;
        r.ep[0].port = 5;
        TRY(mk_coord_register(c, &who, &r, 1, &out, &code) == 0, "register");
        ids[i] = out.id;
    }
    OK(mk_coord_count(c) == 80, "count %u", mk_coord_count(c));
    mk_cursor_init(&cur);
    for (i = 0; i < 1000; i++) {
        n = mk_coord_netmap(c, ids[0], &cur, buf, sizeof buf);
        if (n <= 0) {
            OK(n == 0, "netmap %d", n);
            break;
        }
        TRY(mk_view_apply(v, buf, (size_t)n) == 0, "view_apply");
    }
    OK(mk_view_count(v) > 0 && ev == (int)mk_view_count(v), "view count %zu events %d", mk_view_count(v), ev);
    {
        rtc_addr e = { 4, 0, 9, { 1 } };
        TRY(mk_coord_set_eps(c, ids[1], &e, 1) == 0, "set_eps");
    }
    mk_coord_remove(c, ids[3]);
    for (i = 0; i < 100; i++) {
        n = mk_coord_netmap(c, ids[0], &cur, buf, sizeof buf);
        if (n <= 0)
            break;
        TRY(mk_view_apply(v, buf, (size_t)n) == 0, "view_apply delta");
    }
    OK(!mk_view_by_id(v, ids[3]), "removed peer stays");
    TRY(mk_coord_filter_msg(c, ids[1], fb, sizeof fb) > 0, "filter_msg");
    n = mk_coord_filter_msg(c, ids[1], fb, sizeof fb);
    if (n > 0) {
        mk_filter_msg_t fm;
        mk_filter_t* f = NULL;
        OK(mk_dec_filter(fb, (size_t)n, &fm) == 0, "dec_filter");
        TRY(mk_filter_decode(fm.blob, fm.blob_n, &f) == 0, "filter_decode");
        {
            uint8_t pk[40] = { 0x45, 0, 0, 28, 0, 0, 0, 0, 64, 17, 0, 0, 100, 64, 0, 2, 100, 64, 0, 3, 3, 232, 0, 53 };
            mk_filter_out(f, pk, 28, 10);
        }
        mk_filter_free(f);
    }
    mk_names_free(nm);
    mk_view_free(v);
    mk_coord_free(c);
    mk_policy_free(p);
}

static long ssl_fail_at, ssl_attempts, ssl_live, ssl_hit, ssl_armed;
static int at_step, hit_step;

static int ssl_boom(void)
{
    if (!ssl_armed || ++ssl_attempts != ssl_fail_at)
        return 0;
    ssl_hit = 1;
    hit_step = at_step;
    return 1;
}

static void* ssl_malloc(size_t n, const char* file, int line)
{
    void* p;
    (void)file;
    (void)line;
    if (ssl_boom())
        return NULL;
    p = malloc(n);
    ssl_live += p != NULL;
    return p;
}

static void ssl_free(void* p, const char* file, int line)
{
    (void)file;
    (void)line;
    ssl_live -= p != NULL;
    free(p);
}

static void* ssl_realloc(void* p, size_t n, const char* file, int line)
{
    if (!p)
        return ssl_malloc(n, file, line);
    if (!n) {
        ssl_free(p, file, line);
        return NULL;
    }
    return ssl_boom() ? NULL : realloc(p, n);
}

typedef struct {
    mk_identity_t c, s, fresh;
    mk_hs_t hi, hr;
    mk_session_t ci, sr;
    mk_auth_t a;
    uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN], sig[DYN_DSA_SIG], box[MK_BOX_OVERHEAD + 8], frame[24], out[8];
} crypto_t;

/* 0 when every step worked; else the number of the step that failed */
static int chain(crypto_t* t)
{
    static const uint8_t msg[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    at_step = 1;
    if (mk_identity_new(&t->fresh))
        return 1;
    at_step = 2;
    if (mk_noise_init_write1(&t->hi, &t->c, &t->s.pub, NULL, 0, t->m1))
        return 2;
    at_step = 3;
    if (mk_noise_resp_read1(&t->hr, &t->s, NULL, 0, t->m1, MK_HS1_LEN))
        return 3;
    at_step = 4;
    if (mk_noise_resp_write2(&t->hr, t->m2, &t->sr))
        return 4;
    at_step = 5;
    if (mk_noise_init_read2(&t->hi, t->m2, MK_HS2_LEN, &t->ci))
        return 5;
    at_step = 6;
    if (mk_session_seal(&t->ci, msg, 8, t->frame))
        return 6;
    at_step = 7;
    if (mk_session_open(&t->sr, t->frame, 24, t->out) || memcmp(t->out, msg, 8))
        return 7;
    at_step = 8;
    if (mk_auth_prove(&t->ci, MK_CTX_REGISTER, &t->c, t->sig))
        return 8;
    at_step = 9;
    if (mk_auth_check(&t->sr, MK_CTX_REGISTER, t->c.pub.dsa_pub, t->sig, &t->a))
        return 9;
    at_step = 10;
    if (mk_box_seal(&t->c, &t->s.pub, msg, 8, t->box))
        return 10;
    at_step = 11;
    if (mk_box_open(&t->s, &t->c.pub, t->box, sizeof t->box, t->out) || memcmp(t->out, msg, 8))
        return 11;
    at_step = 12;
    if (mk_box_seal(&t->fresh, &t->s.pub, msg, 8, t->box))
        return 12;
    at_step = 13;
    if (mk_box_open(&t->s, &t->fresh.pub, t->box, sizeof t->box, t->out))
        return 13;
    return 0;
}

/* signing is rejection sampling, so a fault matters only in the accepted round: every position, many times over */
static void sign_sweep(void)
{
    static uint8_t msg[32] = { 7 };
    static uint8_t seed[DYN_DSA_SEED], pub[DYN_DSA_PUB], sig[DYN_DSA_SIG];
    long total, n, signed_ok = 0;
    int rep;
    OK(!dyn_dsa_keypair(seed, pub), "keypair");
    ssl_armed = 1;
    ssl_fail_at = -1;
    ssl_attempts = 0;
    OK(!dyn_dsa_sign(seed, "ctx", msg, sizeof msg, sig), "sign");
    /* the sample may have been a lucky first round: reach well past it */
    total = ssl_attempts + 24;
    ssl_armed = 0;
    for (rep = 0; rep < 16 && fails < 20; rep++)
        for (n = 1; n <= total && fails < 20; n++) {
            int rc;
            msg[1]++;
            msg[2] = (uint8_t)rep;
            ssl_fail_at = fail_at = n;
            ssl_attempts = 0;
            ssl_armed = 1;
            rc = dyn_dsa_sign(seed, "ctx", msg, sizeof msg, sig);
            ssl_armed = 0;
            ERR_clear_error();
            if (!rc) {
                signed_ok++;
                OK(!dyn_dsa_verify(pub, "ctx", msg, sizeof msg, sig), "a signature reported as made does not verify");
            }
        }
    printf("test_meshk_oom: %ld allocation positions per signature, %ld faulted signatures still reported success\n", total, signed_ok);
}

static void crypto_scenario(void)
{
    static crypto_t t;
    long total, base, n, failed = 0;
    int step;
    uint8_t seed[DYN_KEM_SEED], pub[DYN_KEM_PUB];
    if (dyn_kem_keypair(seed, pub)) {
        EVP_KEM* k = EVP_KEM_fetch(NULL, "ML-KEM-768", NULL);
        OK(!k, "ML-KEM is there but the core cannot use it");
        EVP_KEM_free(k);
        printf("SKIP: allocation failure in the hybrid handshake needs ML-KEM-768\n");
        return;
    }
    fail_at = 0;
    OK(!mk_identity_new(&t.c) && !mk_identity_new(&t.s) && chain(&t) == 0, "crypto baseline");
    ssl_armed = 1;
    ssl_fail_at = -1;
    ssl_attempts = 0;
    OK(chain(&t) == 0, "crypto baseline");
    total = ssl_attempts;
    ssl_armed = 0;
    ERR_clear_error();
    base = ssl_live;
    for (n = 1; n <= total && fails < 20; n++) {
        memset(&t.sr, 0xab, sizeof t.sr);
        ssl_fail_at = fail_at = n;
        ssl_attempts = ssl_hit = 0;
        ssl_armed = 1;
        step = chain(&t);
        ssl_armed = 0;
        ERR_clear_error();
        if (step) {
            failed++;
            OK(ssl_hit && step == hit_step, "step %d failed, but the fault was in step %d: an error was swallowed", step, ssl_hit ? hit_step : 0);
            if (step == 1)
                OK(mk_key_zero(t.fresh.x_priv), "half an identity");
            if (step == 9)
                OK(!t.a.ok, "proof accepted by a failed check");
            OK(chain(&t) == 0, "no retry after failing step %d", step);
            ERR_clear_error();
        }
        OK(ssl_live - base < 4 && base - ssl_live < 4, "OpenSSL blocks drifted by %ld after step %d", ssl_live - base, step);
        base = ssl_live;
    }
    printf("test_meshk_oom: %ld OpenSSL allocation failures, %ld reported by a step\n", total, failed);
    sign_sweep();
}

int main(void)
{
    long total;
    if (!CRYPTO_set_mem_functions(ssl_malloc, ssl_realloc, ssl_free))
        return 1;
    scenario();
    total = attempts;
    OK(live == 0, "baseline leaves %ld blocks", live);
    for (fail_at = 1; fail_at <= total && fails < 20; fail_at++) {
        attempts = live = hit = 0;
        scenario();
        OK(live == 0, "%ld blocks leaked", live);
    }
    crypto_scenario();
    printf("test_meshk_oom: %ld injected failures, %d failed checks\n", total, fails);
    return fails != 0;
}
