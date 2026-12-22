#include "email-internal.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define AUTH_MAX_BYTES 65536
#define AUTH_MAX_RESULTS 256
#define AUTH_MAX_PROPS 64

void auth_res_free(AuthRes* a)
{
    size_t i, j;
    free(a->authserv);
    for (i = 0; i < a->nres; i++) {
        AResult* r = &a->res[i];
        free(r->method);
        free(r->result);
        free(r->reason);
        for (j = 0; j < r->nprops; j++) {
            free(r->props[j].k);
            free(r->props[j].v);
        }
        free(r->props);
    }
    free(a->res);
    memset(a, 0, sizeof *a);
}

static int ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char* dupn(const uint8_t* p, size_t n, int lower)
{
    char* d = malloc(n + 1);
    size_t i;
    if (!d)
        return NULL;
    for (i = 0; i < n; i++)
        d[i] = (char)(lower && p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
    d[n] = 0;
    return d;
}

// Comments out (outside quotes); a quote that never closes is an error.
static int strip_comments(const uint8_t* s, size_t n, EBuf* out)
{
    size_t i;
    int depth = 0, inq = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (inq) {
            if (c == '\\' && i + 1 < n) {
                if (eb_putc(out, c) || eb_putc(out, s[i + 1]))
                    return -1;
                i++;
                continue;
            }
            if (c == '"')
                inq = 0;
        } else if (depth) {
            if (c == '\\' && i + 1 < n)
                i++;
            else if (c == '(')
                depth++;
            else if (c == ')')
                depth--;
            continue;
        } else if (c == '(') {
            depth = 1;
            if (eb_putc(out, ' '))
                return -1;
            continue;
        } else if (c == '"')
            inq = 1;
        if (eb_putc(out, c))
            return -1;
    }
    return depth || inq ? 1 : 0;
}

// One token at s[*i]: a quoted string (unescaped) or a run up to whitespace, ';' or the stop character.
static int take_token(const uint8_t* s, size_t n, size_t* i, uint8_t stop, EBuf* out)
{
    if (*i < n && s[*i] == '"') {
        (*i)++;
        while (*i < n && s[*i] != '"') {
            if (s[*i] == '\\' && *i + 1 < n)
                (*i)++;
            if (eb_putc(out, s[*i]))
                return -1;
            (*i)++;
        }
        if (*i < n)
            (*i)++;
        return 0;
    }
    while (*i < n && !ws(s[*i]) && s[*i] != stop) {
        if (eb_putc(out, s[*i]))
            return -1;
        (*i)++;
    }
    return 0;
}

static int add_result(AuthRes* a, AResult* r)
{
    if (a->nres >= AUTH_MAX_RESULTS || ec_grow((void**)&a->res, a->nres, sizeof *a->res))
        return -1;
    a->res[a->nres++] = *r;
    return 0;
}

