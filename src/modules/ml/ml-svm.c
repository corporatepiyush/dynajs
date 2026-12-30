#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

#define DYN_SVM_KCACHE_BYTES ((size_t)64 << 20)

static const char* const ml_svm_keys[] = { "kernel", "C", "gamma", "coef0",
    "tol", "degree", "maxIter" };

JSValue dyn_svm_ctor(JSContext* ctx, JSValueConst new_target, int argc,
    JSValueConst* argv)
{
    dyn_svm_t* m;
    dyn_svm_kernel_t kern = DYN_SVM_RBF;
    double C = 1.0, gamma = 0.0, coef0 = 0.0, tol = 1e-3;
    size_t max_iter = 1000, degree_holder = 3;

    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValueConst o = argv[0];
        if (dyn_opts_strict(ctx, o, ml_svm_keys, 7))
            return JS_EXCEPTION;
        JSValue kv = JS_GetPropertyStr(ctx, o, "kernel");
        if (JS_IsException(kv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(kv)) {
            const char* k = dyn_nat_cstring_nonul(ctx, kv, "kernel");
            JS_FreeValue(ctx, kv);
            if (!k)
                return JS_EXCEPTION;
            if (!strcmp(k, "linear"))
                kern = DYN_SVM_LINEAR;
            else if (!strcmp(k, "rbf"))
                kern = DYN_SVM_RBF;
            else if (!strcmp(k, "poly"))
                kern = DYN_SVM_POLY;
            else {
                JS_FreeCString(ctx, k);
                return JS_ThrowTypeError(ctx,
                    "dyna:ml kernel must be \"linear\", \"rbf\" or \"poly\"");
            }
            JS_FreeCString(ctx, k);
        } else {
            JS_FreeValue(ctx, kv);
        }
        if (dyn_opt_double(ctx, o, "C", &C, 1e-12, 1e12) || dyn_opt_double(ctx, o, "gamma", &gamma, 0.0, 1e12) || dyn_opt_double(ctx, o, "coef0", &coef0, -1e12, 1e12) || dyn_opt_double(ctx, o, "tol", &tol, 1e-15, 1.0) || dyn_opt_size(ctx, o, "degree", &degree_holder, 1) || dyn_opt_size(ctx, o, "maxIter", &max_iter, 1))
            return JS_EXCEPTION;
    } else if (argc > 0 && !JS_IsUndefined(argv[0])) {
        return JS_ThrowTypeError(ctx, "dyna:ml expected an options object");
    }
    if (degree_holder > 1000)
        return JS_ThrowRangeError(ctx, "dyna:ml degree must be at most 1000");
    if (max_iter > DYN_ML_MAX_ITERS)
        return JS_ThrowRangeError(ctx, "dyna:ml maxIter must be at most %u",
            (unsigned)DYN_ML_MAX_ITERS);
    m = (dyn_svm_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->kernel = kern;
    m->C = C;
    m->gamma = gamma;
    m->coef0 = coef0;
    m->degree = (int)degree_holder;
    m->tol = tol;
    m->max_iter = max_iter;
    return dyn_res_wrap(ctx, new_target, dyn_svm_class_id, m, dyn_svm_dispose);
}

static inline double svm_powi(double base, int deg)
{
    double r = 1.0;
    unsigned e = (unsigned)deg;
    while (e > 0u) {
        if (e & 1u)
            r *= base;
        e >>= 1u;
        if (e)
            base *= base;
    }
    return r;
}

static inline double dyn_svm_k(const dyn_svm_t* m, const double* a, const double* b,
    size_t d, double gamma)
{
    switch ((int)(m->kernel)) {
    case DYN_SVM_LINEAR:
        return dyn_ml_dot(a, b, d);
    case DYN_SVM_POLY:
        return svm_powi(gamma * dyn_ml_dot(a, b, d) + m->coef0, m->degree);
    default:
        return exp(-gamma * dyn_ml_sqdist(a, b, d));
    }
}

/* Contiguous clock-eviction kernel row cache (zero per-row malloc fragmentation) */
typedef struct {
    const dyn_svm_t* m;
    const double* X;
    size_t rows, cols;
    double gamma;
    // n_slots * rows
    double* slab;
    // rows: slot index or -1
    int32_t* row_to_slot;
    // n_slots: row index or -1
    int32_t* slot_to_row;
    // n_slots
    uint8_t* used;
    size_t n_slots;
    size_t next_free;
    size_t clock_hand;
} svm_kcache_t;

static int svm_kcache_init(svm_kcache_t* kc, const dyn_svm_t* m, const double* X,
    size_t rows, size_t cols, double gamma, size_t budget_bytes)
{
    size_t row_bytes = rows * sizeof(double);
    size_t slots = row_bytes ? (budget_bytes / row_bytes) : 0u;
    size_t i;

    memset(kc, 0, sizeof(*kc));
    kc->m = m;
    kc->X = X;
    kc->rows = rows;
    kc->cols = cols;
    kc->gamma = gamma;
    if (slots > rows)
        slots = rows;
    if (slots < 2u)
        // always at least 2 slots for Ki and Kj simultaneously
        slots = 2u;
    kc->slab = (double*)malloc(dyn_sat_mul3(slots, rows, sizeof(double)));
    kc->row_to_slot = (int32_t*)malloc(rows * sizeof(int32_t));
    kc->slot_to_row = (int32_t*)malloc(slots * sizeof(int32_t));
    kc->used = (uint8_t*)calloc(slots, 1u);
    if (!kc->slab || !kc->row_to_slot || !kc->slot_to_row || !kc->used) {
        free(kc->slab);
        free(kc->row_to_slot);
        free(kc->slot_to_row);
        free(kc->used);
        memset(kc, 0, sizeof(*kc));
        return -1;
    }
    kc->n_slots = slots;
    for (i = 0; i < rows; i++)
        kc->row_to_slot[i] = -1;
    for (i = 0; i < slots; i++)
        kc->slot_to_row[i] = -1;
    return 0;
}

static void svm_kcache_free(svm_kcache_t* kc)
{
    free(kc->slab);
    free(kc->row_to_slot);
    free(kc->slot_to_row);
    free(kc->used);
    memset(kc, 0, sizeof(*kc));
}

static int svm_krow_compute(const dyn_svm_t* m, const double* X, size_t rows,
    size_t cols, double gamma, size_t i, double* out)
{
    const double* xi = X + i * cols;
    size_t s = 0;

    if (m->kernel == DYN_SVM_LINEAR) {
        for (; s + 4u <= rows; s += 4u) {
            const double* x0 = X + s * cols;
            mlk_dot4(x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, xi, cols, out + s);
        }
        for (; s < rows; s++)
            out[s] = dyn_ml_dot(xi, X + s * cols, cols);
    } else if (m->kernel == DYN_SVM_RBF) {
        double ng = -gamma;
        for (; s + 4u <= rows; s += 4u) {
            double d4[4];
            const double* x0 = X + s * cols;
            mlk_sqdist4(xi, x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, cols, d4);
            out[s] = exp(ng * d4[0]);
            out[s + 1u] = exp(ng * d4[1]);
            out[s + 2u] = exp(ng * d4[2]);
            out[s + 3u] = exp(ng * d4[3]);
        }
        for (; s < rows; s++)
            out[s] = exp(ng * dyn_ml_sqdist(xi, X + s * cols, cols));
    } else {
        double c0 = m->coef0;
        int deg = m->degree;
        for (; s + 4u <= rows; s += 4u) {
            double d4[4];
            const double* x0 = X + s * cols;
            mlk_dot4(x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, xi, cols, d4);
            out[s] = svm_powi(gamma * d4[0] + c0, deg);
            out[s + 1u] = svm_powi(gamma * d4[1] + c0, deg);
            out[s + 2u] = svm_powi(gamma * d4[2] + c0, deg);
            out[s + 3u] = svm_powi(gamma * d4[3] + c0, deg);
            if (!isfinite(out[s]) || !isfinite(out[s + 1u])
                || !isfinite(out[s + 2u]) || !isfinite(out[s + 3u]))
                return -1;
        }
        for (; s < rows; s++) {
            out[s] = svm_powi(gamma * dyn_ml_dot(xi, X + s * cols, cols) + c0, deg);
            if (!isfinite(out[s]))
                return -1;
        }
    }
    return 0;
}

static const double* svm_kcache_get(svm_kcache_t* kc, size_t i, int32_t pin_slot)
{
    int32_t sl = kc->row_to_slot[i];
    if (sl >= 0) {
        kc->used[sl] = 1u;
        return kc->slab + (size_t)sl * kc->rows;
    }
    if (kc->next_free < kc->n_slots) {
        sl = (int32_t)kc->next_free++;
    } else {
        for (;;) {
            size_t h = kc->clock_hand;
            kc->clock_hand = (h + 1u < kc->n_slots) ? (h + 1u) : 0u;
            if ((int32_t)h == pin_slot)
                continue;
            if (kc->used[h]) {
                kc->used[h] = 0u;
            } else {
                sl = (int32_t)h;
                break;
            }
        }
        if (kc->slot_to_row[sl] >= 0)
            kc->row_to_slot[kc->slot_to_row[sl]] = -1;
    }
    kc->slot_to_row[sl] = (int32_t)i;
    kc->row_to_slot[i] = sl;
    kc->used[sl] = 1u;
    {
        double* dst = kc->slab + (size_t)sl * kc->rows;
        if (svm_krow_compute(kc->m, kc->X, kc->rows, kc->cols, kc->gamma, i, dst) != 0) {
            kc->row_to_slot[i] = -1;
            kc->slot_to_row[sl] = -1;
            return NULL;
        }
        return dst;
    }
}

/* Error codes returned by worker-safe binary SMO solver (no QuickJS calls inside!) */
enum {
    SVM_RC_OK = 0,
    SVM_RC_NOMEM = -1,
    SVM_RC_OVERFLOW = -2,
    SVM_RC_INTR = -3
};

/* Fan-Chen-Lin WSS1/WSS2 exact second-order SMO solver (deterministic, thread-safe) */
static int dyn_svm_train_bin_core(const dyn_svm_t* m, const double* X,
    const double* yb, size_t rows, size_t cols,
    double gamma, size_t cache_bytes, int check_cancel,
    dyn_svm_bin_t* out)
{
    double *alpha = NULL, *f = NULL, *Qd = NULL;
    svm_kcache_t kc;
    double C = m->C, tol = m->tol, b = 0.0;
    size_t step, max_steps, i, nsv;
    int rc = SVM_RC_NOMEM;

    memset(&kc, 0, sizeof(kc));
    alpha = (double*)calloc(rows, sizeof(double));
    f = (double*)calloc(rows, sizeof(double));
    Qd = (double*)malloc(rows * sizeof(double));
    if (!alpha || !f || !Qd)
        goto done;

    for (i = 0; i < rows; i++) {
        Qd[i] = (m->kernel == DYN_SVM_RBF)
            ? 1.0
            : dyn_svm_k(m, X + i * cols, X + i * cols, cols, gamma);
        if (!isfinite(Qd[i])) {
            rc = SVM_RC_OVERFLOW;
            goto done;
        }
    }

    if (svm_kcache_init(&kc, m, X, rows, cols, gamma, cache_bytes) != 0)
        goto done;

    max_steps = (m->max_iter <= SIZE_MAX / (rows ? rows : 1u))
        ? (m->max_iter * rows)
        : (SIZE_MAX / 2u);
    if (max_steps < 1000u && m->max_iter >= 100u)
        max_steps = 1000u;

    for (step = 0; step < max_steps; step++) {
        double Gmax = -HUGE_VAL;
        double Gmin = HUGE_VAL;
        size_t best_i = SIZE_MAX;
        size_t best_j = SIZE_MAX;
        double best_obj = -1.0;
        const double *Ki, *Kj;
        int32_t pin_i;
        double yi, yj, mi, mj, a_val, delta, max_di, max_dj;

        if (check_cancel && (step & 63u) == 0u && dyn_fiber_cancel_state() > 0) {
            rc = SVM_RC_INTR;
            goto done;
        }

        /* WSS1: select i in I_up maximizing m_i = y_i - f_i */
        for (i = 0; i < rows; i++) {
            double y_i = yb[i];
            double ai = alpha[i];
            if ((y_i > 0.0 && ai < C) || (y_i < 0.0 && ai > 0.0)) {
                double m_i = y_i - f[i];
                if (m_i > Gmax) {
                    Gmax = m_i;
                    best_i = i;
                }
            }
        }
        if (best_i == SIZE_MAX)
            break;

        Ki = svm_kcache_get(&kc, best_i, -1);
        if (!Ki) {
            rc = SVM_RC_OVERFLOW;
            goto done;
        }
        pin_i = kc.row_to_slot[best_i];

        /* WSS2: select j in I_low maximizing (Gmax - m_j)^2 / (Qii + Qjj - 2 Kij) */
        {
            double Qii = Qd[best_i];
            for (i = 0; i < rows; i++) {
                double y_t = yb[i];
                double at = alpha[i];
                if ((y_t > 0.0 && at > 0.0) || (y_t < 0.0 && at < C)) {
                    double m_t = y_t - f[i];
                    if (m_t < Gmin)
                        Gmin = m_t;
                    if (Gmax - m_t > 0.0) {
                        double b_val = Gmax - m_t;
                        double quad = Qii + Qd[i] - 2.0 * Ki[i];
                        double obj;
                        if (!(quad > 1e-12))
                            quad = 1e-12;
                        obj = (b_val * b_val) / quad;
                        if (obj > best_obj) {
                            best_obj = obj;
                            best_j = i;
                        }
                    }
                }
            }
        }

        if (Gmax - Gmin < tol || best_j == SIZE_MAX || best_j == best_i)
            break;

        Kj = svm_kcache_get(&kc, best_j, pin_i);
        if (!Kj) {
            rc = SVM_RC_OVERFLOW;
            goto done;
        }

        yi = yb[best_i];
        yj = yb[best_j];
        mi = yi - f[best_i];
        mj = yj - f[best_j];
        a_val = Qd[best_i] + Qd[best_j] - 2.0 * Ki[best_j];
        if (!isfinite(a_val)) {
            rc = SVM_RC_OVERFLOW;
            goto done;
        }
        if (!(a_val > 1e-12))
            a_val = 1e-12;

        delta = (mi - mj) / a_val;
        max_di = (yi > 0.0) ? (C - alpha[best_i]) : alpha[best_i];
        max_dj = (yj > 0.0) ? alpha[best_j] : (C - alpha[best_j]);
        if (delta > max_di)
            delta = max_di;
        if (delta > max_dj)
            delta = max_dj;
        if (!(delta > 1e-15))
            break;

        alpha[best_i] += yi * delta;
        alpha[best_j] -= yj * delta;
        if (alpha[best_i] < 0.0)
            alpha[best_i] = 0.0;
        else if (alpha[best_i] > C)
            alpha[best_i] = C;
        if (alpha[best_j] < 0.0)
            alpha[best_j] = 0.0;
        else if (alpha[best_j] > C)
            alpha[best_j] = C;

        /* Vectorized SIMD update: f[s] += delta * Ki[s] - delta * Kj[s] */
        mlk_rank2_row(f, -delta, Ki, delta, Kj, rows);
    }

    /* Compute exact LIBSVM bias b */
    {
        double sum_free = 0.0;
        size_t n_free = 0;
        double lb = -HUGE_VAL, ub = HUGE_VAL;
        for (i = 0; i < rows; i++) {
            double ai = alpha[i];
            double mi = yb[i] - f[i];
            if (ai > 1e-12 && ai < C - 1e-12) {
                sum_free += mi;
                n_free++;
            } else {
                if ((yb[i] > 0.0 && ai <= 1e-12) || (yb[i] < 0.0 && ai >= C - 1e-12)) {
                    if (mi > lb)
                        lb = mi;
                }
                if ((yb[i] > 0.0 && ai >= C - 1e-12) || (yb[i] < 0.0 && ai <= 1e-12)) {
                    if (mi < ub)
                        ub = mi;
                }
            }
        }
        if (n_free > 0u)
            b = sum_free / (double)n_free;
        else if (isfinite(lb) && isfinite(ub))
            b = 0.5 * (lb + ub);
        else
            b = 0.0;
    }

    nsv = 0;
    for (i = 0; i < rows; i++)
        if (alpha[i] > 1e-12)
            nsv++;
    out->alpha = (double*)malloc((nsv ? nsv : 1u) * sizeof(double));
    out->sv = (double*)malloc(dyn_sat_mul(nsv ? dyn_sat_mul(nsv, cols) : 1u, sizeof(double)));
    if (!out->alpha || !out->sv) {
        free(out->alpha);
        free(out->sv);
        out->alpha = NULL;
        out->sv = NULL;
        rc = SVM_RC_NOMEM;
        goto done;
    }
    nsv = 0;
    for (i = 0; i < rows; i++) {
        if (!(alpha[i] > 1e-12))
            continue;
        out->alpha[nsv] = alpha[i] * yb[i];
        memcpy(out->sv + nsv * cols, X + i * cols, cols * sizeof(double));
        nsv++;
    }
    out->n_sv = nsv;
    out->b = b;
    rc = SVM_RC_OK;
done:
    svm_kcache_free(&kc);
    free(alpha);
    free(f);
    free(Qd);
    return rc;
}

typedef struct {
    const dyn_svm_t* m;
    const double* X;
    const double* y;
    const double* classes;
    dyn_svm_bin_t* bin;
    int* rc_arr;
    size_t rows, cols, nc, nb;
    double gamma;
    size_t cache_per_worker;
} svm_ovr_par_t;

static void svm_ovr_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const svm_ovr_par_t* p = (const svm_ovr_par_t*)arg;
    double* yb = (double*)malloc(p->rows * sizeof(double));
    size_t k, i;

    (void)bar;
    if (!yb) {
        for (k = (size_t)worker; k < p->nb; k += (size_t)nworkers)
            p->rc_arr[k] = SVM_RC_NOMEM;
        return;
    }
    for (k = (size_t)worker; k < p->nb; k += (size_t)nworkers) {
        double pos = (p->nc == 2u) ? p->classes[1] : p->classes[k];
        for (i = 0; i < p->rows; i++)
            yb[i] = (p->y[i] == pos) ? 1.0 : -1.0;
        p->rc_arr[k] = dyn_svm_train_bin_core(p->m, p->X, yb, p->rows, p->cols,
            p->gamma, p->cache_per_worker, worker == 0u, &p->bin[k]);
    }
    free(yb);
}

