#include <limits.h>

#include "ic-int.h"

#define NBINS 65536u
#define HBITS 10
#define HSIZE (1u << HBITS)
#define EMPTY 0xFFFFFFFFu
#define UNKNOWN 0xFFFFu

int ic_img_ok(const ic_img_t* im)
{
    size_t row;
    if (!im || !im->px || (im->channels != 3 && im->channels != 4))
        return IC_E_INVAL;
    if (im->w < 1 || im->h < 1 || im->w > IC_SIDE_MAX || im->h > IC_SIDE_MAX || (size_t)im->w * (size_t)im->h > IC_PIXELS_MAX)
        return IC_E_RANGE;
    row = (size_t)im->w * (size_t)im->channels;
    if (im->stride && im->stride < row)
        return IC_E_INVAL;
    return 0;
}

int ic_pix_init(ic_pix_t* k, const ic_img_t* im, int alpha_cut, int has_bg, const uint8_t* bg)
{
    int rc = ic_img_ok(im);
    if (rc)
        return rc;
    if (alpha_cut < 0 || alpha_cut > 255 || (has_bg && !bg))
        return IC_E_INVAL;
    memset(k, 0, sizeof *k);
    k->ch = im->channels;
    k->cut = alpha_cut ? alpha_cut : 128;
    k->has_bg = has_bg;
    if (has_bg)
        memcpy(k->bg, bg, 3);
    return 0;
}

static void snap(uint8_t* c)
{
    int i;
    for (i = 0; i < 3; i++) {
        int pct = (c[i] * 100 + 127) / 255;
        c[i] = (uint8_t)((pct * 255 + 50) / 100);
    }
}

static void green_order(const uint8_t (*pal)[3], int n, uint8_t* ord)
{
    int i, j;
    for (i = 0; i < n; i++) {
        uint8_t v = (uint8_t)i;
        for (j = i; j > 0 && pal[ord[j - 1]][1] > pal[v][1]; j--)
            ord[j] = ord[j - 1];
        ord[j] = v;
    }
}

static int nearest_fast(const uint8_t (*pal)[3], const uint8_t* ord, int n, int r, int g, int b)
{
    int lo = 0, hi = n, k, best = INT_MAX, bi = 0;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (pal[ord[mid]][1] < g)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (k = lo; k < n; k++) {
        const uint8_t* c = pal[ord[k]];
        int dg = g - c[1], dr = r - c[0], db = b - c[2], d;
        if (dg * dg > best)
            break;
        d = dr * dr + dg * dg + db * db;
        if (d < best || (d == best && ord[k] < bi)) {
            best = d;
            bi = ord[k];
        }
    }
    for (k = lo - 1; k >= 0; k--) {
        const uint8_t* c = pal[ord[k]];
        int dg = g - c[1], dr = r - c[0], db = b - c[2], d;
        if (dg * dg > best)
            break;
        d = dr * dr + dg * dg + db * db;
        if (d < best || (d == best && ord[k] < bi)) {
            best = d;
            bi = ord[k];
        }
    }
    return bi;
}

static int clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255
                               : v;
}

static int rdiv16(int e)
{
    return e >= 0 ? (e + 8) / 16 : -((-e + 8) / 16);
}

static const uint8_t bayer8[64] = { 0, 32, 8, 40, 2, 34, 10, 42, 48, 16, 56, 24, 50, 18, 58, 26, 12, 44, 4, 36, 14, 46, 6, 38, 60, 28, 52, 20, 62, 30, 54, 22,
    3, 35, 11, 43, 1, 33, 9, 41, 51, 19, 59, 27, 49, 17, 57, 25, 15, 47, 7, 39, 13, 45, 5, 37, 63, 31, 55, 23, 61, 29, 53, 21 };

