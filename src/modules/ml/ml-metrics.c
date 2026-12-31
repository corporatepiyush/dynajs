#include "ml-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

static inline double dyn_ml_sum(const double* x, size_t n)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    size_t j = 0;
#ifndef DYN_ML_NO_SIMD
    for (; j + 4 <= n; j += 4) {
        s0 += x[j];
        s1 += x[j + 1];
        s2 += x[j + 2];
        s3 += x[j + 3];
    }
#endif
    for (; j < n; j++)
        s0 += x[j];
    return (s0 + s1) + (s2 + s3);
}

typedef struct {
    double tp, fp, tn, fn_;
} dyn_binconf;

static int dyn_metric_pair(JSContext* ctx, JSValueConst av, JSValueConst bv,
    double** pa, double** pb, size_t* pn)
{
    size_t n, nb;

    if (dyn_ml_any_len(ctx, av, &n) || dyn_ml_any_len(ctx, bv, &nb))
        return -1;
    if (n == 0) {
        JS_ThrowRangeError(ctx, "dyna:ml metric needs at least one sample");
        return -1;
    }
    if (nb != n) {
        JS_ThrowTypeError(ctx, "dyna:ml y length must equal the number of rows in X");
        return -1;
    }
    if (dyn_ml_ingest_vector(ctx, av, n, pa))
        return -1;
    if (dyn_ml_ingest_vector(ctx, bv, n, pb)) {
        free(*pa);
        *pa = NULL;
        return -1;
    }
    *pn = n;
    return 0;
}

