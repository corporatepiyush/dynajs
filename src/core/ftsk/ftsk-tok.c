#include "ftsk-internal.h"

int ftsk_valid_utf8(const uint8_t* s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned c = s[i];
        if (c < 0x80u) {
            i++;
            continue;
        }
        if (c < 0xC2u || c > 0xF4u)
            return 0;
        if (c < 0xE0u) {
            if (i + 1u >= len || (s[i + 1u] & 0xC0u) != 0x80u)
                return 0;
            i += 2u;
        } else if (c < 0xF0u) {
            unsigned b1;
            if (i + 2u >= len)
                return 0;
            b1 = s[i + 1u];
            if ((b1 & 0xC0u) != 0x80u || (s[i + 2u] & 0xC0u) != 0x80u)
                return 0;
            if ((c == 0xE0u && b1 < 0xA0u) || (c == 0xEDu && b1 > 0x9Fu))
                return 0;
            i += 3u;
        } else {
            unsigned b1;
            if (i + 3u >= len)
                return 0;
            b1 = s[i + 1u];
            if ((b1 & 0xC0u) != 0x80u || (s[i + 2u] & 0xC0u) != 0x80u || (s[i + 3u] & 0xC0u) != 0x80u)
                return 0;
            if ((c == 0xF0u && b1 < 0x90u) || (c == 0xF4u && b1 > 0x8Fu))
                return 0;
            i += 4u;
        }
    }
    return 1;
}

static const uint8_t FTSK_ASCII_WORD[128] = {
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    1,1,1,1,1,1,1,1, 1,1,0,0,0,0,0,0,
    0,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2, 2,2,2,0,0,0,0,1,
    0,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1, 1,1,1,0,0,0,0,0,
};

static int ftsk_word_byte(const uint8_t* s, size_t n, size_t i, size_t* skip)
{
    uint8_t c = s[i];
    *skip = 1u;
    if (c < 0x80u)
        return FTSK_ASCII_WORD[c] != 0u;
    if (c == 0xC2u && i + 1u < n && s[i + 1u] >= 0xA0u && s[i + 1u] <= 0xBFu
        && s[i + 1u] != 0xAAu && s[i + 1u] != 0xB5u && s[i + 1u] != 0xBAu) {
        *skip = 2u;
        return 0;
    }
    if (c == 0xE2u && i + 2u < n && (s[i + 1u] == 0x80u || s[i + 1u] == 0x81u)) {
        *skip = 3u;
        return 0;
    }
    if (c == 0xE3u && i + 2u < n && s[i + 1u] == 0x80u) {
        *skip = 3u;
        return 0;
    }
    if (c == 0xEFu && i + 2u < n
        && ((s[i + 1u] == 0xBCu && s[i + 2u] >= 0x81u && s[i + 2u] <= 0x8Fu)
            || (s[i + 1u] == 0xBDu && s[i + 2u] >= 0x9Bu))) {
        *skip = 3u;
        return 0;
    }
    return 1;
}

int ftsk_tokenize(const char* text, size_t len, ftsk_tok_cb cb, void* ud)
{
    const uint8_t* s = (const uint8_t*)text;
    char buf[FTSK_MAX_TOK];
    size_t i = 0, skip = 1u;
    if (!cb)
        return FTSK_E_ARG;
    if (!text && len)
        return FTSK_E_ARG;
    while (i < len) {
        size_t start, tlen = 0;
        int trunc = 0, need_copy = 0;
        while (i < len) {
            uint8_t c = s[i];
            if (c < 0x80u) {
                if (FTSK_ASCII_WORD[c])
                    break;
                i++;
            } else if (!ftsk_word_byte(s, len, i, &skip)) {
                i += skip;
            } else {
                break;
            }
        }
        start = i;
        while (i < len) {
            uint8_t c = s[i];
            if (c < 0x80u) {
                uint8_t cls = FTSK_ASCII_WORD[c];
                if (!cls)
                    break;
                if (cls == 2u) {
                    need_copy = 1;
                    break;
                }
                i++;
            } else {
                need_copy = 1;
                break;
            }
        }
        if (!need_copy) {
            tlen = i - start;
            if (tlen > 0u) {
                int rc = cb(ud, (const char*)(s + start), tlen <= FTSK_MAX_TOK ? tlen : FTSK_MAX_TOK);
                if (rc)
                    return rc;
                continue;
            }
            i = start;
            tlen = 0;
        } else {
            size_t pref = i - start;
            if (pref > FTSK_MAX_TOK) {
                tlen = FTSK_MAX_TOK;
                trunc = 1;
                memcpy(buf, s + start, FTSK_MAX_TOK);
            } else if (pref) {
                memcpy(buf, s + start, pref);
                tlen = pref;
            }
        }
        while (i < len && ftsk_word_byte(s, len, i, &skip)) {
            uint8_t c = s[i];
            if (tlen < FTSK_MAX_TOK)
                buf[tlen++] = (char)(c >= 'A' && c <= 'Z' ? c + 32u : c);
            else
                trunc = 1;
            i++;
        }
        if (trunc) {
            size_t k = tlen;
            while (k > 0 && ((uint8_t)buf[k - 1u] & 0xC0u) == 0x80u)
                k--;
            if (k > 0) {
                uint8_t lead = (uint8_t)buf[k - 1u];
                size_t need = lead >= 0xF0u ? 4u : lead >= 0xE0u ? 3u : lead >= 0xC0u ? 2u : 1u;
                if (tlen - (k - 1u) < need)
                    tlen = k - 1u;
            }
        }
        if (tlen) {
            int rc = cb(ud, buf, tlen);
            if (rc)
                return rc;
        }
    }
    return FTSK_OK;
}
