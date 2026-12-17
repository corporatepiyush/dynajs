/*
 * test_unicode_fuzz.c -- the libFuzzer harness src/fuzz/fuzz_unicode_width.c driven without libFuzzer: seeded and mutated inputs
 * (random bytes, valid UTF-8 of every cluster class, mutations of the generated seeds) go through its oracle (the pairwise UAX #29
 * model and the width policy of src/fuzz/uw_model.h) under ASan/UBSan; an oracle failure aborts the test. Replay with DYN_FUZZ_SEED.
 */
#include "dyn-unicode-width.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static const uint32_t POOL[] = {
    'a', 'b', ' ', '\t', '\n', '\r', 0x7F, 0xE9, 0x301, 0x308, 0x200D, 0x200C, 0xFE0F, 0xFE0E, 0x20E3, '#', '1', 0x1F1E6, 0x1F1E7, 0x1F600, 0x1F468, 0x1F469,
    0x1F3FB, 0x2764, 0x261D, 0x231A, 0x1100, 0x1161, 0x11A8, 0xAC00, 0xAC01, 0x4E2D, 0xFF21, 0x600, 0x915, 0x94D, 0x937, 0x9BE, 0x903, 0xE33, 0xE0067, 0xE007F, 0x1F3F4,
    0xA1, 0xFFFD, 0xAD, 0x2028, 0x3000, 0xA0, 0x2003,
};

static size_t enc(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | c >> 6);
        o[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | c >> 12);
        o[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | c >> 18);
    o[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

int main(void)
{
    fk_rng_t r;
    unsigned long it, n;
    static uint8_t buf[8192];
    fk_init("test_unicode_fuzz");
    r = fk_stream("harness");
    n = fk_iters(40000);
    for (it = 0; it < n; it++) {
        size_t len = 4, i, cps = fk_below(&r, 60);
        for (i = 0; i < 4; i++)
            buf[i] = (uint8_t)fk_next(&r);
        buf[0] = (uint8_t)(buf[0] & (it % 97 == 0 ? 0xFF : 0x7F));
        switch (fk_below(&r, 3)) {
        case 0:
            for (i = 0; i < cps; i++)
                len += enc(POOL[fk_below(&r, sizeof POOL / sizeof POOL[0])], buf + len);
            break;
        case 1:
            for (i = 0; i < cps; i++) {
                uint32_t c = fk_below(&r, 0x110000);
                len += enc(c >= 0xD800 && c <= 0xDFFF ? 0xFFFD : c, buf + len);
            }
            break;
        default:
            for (i = 0; i < cps * 2; i++)
                buf[len++] = (uint8_t)fk_next(&r);
            break;
        }
        if (fk_chance(&r, 30))
            fk_mutate(&r, buf + 4, len - 4, 1 + fk_below(&r, 4));
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("test_unicode_fuzz: %lu inputs\n", n);
    return fk_done("test_unicode_fuzz");
}
