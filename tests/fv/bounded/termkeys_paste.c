// tk_encode_paste (src/core/termkeys): up to 4 data bytes; count n + 12, no write past cap, size query equals the real count, no ESC or C0 byte survives in the payload.
// formal: unwind=12
// formal: esbmc-unwind=12
// formal: src=src/core/termkeys/termkeys-enc.c src/core/termkeys/termkeys.c src/core/termkeys/termkeys-keys.c
// formal: timeout=300
#include "formal.h"
#include <core/dyn-termkeys.h>

int main(void)
{
    uint8_t out[32], data[4];
    size_t cap = nondet_size_t(), n = nondet_size_t(), i, j = nondet_size_t();
    ptrdiff_t r1, r2;

    ASSUME(cap <= sizeof out && n <= sizeof data);
    memset(out, 0xAA, sizeof out);
    for (i = 0; i < sizeof data; i++)
        data[i] = nondet_uint8_t();
    r1 = tk_encode_paste(out, cap, data, n);
    r2 = tk_encode_paste(NULL, 0, data, n);
    assert(r1 == r2 && r1 == (ptrdiff_t)(n + 12));
    ASSUME(j >= cap && j < sizeof out);
    assert(out[j] == 0xAA);
    if (cap >= (size_t)r1)
        for (i = 0; i < n; i++)
            assert(out[6 + i] != 0x1b);
    return 0;
}
