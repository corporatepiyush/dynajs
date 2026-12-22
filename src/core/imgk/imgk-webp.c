#include "imgk-int.h"

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t pos;
    uint64_t buf;
    int cnt;
} Vp8lBr;

static uint32_t vp8l_read_bits(Vp8lBr* br, int n, int* err)
{
    if (n == 0)
        return 0;
    while (br->cnt < n) {
        if (br->pos >= br->len) {
            *err = IMGK_ERR_FORMAT;
            return 0;
        }
        br->buf |= (uint64_t)br->data[br->pos++] << br->cnt;
        br->cnt += 8;
    }
    uint32_t v = (uint32_t)(br->buf & ((1ull << n) - 1ull));
    br->buf >>= n;
    br->cnt -= n;
    return v;
}

typedef struct {
    int16_t* lut_sym;
    uint8_t* lut_len;
    int max_bits;
    int num_syms;
    int simple;
    int simple_cnt;
    uint16_t simple_syms[2];
    int counts[16];
    uint16_t* syms;
} Vp8lHuff;

static void vp8l_huff_free(Vp8lHuff* h)
{
    if (!h) return;
    free(h->lut_sym);
    free(h->lut_len);
    free(h->syms);
    memset(h, 0, sizeof(*h));
}

static int vp8l_huff_build(Vp8lHuff* h, const uint8_t* lengths, int num_syms)
{
    memset(h, 0, sizeof(*h));
    h->num_syms = num_syms;
    int maxb = 0;
    int nonzero = 0;
    int single_sym = 0;
    for (int i = 0; i < num_syms; i++) {
        if (lengths[i] > 15)
            return IMGK_ERR_FORMAT;
        if (lengths[i] > 0) {
            h->counts[lengths[i]]++;
            if (lengths[i] > maxb) maxb = lengths[i];
            single_sym = i;
            nonzero++;
        }
    }
    if (nonzero == 0)
        return IMGK_ERR_FORMAT;
    if (nonzero == 1) {
        h->simple = 1;
        h->simple_cnt = 1;
        h->simple_syms[0] = (uint16_t)single_sym;
        return IMGK_OK;
    }

    int left = 1;
    for (int b = 1; b <= 15; b++) {
        left <<= 1;
        left -= h->counts[b];
        if (left < 0)
            return IMGK_ERR_FORMAT;
    }

    h->max_bits = maxb;
    h->syms = (uint16_t*)malloc((size_t)num_syms * sizeof(uint16_t));
    if (!h->syms)
        return IMGK_ERR_NOMEM;

    int offsets[16];
    int total = 0;
    for (int b = 1; b <= 15; b++) {
        offsets[b] = total;
        total += h->counts[b];
    }
    for (int i = 0; i < num_syms; i++) {
        if (lengths[i] > 0)
            h->syms[offsets[lengths[i]]++] = (uint16_t)i;
    }

    int lut_sz = 1 << (maxb <= 10 ? maxb : 10);
    h->lut_sym = (int16_t*)malloc((size_t)lut_sz * sizeof(int16_t));
    h->lut_len = (uint8_t*)calloc((size_t)lut_sz, 1);
    if (!h->lut_sym || !h->lut_len)
        return IMGK_ERR_NOMEM;
    for (int i = 0; i < lut_sz; i++)
        h->lut_sym[i] = -1;

    uint32_t code = 0;
    int k = 0;
    int lut_bits = (maxb <= 10 ? maxb : 10);
    for (int b = 1; b <= lut_bits; b++) {
        for (int c = 0; c < h->counts[b]; c++) {
            uint16_t sym = h->syms[k++];
            uint32_t rev = 0;
            for (int j = 0; j < b; j++)
                rev = (rev << 1) | ((code >> j) & 1u);
            uint32_t step = 1u << b;
            for (uint32_t idx = rev; idx < (uint32_t)lut_sz; idx += step) {
                h->lut_sym[idx] = (int16_t)sym;
                h->lut_len[idx] = (uint8_t)b;
            }
            code++;
        }
        code <<= 1;
    }
    return IMGK_OK;
}

