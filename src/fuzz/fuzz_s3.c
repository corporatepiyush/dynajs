#include "core/dyn-s3k.h"
#include "core/dyn-simdk.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_s3: oracle failed at line %d\n", line);
    abort();
}

#define FZ(c)                \
    do {                     \
        if (!(c))            \
            fz_die(__LINE__); \
    } while (0)

typedef struct {
    const uint8_t* p;
    size_t n;
} in_t;

static size_t app(char* buf, size_t cap, size_t n, const char* fmt, ...) __attribute__((format(printf, 4, 5)));

static size_t app(char* buf, size_t cap, size_t n, const char* fmt, ...)
{
    va_list ap;
    int w;
    if (n >= cap)
        return cap - 1;
    va_start(ap, fmt);
    w = vsnprintf(buf + n, cap - n, fmt, ap);
    va_end(ap);
    if (w < 0)
        return n;
    return n + (size_t)w < cap ? n + (size_t)w : cap - 1;
}

static unsigned u8(in_t* in)
{
    if (!in->n)
        return 0;
    in->n--;
    return *in->p++;
}

static size_t pick(in_t* in, const char* alphabet, size_t an, char* out, size_t cap)
{
    size_t n = u8(in) % cap, i;
    for (i = 0; i < n; i++)
        out[i] = alphabet[u8(in) % an];
    out[n] = 0;
    return n;
}

static int unreserved(unsigned c)
{
    return (c | 32) - 'a' < 26 || c - '0' < 10 || c == '-' || c == '.' || c == '_' || c == '~';
}

static void t_uri(in_t* in)
{
    int slash = u8(in) & 1, plus = u8(in) & 1;
    dyn_sb_t e, d;
    size_t i, at = 0, k = 0;
    char* ref;
    dyn_sb_init(&e);
    dyn_sb_init(&d);
    s3k_uri_encode(&e, (const char*)in->p, in->n, slash);
    for (i = 0; i < in->n; i++) {
        unsigned c = in->p[i];
        if (unreserved(c) || (slash && c == '/')) {
            FZ(at < e.n && (unsigned char)e.p[at] == c);
            at++;
        } else {
            char hex[4];
            snprintf(hex, sizeof hex, "%%%02X", c);
            FZ(at + 3 <= e.n && !memcmp(e.p + at, hex, 3));
            at += 3;
        }
    }
    FZ(at == e.n);
    s3k_uri_decode(&d, e.p, e.n, 0);
    FZ(d.n == in->n && (!in->n || !memcmp(d.p, in->p, in->n)));
    d.n = 0;
    s3k_uri_decode(&d, (const char*)in->p, in->n, plus);
    ref = (char*)malloc(in->n + 1);
    FZ(ref);
    for (i = 0; i < in->n; i++) {
        unsigned c = in->p[i];
        unsigned v;
        char two[3] = { 0, 0, 0 };
        if (c == '%' && i + 2 < in->n && strchr("0123456789abcdefABCDEF", in->p[i + 1]) && in->p[i + 1]
            && strchr("0123456789abcdefABCDEF", in->p[i + 2]) && in->p[i + 2]) {
            two[0] = (char)in->p[i + 1];
            two[1] = (char)in->p[i + 2];
            v = (unsigned)strtoul(two, NULL, 16);
            ref[k++] = (char)v;
            i += 2;
        } else {
            ref[k++] = plus && c == '+' ? ' ' : (char)c;
        }
    }
    FZ(d.n == k && (!k || !memcmp(d.p, ref, k)));
    free(ref);
    dyn_sb_free(&e);
    dyn_sb_free(&d);
}

typedef struct {
    char n[24], v[40];
    int order;
} kv_t;

static int by_name(const void* a, const void* b)
{
    const kv_t *x = (const kv_t*)a, *y = (const kv_t*)b;
    int r = strcmp(x->n, y->n);
    return r ? r : x->order - y->order;
}

