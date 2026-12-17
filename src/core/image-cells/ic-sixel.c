#include "ic-int.h"

#define SKIP 0x100u

static void run(iw_t* w, char ch, size_t n)
{
    if (n > 3) {
        iw_c(w, '!');
        iw_u(w, n);
        iw_c(w, ch);
    } else
        while (n--)
            iw_c(w, ch);
}

static void color_def(iw_t* w, const ic_indexed_t* im, unsigned c, uint8_t* defined)
{
    iw_c(w, '#');
    iw_u(w, c);
    if (!defined[c]) {
        int i;
        defined[c] = 1;
        iw_str(w, ";2");
        for (i = 0; i < 3; i++) {
            iw_c(w, ';');
            iw_u(w, (unsigned)(im->pal[c][i] * 100 + 127) / 255u);
        }
    }
}

ptrdiff_t ic_sixel(char* out, size_t cap, const ic_indexed_t* im, ic_alloc_fn alloc)
{
    iw_t w;
    uint32_t *ent = NULL, *srt = NULL;
    uint8_t defined[IC_COLORS_MAX];
    int y0, x, w_ = im ? im->w : 0, h_ = im ? im->h : 0, ncol, tid;
    if (!im || !im->idx || w_ < 1 || h_ < 1 || w_ > IC_SIDE_MAX || h_ > IC_SIDE_MAX || (size_t)w_ * (size_t)h_ > IC_PIXELS_MAX)
        return IC_E_RANGE;
    ncol = im->ncol;
    tid = im->transparent;
    if (ncol < 1 || ncol > IC_COLORS_MAX || tid < -1 || tid >= ncol)
        return IC_E_INVAL;
    ent = (uint32_t*)ic_realloc(alloc, NULL, (size_t)w_ * 6 * sizeof *ent);
    srt = (uint32_t*)ic_realloc(alloc, NULL, (size_t)w_ * 6 * sizeof *srt);
    if (!ent || !srt) {
        ic_realloc(alloc, ent, 0);
        ic_realloc(alloc, srt, 0);
        return IC_E_NOMEM;
    }
    memset(defined, 0, sizeof defined);
    iw_init(&w, out, cap);
    iw_str(&w, "\x1bP0;");
    iw_c(&w, tid >= 0 ? '1' : '0');
    iw_str(&w, ";0q\"1;1;");
    iw_u(&w, (unsigned)w_);
    iw_c(&w, ';');
    iw_u(&w, (unsigned)h_);
    for (y0 = 0; y0 < h_; y0 += 6) {
        int nr = h_ - y0 < 6 ? h_ - y0 : 6, r, c, ne = 0, first = 1;
        const uint8_t* row[6];
        uint32_t cnt[IC_COLORS_MAX + 1];
        for (r = 0; r < nr; r++)
            row[r] = im->idx + (size_t)(y0 + r) * (size_t)w_;
        for (x = 0; x < w_; x++) {
            unsigned col[6];
            unsigned c0 = row[0][x];
            if (c0 >= (unsigned)ncol) {
                ic_realloc(alloc, ent, 0);
                ic_realloc(alloc, srt, 0);
                return IC_E_INVAL;
            }
            r = 1;
            while (r < nr && row[r][x] == c0)
                r++;
            if (r == nr) {
                if ((int)c0 != tid)
                    ent[ne++] = c0 << 22 | (uint32_t)x << 6 | ((1u << nr) - 1u);
                continue;
            }
            for (r = 0; r < nr; r++) {
                col[r] = row[r][x];
                if (col[r] >= (unsigned)ncol) {
                    ic_realloc(alloc, ent, 0);
                    ic_realloc(alloc, srt, 0);
                    return IC_E_INVAL;
                }
                if ((int)col[r] == tid)
                    col[r] = SKIP;
            }
            for (r = 0; r < nr; r++) {
                unsigned bits, r2;
                if (col[r] == SKIP)
                    continue;
                bits = 1u << r;
                for (r2 = (unsigned)r + 1; r2 < (unsigned)nr; r2++)
                    if (col[r2] == col[r]) {
                        bits |= 1u << r2;
                        col[r2] = SKIP;
                    }
                ent[ne++] = col[r] << 22 | (uint32_t)x << 6 | bits;
            }
        }
        memset(cnt, 0, sizeof cnt);
        for (c = 0; c < ne; c++)
            cnt[(ent[c] >> 22) + 1]++;
        for (c = 0; c < IC_COLORS_MAX; c++)
            cnt[c + 1] += cnt[c];
        {
            uint32_t pos[IC_COLORS_MAX];
            memcpy(pos, cnt, sizeof pos);
            for (c = 0; c < ne; c++)
                srt[pos[ent[c] >> 22]++] = ent[c];
        }
        for (c = 0; c < IC_COLORS_MAX; c++) {
            uint32_t i = cnt[c], e = cnt[c + 1], xcur = 0;
            if (i == e)
                continue;
            if (!first)
                iw_c(&w, '$');
            first = 0;
            color_def(&w, im, (unsigned)c, defined);
            while (i < e) {
                uint32_t xx = (srt[i] >> 6) & 0xFFFFu, bits = srt[i] & 63u, j = i + 1;
                if (xx > xcur)
                    run(&w, '?', xx - xcur);
                while (j < e && ((srt[j] >> 6) & 0xFFFFu) == xx + (j - i) && (srt[j] & 63u) == bits)
                    j++;
                run(&w, (char)(63 + bits), j - i);
                xcur = xx + (j - i);
                i = j;
            }
        }
        if (y0 + 6 < h_)
            iw_c(&w, '-');
    }
    iw_str(&w, "\x1b\\");
    ic_realloc(alloc, ent, 0);
    ic_realloc(alloc, srt, 0);
    if (w.n > IC_OUT_MAX)
        return IC_E_BIG;
    return iw_done(&w);
}