static int dyn_svm_learn(JSContext* ctx, dyn_svm_t* m, const double* X,
    const double* y, size_t rows, size_t cols)
{
    double* classes = NULL;
    dyn_svm_bin_t* bin = NULL;
    int* rc_arr = NULL;
    size_t nc, nb, k;
    double gamma;
    int rc = -1;

    nc = dyn_ml_classes(ctx, y, rows, &classes);
    if (nc == 0)
        return -1;
    if (nc < 2) {
        free(classes);
        JS_ThrowRangeError(ctx, "ml.fit: SVC needs at least two classes");
        return -1;
    }
    if (nc > 256) {
        free(classes);
        JS_ThrowRangeError(ctx, "ml.fit: SVC supports at most 256 classes, found %u",
            (unsigned)nc);
        return -1;
    }
    gamma = (m->gamma > 0.0) ? m->gamma : 1.0 / (double)cols;
    nb = (nc == 2u) ? 1u : nc;
    bin = (dyn_svm_bin_t*)calloc(nb, sizeof(*bin));
    rc_arr = (int*)calloc(nb, sizeof(int));
    if (!bin || !rc_arr) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    m->cols = cols;

    /* Train OvR binary SVMs in parallel across workers */
    {
        unsigned nw = (nb > 1u) ? mlk_par_plan(nb, 1u, 16u) : 1u;
        svm_ovr_par_t sp;
        sp.m = m;
        sp.X = X;
        sp.y = y;
        sp.classes = classes;
        sp.bin = bin;
        sp.rc_arr = rc_arr;
        sp.rows = rows;
        sp.cols = cols;
        sp.nc = nc;
        sp.nb = nb;
        sp.gamma = gamma;
        sp.cache_per_worker = DYN_SVM_KCACHE_BYTES / (size_t)(nw ? nw : 1u);
        mlk_par_run(nw, svm_ovr_worker, &sp);
    }

    for (k = 0; k < nb; k++) {
        if (rc_arr[k] != SVM_RC_OK) {
            if (rc_arr[k] == SVM_RC_OVERFLOW) {
                JS_ThrowRangeError(ctx,
                    "ml.fit: polynomial kernel overflowed; scale X or lower degree");
            } else if (rc_arr[k] == SVM_RC_INTR) {
                if (!JS_CheckInterrupt(ctx))
                    JS_ThrowInternalError(ctx, "interrupted");
            } else {
                JS_ThrowOutOfMemory(ctx);
            }
            goto done;
        }
    }

    if (m->bin) {
        for (k = 0; k < m->n_bin; k++) {
            free(m->bin[k].alpha);
            free(m->bin[k].sv);
        }
        free(m->bin);
    }
    free(m->classes);
    m->bin = bin;
    m->n_bin = nb;
    m->classes = classes;
    m->n_classes = nc;
    m->gamma = gamma;
    m->fitted = 1;
    bin = NULL;
    classes = NULL;
    rc = 0;
done:
    if (bin) {
        for (k = 0; k < nb; k++) {
            free(bin[k].alpha);
            free(bin[k].sv);
        }
        free(bin);
    }
    free(classes);
    free(rc_arr);
    return rc;
}

