/*
 * test_termmd_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_termmd.c driven without libFuzzer under ASan/UBSan: documents generated
 * with an independent reference renderer (wrapping, quote bars, markers, tables, URL policy), and raw or token-built bytes whose output
 * may hold only SGR and allowlisted OSC 8, closed on each line. Replay with DYN_FUZZ_SEED.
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
    fk_init("test_termmd_fuzz");
    r = fk_stream("harness");
    n = fk_iters(30000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 300);
        fk_bytes(&r, buf, len);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf, len, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_termmd_fuzz: %lu inputs\n", n);
    return fk_done("test_termmd_fuzz");
}
