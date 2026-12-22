#include "../dyn-smppk.h"

#include <string.h>

#define ESC_MARK 0xFFFFu

static const uint16_t g7[128] = {
    0x0040, 0x00A3, 0x0024, 0x00A5, 0x00E8, 0x00E9, 0x00F9, 0x00EC, 0x00F2, 0x00C7, 0x000A, 0x00D8, 0x00F8, 0x000D, 0x00C5, 0x00E5,
    0x0394, 0x005F, 0x03A6, 0x0393, 0x039B, 0x03A9, 0x03A0, 0x03A8, 0x03A3, 0x0398, 0x039E, ESC_MARK, 0x00C6, 0x00E6, 0x00DF, 0x00C9,
    0x0020, 0x0021, 0x0022, 0x0023, 0x00A4, 0x0025, 0x0026, 0x0027, 0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037, 0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
    0x00A1, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047, 0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
    0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057, 0x0058, 0x0059, 0x005A, 0x00C4, 0x00D6, 0x00D1, 0x00DC, 0x00A7,
    0x00BF, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067, 0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
    0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077, 0x0078, 0x0079, 0x007A, 0x00E4, 0x00F6, 0x00F1, 0x00FC, 0x00E0,
};

static const struct {
    uint8_t code;
    uint16_t cp;
} ext[] = {
    { 0x0A, 0x000C }, { 0x14, 0x005E }, { 0x28, 0x007B }, { 0x29, 0x007D }, { 0x2F, 0x005C },
    { 0x3C, 0x005B }, { 0x3D, 0x007E }, { 0x3E, 0x005D }, { 0x40, 0x007C }, { 0x65, 0x20AC },
};

static int u8next(const uint8_t* s, size_t n, size_t* i, uint32_t* cp)
{
    uint8_t c = s[*i];
    size_t k = *i;
    if (c < 0x80) {
        *cp = c;
        *i = k + 1;
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        if (k + 1 >= n || (s[k + 1] & 0xC0) != 0x80)
            return 0;
        *cp = (uint32_t)(c & 0x1F) << 6 | (s[k + 1] & 0x3Fu);
        *i = k + 2;
        return 1;
    }
    if (c >= 0xE0 && c <= 0xEF) {
        uint8_t lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
        if (k + 2 >= n || s[k + 1] < lo || s[k + 1] > hi || (s[k + 2] & 0xC0) != 0x80)
            return 0;
        *cp = (uint32_t)(c & 0x0F) << 12 | (uint32_t)(s[k + 1] & 0x3F) << 6 | (s[k + 2] & 0x3Fu);
        *i = k + 3;
        return 1;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        uint8_t lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
        if (k + 3 >= n || s[k + 1] < lo || s[k + 1] > hi || (s[k + 2] & 0xC0) != 0x80 || (s[k + 3] & 0xC0) != 0x80)
            return 0;
        *cp = (uint32_t)(c & 0x07) << 18 | (uint32_t)(s[k + 1] & 0x3F) << 12 | (uint32_t)(s[k + 2] & 0x3F) << 6 | (s[k + 3] & 0x3Fu);
        *i = k + 4;
        return 1;
    }
    return 0;
}

static void put_utf8(dyn_sb_t* o, uint32_t cp)
{
    char b[4];
    if (cp < 0x80) {
        b[0] = (char)cp;
        dyn_sb_put(o, b, 1);
    } else if (cp < 0x800) {
        b[0] = (char)(0xC0 | cp >> 6);
        b[1] = (char)(0x80 | (cp & 0x3F));
        dyn_sb_put(o, b, 2);
    } else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | cp >> 12);
        b[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        b[2] = (char)(0x80 | (cp & 0x3F));
        dyn_sb_put(o, b, 3);
    } else {
        b[0] = (char)(0xF0 | cp >> 18);
        b[1] = (char)(0x80 | (cp >> 12 & 0x3F));
        b[2] = (char)(0x80 | (cp >> 6 & 0x3F));
        b[3] = (char)(0x80 | (cp & 0x3F));
        dyn_sb_put(o, b, 4);
    }
}

int smppk_utf8_valid(const uint8_t* s, size_t n)
{
    size_t i = 0;
    uint32_t cp;
    while (i < n)
        if (!u8next(s, n, &i, &cp))
            return 0;
    return 1;
}

static int gsm_code(uint32_t cp)
{
    size_t i;
    if (cp < 0x80) {
        if (cp == 0x0A || cp == 0x0D)
            return (int)cp;
        if (cp == 0x24)
            return 2;
        if (cp == 0x40)
            return 0;
        if (cp == 0x5F)
            return 0x11;
        if ((cp >= 0x20 && cp <= 0x3F) || (cp >= 0x41 && cp <= 0x5A) || (cp >= 0x61 && cp <= 0x7A))
            return (int)cp;
        for (i = 0; i < sizeof ext / sizeof ext[0]; i++)
            if (ext[i].cp == cp)
                return 0x100 | ext[i].code;
        return -1;
    }
    for (i = 0; i < 128; i++)
        if (g7[i] == cp && i != 0x1B)
            return (int)i;
    for (i = 0; i < sizeof ext / sizeof ext[0]; i++)
        if (ext[i].cp == cp)
            return 0x100 | ext[i].code;
    return -1;
}

int smppk_text_kind(const uint8_t* s, size_t n)
{
    size_t i = 0;
    uint32_t cp;
    int kind = SMPPK_ENC_GSM7;
    while (i < n) {
        if (!u8next(s, n, &i, &cp))
            return SMPPK_EBAD;
        if (kind == SMPPK_ENC_GSM7 && gsm_code(cp) < 0)
            kind = SMPPK_ENC_UCS2;
    }
    return kind;
}

