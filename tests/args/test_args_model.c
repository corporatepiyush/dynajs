// covers: c:src/core/args/args-parse.c c:src/core/args/args-val.c c:src/core/args/args-spec.c c:src/core/args/args-text.c -- seeded random argv against the independent reference model (tests/args/args-model.h)
// Usage: test_args_model (DYN_FUZZ_SEED=<n> replays, DYN_FUZZ_ITERS=<k> scales the 20000 argv per run).
#include "../lib/dyn-fuzzkit.h"
#include "args-model.h"

int main(void)
{
    args_spec* sp = am_spec();
    unsigned long it, iters;
    fk_rng_t r;
    uint8_t buf[1024];
    static const char* const kinds[] = { "OK", "HELP", "VERSION", "ERR unknown-option", "ERR ambiguous-option", "ERR missing-value", "ERR unexpected-value", "ERR invalid-value", "ERR out-of-range", "ERR invalid-choice", "ERR repeated", "ERR missing-argument" };
    unsigned long seen[12] = { 0 };
    size_t k;
    fk_init("test_args_model");
    r = fk_stream("model");
    iters = fk_iters(20000);
    for (it = 0; it < iters; it++) {
        size_t n = am_gen(&r, buf, sizeof buf);
        int bad = am_check(sp, buf, n, 0);
        for (k = 0; k < 12; k++)
            if (!strcmp(am_last, kinds[k]))
                seen[k]++;
        if (bad) {
            FK_CHECK(0, "iteration %lu diverged from the model", it);
            break;
        }
    }
    args_spec_free(sp);
    printf("test_args_model: %lu argv checked\n", iters);
    for (k = 0; k < 12; k++) {
        printf("  %-24s %lu\n", kinds[k], seen[k]);
        if (iters >= 1000 && seen[k] == 0)
            FK_CHECK(0, "outcome %s never generated", kinds[k]);
    }
    return fk_done("test_args_model");
}