static size_t metric_find_class(const double* classes, size_t n_classes, double yv)
{
    size_t lo = 0, hi = n_classes;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (classes[mid] < yv)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static JSValue dyn_metric_logloss_multi(JSContext* ctx, JSValueConst yv,
    JSValueConst pv)
{
    dyn_matrix_t P = { 0 };
    double *yt = NULL, *classes = NULL;
    size_t n_classes, i;
    double acc = 0.0;
    const double EPS = 1e-15;

    if (dyn_ml_ingest_matrix_array(ctx, pv, &P))
        return JS_EXCEPTION;
    if (dyn_ml_ingest_vector(ctx, yv, P.rows, &yt)) {
        dyn_matrix_free(&P);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    for (i = 0; i < P.rows; i++)
        if (!isfinite(yt[i])) {
            dyn_matrix_free(&P);
            free(yt);
            return JS_ThrowRangeError(ctx, "ml.logLoss: logLoss labels must be finite");
        }
    n_classes = dyn_ml_classes(ctx, yt, P.rows, &classes);
    if (n_classes == 0) {
        dyn_matrix_free(&P);
        free(yt);
        return JS_EXCEPTION;
    }
    if (n_classes != P.cols) {
        dyn_matrix_free(&P);
        free(yt);
        free(classes);
        return JS_ThrowTypeError(ctx,
            "ml.logLoss: yPred has %u columns but yTrue names %u distinct labels; "
            "the columns are the classes in ascending label order",
            (unsigned)P.cols, (unsigned)n_classes);
    }
    for (i = 0; i < P.rows; i++) {
        size_t k = metric_find_class(classes, n_classes, yt[i]);
        double p = (k < n_classes && classes[k] == yt[i]) ? P.data[i * P.cols + k] : 0.0;
        if (!(p >= EPS))
            p = EPS;
        else if (!(p <= 1.0))
            p = 1.0;
        acc += -log(p);
    }
    {
        double result = P.rows ? acc / (double)P.rows : 0.0;
        dyn_matrix_free(&P);
        free(yt);
        free(classes);
        return JS_NewFloat64(ctx, result);
    }
}

typedef struct {
    const double* yt;
    const double* yp;
    size_t n;
    int magic;
    double mean;
    int bad_part[64];
    double s1_part[64];
    double s2_part[64];
} metric_par_t;

static void metric_check_sum_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    metric_par_t* p = (metric_par_t*)arg;
    const double *yt = p->yt, *yp = p->yp;
    size_t n = p->n;
    size_t i0 = (n * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (n * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i;
    int bad = 0;
    double s1 = 0.0;
    (void)bar;

    for (i = i0; i < i1; i++) {
        uint64_t ua, ub;
        memcpy(&ua, &yt[i], 8);
        memcpy(&ub, &yp[i], 8);
        bad |= (((ua & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000))
            | ((ub & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000)));
    }
    p->bad_part[worker] = bad;
    if (bad)
        return;

    switch (p->magic) {
    case DYN_METRIC_MSE:
        s1 = mlk_sqdist_wide(yt + i0, yp + i0, i1 - i0);
        break;
    case DYN_METRIC_MAE: {
        double a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
        size_t j = i0;
        for (; j + 4u <= i1; j += 4u) {
            a0 += fabs(yt[j] - yp[j]);
            a1 += fabs(yt[j + 1u] - yp[j + 1u]);
            a2 += fabs(yt[j + 2u] - yp[j + 2u]);
            a3 += fabs(yt[j + 3u] - yp[j + 3u]);
        }
        for (; j < i1; j++)
            a0 += fabs(yt[j] - yp[j]);
        s1 = (a0 + a1) + (a2 + a3);
        break;
    }
    case DYN_METRIC_R2:
        s1 = dyn_ml_sum(yt + i0, i1 - i0);
        break;
    case DYN_METRIC_LOGLOSS: {
        const double EPS = 1e-15;
        for (i = i0; i < i1; i++) {
            double pv = yp[i];
            double t = (yt[i] != 0.0) ? 1.0 : 0.0;
            if (pv < EPS)
                pv = EPS;
            if (pv > 1.0 - EPS)
                pv = 1.0 - EPS;
            s1 += t ? -log(pv) : -log(1.0 - pv);
        }
        break;
    }
    default: {
        size_t hit = 0;
        for (i = i0; i < i1; i++)
            hit += (yt[i] == yp[i]);
        s1 = (double)hit;
        break;
    }
    }
    p->s1_part[worker] = s1;
}

static void metric_r2_ss_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    metric_par_t* p = (metric_par_t*)arg;
    const double *yt = p->yt, *yp = p->yp;
    double mean = p->mean;
    size_t n = p->n;
    size_t i0 = (n * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (n * (size_t)(worker + 1u)) / (size_t)nworkers;
    double r0 = 0.0, r1 = 0.0, t0 = 0.0, t1 = 0.0;
    size_t j = i0;
    (void)bar;

    for (; j + 2u <= i1; j += 2u) {
        double dr0 = yt[j] - yp[j], dt0 = yt[j] - mean;
        double dr1 = yt[j + 1u] - yp[j + 1u], dt1 = yt[j + 1u] - mean;
        r0 += dr0 * dr0;
        t0 += dt0 * dt0;
        r1 += dr1 * dr1;
        t1 += dt1 * dt1;
    }
    for (; j < i1; j++) {
        double dr = yt[j] - yp[j], dt = yt[j] - mean;
        r0 += dr * dr;
        t0 += dt * dt;
    }
    p->s1_part[worker] = r0 + r1;
    p->s2_part[worker] = t0 + t1;
}

JSValue dyn_metric(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int magic)
{
    double *yt = NULL, *yp = NULL;
    size_t n;
    double acc = 0.0, result;
    metric_par_t mp;
    unsigned nw, tw;

    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ml expected (yTrue, yPred)");
    if (magic == DYN_METRIC_LOGLOSS && dyn_ml_is_matrix(ctx, argv[1]))
        return dyn_metric_logloss_multi(ctx, argv[0], argv[1]);
    if (dyn_metric_pair(ctx, argv[0], argv[1], &yt, &yp, &n))
        return JS_EXCEPTION;
    dyn_fiber_offload();

    mp.yt = yt;
    mp.yp = yp;
    mp.n = n;
    mp.magic = magic;
    mp.mean = 0.0;
    nw = (n >= 131072u) ? mlk_par_plan(n, 32768u, 16u) : 1u;
    if (nw > 16u)
        nw = 16u;
    nw = mlk_par_run(nw, metric_check_sum_worker, &mp);
    for (tw = 0u; tw < nw; tw++) {
        if (mp.bad_part[tw]) {
            free(yt);
            free(yp);
            return JS_ThrowRangeError(ctx,
                "dyna:ml metric inputs must be finite");
        }
        acc += mp.s1_part[tw];
    }

    if (magic == DYN_METRIC_R2) {
        double ss_res = 0.0, ss_tot = 0.0;
        mp.mean = acc / (double)n;
        nw = mlk_par_run(nw, metric_r2_ss_worker, &mp);
        for (tw = 0u; tw < nw; tw++) {
            ss_res += mp.s1_part[tw];
            ss_tot += mp.s2_part[tw];
        }
        if (ss_tot == 0.0)
            result = (ss_res == 0.0) ? 1.0 : 0.0;
        else
            result = 1.0 - ss_res / ss_tot;
    } else {
        result = acc / (double)n;
    }
    free(yt);
    free(yp);
    return JS_NewFloat64(ctx, result);
}

typedef struct {
    const double* yt;
    const double* yp;
    size_t n;
    double pos;
    dyn_binconf part[64];
} binconf_par_t;

static void binconf_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    binconf_par_t* p = (binconf_par_t*)arg;
    const double *yt = p->yt, *yp = p->yp;
    double pos = p->pos;
    size_t i0 = (p->n * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->n * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t tp = 0, fp = 0, tn = 0, fn_ = 0, i;
    (void)bar;

    for (i = i0; i < i1; i++) {
        int t = (yt[i] == pos), pr = (yp[i] == pos);
        tp += (size_t)(t & pr);
        fp += (size_t)((!t) & pr);
        tn += (size_t)((!t) & (!pr));
        fn_ += (size_t)(t & (!pr));
    }
    p->part[worker].tp = (double)tp;
    p->part[worker].fp = (double)fp;
    p->part[worker].tn = (double)tn;
    p->part[worker].fn_ = (double)fn_;
}

static dyn_binconf dyn_binconf_of(const double* yt, const double* yp, size_t n,
    double pos)
{
    binconf_par_t bp;
    dyn_binconf c = { 0, 0, 0, 0 };
    unsigned nw = (n >= 131072u) ? mlk_par_plan(n, 32768u, 16u) : 1u, tw;
    if (nw > 16u)
        nw = 16u;
    bp.yt = yt;
    bp.yp = yp;
    bp.n = n;
    bp.pos = pos;
    nw = mlk_par_run(nw, binconf_worker, &bp);
    for (tw = 0u; tw < nw; tw++) {
        c.tp += bp.part[tw].tp;
        c.fp += bp.part[tw].fp;
        c.tn += bp.part[tw].tn;
        c.fn_ += bp.part[tw].fn_;
    }
    return c;
}

JSValue dyn_metric_binary(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    double *yt = NULL, *yp = NULL, pos = 1.0, r;
    size_t n;
    dyn_binconf c;

    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ml expected (yTrue, yPred[, positive])");
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &pos, argv[2]))
        return JS_EXCEPTION;
    if (dyn_metric_pair(ctx, argv[0], argv[1], &yt, &yp, &n))
        return JS_EXCEPTION;
    dyn_fiber_offload();
    c = dyn_binconf_of(yt, yp, n, pos);
    free(yt);
    free(yp);

    switch (magic) {
    case DYN_BM_PRECISION:
        r = (c.tp + c.fp) == 0.0 ? 0.0 : c.tp / (c.tp + c.fp);
        break;
    case DYN_BM_RECALL:
        r = (c.tp + c.fn_) == 0.0 ? 0.0 : c.tp / (c.tp + c.fn_);
        break;
    case DYN_BM_F1: {
        double p = (c.tp + c.fp) == 0.0 ? 0.0 : c.tp / (c.tp + c.fp);
        double q = (c.tp + c.fn_) == 0.0 ? 0.0 : c.tp / (c.tp + c.fn_);
        r = (p + q) == 0.0 ? 0.0 : 2.0 * p * q / (p + q);
        break;
    }
    case DYN_BM_SPECIFICITY:
        r = (c.tn + c.fp) == 0.0 ? 0.0 : c.tn / (c.tn + c.fp);
        break;
    case DYN_BM_BALANCED_ACC: {
        double rec = (c.tp + c.fn_) == 0.0 ? 0.0 : c.tp / (c.tp + c.fn_);
        double spe = (c.tn + c.fp) == 0.0 ? 0.0 : c.tn / (c.tn + c.fp);
        r = 0.5 * (rec + spe);
        break;
    }
    case DYN_BM_MCC: {
        double num = c.tp * c.tn - c.fp * c.fn_;
        double den = sqrt((c.tp + c.fp) * (c.tp + c.fn_) * (c.tn + c.fp) * (c.tn + c.fn_));
        r = (den == 0.0) ? 0.0 : num / den;
        break;
    }
    default: {
        double tot = c.tp + c.fp + c.tn + c.fn_;
        double po, pe;
        if (tot == 0.0) {
            r = 0.0;
            break;
        }
        po = (c.tp + c.tn) / tot;
        pe = ((c.tp + c.fp) * (c.tp + c.fn_) + (c.tn + c.fn_) * (c.tn + c.fp)) / (tot * tot);
        r = (pe == 1.0) ? 0.0 : (po - pe) / (1.0 - pe);
        break;
    }
    }
    return JS_NewFloat64(ctx, r);
}

JSValue dyn_metric_fbeta(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    double *yt = NULL, *yp = NULL, b = 1.0, pos = 1.0, p, q, b2, r;
    size_t n;
    dyn_binconf c;

    (void)this_val;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "ml.fbeta: expected (yTrue, yPred, beta[, positive])");
    if (JS_ToFloat64(ctx, &b, argv[2]))
        return JS_EXCEPTION;
    if (argc >= 4 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &pos, argv[3]))
        return JS_EXCEPTION;
    if (!(b > 0.0))
        return JS_ThrowRangeError(ctx, "ml.fbeta: beta must be positive");
    if (dyn_metric_pair(ctx, argv[0], argv[1], &yt, &yp, &n))
        return JS_EXCEPTION;
    dyn_fiber_offload();
    c = dyn_binconf_of(yt, yp, n, pos);
    free(yt);
    free(yp);
    p = (c.tp + c.fp) == 0.0 ? 0.0 : c.tp / (c.tp + c.fp);
    q = (c.tp + c.fn_) == 0.0 ? 0.0 : c.tp / (c.tp + c.fn_);
    b2 = b * b;
    r = (b2 * p + q) == 0.0 ? 0.0 : (1.0 + b2) * p * q / (b2 * p + q);
    return JS_NewFloat64(ctx, r);
}

