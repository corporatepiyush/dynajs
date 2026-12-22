#include "sa.h"
#include <float.h>
#include <math.h>
#include "ds-typed.h"

static double model_modint(double x, double mod)
{
    double t;
    if (!isfinite(x))
        return 0;
    t = trunc(x);
    t = fmod(t, mod);
    if (t < 0)
        t += mod;
    return t;
}

static void model_put(dyn_elem_kind k, uint8_t* out, double x)
{
    switch (k) {
    case DYN_ELEM_I8:
    case DYN_ELEM_U8:
        out[0] = (uint8_t)model_modint(x, 256.0);
        break;
    case DYN_ELEM_U8C: {
        double f, r;
        if (isnan(x) || x <= 0)
            r = 0;
        else if (x >= 255)
            r = 255;
        else {
            f = floor(x);
            r = (x - f > 0.5) ? f + 1 : (x - f < 0.5) ? f : (fmod(f, 2.0) == 0 ? f : f + 1);
        }
        out[0] = (uint8_t)r;
        break;
    }
    case DYN_ELEM_I16:
    case DYN_ELEM_U16: {
        uint16_t v = (uint16_t)model_modint(x, 65536.0);
        memcpy(out, &v, 2);
        break;
    }
    case DYN_ELEM_I32:
    case DYN_ELEM_U32: {
        uint32_t v = (uint32_t)model_modint(x, 4294967296.0);
        memcpy(out, &v, 4);
        break;
    }
    case DYN_ELEM_F32: {
        float v;
        double a = fabs(x);
        if (isnan(x))
            v = NAN;
        else if (a >= 3.4028235677973366e38)
            v = x > 0 ? HUGE_VALF : -HUGE_VALF;
        else if (a > (double)FLT_MAX)
            v = x > 0 ? FLT_MAX : -FLT_MAX;
        else
            v = (float)x;
        memcpy(out, &v, 4);
        break;
    }
    case DYN_ELEM_I64:
    case DYN_ELEM_U64: {
        uint64_t v = 0;
        if (x >= 0 && x < 18446744073709551616.0)
            v = (uint64_t)x;
        memcpy(out, &v, 8);
        break;
    }
    case DYN_ELEM_F64:
    default:
        memcpy(out, &x, 8);
        break;
    }
}

static double edge[] = { 0.0, -0.0, 0.5, 1.5, 2.5, -0.5, -1.5, 254.5, 255.5, 253.5, 255.0, 256.0, -1.0, -129.0, 127.5,
    65535.0, 65536.0, -32769.0, 2147483647.0, 2147483648.0, -2147483649.0, 4294967295.0, 4294967296.0, 4294967297.5,
    9007199254740992.0, 9007199254740993.0, -9007199254740992.0, 1e19, 18446744073709549568.0, 18446744073709551616.0,
    1e300, -1e300, 3.4028234663852886e38, 3.4028235677973362e38, 3.4028235677973366e38, 3.402823567797337e38, 1.401298464324817e-45,
    7.006492321624085e-46, 1e-320, 4.9e-324 };

static void bulk(void)
{
    static const size_t ks[] = { 0, 1, 255, 256, 257 };
    double v[257];
    uint32_t u[257];
    uint8_t got[260 * 8], want[260 * 8];
    dyn_tview_t g = { got, 259, DYN_ELEM_F64 }, w = { want, 259, DYN_ELEM_F64 };
    size_t a, i;
    int k;
    for (i = 0; i < 257; i++) {
        v[i] = (double)(int64_t)(sa_rand() % 100000) - 50000.5;
        u[i] = (uint32_t)sa_rand();
    }
    for (k = DYN_ELEM_I8; k <= DYN_ELEM_U64; k++) {
        g.kind = w.kind = (dyn_elem_kind)k;
        for (a = 0; a < sizeof(ks) / sizeof(ks[0]); a++) {
            memset(got, 0xAA, sizeof(got));
            memset(want, 0xAA, sizeof(want));
            dyn_tview_put_f64s(&g, 2, v, ks[a]);
            for (i = 0; i < ks[a]; i++)
                dyn_tview_put(&w, 2 + i, v[i]);
            SA_OK(!memcmp(got, want, sizeof(got)), "put_f64s equals per-element put");
            memset(got, 0xAA, sizeof(got));
            memset(want, 0xAA, sizeof(want));
            dyn_tview_put_u32s(&g, 2, u, ks[a]);
            for (i = 0; i < ks[a]; i++)
                dyn_tview_put(&w, 2 + i, u[i]);
            SA_OK(!memcmp(got, want, sizeof(got)), "put_u32s equals per-element put");
        }
    }
}

