// dyn_bson_dec128_to_string (src/core/bson/bson-dec128.c): any 16 bytes into a 48-byte buffer; result length, terminator and no overflow.
// formal: unwind=64
// formal: esbmc-unwind=40
// formal: timeout=900
#include "formal.h"
#include <core/bson/bson-dec128.c>

int main(void)
{
    uint8_t v[16];
    char out[48];
    int i, rc;

    for (i = 0; i < 16; i++)
        v[i] = nondet_uint8_t();
    rc = dyn_bson_dec128_to_string(v, out, sizeof out);
    assert(rc >= 1 && rc <= 47);
    assert(out[rc] == '\0');
    return 0;
}