static void metric_sort_kv(dyn_tree_kv_t* kv, size_t n)
{
    if (n >= 256u) {
        dyn_tree_kv_t* tmp = (dyn_tree_kv_t*)malloc(n * sizeof(*tmp));
        if (tmp) {
            int ok = dyn_ml_kv_radix_buf(kv, n, tmp);
            free(tmp);
            if (ok == 0)
                return;
        }
    }
    {
        size_t limit = 0, t;
        for (t = n; t > 1u; t >>= 1)
            limit++;
        dyn_ml_kv_sort_r(kv, n, 0, 2u * limit + 1u);
    }
}

JSValue dyn_metric_auc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int want_pr)
{
    double *yt = NULL, *ys = NULL, pos = 1.0, r = 0.0;
    dyn_tree_kv_t* kv = NULL;
    size_t n, i;
    size_t npos_u = 0, nneg_u = 0;
    double npos, nneg;

    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ml expected (yTrue, yScore[, positive])");
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &pos, argv[2]))
        return JS_EXCEPTION;
    if (dyn_metric_pair(ctx, argv[0], argv[1], &yt, &ys, &n))
        return JS_EXCEPTION;
    dyn_fiber_offload();

    kv = (dyn_tree_kv_t*)malloc(n * sizeof(*kv));
    if (!kv) {
        free(yt);
        free(ys);
        return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < n; i++) {
        uint64_t ua, ub;
        double s = ys[i];
        uint32_t is_pos;
        memcpy(&ua, &yt[i], 8);
        memcpy(&ub, &s, 8);
        if (((ua & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000))
            || ((ub & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000))) {
            free(kv);
            free(yt);
            free(ys);
            return JS_ThrowRangeError(ctx,
                "dyna:ml rocAuc scores and labels must be finite");
        }
        is_pos = (uint32_t)(yt[i] == pos);
        npos_u += (size_t)is_pos;
        nneg_u += (size_t)(is_pos ^ 1u);
        kv[i].key = s;
        kv[i].row = is_pos;
        kv[i].pad = 0u;
    }
    free(yt);
    free(ys);
    if (npos_u == 0 || nneg_u == 0) {
        free(kv);
        return JS_ThrowRangeError(ctx,
            "dyna:ml rocAuc: needs both a positive and a negative sample");
    }
    npos = (double)npos_u;
    nneg = (double)nneg_u;

    metric_sort_kv(kv, n);

    if (!want_pr) {
        double ranksum = 0.0;
        size_t at = 0;
        while (at < n) {
            double sc = kv[at].key;
            size_t j = at, pcnt = 0;
            do {
                pcnt += (size_t)kv[j].row;
                j++;
            } while (j < n && kv[j].key == sc);
            if (pcnt) {
                double avg_rank = 0.5 * ((double)(at + 1u) + (double)j);
                ranksum += (double)pcnt * avg_rank;
            }
            at = j;
        }
        r = (ranksum - npos * (npos + 1.0) / 2.0) / (npos * nneg);
    } else {
        double tp = 0.0, fp = 0.0, ap = 0.0;
        size_t hi = n;
        while (hi > 0) {
            double sc = kv[hi - 1u].key;
            size_t lo = hi, pcnt = 0, ncnt = 0;
            do {
                lo--;
                pcnt += (size_t)kv[lo].row;
                ncnt += (size_t)(kv[lo].row ^ 1u);
            } while (lo > 0 && kv[lo - 1u].key == sc);
            tp += (double)pcnt;
            fp += (double)ncnt;
            if (pcnt)
                ap += (double)pcnt * tp / (tp + fp);
            hi = lo;
        }
        r = ap / npos;
    }
    free(kv);
    return JS_NewFloat64(ctx, r);
}