JSValue dyn_svm_fit(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    if (dyn_ml_reject_weights(ctx, argc, argv, 2, "SVC"))
        return JS_EXCEPTION;
    dyn_svm_t* m;
    dyn_matrix_t mx = { 0 };
    double* y = NULL;
    JSValueConst rows_arg, cols_arg;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.fit: fit(X, y) requires two arguments");
    rows_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    cols_arg = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (dyn_ml_ingest_Xy_no_w(ctx, argv[0], argv[1], rows_arg, cols_arg,
            &mx, &y))
        return JS_EXCEPTION;
    m = (dyn_svm_t*)dyn_res_native(ctx, this_val, dyn_svm_class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        free(y);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    if (dyn_svm_learn(ctx, m, mx.data, y, mx.rows, mx.cols)) {
        dyn_matrix_free(&mx);
        free(y);
        return JS_EXCEPTION;
    }
    dyn_matrix_free(&mx);
    free(y);
    return JS_DupValue(ctx, this_val);
}

static double dyn_svm_decide_row(const dyn_svm_t* m, const dyn_svm_bin_t* bin,
    const double* x, double gamma)
{
    double s = bin->b;
    size_t n = bin->n_sv, cols = m->cols, i = 0;

    if (m->kernel == DYN_SVM_RBF) {
        double ng = -gamma;
        for (; i + 4u <= n; i += 4u) {
            double d4[4];
            const double* sv0 = bin->sv + i * cols;
            mlk_sqdist4(x, sv0, sv0 + cols, sv0 + 2u * cols, sv0 + 3u * cols, cols, d4);
            s += bin->alpha[i] * exp(ng * d4[0])
                + bin->alpha[i + 1u] * exp(ng * d4[1])
                + bin->alpha[i + 2u] * exp(ng * d4[2])
                + bin->alpha[i + 3u] * exp(ng * d4[3]);
        }
        for (; i < n; i++)
            s += bin->alpha[i] * exp(ng * dyn_ml_sqdist(bin->sv + i * cols, x, cols));
    } else if (m->kernel == DYN_SVM_POLY) {
        double c0 = m->coef0;
        int deg = m->degree;
        for (; i + 4u <= n; i += 4u) {
            double d4[4];
            const double* sv0 = bin->sv + i * cols;
            mlk_dot4(sv0, sv0 + cols, sv0 + 2u * cols, sv0 + 3u * cols, x, cols, d4);
            s += bin->alpha[i] * svm_powi(gamma * d4[0] + c0, deg)
                + bin->alpha[i + 1u] * svm_powi(gamma * d4[1] + c0, deg)
                + bin->alpha[i + 2u] * svm_powi(gamma * d4[2] + c0, deg)
                + bin->alpha[i + 3u] * svm_powi(gamma * d4[3] + c0, deg);
        }
        for (; i < n; i++)
            s += bin->alpha[i] * svm_powi(gamma * dyn_ml_dot(bin->sv + i * cols, x, cols) + c0, deg);
    } else {
        for (; i + 4u <= n; i += 4u) {
            double d4[4];
            const double* sv0 = bin->sv + i * cols;
            mlk_dot4(sv0, sv0 + cols, sv0 + 2u * cols, sv0 + 3u * cols, x, cols, d4);
            s += bin->alpha[i] * d4[0] + bin->alpha[i + 1u] * d4[1]
                + bin->alpha[i + 2u] * d4[2] + bin->alpha[i + 3u] * d4[3];
        }
        for (; i < n; i++)
            s += bin->alpha[i] * dyn_ml_dot(bin->sv + i * cols, x, cols);
    }
    return s;
}

typedef struct {
    const dyn_svm_t* m;
    const double* X;
    // nb * cols when linear kernel
    const double* lin_w;
    double* out;
    size_t rows;
    size_t ocols;
    int decision;
    int overflow[64];
} svm_pred_par_t;

static void svm_pred_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    svm_pred_par_t* p = (svm_pred_par_t*)arg;
    const dyn_svm_t* m = p->m;
    const double* X = p->X;
    double* out = p->out;
    size_t cols = m->cols, nb = m->n_bin, ocols = p->ocols;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, k;

    (void)bar;
    p->overflow[worker] = 0;

    /* Fast path: collapsed weight vector w_k = sum_s alpha_s * sv_s for linear SVC */
    if (p->lin_w) {
        const double* lw = p->lin_w;
        if (nb == 1u) {
            double b0 = m->bin[0].b;
            i = i0;
            for (; i + 4u <= i1; i += 4u) {
                double d4[4];
                size_t r;
                mlk_dot4(X + i * cols, X + (i + 1u) * cols,
                    X + (i + 2u) * cols, X + (i + 3u) * cols,
                    lw, cols, d4);
                for (r = 0; r < 4u; r++) {
                    double dv = b0 + d4[r];
                    if (!isfinite(dv)) {
                        p->overflow[worker] = 1;
                        return;
                    }
                    out[i + r] = p->decision ? dv : ((dv >= 0.0) ? m->classes[1] : m->classes[0]);
                }
            }
            for (; i < i1; i++) {
                double dv = b0 + dyn_ml_dot(lw, X + i * cols, cols);
                if (!isfinite(dv)) {
                    p->overflow[worker] = 1;
                    return;
                }
                out[i] = p->decision ? dv : ((dv >= 0.0) ? m->classes[1] : m->classes[0]);
            }
            return;
        }
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            if (p->decision) {
                for (k = 0; k < nb; k++) {
                    double dv = m->bin[k].b + dyn_ml_dot(lw + k * cols, xi, cols);
                    if (!isfinite(dv)) {
                        p->overflow[worker] = 1;
                        return;
                    }
                    out[i * ocols + k] = dv;
                }
            } else {
                double best = -HUGE_VAL;
                size_t bestk = 0;
                for (k = 0; k < nb; k++) {
                    double dv = m->bin[k].b + dyn_ml_dot(lw + k * cols, xi, cols);
                    if (!isfinite(dv)) {
                        p->overflow[worker] = 1;
                        return;
                    }
                    if (dv > best) {
                        best = dv;
                        bestk = k;
                    }
                }
                out[i] = m->classes[bestk];
            }
        }
        return;
    }

    /* Non-linear RBF/Poly path with 4-way SIMD SV evaluation */
    for (i = i0; i < i1; i++) {
        const double* xi = X + i * cols;
        if (p->decision) {
            for (k = 0; k < nb; k++) {
                double dv = dyn_svm_decide_row(m, &m->bin[k], xi, m->gamma);
                if (!isfinite(dv)) {
                    p->overflow[worker] = 1;
                    return;
                }
                out[i * ocols + k] = dv;
            }
        } else if (nb == 1u) {
            double d0 = dyn_svm_decide_row(m, &m->bin[0], xi, m->gamma);
            if (!isfinite(d0)) {
                p->overflow[worker] = 1;
                return;
            }
            out[i] = (d0 >= 0.0) ? m->classes[1] : m->classes[0];
        } else {
            double best = -HUGE_VAL;
            size_t bestk = 0;
            for (k = 0; k < nb; k++) {
                double d = dyn_svm_decide_row(m, &m->bin[k], xi, m->gamma);
                if (!isfinite(d)) {
                    p->overflow[worker] = 1;
                    return;
                }
                if (d > best) {
                    best = d;
                    bestk = k;
                }
            }
            out[i] = m->classes[bestk];
        }
    }
}

