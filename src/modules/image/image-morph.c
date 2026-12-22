#include "image-view.h"
#include "image-kernels.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif


static void mo_1d_deque(uint8_t* dst, const uint8_t* src, size_t n, size_t r, int is_max, uint32_t* dq)
{
    size_t head = 0, tail = 0, i, pre = r < n ? r : n;

    for (i = 0; i < pre; i++) {
        uint8_t v = src[i];
        if (is_max) {
            while (tail > head && src[dq[tail - 1]] <= v)
                tail--;
        } else {
            while (tail > head && src[dq[tail - 1]] >= v)
                tail--;
        }
        dq[tail++] = (uint32_t)i;
    }
    for (i = 0; i < n; i++) {
        if (i + r < n) {
            size_t j = i + r;
            uint8_t v = src[j];
            if (is_max) {
                while (tail > head && src[dq[tail - 1]] <= v)
                    tail--;
            } else {
                while (tail > head && src[dq[tail - 1]] >= v)
                    tail--;
            }
            dq[tail++] = (uint32_t)j;
        }
        if ((size_t)dq[head] + r < i)
            head++;
        dst[i] = src[dq[head]];
    }
}

static void mo_pass(uint8_t* dst, const uint8_t* src, size_t w, size_t h, size_t r, int is_max, uint32_t* dq)
{
    size_t x, y;

    if (r == 0) {
        memcpy(dst, src, w * h);
        return;
    }
    if (r > 3 && dq) {
        for (y = 0; y < h; y++)
            mo_1d_deque(dst + y * w, src + y * w, w, r, is_max, dq);
        return;
    }
    for (y = 0; y < h; y++) {
        const uint8_t* row = src + y * w;
        uint8_t* d = dst + y * w;

        for (x = 0; x < w; x++) {
            size_t x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1, i;
            uint8_t v = row[x0];

            for (i = x0 + 1; i <= x1; i++) {
                uint8_t c = row[i];

                v = is_max ? (c > v ? c : v) : (c < v ? c : v);
            }
            d[x] = v;
        }
    }
}

static void mo_cols(uint8_t* dst, const uint8_t* src, size_t w, size_t h, size_t r, int is_max, uint32_t* dq, uint8_t* col_buf, size_t strip)
{
    size_t x, y;

    if (r == 0) {
        memcpy(dst, src, w * h);
        return;
    }
    if (r > 4 && dq && col_buf) {
        uint8_t* col_out = col_buf + strip * h;
        for (x = 0; x < w; x += strip) {
            size_t k = w - x < strip ? w - x : strip, c;
            for (y = 0; y < h; y++) {
                const uint8_t* srow = src + y * w + x;
                for (c = 0; c < k; c++)
                    col_buf[c * h + y] = srow[c];
            }
            for (c = 0; c < k; c++)
                mo_1d_deque(col_out + c * h, col_buf + c * h, h, r, is_max, dq);
            for (y = 0; y < h; y++) {
                uint8_t* drow = dst + y * w + x;
                for (c = 0; c < k; c++)
                    drow[c] = col_out[c * h + y];
            }
        }
        return;
    }
    for (y = 0; y < h; y++) {
        size_t y0 = y > r ? y - r : 0, y1 = y + r < h ? y + r : h - 1, j;
        uint8_t* d = dst + y * w;

        memcpy(d, src + y0 * w, w);
        for (j = y0 + 1; j <= y1; j++) {
            const uint8_t* row = src + j * w;

            for (x = 0; x < w; x++)
                d[x] = is_max ? (row[x] > d[x] ? row[x] : d[x]) : (row[x] < d[x] ? row[x] : d[x]);
        }
    }
}

static void mo_apply(uint8_t* dst, const uint8_t* src, size_t w, size_t h, size_t r, int is_max, uint8_t* tmp, uint32_t* dq, uint8_t* col_buf, size_t strip)
{
    mo_pass(tmp, src, w, h, r, is_max, dq);
    mo_cols(dst, tmp, w, h, r, is_max, dq, col_buf, strip);
}

static void mo_run(uint8_t* dst, const uint8_t* src, size_t w, size_t h, size_t r, int kind, uint8_t* tmp, uint32_t* dq, uint8_t* col_buf, size_t strip)
{
    size_t cells = w * h;
    if (kind < 2) {
        mo_apply(dst, src, w, h, r, kind, tmp, dq, col_buf, strip);
    } else {
        // open = erode then dilate, close = dilate then erode: the first result waits in the second half of tmp.
        mo_apply(tmp + cells, src, w, h, r, kind == 3, tmp, dq, col_buf, strip);
        mo_apply(dst, tmp + cells, w, h, r, kind == 2, tmp, dq, col_buf, strip);
    }
}