static uint16_t vp8l_read_sym(Vp8lBr* br, const Vp8lHuff* h, int* err)
{
    if (h->simple) {
        if (h->simple_cnt == 1)
            return h->simple_syms[0];
        uint32_t b = vp8l_read_bits(br, 1, err);
        return h->simple_syms[b & 1u];
    }
    int lut_bits = h->max_bits <= 10 ? h->max_bits : 10;
    while (br->cnt < h->max_bits && br->pos < br->len) {
        br->buf |= (uint64_t)br->data[br->pos++] << br->cnt;
        br->cnt += 8;
    }
    uint32_t peek = (uint32_t)(br->buf & ((1u << lut_bits) - 1u));
    if (h->lut_len && h->lut_sym[peek] >= 0) {
        uint8_t bl = h->lut_len[peek];
        if (br->cnt < bl) {
            *err = IMGK_ERR_FORMAT;
            return 0;
        }
        br->buf >>= bl;
        br->cnt -= bl;
        return (uint16_t)h->lut_sym[peek];
    }
    int code = 0, first = 0, idx = 0;
    for (int len = 1; len <= h->max_bits; len++) {
        code |= (int)vp8l_read_bits(br, 1, err);
        if (*err != IMGK_OK) return 0;
        int cnt = h->counts[len];
        if (code - cnt < first)
            return h->syms[idx + (code - first)];
        idx += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    *err = IMGK_ERR_FORMAT;
    return 0;
}

static int vp8l_read_huff(Vp8lBr* br, int alpha_size, Vp8lHuff* h)
{
    int err = IMGK_OK;
    uint32_t simple = vp8l_read_bits(br, 1, &err);
    if (err != IMGK_OK) return err;
    if (simple) {
        memset(h, 0, sizeof(*h));
        h->simple = 1;
        uint32_t num = vp8l_read_bits(br, 1, &err) + 1u;
        uint32_t is8 = vp8l_read_bits(br, 1, &err);
        uint32_t s0 = vp8l_read_bits(br, is8 ? 8 : 1, &err);
        if (err != IMGK_OK || (int)s0 >= alpha_size) return IMGK_ERR_FORMAT;
        h->simple_cnt = (int)num;
        h->simple_syms[0] = (uint16_t)s0;
        if (num == 2u) {
            uint32_t s1 = vp8l_read_bits(br, 8, &err);
            if (err != IMGK_OK || (int)s1 >= alpha_size) return IMGK_ERR_FORMAT;
            h->simple_syms[1] = (uint16_t)s1;
        }
        return IMGK_OK;
    }

    static const uint8_t clc_order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    uint32_t num_clc = vp8l_read_bits(br, 4, &err) + 4u;
    if (err != IMGK_OK || num_clc > 19u) return IMGK_ERR_FORMAT;
    uint8_t clc_len[19];
    memset(clc_len, 0, sizeof(clc_len));
    for (uint32_t i = 0; i < num_clc; i++) {
        clc_len[clc_order[i]] = (uint8_t)vp8l_read_bits(br, 3, &err);
        if (err != IMGK_OK) return err;
    }
    Vp8lHuff clc_h;
    int rc = vp8l_huff_build(&clc_h, clc_len, 19);
    if (rc != IMGK_OK) {
        vp8l_huff_free(&clc_h);
        return rc;
    }

    uint32_t max_sym = (uint32_t)alpha_size;
    if (vp8l_read_bits(br, 1, &err)) {
        uint32_t nbits = 2u + 2u * vp8l_read_bits(br, 3, &err);
        max_sym = 2u + vp8l_read_bits(br, (int)nbits, &err);
        if (err != IMGK_OK || max_sym > (uint32_t)alpha_size) {
            vp8l_huff_free(&clc_h);
            return IMGK_ERR_FORMAT;
        }
    }
    if (err != IMGK_OK) {
        vp8l_huff_free(&clc_h);
        return err;
    }

    uint8_t* lens = (uint8_t*)calloc((size_t)alpha_size, 1);
    if (!lens) {
        vp8l_huff_free(&clc_h);
        return IMGK_ERR_NOMEM;
    }
    int prev_code = 8;
    uint32_t sym = 0;
    while (sym < max_sym && err == IMGK_OK) {
        uint16_t c = vp8l_read_sym(br, &clc_h, &err);
        if (err != IMGK_OK) break;
        if (c < 16u) {
            lens[sym++] = (uint8_t)c;
            if (c > 0) prev_code = (int)c;
        } else if (c == 16u) {
            uint32_t rep = 3u + vp8l_read_bits(br, 2, &err);
            while (rep-- > 0 && sym < max_sym)
                lens[sym++] = (uint8_t)prev_code;
        } else if (c == 17u) {
            uint32_t rep = 3u + vp8l_read_bits(br, 3, &err);
            while (rep-- > 0 && sym < max_sym)
                lens[sym++] = 0;
        } else if (c == 18u) {
            uint32_t rep = 11u + vp8l_read_bits(br, 7, &err);
            while (rep-- > 0 && sym < max_sym)
                lens[sym++] = 0;
        } else {
            err = IMGK_ERR_FORMAT;
        }
    }
    vp8l_huff_free(&clc_h);
    if (err == IMGK_OK)
        err = vp8l_huff_build(h, lens, alpha_size);
    free(lens);
    return err;
}

typedef struct {
    Vp8lHuff h[5];
} Vp8lGroup;

static int vp8l_read_prefix_val(Vp8lBr* br, uint16_t sym, int* err)
{
    if (sym < 4u)
        return (int)sym + 1;
    int extra = (int)((sym - 2u) >> 1u);
    int offset = (int)(2u + (sym & 1u)) << extra;
    int ex = (int)vp8l_read_bits(br, extra, err);
    return offset + ex + 1;
}

static int vp8l_decode_image_data(Vp8lBr* br, uint32_t width, uint32_t height, int top_level, uint32_t* out_argb);

typedef struct {
    int type;
    int bits;
    uint32_t gw, gh;
    uint32_t* data;
    uint32_t pal_size;
} Vp8lTransform;

static uint32_t vp8l_sub_samp_size(uint32_t size, int bits)
{
    uint32_t step = 1u << bits;
    return (size + step - 1u) >> bits;
}

static uint32_t vp8l_avg2(uint32_t a, uint32_t b)
{
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        uint32_t va = (a >> s) & 0xFFu;
        uint32_t vb = (b >> s) & 0xFFu;
        out |= (((va + vb) >> 1u) & 0xFFu) << s;
    }
    return out;
}

static uint32_t vp8l_clamp_add_sub_full(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        int v = (int)((a >> s) & 0xFFu) + (int)((b >> s) & 0xFFu) - (int)((c >> s) & 0xFFu);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out |= (uint32_t)v << s;
    }
    return out;
}

static uint32_t vp8l_clamp_add_sub_half(uint32_t a, uint32_t b)
{
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        int va = (int)((a >> s) & 0xFFu);
        int vb = (int)((b >> s) & 0xFFu);
        int v = va + (va - vb) / 2;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out |= (uint32_t)v << s;
    }
    return out;
}

static uint32_t vp8l_select(uint32_t a, uint32_t b, uint32_t c)
{
    int pa = 0, pb = 0;
    for (int s = 0; s < 32; s += 8) {
        int va = (int)((a >> s) & 0xFFu);
        int vb = (int)((b >> s) & 0xFFu);
        int vc = (int)((c >> s) & 0xFFu);
        int d1 = vb - vc;
        int d2 = va - vc;
        pa += (d1 < 0 ? -d1 : d1);
        pb += (d2 < 0 ? -d2 : d2);
    }
    return (pa <= pb) ? a : b;
}

static uint32_t vp8l_add_argb(uint32_t a, uint32_t b)
{
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        uint32_t v = (((a >> s) & 0xFFu) + ((b >> s) & 0xFFu)) & 0xFFu;
        out |= v << s;
    }
    return out;
}

static int8_t vp8l_s8(uint32_t v)
{
    return (int8_t)(v & 0xFFu);
}

static uint32_t vp8l_color_tx_delta(int8_t a, uint8_t b)
{
    return (uint32_t)((((int32_t)a * (int32_t)(int8_t)b) >> 5) & 0xFF);
}

