#include "textk-int.h"

static size_t nz_clen(uint8_t b)
{
    return b < 0x80u ? 1 : b < 0xE0u ? 2 : b < 0xF0u ? 3 : 4;
}

static size_t nz_put(uint8_t* o, uint32_t cp)
{
    if (cp < 0x80u) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800u) {
        o[0] = (uint8_t)(0xC0u | (cp >> 6));
        o[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        o[0] = (uint8_t)(0xE0u | (cp >> 12));
        o[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        o[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    o[0] = (uint8_t)(0xF0u | (cp >> 18));
    o[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    o[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    o[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 4;
}

static int nz_alloc(size_t n, int want, dyn_tk_nstr_t* out)
{
    memset(out, 0, sizeof *out);
    out->p = dyn_tk_malloc(n + 1);
    if (want) {
        out->ost = dyn_tk_malloc((n + 1) * 4);
        out->oen = dyn_tk_malloc((n + 1) * 4);
    }
    if (!out->p || (want && (!out->ost || !out->oen))) {
        dyn_tk_nstr_free(out);
        return DYN_TK_E_NOMEM;
    }
    return 0;
}

int tk_nz_transform(const uint8_t* s, size_t n, const uint32_t* cp, const int32_t* ch, size_t nt, int want, dyn_tk_nstr_t* out)
{
    size_t i, total = 0, o = 0, cb = 0;
    uint32_t lrs = 0, lre = 0;
    uint8_t tmp[4];
    int rc;
    for (i = 0; i < nt; i++)
        total += nz_put(tmp, cp[i]);
    if ((rc = nz_alloc(total, want, out)) != 0)
        return rc;
    for (i = 0; i < nt; i++) {
        uint32_t rs, re;
        size_t l = nz_put(out->p + o, cp[i]), k;
        if (ch[i] > 0) {
            rs = lrs;
            re = lre;
        } else {
            size_t cnt = 1 + (size_t)(-(int64_t)ch[i]);
            if (cb < n) {
                rs = (uint32_t)cb;
                re = (uint32_t)(cb + nz_clen(s[cb]) > n ? n : cb + nz_clen(s[cb]));
            } else {
                rs = lrs;
                re = lre;
            }
            while (cnt-- && cb < n) {
                size_t e = cb + nz_clen(s[cb]);
                if (e > n)
                    e = n;
                lrs = (uint32_t)cb;
                lre = (uint32_t)e;
                cb = e;
            }
        }
        if (want)
            for (k = 0; k < l; k++) {
                out->ost[o + k] = rs;
                out->oen[o + k] = re;
            }
        o += l;
    }
    out->n = o;
    return 0;
}

int tk_nz_prepend(const uint8_t* pre, size_t pn, const uint8_t* s, size_t n, int want, dyn_tk_nstr_t* out)
{
    size_t fl, i = 0, o;
    int rc;
    if (n == 0)
        return 1;
    if (n > SIZE_MAX - pn - 1)
        return DYN_TK_E_LIMIT;
    fl = nz_clen(s[0]);
    if (fl > n)
        fl = n;
    if ((rc = nz_alloc(pn + n, want, out)) != 0)
        return rc;
    memcpy(out->p, pre, pn);
    memcpy(out->p + pn, s, n);
    out->n = pn + n;
    if (want) {
        for (o = 0; o < pn + fl; o++) {
            out->ost[o] = 0;
            out->oen[o] = (uint32_t)fl;
        }
        i = fl;
        while (i < n) {
            size_t e = i + nz_clen(s[i]), k;
            if (e > n)
                e = n;
            for (k = i; k < e; k++) {
                out->ost[pn + k] = (uint32_t)i;
                out->oen[pn + k] = (uint32_t)e;
            }
            i = e;
        }
    }
    return 0;
}

static int nz_ws(uint32_t c)
{
    return c == '\t' || c == '\n' || c == '\r' || dyn_tk_is_space(c);
}

int tk_nz_strip(const uint8_t* s, size_t n, int left, int right, int want, dyn_tk_nstr_t* out)
{
    size_t a = 0, e = n, i;
    int rc;
    if (left)
        while (a < n) {
            size_t j = a;
            uint32_t c = dyn_tk_utf8_next(s, n, &j);
            if (!nz_ws(c))
                break;
            a = j;
        }
    if (right)
        while (e > a) {
            size_t k = e - 1, j;
            while (k > a && (s[k] & 0xC0u) == 0x80u)
                k--;
            j = k;
            if (!nz_ws(dyn_tk_utf8_next(s, e, &j)))
                break;
            e = k;
        }
    if (a == 0 && e == n)
        return 1;
    if ((rc = nz_alloc(e - a, want, out)) != 0)
        return rc;
    memcpy(out->p, s + a, e - a);
    out->n = e - a;
    if (want) {
        i = a;
        while (i < e) {
            size_t j = i, k;
            dyn_tk_utf8_next(s, e, &j);
            for (k = i; k < j; k++) {
                out->ost[k - a] = (uint32_t)i;
                out->oen[k - a] = (uint32_t)j;
            }
            i = j;
        }
    }
    return 0;
}

static size_t nz_match(const tk_rep_t* r, const uint8_t* s, size_t n, size_t pos)
{
    if (r->run_min) {
        size_t i = pos, cnt = 0;
        while (i + r->plen <= n && memcmp(s + i, r->pat, r->plen) == 0) {
            i += r->plen;
            cnt++;
        }
        return cnt >= r->run_min ? i - pos : 0;
    }
    return pos + r->plen <= n && memcmp(s + pos, r->pat, r->plen) == 0 ? r->plen : 0;
}

int tk_nz_replace(const tk_rep_t* r, const uint8_t* s, size_t n, int want, dyn_tk_nstr_t* out)
{
    size_t pos = 0, o = 0, nm = 0, total = 0;
    int rc;
    if (r->plen == 0)
        return 1;
    while (pos < n) {
        size_t m = nz_match(r, s, n, pos), l;
        if (m) {
            nm++;
            total += r->clen;
            pos += m;
        } else {
            l = nz_clen(s[pos]);
            if (l > n - pos)
                l = n - pos;
            total += l;
            pos += l;
        }
    }
    if (!nm)
        return 1;
    if ((rc = nz_alloc(total, want, out)) != 0)
        return rc;
    pos = 0;
    while (pos < n) {
        size_t m = nz_match(r, s, n, pos);
        if (m) {
            size_t q = pos, lq = pos, k;
            while (q < pos + m) {
                lq = q;
                q += nz_clen(s[q]);
            }
            memcpy(out->p + o, r->content, r->clen);
            if (want)
                for (k = 0; k < r->clen; k++) {
                    out->ost[o + k] = (uint32_t)lq;
                    out->oen[o + k] = (uint32_t)(pos + m);
                }
            o += r->clen;
            pos += m;
        } else {
            size_t l = nz_clen(s[pos]), k;
            if (l > n - pos)
                l = n - pos;
            memcpy(out->p + o, s + pos, l);
            if (want)
                for (k = 0; k < l; k++) {
                    out->ost[o + k] = (uint32_t)pos;
                    out->oen[o + k] = (uint32_t)(pos + l);
                }
            o += l;
            pos += l;
        }
    }
    out->n = o;
    return 0;
}