JSValue dyn_metric_confusion(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    double *yt = NULL, *yp = NULL;
    size_t n, i, nc;
    double maxlab = 0.0;
    double* cm;
    JSValue out;

    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.confusionMatrix: expected (yTrue, yPred)");
    if (dyn_metric_pair(ctx, argv[0], argv[1], &yt, &yp, &n))
        return JS_EXCEPTION;
    dyn_fiber_offload();
    for (i = 0; i < n; i++) {
        double a = yt[i], b = yp[i];
        if (!(a >= 0.0) || !(b >= 0.0) || a != floor(a) || b != floor(b)) {
            free(yt);
            free(yp);
            return JS_ThrowRangeError(ctx,
                "ml.confusionMatrix: confusionMatrix labels must be non-negative integers");
        }
        if (a > maxlab)
            maxlab = a;
        if (b > maxlab)
            maxlab = b;
    }
    if (maxlab > 4095.0) {
        free(yt);
        free(yp);
        return JS_ThrowRangeError(ctx,
            "ml.confusionMatrix: confusionMatrix supports labels up to 4095");
    }
    nc = (size_t)maxlab + 1;
    cm = (double*)calloc(nc * nc, sizeof(double));
    if (!cm) {
        free(yt);
        free(yp);
        return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < n; i++)
        cm[(size_t)yt[i] * nc + (size_t)yp[i]] += 1.0;
    free(yt);
    free(yp);
    out = dyn_ml_matrix_to_js(ctx, cm, nc, nc, 0);
    free(cm);
    return out;
}

