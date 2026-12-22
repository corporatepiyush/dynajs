#define TKO_CAT2(a, b) a##b
#define TKO_CAT(a, b) TKO_CAT2(a, b)
#define TKO_N(x) TKO_CAT(TKO_PFX, x)
#define TKO_AI __attribute__((always_inline)) inline

static TKO_ATTR TKO_AI TKO_V TKO_N(vexp)(TKO_V x)
{
    TKO_V xc = TKO_SELUNORD(x, TKO_SET1(0.0f), TKO_MIN(TKO_MAX(x, TKO_SET1(-88.0f)), TKO_SET1(88.7228394f)));
    TKO_V kf = TKO_RINT(TKO_MUL(xc, TKO_SET1(1.44269504088896341f)));
    TKO_V r = TKO_SUB(xc, TKO_MUL(kf, TKO_SET1(0.693359375f)));
    TKO_V p, y, s1, s2;
    TKO_VI k, k1;
    r = TKO_ADD(r, TKO_MUL(kf, TKO_SET1(2.12194440e-4f)));
    p = TKO_SET1(1.9875691500e-4f);
    p = TKO_FMA(p, r, TKO_SET1(1.3981999507e-3f));
    p = TKO_FMA(p, r, TKO_SET1(8.3334519073e-3f));
    p = TKO_FMA(p, r, TKO_SET1(4.1665795894e-2f));
    p = TKO_FMA(p, r, TKO_SET1(1.6666665459e-1f));
    p = TKO_FMA(p, r, TKO_SET1(5.0000001201e-1f));
    y = TKO_FMA(TKO_MUL(p, r), r, TKO_ADD(r, TKO_SET1(1.0f)));
    k = TKO_TOI(kf);
    k1 = TKO_SRAI1(k);
    s1 = TKO_ASF(TKO_SLLI23(TKO_ADDI(k1, TKO_SETI(127))));
    s2 = TKO_ASF(TKO_SLLI23(TKO_ADDI(TKO_SUBI(k, k1), TKO_SETI(127))));
    y = TKO_MUL(TKO_MUL(y, s1), s2);
    y = TKO_ADD(y, TKO_SUB(x, x));
    y = TKO_SELLT(x, TKO_SET1(-88.0f), TKO_SET1(0.0f), y);
    y = TKO_SELLT(TKO_SET1(88.7228394f), x, TKO_SET1(INFINITY), y);
    return y;
}

static TKO_ATTR TKO_AI TKO_V TKO_N(verf)(TKO_V z)
{
    TKO_V a = TKO_MAX(z, TKO_SUB(TKO_SET1(0.0f), z));
    TKO_V z2 = TKO_MUL(z, z), q, t, poly, tay, big, sgn;
    tay = TKO_SET1(-1.229055530e-9f);
    tay = TKO_FMA(tay, z2, TKO_SET1(1.480719282e-8f));
    tay = TKO_FMA(tay, z2, TKO_SET1(-1.636584469e-7f));
    tay = TKO_FMA(tay, z2, TKO_SET1(1.646211437e-6f));
    tay = TKO_FMA(tay, z2, TKO_SET1(-1.492565036e-5f));
    tay = TKO_FMA(tay, z2, TKO_SET1(1.205533298e-4f));
    tay = TKO_FMA(tay, z2, TKO_SET1(-8.548327023e-4f));
    tay = TKO_FMA(tay, z2, TKO_SET1(5.223977625e-3f));
    tay = TKO_FMA(tay, z2, TKO_SET1(-2.686617065e-2f));
    tay = TKO_FMA(tay, z2, TKO_SET1(1.128379167e-1f));
    tay = TKO_FMA(tay, z2, TKO_SET1(-3.761263890e-1f));
    tay = TKO_FMA(tay, z2, TKO_SET1(1.128379167e+0f));
    tay = TKO_MUL(tay, z);
    q = TKO_SELUNORD(a, TKO_SET1(0.0f), TKO_MIN(a, TKO_SET1(6.0f)));
    t = TKO_DIV(TKO_SET1(1.0f), TKO_FMA(TKO_SET1(0.3275911f), q, TKO_SET1(1.0f)));
    poly = TKO_SET1(1.061405429f);
    poly = TKO_FMA(poly, t, TKO_SET1(-1.453152027f));
    poly = TKO_FMA(poly, t, TKO_SET1(1.421413741f));
    poly = TKO_FMA(poly, t, TKO_SET1(-0.284496736f));
    poly = TKO_FMA(poly, t, TKO_SET1(0.254829592f));
    poly = TKO_MUL(poly, t);
    big = TKO_SUB(TKO_SET1(1.0f), TKO_MUL(poly, TKO_N(vexp)(TKO_SUB(TKO_SET1(0.0f), TKO_MUL(q, q)))));
    sgn = TKO_SELLT(z, TKO_SET1(0.0f), TKO_SET1(-1.0f), TKO_SET1(1.0f));
    big = TKO_MUL(big, sgn);
    return TKO_SELUNORD(z, z, TKO_SELLT(a, TKO_SET1(1.0f), tay, big));
}

