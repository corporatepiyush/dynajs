/*
 * bench_meshk.c -- dyna:mesh core size sweep: coordinator registration, full netmap sync of one observer,
 * delta cost per change, bytes per node, peak RSS, plateau over repeated create/free, ACL filter and wire throughput.
 * Usage: bench_meshk [maxN]   (default 1048576)
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#include "../../src/core/dyn-meshk.h"

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static double inuse_mb(void)
{
#ifdef __APPLE__
    malloc_statistics_t st;
    malloc_zone_statistics(NULL, &st);
    return (double)st.size_in_use / 1048576.0;
#else
    return 0;
#endif
}

static double rss_mb(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (double)u.ru_maxrss / 1048576.0;
#else
    return (double)u.ru_maxrss / 1024.0;
#endif
}

static uint32_t ID_AT(mk_coord_t* c, uint32_t i)
{
    uint8_t pub[32];
    memset(pub, 0, 32);
    pub[0] = (uint8_t)(i + 1);
    pub[1] = (uint8_t)((i + 1) >> 8);
    pub[2] = (uint8_t)((i + 1) >> 16);
    pub[3] = (uint8_t)((i + 1) >> 24);
    pub[4] = 0x5a;
    return mk_coord_find_pub(c, pub);
}

static void pubn(uint8_t p[32], uint32_t n)
{
    memset(p, 0, 32);
    p[0] = (uint8_t)n;
    p[1] = (uint8_t)(n >> 8);
    p[2] = (uint8_t)(n >> 16);
    p[3] = (uint8_t)(n >> 24);
    p[4] = 0x5a;
}

static mk_coord_t* fill(uint32_t n, double* secs)
{
    mk_coord_cfg_t cfg;
    mk_coord_t* c;
    uint8_t key[32];
    uint32_t i;
    double t0 = now();
    memset(&cfg, 0, sizeof cfg);
    cfg.domain = "mesh";
    c = mk_coord_new(&cfg);
    memset(key, 7, 32);
    mk_coord_authkey_add(c, key, "alice", NULL, 0, 1, 0, 0);
    for (i = 0; i < n; i++) {
        mk_register_t r;
        mk_registered_t o;
        mk_auth_t who;
        uint8_t pub[32];
        int code;
        pubn(pub, i + 1);
        memset(&r, 0, sizeof r);
        memcpy(r.authkey, key, 32);
        r.name_n = (uint8_t)snprintf(r.name, sizeof r.name, "n%u", i);
        memcpy(who.x_pub, pub, 32);
        memcpy(who.fp, pub, 32);
        who.ok = 1;
        if (mk_coord_register(c, &who, &r, 1, &o, &code)) {
            fprintf(stderr, "register %u failed code %d\n", i, code);
            exit(1);
        }
    }
    *secs = now() - t0;
    return c;
}

static double cpu_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3;
}

#define TIMED(label, bytes, expr)                                                                   \
    do {                                                                                            \
        double t0 = cpu_us();                                                                       \
        int i_;                                                                                     \
        for (i_ = 0; i_ < 300; i_++)                                                                \
            bad |= (expr) != 0;                                                                     \
        printf("%-44s %8.1f us CPU %8zu B\n", label, (cpu_us() - t0) / 300, (size_t)(bytes));       \
    } while (0)

static int handshake(const mk_identity_t* cl, const mk_identity_t* srv)
{
    static uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN];
    mk_hs_t hi, hr;
    mk_session_t a, b;
    return mk_noise_init_write1(&hi, cl, &srv->pub, NULL, 0, m1) || mk_noise_resp_read1(&hr, srv, NULL, 0, m1, MK_HS1_LEN)
        || mk_noise_resp_write2(&hr, m2, &b) || mk_noise_init_read2(&hi, m2, MK_HS2_LEN, &a);
}

/* CPU and wire bytes of each control plane operation; a rotate is a nested handshake plus one signed message */
static void bench_crypto(void)
{
    static mk_identity_t cl, srv;
    static uint8_t pt[200], box[200 + MK_BOX_OVERHEAD], out[200], sig[DYN_DSA_SIG], ct[DYN_KEM_CT], ss[DYN_KEM_SS];
    mk_session_t s;
    mk_auth_t a;
    int bad = 0;
    if (mk_identity_new(&cl) || mk_identity_new(&srv)) {
        printf("SKIP: the control plane benchmark needs ML-KEM-768\n");
        return;
    }
    memset(&s, 0, sizeof s);
    s.live = s.confirmed = 1;
    TIMED("handshake, both ends", MK_HS1_LEN + MK_HS2_LEN, handshake(&cl, &srv));
    TIMED("ML-KEM-768 encapsulate", DYN_KEM_CT, dyn_kem_encap(srv.pub.kem_pub, ct, ss));
    TIMED("ML-KEM-768 decapsulate from seed", 0, dyn_kem_decap(srv.kem_seed, ct, ss));
    TIMED("identity proof, make (ML-DSA-65 sign+verify)", DYN_DSA_SIG, mk_auth_prove(&s, MK_CTX_REGISTER, &cl, sig));
    TIMED("identity proof, check", 0, mk_auth_check(&s, MK_CTX_REGISTER, cl.pub.dsa_pub, sig, &a));
    TIMED("box seal, 200 byte signal", sizeof box, mk_box_seal(&cl, &srv.pub, pt, sizeof pt, box));
    TIMED("box open", 0, mk_box_open(&srv, &cl.pub, box, sizeof box, out));
    printf("rotate = handshake + proof make + proof check, %zu B on the wire; netmap peer +32 B; keys on demand %zu B\n",
        (size_t)(MK_HS1_LEN + MK_HS2_LEN + MK_ROT_PROOF_LEN), (size_t)(DYN_KEM_PUB + DYN_DSA_PUB));
    if (bad)
        printf("FAIL: a control plane operation failed\n");
}

