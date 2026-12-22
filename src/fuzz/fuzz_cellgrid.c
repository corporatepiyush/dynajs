#include "../../tests/term/cg-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXN 8192

typedef struct {
    const uint8_t* p;
    size_t n, pos;
} bytes_t;

static uint32_t below_bytes(void* ud, uint32_t n)
{
    bytes_t* b = (bytes_t*)ud;
    uint32_t v = 0;
    if (b->pos < b->n)
        v = b->p[b->pos++];
    if (n > 256 && b->pos < b->n)
        v = v << 8 | b->p[b->pos++];
    if (n > 65536 && b->pos < b->n)
        v = v << 8 | b->p[b->pos++];
    return n ? v % n : 0;
}

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static void raw_vt(const uint8_t* s, size_t n, unsigned flags)
{
    cg_vt_t* v = NULL;
    size_t pos = 0, k;
    int w = 1 + s[0] % 40, h = 1 + s[1] % 12;
    if (cg_vt_new(&v, NULL, w, h, flags))
        die("vt new");
    s += 2;
    n -= 2;
    k = 1 + (n ? s[0] % 29 : 0);
    while (pos < n) {
        size_t m = n - pos < k ? n - pos : k;
        if (cg_vt_feed(v, s + pos, m))
            die("vt feed failed");
        if (cg_check(cg_vt_grid(v)))
            die("terminal model grid invalid");
        pos += m;
    }
    cg_vt_free(v);
}

static void grid_ops(bytes_t* b)
{
    cgm_src_t src;
    cg_grid_t* g = NULL;
    int w = 1 + (int)below_bytes(b, 40), h = 1 + (int)below_bytes(b, 12), i, nops = 1 + (int)below_bytes(b, 30);
    src.below = below_bytes;
    src.ud = b;
    if (cg_grid_new(&g, NULL, w, h))
        die("grid new");
    for (i = 0; i < nops; i++) {
        cgm_mutate(&src, g, 0);
        if (cg_check(g))
            die("grid invalid after an operation");
    }
    {
        cg_grid_t* c = NULL;
        if (cg_grid_copy(&c, g))
            die("copy");
        if (!cg_equal(g, c, NULL))
            die("copy differs");
        if (cg_grid_resize(c, 1 + (int)below_bytes(b, 50), 1 + (int)below_bytes(b, 20)) || cg_check(c))
            die("resize broke the grid");
        cg_grid_free(c);
    }
    cg_grid_free(g);
}

static long drift;

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    char why[300];
    bytes_t b;
    cgm_src_t src;
    if (size < 4)
        return 0;
    if (size > MAXN)
        size = MAXN;
    before = __sanitizer_get_current_allocated_bytes();
    b.p = data + 1;
    b.n = size - 1;
    b.pos = 0;
    src.below = below_bytes;
    src.ud = &b;
    switch (data[0] % 4) {
    case 0:
    case 1:
        if (cgm_replay(&src, why, sizeof why)) {
            fprintf(stderr, "oracle: replay: %s\n", why);
            abort();
        }
        break;
    case 2:
        raw_vt(data + 1, size - 1, (data[1] & 1) ? CG_VT_LEGACY : 0);
        break;
    default:
        grid_ops(&b);
        break;
    }
    drift += (long)__sanitizer_get_current_allocated_bytes() - (long)before;
    if (drift > 4096)
        die("leak");
    return 0;
}
