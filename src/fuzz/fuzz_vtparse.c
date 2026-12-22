#include "../../tests/term/vtp-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXN 16384

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static const lim_t LIMS[4] = { { 0, 0, 0, 0 }, { 0, 16, 16, 16 }, { 0, 16, 40, 24 }, { 0, 64, 17, 33 } };

static void same(const char* what, const char* a, const char* b)
{
    if (strcmp(a, b)) {
        fprintf(stderr, "oracle: %s\n  got : %.300s\n  want: %.300s\n", what, a, b);
        abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    lim_t l;
    fk_rng_t r;
    col_t m, a, b, c, d;
    const uint8_t* s;
    size_t n, before, k;
    vtp_t* p;
    if (size < 3)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    l = LIMS[(data[0] >> 1) & 3];
    l.c1 = data[0] & 1;
    r.s = ((uint64_t)data[1] << 8 | data[2]) * 0x9e3779b97f4a7c15ull + 1;
    s = data + 3;
    n = size - 3 > MAXN ? MAXN : size - 3;
    memset(&m, 0, sizeof m);
    model_run(s, n, l.c1, l.mo ? l.mo : VTP_OSC_DEFAULT, l.ma ? l.ma : VTP_APC_DEFAULT, l.md ? l.md : VTP_DCS_DEFAULT, &m);
    same("one-shot differs from the byte model", parse_chunks(s, n, l, 0, NULL, &a), m.b ? m.b : "");
    if (a.inv_fail)
        die("event invariant broken");
    k = 1 + (data[1] % 31);
    same("fixed chunks differ from one-shot", parse_chunks(s, n, l, k, NULL, &b), a.b ? a.b : "");
    same("random chunks differ from one-shot", parse_chunks(s, n, l, 0, &r, &c), a.b ? a.b : "");
    same("byte-wise feeding differs from one-shot", parse_chunks(s, n, l, 1, NULL, &d), a.b ? a.b : "");
    col_free(&b);
    col_free(&c);
    col_free(&d);
    memset(&b, 0, sizeof b);
    memset(&c, 0, sizeof c);
    p = mk(l);
    if (!p)
        die("vtp_new");
    (void)vtp_feed(p, s, n, on_event, &b);
    vtp_finish(p, on_event, &b);
    flush(&b);
    (void)vtp_feed(p, s, n, on_event, &c);
    vtp_finish(p, on_event, &c);
    flush(&c);
    vtp_free(p);
    same("a parser reused after finish differs from a fresh one", b.b ? b.b : "", a.b ? a.b : "");
    same("second pass of a reused parser differs", c.b ? c.b : "", a.b ? a.b : "");
    col_free(&a);
    col_free(&b);
    col_free(&c);
    col_free(&m);
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("parser leaked");
    return 0;
}