static void vp8l_apply_inverse_transform(const Vp8lTransform* tx, uint32_t w, uint32_t h, uint32_t* px)
{
    if (tx->type == 2) {
        for (size_t i = 0; i < (size_t)w * h; i++) {
            uint32_t v = px[i];
            uint32_t g = (v >> 8) & 0xFFu;
            uint32_t r = (((v >> 16) & 0xFFu) + g) & 0xFFu;
            uint32_t b = ((v & 0xFFu) + g) & 0xFFu;
            px[i] = (v & 0xFF00FF00u) | (r << 16) | b;
        }
    } else if (tx->type == 1) {
        uint32_t mask = (1u << tx->bits) - 1u;
        for (uint32_t y = 0; y < h; y++) {
            uint32_t gy = y >> tx->bits;
            for (uint32_t x = 0; x < w; x++) {
                uint32_t gx = x >> tx->bits;
                uint32_t m = tx->data[(size_t)gy * tx->gw + gx];
                int8_t g2r = vp8l_s8(m);
                int8_t g2b = vp8l_s8(m >> 8);
                int8_t r2b = vp8l_s8(m >> 16);
                uint32_t p = px[(size_t)y * w + x];
                uint32_t g = (p >> 8) & 0xFFu;
                uint32_t r = ((p >> 16) + vp8l_color_tx_delta(g2r, (uint8_t)g)) & 0xFFu;
                uint32_t b = (p + vp8l_color_tx_delta(g2b, (uint8_t)g) + vp8l_color_tx_delta(r2b, (uint8_t)r)) & 0xFFu;
                px[(size_t)y * w + x] = (p & 0xFF00FF00u) | (r << 16) | b;
            }
            (void)mask;
        }
    } else if (tx->type == 0) {
        for (uint32_t x = 1; x < w; x++)
            px[x] = vp8l_add_argb(px[x], px[x - 1u]);
        for (uint32_t y = 1; y < h; y++) {
            uint32_t* row = px + (size_t)y * w;
            uint32_t* prev = px + (size_t)(y - 1u) * w;
            row[0] = vp8l_add_argb(row[0], prev[0]);
            uint32_t gy = y >> tx->bits;
            for (uint32_t x = 1; x < w; x++) {
                uint32_t gx = x >> tx->bits;
                uint32_t mode = (tx->data[(size_t)gy * tx->gw + gx] >> 8) & 0xFFu;
                uint32_t l = row[x - 1u];
                uint32_t t = prev[x];
                uint32_t tl = prev[x - 1u];
                uint32_t tr = (x + 1u < w) ? prev[x + 1u] : prev[w - 1u];
                uint32_t pred = 0xFF000000u;
                switch (mode) {
                case 0:  pred = 0xFF000000u; break;
                case 1:  pred = l; break;
                case 2:  pred = t; break;
                case 3:  pred = tr; break;
                case 4:  pred = tl; break;
                case 5:  pred = vp8l_avg2(vp8l_avg2(l, tr), t); break;
                case 6:  pred = vp8l_avg2(l, tl); break;
                case 7:  pred = vp8l_avg2(l, t); break;
                case 8:  pred = vp8l_avg2(tl, t); break;
                case 9:  pred = vp8l_avg2(t, tr); break;
                case 10: pred = vp8l_avg2(vp8l_avg2(l, tl), vp8l_avg2(t, tr)); break;
                case 11: pred = vp8l_select(l, t, tl); break;
                case 12: pred = vp8l_clamp_add_sub_full(l, t, tl); break;
                case 13: pred = vp8l_clamp_add_sub_half(vp8l_avg2(l, t), tl); break;
                default: pred = 0xFF000000u; break;
                }
                row[x] = vp8l_add_argb(row[x], pred);
            }
        }
        px[0] = vp8l_add_argb(px[0], 0xFF000000u);
    } else if (tx->type == 3) {
        int xbits = 0;
        if (tx->pal_size <= 2u) xbits = 3;
        else if (tx->pal_size <= 4u) xbits = 2;
        else if (tx->pal_size <= 16u) xbits = 1;
        uint32_t packed_w = vp8l_sub_samp_size(w, xbits);
        uint32_t bits_per_px = 8u >> xbits;
        uint32_t mask = (1u << bits_per_px) - 1u;
        uint32_t per_word = 1u << xbits;
        for (int64_t y = (int64_t)h - 1; y >= 0; y--) {
            for (int64_t x = (int64_t)w - 1; x >= 0; x--) {
                uint32_t idx = (px[(size_t)y * packed_w + ((size_t)x >> xbits)] >> 8) & 0xFFu;
                uint32_t sub = (uint32_t)x & (per_word - 1u);
                uint32_t pidx = (idx >> (sub * bits_per_px)) & mask;
                px[(size_t)y * w + (size_t)x] = (pidx < tx->pal_size) ? tx->data[pidx] : 0u;
            }
        }
    }
}

