#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../dyn-s3k.h"
#include "../dyn-codec.h"

static const char S3K_ALGO[] = "AWS4-HMAC-SHA256";
static const char S3K_EMPTY_SHA[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

static int s3k_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
        || c == '-' || c == '.' || c == '_' || c == '~';
}

void s3k_uri_encode(dyn_sb_t* out, const char* s, size_t n, int keep_slash)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i, run = 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (s3k_unreserved(c) || (c == '/' && keep_slash))
            continue;
        dyn_sb_put(out, s + run, i - run);
        {
            char e[3] = { '%', hex[c >> 4], hex[c & 15] };
            dyn_sb_put(out, e, 3);
        }
        run = i + 1;
    }
    dyn_sb_put(out, s + run, n - run);
}

static int s3k_hexval(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

void s3k_uri_decode(dyn_sb_t* out, const char* s, size_t n, int plus)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%' && i + 2 < n) {
            int h = s3k_hexval((unsigned char)s[i + 1]), l = s3k_hexval((unsigned char)s[i + 2]);
            if (h >= 0 && l >= 0) {
                dyn_sb_putc(out, (char)(h * 16 + l));
                i += 2;
                continue;
            }
        }
        dyn_sb_putc(out, plus && c == '+' ? ' ' : c);
    }
}

void s3k_amz_date(int64_t unix_s, char out[17])
{
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (!gmtime_r(&t, &tm) || strftime(out, 17, "%Y%m%dT%H%M%SZ", &tm) != 16)
        memcpy(out, "19700101T000000Z", 17);
}

static void s3k_hmac256(const uint8_t* key, size_t kn, const void* msg, size_t mn, uint8_t out[32])
{
    dyn_hmac(dyn_hash_algo_by_id(DYN_HASH_SHA256), key, kn, (const uint8_t*)msg, mn, out);
}

void s3k_sha256_hex(const void* p, size_t n, char out[S3K_HEX_LEN + 1])
{
    uint8_t d[32];
    dyn_sha256((const uint8_t*)p, n, d);
    dyn_codec_hex_encode(d, 32, out);
    out[S3K_HEX_LEN] = 0;
}

void s3k_signing_key(const char* secret, const char* date8, const char* region, const char* service, uint8_t out[32])
{
    uint8_t k[32], stack[256], *first = stack;
    size_t sn = strlen(secret);
    if (sn + 4 > sizeof stack) {
        first = (uint8_t*)malloc(sn + 4);
        if (!first) {
            memset(out, 0, 32);
            return;
        }
    }
    memcpy(first, "AWS4", 4);
    memcpy(first + 4, secret, sn);
    s3k_hmac256(first, sn + 4, date8, 8, k);
    s3k_hmac256(k, 32, region, strlen(region), k);
    s3k_hmac256(k, 32, service, strlen(service), k);
    s3k_hmac256(k, 32, "aws4_request", 12, out);
    memset(first, 0, sn + 4);
    memset(k, 0, sizeof k);
    if (first != stack)
        free(first);
}

typedef struct {
    uint32_t n, nl, v, vl;
} s3k_pair_t;

static int s3k_cmp(const char* a, size_t an, const char* b, size_t bn)
{
    size_t m = an < bn ? an : bn;
    int r = m ? memcmp(a, b, m) : 0;
    return r ? r : (an > bn) - (an < bn);
}

static void s3k_isort(s3k_pair_t* p, uint32_t n, const char* pool, int by_value)
{
    uint32_t i;
    for (i = 1; i < n; i++) {
        s3k_pair_t x = p[i];
        uint32_t j = i;
        while (j) {
            int r = s3k_cmp(pool + p[j - 1].n, p[j - 1].nl, pool + x.n, x.nl);
            if (!r && by_value)
                r = s3k_cmp(pool + p[j - 1].v, p[j - 1].vl, pool + x.v, x.vl);
            if (r <= 0)
                break;
            p[j] = p[j - 1];
            j--;
        }
        p[j] = x;
    }
}

static void s3k_header_add(dyn_sb_t* pool, s3k_pair_t* p, const char* n, size_t nl, const char* v, size_t vl)
{
    size_t i;
    int space = 0, any = 0;
    p->n = (uint32_t)pool->n;
    for (i = 0; i < nl; i++) {
        char c = n[i];
        dyn_sb_putc(pool, c >= 'A' && c <= 'Z' ? (char)(c + 32) : c);
    }
    p->nl = (uint32_t)(pool->n - p->n);
    p->v = (uint32_t)pool->n;
    for (i = 0; i < vl; i++) {
        char c = v[i];
        if (c == ' ' || c == '\t') {
            space = any;
            continue;
        }
        if (space)
            dyn_sb_putc(pool, ' ');
        space = 0;
        any = 1;
        dyn_sb_putc(pool, c);
    }
    p->vl = (uint32_t)(pool->n - p->v);
}

