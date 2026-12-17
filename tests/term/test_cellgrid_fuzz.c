/*
 * test_cellgrid_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_cellgrid.c driven without libFuzzer under ASan/UBSan: random and mutated bytes
 * choose the mode (frame replay self-check against vtparse+cg_vt and the naive renderer, raw escape-sequence soup into the terminal model,
 * random grid operations with cg_check) and every decision of the generators; an oracle failure or a leak aborts. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-cellgrid.h"

#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[4096];
    fk_init("test_cellgrid_fuzz");
    r = fk_stream("harness");
    n = fk_iters(3000);
    for (it = 0; it < n; it++) {
        size_t len = 4 + fk_below(&r, it % 50 == 0 ? 4000 : 600);
        buf[0] = (uint8_t)(it % 4);
        if (buf[0] == 2) {
            buf[1] = (uint8_t)fk_next(&r);
            buf[2] = (uint8_t)fk_next(&r);
            buf[3] = (uint8_t)fk_next(&r);
            fk_pick_bytes(&r, buf + 4, len - 4, "\x1b[]();:0123456789mHJKXbCDLMPST?hl \r\n\b\t\xe6\x97\xa5\xf0\x9f\x91\x8d\xe2\x80\x8d\xef\xb8\x8f\xcc\x81" "\xff\x80" "abcxyz8");
        } else
            fk_bytes(&r, buf + 1, len - 1);
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf + 1, len - 1, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_cellgrid_fuzz: %lu inputs\n", n);
    return fk_done("test_cellgrid_fuzz");
}