static unsigned key565(int r, int g, int b)
{
    return (unsigned)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

typedef struct {
    uint32_t n;
    uint64_t s[3];
} bin_t;

typedef struct {
    uint32_t n;
    uint8_t m[3];
    uint16_t key;
} item_t;

typedef struct {
    uint32_t lo, hi, count;
    uint8_t axis, rg;
} box_t;

static void box_stat(box_t* b, const item_t* items, const uint32_t* idx)
{
    uint8_t mn[3] = { 255, 255, 255 }, mx[3] = { 0, 0, 0 };
    uint32_t j;
    int r, rg = 0, a = 0;
    b->rg = 0;
    b->axis = 0;
    if (b->hi - b->lo < 2)
        return;
    for (j = b->lo; j < b->hi; j++)
        for (r = 0; r < 3; r++) {
            uint8_t v = items[idx[j]].m[r];
            if (v < mn[r])
                mn[r] = v;
            if (v > mx[r])
                mx[r] = v;
        }
    for (r = 0; r < 3; r++)
        if (mx[r] - mn[r] > rg) {
            rg = mx[r] - mn[r];
            a = r;
        }
    b->rg = (uint8_t)rg;
    b->axis = (uint8_t)a;
}

static void* A(const ic_quant_t* q, size_t n)
{
    return ic_realloc(q->alloc, NULL, n ? n : 1);
}

static void F(const ic_quant_t* q, void* p)
{
    ic_realloc(q->alloc, p, 0);
}

static int mul_ok(size_t a, size_t b)
{
    return !b || a <= SIZE_MAX / b;
}

static int exact_pass(const ic_img_t* im, const ic_pix_t* k, int limit, uint32_t* keys, uint16_t* vals, uint32_t* order, int* nd, int* trans)
{
    int x, y, n = 0, t = 0;
    uint32_t pk = EMPTY;
    for (y = 0; y < im->h; y++) {
        const uint8_t* p = ic_px(im, 0, y);
        for (x = 0; x < im->w; x++, p += im->channels) {
            uint8_t c[3];
            uint32_t key, h;
            if (!ic_pix(k, p, c)) {
                t = 1;
                continue;
            }
            key = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
            if (key == pk)
                continue;
            pk = key;
            h = (key * 2654435761u) >> (32 - HBITS);
            while (keys[h] != EMPTY && keys[h] != key)
                h = (h + 1) & (HSIZE - 1);
            if (keys[h] == EMPTY) {
                if (n >= limit)
                    return 0;
                keys[h] = key;
                vals[h] = (uint16_t)n;
                order[n++] = key;
            }
        }
    }
    *nd = n;
    *trans = t;
    return 1;
}

static void exact_map(const ic_img_t* im, const ic_pix_t* k, const uint32_t* keys, const uint16_t* vals, int tidx, uint8_t* idx)
{
    int x, y;
    uint32_t pk = EMPTY;
    uint8_t pv = 0;
    for (y = 0; y < im->h; y++) {
        const uint8_t* p = ic_px(im, 0, y);
        uint8_t* o = idx + (size_t)y * (size_t)im->w;
        for (x = 0; x < im->w; x++, p += im->channels) {
            uint8_t c[3];
            uint32_t key, h;
            if (!ic_pix(k, p, c)) {
                o[x] = (uint8_t)(tidx >= 0 ? tidx : 0);
                continue;
            }
            key = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
            if (key == pk) {
                o[x] = pv;
                continue;
            }
            h = (key * 2654435761u) >> (32 - HBITS);
            while (keys[h] != key && keys[h] != EMPTY)
                h = (h + 1) & (HSIZE - 1);
            o[x] = keys[h] == key ? (uint8_t)vals[h] : 0;
            pk = key;
            pv = o[x];
        }
    }
}

static int quantize_exact(ic_indexed_t* out, const ic_img_t* im, const ic_pix_t* k, int colors, const ic_quant_t* q, int* done)
{
    uint32_t* keys = (uint32_t*)A(q, HSIZE * sizeof *keys);
    uint16_t* vals = (uint16_t*)A(q, HSIZE * sizeof *vals);
    uint32_t order[IC_COLORS_MAX + 1];
    int nd = 0, trans = 0, i, ok;
    *done = 0;
    if (!keys || !vals) {
        F(q, keys);
        F(q, vals);
        return IC_E_NOMEM;
    }
    for (i = 0; i < (int)HSIZE; i++)
        keys[i] = EMPTY;
    ok = exact_pass(im, k, colors, keys, vals, order, &nd, &trans);
    if (ok && nd + trans <= colors) {
        for (i = 0; i < nd; i++) {
            out->pal[i][0] = (uint8_t)(order[i] >> 16);
            out->pal[i][1] = (uint8_t)(order[i] >> 8);
            out->pal[i][2] = (uint8_t)order[i];
            snap(out->pal[i]);
        }
        if (trans) {
            memset(out->pal[nd], 0, 3);
            out->transparent = nd;
            out->ncol = nd + 1;
        } else {
            out->transparent = -1;
            out->ncol = nd ? nd : 1;
        }
        if (!nd && !trans)
            memset(out->pal[0], 0, 3);
        exact_map(im, k, keys, vals, out->transparent, out->idx);
        *done = 1;
    }
    F(q, keys);
    F(q, vals);
    return 0;
}

static int fixed_levels(int avail, int* lv)
{
    if (avail >= 256) {
        lv[0] = lv[1] = 8;
        lv[2] = 4;
    } else if (avail >= 8) {
        int l = avail >= 216 ? 6 : avail >= 125 ? 5
            : avail >= 64                       ? 4
            : avail >= 27                       ? 3
                                                : 2;
        lv[0] = lv[1] = lv[2] = l;
    } else
        return 1;
    return 0;
}

static int quantize_fixed(ic_indexed_t* out, const ic_img_t* im, const ic_pix_t* k, int colors, const ic_quant_t* q, int trans_any)
{
    int avail = colors - (trans_any ? 1 : 0), lv[3] = { 0, 0, 0 }, grey = fixed_levels(avail, lv), n, i, r, g, b, x, y, w = im->w, tidx;
    int* err = NULL;
    n = grey ? avail : lv[0] * lv[1] * lv[2];
    if (grey) {
        for (i = 0; i < n; i++) {
            out->pal[i][0] = out->pal[i][1] = out->pal[i][2] = (uint8_t)(n > 1 ? i * 255 / (n - 1) : 0);
            snap(out->pal[i]);
        }
        lv[0] = lv[1] = lv[2] = n;
    } else
        for (r = 0; r < lv[0]; r++)
            for (g = 0; g < lv[1]; g++)
                for (b = 0; b < lv[2]; b++) {
                    i = (r * lv[1] + g) * lv[2] + b;
                    out->pal[i][0] = (uint8_t)(r * 255 / (lv[0] - 1));
                    out->pal[i][1] = (uint8_t)(g * 255 / (lv[1] - 1));
                    out->pal[i][2] = (uint8_t)(b * 255 / (lv[2] - 1));
                    snap(out->pal[i]);
                }
    tidx = trans_any ? n : -1;
    if (tidx >= 0)
        memset(out->pal[tidx], 0, 3);
    if (q->dither == IC_D_FLOYD) {
        err = (int*)A(q, 2 * (size_t)(w + 2) * 3 * sizeof *err);
        if (!err)
            return IC_E_NOMEM;
        memset(err, 0, 2 * (size_t)(w + 2) * 3 * sizeof *err);
    }
    for (y = 0; y < im->h; y++) {
        const uint8_t* p = ic_px(im, 0, y);
        uint8_t* o = out->idx + (size_t)y * (size_t)w;
        int* cur = err ? err + (size_t)(y & 1) * (size_t)(w + 2) * 3 + 3 : NULL;
        int* nxt = err ? err + (size_t)((y & 1) ^ 1) * (size_t)(w + 2) * 3 + 3 : NULL;
        if (nxt)
            memset(nxt - 3, 0, (size_t)(w + 2) * 3 * sizeof *nxt);
        for (x = 0; x < w; x++, p += im->channels) {
            uint8_t c[3];
            int v[3], lvl[3], j;
            if (!ic_pix(k, p, c)) {
                o[x] = (uint8_t)(tidx >= 0 ? tidx : 0);
                if (cur)
                    cur[x * 3] = cur[x * 3 + 1] = cur[x * 3 + 2] = 0;
                continue;
            }
            for (j = 0; j < 3; j++) {
                v[j] = grey ? (c[0] * 299 + c[1] * 587 + c[2] * 114) / 1000 : c[j];
                if (cur)
                    v[j] = clamp8(v[j] + rdiv16(cur[x * 3 + j]));
                else if (q->dither == IC_D_ORDERED)
                    v[j] = clamp8(v[j] + ((int)bayer8[((y & 7) << 3) | (x & 7)] * 2 - 63) * (255 / (lv[j] > 1 ? lv[j] - 1 : 1)) / 128);
                lvl[j] = (v[j] * (lv[j] - 1) + 127) / 255;
            }
            if (grey)
                lvl[1] = lvl[2] = lvl[0];
            o[x] = (uint8_t)(grey ? lvl[0] : (lvl[0] * lv[1] + lvl[1]) * lv[2] + lvl[2]);
            if (cur) {
                const uint8_t* pc = out->pal[o[x]];
                for (j = 0; j < 3; j++) {
                    int e = (grey ? v[0] : v[j]) - pc[j];
                    cur[(x + 1) * 3 + j] += e * 7;
                    nxt[(x - 1) * 3 + j] += e * 3;
                    nxt[x * 3 + j] += e * 5;
                    nxt[(x + 1) * 3 + j] += e;
                }
            }
        }
    }
    F(q, err);
    out->ncol = tidx >= 0 ? tidx + 1 : n;
    out->transparent = tidx;
    return 0;
}

static int cbrt_ceil(int n)
{
    int r = 1;
    while (r * r * r < n)
        r++;
    return r;
}

static int cmp_axis_count(const item_t* it, int axis, uint32_t* idx, uint32_t* tmp, uint32_t lo, uint32_t hi)
{
    uint32_t cnt[257], i;
    memset(cnt, 0, sizeof cnt);
    for (i = lo; i < hi; i++)
        cnt[it[idx[i]].m[axis] + 1u]++;
    for (i = 0; i < 256; i++)
        cnt[i + 1] += cnt[i];
    for (i = lo; i < hi; i++)
        tmp[lo + cnt[it[idx[i]].m[axis]]++] = idx[i];
    memcpy(idx + lo, tmp + lo, (size_t)(hi - lo) * sizeof *idx);
    return 0;
}

static int quantize_median(ic_indexed_t* out, const ic_img_t* im, const ic_pix_t* k, int cmax, const ic_quant_t* q, int* trans_out)
{
    bin_t* bins = (bin_t*)A(q, NBINS * sizeof *bins);
    item_t* items = NULL;
    uint32_t *idx = NULL, *tmp = NULL;
    uint16_t* map = NULL;
    box_t* boxes = NULL;
    uint32_t nb = 0, i, nbox = 1;
    int x, y, trans = 0, rc = 0, c;
    if (!bins)
        return IC_E_NOMEM;
    memset(bins, 0, NBINS * sizeof *bins);
    for (y = 0; y < im->h; y++) {
        const uint8_t* p = ic_px(im, 0, y);
        for (x = 0; x < im->w; x++, p += im->channels) {
            uint8_t v[3];
            bin_t* b;
            if (!ic_pix(k, p, v)) {
                trans = 1;
                continue;
            }
            b = &bins[key565(v[0], v[1], v[2])];
            b->n++;
            b->s[0] += v[0];
            b->s[1] += v[1];
            b->s[2] += v[2];
        }
    }
    for (i = 0; i < NBINS; i++)
        nb += bins[i].n != 0;
    *trans_out = trans;
    if (trans && cmax > 1)
        cmax--;
    items = (item_t*)A(q, (size_t)(nb ? nb : 1) * sizeof *items);
    idx = (uint32_t*)A(q, (size_t)(nb ? nb : 1) * sizeof *idx);
    tmp = (uint32_t*)A(q, (size_t)(nb ? nb : 1) * sizeof *tmp);
    map = (uint16_t*)A(q, NBINS * sizeof *map);
    boxes = (box_t*)A(q, (size_t)cmax * sizeof *boxes);
    if (!items || !idx || !tmp || !map || !boxes) {
        rc = IC_E_NOMEM;
        goto done;
    }
    for (i = 0, c = 0; i < NBINS; i++)
        if (bins[i].n) {
            item_t* it = &items[c];
            it->n = bins[i].n;
            it->key = (uint16_t)i;
            it->m[0] = (uint8_t)((bins[i].s[0] + bins[i].n / 2) / bins[i].n);
            it->m[1] = (uint8_t)((bins[i].s[1] + bins[i].n / 2) / bins[i].n);
            it->m[2] = (uint8_t)((bins[i].s[2] + bins[i].n / 2) / bins[i].n);
            idx[c] = (uint32_t)c;
            c++;
        }
    F(q, bins);
    bins = NULL;
    boxes[0].lo = 0;
    boxes[0].hi = nb;
    boxes[0].count = 0;
    for (i = 0; i < nb; i++)
        boxes[0].count += items[i].n;
    box_stat(&boxes[0], items, idx);
    while (nbox < (uint32_t)cmax) {
        uint32_t bi, best = UINT32_MAX, j, cum, half, cut;
        uint64_t bscore = 0;
        int axis = 0, range = 0;
        for (bi = 0; bi < nbox; bi++) {
            uint64_t score = (uint64_t)boxes[bi].rg * boxes[bi].count;
            if (boxes[bi].rg && score > bscore) {
                bscore = score;
                best = bi;
                axis = boxes[bi].axis;
                range = boxes[bi].rg;
            }
        }
        if (best == UINT32_MAX || !range)
            break;
        cmp_axis_count(items, axis, idx, tmp, boxes[best].lo, boxes[best].hi);
        half = (boxes[best].count + 1) / 2;
        cum = 0;
        cut = boxes[best].lo;
        for (j = boxes[best].lo; j < boxes[best].hi - 1; j++) {
            cum += items[idx[j]].n;
            cut = j + 1;
            if (cum >= half)
                break;
        }
        {
            uint32_t lc = 0;
            for (j = boxes[best].lo; j < cut; j++)
                lc += items[idx[j]].n;
            boxes[nbox].lo = cut;
            boxes[nbox].hi = boxes[best].hi;
            boxes[nbox].count = boxes[best].count - lc;
            boxes[best].hi = cut;
            boxes[best].count = lc;
            box_stat(&boxes[best], items, idx);
            box_stat(&boxes[nbox], items, idx);
            nbox++;
        }
    }
    for (i = 0; i < nbox; i++) {
        uint64_t s[3] = { 0, 0, 0 }, tot = 0;
        uint32_t j;
        for (j = boxes[i].lo; j < boxes[i].hi; j++) {
            const item_t* it = &items[idx[j]];
            s[0] += (uint64_t)it->m[0] * it->n;
            s[1] += (uint64_t)it->m[1] * it->n;
            s[2] += (uint64_t)it->m[2] * it->n;
            tot += it->n;
        }
        if (!tot)
            tot = 1;
        out->pal[i][0] = (uint8_t)((s[0] + tot / 2) / tot);
        out->pal[i][1] = (uint8_t)((s[1] + tot / 2) / tot);
        out->pal[i][2] = (uint8_t)((s[2] + tot / 2) / tot);
        snap(out->pal[i]);
    }
    {
        int np = (int)nbox;
        uint8_t ord[IC_COLORS_MAX];
        green_order(out->pal, np, ord);
        out->ncol = np;
        out->transparent = -1;
        if (trans) {
            memset(out->pal[np], 0, 3);
            out->transparent = np;
            out->ncol = np + 1;
        }
        for (i = 0; i < NBINS; i++)
            map[i] = UNKNOWN;
        for (i = 0; i < nb; i++)
            map[items[i].key] = (uint16_t)nearest_fast(out->pal, ord, np, items[i].m[0], items[i].m[1], items[i].m[2]);
        {
            int* err = NULL;
            int w = im->w;
            if (q->dither == IC_D_FLOYD) {
                err = (int*)A(q, 2 * (size_t)(w + 2) * 3 * sizeof *err);
                if (!err) {
                    rc = IC_E_NOMEM;
                    goto done;
                }
                memset(err, 0, 2 * (size_t)(w + 2) * 3 * sizeof *err);
            }
            for (y = 0; y < im->h; y++) {
                const uint8_t* p = ic_px(im, 0, y);
                uint8_t* o = out->idx + (size_t)y * (size_t)w;
                int* cur = err ? err + (size_t)(y & 1) * (size_t)(w + 2) * 3 + 3 : NULL;
                int* nxt = err ? err + (size_t)((y & 1) ^ 1) * (size_t)(w + 2) * 3 + 3 : NULL;
                int step = 256 / (cbrt_ceil((int)nbox) > 1 ? cbrt_ceil((int)nbox) : 1);
                if (nxt)
                    memset(nxt - 3, 0, (size_t)(w + 2) * 3 * sizeof *nxt);
                for (x = 0; x < w; x++, p += im->channels) {
                    uint8_t v[3];
                    int j, a[3];
                    unsigned key;
                    if (!ic_pix(k, p, v)) {
                        o[x] = (uint8_t)(out->transparent >= 0 ? out->transparent : 0);
                        if (cur)
                            cur[x * 3] = cur[x * 3 + 1] = cur[x * 3 + 2] = 0;
                        continue;
                    }
                    for (j = 0; j < 3; j++) {
                        a[j] = v[j];
                        if (cur)
                            a[j] = clamp8(a[j] + rdiv16(cur[x * 3 + j]));
                        else if (q->dither == IC_D_ORDERED)
                            a[j] = clamp8(a[j] + ((int)bayer8[((y & 7) << 3) | (x & 7)] * 2 - 63) * step / 128);
                    }
                    key = key565(a[0], a[1], a[2]);
                    if (map[key] == UNKNOWN)
                        map[key] = (uint16_t)nearest_fast(out->pal, ord, np, (a[0] & 0xF8) | 4, (a[1] & 0xFC) | 2, (a[2] & 0xF8) | 4);
                    o[x] = (uint8_t)map[key];
                    if (cur) {
                        const uint8_t* pc = out->pal[o[x]];
                        for (j = 0; j < 3; j++) {
                            int e = a[j] - pc[j];
                            cur[(x + 1) * 3 + j] += e * 7;
                            nxt[(x - 1) * 3 + j] += e * 3;
                            nxt[x * 3 + j] += e * 5;
                            nxt[(x + 1) * 3 + j] += e;
                        }
                    }
                }
            }
            F(q, err);
        }
    }
done:
    F(q, bins);
    F(q, items);
    F(q, idx);
    F(q, tmp);
    F(q, map);
    F(q, boxes);
    return rc;
}

void ic_indexed_free(ic_indexed_t* im, ic_alloc_fn alloc)
{
    if (im && im->idx)
        ic_realloc(alloc, im->idx, 0);
    if (im)
        im->idx = NULL;
}

int ic_quantize(ic_indexed_t* out, const ic_img_t* img, const ic_quant_t* q)
{
    ic_pix_t k;
    int colors = q->colors ? q->colors : IC_COLORS_MAX, rc, done = 0, trans = 0;
    memset(out, 0, sizeof *out);
    out->transparent = -1;
    rc = ic_pix_init(&k, img, q->alpha_cut, q->has_bg, q->bg);
    if (rc)
        return rc;
    if (colors < 2 || colors > IC_COLORS_MAX || (q->method != IC_Q_MEDIAN && q->method != IC_Q_FIXED) || q->dither < IC_D_NONE || q->dither > IC_D_FLOYD)
        return IC_E_INVAL;
    if (!mul_ok((size_t)img->w, (size_t)img->h))
        return IC_E_RANGE;
    out->w = img->w;
    out->h = img->h;
    out->idx = (uint8_t*)A(q, (size_t)img->w * (size_t)img->h);
    if (!out->idx)
        return IC_E_NOMEM;
    if (q->method == IC_Q_FIXED) {
        int y, x;
        if (k.ch == 4 && !k.has_bg)
            for (y = 0; y < img->h && !trans; y++) {
                const uint8_t* p = ic_px(img, 0, y);
                for (x = 0; x < img->w; x++, p += 4)
                    if (p[3] < k.cut) {
                        trans = 1;
                        break;
                    }
            }
        rc = quantize_fixed(out, img, &k, colors, q, trans);
    } else {
        rc = quantize_exact(out, img, &k, colors, q, &done);
        if (!rc && !done)
            rc = quantize_median(out, img, &k, colors, q, &trans);
    }
    if (rc)
        ic_indexed_free(out, q->alloc);
    return rc;
}