static int by_pair(const void* a, const void* b)
{
    const kv_t *x = (const kv_t*)a, *y = (const kv_t*)b;
    int r = strcmp(x->n, y->n);
    return r ? r : strcmp(x->v, y->v);
}

static void hmac(const uint8_t* k, size_t kn, const char* m, uint8_t out[32])
{
    dyn_hmac(dyn_hash_algo_by_id(DYN_HASH_SHA256), k, kn, (const uint8_t*)m, strlen(m), out);
}

static void hexs(const uint8_t* d, char out[65])
{
    int i;
    for (i = 0; i < 32; i++)
        snprintf(out + 2 * i, 3, "%02x", d[i]);
}

static void t_sign(in_t* in)
{
    static const char na[] = "abcXYZ-019", va[] = "ab C\t\"=;,:/%+.", qa[] = "abAB-_.~%0123", pa[] = "ab/%._-~019";
    static const s3k_cred_t cred = { "AK", "secret/+key", "us-east-1", "s3" };
    kv_t h[9], q[9];
    char path[80], payload[65], headers[1200], query[800], canon[4000], names[600], cq[900], sts[400], sig[65], hash[65];
    const char* when = "20240229T235959Z";
    int nh = (int)(u8(in) % 8), nq = (int)(u8(in) % 8), i;
    size_t hn = 0, qn = 0, cn = 0, mn = 0, xn = 0;
    uint8_t key[32], d[32];
    s3k_req_t r;
    dyn_sb_t auth;
    path[0] = '/';
    pick(in, pa, sizeof pa - 1, path + 1, sizeof path - 2);
    memset(payload, 'a' + (int)(u8(in) % 6), 64);
    payload[64] = 0;
    headers[0] = query[0] = names[0] = cq[0] = 0;
    for (i = 0; i < nh; i++) {
        size_t j, w = 0;
        char raw[40];
        h[i].n[0] = 'x';
        pick(in, na, sizeof na - 1, h[i].n + 1, 8);
        pick(in, va, sizeof va - 1, raw, 24);
        hn = app(headers, sizeof headers, hn, "%s:%s%s", h[i].n, raw, u8(in) & 1 ? "\r\n" : "\n");
        for (j = 0; h[i].n[j]; j++)
            if (h[i].n[j] >= 'A' && h[i].n[j] <= 'Z')
                h[i].n[j] = (char)(h[i].n[j] + 32);
        for (j = 0; raw[j]; j++) {
            if (raw[j] != ' ' && raw[j] != '\t') {
                if (j && (raw[j - 1] == ' ' || raw[j - 1] == '\t') && w)
                    h[i].v[w++] = ' ';
                h[i].v[w++] = raw[j];
            }
        }
        h[i].v[w] = 0;
        h[i].order = i + 1;
    }
    memcpy(h[nh].n, "host", 5);
    memcpy(h[nh].v, "h.example:9000", 15);
    h[nh].order = 0;
    nh++;
    for (i = 0; i < nq; i++) {
        pick(in, qa, sizeof qa - 1, q[i].n, 5);
        if (!q[i].n[0])
            memcpy(q[i].n, "k", 2);
        pick(in, qa, sizeof qa - 1, q[i].v, 6);
        if (q[i].v[0])
            qn = app(query, sizeof query, qn, "%s%s=%s", i ? "&" : "", q[i].n, q[i].v);
        else
            qn = app(query, sizeof query, qn, "%s%s%s", i ? "&" : "", q[i].n, u8(in) & 1 ? "=" : "");
        q[i].order = i;
    }
    qsort(h, (size_t)nh, sizeof *h, by_name);
    qsort(q, (size_t)nq, sizeof *q, by_pair);
    for (i = 0; i < nh; i++) {
        int dup = i && !strcmp(h[i].n, h[i - 1].n);
        if (dup) {
            cn--;
            cn = app(canon, sizeof canon, cn, ",%s\n", h[i].v);
        } else {
            cn = app(canon, sizeof canon, cn, "%s:%s\n", h[i].n, h[i].v);
            mn = app(names, sizeof names, mn, "%s%s", mn ? ";" : "", h[i].n);
        }
    }
    for (i = 0; i < nq; i++)
        xn = app(cq, sizeof cq, xn, "%s%s=%s", i ? "&" : "", q[i].n, q[i].v);
    {
        static char cr[8000];
        snprintf(cr, sizeof cr, "PUT\n%s\n%s\n%s\n%s\n%s", path, cq, canon, names, payload);
        s3k_sha256_hex(cr, strlen(cr), hash);
        snprintf(sts, sizeof sts, "AWS4-HMAC-SHA256\n%s\n20240229/us-east-1/s3/aws4_request\n%s", when, hash);
    }
    hmac((const uint8_t*)"AWS4secret/+key", 15, "20240229", key);
    hmac(key, 32, "us-east-1", d);
    hmac(d, 32, "s3", key);
    hmac(key, 32, "aws4_request", d);
    hmac(d, 32, sts, key);
    hexs(key, sig);
    r.method = "PUT";
    r.path = path;
    r.query = query;
    r.host = "h.example:9000";
    r.headers = headers;
    r.headers_len = hn;
    r.payload_hash = payload;
    dyn_sb_init(&auth);
    FZ(s3k_sign(&cred, &r, when, &auth, NULL) == 0);
    FZ(auth.n > 64 && !memcmp(auth.p + auth.n - 64, sig, 64));
    dyn_sb_free(&auth);
}