static int vp8l_decode_image_data(Vp8lBr* br, uint32_t width, uint32_t height, int top_level, uint32_t* out_argb)
{
    int err = IMGK_OK;
    Vp8lTransform txs[4];
    int ntx = 0;
    uint32_t cur_w = width;
    memset(txs, 0, sizeof(txs));

    if (top_level) {
        while (vp8l_read_bits(br, 1, &err) == 1u && err == IMGK_OK) {
            if (ntx >= 4) { err = IMGK_ERR_FORMAT; goto fail; }
            int type = (int)vp8l_read_bits(br, 2, &err);
            if (err != IMGK_OK) goto fail;
            for (int i = 0; i < ntx; i++) {
                if (txs[i].type == type) { err = IMGK_ERR_FORMAT; goto fail; }
            }
            Vp8lTransform* tx = &txs[ntx++];
            tx->type = type;
            if (type == 0 || type == 1) {
                tx->bits = (int)vp8l_read_bits(br, 3, &err) + 2;
                tx->gw = vp8l_sub_samp_size(cur_w, tx->bits);
                tx->gh = vp8l_sub_samp_size(height, tx->bits);
                if (imgk_alloc_bytes((size_t)tx->gw * tx->gh, sizeof(uint32_t), 1, (void**)&tx->data) != IMGK_OK) {
                    err = IMGK_ERR_NOMEM; goto fail;
                }
                err = vp8l_decode_image_data(br, tx->gw, tx->gh, 0, tx->data);
                if (err != IMGK_OK) goto fail;
            } else if (type == 3) {
                uint32_t psize = vp8l_read_bits(br, 8, &err) + 1u;
                if (err != IMGK_OK || psize > 256u) { err = IMGK_ERR_FORMAT; goto fail; }
                tx->pal_size = psize;
                if (imgk_alloc_bytes(psize, sizeof(uint32_t), 1, (void**)&tx->data) != IMGK_OK) {
                    err = IMGK_ERR_NOMEM; goto fail;
                }
                err = vp8l_decode_image_data(br, psize, 1, 0, tx->data);
                if (err != IMGK_OK) goto fail;
                for (uint32_t i = 1; i < psize; i++)
                    tx->data[i] = vp8l_add_argb(tx->data[i], tx->data[i - 1u]);
                int xbits = 0;
                if (psize <= 2u) xbits = 3;
                else if (psize <= 4u) xbits = 2;
                else if (psize <= 16u) xbits = 1;
                cur_w = vp8l_sub_samp_size(cur_w, xbits);
            }
        }
    }
    if (err != IMGK_OK) goto fail;

    int cache_bits = 0;
    uint32_t* cache = NULL;
    if (vp8l_read_bits(br, 1, &err)) {
        cache_bits = (int)vp8l_read_bits(br, 4, &err);
        if (err != IMGK_OK || cache_bits < 1 || cache_bits > 11) { err = IMGK_ERR_FORMAT; goto fail; }
        cache = (uint32_t*)calloc((size_t)1u << cache_bits, sizeof(uint32_t));
        if (!cache) { err = IMGK_ERR_NOMEM; goto fail; }
    }
    if (err != IMGK_OK) { free(cache); goto fail; }

    int meta_bits = 0;
    uint32_t mw = 0, mh = 0;
    uint32_t* meta_img = NULL;
    uint32_t ngroups = 1;
    if (top_level && vp8l_read_bits(br, 1, &err)) {
        meta_bits = (int)vp8l_read_bits(br, 3, &err) + 2;
        mw = vp8l_sub_samp_size(cur_w, meta_bits);
        mh = vp8l_sub_samp_size(height, meta_bits);
        if (imgk_alloc_bytes((size_t)mw * mh, sizeof(uint32_t), 1, (void**)&meta_img) != IMGK_OK) {
            free(cache); err = IMGK_ERR_NOMEM; goto fail;
        }
        err = vp8l_decode_image_data(br, mw, mh, 0, meta_img);
        if (err != IMGK_OK) { free(meta_img); free(cache); goto fail; }
        for (size_t i = 0; i < (size_t)mw * mh; i++) {
            uint32_t gid = (meta_img[i] >> 8) & 0xFFFFu;
            meta_img[i] = gid;
            if (gid + 1u > ngroups) ngroups = gid + 1u;
        }
    }
    if (ngroups > 65536u || err != IMGK_OK) {
        free(meta_img); free(cache); err = IMGK_ERR_FORMAT; goto fail;
    }

    Vp8lGroup* groups = (Vp8lGroup*)calloc(ngroups, sizeof(Vp8lGroup));
    if (!groups) { free(meta_img); free(cache); err = IMGK_ERR_NOMEM; goto fail; }
    int green_alpha = 256 + 24 + (cache_bits ? (1 << cache_bits) : 0);
    for (uint32_t g = 0; g < ngroups; g++) {
        err = vp8l_read_huff(br, green_alpha, &groups[g].h[0]);
        if (err == IMGK_OK) err = vp8l_read_huff(br, 256, &groups[g].h[1]);
        if (err == IMGK_OK) err = vp8l_read_huff(br, 256, &groups[g].h[2]);
        if (err == IMGK_OK) err = vp8l_read_huff(br, 256, &groups[g].h[3]);
        if (err == IMGK_OK) err = vp8l_read_huff(br, 40, &groups[g].h[4]);
        if (err != IMGK_OK) break;
    }

    static const int8_t dist_map[120][2] = {
        {0,1},{1,0},{1,1},{-1,1},{0,2},{2,0},{1,2},{-1,2},{2,1},{-2,1},{2,2},{-2,2},
        {0,3},{3,0},{1,3},{-1,3},{3,1},{-3,1},{2,3},{-2,3},{3,2},{-3,2},{0,4},{4,0},
        {1,4},{-1,4},{4,1},{-4,1},{3,3},{-3,3},{2,4},{-2,4},{4,2},{-4,2},{0,5},{3,4},
        {-3,4},{4,3},{-4,3},{5,0},{1,5},{-1,5},{5,1},{-5,1},{2,5},{-2,5},{5,2},{-5,2},
        {4,4},{-4,4},{3,5},{-3,5},{5,3},{-5,3},{0,6},{6,0},{1,6},{-1,6},{6,1},{-6,1},
        {2,6},{-2,6},{6,2},{-6,2},{4,5},{-4,5},{5,4},{-5,4},{3,6},{-3,6},{6,3},{-6,3},
        {0,7},{7,0},{1,7},{-1,7},{5,5},{-5,5},{7,1},{-7,1},{4,6},{-4,6},{6,4},{-6,4},
        {2,7},{-2,7},{7,2},{-7,2},{3,7},{-3,7},{7,3},{-7,3},{5,6},{-5,6},{6,5},{-6,5},
        {8,0},{4,7},{-4,7},{7,4},{-7,4},{8,1},{8,2},{6,6},{-6,6},{8,3},{5,7},{-5,7},
        {7,5},{-7,5},{8,4},{6,7},{-6,7},{7,6},{-7,6},{8,5},{7,7},{-7,7},{8,6},{8,7}
    };

    size_t total = (size_t)cur_w * height;
    size_t pos = 0;
    while (pos < total && err == IMGK_OK) {
        const Vp8lGroup* grp = &groups[0];
        if (meta_img) {
            uint32_t x = (uint32_t)(pos % cur_w);
            uint32_t y = (uint32_t)(pos / cur_w);
            grp = &groups[meta_img[(size_t)(y >> meta_bits) * mw + (x >> meta_bits)]];
        }
        uint16_t code = vp8l_read_sym(br, &grp->h[0], &err);
        if (err != IMGK_OK) break;
        if (code < 256u) {
            uint16_t r = vp8l_read_sym(br, &grp->h[1], &err);
            uint16_t b = vp8l_read_sym(br, &grp->h[2], &err);
            uint16_t a = vp8l_read_sym(br, &grp->h[3], &err);
            if (err != IMGK_OK) break;
            uint32_t argb = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)code << 8) | (uint32_t)b;
            out_argb[pos++] = argb;
            if (cache) {
                uint32_t key = (0x1e35a7bdu * argb) >> (32 - cache_bits);
                cache[key] = argb;
            }
        } else if (code < 280u) {
            int len = vp8l_read_prefix_val(br, (uint16_t)(code - 256u), &err);
            uint16_t dsym = vp8l_read_sym(br, &grp->h[4], &err);
            if (err != IMGK_OK) break;
            int dc = vp8l_read_prefix_val(br, dsym, &err);
            if (err != IMGK_OK) break;
            size_t dist = 1;
            if (dc <= 120) {
                int dx = dist_map[dc - 1][0];
                int dy = dist_map[dc - 1][1];
                int64_t off = (int64_t)dy * (int64_t)cur_w + (int64_t)dx;
                dist = (off < 1) ? 1u : (size_t)off;
            } else {
                dist = (size_t)(dc - 120);
            }
            if (dist == 0 || dist > pos || (size_t)len > total - pos) {
                err = IMGK_ERR_FORMAT;
                break;
            }
            for (int k = 0; k < len; k++) {
                uint32_t argb = out_argb[pos - dist];
                out_argb[pos++] = argb;
                if (cache) {
                    uint32_t key = (0x1e35a7bdu * argb) >> (32 - cache_bits);
                    cache[key] = argb;
                }
            }
        } else {
            uint32_t idx = (uint32_t)(code - 280u);
            if (!cache || idx >= (1u << cache_bits)) {
                err = IMGK_ERR_FORMAT;
                break;
            }
            uint32_t argb = cache[idx];
            out_argb[pos++] = argb;
            uint32_t key = (0x1e35a7bdu * argb) >> (32 - cache_bits);
            cache[key] = argb;
        }
    }

    for (uint32_t g = 0; g < ngroups; g++) {
        for (int k = 0; k < 5; k++) vp8l_huff_free(&groups[g].h[k]);
    }
    free(groups);
    free(meta_img);
    free(cache);

    if (err == IMGK_OK) {
        for (int i = ntx - 1; i >= 0; i--)
            vp8l_apply_inverse_transform(&txs[i], width, height, out_argb);
    }
