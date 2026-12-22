#include "../../tests/term/ly-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXN 8192
#define NODES 40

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

static void die(const char* m, const char* why)
{
    fprintf(stderr, "oracle: %s %s\n", m, why);
    abort();
}

static long drift;

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before, n, sc;
    bytes_t b;
    lym_src_t src;
    ly_node_t nd[NODES];
    ly_box_t out[NODES], again[NODES];
    lym_rect_t mb[NODES], mi[NODES];
    ly_rect_t area;
    char why[300];
    void* mem;
    int big, rc;
    if (size < 4)
        return 0;
    if (size > MAXN)
        size = MAXN;
    before = __sanitizer_get_current_allocated_bytes();
    big = data[0] & 1;
    b.p = data + 1;
    b.n = size - 1;
    b.pos = 0;
    src.below = below_bytes;
    src.ud = &b;
    n = lym_gen(&src, nd, NODES, big);
    area.x = (int32_t)lym_r(&src, 201) - 100;
    area.y = (int32_t)lym_r(&src, 201) - 100;
    area.w = big ? LY_SIZE_MAX - (int32_t)lym_r(&src, 1000) : (int32_t)lym_r(&src, 150);
    area.h = big ? LY_SIZE_MAX - (int32_t)lym_r(&src, 1000) : (int32_t)lym_r(&src, 70);
    sc = ly_scratch_size(n);
    mem = malloc(sc);
    if (!mem)
        die("malloc", "");
    memset(mem, 0xa5, sc);
    memset(out, 0xc3, sizeof out);
    rc = ly_solve(nd, n, area, out, mem, sc);
    if (rc)
        die("valid tree refused", "");
    lym_solve_model(nd, n, (lym_rect_t) { area.x, area.y, area.w, area.h }, mb, mi);
    if (!lym_same(out, mb, mi, n, why, sizeof why))
        die("differs from the model:", why);
    if (!lym_props(nd, n, out, why, sizeof why))
        die("property:", why);
    memset(mem, 0, sc);
    memset(again, 0x11, sizeof again);
    if (ly_solve(nd, n, area, again, mem, sc) || memcmp(again, out, n * sizeof *out))
        die("not deterministic", "");
    if (ly_solve(nd, n, area, again, mem, sc ? sc - 1 : 0) != LY_E_SIZE)
        die("short scratch accepted", "");
    free(mem);
    drift += (long)__sanitizer_get_current_allocated_bytes() - (long)before;
    if (drift > 4096)
        die("leak", "");
    return 0;
}