typedef struct node {
    int name, nkids, parent;
    char text[24];
    size_t tn;
} mnode_t;

static const char* const xnames[] = { "A", "Key", "Part", "Error", "n-1.x" };

static void gen(in_t* in, mnode_t* v, int* n, int parent, int depth, dyn_sb_t* b)
{
    static const char ta[] = "ab &<>\"'\r\n\t]]>%+/;#";
    int at = (*n)++, kids = depth < 3 && *n < 40 && (u8(in) & 1) ? 1 + (int)(u8(in) % 3) : 0, i;
    v[at].name = (int)(u8(in) % 5);
    v[at].parent = parent;
    v[at].nkids = 0;
    v[at].tn = 0;
    if (!kids) {
        v[at].tn = pick(in, ta, sizeof ta - 1, v[at].text, sizeof v[at].text - 1);
        if (u8(in) % 4 == 0 && !memchr(v[at].text, ']', v[at].tn) && !memchr(v[at].text, '\r', v[at].tn)) {
            dyn_sb_putc(b, '<');
            dyn_sb_puts(b, xnames[v[at].name]);
            dyn_sb_puts(b, "><![CDATA[");
            dyn_sb_put(b, v[at].text, v[at].tn);
            dyn_sb_puts(b, "]]></");
            dyn_sb_puts(b, xnames[v[at].name]);
            dyn_sb_putc(b, '>');
        } else {
            s3k_xml_elem(b, xnames[v[at].name], v[at].text, v[at].tn);
        }
        return;
    }
    dyn_sb_putc(b, '<');
    dyn_sb_puts(b, xnames[v[at].name]);
    dyn_sb_putc(b, '>');
    for (i = 0; i < kids && *n < 48; i++) {
        v[at].nkids++;
        if (u8(in) % 5 == 0)
            dyn_sb_puts(b, "\n <!-- c -->");
        gen(in, v, n, at, depth + 1, b);
    }
    dyn_sb_puts(b, "</");
    dyn_sb_puts(b, xnames[v[at].name]);
    dyn_sb_putc(b, '>');
}