static JSValue js_mo_morphology(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, r, cells;
    IvView o, s;
    const char* op;
    int kind;
    uint8_t* tmp;

    (void)this_val;
    if (argc != 6)
        return JS_ThrowTypeError(ctx, "morphology: expected (out, src, width, height, op, radius)");
    if (iv_int(ctx, argv[2], "morphology", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "morphology", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[5], "morphology", "radius", 0, 255, &r))
        return JS_EXCEPTION;
    if (!JS_IsString(argv[4]))
        return JS_ThrowTypeError(ctx, "morphology: op must be \"erode\", \"dilate\", \"open\" or \"close\"");
    op = JS_ToCString(ctx, argv[4]);
    if (!op)
        return JS_EXCEPTION;
    kind = strcmp(op, "erode") == 0 ? 0 : strcmp(op, "dilate") == 0 ? 1 : strcmp(op, "open") == 0 ? 2 : strcmp(op, "close") == 0 ? 3 : -1;
    JS_FreeCString(ctx, op);
    if (kind < 0)
        return JS_ThrowRangeError(ctx, "morphology: op must be \"erode\", \"dilate\", \"open\" or \"close\"");
    o = iv_view_w(ctx, argv[0], "morphology", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "morphology", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "morphology: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "morphology: out and src must not overlap");
    cells = w * h;
    if (cells == 0 || iv_dims_overflow(cells, 2))
        return JS_ThrowRangeError(ctx, "morphology: the image is too large");
    {
        int live = iv_should_offload();
        uint32_t* dq = NULL;
        uint8_t* col_buf = NULL;
        size_t m = w > h ? w : h;
        size_t strip = h <= 4096 ? 16 : 1;
        size_t tmp_bytes, col_bytes;

        if (cells > SIZE_MAX / 2)
            return JS_ThrowOutOfMemory(ctx);
        tmp_bytes = kind < 2 ? cells : cells * 2;
        col_bytes = (r > 4 && !iv_dims_overflow(strip * 2, h)) ? (strip * 2) * h : 0;
        tmp = malloc(tmp_bytes);
        if (r > 3)
            dq = malloc(m * sizeof(uint32_t));
        if (col_bytes)
            col_buf = malloc(col_bytes);
        if (!tmp || (r > 3 && !dq) || (r > 4 && !col_buf)) {
            free(tmp);
            free(dq);
            free(col_buf);
            return JS_ThrowOutOfMemory(ctx);
        }
        {
            IvLocks lk;
            iv_locks_init(&lk);
            if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
                iv_locks_unlock(ctx, &lk);
                free(tmp);
                free(dq);
                free(col_buf);
                return JS_EXCEPTION;
            }
            (void)DYN_OFFLOAD_CPU_IF(live, (mo_run(o.base, s.base, w, h, r, kind, tmp, dq, col_buf, strip), 0));
            iv_locks_unlock(ctx, &lk);
        }
        free(tmp);
        free(dq);
        free(col_buf);
    }
    return JS_DupValue(ctx, argv[0]);
}

static uint32_t mo_find(uint32_t* parent, uint32_t a)
{
    while (parent[a] != a) {
        parent[a] = parent[parent[a]];
        a = parent[a];
    }
    return a;
}

static void mo_union(uint32_t* parent, uint32_t a, uint32_t b)
{
    a = mo_find(parent, a);
    b = mo_find(parent, b);
    if (a < b)
        parent[b] = a;
    else if (b < a)
        parent[a] = b;
}

static uint32_t mo_label(uint32_t* labels, const uint8_t* src, size_t w, size_t h, int eight, uint32_t* parent, uint32_t* remap)
{
    size_t x, y, i, n = w * h;
    uint32_t next = 1, count = 0;

    parent[0] = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint32_t nb[4], found = 0, lo, k;
            size_t at = y * w + x;

            if (!src[at]) {
                labels[at] = 0;
                continue;
            }
            if (x > 0 && labels[at - 1])
                nb[found++] = labels[at - 1];
            if (y > 0) {
                if (labels[at - w])
                    nb[found++] = labels[at - w];
                if (eight && x > 0 && labels[at - w - 1])
                    nb[found++] = labels[at - w - 1];
                if (eight && x + 1 < w && labels[at - w + 1])
                    nb[found++] = labels[at - w + 1];
            }
            if (found == 0) {
                parent[next] = next;
                labels[at] = next++;
                continue;
            }
            lo = nb[0];
            for (k = 1; k < found; k++)
                if (nb[k] < lo)
                    lo = nb[k];
            labels[at] = lo;
            for (k = 0; k < found; k++)
                mo_union(parent, lo, nb[k]);
        }
    memset(remap, 0, (size_t)next * sizeof(uint32_t));
    for (i = 0; i < n; i++) {
        uint32_t root;

        if (!labels[i])
            continue;
        root = mo_find(parent, labels[i]);
        if (!remap[root])
            remap[root] = ++count;
        labels[i] = remap[root];
    }
    return count;
}

