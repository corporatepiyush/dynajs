#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

static JSValue dyn_knn_new(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv,
    JSClassID class_id, int regressor)
{
    dyn_knn_t* m;
    int64_t k = 5;
    int weighted = 0;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt64(ctx, &k, argv[0]))
            return JS_EXCEPTION;
        if (k <= 0)
            return JS_ThrowRangeError(ctx, "dyna:ml k must be positive");
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        const char* w = dyn_nat_cstring_nonul(ctx, argv[1], "weights");
        if (!w)
            return JS_EXCEPTION;
        if (!strcmp(w, "distance"))
            weighted = 1;
        else if (strcmp(w, "uniform")) {
            JS_FreeCString(ctx, w);
            return JS_ThrowTypeError(ctx,
                "dyna:ml weights must be \"uniform\" or \"distance\"");
        }
        JS_FreeCString(ctx, w);
    }
    m = (dyn_knn_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->k = (size_t)k;
    m->weighted = weighted;
    m->regressor = regressor;
    return dyn_res_wrap(ctx, new_target, class_id, m, dyn_knn_dispose);
}

JSValue dyn_knn_clf_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    return dyn_knn_new(ctx, new_target, argc, argv, dyn_knn_clf_class_id, 0);
}

JSValue dyn_knn_reg_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    return dyn_knn_new(ctx, new_target, argc, argv, dyn_knn_reg_class_id, 1);
}