static TKO_ATTR TKO_AI TKO_V TKO_N(vgelu_erf)(TKO_V x)
{
    TKO_V e = TKO_N(verf)(TKO_MUL(x, TKO_SET1(0.70710678118654752f)));
    TKO_V r = TKO_MUL(TKO_MUL(TKO_SET1(0.5f), x), TKO_ADD(TKO_SET1(1.0f), e));
    return TKO_SELLT(x, TKO_SET1(-15.0f), TKO_SET1(0.0f), r);
}

static TKO_ATTR TKO_AI TKO_V TKO_N(vgelu_tanh)(TKO_V x)
{
    TKO_V u = TKO_MUL(TKO_MUL(x, TKO_SET1(0.7978845608028654f)), TKO_FMA(TKO_MUL(x, x), TKO_SET1(0.044715f), TKO_SET1(1.0f)));
    TKO_V e = TKO_N(vexp)(TKO_MUL(TKO_SET1(-2.0f), u));
    TKO_V r = TKO_DIV(x, TKO_ADD(TKO_SET1(1.0f), e));
    return TKO_SELLT(x, TKO_SET1(-15.0f), TKO_SET1(0.0f), r);
}

static TKO_ATTR TKO_AI TKO_V TKO_N(ld_tail)(const float* p, size_t rem, float pad)
{
    float t[TKO_VL];
    size_t i;
    for (i = 0; i < TKO_VL; i++)
        t[i] = i < rem ? tk_ldf32(p + i) : pad;
    return TKO_LDU(t);
}

static TKO_ATTR TKO_AI void TKO_N(st_tail)(float* p, TKO_V v, size_t rem)
{
    float t[TKO_VL];
    size_t i;
    TKO_STU(t, v);
    for (i = 0; i < rem; i++)
        tk_stf32(p + i, t[i]);
}

#define TKO_UNARY(NAME, FN) \
    static TKO_ATTR void TKO_N(NAME)(float* out, const float* in, size_t n) \
    { \
        size_t i = 0; \
        for (; i + TKO_VL <= n; i += TKO_VL) \
            TKO_STU(out + i, FN(TKO_LDU(in + i))); \
        if (i < n) \
            TKO_N(st_tail)(out + i, FN(TKO_N(ld_tail)(in + i, n - i, 0.0f)), n - i); \
    }

TKO_UNARY(exp_arr, TKO_N(vexp))
TKO_UNARY(gelu_erf_arr, TKO_N(vgelu_erf))
TKO_UNARY(gelu_tanh_arr, TKO_N(vgelu_tanh))

static TKO_ATTR void TKO_N(add_bias)(float* x, const float* bias, size_t rows, size_t n)
{
    size_t r, i;
    for (r = 0; r < rows; r++) {
        float* row = x + r * n;
        for (i = 0; i + TKO_VL <= n; i += TKO_VL)
            TKO_STU(row + i, TKO_ADD(TKO_LDU(row + i), TKO_LDU(bias + i)));
        if (i < n)
            TKO_N(st_tail)(row + i, TKO_ADD(TKO_N(ld_tail)(row + i, n - i, 0.0f), TKO_N(ld_tail)(bias + i, n - i, 0.0f)), n - i);
    }
}

static TKO_ATTR void TKO_N(bias_gelu)(float* x, const float* bias, size_t rows, size_t n, int tanh_form)
{
    size_t r, i;
    for (r = 0; r < rows; r++) {
        float* row = x + r * n;
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_ADD(TKO_LDU(row + i), TKO_LDU(bias + i));
            TKO_STU(row + i, tanh_form ? TKO_N(vgelu_tanh)(v) : TKO_N(vgelu_erf)(v));
        }
        if (i < n) {
            TKO_V v = TKO_ADD(TKO_N(ld_tail)(row + i, n - i, 0.0f), TKO_N(ld_tail)(bias + i, n - i, 0.0f));
            TKO_N(st_tail)(row + i, tanh_form ? TKO_N(vgelu_tanh)(v) : TKO_N(vgelu_erf)(v), n - i);
        }
    }
}

static TKO_ATTR float TKO_N(rowmax)(const float* x, size_t n)
{
    TKO_V m = TKO_SET1(-INFINITY);
    size_t i = 0;
    for (; i + TKO_VL <= n; i += TKO_VL)
        m = TKO_MAX(m, TKO_LDU(x + i));
    if (i < n)
        m = TKO_MAX(m, TKO_N(ld_tail)(x + i, n - i, -INFINITY));
    return TKO_HMAX(m);
}