static void walk(const s3k_doc_t* d)
{
    uint32_t i;
    for (i = 0; i < d->n; i++) {
        size_t n = 0;
        const char* t = s3k_text(d, (int32_t)i, &n);
        FZ(!t[n]);
        FZ(d->v[i].child < 0 || (d->v[i].child > (int32_t)i && d->v[i].child < (int32_t)d->n));
        FZ(d->v[i].next < 0 || (d->v[i].next > (int32_t)i && d->v[i].next < (int32_t)d->n));
    }
}

static void t_xml(in_t* in)
{
    s3k_doc_t d;
    if (u8(in) & 1) {
        mnode_t v[64];
        int n = 0, i;
        uint32_t k;
        dyn_sb_t b;
        dyn_sb_init(&b);
        gen(in, v, &n, -1, 0, &b);
        FZ(!b.oom && s3k_xml_parse(&d, b.p, b.n, 1000) == S3K_XML_OK);
        FZ(d.n == (uint32_t)n);
        for (i = 0; i < n; i++) {
            size_t tn = 0;
            const char* t = s3k_text(&d, i, &tn);
            int kids = 0;
            int32_t c;
            FZ(s3k_name_is(&d, i, xnames[v[i].name]) && d.v[i].parent == v[i].parent);
            for (c = d.v[i].child; c >= 0; c = d.v[c].next)
                kids++;
            FZ(kids == v[i].nkids);
            if (!v[i].nkids)
                FZ(tn == v[i].tn && !memcmp(t, v[i].text, tn));
        }
        walk(&d);
        s3k_doc_free(&d);
        for (k = 1; k < (uint32_t)n; k++)
            if (v[k].parent == 0)
                break;
        if (n > 1) {
            FZ(s3k_xml_parse(&d, b.p, b.n, (uint32_t)n - 1) != S3K_XML_OK);
            FZ(s3k_xml_parse(&d, b.p, b.n - 1, 1000) == S3K_XML_BAD);
        }
        dyn_sb_free(&b);
        return;
    }
    {
        char* copy = (char*)malloc(in->n ? in->n : 1);
        if (!copy)
            return;
        if (in->n)
            memcpy(copy, in->p, in->n);
        if (s3k_xml_parse(&d, copy, in->n, 200) == S3K_XML_OK) {
            FZ(d.n >= 1 && d.n <= 200);
            walk(&d);
            s3k_doc_free(&d);
        }
        free(copy);
    }
}

static void t_ini(in_t* in)
{
    static const char* const profiles[] = { "default", "work", "x y" };
    static const char* const keys[] = { "aws_access_key_id", "k", "Region" };
    char ini[3000], want[64] = "";
    const char* v = NULL;
    size_t vn = 0, n = 0, wn = 0;
    int config = u8(in) & 1, prof = (int)(u8(in) % 3), key = (int)(u8(in) % 3), cur = -1, cur_cfg = 0, found = 0;
    unsigned lines = u8(in) % 24, i;
    for (i = 0; i < lines; i++) {
        unsigned kind = u8(in) % 6;
        const char* eol = u8(in) & 1 ? "\r\n" : "\n";
        if (kind == 0) {
            int p = (int)(u8(in) % 3), pref = u8(in) & 1;
            cur = p;
            cur_cfg = pref;
            n = app(ini, sizeof ini, n, "[%s%s]%s", pref ? "profile " : "", profiles[p], eol);
        } else if (kind == 1) {
            n = app(ini, sizeof ini, n, "%s k=zz%s", u8(in) & 1 ? "#" : ";", eol);
        } else {
            int k = (int)(u8(in) % 3), indent = kind == 2, spaced = u8(in) & 1;
            char val[12];
            size_t l = pick(in, "ab#;=/+", 7, val, sizeof val - 1);
            n = app(ini, sizeof ini, n, "%s%s%s%s%s%s", indent ? "  " : "", keys[k], spaced ? " = " : "=",
                val, u8(in) & 1 ? " # note" : "", eol);
            if (spaced && l && (val[0] == '#' || val[0] == ';'))
                l = val[0] = 0;
            if (!indent && k == key && cur == prof && cur >= 0) {
                int matches = config ? (prof == 0 ? 1 : cur_cfg) : !cur_cfg;
                if (matches) {
                    found = 1;
                    memcpy(want, val, l + 1);
                    wn = l;
                }
            }
        }
    }
    {
        int got = s3k_ini_get(ini, n, profiles[prof], config, keys[key], &v, &vn);
        if (got != found)
            fprintf(stderr, "ini mismatch got=%d want=%d config=%d profile=%s key=%s\n%.*s\n", got, found, config, profiles[prof], keys[key], (int)n, ini);
        FZ(got == found);
        if (got && !(vn == wn && !memcmp(v, want, wn)))
            fprintf(stderr, "ini value got [%.*s] want [%.*s]\n%.*s\n", (int)vn, v, (int)wn, want, (int)n, ini);
        if (got)
            FZ(vn == wn && !memcmp(v, want, wn));
    }
}

