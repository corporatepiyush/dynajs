#include "uw_model.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

enum { MAXB = 4096, MAXCP = MAXB + 2 };

static void fz_die(const char* why, size_t a, size_t b)
{
    fprintf(stderr, "fuzz_unicode_width oracle: %s (%zu, %zu)\n", why, a, b);
    abort();
}

typedef struct {
    size_t off[256], len[256];
    size_t n;
    int stop;
} fz_lines;

static int fz_emit(void* ud, size_t off, size_t len)
{
    fz_lines* l = ud;
    if (l->n < 256) {
        l->off[l->n] = off;
        l->len[l->n] = len;
    }
    l->n++;
    return l->stop && l->n >= (size_t)l->stop;
}

static int fz_polls;
static unsigned fz_bigtick;
static int fz_poll_at;

static int fz_poll(void* ud)
{
    (void)ud;
    fz_polls++;
    return fz_poll_at && fz_polls >= fz_poll_at;
}

static int fz_is_ws(uint32_t c)
{
    return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x200A && c != 0x2007) || c == 0x205F || c == 0x3000;
}

static uint64_t fz_model_columns(const uint32_t* cps, const uint8_t* brk, size_t m, const uw_opts* o)
{
    uint64_t col = 0, best = 0;
    size_t i = 0;
    while (i < m) {
        size_t j = i + 1;
        uint32_t w;
        while (j < m && !brk[j])
            j++;
        w = um_cluster_width(cps, i, j, o->ambiguous);
        if (w == UW_W_TAB)
            col += o->tab ? o->tab - col % o->tab : 0;
        else if (w == UW_W_NL) {
            if (o->multiline) {
                if (col > best)
                    best = col;
                col = 0;
            }
        } else
            col += w;
        i = j;
    }
    return o->multiline && best > col ? best : col;
}

static uint64_t fz_range_w(const uint32_t* cps, const size_t* off, const uint8_t* brk, size_t m, size_t a, size_t z, uint32_t amb, int* nl, int stop_ws)
{
    uint64_t w = 0;
    size_t ci = 0;
    while (ci < m && off[ci] < a)
        ci++;
    while (ci < m && off[ci] < z) {
        size_t cj = ci + 1;
        uint32_t mw;
        while (cj < m && !brk[cj])
            cj++;
        mw = um_cluster_width(cps, ci, cj, amb);
        if (mw == UW_W_NL) {
            *nl = 1;
            if (stop_ws)
                break;
        } else if (stop_ws && cj == ci + 1 && fz_is_ws(cps[ci]))
            break;
        else if (mw != UW_W_TAB)
            w += mw;
        ci = cj;
    }
    return w;
}