fail:
    for (int i = 0; i < ntx; i++)
        free(txs[i].data);
    return err;
}

typedef struct {
    const uint8_t* vp8;
    size_t vp8_len;
    const uint8_t* vp8l;
    size_t vp8l_len;
    const uint8_t* alph;
    size_t alph_len;
    const uint8_t* exif;
    size_t exif_len;
    const uint8_t* icc;
    size_t icc_len;
    uint32_t vp8x_w, vp8x_h;
    int has_vp8x;
    int vp8x_alpha;
} WebpChunks;

static int webp_scan_chunks(const uint8_t* buf, size_t len, WebpChunks* c)
{
    memset(c, 0, sizeof(*c));
    if (len < 20 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WEBP", 4) != 0)
        return IMGK_ERR_FORMAT;
    size_t pos = 12;
    while (pos + 8u <= len) {
        const uint8_t* id = buf + pos;
        uint32_t sz = imgk_rd_u32le(buf + pos + 4u);
        size_t padded = (size_t)sz + ((sz & 1u) ? 1u : 0u);
        if (pos + 8u + padded > len)
            break;
        const uint8_t* data = buf + pos + 8u;
        if (memcmp(id, "VP8X", 4) == 0 && sz >= 10u) {
            c->has_vp8x = 1;
            c->vp8x_alpha = (data[0] & 0x10u) != 0;
            c->vp8x_w = (uint32_t)data[4] | ((uint32_t)data[5] << 8) | ((uint32_t)data[6] << 16);
            c->vp8x_h = (uint32_t)data[7] | ((uint32_t)data[8] << 8) | ((uint32_t)data[9] << 16);
            c->vp8x_w += 1u;
            c->vp8x_h += 1u;
        } else if (memcmp(id, "VP8L", 4) == 0 && !c->vp8l) {
            c->vp8l = data; c->vp8l_len = sz;
        } else if (memcmp(id, "VP8 ", 4) == 0 && !c->vp8) {
            c->vp8 = data; c->vp8_len = sz;
        } else if (memcmp(id, "ALPH", 4) == 0 && !c->alph) {
            c->alph = data; c->alph_len = sz;
        } else if (memcmp(id, "EXIF", 4) == 0 && !c->exif && sz <= IMGK_MAX_META_BYTES) {
            c->exif = data; c->exif_len = sz;
        } else if (memcmp(id, "ICCP", 4) == 0 && !c->icc && sz <= IMGK_MAX_META_BYTES) {
            c->icc = data; c->icc_len = sz;
        }
        pos += 8u + padded;
    }
    return IMGK_OK;
}

int imgk_webp_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    WebpChunks c;
    int rc = webp_scan_chunks(buf, len, &c);
    if (rc != IMGK_OK)
        return rc;
    meta->format = IMGK_FMT_WEBP;
    meta->depth = 8;
    meta->pages = 1;
    meta->orientation = 1;
    meta->colorspace = IMGK_CS_SRGB;
    if (c.vp8l && c.vp8l_len >= 5u && c.vp8l[0] == 0x2Fu) {
        uint32_t wbits = imgk_rd_u32le(c.vp8l + 1u);
        meta->width = (wbits & 0x3FFFu) + 1u;
        meta->height = ((wbits >> 14u) & 0x3FFFu) + 1u;
        meta->has_alpha = ((wbits >> 28u) & 1u) != 0;
        meta->channels = meta->has_alpha ? 4u : 3u;
        meta->is_lossless = 1;
    } else if (c.vp8 && c.vp8_len >= 10u && c.vp8[3] == 0x9Du && c.vp8[4] == 0x01u && c.vp8[5] == 0x2Au) {
        meta->width = imgk_rd_u16le(c.vp8 + 6u) & 0x3FFFu;
        meta->height = imgk_rd_u16le(c.vp8 + 8u) & 0x3FFFu;
        meta->has_alpha = (c.alph != NULL || c.vp8x_alpha);
        meta->channels = meta->has_alpha ? 4u : 3u;
        meta->is_lossless = 0;
    } else if (c.has_vp8x) {
        meta->width = c.vp8x_w;
        meta->height = c.vp8x_h;
        meta->has_alpha = c.vp8x_alpha;
        meta->channels = meta->has_alpha ? 4u : 3u;
    } else {
        return IMGK_ERR_FORMAT;
    }
    if (imgk_check_dims(meta->width, meta->height) != IMGK_OK)
        return IMGK_ERR_LIMIT;
    if (c.exif && c.exif_len > 0) {
        meta->exif = (uint8_t*)malloc(c.exif_len);
        if (meta->exif) {
            memcpy(meta->exif, c.exif, c.exif_len);
            meta->exif_len = c.exif_len;
            imgk_parse_exif_ifd(meta->exif, meta->exif_len, meta);
        }
    }
    if (c.icc && c.icc_len > 0) {
        meta->icc = (uint8_t*)malloc(c.icc_len);
        if (meta->icc) {
            memcpy(meta->icc, c.icc, c.icc_len);
            meta->icc_len = c.icc_len;
        }
    }
    return IMGK_OK;
}