JSValue dyn_knn_fit_impl(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, JSClassID class_id)
{
    if (dyn_ml_reject_weights(ctx, argc, argv, 2, "KNClassifier/KNRegressor"))
        return JS_EXCEPTION;
    dyn_knn_t* m;
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *Xcopy;
    JSValueConst rows_arg, cols_arg;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.fit: fit(X, y) requires two arguments");
    rows_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    cols_arg = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (dyn_ml_ingest_Xy_no_w(ctx, argv[0], argv[1], rows_arg, cols_arg,
            &mx, &y))
        return JS_EXCEPTION;
    m = (dyn_knn_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        free(y);
        return JS_EXCEPTION;
    }
    if (mx.rows < m->k) {
        dyn_matrix_free(&mx);
        free(y);
        return JS_ThrowRangeError(ctx,
            "ml.fit: fit needs at least k rows (k = %u, rows = %u)",
            (unsigned)m->k, (unsigned)mx.rows);
    }
    dyn_fiber_offload();
    if (mx.owned) {
        /* Transfer ownership of ingested snapshot: eliminates duplicate O(rows*cols) RAM */
        Xcopy = mx.data;
        mx.owned = 0;
        mx.data = NULL;
    } else {
        Xcopy = (double*)malloc(dyn_sat_mul3(mx.rows, mx.cols, sizeof(double)));
        if (!Xcopy) {
            dyn_matrix_free(&mx);
            free(y);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(Xcopy, mx.data, mx.rows * mx.cols * sizeof(double));
    }
    free(m->X);
    free(m->y);
    m->X = Xcopy;
    m->y = y;
    m->rows = mx.rows;
    m->cols = mx.cols;
    m->fitted = 1;
    dyn_matrix_free(&mx);
    return JS_DupValue(ctx, this_val);
}

typedef struct {
    double lab;
    double wt;
} knn_vote_t;

static int knn_vote_cmp(const void* a, const void* b)
{
    double la = ((const knn_vote_t*)a)->lab;
    double lb = ((const knn_vote_t*)b)->lab;
    return (la < lb) ? -1 : (la > lb) ? 1
                                      : 0;
}

static double knn_aggregate(const dyn_knn_t* m, const double* nd,
    const uint32_t* ni, knn_vote_t* vbuf)
{
    size_t k = m->k, a;

    if (m->regressor) {
        double num = 0.0, den = 0.0;
        for (a = 0; a < k; a++) {
            double w = 1.0;
            if (m->weighted) {
                double dist = sqrt(nd[a]);
                if (dist == 0.0)
                    return m->y[ni[a]];
                w = 1.0 / dist;
            }
            num += w * m->y[ni[a]];
            den += w;
        }
        return num / den;
    }

    if (k == 1u)
        return m->y[ni[0]];

    for (a = 0; a < k; a++) {
        vbuf[a].lab = m->y[ni[a]];
        if (!m->weighted) {
            vbuf[a].wt = 1.0;
        } else {
            double dist = sqrt(nd[a]);
            vbuf[a].wt = (dist == 0.0) ? HUGE_VAL : (1.0 / dist);
        }
    }
    /* Sort by ascending label -> O(k log k) voting with exact smallest-label tie break */
    if (k <= 32u) {
        for (a = 1u; a < k; a++) {
            knn_vote_t cur = vbuf[a];
            size_t b = a;
            while (b > 0u && vbuf[b - 1u].lab > cur.lab) {
                vbuf[b] = vbuf[b - 1u];
                b--;
            }
            vbuf[b] = cur;
        }
    } else {
        dyn_ml_isort(vbuf, k, sizeof(*vbuf), knn_vote_cmp);
    }

    {
        double best_label = vbuf[0].lab;
        double best_score = -1.0;
        a = 0;
        while (a < k) {
            double lab = vbuf[a].lab;
            double score = vbuf[a].wt;
            a++;
            while (a < k && vbuf[a].lab == lab) {
                score += vbuf[a].wt;
                a++;
            }
            if (score > best_score) {
                best_score = score;
                best_label = lab;
            }
        }
        return best_label;
    }
}

static inline int knn_loc_worse(double da, uint32_t ia, double db, uint32_t ib)
{
    return (da > db) || (da == db && ia > ib);
}

static inline void knn_loc_ins(double* nd, uint32_t* ni, size_t k,
    double d, uint32_t idx)
{
    size_t p;
    if (!knn_loc_worse(nd[k - 1u], ni[k - 1u], d, idx))
        return;
    for (p = k - 1u; p > 0u && knn_loc_worse(nd[p - 1u], ni[p - 1u], d, idx); p--) {
        nd[p] = nd[p - 1u];
        ni[p] = ni[p - 1u];
    }
    nd[p] = d;
    ni[p] = idx;
}

static inline void knn_loc_heap_push(double* nd, uint32_t* ni, size_t k,
    double d, uint32_t idx)
{
    size_t pos = 0;
    if (!knn_loc_worse(nd[0], ni[0], d, idx))
        return;
    nd[0] = d;
    ni[0] = idx;
    for (;;) {
        size_t l = pos * 2u + 1u;
        size_t r = l + 1u;
        size_t big = pos;
        if (l < k && knn_loc_worse(nd[l], ni[l], nd[big], ni[big]))
            big = l;
        if (r < k && knn_loc_worse(nd[r], ni[r], nd[big], ni[big]))
            big = r;
        if (big == pos)
            break;
        {
            double td = nd[pos];
            uint32_t ti = ni[pos];
            nd[pos] = nd[big];
            ni[pos] = ni[big];
            nd[big] = td;
            ni[big] = ti;
            pos = big;
        }
    }
}

static void knn_loc_heap_sort(double* nd, uint32_t* ni, size_t k)
{
    size_t n;
    for (n = k; n > 1u; n--) {
        double td = nd[0];
        uint32_t ti = ni[0];
        size_t pos = 0;
        nd[0] = nd[n - 1u];
        ni[0] = ni[n - 1u];
        nd[n - 1u] = td;
        ni[n - 1u] = ti;
        for (;;) {
            size_t l = pos * 2u + 1u;
            size_t r = l + 1u;
            size_t big = pos;
            if (l < n - 1u && knn_loc_worse(nd[l], ni[l], nd[big], ni[big]))
                big = l;
            if (r < n - 1u && knn_loc_worse(nd[r], ni[r], nd[big], ni[big]))
                big = r;
            if (big == pos)
                break;
            td = nd[pos];
            ti = ni[pos];
            nd[pos] = nd[big];
            ni[pos] = ni[big];
            nd[big] = td;
            ni[big] = ti;
            pos = big;
        }
    }
}

static void dyn_knn_brute_row(const dyn_knn_t* m, const double* q,
    double* nd, uint32_t* ni)
{
    size_t k = m->k, cols = m->cols, rows = m->rows, i, j;
    int use_heap = (k > 16u);

    for (j = 0; j < k; j++) {
        nd[j] = HUGE_VAL;
        ni[j] = UINT32_MAX;
    }
    i = 0;
    for (; i + 4u <= rows; i += 4u) {
        double d4[4];
        const double* x0 = m->X + i * cols;
        mlk_sqdist4(q, x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, cols, d4);
        if (use_heap) {
            knn_loc_heap_push(nd, ni, k, d4[0], (uint32_t)i);
            knn_loc_heap_push(nd, ni, k, d4[1], (uint32_t)(i + 1u));
            knn_loc_heap_push(nd, ni, k, d4[2], (uint32_t)(i + 2u));
            knn_loc_heap_push(nd, ni, k, d4[3], (uint32_t)(i + 3u));
        } else {
            knn_loc_ins(nd, ni, k, d4[0], (uint32_t)i);
            knn_loc_ins(nd, ni, k, d4[1], (uint32_t)(i + 1u));
            knn_loc_ins(nd, ni, k, d4[2], (uint32_t)(i + 2u));
            knn_loc_ins(nd, ni, k, d4[3], (uint32_t)(i + 3u));
        }
    }
    for (; i < rows; i++) {
        double d = dyn_ml_sqdist(q, m->X + i * cols, cols);
        if (use_heap)
            knn_loc_heap_push(nd, ni, k, d, (uint32_t)i);
        else
            knn_loc_ins(nd, ni, k, d, (uint32_t)i);
    }
    if (use_heap)
        knn_loc_heap_sort(nd, ni, k);
}

typedef struct {
    const dyn_knn_t* m;
    const mlk_kdtree_t* kdt;
    const double* Q;
    double* out;
    double* nd_slab;
    uint32_t* ni_slab;
    knn_vote_t* v_slab;
    size_t qrows;
} knn_par_t;

static void knn_kdt_or_brute_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const knn_par_t* p = (const knn_par_t*)arg;
    const dyn_knn_t* m = p->m;
    size_t k = m->k, cols = m->cols;
    size_t i0 = (p->qrows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->qrows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double* nd = p->nd_slab + (size_t)worker * k;
    uint32_t* ni = p->ni_slab + (size_t)worker * k;
    knn_vote_t* vb = p->v_slab + (size_t)worker * k;
    size_t i;

    (void)bar;
    for (i = i0; i < i1; i++) {
        const double* q = p->Q + i * cols;
        if (p->kdt)
            mlk_kdtree_knn(p->kdt, q, k, nd, ni);
        else
            dyn_knn_brute_row(m, q, nd, ni);
        p->out[i] = knn_aggregate(m, nd, ni, vb);
    }
}

/* Blocked GEMM distance update for high-D dense queries */
typedef struct {
    const dyn_knn_t* m;
    const double* Q_blk;
    const double* qnorm_blk;
    const double* xnorm_blk;
    // bq x bt containing -2 * Q_blk * X_blk^T
    const double* D;
    // bq x k
    double* nd_blk;
    // bq x k
    uint32_t* ni_blk;
    size_t bq;
    size_t bt;
    size_t t0;
} knn_gemm_upd_t;

static void knn_gemm_upd_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const knn_gemm_upd_t* p = (const knn_gemm_upd_t*)arg;
    const dyn_knn_t* m = p->m;
    size_t k = m->k, cols = m->cols, bq = p->bq, bt = p->bt, t0 = p->t0;
    size_t i0 = (bq * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (bq * (size_t)(worker + 1u)) / (size_t)nworkers;
    int use_heap = (k > 16u);
    size_t i, j;

    (void)bar;
    for (i = i0; i < i1; i++) {
        double qn = p->qnorm_blk[i];
        const double* di = p->D + i * bt;
        double* nd = p->nd_blk + i * k;
        uint32_t* ni = p->ni_blk + i * k;
        const double* qi = p->Q_blk + i * cols;
        double worst = use_heap ? nd[0] : nd[k - 1u];

        for (j = 0; j < bt; j++) {
            double xn = p->xnorm_blk[j];
            double s = qn + xn;
            double d = s + di[j];
            if (d > worst && worst < HUGE_VAL && d > 1e-6 * s)
                continue;
            /* Cancellation guard: exact sqdist when near-zero or non-finite */
            if (!(d > 1e-6 * s) || !isfinite(d))
                d = dyn_ml_sqdist(qi, m->X + (t0 + j) * cols, cols);
            if (use_heap) {
                knn_loc_heap_push(nd, ni, k, d, (uint32_t)(t0 + j));
                worst = nd[0];
            } else {
                knn_loc_ins(nd, ni, k, d, (uint32_t)(t0 + j));
                worst = nd[k - 1u];
            }
        }
    }
}

static int dyn_knn_predict_gemm(const dyn_knn_t* m, const double* Q,
    size_t qrows, double* out)
{
    const size_t BQ = 256u;
    const size_t BT = 1024u;
    size_t cols = m->cols, k = m->k, trows = m->rows;
    double *xnorm = NULL, *qnorm = NULL, *D = NULL, *nd_blk = NULL;
    uint32_t* ni_blk = NULL;
    knn_vote_t* vbuf = NULL;
    size_t i, j, q0, t0;
    int use_heap = (k > 16u);

    xnorm = (double*)malloc(trows * sizeof(double));
    qnorm = (double*)malloc(qrows * sizeof(double));
    D = (double*)malloc(BQ * BT * sizeof(double));
    nd_blk = (double*)malloc(dyn_sat_mul3(BQ, k, sizeof(double)));
    ni_blk = (uint32_t*)malloc(dyn_sat_mul3(BQ, k, sizeof(uint32_t)));
    vbuf = (knn_vote_t*)malloc(k * sizeof(*vbuf));
    if (!xnorm || !qnorm || !D || !nd_blk || !ni_blk || !vbuf) {
        free(xnorm);
        free(qnorm);
        free(D);
        free(nd_blk);
        free(ni_blk);
        free(vbuf);
        return -1;
    }

    for (j = 0; j < trows; j++)
        xnorm[j] = dyn_ml_dot(m->X + j * cols, m->X + j * cols, cols);
    for (i = 0; i < qrows; i++)
        qnorm[i] = dyn_ml_dot(Q + i * cols, Q + i * cols, cols);

    for (q0 = 0; q0 < qrows; q0 += BQ) {
        size_t bq = (qrows - q0 < BQ) ? (qrows - q0) : BQ;
        for (i = 0; i < bq * k; i++) {
            nd_blk[i] = HUGE_VAL;
            ni_blk[i] = UINT32_MAX;
        }
        for (t0 = 0; t0 < trows; t0 += BT) {
            size_t bt = (trows - t0 < BT) ? (trows - t0) : BT;
            knn_gemm_upd_t up;
            unsigned nw;
            mlk_gemm_nt(Q + q0 * cols, cols, m->X + t0 * cols, cols,
                D, bt, bq, bt, cols, -2.0, 0.0);
            nw = (bq * bt >= 16384u && bq >= 32u) ? mlk_par_plan(bq, 32u, 0u) : 1u;
            up.m = m;
            up.Q_blk = Q + q0 * cols;
            up.qnorm_blk = qnorm + q0;
            up.xnorm_blk = xnorm + t0;
            up.D = D;
            up.nd_blk = nd_blk;
            up.ni_blk = ni_blk;
            up.bq = bq;
            up.bt = bt;
            up.t0 = t0;
            mlk_par_run(nw, knn_gemm_upd_worker, &up);
        }
        for (i = 0; i < bq; i++) {
            double* nd = nd_blk + i * k;
            uint32_t* ni = ni_blk + i * k;
            if (use_heap)
                knn_loc_heap_sort(nd, ni, k);
            out[q0 + i] = knn_aggregate(m, nd, ni, vbuf);
        }
    }

    free(xnorm);
    free(qnorm);
    free(D);
    free(nd_blk);
    free(ni_blk);
    free(vbuf);
    return 0;
}

JSValue dyn_knn_predict_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id, int into)
{
    dyn_knn_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    dyn_ml_row_src rs = { 0 };
    double* out = NULL;
    size_t rows, i, k;
    int as_f64 = 0;
    JSValueConst xa, rows_arg, cols_arg;

    dyn_ml_into_args(into, argc, argv, &xa, &rows_arg, &cols_arg);
    if (!into && dyn_ml_parse_as_opt(ctx, argc, argv, 1, &as_f64))
        return JS_EXCEPTION;
    if (JS_GetClassID(xa) == dyn_csr_class_id) {
        S = dyn_ml_as_csr(ctx, xa);
        if (!S)
            return JS_EXCEPTION;
    } else if (dyn_ml_ingest_X(ctx, xa, rows_arg, cols_arg, &mx)) {
        return JS_EXCEPTION;
    }
    if (S ? dyn_ml_check_csr_values_finite(ctx, S)
          : dyn_ml_check_finite_fast(ctx, &mx)) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    m = (dyn_knn_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "predict");
    }
    if ((S ? S->cols : mx.cols) != m->cols) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.predict: X has %llu features, model expects %llu",
            (unsigned long long)(S ? S->cols : mx.cols),
            (unsigned long long)m->cols);
    }
    rows = S ? S->rows : mx.rows;
    k = m->k;
    if (rows > SIZE_MAX / sizeof(double) || k > SIZE_MAX / sizeof(double)
        || k > SIZE_MAX / sizeof(uint32_t) || k > SIZE_MAX / sizeof(knn_vote_t)) {
        dyn_matrix_free(&mx);
        return JS_ThrowRangeError(ctx, "ml.predict: allocation size overflow");
    }
    if (into) {
        if (dyn_ml_bind_out(ctx, argv[0], rows, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        out = (double*)malloc((rows ? rows : 1u) * sizeof(double));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();

    if (!S && m->rows <= (size_t)UINT32_MAX) {
        /* 1. High-D blocked GEMM path (d > 16 and enough work) */
        if (m->cols > MLK_KDT_MAX_DIM && rows >= 16u && m->rows >= 64u) {
            if (dyn_knn_predict_gemm(m, mx.data, rows, out) == 0) {
                dyn_matrix_free(&mx);
                if (into)
                    return JS_NewInt64(ctx, (int64_t)rows);
                return dyn_ml_predict_result_take(ctx, out, rows, as_f64);
            }
        }

        /* 2. Low/Medium-D exact KD-Tree OR SIMD parallel brute force */
        {
            mlk_kdtree_t kdt;
            int have_kdt = 0;
            unsigned nw;
            double* nd_slab = NULL;
            uint32_t* ni_slab = NULL;
            knn_vote_t* v_slab = NULL;

            if (m->cols <= MLK_KDT_MAX_DIM && m->rows >= 128u && rows >= 8u) {
                if (mlk_kdtree_build(&kdt, m->X, m->rows, m->cols) == 0)
                    have_kdt = 1;
            }
            nw = (rows >= 32u && (have_kdt || rows * m->rows * m->cols >= 65536u))
                ? mlk_par_plan(rows, 16u, 64u)
                : 1u;
            if (nw > 64u)
                nw = 64u;
            nd_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(double)));
            ni_slab = (uint32_t*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(uint32_t)));
            v_slab = (knn_vote_t*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(*v_slab)));
            if (!nd_slab || !ni_slab || !v_slab) {
                free(nd_slab);
                free(ni_slab);
                free(v_slab);
                if (have_kdt)
                    mlk_kdtree_free(&kdt);
                if (!into)
                    free(out);
                dyn_matrix_free(&mx);
                return JS_ThrowOutOfMemory(ctx);
            }
            {
                knn_par_t p;
                p.m = m;
                p.kdt = have_kdt ? &kdt : NULL;
                p.Q = mx.data;
                p.out = out;
                p.nd_slab = nd_slab;
                p.ni_slab = ni_slab;
                p.v_slab = v_slab;
                p.qrows = rows;
                mlk_par_run(nw, knn_kdt_or_brute_worker, &p);
            }
            free(nd_slab);
            free(ni_slab);
            free(v_slab);
            if (have_kdt)
                mlk_kdtree_free(&kdt);
            dyn_matrix_free(&mx);
            if (into)
                return JS_NewInt64(ctx, (int64_t)rows);
            return dyn_ml_predict_result_take(ctx, out, rows, as_f64);
        }
    }

    /* Sparse CSR query path */
    {
        double* nd = (double*)malloc(k * sizeof(double));
        uint32_t* ni = (uint32_t*)malloc(k * sizeof(uint32_t));
        knn_vote_t* vb = (knn_vote_t*)malloc(k * sizeof(*vb));
        if (!nd || !ni || !vb || dyn_ml_row_src_init(ctx, &rs, &mx, S)) {
            free(nd);
            free(ni);
            free(vb);
            if (!into)
                free(out);
            dyn_matrix_free(&mx);
            return JS_IsException(JS_UNDEFINED) ? JS_EXCEPTION : JS_ThrowOutOfMemory(ctx);
        }
        for (i = 0; i < rows; i++) {
            const double* q = dyn_ml_row_at(&rs, i);
            dyn_knn_brute_row(m, q, nd, ni);
            out[i] = knn_aggregate(m, nd, ni, vb);
        }
        dyn_ml_row_src_free(&rs);
        free(nd);
        free(ni);
        free(vb);
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return dyn_ml_predict_result_take(ctx, out, rows, as_f64);
}

#endif
