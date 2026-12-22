#include <stdlib.h>
#include "dd.h"
#include "../../libregexp.h"

#define DD_RE_STEPS 100000000ull

static size_t re_strip_extended(const char* p, size_t n, char* out)
{
    size_t i, o = 0;
    int in_class = 0;
    for (i = 0; i < n; i++) {
        char ch = p[i];
        if (ch == '\\' && i + 1 < n) {
            out[o++] = ch;
            out[o++] = p[++i];
            continue;
        }
        if (in_class) {
            if (ch == ']')
                in_class = 0;
            out[o++] = ch;
            continue;
        }
        if (ch == '[') {
            in_class = 1;
            out[o++] = ch;
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v')
            continue;
        if (ch == '#') {
            while (i < n && p[i] != '\n')
                i++;
            continue;
        }
        out[o++] = ch;
    }
    return o;
}

int dd_regex_compile(dd_regex* r, const char* pat, size_t plen, const char* opts, size_t olen, void* opaque, dd_err* e)
{
    int flags = 0, len = 0;
    size_t i;
    char err[128];
    char* tmp = NULL;
    uint8_t* bc;
    memset(r, 0, sizeof *r);
    if (!opaque)
        return dd_fail(e, DD_E_BADVALUE, "$regex is not allowed in this context");
    if (memchr(pat, 0, plen))
        return dd_fail(e, DD_E_BADVALUE, "Regular expression cannot contain an embedded null byte");
    for (i = 0; i < olen; i++) {
        switch (opts[i]) {
        case 'i':
            flags |= LRE_FLAG_IGNORECASE;
            break;
        case 'm':
            flags |= LRE_FLAG_MULTILINE;
            break;
        case 's':
            flags |= LRE_FLAG_DOTALL;
            break;
        case 'x':
            if (!tmp) {
                tmp = malloc(plen + 1);
                if (!tmp)
                    return dd_fail(e, DD_E_OOM, "out of memory");
                plen = re_strip_extended(pat, plen, tmp);
                tmp[plen] = '\0';
                pat = tmp;
            }
            break;
        case 'u':
            flags |= LRE_FLAG_UNICODE;
            break;
        case 'l':
            break;
        default:
            free(tmp);
            return dd_fail(e, DD_E_BADVALUE, "invalid flag in regex options: %c", opts[i]);
        }
    }
    bc = lre_compile(&len, err, sizeof err, pat, plen, flags, opaque);
    free(tmp);
    if (!bc)
        return dd_fail(e, DD_E_BADVALUE, "Regular expression is invalid: %s", err);
    r->bc = malloc((size_t)len);
    if (!r->bc) {
        lre_realloc(opaque, bc, 0);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    memcpy(r->bc, bc, (size_t)len);
    lre_realloc(opaque, bc, 0);
    r->ncap = lre_get_alloc_count(r->bc);
    return 0;
}

static int re_grow(dd_regex* r, size_t need)
{
    if (r->u16cap >= need)
        return 0;
    {
        size_t nc = r->u16cap ? r->u16cap : 64;
        uint16_t* np;
        if (need > SIZE_MAX / sizeof *np)
            return -1;
        while (nc < need) {
            if (nc > SIZE_MAX / 2) {
                nc = need;
                break;
            }
            nc *= 2;
        }
        np = realloc(r->u16, nc * sizeof *np);
        if (!np)
            return -1;
        r->u16 = np;
        r->u16cap = nc;
    }
    return 0;
}

static size_t utf8_to_u16(const uint8_t* s, size_t n, uint16_t* dst, size_t* u16_to_byte, uint32_t* u16_to_cp)
{
    size_t i = 0, o = 0;
    uint32_t cp = 0;
    while (i < n) {
        size_t bpos = i;
        uint32_t c = s[i];
        if (c < 0x80u) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu && i + 1 < n && (s[i + 1] & 0xC0u) == 0x80u) {
            c = ((c & 0x1Fu) << 6) | (s[i + 1] & 0x3Fu);
            i += 2;
        } else if (c >= 0xE0u && c <= 0xEFu && i + 2 < n && (s[i + 1] & 0xC0u) == 0x80u
            && (s[i + 2] & 0xC0u) == 0x80u) {
            uint32_t v = ((c & 0x0Fu) << 12) | ((uint32_t)(s[i + 1] & 0x3Fu) << 6) | (s[i + 2] & 0x3Fu);
            if (v >= 0x800u && !(v >= 0xD800u && v <= 0xDFFFu)) {
                c = v;
                i += 3;
            } else {
                c = 0xFFFDu;
                i++;
            }
        } else if (c >= 0xF0u && c <= 0xF4u && i + 3 < n && (s[i + 1] & 0xC0u) == 0x80u
            && (s[i + 2] & 0xC0u) == 0x80u && (s[i + 3] & 0xC0u) == 0x80u) {
            uint32_t v = ((c & 0x07u) << 18) | ((uint32_t)(s[i + 1] & 0x3Fu) << 12)
                | ((uint32_t)(s[i + 2] & 0x3Fu) << 6) | (s[i + 3] & 0x3Fu);
            if (v >= 0x10000u && v <= 0x10FFFFu) {
                c = v;
                i += 4;
            } else {
                c = 0xFFFDu;
                i++;
            }
        } else {
            c = 0xFFFDu;
            i++;
        }
        if (c >= 0x10000u) {
            c -= 0x10000u;
            if (u16_to_byte) {
                u16_to_byte[o] = bpos;
                u16_to_cp[o] = cp;
            }
            dst[o++] = (uint16_t)(0xD800u + (c >> 10));
            if (u16_to_byte) {
                u16_to_byte[o] = bpos;
                u16_to_cp[o] = cp;
            }
            dst[o++] = (uint16_t)(0xDC00u + (c & 0x3FFu));
        } else {
            if (u16_to_byte) {
                u16_to_byte[o] = bpos;
                u16_to_cp[o] = cp;
            }
            dst[o++] = (uint16_t)c;
        }
        cp++;
    }
    if (u16_to_byte) {
        u16_to_byte[o] = n;
        u16_to_cp[o] = cp;
    }
    return o;
}

int dd_regex_match(dd_regex* r, const uint8_t* s, size_t n, void* opaque, dd_err* e)
{
    uint8_t* capstack[32];
    uint8_t** cap = capstack;
    const uint8_t* buf = s;
    int type = 0, len = (int)n, rc;
    size_t i;
    if (n > 0x7FFFFFFF)
        return dd_fail(e, DD_E_BADVALUE, "string too long for $regex");
    for (i = 0; i < n; i++)
        if (s[i] >= 0x80)
            break;
    if (i < n) {
        size_t o;
        if (re_grow(r, n + 1) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        o = utf8_to_u16(s, n, r->u16, NULL, NULL);
        buf = (const uint8_t*)r->u16;
        len = (int)o;
        type = 1;
    }
    if (r->ncap > 32) {
        cap = malloc((size_t)r->ncap * sizeof *cap);
        if (!cap)
            return dd_fail(e, DD_E_OOM, "out of memory");
    }
    rc = lre_exec_budget(cap, r->bc, buf, 0, len, type, opaque, DD_RE_STEPS);
    if (cap != capstack)
        free(cap);
    if (rc < 0) {
        if (rc == LRE_RET_TIMEOUT)
            return dd_fail(e, DD_E_REGEXTIMEOUT, "$regex execution exceeded its step budget");
        return dd_fail(e, DD_E_OOM, "$regex execution failed (out of memory)");
    }
    return rc == 1;
}

static void snap_u16_span(const uint16_t* u16, int len, size_t* rs, size_t* re)
{
    /* Keep surrogate pairs whole: extend high-surrogate end; drop orphaned low-surrogate start. */
    if (*re > *rs && *re < (size_t)len && u16[*re - 1] >= 0xD800u && u16[*re - 1] <= 0xDBFFu
        && u16[*re] >= 0xDC00u && u16[*re] <= 0xDFFFu)
        (*re)++;
    if (*rs > 0u && *rs < *re && u16[*rs - 1] >= 0xD800u && u16[*rs - 1] <= 0xDBFFu
        && u16[*rs] >= 0xDC00u && u16[*rs] <= 0xDFFFu)
        (*rs)++;
}

int dd_regex_find(dd_regex* r, const uint8_t* s, size_t n, int find_all, void* opaque, dd_regex_hit_cb cb, void* ud,
    dd_err* e)
{
    uint8_t* capstack[64];
    uint8_t** cap = capstack;
    size_t cs_stack[32], ce_stack[32];
    size_t *cap_s = cs_stack, *cap_e = ce_stack;
    size_t* u16_to_byte = NULL;
    uint32_t* u16_to_cp = NULL;
    const uint8_t* buf = s;
    uint64_t rem = DD_RE_STEPS;
    int type = 0, len = (int)n, cindex = 0, rc = 0, total_caps, ngrp, found = 0;
    size_t i;
    if (n > 0x7FFFFFFF)
        return dd_fail(e, DD_E_BADVALUE, "string too long for $regex");
    for (i = 0; i < n; i++)
        if (s[i] >= 0x80)
            break;
    if (i < n) {
        size_t o;
        if (re_grow(r, n + 1) < 0)
            return dd_fail(e, DD_E_OOM, "out of memory");
        u16_to_byte = malloc((n + 2) * sizeof *u16_to_byte);
        u16_to_cp = malloc((n + 2) * sizeof *u16_to_cp);
        if (!u16_to_byte || !u16_to_cp) {
            free(u16_to_byte);
            free(u16_to_cp);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
        o = utf8_to_u16(s, n, r->u16, u16_to_byte, u16_to_cp);
        buf = (const uint8_t*)r->u16;
        len = (int)o;
        type = 1;
    }
    total_caps = lre_get_capture_count(r->bc);
    ngrp = total_caps > 1 ? total_caps - 1 : 0;
    if (r->ncap > 64) {
        cap = malloc((size_t)r->ncap * sizeof *cap);
        if (!cap) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
    }
    if (ngrp > 32) {
        cap_s = malloc((size_t)ngrp * sizeof *cap_s);
        cap_e = malloc((size_t)ngrp * sizeof *cap_e);
        if (!cap_s || !cap_e) {
            rc = dd_fail(e, DD_E_OOM, "out of memory");
            goto out;
        }
    }
    for (;;) {
        uint64_t used = 0u;
        int mrc;
        size_t bs, be, raw_s, raw_e;
        uint32_t cp_idx;
        int g;
        if (rem == 0u) {
            rc = dd_fail(e, DD_E_REGEXTIMEOUT, "$regex execution exceeded its step budget");
            goto out;
        }
        mrc = lre_exec_budget_used(cap, r->bc, buf, cindex, len, type, opaque, rem, &used);
        rem = used >= rem ? 0u : rem - used;
        if (mrc < 0) {
            rc = mrc == LRE_RET_TIMEOUT ? dd_fail(e, DD_E_REGEXTIMEOUT, "$regex execution exceeded its step budget")
                                        : dd_fail(e, DD_E_OOM, "$regex execution failed (out of memory)");
            goto out;
        }
        if (mrc == 0)
            break;
        if (type == 0) {
            raw_s = (size_t)(cap[0] - buf);
            raw_e = (size_t)(cap[1] - buf);
            bs = raw_s;
            be = raw_e;
            cp_idx = (uint32_t)raw_s;
        } else {
            int orig_empty;
            raw_s = (size_t)(cap[0] - buf) / 2u;
            raw_e = (size_t)(cap[1] - buf) / 2u;
            orig_empty = (raw_e == raw_s);
            snap_u16_span(r->u16, len, &raw_s, &raw_e);
            if (!orig_empty && raw_e == raw_s) {
                /* Lone trailing surrogate collapsed to empty: skip phantom hit. */
                if (!find_all)
                    break;
                cindex = raw_e > (size_t)cindex ? (int)raw_e : cindex + 1;
                continue;
            }
            bs = u16_to_byte[raw_s];
            be = u16_to_byte[raw_e];
            cp_idx = u16_to_cp[raw_s];
        }
        for (g = 0; g < ngrp; g++) {
            const uint8_t* gs = cap[2 * (g + 1)];
            const uint8_t* ge = cap[2 * (g + 1) + 1];
            if (!gs || !ge) {
                cap_s[g] = SIZE_MAX;
                cap_e[g] = SIZE_MAX;
            } else if (type == 0) {
                cap_s[g] = (size_t)(gs - buf);
                cap_e[g] = (size_t)(ge - buf);
            } else {
                size_t grs = (size_t)(gs - buf) / 2u;
                size_t gre = (size_t)(ge - buf) / 2u;
                snap_u16_span(r->u16, len, &grs, &gre);
                cap_s[g] = u16_to_byte[grs];
                cap_e[g] = u16_to_byte[gre];
            }
        }
        found = 1;
        if (cb && cb(ud, cp_idx, bs, be, ngrp, cap_s, cap_e) < 0) {
            rc = -1;
            goto out;
        }
        if (!find_all)
            break;
        if (raw_e > (size_t)cindex) {
            cindex = (int)raw_e;
        } else {
            if (cindex >= len)
                break;
            if (type == 1 && r->u16[cindex] >= 0xD800 && r->u16[cindex] <= 0xDBFF
                && cindex + 1 < len && r->u16[cindex + 1] >= 0xDC00 && r->u16[cindex + 1] <= 0xDFFF)
                cindex += 2;
            else
                cindex += 1;
        }
    }
    rc = found;
out:
    if (cap_s != cs_stack)
        free(cap_s);
    if (cap_e != ce_stack)
        free(cap_e);
    if (cap != capstack)
        free(cap);
    free(u16_to_byte);
    free(u16_to_cp);
    return rc;
}

void dd_regex_free(dd_regex* r)
{
    free(r->bc);
    free(r->u16);
    memset(r, 0, sizeof *r);
}
