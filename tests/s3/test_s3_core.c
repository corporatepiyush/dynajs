/* tests/s3/test_s3_core.c -- the dyna:s3 core (src/core/s3k, dyn-hash CRCs) against AWS's published SigV4 vectors, CRC check
 * values, bit-by-bit CRC references and seeded random round trips (XML tree model, URI coding, chunk framing, ISO 8601). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../src/core/dyn-s3k.h"
#include "../../src/core/dyn-simdk.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-xalloc.h"

#define SK "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"
#define EMPTY "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
#define WHEN "20130524T000000Z"

static const s3k_cred_t s3cred = { "AKIAIOSFODNN7EXAMPLE", SK, "us-east-1", "s3" };

static const char* sig_of(const dyn_sb_t* a)
{
    static char out[65];
    memset(out, 0, sizeof out);
    if (a->n >= 64)
        memcpy(out, a->p + a->n - 64, 64);
    return out;
}

static void sign_is(const char* name, const s3k_cred_t* c, const char* method, const char* path, const char* query,
    const char* host, const char* headers, const char* payload, const char* when, const char* want, s3k_chain_t* chain)
{
    s3k_req_t r = { method, path, query, host, headers, strlen(headers), payload };
    dyn_sb_t a;
    dyn_sb_init(&a);
    FK_CHECK(s3k_sign(c, &r, when, &a, chain) == 0, "%s: sign failed", name);
    FK_CHECK(!strcmp(sig_of(&a), want), "%s: signature %s", name, sig_of(&a));
    dyn_sb_free(&a);
}

static void chunk_is(const char* name, s3k_chain_t* ch, size_t n, const char* want)
{
    uint8_t* data = (uint8_t*)xmalloc(n ? n : 1);
    char sig[65];
    memset(data, 'a', n);
    s3k_chunk_sign(ch, data, n, sig);
    FK_CHECK(!strcmp(sig, want), "%s: chunk signature %s", name, sig);
    free(data);
}

static void vectors(void)
{
    static const char* const host = "examplebucket.s3.amazonaws.com";
    static const s3k_cred_t suite = { "AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "us-east-1", "service" };
    const char* std_headers = "x-amz-content-sha256: " EMPTY "\r\nx-amz-date: " WHEN "\r\n";
    char body_sha[65], date[17], sig[65];
    s3k_chain_t ch;
    dyn_sb_t q;
    fk_case = "aws-vectors";
    sign_is("get-range", &s3cred, "GET", "/test.txt", "", host,
        "Range: bytes=0-9\r\nx-amz-content-sha256: " EMPTY "\r\nx-amz-date: " WHEN "\r\n", EMPTY, WHEN,
        "f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41", NULL);
    s3k_sha256_hex("Welcome to Amazon S3.", 21, body_sha);
    {
        char h[400];
        snprintf(h, sizeof h, "Date: Fri, 24 May 2013 00:00:00 GMT\r\nX-Amz-Date: " WHEN "\r\nx-amz-storage-class:   REDUCED_REDUNDANCY  \r\nx-amz-content-sha256: %s\r\n", body_sha);
        sign_is("put", &s3cred, "PUT", "/test%24file.text", "", host, h, body_sha, WHEN,
            "98ad721746da40c64f1a55b78f14c238d841ea1380cd77a1b5971af0ece108bd", NULL);
    }
    sign_is("lifecycle", &s3cred, "GET", "/", "lifecycle", host, std_headers, EMPTY, WHEN,
        "fea454ca298b7da1c68078a5d1bdbfbbe0d65c699e0f91ac7a200a0136783543", NULL);
    sign_is("list", &s3cred, "GET", "/", "prefix=J&max-keys=2", host, std_headers, EMPTY, WHEN,
        "34b48302e7b5fa45bde8084f4b7868a86f0a534bc59db6670ed5711ef69dc6f7", NULL);
    sign_is("get-vanilla", &suite, "GET", "/", "", "example.amazonaws.com", "X-Amz-Date: 20150830T123600Z\r\n", EMPTY,
        "20150830T123600Z", "5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31", NULL);
    {
        s3k_req_t r = { "GET", "/test.txt", "", host, "", 0, NULL };
        dyn_sb_init(&q);
        FK_CHECK(s3k_presign(&s3cred, &r, NULL, WHEN, 86400, &q) == 0, "presign failed");
        dyn_sb_putc(&q, 0);
        FK_CHECK(q.p && !strcmp(q.p, "X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=AKIAIOSFODNN7EXAMPLE%2F20130524%2Fus-east-1%2Fs3%2Faws4_request&X-Amz-Date=20130524T000000Z&X-Amz-Expires=86400&X-Amz-SignedHeaders=host&X-Amz-Signature=aeeed9bbccd4d02ee5c0109b86d86835f995330da4c265957d157751f604d404"),
            "presign: %s", q.p ? q.p : "(null)");
        dyn_sb_free(&q);
    }
    sign_is("chunk-seed", &s3cred, "PUT", "/examplebucket/chunkObject.txt", "", "s3.amazonaws.com",
        "content-encoding: aws-chunked\r\ncontent-length: 66824\r\nx-amz-content-sha256: STREAMING-AWS4-HMAC-SHA256-PAYLOAD\r\nx-amz-date: " WHEN "\r\nx-amz-decoded-content-length: 66560\r\nx-amz-storage-class: REDUCED_REDUNDANCY\r\n",
        "STREAMING-AWS4-HMAC-SHA256-PAYLOAD", WHEN, "4f232c4386841ef735655705268965c44a0e4690baa4adea153f7db9fa80a0a9", &ch);
    chunk_is("chunk1", &ch, 65536, "ad80c730a21e5b8d04586a2213dd63b9a0e99e0e2307b0ade35a65485a288648");
    chunk_is("chunk2", &ch, 1024, "0055627c9e194cb4542bae2aa5492e3c1575bbb81b612b7d234b86a503ef5497");
    chunk_is("chunk-final", &ch, 0, "b6c6ea8a5354eaf15b3cb7646744f4275b71ea724fed81ceb9323e279d449df9");
    FK_CHECK(s3k_chunked_length(66560, 65536, 1, 0, 0) == 66824, "chunked length %llu", (unsigned long long)s3k_chunked_length(66560, 65536, 1, 0, 0));
    sign_is("trailer-seed", &s3cred, "PUT", "/examplebucket/chunkObject.txt", "", "s3.amazonaws.com",
        "content-encoding: aws-chunked\r\nx-amz-content-sha256: STREAMING-AWS4-HMAC-SHA256-PAYLOAD-TRAILER\r\nx-amz-date: " WHEN "\r\nx-amz-decoded-content-length: 66560\r\nx-amz-storage-class: REDUCED_REDUNDANCY\r\nx-amz-trailer: x-amz-checksum-crc32c\r\n",
        "STREAMING-AWS4-HMAC-SHA256-PAYLOAD-TRAILER", WHEN, "106e2a8a18243abcf37539882f36619c00e2dfc72633413f02d3b74544bfeb8e", &ch);
    chunk_is("trailer-chunk1", &ch, 65536, "b474d8862b1487a5145d686f57f013e54db672cee1c953b3010fb58501ef5aa2");
    chunk_is("trailer-chunk2", &ch, 1024, "1c1344b170168f8e65b41376b44b20fe354e373826ccbbe2c1d40a8cae51e5c7");
    chunk_is("trailer-final", &ch, 0, "2ca2aba2005185cf7159c6277faf83795951dd77a3a99e6e65d5c9f85863f992");
    s3k_trailer_sign(&ch, "x-amz-checksum-crc32c:sOO8/Q==\n", 31, sig);
    FK_CHECK(!strcmp(sig, "d81f82fc3505edab99d459891051a732e8730629a2e4a59689829ca17fe2e435"), "trailer signature %s", sig);
    s3k_amz_date(1369353600, date);
    FK_CHECK(!strcmp(date, WHEN), "amz date %s", date);
}

static void canon_order(void)
{
    static const s3k_cred_t cred = { "AK", "secret", "us-east-1", "s3" };
    const char* const q[] = { "a=2&a=1&b=x&c", "c&b=x&a=1&a=2", "a=1&c=&b=x&a=2" };
    const char* const h[] = { "X-A: 1\r\nx-b:  two   words \r\nx-a: 2\r\n", "x-b:two words\r\nx-a: 1\r\nX-A:2\r\n" };
    char want[65] = "";
    size_t i, j;
    fk_case = "canonical-order";
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 2; j++) {
            s3k_req_t r = { "GET", "/k", q[i], "h.test", h[j], strlen(h[j]), EMPTY };
            dyn_sb_t a;
            dyn_sb_init(&a);
            FK_CHECK(s3k_sign(&cred, &r, WHEN, &a, NULL) == 0, "sign");
            if (!want[0])
                memcpy(want, sig_of(&a), 65);
            FK_CHECK(!strcmp(want, sig_of(&a)), "order or spacing changed the signature (query %zu, headers %zu)", i, j);
            dyn_sb_free(&a);
        }
    }
    {
        s3k_req_t r = { "GET", "/k", "a=1&a=3&b=x&c", "h.test", h[0], strlen(h[0]), EMPTY };
        dyn_sb_t a;
        dyn_sb_init(&a);
        FK_CHECK(s3k_sign(&cred, &r, WHEN, &a, NULL) == 0 && strcmp(want, sig_of(&a)), "a different value must change the signature");
        dyn_sb_free(&a);
    }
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

static uint64_t ref_sum(int algo, const uint8_t* p, size_t n)
{
    if (algo == S3K_SUM_CRC32)
        return bit_crc(p, n, 0xEDB88320u, 0xFFFFFFFFu);
    if (algo == S3K_SUM_CRC32C)
        return bit_crc(p, n, 0x82F63B78u, 0xFFFFFFFFu);
    return bit_crc(p, n, 0x9A6C9329AC4BC9B5ull, ~0ull);
}

static uint64_t split_sum(int algo, const uint8_t* p, size_t n, fk_rng_t* r)
{
    s3k_sum_t s;
    uint8_t d[S3K_SUM_MAX];
    uint64_t v = 0;
    size_t at = 0, len, i;
    s3k_sum_init(&s, algo);
    while (at < n) {
        size_t k = fk_split(r, n - at);
        s3k_sum_update(&s, p + at, k);
        at += k;
    }
    len = s3k_sum_final(&s, d);
    for (i = 0; i < len; i++)
        v = v << 8 | d[i];
    return v;
}

static void checksums(void)
{
    static const char* const b64[] = { "", "y/Q5Jg==", "4waSgw==", "rosUhgp5mIg=", "98O8HYCOBHMq32eZZczDTKeuNEE=", "FeKw08M4keuw8e9gnsQZQgwg4yDOlMZfvIwzEkSOsiU=" };
    fk_rng_t r = fk_stream("checksums");
    uint8_t* buf = (uint8_t*)xmalloc(70000);
    unsigned long it;
    int a;
    for (a = S3K_SUM_CRC32; a < S3K_SUM_COUNT; a++) {
        s3k_sum_t s;
        char out[S3K_SUM_B64_MAX];
        s3k_sum_init(&s, a);
        s3k_sum_update(&s, (const uint8_t*)"123456789", 9);
        s3k_sum_b64(&s, out);
        FK_CHECK(!strcmp(out, b64[a]), "%s check value %s", s3k_sum_name(a), out);
        FK_CHECK(strlen(out) == s3k_sum_b64_len(a), "%s b64 length", s3k_sum_name(a));
        FK_CHECK(s3k_sum_by_name(s3k_sum_name(a), strlen(s3k_sum_name(a))) == a, "%s by name", s3k_sum_name(a));
    }
    FK_CHECK(!s3k_sum_by_name("CRC3", 4) && !s3k_sum_by_name("MD5", 3) && !s3k_sum_by_name("", 0), "unknown names");
    for (it = 0; it < fk_iters(3000); it++) {
        size_t n = fk_size(&r, it % 100 == 0 ? 65536 : 700), off = fk_below(&r, 17);
        fk_bytes(&r, buf + off, n);
        for (a = S3K_SUM_CRC32; a <= S3K_SUM_CRC64NVME; a++) {
            uint64_t want = ref_sum(a, buf + off, n), got = split_sum(a, buf + off, n, &r);
            FK_CHECK(got == want, "%s n=%zu off=%zu got %llx want %llx", s3k_sum_name(a), n, off, (unsigned long long)got, (unsigned long long)want);
        }
    }
    free(buf);
}

static void uri(void)
{
    fk_rng_t r = fk_stream("uri");
    unsigned long it;
    for (it = 0; it < fk_iters(5000); it++) {
        uint8_t in[64];
        size_t n = fk_size(&r, sizeof in), i;
        int slash = fk_chance(&r, 50);
        dyn_sb_t e, d, want;
        fk_bytes(&r, in, n);
        dyn_sb_init(&e);
        dyn_sb_init(&d);
        dyn_sb_init(&want);
        s3k_uri_encode(&e, (const char*)in, n, slash);
        for (i = 0; i < n; i++) {
            unsigned c = in[i];
            char hex[4];
            if ((c < 128 && c && strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~", (int)c)) || (slash && c == '/')) {
                dyn_sb_putc(&want, (char)c);
            } else {
                snprintf(hex, sizeof hex, "%%%02X", c);
                dyn_sb_puts(&want, hex);
            }
        }
        FK_CHECK(e.n == want.n && (!e.n || !memcmp(e.p, want.p, e.n)), "encode differs, n=%zu", n);
        s3k_uri_decode(&d, e.p, e.n, 0);
        FK_CHECK(d.n == n && (!n || !memcmp(d.p, in, n)), "decode round trip n=%zu got %zu", n, d.n);
        dyn_sb_free(&e);
        dyn_sb_free(&d);
        dyn_sb_free(&want);
    }
    {
        dyn_sb_t d;
        dyn_sb_init(&d);
        s3k_uri_decode(&d, "a+b%2", 5, 1);
        dyn_sb_putc(&d, 0);
        FK_CHECK(d.p && !strcmp(d.p, "a b%2"), "plus and cut escape: %s", d.p);
        dyn_sb_free(&d);
    }
}

static void framing(void)
{
    fk_rng_t r = fk_stream("framing");
    unsigned long it;
    char head[100], sig[65];
    memset(sig, 'a', 64);
    sig[64] = 0;
    for (it = 0; it < fk_iters(3000); it++) {
        uint64_t chunk = 1 + fk_below(&r, 70000), decoded = fk_below(&r, 300000), left = decoded, total = 0;
        int is_signed = fk_chance(&r, 50);
        size_t tn = fk_chance(&r, 50) ? 1 + fk_below(&r, 30) : 0, tv = tn ? fk_below(&r, 50) : 0;
        for (;;) {
            uint64_t k = left < chunk ? left : chunk;
            total += s3k_chunk_head(head, k, is_signed ? sig : NULL);
            if (!k)
                break;
            total += k + 2;
            left -= k;
        }
        if (tn)
            total += tn + 1 + tv + 2 + (is_signed ? strlen("x-amz-trailer-signature:") + 64 + 2 : 0);
        total += 2;
        FK_CHECK(total == s3k_chunked_length(decoded, chunk, is_signed, tn, tv), "length decoded=%llu chunk=%llu",
            (unsigned long long)decoded, (unsigned long long)chunk);
    }
    FK_CHECK(s3k_chunk_head(head, ~0ull, sig) == 16 + 17 + 64 + 2, "longest head");
}

typedef struct node {
    char name[8];
    char text[40];
    size_t text_n;
    struct node* kid[4];
    int nkids;
} node_t;

static node_t* gen(fk_rng_t* r, int depth)
{
    static const char* const names[] = { "A", "Key", "Part", "ETag", "Contents", "x-y.z" };
    static const char* const bits[] = { "a", "b", " ", "&", "<", ">", "\"", "'", "\r", "\n", "\t", "]]>", "\xc3\xa9", "\xf0\x9f\x9a\x80", "%", "+", "/", "&amp;", "<!--" };
    node_t* x = (node_t*)xcalloc(1, sizeof *x);
    snprintf(x->name, sizeof x->name, "%s", names[fk_below(r, 5)]);
    if (depth < 3 && fk_chance(r, 45)) {
        int i, n = 1 + (int)fk_below(r, 4);
        for (i = 0; i < n; i++)
            x->kid[x->nkids++] = gen(r, depth + 1);
    } else {
        int i, n = (int)fk_below(r, 8);
        for (i = 0; i < n; i++) {
            const char* b = bits[fk_below(r, 19)];
            size_t l = strlen(b);
            if (x->text_n + l >= sizeof x->text)
                break;
            memcpy(x->text + x->text_n, b, l);
            x->text_n += l;
        }
    }
    return x;
}

static void emit(dyn_sb_t* b, const node_t* x, fk_rng_t* r)
{
    int i;
    if (!x->nkids) {
        s3k_xml_elem(b, x->name, x->text, x->text_n);
        return;
    }
    dyn_sb_putc(b, '<');
    {
        int prefixed = fk_chance(r, 20);
        if (prefixed)
            dyn_sb_puts(b, "ns:");
        dyn_sb_puts(b, x->name);
        if (fk_chance(r, 30))
            dyn_sb_puts(b, " a=\"1>\"");
        dyn_sb_putc(b, '>');
        for (i = 0; i < x->nkids; i++) {
            if (fk_chance(r, 30))
                dyn_sb_puts(b, "\n  ");
            emit(b, x->kid[i], r);
        }
        dyn_sb_puts(b, "</");
        if (prefixed)
            dyn_sb_puts(b, "ns:");
        dyn_sb_puts(b, x->name);
        dyn_sb_putc(b, '>');
    }
}

static void same_tree(const s3k_doc_t* d, int32_t at, const node_t* x)
{
    size_t n = 0;
    const char* t;
    int32_t k;
    int i;
    FK_CHECK(at >= 0 && s3k_name_is(d, at, x->name), "name %s", x->name);
    if (at < 0)
        return;
    if (!x->nkids) {
        t = s3k_text(d, at, &n);
        FK_CHECK(n == x->text_n && !memcmp(t, x->text, n) && !t[n], "text of %s: %zu bytes, want %zu", x->name, n, x->text_n);
        FK_CHECK(d->v[at].child < 0, "leaf %s has a child", x->name);
        return;
    }
    for (i = 0, k = d->v[at].child; i < x->nkids; i++, k = k >= 0 ? d->v[k].next : -1)
        same_tree(d, k, x->kid[i]);
    FK_CHECK(k < 0, "extra child under %s", x->name);
}

static void drop(node_t* x)
{
    int i;
    for (i = 0; i < x->nkids; i++)
        drop(x->kid[i]);
    free(x);
}

static void walk(const s3k_doc_t* d)
{
    uint32_t i;
    for (i = 0; i < d->n; i++) {
        size_t n = 0;
        const char* t = s3k_text(d, (int32_t)i, &n);
        FK_CHECK(!t[n], "text not terminated");
        FK_CHECK(d->v[i].child < (int32_t)d->n && d->v[i].next < (int32_t)d->n, "index out of range");
        FK_CHECK(d->v[i].child < 0 || d->v[i].child > (int32_t)i, "child goes backwards");
        FK_CHECK(d->v[i].next < 0 || d->v[i].next > (int32_t)i, "sibling goes backwards");
    }
}

static void xml(void)
{
    static const char* const bad[] = { "", " ", "<", "<a", "<a>", "<a></b>", "<a/><b/>", "<a></a>x", "x<a/>", "</a>",
        "<!DOCTYPE a><a/>", "<!DOCTYPE a [<!ENTITY e \"x\">]><a>&e;</a>", "<a>&e;</a>", "<a><b></a></b>" };
    static const char* const good[] = { "<a/>", "<?xml version=\"1.0\"?><a></a>", "\xef\xbb\xbf<a/>", "<s:a xmlns:s=\"u\"><s:b>1</s:b></s:a>",
        "<a><!-- c --><b>x</b></a>", "<a><![CDATA[<&]]></a>" };
    fk_rng_t r = fk_stream("xml");
    s3k_doc_t d;
    size_t i, n = 0;
    unsigned long it;
    for (i = 0; i < sizeof bad / sizeof *bad; i++) {
        int rc = s3k_xml_parse(&d, bad[i], strlen(bad[i]), 100);
        FK_CHECK(rc == S3K_XML_BAD, "accepted: %s", bad[i]);
        if (rc == S3K_XML_OK)
            s3k_doc_free(&d);
    }
    for (i = 0; i < sizeof good / sizeof *good; i++) {
        int rc = s3k_xml_parse(&d, good[i], strlen(good[i]), 100);
        FK_CHECK(rc == S3K_XML_OK && s3k_name_is(&d, 0, "a"), "rejected: %s", good[i]);
        if (rc == S3K_XML_OK)
            s3k_doc_free(&d);
    }
    if (s3k_xml_parse(&d, "<r><a>1</a><b>2</b><a>3</a></r>", 31, 100) == S3K_XML_OK) {
        int32_t a = s3k_child(&d, 0, "a");
        FK_CHECK(!strcmp(s3k_text(&d, a, &n), "1"), "first child");
        FK_CHECK(!strcmp(s3k_text(&d, s3k_sibling(&d, a, "a"), &n), "3"), "next sibling");
        FK_CHECK(s3k_child(&d, 0, "z") == -1 && s3k_child(&d, -1, "a") == -1 && !*s3k_text(&d, -1, &n) && !n, "absent");
        FK_CHECK(!strcmp(s3k_child_text(&d, 0, "b", &n), "2") && n == 1, "child text");
        s3k_doc_free(&d);
    } else {
        FK_CHECK(0, "sample document");
    }
    FK_CHECK(s3k_xml_parse(&d, "<a><b/><b/></a>", 15, 2) != S3K_XML_OK, "node cap");
    for (it = 0; it < fk_iters(4000); it++) {
        node_t* x = gen(&r, 0);
        dyn_sb_t b;
        char* m;
        int rc;
        dyn_sb_init(&b);
        emit(&b, x, &r);
        rc = s3k_xml_parse(&d, b.p, b.n, 100000);
        FK_CHECK(rc == S3K_XML_OK, "generated document rejected: %.*s", (int)(b.n < 300 ? b.n : 300), b.p);
        if (rc == S3K_XML_OK) {
            same_tree(&d, 0, x);
            walk(&d);
            s3k_doc_free(&d);
        }
        m = (char*)xmalloc(b.n);
        memcpy(m, b.p, b.n);
        fk_mutate(&r, (uint8_t*)m, b.n, 1 + fk_below(&r, 4));
        n = fk_chance(&r, 30) ? fk_below(&r, (uint32_t)b.n) : b.n;
        if (s3k_xml_parse(&d, m, n, 64) == S3K_XML_OK) {
            walk(&d);
            s3k_doc_free(&d);
        }
        free(m);
        dyn_sb_free(&b);
        drop(x);
    }
}

static void ini_is(const char* ini, const char* profile, int config, const char* key, const char* want)
{
    const char* v = NULL;
    size_t vn = 0;
    int got = s3k_ini_get(ini, strlen(ini), profile, config, key, &v, &vn);
    FK_CHECK(want ? got == 1 && vn == strlen(want) && !memcmp(v, want, vn) : !got, "ini %s/%s: %d %.*s", profile, key, got, (int)vn, v ? v : "");
}

static void json_is(const char* j, const char* key, int want, const char* value)
{
    dyn_sb_t out;
    int got;
    dyn_sb_init(&out);
    got = s3k_json_get(j, strlen(j), key, &out);
    FK_CHECK(got == want, "json %s of %s: %d", key, j, got);
    if (got == 1 && value)
        FK_CHECK(out.n == strlen(value) && !memcmp(out.p, value, out.n), "json value of %s", j);
    dyn_sb_free(&out);
}

static void formats(void)
{
    static const char ini[] = "# c\n; c\n[default]\r\nk = v\r\nempty=\nspaced key = a b  \ns3 =\n  nested = 1\n[ profile  x ]\nk=px\n[x]\nk=bare\n[services y]\nk=s\n";
    static const char* const bad_time[] = { "", "2013", "2013-05-24", "2013-05-24T00:00:00", "2013-13-01T00:00:00Z", "2013-00-01T00:00:00Z",
        "2013-02-30T00:00:00Z", "2013-05-24T24:00:00Z", "2013-05-24T00:60:00Z", "2013-05-24 00:00:00Z", "2013-05-24T00:00:00Zx",
        "2013-05-24T00:00:00.Z", "2013-05-24T00:00:00+24:00", "2013-05-24T00:00:00+0100", "2015-02-29T00:00:00Z", "1900-02-29T00:00:00Z", "2013-04-31T00:00:00Z" };
    fk_rng_t r = fk_stream("iso8601");
    unsigned long it;
    size_t i;
    fk_case = "ini";
    ini_is(ini, "default", 0, "k", "v");
    ini_is(ini, "default", 1, "k", "v");
    ini_is(ini, "default", 0, "empty", "");
    ini_is(ini, "default", 0, "spaced key", "a b");
    ini_is(ini, "x", 1, "k", "px");
    ini_is(ini, "x", 0, "k", "bare");
    ini_is(ini, "y", 1, "k", NULL);
    ini_is(ini, "default", 0, "missing", NULL);
    ini_is(ini, "default", 0, "nested", NULL);
    ini_is("k=v\n", "default", 0, "k", NULL);
    ini_is("[default]\nkk=v\n", "default", 0, "k", NULL);
    ini_is("", "default", 0, "k", NULL);
    fk_case = "json";
    json_is("{\"a\":\"1\",\"b\":\"x\\n\\\"\\u00e9\\ud83d\\ude80\"}", "b", 1, "x\n\"\xc3\xa9\xf0\x9f\x9a\x80");
    json_is(" { \"n\": 5, \"t\": true, \"z\": null, \"a\": \"out\" } ", "a", 1, "out");
    json_is("{\"o\":{\"a\":\"in\"}}", "a", -1, NULL);
    json_is("{\"a\":\"1\"}", "b", 0, NULL);
    json_is("{}", "a", 0, NULL);
    json_is("", "a", -1, NULL);
    json_is("{\"a\":\"1", "a", -1, NULL);
    json_is("[\"a\"]", "a", -1, NULL);
    json_is("{\"a\" \"1\"}", "a", -1, NULL);
    json_is("{\"a\":\"\\x\"}", "a", -1, NULL);
    json_is("{\"a\":\"\\ud800\"}", "a", -1, NULL);
    fk_case = "iso8601";
    FK_CHECK(s3k_iso8601("2000-02-29T00:00:00Z", 20) == 951782400 && s3k_iso8601("2012-02-29T00:00:00Z", 20) == 1330473600, "leap days");
    for (i = 0; i < sizeof bad_time / sizeof *bad_time; i++)
        FK_CHECK(s3k_iso8601(bad_time[i], strlen(bad_time[i])) == INT64_MIN, "accepted %s", bad_time[i]);
    FK_CHECK(s3k_iso8601("2013-05-24T01:30:00+01:30", 25) == 1369353600, "offset east");
    FK_CHECK(s3k_iso8601("2013-05-23T23:00:00.123-01:00", 29) == 1369353600, "offset west with fraction");
    for (it = 0; it < fk_iters(20000); it++) {
        time_t t = (time_t)(fk_next(&r) % 4000000000ull);
        struct tm tm;
        char s[32];
        gmtime_r(&t, &tm);
        strftime(s, sizeof s, "%Y-%m-%dT%H:%M:%SZ", &tm);
        FK_CHECK(s3k_iso8601(s, strlen(s)) == (int64_t)t, "iso8601 %s", s);
    }
}

int main(void)
{
    simd_init();
    fk_init("s3_core");
    vectors();
    canon_order();
    checksums();
    uri();
    framing();
    xml();
    formats();
    return fk_done("s3_core");
}
