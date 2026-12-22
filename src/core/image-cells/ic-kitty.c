#include "ic-int.h"

#include "../dyn-codec.h"
#include "../dyn-compress.h"
#include "../dyn-simdk.h"

#define KP_ALL (IC_KP_Z | IC_KP_NOMOVE | IC_KP_VIRTUAL | IC_KP_RELATIVE)
#define OFFSET_MAX ((size_t)1 << 48)

static int pixels_ok(int w, int h)
{
    return w >= 1 && h >= 1 && w <= IC_SIDE_MAX && h <= IC_SIDE_MAX && (size_t)w * (size_t)h <= IC_PIXELS_MAX;
}

int ic_png_info(const uint8_t* p, size_t n, int* w, int* h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    uint32_t pw, ph;
    unsigned depth, ct;
    if (!p || n < 33 || memcmp(p, sig, 8) || p[8] || p[9] || p[10] || p[11] != 13 || memcmp(p + 12, "IHDR", 4))
        return IC_E_FORMAT;
    pw = (uint32_t)p[16] << 24 | (uint32_t)p[17] << 16 | (uint32_t)p[18] << 8 | p[19];
    ph = (uint32_t)p[20] << 24 | (uint32_t)p[21] << 16 | (uint32_t)p[22] << 8 | p[23];
    depth = p[24];
    ct = p[25];
    if (p[26] || p[27] || p[28] > 1)
        return IC_E_FORMAT;
    switch (ct) {
    case 0:
        if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16)
            return IC_E_FORMAT;
        break;
    case 3:
        if (depth != 1 && depth != 2 && depth != 4 && depth != 8)
            return IC_E_FORMAT;
        break;
    case 2:
    case 4:
    case 6:
        if (depth != 8 && depth != 16)
            return IC_E_FORMAT;
        break;
    default:
        return IC_E_FORMAT;
    }
    if (!pw || !ph)
        return IC_E_FORMAT;
    if (pw > IC_SIDE_MAX || ph > IC_SIDE_MAX || (size_t)pw * (size_t)ph > IC_PIXELS_MAX)
        return IC_E_RANGE;
    if (w)
        *w = (int)pw;
    if (h)
        *h = (int)ph;
    return 0;
}

static int in_range(int64_t v, int64_t lo, int64_t hi)
{
    return v >= lo && v <= hi;
}

static int pixel_bytes(int format)
{
    switch (format) {
    case IC_FMT_INDEXED:
        return 1;
    case IC_FMT_INDEXED_ALPHA:
        return 2;
    case IC_FMT_RGB:
        return 3;
    case IC_FMT_RGBA:
        return 4;
    default:
        return 0;
    }
}

static int indexed(int format)
{
    return format == IC_FMT_INDEXED || format == IC_FMT_INDEXED_ALPHA;
}

static int place_geometry_used(const ic_kplace_t* p)
{
    return p->x || p->y || p->w || p->h || p->xoff || p->yoff || p->cols || p->rows || p->z || p->parent_id || p->parent_placement || p->hoff || p->voff || p->flags;
}

static int ids_ok(const ic_kplace_t* p)
{
    return !(p->id && p->number) && in_range(p->quiet, 0, 2);
}

static int place_ok(const ic_kplace_t* p)
{
    if (p->flags & ~KP_ALL)
        return 0;
    if (!in_range(p->x, 0, IC_SIDE_MAX) || !in_range(p->y, 0, IC_SIDE_MAX) || !in_range(p->w, 0, IC_SIDE_MAX) || !in_range(p->h, 0, IC_SIDE_MAX))
        return 0;
    if (!in_range(p->xoff, 0, IC_SIDE_MAX) || !in_range(p->yoff, 0, IC_SIDE_MAX) || !in_range(p->cols, 0, IC_DIM_MAX) || !in_range(p->rows, 0, IC_DIM_MAX))
        return 0;
    if (p->z && !(p->flags & IC_KP_Z))
        return 0;
    if (p->flags & IC_KP_RELATIVE) {
        if (!p->parent_id || (p->flags & IC_KP_VIRTUAL) || !in_range(p->hoff, -IC_POS_MAX, IC_POS_MAX) || !in_range(p->voff, -IC_POS_MAX, IC_POS_MAX))
            return 0;
    } else if (p->parent_id || p->parent_placement || p->hoff || p->voff)
        return 0;
    return 1;
}