static void t_json(in_t* in)
{
    static const char* const keys[] = { "a", "Token", "x y" };
    char j[3000], want[200];
    size_t n = 0, wn = 0;
    int key = (int)(u8(in) % 3), found = 0;
    unsigned members = u8(in) % 8, i;
    dyn_sb_t out;
    if (u8(in) % 3 == 0) {
        dyn_sb_init(&out);
        (void)s3k_json_get((const char*)in->p, in->n, "a", &out);
        FZ(out.n <= in->n * 2);
        dyn_sb_free(&out);
        return;
    }
    j[n++] = '{';
    for (i = 0; i < members; i++) {
        int k = (int)(u8(in) % 3), isstr = u8(in) % 4 != 0;
        n = app(j, sizeof j, n, "%s\"%s\" :%s", i ? "," : "", keys[k], u8(in) & 1 ? " " : "\n");
        if (!isstr) {
            n = app(j, sizeof j, n, "%s", u8(in) & 1 ? "true" : "-12.5e3");
            continue;
        }
        j[n++] = '"';
        {
            unsigned len = u8(in) % 12, c;
            int take = k == key && !found;
            for (c = 0; c < len; c++) {
                static const char* const enc[] = { "a", " ", "\\\"", "\\\\", "\\/", "\\n", "\\u00e9", "\\ud83d\\ude80", "}", "," };
                static const char* const dec[] = { "a", " ", "\"", "\\", "/", "\n", "\xc3\xa9", "\xf0\x9f\x9a\x80", "}", "," };
                unsigned s = u8(in) % 10;
                n = app(j, sizeof j, n, "%s", enc[s]);
                if (take) {
                    memcpy(want + wn, dec[s], strlen(dec[s]));
                    wn += strlen(dec[s]);
                }
            }
            if (take)
                found = 1;
        }
        j[n++] = '"';
    }
    j[n++] = '}';
    dyn_sb_init(&out);
    FZ(s3k_json_get(j, n, keys[key], &out) == found);
    FZ(out.n == wn && (!wn || !memcmp(out.p, want, wn)));
    dyn_sb_free(&out);
    dyn_sb_init(&out);
    FZ(s3k_json_get(j, n - 1, keys[key], &out) == -1);
    dyn_sb_free(&out);
}

static int leap(int y)
{
    return !(y % 4) && (y % 100 || !(y % 400));
}