static JSValue js_mo_components(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, conn = 8, n;
    IvView o, s;
    uint32_t* work;
    uint32_t count;

    (void)this_val;
    if (argc < 4 || argc > 5)
        return JS_ThrowTypeError(ctx, "connectedComponents: expected (labels, src, width, height[, connectivity])");
    if (iv_int(ctx, argv[2], "connectedComponents", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "connectedComponents", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (argc > 4 && !JS_IsUndefined(argv[4]) && iv_int(ctx, argv[4], "connectedComponents", "connectivity", 4, 8, &conn))
        return JS_EXCEPTION;
    if (conn != 4 && conn != 8)
        return JS_ThrowRangeError(ctx, "connectedComponents: connectivity must be 4 or 8");
    o = iv_view_w(ctx, argv[0], "connectedComponents", "labels", IV_U32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "connectedComponents", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "connectedComponents: labels and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "connectedComponents: labels and src must not overlap");
    n = w * h;
    if (n > 0x3fffffffu)
        return JS_ThrowRangeError(ctx, "connectedComponents: the image is too large");
    {
        int live = iv_should_offload();
        IvLocks lk;

        work = malloc((n + 2) * 2 * sizeof(uint32_t));
        if (!work)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(work);
            return JS_EXCEPTION;
        }
        count = DYN_OFFLOAD_CPU_IF(live, mo_label((uint32_t*)o.ptr, s.base, w, h, conn == 8, work, work + n + 2));
        iv_locks_unlock(ctx, &lk);
        free(work);
    }
    return JS_NewUint32(ctx, count);
}

static int mo_stats_run(uint32_t* sp, const uint32_t* lp, size_t w, size_t h, size_t count)
{
    size_t i, x, y, ln = w * h;
    uint32_t over = 0;

    for (i = 0; i < ln; i++)
        over |= lp[i] > count;
    if (over)
        return -1;
    for (i = 0; i < count; i++) {
        sp[5 * i] = 0;
        sp[5 * i + 1] = 0xffffffffu;
        sp[5 * i + 2] = 0xffffffffu;
        sp[5 * i + 3] = 0;
        sp[5 * i + 4] = 0;
    }
    for (y = 0; y < h; y++) {
        const uint32_t* lrow = lp + y * w;
        for (x = 0; x < w; x++) {
            uint32_t l = lrow[x];
            uint32_t* e;

            if (!l)
                continue;
            e = sp + 5 * (size_t)(l - 1);
            e[0]++;
            if ((uint32_t)x < e[1])
                e[1] = (uint32_t)x;
            if ((uint32_t)y < e[2])
                e[2] = (uint32_t)y;
            if ((uint32_t)x > e[3])
                e[3] = (uint32_t)x;
            if ((uint32_t)y > e[4])
                e[4] = (uint32_t)y;
        }
    }
    return 0;
}

static JSValue js_mo_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, count;
    IvView st, lb;

    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "componentStats: expected (stats, labels, width, height, count)");
    if (iv_int(ctx, argv[2], "componentStats", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "componentStats", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[4], "componentStats", "count", 0, 4294967295.0, &count))
        return JS_EXCEPTION;
    st = iv_view_w(ctx, argv[0], "componentStats", "stats", IV_U32);
    if (!st.kind)
        return JS_EXCEPTION;
    lb = iv_view(ctx, argv[1], "componentStats", "labels", IV_U32);
    if (!lb.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || lb.n != w * h)
        return JS_ThrowRangeError(ctx, "componentStats: labels must hold width * height elements");
    if (iv_dims_overflow(count, 5) || st.n != count * 5)
        return JS_ThrowRangeError(ctx, "componentStats: stats must hold 5 * count elements");
    if (iv_overlap(&st, &lb))
        return JS_ThrowRangeError(ctx, "componentStats: stats and labels must not overlap");
    {
        int live = iv_should_offload(), bad;
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &st, &lk) || iv_lock_in(ctx, live, &lb, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        bad = DYN_OFFLOAD_CPU_IF(live, mo_stats_run((uint32_t*)st.ptr, (const uint32_t*)lb.ptr, w, h, count));
        iv_locks_unlock(ctx, &lk);
        if (bad)
            return JS_ThrowRangeError(ctx, "componentStats: a label exceeds count");
    }
    return JS_DupValue(ctx, argv[0]);
}