int main(void)
{
    uint8_t got[8], want[8];
    dyn_tview_t t;
    long diffs = 0, cases = 0;
    int k;
    size_t i;
    double specials[3];
    specials[0] = NAN;
    specials[1] = INFINITY;
    specials[2] = -INFINITY;
    sa_hook();
    bulk();
    t.p = got;
    t.n = 1;
    for (k = DYN_ELEM_I8; k <= DYN_ELEM_U64; k++) {
        t.kind = (dyn_elem_kind)k;
        for (i = 0; i < sizeof(edge) / sizeof(edge[0]) * 2 + 3 + 200000; i++) {
            double x;
            if (i < sizeof(edge) / sizeof(edge[0]))
                x = edge[i];
            else if (i < sizeof(edge) / sizeof(edge[0]) * 2)
                x = -edge[i - sizeof(edge) / sizeof(edge[0])];
            else if (i < sizeof(edge) / sizeof(edge[0]) * 2 + 3)
                x = specials[i - sizeof(edge) / sizeof(edge[0]) * 2];
            else {
                uint64_t r = sa_rand();
                if (r & 1) {
                    memcpy(&x, &r, 8);
                } else
                    x = (double)(int64_t)(sa_rand() >> (sa_rand() % 64)) / (double)(1 + (sa_rand() % 4));
            }
            memset(got, 0xAA, 8);
            memset(want, 0xAA, 8);
            dyn_tview_put(&t, 0, x);
            model_put((dyn_elem_kind)k, want, x);
            cases++;
            if (memcmp(got, want, dyn_elem_size((dyn_elem_kind)k))) {
                int bothnan = 0;
                if (k == DYN_ELEM_F32) {
                    float a, b;
                    memcpy(&a, got, 4);
                    memcpy(&b, want, 4);
                    bothnan = isnan(a) && isnan(b);
                } else if (k == DYN_ELEM_F64)
                    bothnan = isnan(x);
                if (!bothnan) {
                    if (diffs < 10)
                        fprintf(stderr, "  kind %d x=%.17g\n", k, x);
                    diffs++;
                }
            }
            if (k != DYN_ELEM_I64 && k != DYN_ELEM_U64 && !isnan(x)) {
                double back = dyn_tview_get(&t, 0);
                double back2;
                dyn_tview_put(&t, 0, back);
                back2 = dyn_tview_get(&t, 0);
                SA_OK(back == back2, "get/put round trip is stable");
            }
        }
    }
    SA_OK(diffs == 0, "dyn_tview_put matches the JS conversion model");
    printf("  typed differential: %ld cases, %ld diffs\n", cases, diffs);
    {
        double v[5] = { 1, 2, NAN, 4, NAN };
        SA_OK(dyn_f64_find_nan(v, 5) == 2, "find_nan first");
        SA_OK(dyn_f64_find_nan(v, 2) == -1, "find_nan none");
        SA_OK(dyn_f64_find_nan(v, 0) == -1, "find_nan n=0");
    }
    {
        int8_t i8 = -1;
        int16_t i16 = -2;
        int32_t i32 = -3;
        t.p = (uint8_t*)&i8;
        t.kind = DYN_ELEM_I8;
        SA_OK(dyn_tview_get(&t, 0) == -1.0, "I8 get is signed");
        t.p = (uint8_t*)&i16;
        t.kind = DYN_ELEM_I16;
        SA_OK(dyn_tview_get(&t, 0) == -2.0, "I16 get is signed");
        t.p = (uint8_t*)&i32;
        t.kind = DYN_ELEM_I32;
        SA_OK(dyn_tview_get(&t, 0) == -3.0, "I32 get is signed");
    }
    return sa_finish("ds-standalone typed");
}
