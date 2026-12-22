#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/fuzz_ds_omap.c"

static uint8_t buf[4097];

static size_t load(const char* path, uint8_t* out, size_t cap)
{
    FILE* f = fopen(path, "rb");
    size_t n;
    if (!f)
        return 0;
    n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}

int main(int argc, char** argv)
{
    unsigned long i, iters;
    int a;
    fk_rng_t r;
    fk_init("test_ds_omap_fuzz");
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf));
        if (n)
            LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("random op streams over ds-omap at node order 4");
    iters = fk_iters(6000);
    for (i = 0; i < iters; i++) {
        size_t n = 1 + fk_size(&r, 4096);
        fk_bytes(&r, buf, n);
        buf[0] = (uint8_t)(buf[0] & 0x7F);
        LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("random records, raw and with a fixed header");
    for (i = 0; i < iters; i++) {
        size_t n = 1 + fk_size(&r, 512);
        fk_bytes(&r, buf, n);
        buf[0] = (uint8_t)(buf[0] | (fk_chance(&r, 80) ? 0xC0 : 0x80));
        LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("mutated seeds");
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf)), k;
        for (k = 0; n > 1 && k < fk_iters(300); k++) {
            uint8_t m[4097];
            memcpy(m, buf, n);
            fk_mutate(&r, m + 1, n - 1, 1 + fk_below(&r, 8));
            LLVMFuzzerTestOneInput(m, n);
        }
    }
    printf("test_ds_omap_fuzz: %lu op streams, %lu records, %d seeds (+%lu mutants each)\n", iters, iters, argc - 1, fk_iters(300));
    return fk_done("test_ds_omap_fuzz");
}