static int parse_segment(const uint8_t* s, size_t n, AuthRes* a, EmailErr* err)
{
    size_t i = 0;
    EBuf m, res, tok;
    AResult r;
    int rc = -1;
    memset(&r, 0, sizeof r);
    eb_init(&m, 256);
    eb_init(&res, 256);
    eb_init(&tok, 4096);
    while (i < n && ws(s[i]))
        i++;
    while (n > i && ws(s[n - 1]))
        n--;
    if (i >= n || (n - i == 4 && strncasecmp((const char*)s + i, "none", 4) == 0)) {
        rc = 0;
        goto out;
    }
    while (i < n && s[i] != '=' && !ws(s[i]))
        i++;
    {
        size_t st = 0;
        while (st < n && ws(s[st]))
            st++;
        if (i >= n || s[i] != '=') {
            ee_set(err, ER_SYNTAX, st, "a result needs method=result");
            goto out;
        }
        {
            size_t slash = st;
            while (slash < i && s[slash] != '/')
                slash++;
            r.method = dupn(s + st, slash - st, 1);
        }
    }
    i++;
    if (take_token(s, n, &i, 0, &res))
        goto out;
    r.result = dupn(res.p ? res.p : (const uint8_t*)"", res.n, 1);
    if (!r.method || !r.result || !*r.method || !*r.result) {
        ee_set(err, ER_SYNTAX, 0, "an empty method or result");
        goto out;
    }
    while (i < n) {
        size_t ks;
        char* key;
        while (i < n && ws(s[i]))
            i++;
        if (i >= n)
            break;
        ks = i;
        while (i < n && s[i] != '=' && !ws(s[i]))
            i++;
        if (i >= n || s[i] != '=') {
            ee_set(err, ER_SYNTAX, ks, "a property needs name=value");
            goto out;
        }
        key = dupn(s + ks, i - ks, 1);
        i++;
        tok.n = 0;
        if (!key || take_token(s, n, &i, 0, &tok)) {
            free(key);
            goto out;
        }
        if (strcmp(key, "reason") == 0) {
            free(r.reason);
            r.reason = dupn(tok.p ? tok.p : (const uint8_t*)"", tok.n, 0);
            free(key);
            if (!r.reason)
                goto out;
        } else {
            APair* np;
            if (r.nprops >= AUTH_MAX_PROPS) {
                free(key);
                ee_set(err, ER_LIMIT, ks, "too many properties in one result");
                goto out;
            }
            if (ec_grow((void**)&r.props, r.nprops, sizeof *r.props)) {
                free(key);
                goto out;
            }
            np = r.props;
            np[r.nprops].k = key;
            np[r.nprops].v = dupn(tok.p ? tok.p : (const uint8_t*)"", tok.n, 0);
            if (!np[r.nprops].v) {
                free(key);
                goto out;
            }
            r.nprops++;
        }
    }
    if (add_result(a, &r)) {
        ee_set(err, ER_LIMIT, 0, "too many results");
        goto out;
    }
    memset(&r, 0, sizeof r);
    rc = 0;
out:
    {
        size_t j;
        free(r.method);
        free(r.result);
        free(r.reason);
        for (j = 0; j < r.nprops; j++) {
            free(r.props[j].k);
            free(r.props[j].v);
        }
        free(r.props);
    }
    eb_free(&m);
    eb_free(&res);
    eb_free(&tok);
    return rc;
}

int parse_auth_results(const uint8_t* s, size_t n, AuthRes* out, EmailErr* err)
{
    EBuf clean;
    size_t i = 0, st = 0;
    int inq = 0, rc = -1, first = 1, sc;
    memset(out, 0, sizeof *out);
    if (n > AUTH_MAX_BYTES) {
        ee_set(err, ER_LIMIT, 0, "the header is larger than 64 KiB");
        return -1;
    }
    eb_init(&clean, AUTH_MAX_BYTES + 16);
    sc = strip_comments(s, n, &clean);
    if (sc) {
        eb_free(&clean);
        ee_set(err, ER_SYNTAX, 0, sc > 0 ? "an unterminated comment or quoted string" : "out of memory");
        return -1;
    }
    for (i = 0; i <= clean.n; i++) {
        uint8_t c = i < clean.n ? clean.p[i] : ';';
        if (i < clean.n && c == '"') {
            inq = !inq;
            continue;
        }
        if (i < clean.n && inq && c == '\\') {
            i++;
            continue;
        }
        if (!inq && c == ';') {
            const uint8_t* seg = clean.p ? clean.p + st : (const uint8_t*)"";
            size_t sn = i - st;
            if (first) {
                size_t a = 0, b = sn, vs;
                EBuf id;
                while (a < b && ws(seg[a]))
                    a++;
                while (b > a && ws(seg[b - 1]))
                    b--;
                eb_init(&id, 1024);
                vs = a;
                if (take_token(seg, b, &vs, 0, &id) || id.n == 0) {
                    eb_free(&id);
                    ee_set(err, ER_SYNTAX, 0, "the authserv-id is missing");
                    goto out;
                }
                out->authserv = dupn(id.p, id.n, 0);
                eb_free(&id);
                while (vs < b && ws(seg[vs]))
                    vs++;
                if (vs < b) {
                    int v = 0, d = 0;
                    while (vs < b && seg[vs] >= '0' && seg[vs] <= '9' && d < 4) {
                        v = v * 10 + (seg[vs] - '0');
                        vs++;
                        d++;
                    }
                    while (vs < b && ws(seg[vs]))
                        vs++;
                    if (!d || vs != b) {
                        ee_set(err, ER_SYNTAX, vs, "an invalid version after the authserv-id");
                        goto out;
                    }
                    out->version = v;
                }
                if (!out->authserv)
                    goto out;
                first = 0;
            } else if (parse_segment(seg, sn, out, err))
                goto out;
            st = i + 1;
        }
    }
    rc = 0;
out:
    eb_free(&clean);
    if (rc)
        auth_res_free(out);
    return rc;
}