static void fz_check(const uint8_t* s, size_t n, const uw_opts* o, const uint8_t* sel)
{
    static uint32_t cps[MAXCP];
    static size_t off[MAXCP + 1];
    static uint8_t brk[MAXCP], isb[MAXB + 2];
    size_t m, i, pos = 0, ncl = 0;
    uint64_t want, got, cnt;
    uw_opts nt = *o;
    m = um_decode_all(s, n, cps, off);
    um_segment(cps, m, brk);
    memset(isb, 0, n + 1);
    for (i = 0; i < m; i++)
        if (brk[i])
            isb[off[i]] = 1;
    isb[n] = 1;
    for (i = 0; i < m;) {
        size_t j = i + 1, e;
        uint32_t w, mw;
        while (j < m && !brk[j])
            j++;
        e = uw_next(o, s, n, pos, &w);
        mw = um_cluster_width(cps, i, j, o->ambiguous);
        if (e != off[j])
            fz_die("cluster end", e, off[j]);
        if (w != mw)
            fz_die("cluster width", w, mw);
        pos = e;
        i = j;
        ncl++;
    }
    if (uw_width(o, s, n, &got) || got != fz_model_columns(cps, brk, m, o))
        fz_die("uw_width", (size_t)got, (size_t)fz_model_columns(cps, brk, m, o));
    if (uw_count(o, s, n, &cnt) || cnt != ncl)
        fz_die("uw_count", (size_t)cnt, ncl);
    nt.tab = 0;
    nt.multiline = 0;
    for (i = 0; i < m; i++)
        if (brk[i] && i) {
            uint64_t tail = 0, head = 0, whole = 0;
            if (uw_width(&nt, s + off[i], n - off[i], &tail) || uw_width(&nt, s, off[i], &head) || uw_width(&nt, s, n, &whole))
                fz_die("split width rc", i, 0);
            if (head + tail != whole)
                fz_die("width is not additive over a cluster boundary", (size_t)(head + tail), (size_t)whole);
            break;
        }
    want = fz_model_columns(cps, brk, m, &nt);
    {
        uint64_t c0 = sel[2] % (want + 2), c1 = c0 + sel[3] % (want + 3), col = 0, ww = 0;
        size_t b0, b1, wb0 = 0, wb1 = 0, ci;
        int have = 0;
        if (uw_slice(&nt, s, n, c0, c1, &b0, &b1))
            fz_die("slice rc", 0, 0);
        for (ci = 0; ci < m;) {
            size_t cj = ci + 1;
            uint32_t mw;
            uint64_t cw;
            while (cj < m && !brk[cj])
                cj++;
            mw = um_cluster_width(cps, ci, cj, nt.ambiguous);
            cw = mw == UW_W_TAB || mw == UW_W_NL ? 0 : mw;
            if (col >= c0 && col + cw <= c1 && (cw || col < c1)) {
                if (!have) {
                    wb0 = off[ci];
                    have = 1;
                }
                wb1 = off[cj];
                ww += cw;
            }
            col += cw;
            ci = cj;
        }
        if (b0 != wb0 || b1 != wb1)
            fz_die("slice bytes", b0, wb0);
        if (!isb[b0] || !isb[b1] || b0 > b1)
            fz_die("slice off a cluster boundary", b0, b1);
        if (uw_width(&nt, s + b0, b1 - b0, &got) || got != ww || (c1 > c0 ? got > c1 - c0 : got))
            fz_die("slice width", (size_t)got, (size_t)ww);
    }
    {
        static fz_lines l;
        unsigned fl = (sel[0] & 16 ? UW_WRAP_HARD : 0u) | (sel[0] & 32 ? UW_WRAP_TRIM : 0u);
        uint64_t cols = 1 + sel[1] % 70;
        size_t li, ki = 0, ko = 0, prev = 0;
        static uint8_t kin[MAXB * 2], kout[MAXB * 2];
        l.n = 0;
        l.stop = 0;
        if (uw_wrap(&nt, s, n, cols, fl, fz_emit, &l) || l.n < 1 || l.n > 256 + n)
            fz_die("wrap rc", l.n, 0);
        for (i = 0; i < m;) {
            size_t j = i + 1;
            while (j < m && !brk[j])
                j++;
            if (!(j == i + 1 && fz_is_ws(cps[i])) && um_cluster_width(cps, i, j, nt.ambiguous) != UW_W_NL) {
                memcpy(kin + ki, s + off[i], off[j] - off[i]);
                ki += off[j] - off[i];
            }
            i = j;
        }
        for (li = 0; li < l.n && li < 256; li++) {
            size_t a = l.off[li], z = l.off[li] + l.len[li], ci, lfi = (size_t)-1, wide = 0;
            int first_blank = 0, last_blank = 0;
            uint64_t acc = 0, cw = 0;
            if (a < prev || z > n || !isb[a] || !isb[z])
                fz_die("wrap line range", a, z);
            prev = z;
            for (ci = 0; ci < m;) {
                size_t cj = ci + 1;
                uint32_t mw;
                uint64_t w;
                while (cj < m && !brk[cj])
                    cj++;
                if (off[ci] >= a && off[cj] <= z) {
                    mw = um_cluster_width(cps, ci, cj, nt.ambiguous);
                    w = mw == UW_W_NL || mw == UW_W_TAB ? 0 : mw;
                    last_blank = cj == ci + 1 && fz_is_ws(cps[ci]);
                    if (lfi == (size_t)-1) {
                        lfi = ci;
                        first_blank = last_blank;
                    }
                    acc += w;
                    if (w)
                        wide++;
                    if (!last_blank && mw != UW_W_NL) {
                        memcpy(kout + ko, s + off[ci], off[cj] - off[ci]);
                        ko += off[cj] - off[ci];
                        cw = acc;
                    }
                }
                ci = cj;
            }
            if ((fl & UW_WRAP_TRIM) && (first_blank || last_blank))
                fz_die("trimmed line starts or ends with a blank", li, 0);
            if ((fl & UW_WRAP_HARD) && cw > cols && wide > 1) {
                size_t nzc = 0;
                for (ci = 0; ci < m;) {
                    size_t cj = ci + 1;
                    uint32_t mw;
                    while (cj < m && !brk[cj])
                        cj++;
                    mw = um_cluster_width(cps, ci, cj, nt.ambiguous);
                    if (off[ci] >= a && off[cj] <= z && mw && mw != UW_W_NL && mw != UW_W_TAB && !(cj == ci + 1 && fz_is_ws(cps[ci])))
                        nzc++;
                    ci = cj;
                }
                if (nzc > 1)
                    fz_die("hard wrap line wider than the limit", (size_t)cw, (size_t)cols);
            }
        }
        if (!(fl & UW_WRAP_HARD))
            for (li = 0; li + 1 < l.n && li + 1 < 256; li++) {
                size_t z = l.off[li] + l.len[li], a2 = l.off[li + 1];
                int nl = 0, nl2 = 0, nl3 = 0;
                uint64_t cwk, gapw, ww2;
                if (a2 >= n || z > a2)
                    continue;
                cwk = fz_range_w(cps, off, brk, m, l.off[li], z, nt.ambiguous, &nl3, 0);
                gapw = fz_range_w(cps, off, brk, m, z, a2, nt.ambiguous, &nl, 0);
                ww2 = fz_range_w(cps, off, brk, m, a2, n, nt.ambiguous, &nl2, 1);
                if (nl || nl3 || !ww2)
                    continue;
                if (cwk + gapw + ww2 <= cols)
                    fz_die("wrap broke a line that still had room for the next word", li, (size_t)(cwk + gapw + ww2));
            }
        if (ki != ko || memcmp(kin, kout, ki))
            fz_die("wrap lost or reordered content", ki, ko);
    }
}

