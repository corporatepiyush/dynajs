#include <stdlib.h>
#include <string.h>

#include "../dyn-webauthnk.h"

int wak_authdata_parse(const uint8_t* p, size_t n, int want_attested, wak_authdata_t* a)
{
    size_t pos = 37, cl;
    memset(a, 0, sizeof *a);
    if (n < 37)
        return WAK_E_AUTHDATA;
    a->rp_id_hash = p;
    a->flags = p[32];
    if (a->flags & WAK_FLAG_RFU)
        return WAK_E_AUTHDATA;
    a->sign_count = ((uint32_t)p[33] << 24) | ((uint32_t)p[34] << 16) | ((uint32_t)p[35] << 8) | (uint32_t)p[36];
    if (a->flags & WAK_FLAG_AT) {
        size_t idlen;
        if (!want_attested || n - pos < 18)
            return WAK_E_AUTHDATA;
        a->aaguid = p + pos;
        idlen = ((size_t)p[pos + 16] << 8) | (size_t)p[pos + 17];
        pos += 18;
        if (idlen == 0 || idlen > WAK_CRED_ID_MAX)
            return WAK_E_CRED_ID;
        if (n - pos < idlen)
            return WAK_E_AUTHDATA;
        a->cred_id = p + pos;
        a->cred_id_n = idlen;
        pos += idlen;
        if (pos >= n || wak_cbor_item_len(p + pos, n - pos, 0, &cl) || !wak_cbor_is_map(p + pos, cl))
            return WAK_E_COSE;
        a->cose = p + pos;
        a->cose_n = cl;
        pos += cl;
    } else if (want_attested) {
        return WAK_E_AUTHDATA;
    }
    if (a->flags & WAK_FLAG_ED) {
        if (pos >= n || wak_cbor_item_len(p + pos, n - pos, 0, &cl) || cl != n - pos || !wak_cbor_is_map(p + pos, cl))
            return WAK_E_EXT;
        a->ext = p + pos;
        a->ext_n = cl;
    } else if (pos != n) {
        return WAK_E_AUTHDATA;
    }
    return WAK_OK;
}

typedef struct {
    const uint8_t* p;
    size_t n;
    size_t i;
} jp_t;

static void jws(jp_t* j)
{
    while (j->i < j->n && (j->p[j->i] == ' ' || j->p[j->i] == '\t' || j->p[j->i] == '\n' || j->p[j->i] == '\r'))
        j->i++;
}

