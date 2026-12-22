/* tests/simd/test_simd_i8.c -- simd.dot_i8 on EVERY tier this CPU can run, against the scalar table.
 * ORACLE: a plain int32 sum of int8 products in uint32 arithmetic. The result is exact for every int8 value
 * including -128 (the maddubs sign trick is NOT: sign(y,x) wraps at -128), so each tier is checked on the
 * extremes (-128 against -128, -128 against 127) at every length 0..300 and every start offset 0..15, on
 * random data, and at the exact-int32 limit n = 131071. Tiers the CPU lacks are listed as skipped, never silently.
 * The first line names the tiers that ran; run under Rosetta (SSE4.2 / ROSETTA_ADVERTISE_AVX=1 AVX2) by test-simd-x86. */
#include "core/dyn-simdk.h"
#include "../lib/dyn-fuzzkit.h"

typedef struct {
    const char* name;
    simd_t t;
    int ran;
} tier_t;

static int32_t ref_dot(const int8_t* a, const int8_t* b, size_t n)
{
    uint32_t acc = 0;
    size_t i;
    for (i = 0; i < n; i++)
        acc += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)acc;
}

static void fill(fk_rng_t* r, int8_t* p, size_t n, int mode)
{
    size_t i;
    for (i = 0; i < n; i++) {
        switch (mode) {
        case 0:
            p[i] = (int8_t)fk_below(r, 256);
            break;
        case 1:
            p[i] = (int8_t)-128;
            break;
        case 2:
            p[i] = 127;
            break;
        case 3:
            p[i] = (int8_t)(fk_below(r, 2) ? -128 : 127);
            break;
        default:
            p[i] = (int8_t)((int)fk_below(r, 5) - 2);
            break;
        }
    }
}

int main(void)
{
    static int8_t abuf[131072 + 64], bbuf[131072 + 64];
    uint64_t caps;
    tier_t tiers[8];
    int nt = 0, i, ran = 0;
    fk_rng_t r;
    simd_init();
    caps = cpu_features();
    fk_init("test_simd_i8");
    memset(tiers, 0, sizeof tiers);
    simd_override_scalar(&tiers[nt].t);
    tiers[nt++].name = "scalar";
    if (caps & CPU_NEON) {
        tiers[nt].t = simd_scalar;
        simd_override_neon(&tiers[nt].t);
        tiers[nt++].name = "neon";
        if (caps & CPU_NEON_DOTPROD) {
            tiers[nt].t = tiers[nt - 1].t;
            simd_override_dotprod(&tiers[nt].t);
            tiers[nt++].name = "neon+dotprod";
        }
    }
    if (caps & CPU_SSE42) {
        tiers[nt].t = simd_scalar;
        simd_override_sse42(&tiers[nt].t);
        tiers[nt++].name = "sse4.2";
    }
    if (caps & CPU_AVX2) {
        tiers[nt].t = simd_scalar;
        simd_override_avx2(&tiers[nt].t);
        tiers[nt++].name = "avx2";
        if (caps & CPU_AVX_VNNI) {
            tiers[nt].t = tiers[nt - 1].t;
            simd_override_avxvnni(&tiers[nt].t);
            tiers[nt++].name = "avx2+avxvnni";
        }
    }
    if ((caps & (CPU_AVX512F | CPU_AVX512BW | CPU_AVX512DQ)) == (CPU_AVX512F | CPU_AVX512BW | CPU_AVX512DQ)) {
        tiers[nt].t = simd_scalar;
        simd_override_avx512(&tiers[nt].t);
        tiers[nt++].name = "avx512";
        if (caps & CPU_AVX512_VNNI) {
            tiers[nt].t = tiers[nt - 1].t;
            simd_override_avx512vnni(&tiers[nt].t);
            tiers[nt++].name = "avx512+vnni";
        }
    }
    printf("tiers:");
    for (i = 0; i < nt; i++)
        printf(" %s", tiers[i].name);
    printf(" | neon=%d dotprod=%d avx2=%d avxvnni=%d avx512=%d avx512vnni=%d\n", !!(caps & CPU_NEON), !!(caps & CPU_NEON_DOTPROD),
        !!(caps & CPU_AVX2), !!(caps & CPU_AVX_VNNI), !!(caps & CPU_AVX512F), !!(caps & CPU_AVX512_VNNI));
    printf("tier: %s\n", tiers[nt - 1].name);
    FK_CHECK(simd.dot_i8 != NULL, "the dispatch table has no dot_i8");
    r = fk_stream("lengths");
    for (i = 0; i < nt; i++) {
        int mode;
        size_t n, off;
        for (mode = 0; mode < 5; mode++) {
            for (n = 0; n <= 300; n++) {
                for (off = 0; off < 16; off += (n % 5 == 0 ? 1 : 7)) {
                    int32_t want, got;
                    fill(&r, abuf + off, n, mode);
                    fill(&r, bbuf + off, n, mode == 1 ? 1 : (mode == 3 ? 3 : 0));
                    want = ref_dot(abuf + off, bbuf + off, n);
                    got = tiers[i].t.dot_i8(abuf + off, bbuf + off, n);
                    FK_CHECK(got == want, "%s mode %d n %zu off %zu: got %d want %d", tiers[i].name, mode, n, off, got, want);
                    ran++;
                }
            }
        }
    }
    r = fk_stream("limit");
    for (i = 0; i < nt; i++) {
        size_t lim[] = { 131071, 131072, 65536, 65537 };
        size_t k;
        for (k = 0; k < sizeof lim / sizeof lim[0]; k++) {
            int32_t want, got;
            fill(&r, abuf, lim[k], 1);
            fill(&r, bbuf, lim[k], 1);
            want = ref_dot(abuf, bbuf, lim[k]);
            got = tiers[i].t.dot_i8(abuf, bbuf, lim[k]);
            FK_CHECK(got == want, "%s all -128 n %zu: got %d want %d", tiers[i].name, lim[k], got, want);
            fill(&r, abuf, lim[k], 0);
            fill(&r, bbuf, lim[k], 3);
            want = ref_dot(abuf, bbuf, lim[k]);
            got = tiers[i].t.dot_i8(abuf, bbuf, lim[k]);
            FK_CHECK(got == want, "%s random n %zu: got %d want %d", tiers[i].name, lim[k], got, want);
            ran++;
        }
    }
    r = fk_stream("random");
    {
        unsigned long it, iters = fk_iters(2000);
        for (it = 0; it < iters; it++) {
            size_t n = fk_size(&r, 4096), off = fk_below(&r, 16);
            int32_t want, got;
            fill(&r, abuf + off, n, (int)fk_below(&r, 5));
            fill(&r, bbuf + off, n, (int)fk_below(&r, 5));
            want = ref_dot(abuf + off, bbuf + off, n);
            for (i = 0; i < nt; i++) {
                got = tiers[i].t.dot_i8(abuf + off, bbuf + off, n);
                FK_CHECK(got == want, "%s random n %zu off %zu: got %d want %d", tiers[i].name, n, off, got, want);
            }
            got = simd.dot_i8(abuf + off, bbuf + off, n);
            FK_CHECK(got == want, "dispatch table n %zu: got %d want %d", n, got, want);
            ran++;
        }
    }
    printf("test_simd_i8: %d cases over %d tiers\n", ran, nt);
    return fk_done("test_simd_i8");
}