static int s3k_canon_headers(const s3k_req_t* r, dyn_sb_t* canon, dyn_sb_t* names)
{
    s3k_pair_t p[S3K_MAX_SIGNED_HEADERS];
    dyn_sb_t pool;
    uint32_t n = 0, i;
    size_t at = 0;
    int rc = -1;
    dyn_sb_init(&pool);
    s3k_header_add(&pool, &p[n++], "host", 4, r->host, strlen(r->host));
    while (at < r->headers_len) {
        const char* line = r->headers + at;
        const char* end = (const char*)memchr(line, '\n', r->headers_len - at);
        size_t ll = end ? (size_t)(end - line) : r->headers_len - at;
        const char* colon;
        at += ll + 1;
        if (ll && line[ll - 1] == '\r')
            ll--;
        if (!ll)
            continue;
        colon = (const char*)memchr(line, ':', ll);
        if (!colon || n == S3K_MAX_SIGNED_HEADERS)
            goto out;
        s3k_header_add(&pool, &p[n++], line, (size_t)(colon - line), colon + 1, ll - (size_t)(colon - line) - 1);
    }
    if (pool.oom)
        goto out;
    s3k_isort(p, n, pool.p, 0);
    for (i = 0; i < n; i++) {
        if (i && !s3k_cmp(pool.p + p[i - 1].n, p[i - 1].nl, pool.p + p[i].n, p[i].nl)) {
            canon->n--;
            dyn_sb_putc(canon, ',');
        } else {
            if (names->n)
                dyn_sb_putc(names, ';');
            dyn_sb_put(names, pool.p + p[i].n, p[i].nl);
            dyn_sb_put(canon, pool.p + p[i].n, p[i].nl);
            dyn_sb_putc(canon, ':');
        }
        dyn_sb_put(canon, pool.p + p[i].v, p[i].vl);
        dyn_sb_putc(canon, '\n');
    }
    rc = canon->oom || names->oom ? -1 : 0;
out:
    dyn_sb_free(&pool);
    return rc;
}

static int s3k_canon_query(const char* q, dyn_sb_t* out)
{
    s3k_pair_t p[S3K_MAX_QUERY_PAIRS];
    uint32_t n = 0, i;
    size_t at = 0, len = q ? strlen(q) : 0;
    while (at < len) {
        const char* s = q + at;
        const char* amp = (const char*)memchr(s, '&', len - at);
        size_t l = amp ? (size_t)(amp - s) : len - at;
        const char* eq;
        if (l) {
            if (n == S3K_MAX_QUERY_PAIRS)
                return -1;
            eq = (const char*)memchr(s, '=', l);
            p[n].n = (uint32_t)at;
            p[n].nl = (uint32_t)(eq ? (size_t)(eq - s) : l);
            p[n].v = (uint32_t)(at + p[n].nl + (eq ? 1 : 0));
            p[n].vl = (uint32_t)(eq ? l - p[n].nl - 1 : 0);
            n++;
        }
        at += l + 1;
    }
    s3k_isort(p, n, q, 1);
    for (i = 0; i < n; i++) {
        if (i)
            dyn_sb_putc(out, '&');
        dyn_sb_put(out, q + p[i].n, p[i].nl);
        dyn_sb_putc(out, '=');
        dyn_sb_put(out, q + p[i].v, p[i].vl);
    }
    return out->oom ? -1 : 0;
}

static void s3k_lit(dyn_sb_t* b, const char* s)
{
    dyn_sb_puts(b, s);
    dyn_sb_putc(b, '\n');
}

static int s3k_scope(const s3k_cred_t* c, const char* amz_date, char out[160])
{
    int n = snprintf(out, 160, "%.8s/%s/%s/aws4_request", amz_date, c->region, c->service);
    return n < 0 || n >= 160 ? -1 : 0;
}

static void s3k_sign_text(const uint8_t key[32], const dyn_sb_t* sts, char sig[S3K_HEX_LEN + 1])
{
    uint8_t d[32];
    s3k_hmac256(key, 32, sts->p, sts->n, d);
    dyn_codec_hex_encode(d, 32, sig);
    sig[S3K_HEX_LEN] = 0;
}