static TKO_ATTR float TKO_N(expsum)(float* out, const float* in, size_t n, float shift)
{
    if (shift == -INFINITY) {
        memset(out, 0, n * sizeof(float));
        return 0.0f;
    }
    TKO_V s = TKO_SET1(0.0f), sh = TKO_SET1(shift);
    size_t i = 0;
    for (; i + TKO_VL <= n; i += TKO_VL) {
        TKO_V e = TKO_N(vexp)(TKO_SUB(TKO_LDU(in + i), sh));
        TKO_STU(out + i, e);
        s = TKO_ADD(s, e);
    }
    if (i < n) {
        TKO_V e = TKO_N(vexp)(TKO_SUB(TKO_N(ld_tail)(in + i, n - i, -INFINITY), sh));
        TKO_N(st_tail)(out + i, e, n - i);
        s = TKO_ADD(s, e);
    }
    return TKO_HSUM(s);
}

static TKO_ATTR void TKO_N(scale_arr)(float* x, size_t n, float a)
{
    TKO_V va = TKO_SET1(a);
    size_t i = 0;
    for (; i + TKO_VL <= n; i += TKO_VL)
        TKO_STU(x + i, TKO_MUL(TKO_LDU(x + i), va));
    if (i < n)
        TKO_N(st_tail)(x + i, TKO_MUL(TKO_N(ld_tail)(x + i, n - i, 0.0f), va), n - i);
}

static TKO_ATTR void TKO_N(softmax)(float* out, const float* in, size_t rows, size_t n)
{
    size_t r, i;
    for (r = 0; r < rows; r++) {
        const float* x = in + r * n;
        float* y = out + r * n;
        float m = TKO_N(rowmax)(x, n), s;
        if (m == -INFINITY) {
            for (i = 0; i < n; i++)
                tk_stf32(y + i, 0.0f);
            continue;
        }
        s = TKO_N(expsum)(y, x, n, m);
        TKO_N(scale_arr)(y, n, 1.0f / s);
    }
}

static TKO_ATTR void TKO_N(layernorm)(float* out, const float* x, const float* res, const float* bias, const float* gamma, const float* beta, size_t rows, size_t n, float eps)
{
    size_t r, i;
    if (n == 0u)
        return;
    for (r = 0; r < rows; r++) {
        const float* xr = x + r * n;
        const float* rr = res ? res + r * n : NULL;
        float* yr = out + r * n;
        TKO_V s = TKO_SET1(0.0f), q = TKO_SET1(0.0f), vm, vr;
        float mean, qsum, ms, rstd;
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_LDU(xr + i);
            if (rr)
                v = TKO_ADD(v, TKO_LDU(rr + i));
            if (bias)
                v = TKO_ADD(v, TKO_LDU(bias + i));
            s = TKO_ADD(s, v);
        }
        if (i < n) {
            TKO_V v = TKO_N(ld_tail)(xr + i, n - i, 0.0f);
            if (rr)
                v = TKO_ADD(v, TKO_N(ld_tail)(rr + i, n - i, 0.0f));
            if (bias)
                v = TKO_ADD(v, TKO_N(ld_tail)(bias + i, n - i, 0.0f));
            s = TKO_ADD(s, v);
        }
        mean = TKO_HSUM(s) / (float)n;
        if (!(mean == mean) || mean == INFINITY || mean == -INFINITY) {
            tk_layernorm_f64_row(yr, xr, rr, bias, gamma, beta, n, eps);
            continue;
        }
        vm = TKO_SET1(mean);
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_LDU(xr + i), d;
            if (rr)
                v = TKO_ADD(v, TKO_LDU(rr + i));
            if (bias)
                v = TKO_ADD(v, TKO_LDU(bias + i));
            d = TKO_SUB(v, vm);
            q = TKO_FMA(d, d, q);
        }
        if (i < n) {
            size_t rem = n - i, j;
            float t[TKO_VL];
            TKO_V v = TKO_N(ld_tail)(xr + i, rem, 0.0f), d;
            if (rr)
                v = TKO_ADD(v, TKO_N(ld_tail)(rr + i, rem, 0.0f));
            if (bias)
                v = TKO_ADD(v, TKO_N(ld_tail)(bias + i, rem, 0.0f));
            d = TKO_SUB(v, vm);
            TKO_STU(t, TKO_MUL(d, d));
            for (j = rem; j < TKO_VL; j++)
                t[j] = 0.0f;
            q = TKO_ADD(q, TKO_LDU(t));
        }
        qsum = TKO_HSUM(q);
        ms = qsum / (float)n;
        if (!(ms >= FLT_MIN) || qsum == INFINITY) {
            tk_layernorm_f64_row(yr, xr, rr, bias, gamma, beta, n, eps);
            continue;
        }
        rstd = 1.0f / sqrtf(ms + eps);
        vr = TKO_SET1(rstd);
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_LDU(xr + i), o;
            if (rr)
                v = TKO_ADD(v, TKO_LDU(rr + i));
            if (bias)
                v = TKO_ADD(v, TKO_LDU(bias + i));
            o = TKO_MUL(TKO_SUB(v, vm), vr);
            if (gamma)
                o = TKO_MUL(o, TKO_LDU(gamma + i));
            if (beta)
                o = TKO_ADD(o, TKO_LDU(beta + i));
            TKO_STU(yr + i, o);
        }
        if (i < n) {
            size_t rem = n - i;
            TKO_V v = TKO_N(ld_tail)(xr + i, rem, 0.0f), o;
            if (rr)
                v = TKO_ADD(v, TKO_N(ld_tail)(rr + i, rem, 0.0f));
            if (bias)
                v = TKO_ADD(v, TKO_N(ld_tail)(bias + i, rem, 0.0f));
            o = TKO_MUL(TKO_SUB(v, vm), vr);
            if (gamma)
                o = TKO_MUL(o, TKO_N(ld_tail)(gamma + i, rem, 0.0f));
            if (beta)
                o = TKO_ADD(o, TKO_N(ld_tail)(beta + i, rem, 0.0f));
            TKO_N(st_tail)(yr + i, o, rem);
        }
    }
}