static JSValue dyn_svm_predict_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int decision,
    int into)
{
    dyn_svm_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    dyn_ml_row_src rs = { 0 };
    double *out = NULL, *lin_w = NULL;
    size_t rows, i, k, ocols;
    int flat, as_f64 = 0, ovf = 0;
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
    m = (dyn_svm_t*)dyn_res_native(ctx, this_val, dyn_svm_class_id);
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
    flat = !S && mx.flat;
    ocols = decision ? m->n_bin : 1u;
    if (rows > (SIZE_MAX / sizeof(double)) / ocols) {
        dyn_matrix_free(&mx);
        return JS_ThrowRangeError(ctx, "ml.predict: data too large for SVC predict");
    }
    if (into) {
        if (decision) {
            dyn_matrix_free(&mx);
            return JS_ThrowTypeError(ctx,
                "ml.decisionInto: not provided; read decisionFunction's output "
                "columns from predict/predictInto instead");
        }
        if (dyn_ml_bind_out(ctx, argv[0], rows, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        size_t out_n = rows * ocols;
        out = (double*)malloc((out_n != 0 ? out_n : 1u) * sizeof(double));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();

    /* Collapse linear kernel support vectors into w_k[cols] once */
    if (m->kernel == DYN_SVM_LINEAR) {
        lin_w = (double*)calloc(dyn_sat_mul(m->n_bin, m->cols), sizeof(double));
        if (lin_w) {
            for (k = 0; k < m->n_bin; k++) {
                const dyn_svm_bin_t* bk = &m->bin[k];
                double* wk = lin_w + k * m->cols;
                size_t s;
                for (s = 0; s < bk->n_sv; s++)
                    dyn_ml_axpy(wk, bk->alpha[s], bk->sv + s * m->cols, m->cols);
            }
        }
    }

    if (!S) {
        svm_pred_par_t p;
        size_t tot_sv = 0;
        size_t work;
        unsigned nw, tw;
        for (k = 0; k < m->n_bin; k++)
            tot_sv += m->bin[k].n_sv;
        work = lin_w ? (rows * m->n_bin * m->cols)
                     : (rows * (tot_sv ? tot_sv : 1u) * m->cols);
        nw = (work >= 32768u && rows >= 64u) ? mlk_par_plan(rows, 64u, 64u) : 1u;
        if (nw > 64u)
            nw = 64u;
        p.m = m;
        p.X = mx.data;
        p.lin_w = lin_w;
        p.out = out;
        p.rows = rows;
        p.ocols = ocols;
        p.decision = decision;
        nw = mlk_par_run(nw, svm_pred_worker, &p);
        for (tw = 0u; tw < nw; tw++)
            if (p.overflow[tw])
                ovf = 1;
    } else {
        if (dyn_ml_row_src_init(ctx, &rs, &mx, S)) {
            free(lin_w);
            if (!into)
                free(out);
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        for (i = 0; i < rows && !ovf; i++) {
            const double* xi = dyn_ml_row_at(&rs, i);
            if (decision) {
                for (k = 0; k < m->n_bin; k++) {
                    double dv = lin_w
                        ? (m->bin[k].b + dyn_ml_dot(lin_w + k * m->cols, xi, m->cols))
                        : dyn_svm_decide_row(m, &m->bin[k], xi, m->gamma);
                    if (!isfinite(dv)) {
                        ovf = 1;
                        break;
                    }
                    out[i * ocols + k] = dv;
                }
            } else if (m->n_bin == 1u) {
                double d0 = lin_w
                    ? (m->bin[0].b + dyn_ml_dot(lin_w, xi, m->cols))
                    : dyn_svm_decide_row(m, &m->bin[0], xi, m->gamma);
                if (!isfinite(d0)) {
                    ovf = 1;
                    break;
                }
                out[i] = (d0 >= 0.0) ? m->classes[1] : m->classes[0];
            } else {
                double best = -HUGE_VAL;
                size_t bestk = 0;
                for (k = 0; k < m->n_bin; k++) {
                    double d = lin_w
                        ? (m->bin[k].b + dyn_ml_dot(lin_w + k * m->cols, xi, m->cols))
                        : dyn_svm_decide_row(m, &m->bin[k], xi, m->gamma);
                    if (!isfinite(d)) {
                        ovf = 1;
                        break;
                    }
                    if (d > best) {
                        best = d;
                        bestk = k;
                    }
                }
                out[i] = m->classes[bestk];
            }
        }
        dyn_ml_row_src_free(&rs);
    }

    free(lin_w);
    dyn_matrix_free(&mx);
    if (ovf) {
        if (!into)
            free(out);
        return JS_ThrowRangeError(ctx,
            "ml.predict: polynomial kernel overflowed; scale X or lower degree");
    }
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return (decision && ocols > 1u)
        ? dyn_ml_matrix_to_js_take(ctx, out, rows, ocols, flat)
        : dyn_ml_predict_result_take(ctx, out, rows, as_f64 || (decision && flat));
}

JSValue dyn_svm_predict(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_svm_predict_impl(ctx, t, argc, argv, 0, 0);
}

JSValue dyn_svm_decision(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_svm_predict_impl(ctx, t, argc, argv, 1, 0);
}

JSValue dyn_svm_predict_into(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_svm_predict_impl(ctx, t, argc, argv, 0, 1);
}

JSValue dyn_svm_nsv(JSContext* ctx, JSValueConst this_val)
{
    dyn_svm_t* m = (dyn_svm_t*)dyn_res_native(ctx, this_val, dyn_svm_class_id);
    size_t k, tot = 0;
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewInt32(ctx, 0);
    for (k = 0; k < m->n_bin; k++)
        tot += m->bin[k].n_sv;
    return JS_NewInt64(ctx, (int64_t)tot);
}

JSValue dyn_svm_classes_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_svm_t* m = (dyn_svm_t*)dyn_res_native(ctx, this_val, dyn_svm_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    return dyn_ml_doubles_to_js(ctx, m->classes, m->n_classes);
}

#endif
