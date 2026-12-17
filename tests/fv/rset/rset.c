#include "common.h"
#include "core/ds/ds-internal.h"

#define MAXSP 8

static void fv_sync(ds_cvec* v)
{
    v->c[0].n = v->len;
    v->c[0].start = 0;
}

static void fv_init(ds_cvec* v)
{
    if (v->nch == 0) {
        v->c = (ds_cv_chunk*)calloc(1, sizeof(ds_cv_chunk));
        __CPROVER_assume(v->c != NULL);
        v->c[0].p = (char*)malloc((MAXSP + 2) * sizeof(ds_span));
        __CPROVER_assume(v->c[0].p != NULL);
        v->nch = 1;
        v->cch = 1;
    }
}

int ds_cv_splice(ds_cvec* v, size_t esz, uint32_t at, uint32_t ndel, const void* ins, uint32_t nins)
{
    ds_span* a;
    uint32_t i;
    fv_init(v);
    a = (ds_span*)v->c[0].p;
    if (at > v->len || ndel > v->len - at || v->len - ndel + nins > MAXSP)
        return -1;
    for (i = at + ndel; i < v->len; i++)
        a[i - ndel + nins] = a[i];
    for (i = 0; i < nins; i++)
        a[at + i] = ((const ds_span*)ins)[i];
    v->len = v->len - ndel + nins;
    fv_sync(v);
    return 0;
}

uint32_t ds_rs_first_hi(const dyn_rset_t* s, double x, int strict)
{
    uint32_t i;
    for (i = 0; i < s->g.len; i++) {
        double h = ((ds_span*)ds_cv_at(&s->g, sizeof(ds_span), i))->hi;
        if (strict ? h > x : h >= x)
            return i;
    }
    return s->g.len;
}

void ds_cv_free(ds_cvec* v)
{
    if (v->nch)
        free(v->c[0].p);
    free(v->c);
    v->c = NULL;
    v->nch = 0;
    v->len = 0;
}

void ds_cv_clear(ds_cvec* v)
{
    v->len = 0;
    if (v->nch)
        fv_sync(v);
}

void* ds_hook_malloc(size_t n) { return malloc(n); }
void* ds_hook_realloc(void* p, size_t n) { return realloc(p, n); }
void ds_hook_free(void* p) { free(p); }
void* ds_hook_calloc(size_t n, size_t s) { return calloc(n, s); }

#ifndef CELLS
#define CELLS 4
#endif
#ifndef ADDS
#define ADDS 2
#endif
#ifndef OPS
#define OPS 3
#endif

static void m_range(uint8_t* m, int lo, int hi, int v)
{
    int k;
    for (k = lo; k < hi; k++)
        m[k] = (uint8_t)v;
}

static uint32_t m_runs(const uint8_t* m)
{
    uint32_t r = 0;
    int k;
    for (k = 0; k < CELLS; k++)
        if (m[k] && (k == 0 || !m[k - 1]))
            r++;
    return r;
}

static void check(const dyn_rset_t* s, const uint8_t* m)
{
    uint32_t i, n = dyn_rset_count(s);
    double lo, hi, phi = -1;
    int k, cov[CELLS];
    for (k = 0; k < CELLS; k++)
        cov[k] = 0;
    __CPROVER_assert(n == m_runs(m), "span count equals the number of maximal runs");
    for (i = 0; i < n; i++) {
        __CPROVER_assert(dyn_rset_at(s, i, &lo, &hi) == 1, "in-range index");
        __CPROVER_assert(lo < hi, "span is non-empty");
        __CPROVER_assert(i == 0 || phi < lo, "spans sorted, disjoint and non-touching");
        __CPROVER_assert(lo >= 0 && hi <= CELLS && lo == (double)(int)lo && hi == (double)(int)hi, "endpoints stay on the grid");
        for (k = (int)lo; k < (int)hi; k++)
            cov[k] = 1;
        phi = hi;
    }
    __CPROVER_assert(dyn_rset_at(s, n, &lo, &hi) == 0, "index past the end refused");
    for (k = 0; k < CELLS; k++) {
        __CPROVER_assert(cov[k] == m[k], "covered cells equal the model");
        __CPROVER_assert(dyn_rset_contains(s, (double)k) == m[k], "contains at the cell start");
        __CPROVER_assert(dyn_rset_contains(s, (double)k + 0.5) == m[k], "contains inside the cell");
    }
    __CPROVER_assert(dyn_rset_contains(s, (double)CELLS) == 0, "half-open: the end is outside");
}

void h_ops(void)
{
    dyn_rset_t* s = dyn_rset_new();
    uint8_t m[CELLS] = { 0 };
    int i, add, a, b;
    __CPROVER_assume(s != NULL);
    for (i = 0; i < OPS; i++) {
        add = nondet_int() & 1;
        a = nondet_int();
        b = nondet_int();
        __CPROVER_assume(a >= 0 && a <= CELLS && b >= 0 && b <= CELLS);
        if (add) {
            __CPROVER_assert(dyn_rset_add(s, (double)a, (double)b) == 0, "add succeeds");
            m_range(m, a, b, 1);
        } else {
            __CPROVER_assert(dyn_rset_remove(s, (double)a, (double)b) == 0, "remove succeeds");
            m_range(m, a, b, 0);
        }
        check(s, m);
    }
    dyn_rset_free(s);
}

void h_queries(void)
{
    dyn_rset_t* s = dyn_rset_new();
    uint8_t m[CELLS] = { 0 };
    int i, a, b, k, all = 1, any = 0;
    __CPROVER_assume(s != NULL);
    for (i = 0; i < 2; i++) {
        a = nondet_int();
        b = nondet_int();
        __CPROVER_assume(a >= 0 && a <= CELLS && b >= 0 && b <= CELLS);
        dyn_rset_add(s, (double)a, (double)b);
        m_range(m, a, b, 1);
    }
    a = nondet_int();
    b = nondet_int();
    __CPROVER_assume(a >= 0 && a <= CELLS && b >= 0 && b <= CELLS);
    for (k = a; k < b; k++) {
        all = all && m[k];
        any = any || m[k];
    }
    __CPROVER_assert((dyn_rset_encloses(s, (double)a, (double)b) != 0) == (b <= a ? 1 : all), "encloses equals the model");
    __CPROVER_assert((dyn_rset_intersects(s, (double)a, (double)b) != 0) == (b <= a ? 0 : any), "intersects equals the model");
    dyn_rset_free(s);
}

void h_complement(void)
{
    dyn_rset_t* s = dyn_rset_new();
    dyn_rset_t* c = dyn_rset_new();
    uint8_t m[CELLS] = { 0 }, cm[CELLS] = { 0 };
    int i, a, b, k;
    __CPROVER_assume(s != NULL && c != NULL);
    for (i = 0; i < ADDS; i++) {
        a = nondet_int();
        b = nondet_int();
        __CPROVER_assume(a >= 0 && a <= CELLS && b >= 0 && b <= CELLS);
        dyn_rset_add(s, (double)a, (double)b);
        m_range(m, a, b, 1);
    }
    a = nondet_int();
    b = nondet_int();
    __CPROVER_assume(a >= 0 && a <= CELLS && b >= 0 && b <= CELLS);
    __CPROVER_assert(dyn_rset_complement(s, (double)a, (double)b, c) == 0, "complement succeeds");
    for (k = a; k < b; k++)
        cm[k] = (uint8_t)!m[k];
    check(c, cm);
    dyn_rset_free(s);
    dyn_rset_free(c);
}