void dyn_ml_folds_free(dyn_ml_fold_t* folds, size_t nfold)
{
    size_t f;
    if (!folds)
        return;
    for (f = 0; f < nfold; f++) {
        free(folds[f].tr);
        free(folds[f].te);
    }
    free(folds);
}

int dyn_ml_folds_extract(JSContext* ctx, JSValueConst folds,
    size_t nfold, size_t rows, dyn_ml_fold_t** pout)
{
    dyn_ml_fold_t* arr = (dyn_ml_fold_t*)calloc(nfold ? nfold : 1u, sizeof(*arr));
    size_t f;
    if (!arr) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (f = 0; f < nfold; f++) {
        JSValue fold = JS_GetPropertyUint32(ctx, folds, (uint32_t)f);
        JSValue trv, tev;
        int bad;
        if (JS_IsException(fold)) {
            dyn_ml_folds_free(arr, nfold);
            return -1;
        }
        trv = JS_GetPropertyStr(ctx, fold, "train");
        tev = JS_GetPropertyStr(ctx, fold, "test");
        JS_FreeValue(ctx, fold);
        bad = JS_IsException(trv) || JS_IsException(tev)
            || dyn_ml_read_idx(ctx, trv, &arr[f].tr, &arr[f].ntr, rows)
            || dyn_ml_read_idx(ctx, tev, &arr[f].te, &arr[f].nte, rows);
        JS_FreeValue(ctx, trv);
        JS_FreeValue(ctx, tev);
        if (bad) {
            dyn_ml_folds_free(arr, nfold);
            return -1;
        }
    }
    *pout = arr;
    return 0;
}