int main(int argc, char** argv)
{
    uint32_t maxn = argc > 1 ? (uint32_t)atoi(argv[1]) : 1048576, n;
    static const uint32_t SZ[] = { 64, 512, 4096, 16384, 262144, 1048576 };
    size_t k;
    bench_crypto();
    printf("%8s %10s %10s %9s %10s %10s %10s %9s\n", "N", "reg_us/n", "full_ms", "full_B/n", "delta_us", "rss_MB", "B/node", "chunks");
    for (k = 0; k < sizeof SZ / sizeof SZ[0]; k++) {
        double rs, t0, full_ms, delta_us, before = rss_mb();
        mk_coord_t* c;
        mk_cursor_t cur;
        uint8_t buf[65000];
        size_t bytes = 0, chunks = 0;
        int m;
        unsigned j, reps = 200;
        n = SZ[k];
        if (n > maxn)
            break;
        c = fill(n, &rs);
        mk_cursor_init(&cur);
        t0 = now();
        while ((m = mk_coord_netmap(c, ID_AT(c, 0), &cur, buf, sizeof buf)) > 0) {
            bytes += (size_t)m;
            chunks++;
        }
        full_ms = (now() - t0) * 1e3;
        t0 = now();
        for (j = 0; j < reps; j++) {
            rtc_addr ep;
            memset(&ep, 0, sizeof ep);
            ep.fam = 4;
            ep.port = (uint16_t)(1000 + j);
            mk_coord_set_eps(c, ID_AT(c, 1 + j % (n > 1 ? n - 1 : 1)), &ep, 1);
            while ((m = mk_coord_netmap(c, ID_AT(c, 0), &cur, buf, sizeof buf)) > 0)
                ;
        }
        delta_us = (now() - t0) * 1e6 / reps;
        printf("%8u %10.2f %10.2f %9.1f %10.2f %10.1f %10.1f %9zu\n", n, rs * 1e6 / n, full_ms, (double)bytes / n, delta_us, rss_mb(), (rss_mb() - before) * 1048576.0 / n, chunks);
        mk_coord_free(c);
    }
    {
        double rs, r0, r1 = 0;
        int i;
        for (i = 0; i < 8; i++) {
            mk_coord_t* c = fill(maxn < 65536 ? maxn : 65536, &rs);
            mk_coord_free(c);
            if (i == 1)
                r0 = rss_mb();
            r1 = rss_mb();
            if (i >= 1)
                printf("plateau run %d: peak rss %.1f MB (run 1: %.1f), heap in use after free %.3f MB\n", i, r1, r0, inuse_mb());
        }
    }
    return 0;
}
