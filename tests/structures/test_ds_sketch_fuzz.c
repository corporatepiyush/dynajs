#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/fuzz_ds_sketch.c"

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
    fk_init("test_ds_sketch_fuzz");
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf));
        if (n)
            LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("random op streams over BloomFilter, CountMinSketch, HyperLogLog and CuckooFilter");
    iters = fk_iters(1500);
    for (i = 0; i < iters; i++) {
        size_t n = 1 + fk_size(&r, 4096);
        fk_bytes(&r, buf, n);
        buf[0] = (uint8_t)(i & 3u) | (uint8_t)(buf[0] & 0xFCu);
        LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("mutated seeds");
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf)), k;
        for (k = 0; n && k < fk_iters(200); k++) {
            uint8_t m[4097];
            memcpy(m, buf, n);
            fk_mutate(&r, m + 1, n - 1, 1 + fk_below(&r, 8));
            LLVMFuzzerTestOneInput(m, n);
        }
    }
    printf("test_ds_sketch_fuzz: %lu random + %d seeds (+%lu mutants each)\n", iters, argc - 1, fk_iters(200));
    return fk_done("test_ds_sketch_fuzz");
}
