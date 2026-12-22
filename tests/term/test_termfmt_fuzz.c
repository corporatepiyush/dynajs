/*
 * test_termfmt_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_termfmt.c driven without libFuzzer under ASan/UBSan: random and mutated bytes
 * build tables (checked against an independent width/fit model and content preservation), hostile cell bytes (no control code point may
 * reach the output), tf_fit against a one-column-at-a-time model and progress/status sequences against a line model. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-termfmt.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[4096];
    fk_init("test_termfmt_fuzz");
    r = fk_stream("harness");
    n = fk_iters(40000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 400);
        fk_bytes(&r, buf, len);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf, len, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_termfmt_fuzz: %lu inputs\n", n);
    return fk_done("test_termfmt_fuzz");
}