int imgk_webp_decode(const uint8_t* buf, size_t len, imgk_img_t* img_out, imgk_meta_t* meta_out)
{
    WebpChunks c;
    int rc = webp_scan_chunks(buf, len, &c);
    if (rc != IMGK_OK)
        return rc;
    imgk_meta_t m = { 0 };
    rc = imgk_webp_probe(buf, len, &m);
    if (rc != IMGK_OK) {
        imgk_meta_free(&m);
        return rc;
    }
    if (!c.vp8l || c.vp8l_len < 5u || c.vp8l[0] != 0x2Fu) {
        imgk_meta_free(&m);
        return IMGK_ERR_UNSUPPORTED;
    }
    uint32_t wbits = imgk_rd_u32le(c.vp8l + 1u);
    if (((wbits >> 29u) & 7u) != 0u) {
        imgk_meta_free(&m);
        return IMGK_ERR_FORMAT;
    }
    uint32_t* argb = NULL;
    size_t npix = (size_t)m.width * m.height;
    rc = imgk_alloc_bytes(npix, sizeof(uint32_t), 1, (void**)&argb);
    if (rc != IMGK_OK) {
        imgk_meta_free(&m);
        return rc;
    }
    Vp8lBr br = { c.vp8l + 5u, c.vp8l_len - 5u, 0, 0, 0 };
    rc = vp8l_decode_image_data(&br, m.width, m.height, 1, argb);
    if (rc != IMGK_OK) {
        free(argb);
        imgk_meta_free(&m);
        return rc;
    }
    uint8_t* rgba = NULL;
    rc = imgk_alloc_bytes(npix * 4u, 1, 0, (void**)&rgba);
    if (rc != IMGK_OK) {
        free(argb);
        imgk_meta_free(&m);
        return rc;
    }
    if (m.has_alpha) {
        for (size_t i = 0; i < npix; i++) {
            uint32_t p = argb[i];
            rgba[i * 4u] = (uint8_t)((p >> 16) & 0xFFu);
            rgba[i * 4u + 1u] = (uint8_t)((p >> 8) & 0xFFu);
            rgba[i * 4u + 2u] = (uint8_t)(p & 0xFFu);
            rgba[i * 4u + 3u] = (uint8_t)((p >> 24) & 0xFFu);
        }
    } else {
        for (size_t i = 0; i < npix; i++) {
            uint32_t p = argb[i];
            rgba[i * 4u] = (uint8_t)((p >> 16) & 0xFFu);
            rgba[i * 4u + 1u] = (uint8_t)((p >> 8) & 0xFFu);
            rgba[i * 4u + 2u] = (uint8_t)(p & 0xFFu);
            rgba[i * 4u + 3u] = 255u;
        }
    }
    free(argb);
    img_out->data = rgba;
    img_out->width = m.width;
    img_out->height = m.height;
    img_out->channels = 4;
    img_out->colorspace = IMGK_CS_SRGB;
    if (meta_out) *meta_out = m;
    else imgk_meta_free(&m);
    return IMGK_OK;
}

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
    uint64_t buf;
    int cnt;
    int err;
} Vp8lBw;

static void vp8l_write_bits(Vp8lBw* bw, uint32_t val, int n)
{
    if (bw->err != IMGK_OK || n <= 0)
        return;
    bw->buf |= ((uint64_t)val & ((1ull << n) - 1ull)) << bw->cnt;
    bw->cnt += n;
    while (bw->cnt >= 8) {
        if (bw->len >= bw->cap) {
            if (bw->cap > SIZE_MAX / 2u) { bw->err = IMGK_ERR_NOMEM; return; }
            size_t ncap = bw->cap ? bw->cap * 2u : 4096u;
            uint8_t* p = (uint8_t*)realloc(bw->data, ncap);
            if (!p) { bw->err = IMGK_ERR_NOMEM; return; }
            bw->data = p;
            bw->cap = ncap;
        }
        bw->data[bw->len++] = (uint8_t)(bw->buf & 0xFFu);
        bw->buf >>= 8;
        bw->cnt -= 8;
    }
}

static void vp8l_flush_bits(Vp8lBw* bw)
{
    if (bw->err != IMGK_OK) return;
    if (bw->cnt > 0) vp8l_write_bits(bw, 0, 8 - bw->cnt);
}

typedef struct {
    uint32_t code[280];
    uint8_t len[280];
} Vp8lEncTable;

static void vp8l_build_lengths(const uint32_t* freq, int nsym, uint8_t* out_len)
{
    memset(out_len, 0, (size_t)nsym);
    int nz = 0, last = 0;
    for (int i = 0; i < nsym; i++) {
        if (freq[i] > 0) { nz++; last = i; }
    }
    if (nz <= 1) {
        if (nz == 1) out_len[last] = 1;
        return;
    }
    int bits = 0;
    int v = nz - 1;
    while (v > 0) { v >>= 1; bits++; }
    if (bits < 1) bits = 1;
    if (bits > 8) bits = 8;
    int cap = 1 << bits;
    if (nz <= cap && bits <= 8) {
        for (int i = 0; i < nsym; i++)
            if (freq[i] > 0) out_len[i] = (uint8_t)bits;
        int spare = cap - nz;
        for (int i = 0; i < nsym && spare > 0; i++) {
            if (out_len[i] == (uint8_t)bits && bits > 1) {
                int dec = 1;
                if (spare >= dec) {
                    out_len[i]--;
                    spare -= dec;
                }
            }
        }
    }
    for (;;) {
        uint64_t sum = 0;
        for (int i = 0; i < nsym; i++) {
            if (out_len[i] > 0) sum += 1ull << (15 - out_len[i]);
        }
        if (sum == (1ull << 15)) break;
        if (sum < (1ull << 15)) {
            int best = -1;
            for (int i = 0; i < nsym; i++) {
                if (out_len[i] > 1 && (best < 0 || freq[i] > freq[best]))
                    best = i;
            }
            if (best >= 0 && sum + (1ull << (15 - out_len[best])) <= (1ull << 15)) {
                out_len[best]--;
                continue;
            }
            for (int i = 0; i < nsym; i++) {
                if (out_len[i] > 1 && sum + (1ull << (15 - out_len[i])) <= (1ull << 15)) {
                    out_len[i]--;
                    break;
                }
            }
        } else {
            for (int i = 0; i < nsym; i++) {
                if (out_len[i] > 0 && out_len[i] < 15) {
                    out_len[i]++;
                    break;
                }
            }
        }
    }
}

