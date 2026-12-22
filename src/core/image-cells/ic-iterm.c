#include "ic-int.h"

#include "../dyn-codec.h"
#include "../dyn-simdk.h"

static int dim_ok(const ic_dim_t* d)
{
    if (d->kind == IC_DIM_AUTO)
        return d->n == 0;
    if (d->kind != IC_DIM_CELLS && d->kind != IC_DIM_PX && d->kind != IC_DIM_PERCENT)
        return 0;
    return d->n >= 1 && d->n <= (d->kind == IC_DIM_PERCENT ? 100 : IC_SIDE_MAX);
}

static void dim_put(iw_t* w, const char* key, const ic_dim_t* d)
{
    if (d->kind == IC_DIM_AUTO)
        return;
    iw_c(w, ';');
    iw_str(w, key);
    iw_c(w, '=');
    iw_u(w, (unsigned)d->n);
    if (d->kind == IC_DIM_PX)
        iw_str(w, "px");
    else if (d->kind == IC_DIM_PERCENT)
        iw_c(w, '%');
}

ptrdiff_t ic_iterm(char* out, size_t cap, const ic_iterm_t* o, const uint8_t* png, size_t n)
{
    iw_t w;
    size_t i;
    int rc;
    if (!png || n > IC_DATA_MAX)
        return png ? IC_E_BIG : IC_E_INVAL;
    if (!dim_ok(&o->width) || !dim_ok(&o->height) || o->name_len > IC_NAME_MAX || (o->name_len && !o->name))
        return IC_E_INVAL;
    for (i = 0; i < o->name_len; i++)
        if ((uint8_t)o->name[i] < 0x20 || (uint8_t)o->name[i] == 0x7f)
            return IC_E_INVAL;
    simd_init();
    rc = ic_png_info(png, n, NULL, NULL);
    if (rc < 0)
        return rc;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b]1337;File=");
    w.keys = 0;
    if (o->name_len) {
        char t[((IC_NAME_MAX + 2) / 3) * 4 + 8];
        size_t m = dyn_codec_base64_encode((const uint8_t*)o->name, o->name_len, t);
        iw_str(&w, "name=");
        iw_mem(&w, t, m);
        w.keys = 1;
    }
    if (w.keys)
        iw_c(&w, ';');
    iw_str(&w, "size=");
    iw_u(&w, n);
    dim_put(&w, "width", &o->width);
    dim_put(&w, "height", &o->height);
    if (o->stretch)
        iw_str(&w, ";preserveAspectRatio=0");
    if (o->no_move)
        iw_str(&w, ";doNotMoveCursor=1");
    iw_str(&w, ";inline=1:");
    for (i = 0; i < n; i += IC_CHUNK / 4 * 3) {
        size_t k = n - i < IC_CHUNK / 4 * 3 ? n - i : IC_CHUNK / 4 * 3, m = 4 * ((k + 2) / 3);
        if (w.n >= w.cap)
            w.n += m;
        else {
            char t[IC_CHUNK + 8];
            dyn_codec_base64_encode(png + i, k, t);
            iw_mem(&w, t, m);
        }
    }
    iw_str(&w, o->st ? "\x1b\\" : "\a");
    return iw_done(&w);
}
