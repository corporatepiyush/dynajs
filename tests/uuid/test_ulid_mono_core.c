/*
 * test_ulid_mono_core.c -- src/core/dyn-ulid.h, the monotonic ULID step behind dyna:uuid ULID(ms, {monotonic:true}).
 * Oracle: an independent model that keeps the 80-bit random part as 10 big-endian bytes and increments it bytewise;
 * random op streams (same ms, earlier ms clamped, later ms reseeded) must match it byte for byte, including rc.
 * Overflow: the ULID spec says generation fails when the random part would carry past all-ones within one
 * millisecond; the step must return -1, leave the state untouched, keep failing for that ms, and recover on a later ms.
 * First call: an unset state must take fresh entropy even at ms 0.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dyn-ulid.h"
#include "../lib/dyn-fuzzkit.h"

typedef struct {
    int set;
    uint64_t ms;
    uint8_t r[10];
} model_t;

static int model_next(model_t* m, uint64_t ms, const uint8_t rnd[10], uint8_t out[16])
{
    int i;
    if (m->set && ms < m->ms)
        ms = m->ms;
    if (m->set && ms == m->ms) {
        uint8_t r[10];
        memcpy(r, m->r, 10);
        for (i = 9; i >= 0; i--) {
            if (++r[i] != 0)
                break;
        }
        if (i < 0)
            return -1;
        memcpy(m->r, r, 10);
    } else {
        memcpy(m->r, rnd, 10);
    }
    m->set = 1;
    m->ms = ms;
    for (i = 0; i < 6; i++)
        out[i] = (uint8_t)(ms >> (40 - 8 * i));
    memcpy(out + 6, m->r, 10);
    return 0;
}

static void case_model(void)
{
    fk_rng_t r = fk_stream("model");
    unsigned long it, n = fk_iters(2000);
    for (it = 0; it < n; it++) {
        DynUlidMono st;
        model_t m;
        uint64_t ms = fk_next(&r) & 0xFFFFFFFFFFFFull;
        unsigned k, steps = 1 + fk_below(&r, 200);
        memset(&st, 0, sizeof st);
        memset(&m, 0, sizeof m);
        for (k = 0; k < steps; k++) {
            uint8_t rnd[10], a[16], b[16];
            int ra, rb;
            uint32_t op = fk_below(&r, 10);
            fk_bytes(&r, rnd, sizeof rnd);
            if (fk_chance(&r, 20))
                memset(rnd, 0xFF, 8 + fk_below(&r, 3));
            if (op == 0 && ms > 0)
                ms -= 1 + fk_below(&r, 5) % (ms < 5 ? ms : 5);
            else if (op == 1 && ms < 0xFFFFFFFFFFF0ull)
                ms += 1 + fk_below(&r, 3);
            memset(a, 0, sizeof a);
            memset(b, 0, sizeof b);
            ra = dyn_ulid_mono_next(&st, ms, rnd, a);
            rb = model_next(&m, ms, rnd, b);
            FK_CHECK(ra == rb, "iter %lu step %u: rc %d vs model %d", it, k, ra, rb);
            if (ra == 0 && rb == 0)
                FK_CHECK(memcmp(a, b, 16) == 0, "iter %lu step %u: bytes differ from the model", it, k);
        }
    }
}

static void case_overflow(void)
{
    fk_rng_t r = fk_stream("overflow");
    unsigned long it, n = fk_iters(300);
    for (it = 0; it < n; it++) {
        DynUlidMono st, saved;
        uint8_t rnd[10], out[16], prev[16];
        uint64_t ms = 1 + (fk_next(&r) & 0xFFFFFFFFFFull);
        unsigned left = fk_below(&r, 70), k;
        int rc;
        memset(&st, 0, sizeof st);
        memset(rnd, 0xFF, sizeof rnd);
        rnd[8] = (uint8_t)((0xFFFFu - left) >> 8);
        rnd[9] = (uint8_t)(0xFFFFu - left);
        rc = dyn_ulid_mono_next(&st, ms, rnd, prev);
        FK_CHECK(rc == 0, "iter %lu: seed step failed", it);
        for (k = 0; k < left; k++) {
            rc = dyn_ulid_mono_next(&st, ms, rnd, out);
            FK_CHECK(rc == 0, "iter %lu: step %u of %u failed early", it, k, left);
            FK_CHECK(memcmp(out, prev, 16) > 0, "iter %lu: step %u not ascending", it, k);
            memcpy(prev, out, 16);
        }
        FK_CHECK(st.hi == UINT64_MAX && st.lo == 0xFFFF, "iter %lu: state not at all-ones before overflow", it);
        saved = st;
        memset(out, 0xA5, sizeof out);
        rc = dyn_ulid_mono_next(&st, ms, rnd, out);
        FK_CHECK(rc == -1, "iter %lu: overflow returned %d, want -1", it, rc);
        FK_CHECK(memcmp(&saved, &st, sizeof st) == 0, "iter %lu: failed step changed the state", it);
        FK_CHECK(out[0] == 0xA5 && out[15] == 0xA5, "iter %lu: failed step wrote the output", it);
        rc = dyn_ulid_mono_next(&st, ms - 1, rnd, out);
        FK_CHECK(rc == -1, "iter %lu: an earlier ms clamps to the full ms and must fail too", it);
        fk_bytes(&r, rnd, sizeof rnd);
        rc = dyn_ulid_mono_next(&st, ms + 1, rnd, out);
        FK_CHECK(rc == 0 && memcmp(out + 6, rnd, 10) == 0, "iter %lu: the next ms must reseed from entropy", it);
    }
}

static void case_first_call(void)
{
    fk_rng_t r = fk_stream("first-call");
    unsigned long it, n = fk_iters(200);
    for (it = 0; it < n; it++) {
        DynUlidMono st;
        uint8_t rnd[10], out[16];
        int rc;
        memset(&st, 0, sizeof st);
        fk_bytes(&r, rnd, sizeof rnd);
        rc = dyn_ulid_mono_next(&st, 0, rnd, out);
        FK_CHECK(rc == 0 && memcmp(out + 6, rnd, 10) == 0, "iter %lu: first call at ms 0 must use the entropy", it);
    }
}

int main(void)
{
    fk_init("test_ulid_mono_core");
    if (fk_only("model"))
        case_model();
    if (fk_only("overflow"))
        case_overflow();
    if (fk_only("first-call"))
        case_first_call();
    return fk_done("test_ulid_mono_core");
}
