// tk_encode_mouse, tk_encode_resize, tk_encode_focus (src/core/termkeys): symbolic fields; no write past cap, size query equals the real count.
// formal: tools=cbmc
// formal: unwind=14
// formal: esbmc-unwind=14
// formal: src=src/core/termkeys/termkeys-enc.c src/core/termkeys/termkeys.c src/core/termkeys/termkeys-keys.c
// formal: timeout=300
#include "formal.h"
#include <core/dyn-termkeys.h>

#define BUF 64

static void h_mouse(void)
{
    uint8_t out[BUF];
    tk_event_t ev;
    size_t cap = nondet_size_t();
    size_t j;
    ptrdiff_t r1, r2;

    memset(&ev, 0, sizeof ev);
    ev.kind = TK_MOUSE;
    ev.action = nondet_uint8_t();
    ev.button = nondet_uint8_t();
    ev.mods = nondet_uint16_t();
    ev.a = nondet_int32_t();
    ev.b = nondet_int32_t();
    ASSUME(cap <= BUF);
    memset(out, 0xAA, sizeof out);
    j = nondet_size_t();
    r1 = tk_encode_mouse(out, cap, &ev);
    ASSUME(j >= cap && j < BUF);
    assert(out[j] == 0xAA);
    r2 = tk_encode_mouse(NULL, 0, &ev);
    assert(r1 == r2);
    assert(r1 <= 32);
}

static void h_resize_focus(void)
{
    uint8_t out[BUF];
    size_t cap = nondet_size_t();
    size_t j;
    int rows = nondet_int(), cols = nondet_int(), xp = nondet_int(), yp = nondet_int();
    ptrdiff_t r1, r2;

    ASSUME(cap <= BUF);
    memset(out, 0xAA, sizeof out);
    j = nondet_size_t();
    r1 = tk_encode_resize(out, cap, rows, cols, xp, yp);
    r2 = tk_encode_resize(NULL, 0, rows, cols, xp, yp);
    ASSUME(j >= cap && j < BUF);
    assert(out[j] == 0xAA);
    assert(r1 == r2 && r1 <= 48);
    r1 = tk_encode_focus(out, cap, rows);
    r2 = tk_encode_focus(NULL, 0, rows);
    assert(r1 == r2 && r1 == 3);
}

int main(void)
{
    if (nondet_uint8_t() & 1)
        h_mouse();
    else
        h_resize_focus();
    return 0;
}
