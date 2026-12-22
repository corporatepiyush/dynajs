/*
 * test_markdown_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_markdown.c driven without libFuzzer under ASan/UBSan: block trees
 * rendered to Markdown and compared with an independent HTML model, and hostile bytes whose output must keep the tag, attribute
 * and URL-scheme invariants. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-markdown.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[4096];
    fk_init("test_markdown_fuzz");
    r = fk_stream("harness");
    n = fk_iters(30000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 300);
        fk_bytes(&r, buf, len);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf, len, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_markdown_fuzz: %lu inputs\n", n);
    return fk_done("test_markdown_fuzz");
}
