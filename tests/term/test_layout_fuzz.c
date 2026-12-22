/*
 * test_layout_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_layout.c driven without libFuzzer under ASan/UBSan: random and mutated bytes
 * build the node tree and the area (small and 2^30-1 sizes); every solve is compared with the independent model of tests/term/ly-model.h,
 * checked for containment, overlap, determinism and the short-scratch refusal. An oracle failure or a leak aborts. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-layout.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[4096];
    fk_init("test_layout_fuzz");
    r = fk_stream("harness");
    n = fk_iters(40000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 900);
        fk_bytes(&r, buf, len);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf, len, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_layout_fuzz: %lu inputs\n", n);
    return fk_done("test_layout_fuzz");
}
