// dyn-sat.h: every result is exact up to DYN_SAT_MAX and DYN_SAT_MAX above it. Oracle: the division
// and subtraction forms of the same bound; inputs sit around 0, powers of two and the limit (fixed seed).
// dyn-errstr.h rides here: 8 threads read dyn_errstr for different errno values and each message must equal the single-threaded one.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-sat.h"
#include "dyn-errstr.h"
#include <pthread.h>

#define M DYN_SAT_MAX
#define HALF_BITS (sizeof(size_t) * 4)

static int fails;
static int errstr_bad;
static char errstr_ref[40][128];

static void* errstr_worker(void* arg)
{
    int t = (int)(intptr_t)arg, it;
    for (it = 0; it < 200000; it++) {
        int e = 1 + (t * 7 + it) % 34;
        if (strcmp(dyn_errstr(e), errstr_ref[e]) != 0) {
            errstr_bad++;
            break;
        }
    }
    return NULL;
}

#define EQ(got, want) check_eq((got), (want), #got, __LINE__)

static void check_eq(size_t got, size_t want, const char* expr, int line)
{
    if (got != want) {
        printf("FAIL line %d: %s = %zu, want %zu\n", line, expr, got, want);
        fails++;
    }
}

static size_t ref_mul(size_t a, size_t b)
{
    if (!a || !b)
        return 0;
    return a > M / b ? M : a * b;
}

static size_t ref_add(size_t a, size_t b)
{
    return a > M || b > M - a ? M : a + b;
}

static size_t ref_grow(size_t cap, size_t need, size_t first)
{
    size_t n = cap ? ref_mul(cap, 2) : !first ? 1 : first < M ? first : M;
    while (n < need && n < M)
        n = ref_mul(n, 2);
    return n;
}

static unsigned long long rng = 0x9e3779b97f4a7c15ULL;

static size_t pick(void)
{
    static const size_t edge[] = { 0, 1, 2, 3, 7, 4096, (size_t)1 << HALF_BITS, M / 3, M / 2, M, M + 1, SIZE_MAX };
    size_t v;

    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    switch (rng % 3) {
    case 0:
        v = edge[(rng >> 8) % (sizeof edge / sizeof *edge)];
        break;
    case 1:
        v = (size_t)1 << ((rng >> 8) % (sizeof(size_t) * 8));
        break;
    default:
        v = (size_t)(rng >> ((rng >> 8) % 60));
        break;
    }
    return v + (size_t)((rng >> 40) % 3) - 1;
}

