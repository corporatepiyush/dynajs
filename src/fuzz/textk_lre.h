#ifndef TEXTK_LRE_H
#define TEXTK_LRE_H

#include "../cutils.h"
#include "../libregexp.h"
#include "../core/textk/textk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

BOOL lre_check_stack_overflow(void* o, size_t n)
{
    (void)o;
    (void)n;
    return FALSE;
}

void* lre_realloc(void* o, void* p, size_t n)
{
    (void)o;
    if (!n) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

int lre_check_timeout(void* o)
{
    (void)o;
    return 0;
}

#define TKL_WS "\\x09-\\x0d\\x20\\x85\\xa0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000"
#define TKL_CONTR "(?i:[sdmt]|ll|ve|re)"
#define TKL_CONTR2 "(?i:'s|'t|'re|'ve|'m|'ll|'d)"
#define TKL_UP "[\\p{Lu}\\p{Lt}\\p{Lm}\\p{Lo}\\p{M}]"
#define TKL_LO "[\\p{Ll}\\p{Lm}\\p{Lo}\\p{M}]"

static const char* const tkl_pat[DYN_TK_NPAT] = {
    "'" TKL_CONTR "|[^\\r\\n\\p{L}\\p{N}]?\\p{L}+|\\p{N}{1,3}| ?[^" TKL_WS "\\p{L}\\p{N}]+[\\r\\n]*|[" TKL_WS "]+$|[" TKL_WS "]*[\\r\\n]|[" TKL_WS "]+(?![^" TKL_WS "])|[" TKL_WS "]",
    "[^\\r\\n\\p{L}\\p{N}]?" TKL_UP "*" TKL_LO "+" TKL_CONTR2 "?|[^\\r\\n\\p{L}\\p{N}]?" TKL_UP "+" TKL_LO "*" TKL_CONTR2 "?|\\p{N}{1,3}| ?[^" TKL_WS "\\p{L}\\p{N}]+[\\r\\n/]*|[" TKL_WS "]*[\\r\\n]+|[" TKL_WS "]+(?![^" TKL_WS "])|[" TKL_WS "]+",
};

typedef struct {
    uint8_t* bc[DYN_TK_NPAT];
} tkl_t;

static inline int tkl_init(tkl_t* t)
{
    int p;
    for (p = 0; p < DYN_TK_NPAT; p++) {
        char err[128];
        int bl;
        t->bc[p] = lre_compile(&bl, err, sizeof err, tkl_pat[p], strlen(tkl_pat[p]), LRE_FLAG_UNICODE | LRE_FLAG_STICKY, NULL);
        if (!t->bc[p]) {
            fprintf(stderr, "textk_lre: pattern %d does not compile: %s\n", p, err);
            return -1;
        }
    }
    return 0;
}

static inline void tkl_free(tkl_t* t)
{
    int p;
    for (p = 0; p < DYN_TK_NPAT; p++)
        free(t->bc[p]);
}

static inline int tkl_to16(const uint8_t* s, size_t n, uint16_t* out, size_t* map, size_t* outn)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint32_t c = s[i], l = 1;
        if (c >= 0xF0) {
            c = ((c & 7u) << 18) | ((uint32_t)(s[i + 1] & 63u) << 12) | ((uint32_t)(s[i + 2] & 63u) << 6) | (s[i + 3] & 63u);
            l = 4;
        } else if (c >= 0xE0) {
            c = ((c & 15u) << 12) | ((uint32_t)(s[i + 1] & 63u) << 6) | (s[i + 2] & 63u);
            l = 3;
        } else if (c >= 0xC0) {
            c = ((c & 31u) << 6) | (s[i + 1] & 63u);
            l = 2;
        }
        map[o] = i;
        if (c >= 0x10000) {
            c -= 0x10000;
            out[o++] = (uint16_t)(0xD800 + (c >> 10));
            map[o] = i;
            out[o++] = (uint16_t)(0xDC00 + (c & 1023));
        } else {
            out[o++] = (uint16_t)c;
        }
        i += l;
    }
    map[o] = n;
    *outn = o;
    return 0;
}

static inline int tkl_oracle_pieces(const tkl_t* t, int pattern, const uint8_t* s, size_t n, size_t* ends, size_t* nends)
{
    uint16_t* u = (uint16_t*)calloc(n + 9, sizeof *u);
    size_t* map = (size_t*)malloc((n + 2) * sizeof *map);
    size_t un = 0, pos = 0, k = 0;
    if (!u || !map) {
        free(u);
        free(map);
        return -1;
    }
    tkl_to16(s, n, u, map, &un);
    while (pos < un) {
        uint8_t* cap[64];
        int r = lre_exec(cap, t->bc[pattern], (const uint8_t*)u, (int)pos, (int)un, 1, NULL);
        size_t e;
        if (r != 1) {
            free(u);
            free(map);
            return -1;
        }
        e = (size_t)((uint16_t*)cap[1] - u);
        if (e <= pos || e > un) {
            free(u);
            free(map);
            return -1;
        }
        ends[k++] = map[e];
        pos = e;
    }
    free(u);
    free(map);
    *nends = k;
    return 0;
}

#endif