#define MO_INF 1e20

static void mo_edt_1d(double* f, size_t n, double* d, int32_t* v, double* z)
{
    size_t q, k = 0;

    v[0] = 0;
    z[0] = -MO_INF;
    z[1] = MO_INF;
    for (q = 1; q < n; q++) {
        double s;

        for (;;) {
            size_t p = (size_t)v[k];

            s = ((f[q] + (double)q * (double)q) - (f[p] + (double)p * (double)p)) / (2.0 * (double)q - 2.0 * (double)p);
            if (s <= z[k] && k > 0) {
                k--;
                continue;
            }
            break;
        }
        k++;
        v[k] = (int32_t)q;
        z[k] = s;
        z[k + 1] = MO_INF;
    }
    k = 0;
    for (q = 0; q < n; q++) {
        size_t p;
        double dq;

        while (z[k + 1] < (double)q)
            k++;
        p = (size_t)v[k];
        dq = (double)q - (double)p;
        d[q] = dq * dq + f[p];
    }
}

static void mo_distance_run(float* out, const uint8_t* src, size_t w, size_t h, double* grid, double* line, int32_t* v)
{
    size_t x, y, n = w * h, m = w > h ? w : h, bg = 0;
    double *res = line + m, *z = res + m;

    for (x = 0; x < n; x++) {
        grid[x] = src[x] ? MO_INF : 0.0;
        bg += src[x] == 0;
    }
    if (bg == 0) {
        for (x = 0; x < n; x++)
            out[x] = INFINITY;
        return;
    }
    for (x = 0; x < w; x++) {
        for (y = 0; y < h; y++)
            line[y] = grid[y * w + x];
        mo_edt_1d(line, h, res, v, z);
        for (y = 0; y < h; y++)
            grid[y * w + x] = res[y];
    }
    for (y = 0; y < h; y++) {
        float* orow = out + y * w;
        mo_edt_1d(grid + y * w, w, res, v, z);
        for (x = 0; x < w; x++)
            orow[x] = (float)sqrt(res[x]);
    }
}

static JSValue js_mo_distance(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, m, n;
    IvView o, s;
    double *grid, *line;
    int32_t* v;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "distanceTransform: expected (out, src, width, height)");
    if (iv_int(ctx, argv[2], "distanceTransform", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "distanceTransform", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "distanceTransform", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "distanceTransform", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "distanceTransform: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "distanceTransform: out and src must not overlap");
    n = w * h;
    m = w > h ? w : h;
    if (n > 0x1fffffffu || m > 0x1fffffffu)
        return JS_ThrowRangeError(ctx, "distanceTransform: the image is too large");
    {
        int live = iv_should_offload();
        IvLocks lk;

        grid = malloc(n * sizeof(double));
        line = malloc((3 * m + 2) * sizeof(double));
        v = calloc(m, sizeof(int32_t));
        if (!grid || !line || !v) {
            free(grid);
            free(line);
            free(v);
            return JS_ThrowOutOfMemory(ctx);
        }
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(grid);
            free(line);
            free(v);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (mo_distance_run((float*)o.ptr, s.base, w, h, grid, line, v), 0));
        iv_locks_unlock(ctx, &lk);
        free(grid);
        free(line);
        free(v);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_mo_morphology_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mo_morphology, this_val, argc, argv); }
static JSValue js_mo_components_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mo_components, this_val, argc, argv); }
static JSValue js_mo_stats_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mo_stats, this_val, argc, argv); }
static JSValue js_mo_distance_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mo_distance, this_val, argc, argv); }

const JSCFunctionListEntry image_morph_funcs[] = {
    JS_CFUNC_DEF("morphology", 6, js_mo_morphology_async),
    JS_CFUNC_DEF("connectedComponents", 4, js_mo_components_async),
    JS_CFUNC_DEF("componentStats", 5, js_mo_stats_async),
    JS_CFUNC_DEF("distanceTransform", 4, js_mo_distance_async),
};

const int image_morph_funcs_n = (int)countof(image_morph_funcs);

#endif