static int s3k_request_signature(const s3k_cred_t* c, const s3k_req_t* r, const char* amz_date,
    const char* cq, size_t cqn, const dyn_sb_t* canon, const dyn_sb_t* names,
    const char* payload, uint8_t key[32], char scope[160], char sig[S3K_HEX_LEN + 1])
{
    dyn_sb_t cr, sts;
    char h[S3K_HEX_LEN + 1], date8[9];
    int rc = -1;
    if (s3k_scope(c, amz_date, scope) < 0)
        return -1;
    dyn_sb_init(&cr);
    dyn_sb_init(&sts);
    s3k_lit(&cr, r->method);
    s3k_lit(&cr, r->path && r->path[0] ? r->path : "/");
    dyn_sb_put(&cr, cq, cqn);
    dyn_sb_putc(&cr, '\n');
    dyn_sb_put(&cr, canon->p, canon->n);
    dyn_sb_putc(&cr, '\n');
    dyn_sb_put(&cr, names->p, names->n);
    dyn_sb_putc(&cr, '\n');
    dyn_sb_puts(&cr, payload);
    if (cr.oom)
        goto out;
    s3k_sha256_hex(cr.p, cr.n, h);
    s3k_lit(&sts, S3K_ALGO);
    s3k_lit(&sts, amz_date);
    s3k_lit(&sts, scope);
    dyn_sb_put(&sts, h, S3K_HEX_LEN);
    if (sts.oom)
        goto out;
    memcpy(date8, amz_date, 8);
    date8[8] = 0;
    s3k_signing_key(c->secret_key, date8, c->region, c->service, key);
    s3k_sign_text(key, &sts, sig);
    rc = 0;
out:
    dyn_sb_free(&cr);
    dyn_sb_free(&sts);
    return rc;
}

int s3k_sign(const s3k_cred_t* c, const s3k_req_t* r, const char* amz_date, dyn_sb_t* auth, s3k_chain_t* chain)
{
    dyn_sb_t canon, names, cq;
    uint8_t key[32];
    char scope[160], sig[S3K_HEX_LEN + 1];
    int rc = -1;
    dyn_sb_init(&canon);
    dyn_sb_init(&names);
    dyn_sb_init(&cq);
    if (s3k_canon_headers(r, &canon, &names) < 0 || s3k_canon_query(r->query, &cq) < 0)
        goto out;
    if (s3k_request_signature(c, r, amz_date, cq.p, cq.n, &canon, &names, r->payload_hash, key, scope, sig) < 0)
        goto out;
    dyn_sb_puts(auth, S3K_ALGO);
    dyn_sb_puts(auth, " Credential=");
    dyn_sb_puts(auth, c->access_key);
    dyn_sb_putc(auth, '/');
    dyn_sb_puts(auth, scope);
    dyn_sb_puts(auth, ", SignedHeaders=");
    dyn_sb_put(auth, names.p, names.n);
    dyn_sb_puts(auth, ", Signature=");
    dyn_sb_put(auth, sig, S3K_HEX_LEN);
    if (chain) {
        memcpy(chain->key, key, 32);
        memcpy(chain->amz_date, amz_date, 16);
        chain->amz_date[16] = 0;
        memcpy(chain->scope, scope, sizeof chain->scope);
        memcpy(chain->prev, sig, sizeof sig);
    }
    rc = auth->oom ? -1 : 0;
out:
    memset(key, 0, sizeof key);
    dyn_sb_free(&canon);
    dyn_sb_free(&names);
    dyn_sb_free(&cq);
    return rc;
}

static void s3k_param(dyn_sb_t* q, const char* name, const char* v, size_t n)
{
    if (q->n)
        dyn_sb_putc(q, '&');
    dyn_sb_puts(q, name);
    dyn_sb_putc(q, '=');
    s3k_uri_encode(q, v, n, 0);
}

