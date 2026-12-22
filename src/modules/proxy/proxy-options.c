#include "proxy-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PROXY)

#define PXY_DEFAULT_MAX_CONNS 8192
#define PXY_DEFAULT_CONNECT_MS 10000
#define PXY_HOST_MAX 255
#define PXY_MAX_UPSTREAMS 1024

static const char* const pxy_ctor_keys[] = { "port", "host", "maxConns", "idleTimeoutMs", "connectTimeoutMs", "upstream" };

static int pxy_read_nonneg_i32(JSContext* ctx, JSValueConst o, const char* name,
    int32_t* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    double d;

    *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!(d >= 0.0 && d <= (double)INT32_MAX) || (double)(int32_t)d != d) {
        JS_ThrowRangeError(ctx, "TCPProxy: %s must be an integer in 0..%d",
            name, INT32_MAX);
        return -1;
    }
    *out = (int32_t)d;
    *seen = 1;
    return 0;
}

int pxy_read_opts(JSContext* ctx, dyn_pxy_t* p, JSValueConst o)
{
    JSValue v;
    int32_t n;
    int64_t lport;
    uint32_t i, cnt;
    JSValue up;

    if (dyn_opts_strict(ctx, o, pxy_ctor_keys, 6))
        return -1;

    p->max_conns = PXY_DEFAULT_MAX_CONNS;
    p->connect_ms = PXY_DEFAULT_CONNECT_MS;

    v = JS_GetPropertyStr(ctx, o, "host");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        size_t hlen;
        const char* hs = JS_ToCStringLen(ctx, &hlen, v);
        JS_FreeValue(ctx, v);
        if (!hs)
            return -1;
        if (hlen == 0 || hlen > PXY_HOST_MAX || memchr(hs, 0, hlen)) {
            JS_FreeCString(ctx, hs);
            JS_ThrowRangeError(ctx, "TCPProxy: host must be a 1..%d character address", PXY_HOST_MAX);
            return -1;
        }
        free(p->bind_host);
        p->bind_host = strdup(hs);
        JS_FreeCString(ctx, hs);
        if (!p->bind_host) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    } else {
        JS_FreeValue(ctx, v);
    }

    v = JS_GetPropertyStr(ctx, o, "port");
    if (JS_IsException(v))
        return -1;
    if (dyn_nat_to_port(ctx, v, &lport) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (lport < 0) {
        JS_ThrowRangeError(ctx, "listen port out of range");
        return -1;
    }
    p->port = (uint16_t)lport;

    {
        int seen;
        if (pxy_read_nonneg_i32(ctx, o, "maxConns", &n, &seen) < 0)
            return -1;
        if (seen)
            p->max_conns = n;
        if (pxy_read_nonneg_i32(ctx, o, "idleTimeoutMs", &n, &seen) < 0)
            return -1;
        if (seen)
            p->idle_ms = (uint64_t)n;
        if (pxy_read_nonneg_i32(ctx, o, "connectTimeoutMs", &n, &seen) < 0)
            return -1;
        if (seen)
            p->connect_ms = (uint64_t)n;
    }

    up = JS_GetPropertyStr(ctx, o, "upstream");
    if (JS_IsException(up))
        return -1;
    if (JS_IsUndefined(up)) {
        JS_ThrowTypeError(ctx, "TCPProxy needs an upstream");
        return -1;
    }
    if (JS_IsArray(ctx, up)) {
        JSValue jl = JS_GetPropertyStr(ctx, up, "length");
        if (JS_ToUint32(ctx, &cnt, jl) < 0) {
            JS_FreeValue(ctx, jl);
            JS_FreeValue(ctx, up);
            return -1;
        }
        JS_FreeValue(ctx, jl);
    } else {
        cnt = 1;
    }
    if (cnt == 0) {
        JS_FreeValue(ctx, up);
        JS_ThrowTypeError(ctx, "TCPProxy needs at least one upstream");
        return -1;
    }
    if (cnt > PXY_MAX_UPSTREAMS) {
        JS_FreeValue(ctx, up);
        JS_ThrowRangeError(ctx, "TCPProxy: at most %d upstreams", PXY_MAX_UPSTREAMS);
        return -1;
    }
    p->ups = (dyn_pxy_up_t*)calloc(cnt, sizeof(*p->ups));
    if (!p->ups) {
        JS_FreeValue(ctx, up);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < cnt; i++) {
        JSValue e = JS_IsArray(ctx, up) ? JS_GetPropertyUint32(ctx, up, i)
                                        : JS_DupValue(ctx, up);
        int rc;
        if (JS_IsException(e)) {
            JS_FreeValue(ctx, up);
            return -1;
        }
        rc = pxy_read_upstream(ctx, p, e, (int)i);
        JS_FreeValue(ctx, e);
        if (rc < 0) {
            JS_FreeValue(ctx, up);
            return -1;
        }
        p->n_up = (int)i + 1;
    }
    JS_FreeValue(ctx, up);
    return 0;
}

#endif
