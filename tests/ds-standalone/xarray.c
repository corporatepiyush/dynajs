#include "sa.h"
#include "ds-xarray.h"

static void xa_release(void* elem, void* ud)
{
    (void)ud;
    sa_release(NULL, (const dyn_cell_t*)elem);
}

static void xa_copy(void* dst, const void* src, void* ud)
{
    (void)ud;
    sa_dup(NULL, (const dyn_cell_t*)src, (dyn_cell_t*)dst);
}

static int xa_eq(void* ud, const void* a, const void* b)
{
    (void)ud;
    return ((const dyn_cell_t*)a)->w[0] == ((const dyn_cell_t*)b)->w[0];
}

static const dyn_ds_ops xa_ops = { sizeof(dyn_cell_t), NULL, NULL, NULL, xa_release, xa_copy, NULL };

static uint64_t visit_sum;
static void visit(void* ud, uint64_t index, const void* val)
{
    (void)ud;
    visit_sum += index + ((const dyn_cell_t*)val)->w[0];
}

static int oom_xa(void)
{
    dyn_xarray_t *x, *y = NULL;
    uint64_t ix[64];
    dyn_cell_t v[64];
    double* found = NULL;
    uint32_t i;
    int64_t n;
    int rc = 0;
    if (!(x = dyn_xarray_new(&xa_ops)))
        return -1;
    for (i = 0; i < 64; i++) {
        ix[i] = (uint64_t)i * 1000003ull;
        v[i] = sa_cell(i);
    }
    if (dyn_xarray_store_many(x, ix, v, sizeof(dyn_cell_t), 64) < 0)
        rc = -1;
    dyn_cells_release(v, 64, sa_release, NULL);
    if (rc)
        goto done;
    for (i = 0; i < 64; i += 3)
        if (dyn_xarray_set_mark(x, ix[i], 1, 1) < 0) {
            rc = -1;
            goto done;
        }
    if (!(y = dyn_xarray_new(&xa_ops)) || dyn_xarray_clone(y, x) < 0) {
        rc = -1;
        goto done;
    }
    n = dyn_xarray_find_marked_many(x, 1, 0, UINT64_MAX, 1000, UINT64_MAX, &found);
    if (n < 0) {
        rc = -1;
        goto done;
    }
    sa_free(found);
done:
    dyn_xarray_free(x);
    if (y)
        dyn_xarray_free(y);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_xarray_t *x, *y;
    uint64_t ix[100], idx[100];
    dyn_cell_t v[100];
    const void* vals[100];
    uint8_t marks[100], has[4];
    double* found;
    uint64_t raw[10];
    dyn_tview_t traw = { (uint8_t*)raw, 10, DYN_ELEM_U64 };
    uint32_t i, k;
    int64_t n;
    sa_hook();
    x = dyn_xarray_new(&xa_ops);
    SA_OK(x != NULL, "new");
    SA_OK(dyn_xarray_collect(x, 0, UINT64_MAX, 10, 0, idx, vals, marks) == 0, "collect on empty");
    ix[0] = 0;
    ix[1] = UINT64_MAX;
    ix[2] = (1ull << 53) + 1;
    ix[3] = 63;
    ix[4] = 64;
    for (i = 0; i < 5; i++)
        v[i] = sa_cell(i + 10);
    SA_OK(dyn_xarray_store_many(x, ix, v, sizeof(dyn_cell_t), 5) == 0 && dyn_xarray_count(x) == 5, "store_many at 0, 2^53+1, 2^64-1");
    dyn_cells_release(v, 5, sa_release, NULL);
    k = dyn_xarray_collect(x, 0, UINT64_MAX, 100, 0, idx, vals, marks);
    SA_OK(k == 5 && idx[0] == 0 && idx[4] == UINT64_MAX && ((const dyn_cell_t*)vals[4])->w[0] == 11, "collect ascending up to UINT64_MAX");
    k = dyn_xarray_collect(x, 1, UINT64_MAX, 2, 1, idx, vals, marks);
    SA_OK(k == 2 && idx[0] == 64 && idx[1] == 63, "collect limit then reverse");
    SA_OK(dyn_xarray_set_mark(x, UINT64_MAX, 2, 1) >= 0 && dyn_xarray_set_mark(x, 64, 2, 1) >= 0, "set marks");
    SA_OK(dyn_xarray_marks(x, UINT64_MAX) == 4u, "marks bitmask");
    n = dyn_xarray_find_marked_many(x, 2, 0, UINT64_MAX, 10, 1ull << 53, &found);
    SA_OK(n == -2 && found == NULL, "find_marked_many refuses an index above max_index");
    n = dyn_xarray_find_marked_many(x, 2, 0, UINT64_MAX, 10, UINT64_MAX, &found);
    SA_OK(n == 2 && found[0] == 64.0, "find_marked_many");
    sa_free(found);
    n = dyn_xarray_find_marked_into(x, 2, 0, UINT64_MAX, &traw, UINT64_MAX);
    SA_OK(n == 2 && raw[1] == UINT64_MAX, "find_marked_into keeps raw 64-bit indexes");
    dyn_xarray_has_many(x, ix, 4, has);
    SA_OK(has[0] && has[1] && has[2] && has[3], "has_many");
    dyn_xarray_load_many(x, ix, 2, vals);
    SA_OK(((const dyn_cell_t*)vals[1])->w[0] == 11, "load_many");
    visit_sum = 0;
    dyn_xarray_each(x, visit, NULL);
    SA_OK(visit_sum == 0 + 10 + UINT64_MAX + 11 + (1ull << 53) + 1 + 12 + 63 + 13 + 64 + 14, "each visits all");
    y = dyn_xarray_new(&xa_ops);
    SA_OK(dyn_xarray_clone(y, x) == 0 && dyn_xarray_equal(x, y, xa_eq, NULL) == 1, "clone equal with marks");
    SA_OK(dyn_xarray_clone(y, x) == -1, "clone into a non-empty target refuses");
    dyn_xarray_set_mark(y, 64, 2, 0);
    SA_OK(dyn_xarray_equal(x, y, xa_eq, NULL) == 0, "equal compares marks");
    SA_OK(dyn_xarray_erase_many(y, ix, 5) == 5 && dyn_xarray_count(y) == 0, "erase_many");
    SA_OK(dyn_xarray_erase_many(y, ix, 5) == 0, "erase_many on absent");
    dyn_xarray_free(y);
    dyn_xarray_free(x);
    sa_oom_sweep("xarray store_many/marks/clone/find", oom_xa);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n1 = sa_sizes[s], j;
            double t0, t1;
            uint64_t* bi = (uint64_t*)malloc(sizeof(uint64_t) * n1);
            if (!bi)
                abort();
            dyn_cell_t* bv = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n1);
            if (!bv)
                abort();
            for (j = 0; j < n1; j++) {
                bi[j] = j;
                bv[j] = sa_cell(j);
            }
            x = dyn_xarray_new(&xa_ops);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            dyn_xarray_store_many(x, bi, bv, sizeof(dyn_cell_t), n1);
            t1 = sa_now_ns();
            sa_load_row("xa.storemany", n1, t1 - t0, n1, dyn_xarray_bytes(x));
            t0 = sa_now_ns();
            k = dyn_xarray_collect(x, 0, UINT64_MAX, n1, 0, bi, NULL, NULL);
            t1 = sa_now_ns();
            sa_load_row("xa.collect", n1, t1 - t0, k, dyn_xarray_bytes(x));
            t0 = sa_now_ns();
            dyn_xarray_erase_many(x, bi, n1);
            t1 = sa_now_ns();
            sa_load_row("xa.erasemany", n1, t1 - t0, n1, dyn_xarray_bytes(x));
            dyn_cells_release(bv, n1, sa_release, NULL);
            dyn_xarray_free(x);
            free(bi);
            free(bv);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone xarray");
}