static void put_ids(iw_t* w, const ic_kplace_t* p, int with_placement)
{
    if (p->id)
        iw_key(w, 'i', p->id);
    if (p->number)
        iw_key(w, 'I', p->number);
    if (with_placement && p->placement)
        iw_key(w, 'p', p->placement);
    if (p->quiet)
        iw_key(w, 'q', p->quiet);
}

static void put_place(iw_t* w, const ic_kplace_t* p)
{
    if (p->x)
        iw_key(w, 'x', p->x);
    if (p->y)
        iw_key(w, 'y', p->y);
    if (p->w)
        iw_key(w, 'w', p->w);
    if (p->h)
        iw_key(w, 'h', p->h);
    if (p->xoff)
        iw_key(w, 'X', p->xoff);
    if (p->yoff)
        iw_key(w, 'Y', p->yoff);
    if (p->cols)
        iw_key(w, 'c', p->cols);
    if (p->rows)
        iw_key(w, 'r', p->rows);
    if (p->flags & IC_KP_Z)
        iw_key(w, 'z', p->z);
    if (p->flags & IC_KP_VIRTUAL)
        iw_key(w, 'U', 1);
    if (p->flags & IC_KP_NOMOVE)
        iw_key(w, 'C', 1);
    if (p->flags & IC_KP_RELATIVE) {
        iw_key(w, 'P', p->parent_id);
        if (p->parent_placement)
            iw_key(w, 'Q', p->parent_placement);
        if (p->hoff)
            iw_key(w, 'H', p->hoff);
        if (p->voff)
            iw_key(w, 'V', p->voff);
    }
}

static void b64(iw_t* w, const uint8_t* d, size_t n)
{
    size_t m = 4 * ((n + 2) / 3);
    if (w->n >= w->cap) {
        w->n += m;
        return;
    }
    {
        char t[IC_CHUNK + 8];
        dyn_codec_base64_encode(d, n, t);
        iw_mem(w, t, m);
    }
}

static void body(iw_t* w, int frame, const uint8_t* d, size_t n)
{
    size_t off = 0, step = IC_CHUNK / 4 * 3;
    int first = 1;
    do {
        size_t k = n - off < step ? n - off : step;
        int more = off + k < n;
        if (first) {
            if (more)
                iw_key(w, 'm', 1);
        } else {
            iw_str(w, "\x1b_G");
            if (frame)
                iw_str(w, "a=f,");
            iw_str(w, more ? "m=1" : "m=0");
        }
        iw_c(w, ';');
        b64(w, d + off, k);
        iw_str(w, "\x1b\\");
        off += k;
        first = 0;
    } while (off < n);
}

static int name_ok(const uint8_t* p, size_t n)
{
    size_t i;
    if (!p || !n || n > IC_PATH_MAX)
        return 0;
    for (i = 0; i < n; i++)
        if (p[i] < 0x20 || p[i] == 0x7f)
            return 0;
    return 1;
}

static int has_tag(const uint8_t* p, size_t n)
{
    static const char tag[] = "tty-graphics-protocol";
    size_t i, m = sizeof tag - 1;
    for (i = 0; i + m <= n; i++)
        if (!memcmp(p + i, tag, m))
            return 1;
    return 0;
}

