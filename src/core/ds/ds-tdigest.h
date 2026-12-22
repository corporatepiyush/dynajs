#ifndef DS_TDIGEST_H
#define DS_TDIGEST_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double m, w;
} dyn_tdigest_cent;

typedef struct {
    double delta;
    dyn_tdigest_cent* c;
    dyn_tdigest_cent* view;
    dyn_tdigest_cent* vbuf;
    uint32_t n, nbuf, cap;
    uint32_t view_n, view_ok, vbuf_n;
    double total, min, max, sum;
    double view_total;
} dyn_tdigest_t;

#define DYN_TDIGEST_MIN_DELTA 10.0
#define DYN_TDIGEST_MAX_DELTA 10000.0
#define DYN_TDIGEST_MAX_TOTAL 0x1p1023

enum { DYN_TDIGEST_OK = 0,
    DYN_TDIGEST_ENOMEM = -1,
    DYN_TDIGEST_EINVAL = -2,
    DYN_TDIGEST_EOVERFLOW = -3 };

/* delta in DYN_TDIGEST_MIN_DELTA..MAX_DELTA; buffers 6 * delta + 64 centroids. 0, ENOMEM or EINVAL. */
int dyn_tdigest_init(dyn_tdigest_t* t, double delta);

void dyn_tdigest_free(dyn_tdigest_t* t);

void dyn_tdigest_compress(dyn_tdigest_t* t);

/* x finite, w > 0 finite; EINVAL, or EOVERFLOW when the total weight would pass 2^1023 or the weighted sum overflow. No change on error. */
int dyn_tdigest_add(dyn_tdigest_t* t, double x, double w);

/* Adds v[i] with weight w[i] (w NULL: 1); every pair and the totals are checked first, *bad = failing index. */
int dyn_tdigest_add_many(dyn_tdigest_t* t, const double* v, const double* w, uint32_t n, uint32_t* bad);

/* q in 0..1; NaN when empty. Tail and singleton rules count one sample as min(1, smallest centroid weight). */
double dyn_tdigest_quantile(dyn_tdigest_t* t, double q);

double dyn_tdigest_cdf(dyn_tdigest_t* t, double x);

/* out[i] = quantile(q[i]) (or cdf(q[i]) when cdf != 0); out may alias q. */
void dyn_tdigest_query_many(dyn_tdigest_t* t, const double* q, double* out, uint32_t n, int cdf);

/* The compressed centroids (insert buffer merged in) without flushing; stays valid until the next change. */
const dyn_tdigest_cent* dyn_tdigest_view(dyn_tdigest_t* t, uint32_t* n, double* total);

/* Adds b's centroids, min, max and sum into a (a == b allowed); ENOMEM or EOVERFLOW leave a unchanged. */
int dyn_tdigest_merge(dyn_tdigest_t* a, dyn_tdigest_t* b);

/* Deep copy into the uninitialised dst; 0 or ENOMEM. */
int dyn_tdigest_clone(dyn_tdigest_t* dst, const dyn_tdigest_t* src);

/* 1 when delta, totals, min, max, sum, centroids and insert buffer are bit-identical. */
int dyn_tdigest_equals(const dyn_tdigest_t* a, const dyn_tdigest_t* b);

void dyn_tdigest_clear(dyn_tdigest_t* t);

double dyn_tdigest_mean(const dyn_tdigest_t* t);

/* Native bytes: the struct plus every allocated centroid array. */
uint64_t dyn_tdigest_bytes(const dyn_tdigest_t* t);

/* Writes compressed centroids as mean, weight cells from cell start; returns the count written. */
uint32_t dyn_tdigest_copy_into(dyn_tdigest_t* t, uint64_t start, const dyn_tview_t* d);

/* Record body: -delta, min, max, sum (f64), n, nbuf (u32), then (mean, weight) f64 pairs; 0, or -1 when the sink fails. */
int dyn_tdigest_encode(const dyn_tdigest_t* t, const dyn_ds_sink* s);

/* Reads a body (positive delta: no buffer, older records); counts checked against what is left and charged before
   allocation. 0, -1 malformed, -2 allocation failure. */
int dyn_tdigest_decode(dyn_tdigest_t* t, const dyn_ds_source* s);

#ifdef __cplusplus
}
#endif

#endif