static void fz_units(const uint8_t* raw, size_t rawn, const uint8_t* s, const uw_opts* o)
{
    static uint32_t cps[MAXCP];
    static size_t off[MAXCP + 1];
    uint16_t u[UM_UNITS];
    size_t n = rawn / 2 < UM_UNITS ? rawn / 2 : UM_UNITS, m, i, k = 0;
    const char* why;
    if (n)
        memcpy(u, raw, n * 2);
    why = um_diff_utf16(u, n, o);
    if (why)
        fz_die(why, n, 0);
    m = um_decode_all(s, rawn, cps, off);
    for (i = 0; i < m && k + 2 <= UM_UNITS; i++) {
        uint32_t c = cps[i];
        if (c >= 0x10000) {
            u[k++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            u[k++] = (uint16_t)(0xDC00 + (c & 0x3FF));
        } else if (c == 0xFFFD && (off[i] & 1)) {
            u[k++] = (uint16_t)(0xD800 + (s[off[i]] << 3));
        } else
            u[k++] = (uint16_t)c;
    }
    why = um_diff_utf16(u, k, o);
    if (why)
        fz_die(why, k, 1);
    why = um_diff_latin1(s, rawn, o->ambiguous);
    if (why)
        fz_die(why, rawn, 2);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint8_t sel[4] = { 0, 0, 0, 0 };
    uw_opts o = uw_opts_default();
    static uint8_t buf[MAXB];
    static const uint32_t tabs[4] = { 0, 4, 8, 3 };
    size_t n, i;
    um_prop = uw_prop;
    if (size < 1)
        return 0;
    for (i = 0; i < 4 && i < size; i++)
        sel[i] = data[i];
    data += i;
    size -= i;
    n = size > MAXB ? MAXB : size;
    memcpy(buf, data, n);
    o.ambiguous = 1u + (sel[0] & 1u);
    o.tab = tabs[(sel[0] >> 1) & 3];
    o.multiline = (sel[0] >> 3) & 1;
    if (sel[0] & 64)
        for (i = 0; i < n; i++)
            if (buf[i] >= 0x80)
                buf[i] = (uint8_t)(0x20 + buf[i] % 0x5F);
    fz_check(buf, n, &o, sel);
    fz_units(data, n, buf, &o);
    if ((sel[0] & 128) && n && n <= 64 && (fz_bigtick++ & 63) == 0) {
        size_t big = (size_t)UW_POLL_BYTES * 2 + n, k = 0;
        uint8_t* b = malloc(big);
        uint64_t w1, w2, c1, c2;
        size_t pos = 0;
        if (!b)
            return 0;
        while (k + n <= big) {
            memcpy(b + k, buf, n);
            k += n;
        }
        w1 = 0;
        while (pos < k) {
            uint32_t w;
            size_t e = uw_next(&o, b, k, pos, &w);
            if (w == UW_W_TAB)
                w1 += o.tab ? o.tab - w1 % o.tab : 0;
            else if (w == UW_W_NL) {
                if (o.multiline)
                    w1 = 0;
            } else
                w1 += w;
            pos = e;
        }
        if (!o.multiline) {
            if (uw_width(&o, b, k, &w2) || w2 != w1)
                fz_die("big width differs from the per-cluster sum", (size_t)w2, (size_t)w1);
        }
        if (uw_count(&o, b, k, &c1))
            fz_die("big count rc", 0, 0);
        pos = 0;
        c2 = 0;
        while (pos < k) {
            uint32_t w;
            pos = uw_next(&o, b, k, pos, &w);
            c2++;
        }
        if (c1 != c2)
            fz_die("big count differs", (size_t)c1, (size_t)c2);
        o.poll = fz_poll;
        fz_polls = 0;
        fz_poll_at = 1;
        if (uw_width(&o, b, k, &w2) != -1 || fz_polls != 1)
            fz_die("poll did not abort uw_width", (size_t)fz_polls, 0);
        fz_polls = 0;
        fz_poll_at = 1;
        if (uw_count(&o, b, k, &c1) != -1)
            fz_die("poll did not abort uw_count", 0, 0);
        free(b);
    }
    return 0;
}