ptrdiff_t ic_kitty_send(char* out, size_t cap, const ic_ksend_t* o, const uint8_t* data, size_t n)
{
    iw_t w;
    int medium = o->medium ? o->medium : IC_KM_DIRECT, direct = medium == IC_KM_DIRECT, bpp = pixel_bytes(o->format);
    size_t raw = o->inflated ? o->inflated : n;
    const ic_kplace_t* p = &o->place;
    const ic_kframe_t* f = &o->frame;
    int act = o->action;
    if ((act != IC_KA_TRANSMIT && act != IC_KA_DISPLAY && act != IC_KA_FRAME) || (!bpp && o->format != IC_FMT_PNG))
        return IC_E_INVAL;
    if ((act == IC_KA_FRAME && indexed(o->format)) || (o->inflated && !direct))
        return IC_E_INVAL;
    if (medium != IC_KM_DIRECT && medium != IC_KM_FILE && medium != IC_KM_TEMP && medium != IC_KM_SHM)
        return IC_E_INVAL;
    if (!ids_ok(p) || (p->placement && !p->id && !p->number))
        return IC_E_INVAL;
    if (act == IC_KA_DISPLAY ? !place_ok(p) : (place_geometry_used(p) || p->placement))
        return IC_E_INVAL;
    if (act != IC_KA_FRAME && (f->x || f->y || f->base || f->edit || f->gap || f->has_gap || f->overwrite || f->bg || f->has_bg))
        return IC_E_INVAL;
    if (act == IC_KA_FRAME && (!in_range(f->x, 0, IC_SIDE_MAX) || !in_range(f->y, 0, IC_SIDE_MAX) || (!p->id && !p->number) || (f->gap && !f->has_gap) || (f->bg && !f->has_bg)))
        return IC_E_INVAL;
    if (!data || !n)
        return IC_E_INVAL;
    if (direct ? (n > (o->inflated ? IC_DEFLATED_MAX : IC_DATA_MAX) || o->inflated > IC_DATA_MAX) : !name_ok(data, n))
        return direct ? IC_E_BIG : IC_E_INVAL;
    if (direct ? (o->size || o->offset) : (o->size > IC_DATA_MAX || o->offset > OFFSET_MAX))
        return IC_E_INVAL;
    if (medium == IC_KM_FILE || medium == IC_KM_TEMP) {
        if (data[0] != '/' || (medium == IC_KM_TEMP && !has_tag(data, n)))
            return IC_E_INVAL;
    }
    if (o->format == IC_FMT_PNG) {
        int rc;
        if (o->width || o->height)
            return IC_E_INVAL;
        if (direct && !o->inflated && (rc = ic_png_info(data, n, NULL, NULL)) < 0)
            return rc;
    } else {
        if (!pixels_ok(o->width, o->height))
            return IC_E_RANGE;
        if (direct && raw != (size_t)o->width * (size_t)o->height * (size_t)bpp)
            return IC_E_RANGE;
    }
    simd_init();
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_G");
    iw_keyc(&w, 'a', act);
    iw_key(&w, 'f', o->format);
    if (o->inflated) {
        iw_keyc(&w, 'o', 'z');
        if (o->format == IC_FMT_PNG)
            iw_key(&w, 'S', (int64_t)o->inflated);
    }
    if (!direct)
        iw_keyc(&w, 't', medium);
    if (o->width)
        iw_key(&w, 's', o->width);
    if (o->height)
        iw_key(&w, 'v', o->height);
    if (o->size)
        iw_key(&w, 'S', (int64_t)o->size);
    if (o->offset)
        iw_key(&w, 'O', (int64_t)o->offset);
    put_ids(&w, p, act == IC_KA_DISPLAY);
    if (act == IC_KA_DISPLAY)
        put_place(&w, p);
    if (act == IC_KA_FRAME) {
        if (f->x)
            iw_key(&w, 'x', f->x);
        if (f->y)
            iw_key(&w, 'y', f->y);
        if (f->base)
            iw_key(&w, 'c', f->base);
        if (f->edit)
            iw_key(&w, 'r', f->edit);
        if (f->has_gap)
            iw_key(&w, 'z', f->gap);
        if (f->overwrite)
            iw_key(&w, 'X', 1);
        if (f->has_bg)
            iw_key(&w, 'Y', f->bg);
    }
    body(&w, act == IC_KA_FRAME, data, n);
    return iw_done(&w);
}

int ic_kitty_deflate(ic_ksend_t* o, const uint8_t* data, size_t n, uint8_t** z, size_t* zn)
{
    ptrdiff_t rc;
    *z = NULL;
    *zn = 0;
    if (o->inflated || (o->medium && o->medium != IC_KM_DIRECT))
        return IC_E_INVAL;
    rc = ic_kitty_send(NULL, 0, o, data, n);
    if (rc < 0)
        return (int)rc;
    if (dyn_zlib_deflate(data, n, 6, NULL, z, zn))
        return IC_E_NOMEM;
    o->inflated = n;
    return 0;
}

static int letter(uint8_t c)
{
    return c >= 'a' && c <= 'z' ? c - 'a' : c >= 'A' && c <= 'Z' ? c - 'A' + 26 : -1;
}

