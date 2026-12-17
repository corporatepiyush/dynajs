#include "ds-internal.h"
#include "ds-typed.h"
#include <float.h>

size_t dyn_elem_size(dyn_elem_kind kind)
{
    switch (kind) {
    case DYN_ELEM_I8:
    case DYN_ELEM_U8:
    case DYN_ELEM_U8C:
        return 1;
    case DYN_ELEM_I16:
    case DYN_ELEM_U16:
        return 2;
    case DYN_ELEM_I32:
    case DYN_ELEM_U32:
    case DYN_ELEM_F32:
        return 4;
    case DYN_ELEM_F64:
    case DYN_ELEM_I64:
    case DYN_ELEM_U64:
    default:
        return 8;
    }
}

double dyn_tview_get(const dyn_tview_t* t, size_t i)
{
    const uint8_t* p = t->p;
    switch (t->kind) {
    case DYN_ELEM_I8:
        return (double)(int8_t)p[i];
    case DYN_ELEM_U8:
    case DYN_ELEM_U8C:
        return p[i];
    case DYN_ELEM_I16: {
        int16_t x;
        memcpy(&x, p + i * 2, 2);
        return x;
    }
    case DYN_ELEM_U16: {
        uint16_t x;
        memcpy(&x, p + i * 2, 2);
        return x;
    }
    case DYN_ELEM_I32: {
        int32_t x;
        memcpy(&x, p + i * 4, 4);
        return x;
    }
    case DYN_ELEM_U32: {
        uint32_t x;
        memcpy(&x, p + i * 4, 4);
        return x;
    }
    case DYN_ELEM_F32: {
        float x;
        memcpy(&x, p + i * 4, 4);
        return (double)x;
    }
    case DYN_ELEM_F64: {
        double x;
        memcpy(&x, p + i * 8, 8);
        return x;
    }
    case DYN_ELEM_I64: {
        int64_t x;
        memcpy(&x, p + i * 8, 8);
        return (double)x;
    }
    case DYN_ELEM_U64:
    default: {
        uint64_t x;
        memcpy(&x, p + i * 8, 8);
        return (double)x;
    }
    }
}

static double ds_wrap_int(double x, double mod)
{
    double r;
    if (!isfinite(x))
        return 0;
    r = fmod(trunc(x), mod);
    if (r < 0)
        r += mod;
    return r;
}

static float ds_to_f32(double x)
{
    if (isfinite(x) && fabs(x) > (double)FLT_MAX) {
        if (fabs(x) >= 3.4028235677973366e38)
            return x > 0 ? HUGE_VALF : -HUGE_VALF;
        return x > 0 ? FLT_MAX : -FLT_MAX;
    }
    return (float)x;
}

void dyn_tview_put(const dyn_tview_t* t, size_t i, double x)
{
    uint8_t* p = t->p;
    switch (t->kind) {
    case DYN_ELEM_I8:
    case DYN_ELEM_U8:
        p[i] = (uint8_t)ds_wrap_int(x, 256.0);
        break;
    case DYN_ELEM_U8C:
        p[i] = !(x > 0) ? 0 : x >= 255 ? 255 : (uint8_t)lrint(x);
        break;
    case DYN_ELEM_I16:
    case DYN_ELEM_U16: {
        uint16_t v = (uint16_t)ds_wrap_int(x, 65536.0);
        memcpy(p + i * 2, &v, 2);
        break;
    }
    case DYN_ELEM_I32:
    case DYN_ELEM_U32: {
        uint32_t v = (uint32_t)ds_wrap_int(x, 4294967296.0);
        memcpy(p + i * 4, &v, 4);
        break;
    }
    case DYN_ELEM_F32: {
        float v = ds_to_f32(x);
        memcpy(p + i * 4, &v, 4);
        break;
    }
    case DYN_ELEM_I64:
    case DYN_ELEM_U64: {
        uint64_t v = x >= 0 && x < 18446744073709551616.0 ? (uint64_t)x : 0;
        memcpy(p + i * 8, &v, 8);
        break;
    }
    case DYN_ELEM_F64:
    default:
        memcpy(p + i * 8, &x, 8);
        break;
    }
}

void dyn_tview_put_cells(const dyn_tview_t* t, const dyn_cell_t* c, uint32_t n, dyn_cell_num_fn num, void* ud)
{
    uint32_t i;
    double x;
    for (i = 0; i < n && i < t->n; i++)
        if (num(ud, &c[i], &x))
            dyn_tview_put(t, i, x);
}

void dyn_cells_release(const dyn_cell_t* c, uint32_t n, dyn_cell_free_fn release, void* ud)
{
    uint32_t i;
    if (release)
        for (i = 0; i < n; i++)
            release(ud, &c[i]);
}