int s3k_presign(const s3k_cred_t* c, const s3k_req_t* r, const char* token, const char* amz_date, int64_t expires_s, dyn_sb_t* out)
{
    dyn_sb_t canon, names, q, cq, cred;
    uint8_t key[32];
    char scope[160], sig[S3K_HEX_LEN + 1], num[24];
    int rc = -1;
    dyn_sb_init(&canon);
    dyn_sb_init(&names);
    dyn_sb_init(&q);
    dyn_sb_init(&cq);
    dyn_sb_init(&cred);
    if (s3k_canon_headers(r, &canon, &names) < 0 || s3k_scope(c, amz_date, scope) < 0)
        goto out;
    dyn_sb_puts(&cred, c->access_key);
    dyn_sb_putc(&cred, '/');
    dyn_sb_puts(&cred, scope);
    if (r->query && r->query[0])
        dyn_sb_puts(&q, r->query);
    s3k_param(&q, "X-Amz-Algorithm", S3K_ALGO, sizeof S3K_ALGO - 1);
    s3k_param(&q, "X-Amz-Credential", cred.p, cred.n);
    s3k_param(&q, "X-Amz-Date", amz_date, 16);
    snprintf(num, sizeof num, "%lld", (long long)expires_s);
    s3k_param(&q, "X-Amz-Expires", num, strlen(num));
    if (token)
        s3k_param(&q, "X-Amz-Security-Token", token, strlen(token));
    s3k_param(&q, "X-Amz-SignedHeaders", names.p, names.n);
    dyn_sb_putc(&q, 0);
    if (q.oom || cred.oom || s3k_canon_query(q.p, &cq) < 0)
        goto out;
    if (s3k_request_signature(c, r, amz_date, cq.p, cq.n, &canon, &names, "UNSIGNED-PAYLOAD", key, scope, sig) < 0)
        goto out;
    dyn_sb_put(out, cq.p, cq.n);
    dyn_sb_puts(out, "&X-Amz-Signature=");
    dyn_sb_put(out, sig, S3K_HEX_LEN);
    rc = out->oom ? -1 : 0;
out:
    memset(key, 0, sizeof key);
    dyn_sb_free(&canon);
    dyn_sb_free(&names);
    dyn_sb_free(&q);
    dyn_sb_free(&cq);
    dyn_sb_free(&cred);
    return rc;
}

static void s3k_chain_sign(s3k_chain_t* ch, const char* kind, const char* extra, const char* hash, char sig[S3K_HEX_LEN + 1])
{
    char sts[512];
    uint8_t d[32];
    int n = snprintf(sts, sizeof sts, "%s\n%s\n%s\n%s\n%s%s%s", kind, ch->amz_date, ch->scope, ch->prev,
        extra, extra[0] ? "\n" : "", hash);
    s3k_hmac256(ch->key, 32, sts, n > 0 && (size_t)n < sizeof sts ? (size_t)n : 0, d);
    dyn_codec_hex_encode(d, 32, sig);
    sig[S3K_HEX_LEN] = 0;
    memcpy(ch->prev, sig, S3K_HEX_LEN + 1);
}

void s3k_chunk_sign(s3k_chain_t* ch, const uint8_t* data, size_t n, char sig[S3K_HEX_LEN + 1])
{
    char h[S3K_HEX_LEN + 1];
    s3k_sha256_hex(data, n, h);
    s3k_chain_sign(ch, "AWS4-HMAC-SHA256-PAYLOAD", S3K_EMPTY_SHA, h, sig);
}

void s3k_trailer_sign(s3k_chain_t* ch, const char* canon, size_t n, char sig[S3K_HEX_LEN + 1])
{
    char h[S3K_HEX_LEN + 1];
    s3k_sha256_hex(canon, n, h);
    s3k_chain_sign(ch, "AWS4-HMAC-SHA256-TRAILER", "", h, sig);
}

size_t s3k_chunk_head(char* out, uint64_t len, const char* sig)
{
    int n = snprintf(out, 100, "%llx%s%s\r\n", (unsigned long long)len, sig ? ";chunk-signature=" : "", sig ? sig : "");
    return n > 0 ? (size_t)n : 0;
}

static uint64_t s3k_head_len(uint64_t len, int is_signed)
{
    uint64_t digits = 1;
    while (len >>= 4)
        digits++;
    return digits + (is_signed ? 17 + S3K_HEX_LEN : 0) + 2;
}

uint64_t s3k_chunked_length(uint64_t decoded, uint64_t chunk, int is_signed, size_t trailer_name_len, size_t trailer_value_len)
{
    uint64_t full = chunk ? decoded / chunk : 0;
    uint64_t rem = decoded - full * chunk;
    uint64_t total = full * (s3k_head_len(chunk, is_signed) + chunk + 2);
    if (rem)
        total += s3k_head_len(rem, is_signed) + rem + 2;
    total += s3k_head_len(0, is_signed);
    if (trailer_name_len) {
        total += trailer_name_len + 1 + trailer_value_len + 2;
        if (is_signed)
            total += 24 + S3K_HEX_LEN + 2;
    }
    return total + 2;
}
