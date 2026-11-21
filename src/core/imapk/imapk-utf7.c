#include "../dyn-imapk.h"
#include "imapk-int.h"

static const char u7_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";

static int u7_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == ',')
        return 63;
    return -1;
}

static void u7_putc(imapk_buf_t* o, char c)
{
    imapk_buf_put(o, &c, 1);
}

static void u7_put_cp(imapk_buf_t* o, uint32_t cp)
{
    char b[4];
    size_t k;
    if (cp < 0x80) {
        b[0] = (char)cp;
        k = 1;
    } else if (cp < 0x800) {
        b[0] = (char)(0xC0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 0x3F));
        k = 2;
    } else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (char)(0x80 | (cp & 0x3F));
        k = 3;
    } else {
        b[0] = (char)(0xF0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (char)(0x80 | (cp & 0x3F));
        k = 4;
    }
    imapk_buf_put(o, b, k);
}

int imapk_mutf7_encode(imapk_buf_t* o, const char* str, size_t n)
{
    const uint8_t* s = (const uint8_t*)str;
    size_t i = 0;
    uint32_t bits = 0, cp, u[2];
    int nb = 0, run = 0, k, nu, j;
    while (i < n) {
        if ((k = imapk__utf8_cp(s + i, n - i, &cp)) <= 0 || !cp)
            return IMAPK_EBAD;
        i += (size_t)k;
        if (cp >= 0x20 && cp <= 0x7e) {
            if (run) {
                if (nb)
                    u7_putc(o, u7_b64[(bits << (6 - nb)) & 63u]);
                u7_putc(o, '-');
                run = nb = 0;
                bits = 0;
            }
            u7_putc(o, (char)cp);
            if (cp == '&')
                u7_putc(o, '-');
            continue;
        }
        if (!run) {
            u7_putc(o, '&');
            run = 1;
        }
        if (cp >= 0x10000) {
            u[0] = 0xD800 + ((cp - 0x10000) >> 10);
            u[1] = 0xDC00 + ((cp - 0x10000) & 0x3FF);
            nu = 2;
        } else {
            u[0] = cp;
            nu = 1;
        }
        for (j = 0; j < nu; j++) {
            bits = (bits << 16) | u[j];
            nb += 16;
            while (nb >= 6) {
                nb -= 6;
                u7_putc(o, u7_b64[(bits >> nb) & 63u]);
            }
            bits &= (1u << nb) - 1u;
        }
    }
    if (run) {
        if (nb)
            u7_putc(o, u7_b64[(bits << (6 - nb)) & 63u]);
        u7_putc(o, '-');
    }
    return o->oom ? IMAPK_ENOMEM : IMAPK_OK;
}

int imapk_mutf7_decode(imapk_buf_t* o, const char* str, size_t n)
{
    const uint8_t* s = (const uint8_t*)str;
    size_t i = 0;
    int prev_run = 0;
    while (i < n) {
        uint32_t bits = 0, hi = 0, cnt = 0;
        int nb = 0, v;
        if (s[i] < 0x20 || s[i] > 0x7e)
            return IMAPK_EBAD;
        if (s[i] != '&') {
            u7_putc(o, (char)s[i++]);
            prev_run = 0;
            continue;
        }
        if (++i < n && s[i] == '-') {
            u7_putc(o, '&');
            i++;
            prev_run = 0;
            continue;
        }
        if (prev_run)
            return IMAPK_EBAD;
        while (i < n && s[i] != '-') {
            if ((v = u7_val(s[i++])) < 0)
                return IMAPK_EBAD;
            bits = (bits << 6) | (uint32_t)v;
            nb += 6;
            if (nb >= 16) {
                uint32_t un;
                nb -= 16;
                un = (bits >> nb) & 0xFFFFu;
                bits &= (1u << nb) - 1u;
                if (hi) {
                    if (un < 0xDC00 || un > 0xDFFF)
                        return IMAPK_EBAD;
                    u7_put_cp(o, 0x10000 + ((hi - 0xD800) << 10) + (un - 0xDC00));
                    hi = 0;
                } else if (un >= 0xD800 && un <= 0xDBFF)
                    hi = un;
                else if (un >= 0xDC00 && un <= 0xDFFF)
                    return IMAPK_EBAD;
                else if (!un || (un >= 0x20 && un <= 0x7e))
                    return IMAPK_EBAD;
                else
                    u7_put_cp(o, un);
                cnt++;
            }
        }
        if (i >= n || !cnt || hi || nb >= 6 || bits)
            return IMAPK_EBAD;
        i++;
        prev_run = 1;
    }
    return o->oom ? IMAPK_ENOMEM : IMAPK_OK;
}

int imapk_mbox_decode(imapk_buf_t* o, const char* str, size_t n, unsigned flags)
{
    const uint8_t* s = (const uint8_t*)str;
    size_t i;
    uint32_t cp;
    int k;
    if (!(flags & IMAPK_F_UTF8))
        return imapk_mutf7_decode(o, str, n);
    for (i = 0; i < n; i += (size_t)k)
        if ((k = imapk__utf8_cp(s + i, n - i, &cp)) <= 0 || !cp)
            return IMAPK_EBAD;
    return imapk_buf_put(o, s, n);
}