int main(void)
{
    void* volatile p;
    long i;

    EQ(M, SIZE_MAX / 2);
    EQ(dyn_sat_mul(0, SIZE_MAX), 0);
    EQ(dyn_sat_mul(M, 1), M);
    EQ(dyn_sat_mul(M / 2, 2), M - 1);
    EQ(dyn_sat_mul(M / 2 + 1, 2), M);
    EQ(dyn_sat_mul(SIZE_MAX, SIZE_MAX), M);
    EQ(dyn_sat_mul((size_t)1 << HALF_BITS, (size_t)1 << HALF_BITS), M);
    EQ(dyn_sat_add(0, 0), 0);
    EQ(dyn_sat_add(M - 1, 1), M);
    EQ(dyn_sat_add(M - 2, 1), M - 1);
    EQ(dyn_sat_add(M, 1), M);
    EQ(dyn_sat_add(SIZE_MAX, 2), M);
    EQ(dyn_sat_mul3(3, 5, 7), 105);
    EQ(dyn_sat_mul3(SIZE_MAX, SIZE_MAX, 0), 0);
    EQ(dyn_sat_mul3((size_t)1 << HALF_BITS, (size_t)1 << HALF_BITS, 8), M);
    EQ(dyn_sat_mla(3, 5, 7), 22);
    EQ(dyn_sat_mla(M, 1, 1), M);
    EQ(dyn_sat_mla(SIZE_MAX, 3, 1), M);
    EQ(dyn_sat_grow(0, 0, 0), 1);
    if (fails)
        return 1;
    EQ(dyn_sat_grow(0, 0, 64), 64);
    EQ(dyn_sat_grow(0, 100, 64), 128);
    EQ(dyn_sat_grow(0, 64, 64), 64);
    EQ(dyn_sat_grow(0, 5, 0), 8);
    EQ(dyn_sat_grow(64, 0, 4096), 128);
    EQ(dyn_sat_grow(64, 128, 1), 128);
    EQ(dyn_sat_grow(64, 129, 1), 256);
    EQ(dyn_sat_grow(M / 2 + 1, 0, 1), M);
    EQ(dyn_sat_grow(1, SIZE_MAX, 1), M);
    EQ(dyn_sat_grow(0, M, 3), M);
    EQ(dyn_sat_grow(0, 0, SIZE_MAX), M);

    for (i = 0; i < 400000; i++) {
        size_t a = pick(), b = pick(), c = pick();
        EQ(dyn_sat_mul(a, b), ref_mul(a, b));
        EQ(dyn_sat_add(a, b), ref_add(a, b));
        EQ(dyn_sat_mul3(a, b, c), ref_mul(ref_mul(a, b), c));
        EQ(dyn_sat_mla(a, b, c), ref_add(ref_mul(a, b), c));
        EQ(dyn_sat_grow(a, b, c), ref_grow(a, b, c));
        if (fails > 5)
            break;
    }

    EQ(dyn_snp_adv(0, 0, 5), 0);
    EQ(dyn_snp_adv(0, 1, 5), 0);
    EQ(dyn_snp_adv(0, 8, 7), 7);
    EQ(dyn_snp_adv(0, 8, 8), 7);
    EQ(dyn_snp_adv(3, 8, 4), 7);
    EQ(dyn_snp_adv(3, 8, 5), 7);
    EQ(dyn_snp_adv(7, 8, 1), 7);
    EQ(dyn_snp_adv(9, 8, 1), 7);
    EQ(dyn_snp_adv(3, 8, -1), 3);
    EQ(dyn_snp_adv(20, 8, -1), 7);
    EQ(dyn_snp_adv(2, 8, 0), 2);
    EQ(dyn_snp_adv(SIZE_MAX, 8, 1), 7);
    EQ(dyn_snp_adv(0, SIZE_MAX, 5), 5);
    {
        char buf[16 + 8];
        size_t o, cap, k;
        for (cap = 1; cap <= 16; cap++)
            for (k = 0; k < 6; k++) {
                memset(buf, 0x7e, sizeof buf);
                o = 0;
                for (size_t it = 0; it < k + 3; it++)
                    o = dyn_snp_adv(o, cap, snprintf(buf + o, cap - o, "%s%zu", it ? "," : "", it * 1000 + k));
                EQ(o < cap, 1);
                EQ(strlen(buf) == o, 1);
                for (size_t z = cap; z < sizeof buf; z++)
                    EQ((unsigned char)buf[z], 0x7e);
            }
    }

    {
        pthread_t th[8];
        int k;
        for (k = 1; k <= 34; k++)
            snprintf(errstr_ref[k], sizeof errstr_ref[k], "%s", dyn_errstr(k));
        EQ(dyn_errstr(2) != NULL && dyn_errstr(2)[0] != 0, 1);
        EQ(dyn_errstr(100000) != NULL && dyn_errstr(100000)[0] != 0, 1);
        errno = EACCES;
        (void)dyn_errstr(100000);
        (void)dyn_errstr(EINVAL);
        EQ(errno, EACCES);
        for (k = 0; k < 8; k++)
            pthread_create(&th[k], NULL, errstr_worker, (void*)(intptr_t)k);
        for (k = 0; k < 8; k++)
            pthread_join(th[k], NULL);
        EQ(errstr_bad, 0);
    }

    p = malloc(dyn_sat_mul(SIZE_MAX, 2));
    EQ(p != NULL, 0);
    free(p);
    p = calloc(1, dyn_sat_add(SIZE_MAX, SIZE_MAX));
    EQ(p != NULL, 0);
    free(p);

    printf("%s\n", fails ? "FAIL" : "ok dyn-sat");
    return fails != 0;
}
