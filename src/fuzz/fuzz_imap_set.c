#include "../modules/imap/imap-set.h"
#include "../core/dyn-sat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_CAP_MAX 65536u
#define FZ_STR_MAX 4096u

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_imap_set oracle: %s\n", why);
    abort();
}

typedef struct {
    uint32_t lo, hi;
} fz_rng_t;

static int fz_num(const char* s, size_t n, size_t* i, uint32_t* out)
{
    uint64_t v = 0;
    size_t d = 0;
    if (*i >= n || s[*i] < '1' || s[*i] > '9')
        return 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9') {
        v = v * 10u + (uint64_t)(s[*i] - '0');
        (*i)++;
        if (++d > 10 || v > 4294967295u)
            return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static int fz_model(const char* s, size_t n, fz_rng_t* r, size_t cap, size_t* nr)
{
    size_t i = 0, k = 0;
    if (!n)
        return 0;
    for (;;) {
        uint32_t a, b;
        if (!fz_num(s, n, &i, &a))
            return 0;
        b = a;
        if (i < n && s[i] == ':') {
            i++;
            if (!fz_num(s, n, &i, &b))
                return 0;
        }
        if (k == cap)
            return 0;
        r[k].lo = a < b ? a : b;
        r[k].hi = a < b ? b : a;
        k++;
        if (i == n)
            break;
        if (s[i] != ',')
            return 0;
        i++;
    }
    *nr = k;
    return 1;
}

static size_t fz_gen(const uint8_t* p, size_t n, char* out)
{
    size_t i = 0, o = 0;
    while (i + 3 <= n && o + 32 < FZ_STR_MAX) {
        uint8_t e[2] = { p[i], p[i + 1] }, b = p[i + 2];
        unsigned long long v[2];
        int h;
        i += 3;
        for (h = 0; h < 2; h++) {
            uint8_t x = e[h];
            switch (x & 3) {
            case 0:
                v[h] = 1u + (x >> 2);
                break;
            case 1:
                v[h] = 4294967295ull - (unsigned long long)(x >> 2) * 1031u;
                break;
            case 2:
                v[h] = 1u + ((unsigned long long)x << 20);
                break;
            default:
                v[h] = 1u + (unsigned long long)(b >> 1) * 977u;
                break;
            }
        }
        if (o)
            out[o++] = ',';
        o = dyn_snp_adv(o, FZ_STR_MAX, snprintf(out + o, FZ_STR_MAX - o, (b & 1) ? "%llu:%llu" : "%llu", v[0], v[1]));
        if ((b & 0xe0) == 0xe0) {
            static const char junk[] = "0:,*$ \0x";
            out[(size_t)e[0] * 7u % o] = junk[(e[1] >> 3) & 7];
        }
    }
    return o;
}

static int fz_one(const char* s, size_t n, size_t cap, int capmode, uint8_t capb, uint32_t** pout, size_t* pcnt)
{
    static fz_rng_t rg[FZ_STR_MAX];
    size_t nr = 0, cnt = 7, i, k;
    uint64_t total = 0;
    static uint32_t dummy;
    uint32_t* out = &dummy;
    int valid, rc;
    *pout = NULL;
    *pcnt = 0;
    valid = fz_model(s, n, rg, FZ_STR_MAX, &nr);
    for (i = 0; valid && i < nr; i++)
        total += (uint64_t)rg[i].hi - rg[i].lo + 1u;
    switch (capmode) {
    case 0:
        break;
    case 1:
        cap = total < FZ_CAP_MAX ? (size_t)total : FZ_CAP_MAX;
        break;
    case 2:
        cap = total && total <= FZ_CAP_MAX ? (size_t)total - 1u : (size_t)capb * 256u;
        break;
    default:
        cap = total < FZ_CAP_MAX ? (size_t)total + 1u : FZ_CAP_MAX;
        break;
    }
    rc = imap_set_expand(s, n, &out, &cnt, cap);
    if (rc == -2)
        fz_die("out of memory under the harness budget");
    if (rc != 0 && (out != NULL || cnt != 0))
        fz_die("error left a partial result");
    if (!valid) {
        if (rc != -1)
            fz_die("accepted a set the RFC 9051 sequence-set model rejects");
        return rc;
    }
    if (total > cap) {
        if (rc != -3)
            fz_die("expanded past the cap");
        return rc;
    }
    if (rc != 0)
        fz_die("rejected a valid set within the cap");
    if (cnt != total)
        fz_die("count differs from the model");
    for (i = 0, k = 0; i < nr; i++) {
        uint32_t x = rg[i].lo;
        for (;;) {
            if (out[k] != x)
                fz_die("value or order differs from the model");
            k++;
            if (x == rg[i].hi)
                break;
            x++;
        }
    }
    *pout = out;
    *pcnt = cnt;
    return 0;
}

static void fz_multi(const char* s, size_t n, size_t cap)
{
    uint32_t *acc = NULL, *out;
    size_t na = 0, capn = 0, cnt, a = 0, b, i, prev;
    while (a <= n) {
        int rc;
        for (b = a; b < n && s[b] != ';'; b++)
            ;
        rc = fz_one(s + a, b - a, cap, 0, 0, &out, &cnt);
        if (rc)
            break;
        prev = na;
        rc = imap_u32_append(&acc, &na, &capn, out, cnt, cap);
        if (rc && na != prev)
            fz_die("a refused append changed the array");
        if (rc == 0 && (na != prev + cnt || na > cap))
            fz_die("accumulated a wrong count or past the cap");
        if (rc == -2)
            fz_die("append out of memory under the harness budget");
        if (rc == -3) {
            if (na + cnt <= cap)
                fz_die("append refused a total within the cap");
            free(out);
            break;
        }
        if (rc != 0 || capn < na || (na && !acc))
            fz_die("append returned an unknown code or a short buffer");
        for (i = 0; i < cnt; i++)
            if (acc[na - cnt + i] != out[i])
                fz_die("append copied values out of order");
        free(out);
        a = b + 1;
    }
    free(acc);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static char gen[FZ_STR_MAX];
    const char* s;
    size_t n, cnt;
    uint32_t* out;
    if (size < 2)
        return 0;
    if (data[0] & 0x80) {
        n = fz_gen(data + 2, size - 2, gen);
        s = gen;
    } else {
        s = (const char*)data + 2;
        n = size - 2 < FZ_STR_MAX ? size - 2 : FZ_STR_MAX;
    }
    if (data[0] & 0x40) {
        fz_multi(s, n, (data[0] & 1) ? (size_t)data[1] * 64u + 16u : data[1]);
        return 0;
    }
    if (fz_one(s, n, data[1], data[0] & 3, data[1], &out, &cnt) == 0)
        free(out);
    return 0;
}