int smppk_gsm_septets(const uint8_t* s, size_t n, dyn_sb_t* out)
{
    size_t i = 0, start = out->n;
    uint32_t cp;
    while (i < n) {
        int g;
        if (!u8next(s, n, &i, &cp) || (g = gsm_code(cp)) < 0) {
            out->n = start;
            return SMPPK_EBAD;
        }
        if (g & 0x100)
            dyn_sb_putc(out, 0x1B);
        dyn_sb_putc(out, (char)(g & 0x7F));
    }
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_gsm_to_utf8(const uint8_t* sept, size_t n, dyn_sb_t* out)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = sept[i];
        uint32_t cp;
        if (c >= 0x80) {
            put_utf8(out, 0xFFFD);
            continue;
        }
        if (c != 0x1B) {
            put_utf8(out, g7[c]);
            continue;
        }
        if (i + 1 >= n) {
            put_utf8(out, 0x20);
            continue;
        }
        c = sept[++i];
        cp = 0;
        if (c >= 0x80)
            cp = 0xFFFD;
        else if (c == 0x1B)
            cp = 0x20;
        else {
            size_t k;
            for (k = 0; k < sizeof ext / sizeof ext[0]; k++)
                if (ext[k].code == c)
                    cp = ext[k].cp;
            if (!cp)
                cp = g7[c];
        }
        put_utf8(out, cp);
    }
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_gsm_pack(const uint8_t* sept, size_t n, unsigned fill, dyn_sb_t* out)
{
    uint32_t acc = 0;
    unsigned bits = fill;
    size_t i;
    if (fill > 6)
        return SMPPK_EARG;
    if (n == 0)
        return SMPPK_OK;
    for (i = 0; i < n; i++) {
        acc |= (uint32_t)(sept[i] & 0x7Fu) << bits;
        bits += 7;
        while (bits >= 8) {
            dyn_sb_putc(out, (char)(acc & 0xFFu));
            acc >>= 8;
            bits -= 8;
        }
    }
    if (bits)
        dyn_sb_putc(out, (char)(acc & 0xFFu));
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_gsm_unpack(const uint8_t* in, size_t n, unsigned fill, dyn_sb_t* sept_out)
{
    size_t total = n * 8, count, k;
    if (fill > 6)
        return SMPPK_EARG;
    if (total <= fill)
        return SMPPK_OK;
    count = (total - fill) / 7;
    for (k = 0; k < count; k++) {
        size_t bit = fill + 7 * k, byte = bit / 8;
        unsigned shift = (unsigned)(bit % 8), v = (unsigned)in[byte] >> shift;
        if (shift > 1)
            v |= (unsigned)in[byte + 1] << (8 - shift);
        if (k + 1 == count && (total - fill) % 7 == 0 && (v & 0x7Fu) == 0)
            break;
        dyn_sb_putc(sept_out, (char)(v & 0x7Fu));
    }
    return sept_out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

unsigned smppk_gsm_fill(size_t udh_len)
{
    return (unsigned)((7 - (udh_len * 8) % 7) % 7);
}

int smppk_ucs2_encode(const uint8_t* s, size_t n, dyn_sb_t* out)
{
    size_t i = 0, start = out->n;
    uint32_t cp;
    while (i < n) {
        char b[4];
        if (!u8next(s, n, &i, &cp)) {
            out->n = start;
            return SMPPK_EBAD;
        }
        if (cp < 0x10000) {
            b[0] = (char)(cp >> 8);
            b[1] = (char)cp;
            dyn_sb_put(out, b, 2);
        } else {
            uint32_t v = cp - 0x10000;
            uint32_t hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
            b[0] = (char)(hi >> 8);
            b[1] = (char)hi;
            b[2] = (char)(lo >> 8);
            b[3] = (char)lo;
            dyn_sb_put(out, b, 4);
        }
    }
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_ucs2_to_utf8(const uint8_t* in, size_t n, dyn_sb_t* out)
{
    size_t i = 0;
    while (i + 1 < n) {
        uint32_t u = (uint32_t)in[i] << 8 | in[i + 1];
        i += 2;
        if (u >= 0xD800 && u <= 0xDBFF) {
            if (i + 1 < n) {
                uint32_t l = (uint32_t)in[i] << 8 | in[i + 1];
                if (l >= 0xDC00 && l <= 0xDFFF) {
                    i += 2;
                    put_utf8(out, 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00));
                    continue;
                }
            }
            put_utf8(out, 0xFFFD);
        } else if (u >= 0xDC00 && u <= 0xDFFF)
            put_utf8(out, 0xFFFD);
        else
            put_utf8(out, u);
    }
    if (i < n)
        put_utf8(out, 0xFFFD);
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_latin1_encode(const uint8_t* s, size_t n, int ascii, dyn_sb_t* out)
{
    size_t i = 0, start = out->n;
    uint32_t cp, lim = ascii ? 0x7Fu : 0xFFu;
    while (i < n) {
        if (!u8next(s, n, &i, &cp) || cp > lim) {
            out->n = start;
            return SMPPK_EBAD;
        }
        dyn_sb_putc(out, (char)cp);
    }
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}

int smppk_latin1_to_utf8(const uint8_t* in, size_t n, int ascii, dyn_sb_t* out)
{
    size_t i;
    for (i = 0; i < n; i++)
        put_utf8(out, ascii && in[i] >= 0x80 ? 0xFFFDu : in[i]);
    return out->oom ? SMPPK_ENOMEM : SMPPK_OK;
}
