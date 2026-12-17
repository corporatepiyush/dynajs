/*
 * test_imap_set.c -- imap_set_expand (src/modules/imap/imap-set.c): a server sequence-set / uid-set (RFC 9051
 * sequence-set without "*" or "$", as in COPYUID, APPENDUID, MODIFIED, VANISHED) expanded to a uint32 array.
 * Contract: ranges in either order expand ascending, in input order, duplicates kept; nz-number 1..4294967295
 * with no leading zero; total over cap is -3 (checked before allocating), malformed is -1, out of memory -2;
 * on any error *out is NULL and *cnt 0. imap_u32_append (VANISHED accumulation): total over cap -3, out of memory -2,
 * the array unchanged on either.
 * [vectors] hand edges: 0, max, max+1, cap edges, wrap at 4294967295, NUL, separators.
 * [oom] every allocation of both functions fails once (imap-set.c included with malloc/realloc renamed).
 * [fuzz] src/fuzz/fuzz_imap_set.c (an independent RFC 9051 grammar model) over seeds, mutations and generated sets.
 * Seeded: DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales.
 */
#include "../../src/modules/imap/imap-set.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static unsigned long ts_n, ts_fail_at;
static int ts_failed;

static void* ts_malloc(size_t n)
{
    if (ts_fail_at && ++ts_n == ts_fail_at) {
        ts_failed = 1;
        return NULL;
    }
    return malloc(n);
}

static void* ts_realloc(void* p, size_t n)
{
    if (ts_fail_at && ++ts_n == ts_fail_at) {
        ts_failed = 1;
        return NULL;
    }
    return realloc(p, n);
}

int ts_imap_set_expand(const char* s, size_t n, uint32_t** out, size_t* cnt, size_t cap);
int ts_imap_u32_append(uint32_t** v, size_t* n, size_t* capn, const uint32_t* add, size_t k, size_t cap);
#define malloc ts_malloc
#define realloc ts_realloc
#define imap_set_expand ts_imap_set_expand
#define imap_u32_append ts_imap_u32_append
#include "../../src/modules/imap/imap-set.c"
#undef malloc
#undef realloc
#undef imap_set_expand
#undef imap_u32_append

static void test_oom(void)
{
    static const uint32_t add[40] = { 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26 };
    unsigned long at;
    int seen = 0;
    fk_case = "oom";
    for (at = 1; at < 16; at++) {
        uint32_t dummy = 0, *out = &dummy;
        size_t cnt = 9;
        int rc;
        ts_n = 0;
        ts_failed = 0;
        ts_fail_at = at;
        rc = ts_imap_set_expand("9:7,1,4294967295", 16, &out, &cnt, 16);
        ts_fail_at = 0;
        if (!ts_failed) {
            FK_CHECK(rc == 0 && cnt == 5 && out && out[0] == 7 && out[3] == 1 && out[4] == 4294967295u, "expand after %lu allocations: rc %d", at - 1, rc);
            free(out);
            break;
        }
        seen++;
        FK_CHECK(rc == -2 && out == NULL && cnt == 0, "expand: allocation %lu failed: rc %d, want -2 and no result", at, rc);
    }
    FK_CHECK(seen == 2, "expand allocates twice (ranges, values): %d", seen);
    for (at = 1; at < 16; at++) {
        uint32_t* v = NULL;
        size_t n = 0, capn = 0, i;
        int rc1, rc2;
        ts_n = 0;
        ts_failed = 0;
        ts_fail_at = at;
        rc1 = ts_imap_u32_append(&v, &n, &capn, add, 3, 100);
        rc2 = rc1 ? -9 : ts_imap_u32_append(&v, &n, &capn, add, 20, 100);
        ts_fail_at = 0;
        if (!ts_failed) {
            FK_CHECK(rc1 == 0 && rc2 == 0 && n == 23 && capn >= 23 && capn <= 100, "append: rc %d/%d n %zu cap %zu", rc1, rc2, n, capn);
            for (i = 0; i < n && v; i++)
                FK_CHECK(v[i] == (i < 3 ? add[i] : add[i - 3]), "append [%zu] = %u", i, v[i]);
            free(v);
            break;
        }
        if (rc1)
            FK_CHECK(rc1 == -2 && v == NULL && n == 0 && capn == 0, "append 1 under OOM: rc %d n %zu", rc1, n);
        else
            FK_CHECK(rc2 == -2 && v && n == 3 && capn == 16 && v[2] == 9, "append 2 under OOM keeps the first: rc %d n %zu cap %zu", rc2, n, capn);
        free(v);
    }
    {
        uint32_t* v = NULL;
        size_t n = 0, capn = 0;
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 16, 16) == 0 && n == 16 && capn == 16, "cap edge 16 of 16");
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 1, 16) == -3 && n == 16, "cap edge 17 of 16 is -3, array unchanged");
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 0, 16) == 0 && n == 16, "empty append at the cap");
        free(v);
        v = NULL;
        n = capn = 0;
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 17, 16) == -3 && v == NULL && n == 0, "k over cap");
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 5, 20) == 0 && imap_u32_append(&v, &n, &capn, add, 15, 20) == 0 && n == 20 && capn == 20, "growth clamps at the cap: %zu", capn);
        FK_CHECK(imap_u32_append(&v, &n, &capn, add, 1, (size_t)-1) == 0 && n == 21, "SIZE_MAX cap");
        free(v);
    }
}