static int hexv(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int hex4(jp_t* j, uint32_t* out)
{
    uint32_t v = 0;
    int k;
    if (j->n - j->i < 4)
        return -1;
    for (k = 0; k < 4; k++) {
        int d = hexv(j->p[j->i + (size_t)k]);
        if (d < 0)
            return -1;
        v = (v << 4) | (uint32_t)d;
    }
    j->i += 4;
    *out = v;
    return 0;
}

static size_t put_utf8(uint32_t cp, uint8_t* b)
{
    if (cp < 0x80) {
        b[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        b[0] = (uint8_t)(0xC0u | (cp >> 6));
        b[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        b[0] = (uint8_t)(0xE0u | (cp >> 12));
        b[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        b[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    b[0] = (uint8_t)(0xF0u | (cp >> 18));
    b[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    b[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    b[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 4;
}

static int jstr(jp_t* j, uint8_t* dst, size_t cap, size_t* len, int nonul)
{
    size_t l = 0, k, m;
    uint8_t tmp[4];
    j->i++;
    for (;;) {
        uint8_t c;
        uint32_t cp;
        if (j->i >= j->n)
            return -1;
        c = j->p[j->i++];
        if (c == '"')
            break;
        if (c < 0x20)
            return -1;
        if (c != '\\') {
            tmp[0] = c;
            m = 1;
        } else {
            if (j->i >= j->n)
                return -1;
            c = j->p[j->i++];
            switch (c) {
            case '"':
            case '\\':
            case '/':
                cp = c;
                break;
            case 'b':
                cp = 8;
                break;
            case 'f':
                cp = 12;
                break;
            case 'n':
                cp = 10;
                break;
            case 'r':
                cp = 13;
                break;
            case 't':
                cp = 9;
                break;
            case 'u':
                if (hex4(j, &cp))
                    return -1;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    uint32_t lo;
                    if (j->n - j->i < 2 || j->p[j->i] != '\\' || j->p[j->i + 1] != 'u')
                        return -1;
                    j->i += 2;
                    if (hex4(j, &lo) || lo < 0xDC00u || lo > 0xDFFFu)
                        return -1;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    return -1;
                }
                break;
            default:
                return -1;
            }
            if (cp == 0 && nonul)
                return -1;
            m = put_utf8(cp, tmp);
        }
        for (k = 0; k < m; k++) {
            if (dst && l < cap)
                dst[l] = tmp[k];
            l++;
        }
    }
    *len = l;
    return 0;
}

static int jnum(jp_t* j)
{
    size_t d;
    if (j->i < j->n && j->p[j->i] == '-')
        j->i++;
    if (j->i >= j->n)
        return -1;
    if (j->p[j->i] == '0') {
        j->i++;
    } else if (j->p[j->i] >= '1' && j->p[j->i] <= '9') {
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9')
            j->i++;
    } else {
        return -1;
    }
    if (j->i < j->n && j->p[j->i] == '.') {
        j->i++;
        d = j->i;
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9')
            j->i++;
        if (j->i == d)
            return -1;
    }
    if (j->i < j->n && (j->p[j->i] == 'e' || j->p[j->i] == 'E')) {
        j->i++;
        if (j->i < j->n && (j->p[j->i] == '+' || j->p[j->i] == '-'))
            j->i++;
        d = j->i;
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9')
            j->i++;
        if (j->i == d)
            return -1;
    }
    return 0;
}

static int jlit(jp_t* j, const char* s)
{
    size_t l = strlen(s);
    if (j->n - j->i < l || memcmp(j->p + j->i, s, l) != 0)
        return -1;
    j->i += l;
    return 0;
}

static int jvalue(jp_t* j, int depth)
{
    size_t l;
    if (depth > WAK_JSON_MAX_DEPTH || j->i >= j->n)
        return -1;
    switch (j->p[j->i]) {
    case '{':
        j->i++;
        jws(j);
        if (j->i < j->n && j->p[j->i] == '}') {
            j->i++;
            return 0;
        }
        for (;;) {
            jws(j);
            if (j->i >= j->n || j->p[j->i] != '"' || jstr(j, NULL, 0, &l, 0))
                return -1;
            jws(j);
            if (j->i >= j->n || j->p[j->i] != ':')
                return -1;
            j->i++;
            jws(j);
            if (jvalue(j, depth + 1))
                return -1;
            jws(j);
            if (j->i >= j->n)
                return -1;
            if (j->p[j->i] == ',') {
                j->i++;
                continue;
            }
            if (j->p[j->i] == '}') {
                j->i++;
                return 0;
            }
            return -1;
        }
    case '[':
        j->i++;
        jws(j);
        if (j->i < j->n && j->p[j->i] == ']') {
            j->i++;
            return 0;
        }
        for (;;) {
            jws(j);
            if (jvalue(j, depth + 1))
                return -1;
            jws(j);
            if (j->i >= j->n)
                return -1;
            if (j->p[j->i] == ',') {
                j->i++;
                continue;
            }
            if (j->p[j->i] == ']') {
                j->i++;
                return 0;
            }
            return -1;
        }
    case '"':
        return jstr(j, NULL, 0, &l, 0);
    case 't':
        return jlit(j, "true");
    case 'f':
        return jlit(j, "false");
    case 'n':
        return jlit(j, "null");
    default:
        return jnum(j);
    }
}

void wak_client_free(wak_client_t* c)
{
    free(c->arena);
    memset(c, 0, sizeof *c);
}

int wak_client_parse(const uint8_t* p, size_t n, wak_client_t* c)
{
    static const char* const names[5] = { "type", "challenge", "origin", "topOrigin", "crossOrigin" };
    jp_t j;
    unsigned seen = 0;
    size_t used = 0, cap;
    memset(c, 0, sizeof *c);
    if (n > WAK_CLIENT_MAX)
        return WAK_E_LIMIT;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3;
        n -= 3;
    }
    if (n == 0 || !wak_utf8_valid(p, n))
        return WAK_E_CLIENT_JSON;
    cap = n + 16;
    c->arena = (char*)malloc(cap);
    if (!c->arena)
        return WAK_E_NOMEM;
    j.p = p;
    j.n = n;
    j.i = 0;
    jws(&j);
    if (j.i >= n || p[j.i] != '{')
        goto bad;
    j.i++;
    jws(&j);
    if (j.i < n && p[j.i] == '}')
        goto bad;
    for (;;) {
        char kb[16];
        size_t kl, id, l;
        int hit = -1;
        jws(&j);
        if (j.i >= n || p[j.i] != '"' || jstr(&j, (uint8_t*)kb, sizeof kb, &kl, 0))
            goto bad;
        if (kl < sizeof kb) {
            for (id = 0; id < 5; id++) {
                if (strlen(names[id]) == kl && memcmp(kb, names[id], kl) == 0)
                    hit = (int)id;
            }
        }
        jws(&j);
        if (j.i >= n || p[j.i] != ':')
            goto bad;
        j.i++;
        jws(&j);
        if (hit < 0) {
            if (jvalue(&j, 1))
                goto bad;
        } else {
            if (seen & (1u << hit))
                goto bad;
            seen |= 1u << hit;
            if (hit == 4) {
                if (j.i >= n)
                    goto bad;
                if (p[j.i] == 't') {
                    if (jlit(&j, "true"))
                        goto bad;
                    c->cross = 1;
                } else if (jlit(&j, "false")) {
                    goto bad;
                }
                c->has_cross = 1;
            } else {
                char* dst = c->arena + used;
                if (j.i >= n || p[j.i] != '"' || jstr(&j, (uint8_t*)dst, cap - used - 1, &l, 1) || l > cap - used - 1)
                    goto bad;
                dst[l] = 0;
                used += l + 1;
                if (hit == 0)
                    c->type = dst;
                else if (hit == 1)
                    c->challenge = dst;
                else if (hit == 2)
                    c->origin = dst;
                else
                    c->top_origin = dst;
            }
        }
        jws(&j);
        if (j.i >= n)
            goto bad;
        if (p[j.i] == ',') {
            j.i++;
            continue;
        }
        if (p[j.i] == '}') {
            j.i++;
            break;
        }
        goto bad;
    }
    jws(&j);
    if (j.i != n || !c->type || !c->challenge || !c->origin)
        goto bad;
    return WAK_OK;
bad:
    wak_client_free(c);
    return WAK_E_CLIENT_JSON;
}

size_t wak_b64url_encode(const uint8_t* p, size_t n, char* out)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t i = 0, o = 0;
    while (n - i >= 3) {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | (uint32_t)p[i + 2];
        out[o++] = T[(v >> 18) & 63u];
        out[o++] = T[(v >> 12) & 63u];
        out[o++] = T[(v >> 6) & 63u];
        out[o++] = T[v & 63u];
        i += 3;
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)p[i] << 16;
        out[o++] = T[(v >> 18) & 63u];
        out[o++] = T[(v >> 12) & 63u];
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8);
        out[o++] = T[(v >> 18) & 63u];
        out[o++] = T[(v >> 12) & 63u];
        out[o++] = T[(v >> 6) & 63u];
    }
    out[o] = 0;
    return o;
}

static int host_valid(const char* h, size_t n)
{
    size_t i = 0, ls, last_start = 0;
    int all_digit_last = 1;
    if (n == 0 || n > 253)
        return 0;
    while (i < n) {
        ls = i;
        while (i < n && h[i] != '.') {
            char c = h[i];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
                return 0;
            i++;
        }
        if (i == ls || i - ls > 63 || h[ls] == '-' || h[i - 1] == '-')
            return 0;
        last_start = ls;
        if (i < n)
            i++;
        else
            break;
        if (i == n)
            return 0;
    }
    for (i = last_start; i < n; i++) {
        if (h[i] < '0' || h[i] > '9')
            all_digit_last = 0;
    }
    return !all_digit_last;
}

int wak_rpid_valid(const char* rp, size_t n)
{
    return host_valid(rp, n);
}

static int split_origin(const char* o, size_t n, int* https, const char** host, size_t* hn, unsigned long* port)
{
    size_t off, i, colon = 0;
    int has_colon = 0;
    if (n > 8 && memcmp(o, "https://", 8) == 0) {
        *https = 1;
        off = 8;
    } else if (n > 7 && memcmp(o, "http://", 7) == 0) {
        *https = 0;
        off = 7;
    } else {
        return 0;
    }
    for (i = off; i < n; i++) {
        if (o[i] == ':') {
            has_colon = 1;
            colon = i;
            break;
        }
    }
    *host = o + off;
    *port = 0;
    if (!has_colon) {
        *hn = n - off;
        return 1;
    }
    *hn = colon - off;
    if (n - colon - 1 == 0 || n - colon - 1 > 5 || o[colon + 1] == '0')
        return 0;
    for (i = colon + 1; i < n; i++) {
        if (o[i] < '0' || o[i] > '9')
            return 0;
        *port = *port * 10 + (unsigned long)(o[i] - '0');
    }
    return *port >= 1 && *port <= 65535;
}

int wak_origin_valid(const char* origin, size_t n)
{
    int https;
    const char* h;
    size_t hn, i;
    unsigned long port;
    if (n == 0 || n > 255)
        return 0;
    if (n > 21 && memcmp(origin, "android:apk-key-hash:", 21) == 0) {
        for (i = 21; i < n; i++) {
            char c = origin[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
                return 0;
        }
        return n - 21 <= 128;
    }
    if (!split_origin(origin, n, &https, &h, &hn, &port) || !host_valid(h, hn))
        return 0;
    if ((https && port == 443) || (!https && port == 80))
        return 0;
    if (!https) {
        static const char L[] = "localhost";
        if (!(hn == 9 && memcmp(h, L, 9) == 0) && !(hn > 10 && memcmp(h + hn - 10, ".localhost", 10) == 0))
            return 0;
    }
    return 1;
}

int wak_origin_in_rp(const char* origin, const char* rp)
{
    int https;
    const char* h;
    size_t hn, rn = strlen(rp);
    unsigned long port;
    if (strncmp(origin, "android:", 8) == 0)
        return 1;
    if (!split_origin(origin, strlen(origin), &https, &h, &hn, &port))
        return 0;
    if (hn == rn && memcmp(h, rp, rn) == 0)
        return 1;
    return hn > rn + 1 && h[hn - rn - 1] == '.' && memcmp(h + hn - rn, rp, rn) == 0;
}
