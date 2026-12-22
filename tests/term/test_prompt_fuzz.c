/*
 * test_prompt_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_prompt.c driven without libFuzzer under ASan/UBSan: random and mutated bytes pick one of four
 * passes (List op sequences against the flat model of tests/term/prompt-model.h, fuzzy score and alignment against the brute-force model, line parsers,
 * forced allocation failure and poll aborts with an unchanged-list check). An oracle failure or a leak aborts. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-prompt.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
int LLVMFuzzerInitialize(int* argc, char*** argv);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[2048];
    fk_init("test_prompt_fuzz");
    r = fk_stream("harness");
    n = fk_iters(60000);
    (void)LLVMFuzzerInitialize(NULL, NULL);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 2000 : 300);
        fk_bytes(&r, buf, len);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf, len, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_prompt_fuzz: %lu inputs\n", n);
    return fk_done("test_prompt_fuzz");
}