static int reply_u32(const uint8_t* p, size_t n, uint32_t* out)
{
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9')
            return 0;
        v = v * 10u + (uint64_t)(p[i] - '0');
        if (v > 0xFFFFFFFFu)
            return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static size_t reply_keys(const uint8_t* p, size_t i, size_t end, ic_kreply_t* r)
{
    for (;;) {
        size_t s;
        int k;
        if (end - i < 2 || (k = letter(p[i])) < 0 || p[i + 1] != '=' || r->val_len[k])
            return 0;
        i += 2;
        s = i;
        while (i < end && (letter(p[i]) >= 0 || (p[i] >= '0' && p[i] <= '9') || p[i] == '-'))
            i++;
        if (i == s || i >= end || (p[i] != ',' && p[i] != ';'))
            return 0;
        r->val[k] = (uint16_t)s;
        r->val_len[k] = (uint16_t)(i - s);
        if (p[i++] == ';')
            return i;
    }
}

int ic_kitty_reply(const uint8_t* p, size_t n, ic_kreply_t* r)
{
    size_t i = 0, end = n, k, c;
    uint32_t* const id[3] = { &r->id, &r->number, &r->placement };
    static const char name[3] = { 'i', 'I', 'p' };
    memset(r, 0, sizeof *r);
    if (!p || !n)
        return IC_E_FORMAT;
    if (n > IC_REPLY_MAX)
        return IC_E_BIG;
    if (p[0] == 0x1b) {
        if (n < 4 || p[1] != '_' || p[n - 2] != 0x1b || p[n - 1] != '\\')
            return IC_E_FORMAT;
        i = 2;
        end = n - 2;
    }
    if (i >= end || p[i] != 'G' || !(i = reply_keys(p, i + 1, end, r)) || i >= end)
        return IC_E_FORMAT;
    for (c = 0; c < 3; c++) {
        int at = letter((uint8_t)name[c]);
        if (r->val_len[at] && !reply_u32(p + r->val[at], r->val_len[at], id[c]))
            return IC_E_FORMAT;
    }
    if (!r->id && !r->number)
        return IC_E_FORMAT;
    for (k = i; k < end; k++)
        if (p[k] < 0x20 || p[k] > 0x7e)
            return IC_E_FORMAT;
    r->msg = (uint16_t)i;
    r->msg_len = (uint16_t)(end - i);
    r->ok = end - i == 2 && p[i] == 'O' && p[i + 1] == 'K';
    for (k = i; k < end && ((p[k] >= 'A' && p[k] <= 'Z') || (p[k] >= '0' && p[k] <= '9') || p[k] == '_'); k++)
        ;
    if (!r->ok && k > i && k < end && p[k] == ':') {
        r->code = (uint16_t)i;
        r->code_len = (uint16_t)(k - i);
        r->msg = (uint16_t)(k + 1);
        r->msg_len = (uint16_t)(end - k - 1);
    }
    return 0;
}

ptrdiff_t ic_kitty_place(char* out, size_t cap, const ic_kplace_t* p)
{
    iw_t w;
    if (!ids_ok(p) || !!p->id == !!p->number || !place_ok(p))
        return IC_E_INVAL;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_Ga=p");
    w.keys = 1;
    put_ids(&w, p, 1);
    put_place(&w, p);
    iw_str(&w, "\x1b\\");
    return iw_done(&w);
}

enum { U_ID = 1,
    U_NUM = 2,
    U_PL = 4,
    U_X = 8,
    U_Y = 16,
    U_Z = 32 };

static int delete_uses(int what)
{
    switch (what | 0x20) {
    case 'a':
    case 'c':
        return 0;
    case 'i':
        return U_ID | U_PL;
    case 'n':
        return U_NUM | U_PL;
    case 'f':
        return U_ID | U_NUM;
    case 'p':
        return U_X | U_Y;
    case 'q':
        return U_X | U_Y | U_Z;
    case 'r':
        return U_X | U_Y;
    case 'x':
        return U_X;
    case 'y':
        return U_Y;
    case 'z':
        return U_Z;
    default:
        return -1;
    }
}

ptrdiff_t ic_kitty_delete(char* out, size_t cap, const ic_kdelete_t* d)
{
    iw_t w;
    int u = delete_uses(d->what), need;
    int have = (d->id ? U_ID : 0) | (d->number ? U_NUM : 0) | (d->placement ? U_PL : 0) | (d->x ? U_X : 0) | (d->y ? U_Y : 0) | (d->has_z ? U_Z : 0);
    if (u < 0 || !in_range(d->quiet, 0, 2) || (!d->has_z && d->z) || (have & ~u))
        return IC_E_INVAL;
    switch (d->what | 0x20) {
    case 'i':
        need = U_ID;
        break;
    case 'n':
        need = U_NUM;
        break;
    case 'p':
    case 'r':
        need = U_X | U_Y;
        break;
    case 'q':
        need = U_X | U_Y | U_Z;
        break;
    case 'f':
        need = 0;
        break;
    default:
        need = u;
        break;
    }
    if ((have & need) != need || ((d->what | 0x20) == 'f' && (have & U_ID) && (have & U_NUM)))
        return IC_E_INVAL;
    if (d->x > IC_DIM_MAX && (d->what | 0x20) != 'r')
        return IC_E_RANGE;
    if (d->y > IC_DIM_MAX && (d->what | 0x20) != 'r')
        return IC_E_RANGE;
    if ((d->what | 0x20) == 'r' && d->x > d->y)
        return IC_E_RANGE;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_Ga=d,d=");
    iw_c(&w, (char)d->what);
    w.keys = 2;
    if (d->id)
        iw_key(&w, 'i', d->id);
    if (d->number)
        iw_key(&w, 'I', d->number);
    if (d->placement)
        iw_key(&w, 'p', d->placement);
    if (d->x)
        iw_key(&w, 'x', d->x);
    if (d->y)
        iw_key(&w, 'y', d->y);
    if (d->has_z)
        iw_key(&w, 'z', d->z);
    if (d->quiet)
        iw_key(&w, 'q', d->quiet);
    iw_str(&w, "\x1b\\");
    return iw_done(&w);
}

ptrdiff_t ic_kitty_animate(char* out, size_t cap, const ic_kanim_t* a)
{
    iw_t w;
    if (!!a->id == !!a->number || !in_range(a->state, 0, 3) || !in_range(a->quiet, 0, 2) || (a->gap && !a->has_gap))
        return IC_E_INVAL;
    if (!a->state && !a->edit && !a->current && !a->loops && !a->has_gap)
        return IC_E_INVAL;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_Ga=a");
    w.keys = 1;
    if (a->id)
        iw_key(&w, 'i', a->id);
    if (a->number)
        iw_key(&w, 'I', a->number);
    if (a->state)
        iw_key(&w, 's', a->state);
    if (a->edit)
        iw_key(&w, 'r', a->edit);
    if (a->has_gap)
        iw_key(&w, 'z', a->gap);
    if (a->current)
        iw_key(&w, 'c', a->current);
    if (a->loops)
        iw_key(&w, 'v', a->loops);
    if (a->quiet)
        iw_key(&w, 'q', a->quiet);
    iw_str(&w, "\x1b\\");
    return iw_done(&w);
}

ptrdiff_t ic_kitty_compose(char* out, size_t cap, const ic_kcompose_t* c)
{
    iw_t w;
    if (!!c->id == !!c->number || !c->src || !c->dst || !in_range(c->quiet, 0, 2))
        return IC_E_INVAL;
    if (!in_range(c->dx, 0, IC_SIDE_MAX) || !in_range(c->dy, 0, IC_SIDE_MAX) || !in_range(c->sx, 0, IC_SIDE_MAX) || !in_range(c->sy, 0, IC_SIDE_MAX) || !in_range(c->w, 0, IC_SIDE_MAX) || !in_range(c->h, 0, IC_SIDE_MAX))
        return IC_E_INVAL;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_Ga=c");
    w.keys = 1;
    if (c->id)
        iw_key(&w, 'i', c->id);
    if (c->number)
        iw_key(&w, 'I', c->number);
    iw_key(&w, 'r', c->src);
    iw_key(&w, 'c', c->dst);
    if (c->dx)
        iw_key(&w, 'x', c->dx);
    if (c->dy)
        iw_key(&w, 'y', c->dy);
    if (c->w)
        iw_key(&w, 'w', c->w);
    if (c->h)
        iw_key(&w, 'h', c->h);
    if (c->sx)
        iw_key(&w, 'X', c->sx);
    if (c->sy)
        iw_key(&w, 'Y', c->sy);
    if (c->overwrite)
        iw_key(&w, 'C', 1);
    if (c->quiet)
        iw_key(&w, 'q', c->quiet);
    iw_str(&w, "\x1b\\");
    return iw_done(&w);
}

ptrdiff_t ic_kitty_query(char* out, size_t cap, const ic_kquery_t* q)
{
    iw_t w;
    int f = q->feature;
    if (!q->id)
        return IC_E_INVAL;
    iw_init(&w, out, cap);
    iw_str(&w, "\x1b_G");
    if (!f) {
        int fmt = q->format ? q->format : IC_FMT_RGB, bpp = pixel_bytes(fmt);
        if (!bpp || place_geometry_used(&q->place) || q->place.id || q->place.number || q->place.placement || q->place.quiet)
            return IC_E_INVAL;
        iw_str(&w, "i=");
        iw_u(&w, q->id);
        iw_str(&w, ",s=1,v=1,a=q,t=d,f=");
        iw_u(&w, (uint64_t)fmt);
        iw_c(&w, ';');
        iw_str(&w, bpp == 1 ? "AA==" : bpp == 2 ? "AAA=" : bpp == 3 ? "AAAA" : "AAAAAA==");
        iw_str(&w, "\x1b\\");
        return iw_done(&w);
    }
    if (q->format || !strchr("acdfpqtT", f) || q->place.id || q->place.number || q->place.placement || q->place.quiet || !place_ok(&q->place))
        return IC_E_INVAL;
    iw_keyc(&w, 'a', 'q');
    iw_key(&w, 'i', q->id);
    iw_keyc(&w, 'e', f);
    put_place(&w, &q->place);
    iw_str(&w, "\x1b\\");
    return iw_done(&w);
}

ptrdiff_t ic_kitty_placeholders(char* out, size_t cap, const ic_kph_t* p)
{
    iw_t w;
    ansi_style_t st;
    ansi_profile_t pr;
    char sgr[96];
    ptrdiff_t sn;
    int r, c;
    uint32_t id = p->id;
    if (!id || p->cols < 1 || p->cols > IC_PLACEHOLDERS || p->rows < 1 || p->rows > IC_PLACEHOLDERS)
        return IC_E_INVAL;
    if (p->indexed ? (id > 255 || p->placement > 255) : p->placement > 0xFFFFFFu)
        return IC_E_RANGE;
    memset(&st, 0, sizeof st);
    if (p->indexed) {
        st.fg = (ansi_color_t) { 1, (uint8_t)id, 0, 0 };
        if (p->placement)
            st.ul = (ansi_color_t) { 1, (uint8_t)p->placement, 0, 0 };
    } else {
        st.fg = (ansi_color_t) { 2, (uint8_t)(id >> 16), (uint8_t)(id >> 8), (uint8_t)id };
        if (p->placement)
            st.ul = (ansi_color_t) { 2, (uint8_t)(p->placement >> 16), (uint8_t)(p->placement >> 8), (uint8_t)p->placement };
    }
    pr.depth = p->indexed ? ANSI_DEPTH_256 : ANSI_DEPTH_TRUE;
    pr.caps = ANSI_CAP_UL_COLOR;
    sn = ansi_sgr(sgr, sizeof sgr, &st, pr);
    if (sn < 0 || (size_t)sn > sizeof sgr)
        return IC_E_RANGE;
    iw_init(&w, out, cap);
    for (r = 0; r < p->rows; r++) {
        if (r)
            iw_c(&w, '\n');
        iw_mem(&w, sgr, (size_t)sn);
        for (c = 0; c < p->cols; c++) {
            iw_utf8(&w, 0x10EEEE);
            iw_utf8(&w, ic_diacritics[r]);
            iw_utf8(&w, ic_diacritics[c]);
            if (!p->indexed && (id >> 24))
                iw_utf8(&w, ic_diacritics[id >> 24]);
        }
        iw_str(&w, "\x1b[0m");
    }
    return iw_done(&w);
}