void dyn_tview_put_f64s(const dyn_tview_t* t, size_t at, const double* v, size_t k)
{
    size_t i;
    if (t->kind == DYN_ELEM_F64) {
        if (k)
            memcpy(t->p + at * 8, v, k * 8);
        return;
    }
    for (i = 0; i < k; i++)
        dyn_tview_put(t, at + i, v[i]);
}

void dyn_tview_put_u32s(const dyn_tview_t* t, size_t at, const uint32_t* v, size_t k)
{
    size_t i;
    if (t->kind == DYN_ELEM_U32 || t->kind == DYN_ELEM_I32) {
        if (k)
            memcpy(t->p + at * 4, v, k * 4);
        return;
    }
    for (i = 0; i < k; i++)
        dyn_tview_put(t, at + i, (double)v[i]);
}

int64_t dyn_u32_find_ge(const uint32_t* v, uint32_t n, uint32_t limit)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (v[i] >= limit)
            return i;
    return -1;
}

int64_t dyn_f64_find_nan(const double* v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (v[i] != v[i])
            return i;
    return -1;
}

static int ds_keybuf_room(dyn_ds_keybuf* k, size_t n)
{
    if (k->n >= DYN_DS_MAX_ITEMS || (uint64_t)k->bytes + n > UINT32_MAX - 1)
        return -2;
    if (k->n + 2 > k->cap) {
        uint32_t nc = k->cap ? k->cap * 2 : 16;
        uint32_t* no = (uint32_t*)DYN_DS_REALLOC(k->off, (size_t)nc * sizeof(uint32_t));
        if (!no)
            return -1;
        if (!k->off)
            no[0] = 0;
        k->off = no;
        k->cap = nc;
    }
    if ((uint64_t)k->bytes + n > k->bcap) {
        uint64_t nc = k->bcap ? (uint64_t)k->bcap * 2 : 64;
        uint8_t* nb;
        while (nc < (uint64_t)k->bytes + n)
            nc *= 2;
        if (nc > UINT32_MAX)
            nc = UINT32_MAX;
        nb = (uint8_t*)DYN_DS_REALLOC(k->buf, (size_t)nc);
        if (!nb)
            return -1;
        k->buf = nb;
        k->bcap = (uint32_t)nc;
    }
    return 0;
}

int dyn_ds_keybuf_push(dyn_ds_keybuf* k, const char* p, size_t n)
{
    int rc = n > UINT32_MAX ? -2 : ds_keybuf_room(k, n);
    if (rc)
        return rc;
    if (n)
        memcpy(k->buf + k->bytes, p, n);
    k->bytes += (uint32_t)n;
    k->off[++k->n] = k->bytes;
    return 0;
}

static size_t ds_u64_dec(char* out, uint64_t v, int neg)
{
    char t[24];
    size_t n = 0, i = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    if (neg)
        out[i++] = '-';
    while (n)
        out[i++] = t[--n];
    return i;
}

int dyn_ds_keybuf_ints(dyn_ds_keybuf* k, const dyn_tview_t* t)
{
    size_t i, esz = dyn_elem_size(t->kind);
    if (t->kind == DYN_ELEM_F32 || t->kind == DYN_ELEM_F64)
        return -3;
    for (i = 0; i < t->n; i++) {
        const uint8_t* p = t->p + i * esz;
        char s[24];
        uint64_t u = 0;
        int64_t v = 0;
        int neg = 0, rc;
        switch (t->kind) {
        case DYN_ELEM_I8:
            v = *(const int8_t*)p;
            break;
        case DYN_ELEM_I16: {
            int16_t x;
            memcpy(&x, p, 2);
            v = x;
            break;
        }
        case DYN_ELEM_U16: {
            uint16_t x;
            memcpy(&x, p, 2);
            v = x;
            break;
        }
        case DYN_ELEM_I32: {
            int32_t x;
            memcpy(&x, p, 4);
            v = x;
            break;
        }
        case DYN_ELEM_U32: {
            uint32_t x;
            memcpy(&x, p, 4);
            v = x;
            break;
        }
        case DYN_ELEM_I64:
            memcpy(&v, p, 8);
            break;
        case DYN_ELEM_U64:
            memcpy(&u, p, 8);
            break;
        case DYN_ELEM_U8:
        case DYN_ELEM_U8C:
        case DYN_ELEM_F32:
        case DYN_ELEM_F64:
        default:
            v = *p;
            break;
        }
        if (t->kind != DYN_ELEM_U64) {
            neg = v < 0;
            u = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        }
        rc = dyn_ds_keybuf_push(k, s, ds_u64_dec(s, u, neg));
        if (rc)
            return rc;
    }
    return 0;
}

void dyn_ds_keybuf_free(dyn_ds_keybuf* k)
{
    DYN_DS_FREE(k->buf);
    DYN_DS_FREE(k->off);
    memset(k, 0, sizeof(*k));
}