static TKO_ATTR void TKO_N(rmsnorm)(float* out, const float* x, const float* gamma, size_t rows, size_t n, float eps)
{
    size_t r, i;
    if (n == 0u)
        return;
    for (r = 0; r < rows; r++) {
        const float* xr = x + r * n;
        float* yr = out + r * n;
        TKO_V q = TKO_SET1(0.0f), vr;
        float qsum, ms, rstd;
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_LDU(xr + i);
            q = TKO_FMA(v, v, q);
        }
        if (i < n) {
            TKO_V v = TKO_N(ld_tail)(xr + i, n - i, 0.0f);
            q = TKO_FMA(v, v, q);
        }
        qsum = TKO_HSUM(q);
        ms = qsum / (float)n;
        if (!(ms >= FLT_MIN) || qsum == INFINITY) {
            tk_rmsnorm_f64_row(yr, xr, gamma, n, eps);
            continue;
        }
        rstd = 1.0f / sqrtf(ms + eps);
        vr = TKO_SET1(rstd);
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V o = TKO_MUL(TKO_LDU(xr + i), vr);
            if (gamma)
                o = TKO_MUL(o, TKO_LDU(gamma + i));
            TKO_STU(yr + i, o);
        }
        if (i < n) {
            TKO_V o = TKO_MUL(TKO_N(ld_tail)(xr + i, n - i, 0.0f), vr);
            if (gamma)
                o = TKO_MUL(o, TKO_N(ld_tail)(gamma + i, n - i, 0.0f));
            TKO_N(st_tail)(yr + i, o, n - i);
        }
    }
}

static TKO_ATTR void TKO_N(l2norm)(float* x, size_t rows, size_t n, float eps)
{
    size_t r, i;
    if (n == 0u)
        return;
    for (r = 0; r < rows; r++) {
        float* xr = x + r * n;
        TKO_V q = TKO_SET1(0.0f);
        float qsum, nrm, den;
        for (i = 0; i + TKO_VL <= n; i += TKO_VL) {
            TKO_V v = TKO_LDU(xr + i);
            q = TKO_FMA(v, v, q);
        }
        if (i < n) {
            TKO_V v = TKO_N(ld_tail)(xr + i, n - i, 0.0f);
            q = TKO_FMA(v, v, q);
        }
        qsum = TKO_HSUM(q);
        if (!(qsum >= FLT_MIN) || qsum == INFINITY || !(eps == eps)) {
            tk_l2norm_f64_row(xr, n, eps);
            continue;
        }
        nrm = sqrtf(qsum);
        den = nrm > eps ? nrm : (eps > 0.0f ? eps : 1e-12f);
        TKO_N(scale_arr)(xr, n, 1.0f / den);
    }
}

static const tk_ops_t TKO_N(table) = {
    TKO_NAME,
    TKO_VL,
    TKO_N(exp_arr),
    TKO_N(gelu_erf_arr),
    TKO_N(gelu_tanh_arr),
    TKO_N(bias_gelu),
    TKO_N(add_bias),
    TKO_N(rowmax),
    TKO_N(expsum),
    TKO_N(scale_arr),
    TKO_N(softmax),
    TKO_N(layernorm),
    TKO_N(rmsnorm),
    TKO_N(l2norm),
};

#undef TKO_UNARY