static void expect(const char* s, size_t n, size_t cap, int want, const uint32_t* v, size_t vn)
{
    uint32_t dummy = 0, *out = &dummy;
    size_t cnt = 99, i;
    int rc = imap_set_expand(s, n, &out, &cnt, cap);
    FK_CHECK(rc == want, "\"%.*s\" cap %zu: rc %d, want %d", (int)n, s, cap, rc, want);
    if (rc) {
        FK_CHECK(out == NULL && cnt == 0, "\"%.*s\": error left a result", (int)n, s);
        return;
    }
    FK_CHECK(cnt == vn, "\"%.*s\": %zu values, want %zu", (int)n, s, cnt, vn);
    for (i = 0; i < vn && i < cnt; i++)
        FK_CHECK(out[i] == v[i], "\"%.*s\"[%zu] = %u, want %u", (int)n, s, i, out[i], v[i]);
    free(out);
}

#define E(s, cap, want, ...)                                                       \
    do {                                                                           \
        static const uint32_t v_[] = { 0, __VA_ARGS__ };                           \
        expect(s, sizeof(s) - 1, cap, want, v_ + 1, sizeof v_ / sizeof v_[0] - 1); \
    } while (0)

static void test_vectors(void)
{
    uint32_t* out = NULL;
    size_t cnt = 0;
    fk_case = "vectors";
    E("1", 1, 0, 1);
    E("1", 0, -3, 0);
    E("1:16", 16, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16);
    E("1:17", 16, -3, 0);
    E("9:7", 3, 0, 7, 8, 9);
    E("3,1:2,3", 4, 0, 3, 1, 2, 3);
    E("4294967295", 1, 0, 4294967295u);
    E("4294967294:4294967295", 2, 0, 4294967294u, 4294967295u);
    E("4294967295:4294967294", 2, 0, 4294967294u, 4294967295u);
    E("1:4294967295", 1000000, -3, 0);
    E("4294967296", 1, -1, 0);
    E("0", 1, -1, 0);
    E("0:3", 9, -1, 0);
    E("01", 1, -1, 0);
    E("", 1, -1, 0);
    E("1,", 1, -1, 0);
    E(",1", 1, -1, 0);
    E("1::2", 9, -1, 0);
    E("1:", 9, -1, 0);
    E("*", 9, -1, 0);
    E("1:*", 9, -1, 0);
    E("$", 9, -1, 0);
    E("1 2", 9, -1, 0);
    E("12345678901", 9, -1, 0);
    E("1\0002", 9, -1, 0);
    E("1,,2", 9, -1, 0);
    FK_CHECK(imap_set_expand("5", 1, &out, &cnt, (size_t)-1) == 0 && cnt == 1 && out && out[0] == 5, "SIZE_MAX cap");
    free(out);
}

static void test_fuzz(void)
{
    static const struct {
        const char* s;
        size_t n;
    } seeds[] = { { "\x00\x10" "1:3,5,7:9", 11 }, { "\x01\x00" "4294967290:4294967295,1", 25 }, { "\x02\x00" "9:7,7", 7 },
        { "\x03\x00" "1:2,4294967295:4294967294", 27 }, { "\x40\x00" "1:3;5,9:7;2", 13 }, { "\x41\x01" "1:200;7;300:250", 17 }, { "\x81\x00\x05\x01\x01\x02\x03\x00\x04\x08\x01\x7d\x01\x01", 14 }, { "\x80\x00\x01\x83\xfe\xfe\xe1", 7 } };
    fk_rng_t r = fk_stream("fuzz");
    unsigned long it, iters = fk_iters(20000);
    uint8_t buf[256];
    fk_case = "fuzz";
    for (it = 0; it < iters; it++) {
        size_t si = fk_below(&r, sizeof seeds / sizeof seeds[0]), m = seeds[si].n;
        uint8_t* x;
        memcpy(buf, seeds[si].s, m);
        if (fk_chance(&r, 70))
            fk_mutate(&r, buf, m, 1 + fk_below(&r, 4));
        if (fk_chance(&r, 30) && m + 40 < sizeof buf) {
            size_t k = 1 + fk_below(&r, 40);
            fk_pick_bytes(&r, buf + m, k, "0123456789::,,9;");
            m += k;
        }
        if (fk_chance(&r, 20))
            buf[0] = (uint8_t)fk_next(&r);
        x = (uint8_t*)malloc(m);
        if (!x)
            continue;
        memcpy(x, buf, m);
        LLVMFuzzerTestOneInput(x, m);
        free(x);
    }
}

int main(void)
{
    alarm(120);
    fk_init("test_imap_set");
    if (fk_only("vectors"))
        test_vectors();
    if (fk_only("oom"))
        test_oom();
    if (fk_only("fuzz"))
        test_fuzz();
    return fk_done("test_imap_set");
}