typedef struct {
    JSValue model;
    JSValue fit;
    JSValue predict;
    JSValue Xtr;
    JSValue ytr;
    JSValue Xte;
    JSValue yte;
    JSValue fit_prom;
    JSValue pred_prom;
    JSValue pred;
    int pred_ok;
} ml_eval_slot_t;

static void ml_capture_exc(JSContext* ctx, int* has_exc, JSValue* first_exc)
{
    dyn_fiber_onjs();
    if (JS_HasUncatchableException(ctx)) {
        if (*has_exc == 1) {
            (JS_FreeValue)(ctx, *first_exc);
            *first_exc = JS_UNDEFINED;
        }
        *has_exc = 2;
    } else if (*has_exc == 0) {
        *first_exc = (JS_GetException)(ctx);
        *has_exc = 1;
    } else {
        (JS_FreeValue)(ctx, (JS_GetException)(ctx));
    }
}

static JSValue ml_noop_cb(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static void ml_mark_promise_handled(JSContext* ctx, JSValueConst prom, JSValueConst noop)
{
    JSPromiseStateEnum st;
    if (JS_IsUndefined(noop))
        return;
    dyn_fiber_onjs();
    st = JS_PromiseState(ctx, prom);
    if (st != JS_PROMISE_PENDING && st != JS_PROMISE_REJECTED)
        return;
    {
        JSValue then_fn = (JS_GetPropertyStr)(ctx, prom, "then");
        if (JS_IsException(then_fn)) {
            if (!JS_HasUncatchableException(ctx))
                (JS_FreeValue)(ctx, (JS_GetException)(ctx));
            return;
        }
        if ((JS_IsFunction)(ctx, then_fn)) {
            JSValueConst args[2];
            JSValue derived;
            args[0] = JS_UNDEFINED;
            args[1] = noop;
            derived = (JS_Call)(ctx, then_fn, prom, 2, args);
            if (JS_IsException(derived)) {
                if (!JS_HasUncatchableException(ctx))
                    (JS_FreeValue)(ctx, (JS_GetException)(ctx));
            } else {
                (JS_FreeValue)(ctx, derived);
            }
        }
        (JS_FreeValue)(ctx, then_fn);
    }
}

int dyn_ml_eval_batch(JSContext* ctx, JSValueConst factory,
    int pass_params, JSValueConst scorer, JSValueConst onprogress,
    const dyn_matrix_t* mx, const double* y, const dyn_ml_fold_t* folds,
    const dyn_ml_eval_task_t* tasks, size_t ntasks,
    size_t* done_count, size_t total_work)
{
    ml_eval_slot_t stk[64];
    ml_eval_slot_t* slots = stk;
    size_t b, launched_fit = 0, launched_pred = 0;
    int has_exc = 0;
    JSValue first_exc = JS_UNDEFINED, noop = JS_UNDEFINED;

    if (ntasks == 0)
        return 0;
    if (ntasks > 64u) {
        slots = (ml_eval_slot_t*)malloc(ntasks * sizeof(*slots));
        if (!slots) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    if (ntasks > 1u) {
        dyn_fiber_onjs();
        noop = JS_NewCFunction(ctx, ml_noop_cb, "", 0);
        if (JS_IsException(noop)) {
            if (slots != stk)
                free(slots);
            return -1;
        }
    }
    for (b = 0; b < ntasks; b++) {
        slots[b].model = JS_UNDEFINED;
        slots[b].fit = JS_UNDEFINED;
        slots[b].predict = JS_UNDEFINED;
        slots[b].Xtr = JS_UNDEFINED;
        slots[b].ytr = JS_UNDEFINED;
        slots[b].Xte = JS_UNDEFINED;
        slots[b].yte = JS_UNDEFINED;
        slots[b].fit_prom = JS_UNDEFINED;
        slots[b].pred_prom = JS_UNDEFINED;
        slots[b].pred = JS_UNDEFINED;
        slots[b].pred_ok = 0;
    }

    /* Phase 1a: Create models, validate methods, and build fold data on JS thread */
    for (b = 0; b < ntasks; b++) {
        const dyn_ml_fold_t* fd = &folds[tasks[b].fold_idx];
        JSValueConst p = tasks[b].params;
        slots[b].model = pass_params
            ? JS_Call(ctx, factory, JS_UNDEFINED, 1, &p)
            : JS_Call(ctx, factory, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(slots[b].model)) {
            slots[b].model = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        if (!JS_IsObject(slots[b].model)) {
            JS_ThrowTypeError(ctx,
                "dyna:ml estimator must be a factory returning a model, "
                "e.g. () => new LogisticRegression()");
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].Xtr = dyn_ml_rows_subset(ctx, mx, fd->tr, fd->ntr);
        if (JS_IsException(slots[b].Xtr)) {
            slots[b].Xtr = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].ytr = dyn_ml_vec_subset(ctx, y, fd->tr, fd->ntr);
        if (JS_IsException(slots[b].ytr)) {
            slots[b].ytr = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].Xte = dyn_ml_rows_subset(ctx, mx, fd->te, fd->nte);
        if (JS_IsException(slots[b].Xte)) {
            slots[b].Xte = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].yte = dyn_ml_vec_subset(ctx, y, fd->te, fd->nte);
        if (JS_IsException(slots[b].yte)) {
            slots[b].yte = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].fit = JS_GetPropertyStr(ctx, slots[b].model, "fit");
        if (JS_IsException(slots[b].fit)) {
            slots[b].fit = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        slots[b].predict = JS_GetPropertyStr(ctx, slots[b].model, "predict");
        if (JS_IsException(slots[b].predict)) {
            slots[b].predict = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
        if (!JS_IsFunction(ctx, slots[b].fit) || !JS_IsFunction(ctx, slots[b].predict)) {
            JS_ThrowTypeError(ctx, "dyna:ml the estimator needs fit() and predict()");
            ml_capture_exc(ctx, &has_exc, &first_exc);
            goto cleanup;
        }
    }

    /* Phase 1b: Launch all fit() calls concurrently without awaiting */
    dyn_fiber_onjs();
    for (b = 0; b < ntasks; b++) {
        JSValueConst a2[2];
        a2[0] = slots[b].Xtr;
        a2[1] = slots[b].ytr;
        slots[b].fit_prom = (JS_Call)(ctx, slots[b].fit, slots[b].model, 2, a2);
        if (JS_IsException(slots[b].fit_prom)) {
            slots[b].fit_prom = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            break;
        }
        if (b > 0)
            ml_mark_promise_handled(ctx, slots[b].fit_prom, noop);
        launched_fit = b + 1u;
    }

    /* Phase 1c: Await every launched fit() promise so no child fiber is orphaned */
    for (b = 0; b < launched_fit; b++) {
        JSValue r = dyn_fiber_await(ctx, slots[b].fit_prom);
        slots[b].fit_prom = JS_UNDEFINED;
        if (JS_IsException(r)) {
            ml_capture_exc(ctx, &has_exc, &first_exc);
        } else {
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, slots[b].Xtr);
        slots[b].Xtr = JS_UNDEFINED;
        JS_FreeValue(ctx, slots[b].ytr);
        slots[b].ytr = JS_UNDEFINED;
        JS_FreeValue(ctx, slots[b].fit);
        slots[b].fit = JS_UNDEFINED;
    }
    if (has_exc)
        goto cleanup;

    /* Phase 2a: Launch all predict() calls concurrently without awaiting */
    dyn_fiber_onjs();
    for (b = 0; b < ntasks; b++) {
        JSValueConst a1 = slots[b].Xte;
        slots[b].pred_prom = (JS_Call)(ctx, slots[b].predict, slots[b].model, 1, &a1);
        if (JS_IsException(slots[b].pred_prom)) {
            slots[b].pred_prom = JS_UNDEFINED;
            ml_capture_exc(ctx, &has_exc, &first_exc);
            break;
        }
        if (b > 0)
            ml_mark_promise_handled(ctx, slots[b].pred_prom, noop);
        launched_pred = b + 1u;
    }

    /* Phase 2b: Await every launched predict() promise */
    for (b = 0; b < launched_pred; b++) {
        JSValue pr = dyn_fiber_await(ctx, slots[b].pred_prom);
        slots[b].pred_prom = JS_UNDEFINED;
        if (JS_IsException(pr)) {
            ml_capture_exc(ctx, &has_exc, &first_exc);
        } else {
            slots[b].pred = pr;
            slots[b].pred_ok = 1;
        }
    }

    /* Phase 3: Score, close models, and emit onProgress in deterministic order */
    for (b = 0; b < ntasks; b++) {
        if (!has_exc && slots[b].pred_ok) {
            if (dyn_ml_apply_scorer(ctx, scorer, slots[b].yte, slots[b].pred,
                    tasks[b].score_out))
                ml_capture_exc(ctx, &has_exc, &first_exc);
        }
        JS_FreeValue(ctx, slots[b].pred);
        slots[b].pred = JS_UNDEFINED;
        JS_FreeValue(ctx, slots[b].Xte);
        slots[b].Xte = JS_UNDEFINED;
        JS_FreeValue(ctx, slots[b].yte);
        slots[b].yte = JS_UNDEFINED;
        JS_FreeValue(ctx, slots[b].predict);
        slots[b].predict = JS_UNDEFINED;

        if (!has_exc && slots[b].pred_ok && JS_IsObject(slots[b].model)) {
            JSValue close = JS_GetPropertyStr(ctx, slots[b].model, "close");
            if (JS_IsException(close)) {
                ml_capture_exc(ctx, &has_exc, &first_exc);
            } else {
                if (JS_IsFunction(ctx, close)) {
                    JSValue cr = JS_Call(ctx, close, slots[b].model, 0, NULL);
                    if (JS_IsException(cr))
                        ml_capture_exc(ctx, &has_exc, &first_exc);
                    else
                        JS_FreeValue(ctx, cr);
                }
                JS_FreeValue(ctx, close);
            }
        }
        JS_FreeValue(ctx, slots[b].model);
        slots[b].model = JS_UNDEFINED;

        if (!has_exc && done_count) {
            (*done_count)++;
            if (dyn_ml_progress(ctx, onprogress, *done_count, total_work))
                ml_capture_exc(ctx, &has_exc, &first_exc);
        }
    }

cleanup:
    JS_FreeValue(ctx, noop);
    for (b = 0; b < ntasks; b++) {
        JS_FreeValue(ctx, slots[b].fit_prom);
        JS_FreeValue(ctx, slots[b].pred_prom);
        JS_FreeValue(ctx, slots[b].pred);
        JS_FreeValue(ctx, slots[b].Xtr);
        JS_FreeValue(ctx, slots[b].ytr);
        JS_FreeValue(ctx, slots[b].Xte);
        JS_FreeValue(ctx, slots[b].yte);
        JS_FreeValue(ctx, slots[b].fit);
        JS_FreeValue(ctx, slots[b].predict);
        JS_FreeValue(ctx, slots[b].model);
    }
    if (slots != stk)
        free(slots);
    if (has_exc == 1) {
        dyn_fiber_onjs();
        JS_Throw(ctx, first_exc);
        return -1;
    }
    return has_exc ? -1 : 0;
}

int dyn_ml_score_fold(JSContext* ctx, JSValueConst factory,
    JSValueConst scorer, const dyn_matrix_t* mx,
    const double* y, const uint32_t* tr, size_t ntr,
    const uint32_t* te, size_t nte, double* out)
{
    dyn_ml_fold_t fold;
    dyn_ml_eval_task_t task;
    fold.tr = (uint32_t*)(uintptr_t)tr;
    fold.ntr = ntr;
    fold.te = (uint32_t*)(uintptr_t)te;
    fold.nte = nte;
    task.fold_idx = 0;
    task.params = JS_UNDEFINED;
    task.score_out = out;
    return dyn_ml_eval_batch(ctx, factory, 0, scorer, JS_UNDEFINED, mx, y,
        &fold, &task, 1u, NULL, 1u);
}

#endif
