/*
 * test_imgcells_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_imagecells.c driven without libFuzzer under ASan/UBSan: random and mutated bytes
 * pick the scenario (kitty transmission against the independent APC reader, kitty place/delete/animate/compose/query envelopes, placeholder
 * grids against the diacritic table, quantise + sixel against the DEC sixel interpreter and the median-cut error bound, raw indexed images,
 * cell renderers against the SGR/glyph reader, iTerm2 payloads) with size query, exact, short-cap and guard-byte checks on every encoder and
 * allocation failures injected into quantise, sixel and cells; an oracle failure or a leak aborts. Replay with DYN_FUZZ_SEED.
 */
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[4096];
    fk_init("test_imgcells_fuzz");
    r = fk_stream("harness");
    n = fk_iters(30000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 700);
        fk_bytes(&r, buf, len);
        buf[0] = (uint8_t)(it % 9);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf + 1, len - 1, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_imgcells_fuzz: %lu inputs\n", n);
    return fk_done("test_imgcells_fuzz");
}