static void vp8l_assign_canonical(const uint8_t* lens, int nsym, uint32_t* codes)
{
    int counts[16] = { 0 };
    for (int i = 0; i < nsym; i++) counts[lens[i]]++;
    counts[0] = 0;
    uint32_t next_code[16] = { 0 };
    uint32_t c = 0;
    for (int b = 1; b <= 15; b++) {
        c = (c + (uint32_t)counts[b - 1]) << 1;
        next_code[b] = c;
    }
    for (int i = 0; i < nsym; i++) {
        uint8_t l = lens[i];
        if (l == 0) continue;
        uint32_t raw = next_code[l]++;
        uint32_t rev = 0;
        for (int b = 0; b < l; b++)
            rev = (rev << 1) | ((raw >> b) & 1u);
        codes[i] = rev;
    }
}

static void vp8l_write_huff_table(Vp8lBw* bw, const uint8_t* lens, int nsym, Vp8lEncTable* tab)
{
    memset(tab, 0, sizeof(*tab));
    memcpy(tab->len, lens, (size_t)nsym);
    int nz = 0;
    uint16_t syms[2] = { 0, 0 };
    for (int i = 0; i < nsym; i++) {
        if (lens[i] > 0) {
            if (nz < 2) syms[nz] = (uint16_t)i;
            nz++;
        }
    }
    if (nz <= 1) {
        vp8l_write_bits(bw, 1, 1);
        vp8l_write_bits(bw, 0, 1);
        uint16_t s0 = syms[0];
        if (s0 <= 1u) {
            vp8l_write_bits(bw, 0, 1);
            vp8l_write_bits(bw, s0, 1);
        } else {
            vp8l_write_bits(bw, 1, 1);
            vp8l_write_bits(bw, s0, 8);
        }
        tab->len[s0] = 0;
        tab->code[s0] = 0;
        return;
    }
    if (nz == 2 && syms[0] <= 255u && syms[1] <= 255u) {
        vp8l_write_bits(bw, 1, 1);
        vp8l_write_bits(bw, 1, 1);
        vp8l_write_bits(bw, syms[0] > 1u ? 1u : 0u, 1);
        vp8l_write_bits(bw, syms[0], syms[0] > 1u ? 8 : 1);
        vp8l_write_bits(bw, syms[1], 8);
        tab->len[syms[0]] = 1; tab->code[syms[0]] = 0;
        tab->len[syms[1]] = 1; tab->code[syms[1]] = 1;
        return;
    }

    vp8l_assign_canonical(lens, nsym, tab->code);
    vp8l_write_bits(bw, 0, 1);

    uint8_t clc_lens[19] = { 0 };
    uint32_t clc_codes[19] = { 0 };
    for (int i = 0; i < 16; i++) clc_lens[i] = 4;
    vp8l_assign_canonical(clc_lens, 19, clc_codes);

    static const uint8_t clc_order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    vp8l_write_bits(bw, 15, 4);
    for (int i = 0; i < 19; i++)
        vp8l_write_bits(bw, clc_lens[clc_order[i]], 3);
    vp8l_write_bits(bw, 0, 1);
    for (int i = 0; i < nsym; i++)
        vp8l_write_bits(bw, clc_codes[lens[i]], clc_lens[lens[i]]);
}

