// tk_encode_key with enc.kitty 1..31: symbolic event with alternates and text, no write past cap, size query equals the real count.
// formal: deep=1
// formal: unwind=14
// formal: esbmc-unwind=14
// formal: src=src/core/termkeys/termkeys-enc.c src/core/termkeys/termkeys.c src/core/termkeys/termkeys-keys.c
// formal: timeout=600
#include "formal.h"
#include <core/dyn-termkeys.h>

#define BUF 64

int main(void)
{
    uint8_t out[BUF], data[1];
    tk_event_t ev;
    tk_enc_t enc;
    size_t cap = nondet_size_t();
    ptrdiff_t r1, r2;

    memset(&ev, 0, sizeof ev);
    ev.kind = TK_KEY;
    ev.key = nondet_uint32_t();
    ev.mods = nondet_uint16_t();
    ev.action = nondet_uint8_t();
    ev.shifted = nondet_uint32_t();
    ev.base = nondet_uint32_t();
    ev.len = nondet_size_t();
    ASSUME(ev.len <= sizeof data);
    data[0] = nondet_uint8_t();
    ev.data = ev.len ? data : NULL;
    enc.kitty = nondet_uint();
    ASSUME(enc.kitty >= 1 && enc.kitty <= 31);
    enc.mok = 0;
    enc.app_cursor = nondet_int();
    enc.app_keypad = nondet_int();
    ASSUME(cap <= BUF);
    r1 = tk_encode_key(out, cap, &ev, &enc);
    r2 = tk_encode_key(NULL, 0, &ev, &enc);
    assert(r1 == r2);
    assert(r1 <= 80);
    return 0;
}