static void t_time(in_t* in)
{
    static const int ml[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int y = 1970 + (int)(u8(in) % 200), mo = (int)(u8(in) % 14), d = (int)(u8(in) % 33), h = (int)(u8(in) % 25),
        mi = (int)(u8(in) % 61), se = (int)(u8(in) % 60), oh = (int)(u8(in) % 25), om = (int)(u8(in) % 61), i;
    unsigned zone = u8(in) % 3;
    int ok = mo >= 1 && mo <= 12 && d >= 1 && h < 24 && mi < 60 && (!zone || (oh < 24 && om < 60));
    int64_t days = 0, want;
    char s[64];
    if (ok)
        ok = d <= ml[mo - 1] + (mo == 2 && leap(y));
    if (zone)
        snprintf(s, sizeof s, "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d", y, mo, d, h, mi, se, zone == 1 ? '+' : '-', oh, om);
    else
        snprintf(s, sizeof s, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, h, mi, se);
    if (!ok) {
        FZ(s3k_iso8601(s, strlen(s)) == INT64_MIN);
    } else {
        for (i = 1970; i < y; i++)
            days += 365 + leap(i);
        for (i = 1; i < mo; i++)
            days += ml[i - 1] + (i == 2 && leap(y));
        want = (days + d - 1) * 86400 + h * 3600 + mi * 60 + se;
        if (zone)
            want -= (zone == 1 ? 1 : -1) * (oh * 3600 + om * 60);
        FZ(s3k_iso8601(s, strlen(s)) == want);
        FZ(s3k_iso8601(s, strlen(s) - 1) == INT64_MIN);
    }
    {
        char* copy = (char*)malloc(in->n ? in->n : 1);
        if (!copy)
            return;
        if (in->n)
            memcpy(copy, in->p, in->n);
        (void)s3k_iso8601(copy, in->n);
        free(copy);
    }
}

static void t_frame(in_t* in)
{
    uint64_t chunk = 1 + u8(in) + 256u * (u8(in) % 3), decoded = u8(in) + 256u * u8(in), left = decoded, total = 0;
    int is_signed = u8(in) & 1;
    size_t tn = u8(in) % 30, tv = tn ? u8(in) % 50 : 0;
    char head[100], sig[65];
    memset(sig, 'f', 64);
    sig[64] = 0;
    for (;;) {
        uint64_t k = left < chunk ? left : chunk;
        total += s3k_chunk_head(head, k, is_signed ? sig : NULL);
        if (!k)
            break;
        total += k + 2;
        left -= k;
    }
    if (tn)
        total += tn + 1 + tv + 2 + (is_signed ? 24 + 64 + 2 : 0);
    FZ(total + 2 == s3k_chunked_length(decoded, chunk, is_signed, tn, tv));
}

static uint64_t bit_crc(const uint8_t* p, size_t n, uint64_t poly, uint64_t mask)
{
    uint64_t c = mask;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = c & 1 ? (c >> 1) ^ poly : c >> 1;
    }
    return c ^ mask;
}

static void t_sum(in_t* in)
{
    int algo = S3K_SUM_CRC32 + (int)(u8(in) % 3);
    size_t step = 1 + u8(in), at = 0, i, len;
    uint8_t d[S3K_SUM_MAX];
    uint64_t v = 0, want;
    s3k_sum_t s;
    s3k_sum_init(&s, algo);
    while (at < in->n) {
        size_t k = in->n - at < step ? in->n - at : step;
        s3k_sum_update(&s, in->p + at, k);
        at += k;
        step = step * 3 % 701 + 1;
    }
    len = s3k_sum_final(&s, d);
    for (i = 0; i < len; i++)
        v = v << 8 | d[i];
    want = algo == S3K_SUM_CRC32 ? bit_crc(in->p, in->n, 0xEDB88320u, 0xFFFFFFFFu)
        : algo == S3K_SUM_CRC32C ? bit_crc(in->p, in->n, 0x82F63B78u, 0xFFFFFFFFu)
                                 : bit_crc(in->p, in->n, 0x9A6C9329AC4BC9B5ull, ~0ull);
    FZ(v == want);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static void (*const target[])(in_t*) = { t_uri, t_sign, t_xml, t_ini, t_json, t_time, t_frame, t_sum };
    static int ready;
    in_t in = { data, size };
    if (!ready) {
        simd_init();
        ready = 1;
    }
    if (size)
        target[u8(&in) % 8](&in);
    return 0;
}