int imgk_webp_encode(const imgk_img_t* img, const imgk_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    if (img->width > 16384u || img->height > 16384u)
        return IMGK_ERR_LIMIT;

    int has_a = (img->channels == 4 || img->channels == 2);
    size_t npix = (size_t)img->width * img->height;
    uint32_t* argb = NULL;
    rc = imgk_alloc_bytes(npix, sizeof(uint32_t), 0, (void**)&argb);
    if (rc != IMGK_OK)
        return rc;

    int quant_bits = 0;
    if (opts && opts->near_lossless > 0 && opts->near_lossless < 100)
        quant_bits = (100 - opts->near_lossless) / 16;
    if (quant_bits > 5) quant_bits = 5;
    uint8_t qmask = (uint8_t)(0xFFu << quant_bits);

    uint32_t fg[280] = { 0 }, fr[256] = { 0 }, fb[256] = { 0 }, fa[256] = { 0 };
    if (img->channels == 4u) {
        for (size_t i = 0; i < npix; i++) {
            const uint8_t* p = img->data + i * 4u;
            uint8_t r = p[0] & qmask, g = p[1] & qmask, b = p[2] & qmask, a = p[3];
            uint8_t sr = (uint8_t)(r - g), sb = (uint8_t)(b - g);
            argb[i] = ((uint32_t)a << 24) | ((uint32_t)sr << 16) | ((uint32_t)g << 8) | (uint32_t)sb;
            fg[g]++; fr[sr]++; fb[sb]++; fa[a]++;
        }
    } else if (img->channels == 3u) {
        for (size_t i = 0; i < npix; i++) {
            const uint8_t* p = img->data + i * 3u;
            uint8_t r = p[0] & qmask, g = p[1] & qmask, b = p[2] & qmask;
            uint8_t sr = (uint8_t)(r - g), sb = (uint8_t)(b - g);
            argb[i] = 0xFF000000u | ((uint32_t)sr << 16) | ((uint32_t)g << 8) | (uint32_t)sb;
            fg[g]++; fr[sr]++; fb[sb]++; fa[255]++;
        }
    } else if (img->channels == 2u) {
        for (size_t i = 0; i < npix; i++) {
            const uint8_t* p = img->data + i * 2u;
            uint8_t v = p[0] & qmask, a = p[1];
            argb[i] = ((uint32_t)a << 24) | ((uint32_t)v << 8);
            fg[v]++; fr[0]++; fb[0]++; fa[a]++;
        }
    } else {
        for (size_t i = 0; i < npix; i++) {
            uint8_t v = img->data[i] & qmask;
            argb[i] = 0xFF000000u | ((uint32_t)v << 8);
            fg[v]++; fr[0]++; fb[0]++; fa[255]++;
        }
    }

    uint8_t lg[280] = { 0 }, lr[256] = { 0 }, lb[256] = { 0 }, la[256] = { 0 };
    vp8l_build_lengths(fg, 256, lg);
    vp8l_build_lengths(fr, 256, lr);
    vp8l_build_lengths(fb, 256, lb);
    vp8l_build_lengths(fa, 256, la);
    uint8_t ld[40] = { 0 };
    ld[0] = 1;

    Vp8lBw bw = { 0 };
    bw.cap = 4096u;
    bw.data = (uint8_t*)malloc(bw.cap);
    if (!bw.data) { free(argb); return IMGK_ERR_NOMEM; }

    vp8l_write_bits(&bw, 0x2Fu, 8);
    vp8l_write_bits(&bw, img->width - 1u, 14);
    vp8l_write_bits(&bw, img->height - 1u, 14);
    vp8l_write_bits(&bw, has_a ? 1u : 0u, 1);
    vp8l_write_bits(&bw, 0u, 3);

    vp8l_write_bits(&bw, 1u, 1);
    vp8l_write_bits(&bw, 2u, 2);
    vp8l_write_bits(&bw, 0u, 1);
    vp8l_write_bits(&bw, 0u, 1);
    vp8l_write_bits(&bw, 0u, 1);

    Vp8lEncTable tg, tr, tb, ta, td;
    vp8l_write_huff_table(&bw, lg, 280, &tg);
    vp8l_write_huff_table(&bw, lr, 256, &tr);
    vp8l_write_huff_table(&bw, lb, 256, &tb);
    vp8l_write_huff_table(&bw, la, 256, &ta);
    vp8l_write_huff_table(&bw, ld, 40, &td);

    for (size_t i = 0; i < npix && bw.err == IMGK_OK; i++) {
        uint32_t p = argb[i];
        uint8_t a = (uint8_t)(p >> 24);
        uint8_t r = (uint8_t)(p >> 16);
        uint8_t g = (uint8_t)(p >> 8);
        uint8_t b = (uint8_t)p;
        if (tg.len[g]) vp8l_write_bits(&bw, tg.code[g], tg.len[g]);
        if (tr.len[r]) vp8l_write_bits(&bw, tr.code[r], tr.len[r]);
        if (tb.len[b]) vp8l_write_bits(&bw, tb.code[b], tb.len[b]);
        if (ta.len[a]) vp8l_write_bits(&bw, ta.code[a], ta.len[a]);
    }
    vp8l_flush_bits(&bw);
    free(argb);
    if (bw.err != IMGK_OK) {
        free(bw.data);
        return bw.err;
    }

    int have_icc = (opts && !opts->strip_metadata && opts->icc && opts->icc_len > 0);
    int have_exif = (opts && !opts->strip_metadata && opts->exif && opts->exif_len > 0);
    int need_vp8x = (have_icc || have_exif);

    size_t vp8l_pad = bw.len + (bw.len & 1u);
    size_t icc_pad = have_icc ? (opts->icc_len + (opts->icc_len & 1u)) : 0u;
    size_t exif_pad = have_exif ? (opts->exif_len + (opts->exif_len & 1u)) : 0u;
    size_t total = 12u + (need_vp8x ? 18u : 0u) + (have_icc ? 8u + icc_pad : 0u)
        + 8u + vp8l_pad + (have_exif ? 8u + exif_pad : 0u);
    uint8_t* riff = (uint8_t*)calloc(total, 1);
    if (!riff) {
        free(bw.data);
        return IMGK_ERR_NOMEM;
    }
    size_t wp = 0;
    memcpy(riff + wp, "RIFF", 4); wp += 4;
    imgk_wr_u32le(riff + wp, (uint32_t)(total - 8u)); wp += 4;
    memcpy(riff + wp, "WEBP", 4); wp += 4;
    if (need_vp8x) {
        memcpy(riff + wp, "VP8X", 4); wp += 4;
        imgk_wr_u32le(riff + wp, 10u); wp += 4;
        uint8_t flags = (uint8_t)((have_icc ? 0x20u : 0u) | (has_a ? 0x10u : 0u) | (have_exif ? 0x08u : 0u));
        riff[wp] = flags;
        uint32_t wm1 = img->width - 1u, hm1 = img->height - 1u;
        riff[wp + 4] = (uint8_t)(wm1 & 0xFFu);
        riff[wp + 5] = (uint8_t)((wm1 >> 8) & 0xFFu);
        riff[wp + 6] = (uint8_t)((wm1 >> 16) & 0xFFu);
        riff[wp + 7] = (uint8_t)(hm1 & 0xFFu);
        riff[wp + 8] = (uint8_t)((hm1 >> 8) & 0xFFu);
        riff[wp + 9] = (uint8_t)((hm1 >> 16) & 0xFFu);
        wp += 10;
    }
    if (have_icc) {
        memcpy(riff + wp, "ICCP", 4); wp += 4;
        imgk_wr_u32le(riff + wp, (uint32_t)opts->icc_len); wp += 4;
        memcpy(riff + wp, opts->icc, opts->icc_len);
        wp += icc_pad;
    }
    memcpy(riff + wp, "VP8L", 4); wp += 4;
    imgk_wr_u32le(riff + wp, (uint32_t)bw.len); wp += 4;
    memcpy(riff + wp, bw.data, bw.len);
    wp += vp8l_pad;
    if (have_exif) {
        memcpy(riff + wp, "EXIF", 4); wp += 4;
        imgk_wr_u32le(riff + wp, (uint32_t)opts->exif_len); wp += 4;
        memcpy(riff + wp, opts->exif, opts->exif_len);
        wp += exif_pad;
    }
    free(bw.data);
    *out_buf = riff;
    *out_len = total;
    return IMGK_OK;
}
