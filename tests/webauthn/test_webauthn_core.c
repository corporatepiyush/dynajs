#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-webauthn-run.h"

static long wt_fail_at = -1;
static long wt_count;

void* wt_malloc(size_t n)
{
    if (wt_fail_at >= 0 && wt_count++ == wt_fail_at)
        return NULL;
    return __builtin_malloc(n);
}

static const uint8_t* unhex(const char* s, size_t* n)
{
    static uint8_t buf[2048];
    size_t i, len = strlen(s) / 2;
    for (i = 0; i < len; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        buf[i] = (uint8_t)v;
    }
    *n = len;
    return buf;
}

static void kat_cbor(void)
{
    static const struct { const char* hex; int ok; size_t len; } T[] = {
        { "00", 1, 1 }, { "17", 1, 1 }, { "1818", 1, 2 }, { "1819", 1, 2 }, { "1864", 1, 2 }, { "1903e8", 1, 3 }, { "1a000f4240", 1, 5 }, { "1b000000e8d4a51000", 1, 9 },
        { "20", 1, 1 }, { "29", 1, 1 }, { "3863", 1, 2 }, { "3903e7", 1, 3 }, { "40", 1, 1 }, { "4401020304", 1, 5 }, { "60", 1, 1 }, { "6161", 1, 2 }, { "6449455446", 1, 5 },
        { "62225c", 1, 3 }, { "62c3bc", 1, 3 }, { "63e6b0b4", 1, 4 }, { "64f0908591", 1, 5 }, { "80", 1, 1 }, { "83010203", 1, 4 }, { "8301820203820405", 1, 8 }, { "a0", 1, 1 },
        { "a201020304", 1, 5 }, { "a26161016162820203", 1, 9 }, { "826161a161626163", 1, 8 }, { "a56161614161626142616361436164614461656145", 1, 21 }, { "f4", 1, 1 }, { "f5", 1, 1 },
        { "f6", 1, 1 }, { "f7", 0, 0 }, { "f0", 0, 0 }, { "f8ff", 0, 0 }, { "f90000", 0, 0 }, { "fa47c35000", 0, 0 }, { "fb3ff199999999999a", 0, 0 }, { "c074323031332d30332d32315432303a30343a30305a", 0, 0 },
        { "c11a514b67b0", 0, 0 }, { "d82076687474703a2f2f7777772e6578616d706c652e636f6d", 0, 0 }, { "5f42010243030405ff", 0, 0 }, { "7f657374726561646d696e67ff", 0, 0 }, { "9fff", 0, 0 },
        { "bf61610161629f0203ffff", 0, 0 }, { "1800", 0, 0 }, { "190000", 0, 0 }, { "1a00000000", 0, 0 }, { "1b0000000000000000", 0, 0 }, { "1817", 0, 0 }, { "190017", 0, 0 },
        { "1901ff", 1, 3 }, { "1a0000ffff", 0, 0 }, { "1b00000000ffffffff", 0, 0 }, { "62c328", 0, 0 }, { "61ff", 0, 0 }, { "62eda080", 0, 0 }, { "63e08080", 0, 0 }, { "64f4908080", 0, 0 },
        { "a2616101616101", 0, 0 }, { "a1810102", 0, 0 }, { "a14001", 0, 0 }, { "5a0000ffff00", 0, 0 }, { "9b0000000000000005", 0, 0 }, { "1c", 0, 0 }, { "1d", 0, 0 }, { "1e", 0, 0 }, { "1f", 0, 0 }, { "ff", 0, 0 },
    };
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        size_t n, len = 0;
        const uint8_t* p = unhex(T[i].hex, &n);
        int rc = wak_cbor_item_len(p, n, 0, &len);
        FK_CHECK((rc == 0) == T[i].ok && (!T[i].ok || len == T[i].len), "CBOR %s: rc %d len %zu", T[i].hex, rc, len);
    }
    {
        size_t n, len = 0;
        const uint8_t* p = unhex("a201020304", &n);
        FK_CHECK(wak_cbor_item_len(p, n, WAK_CBOR_CANON, &len) == 0, "sorted map is canonical");
        p = unhex("a203040102", &n);
        FK_CHECK(wak_cbor_item_len(p, n, WAK_CBOR_CANON, &len) != 0, "unsorted map is not canonical");
        FK_CHECK(wak_cbor_item_len(p, n, 0, &len) == 0, "unsorted map is well-formed");
        p = unhex("a220010201", &n);
        FK_CHECK(wak_cbor_item_len(p, n, WAK_CBOR_CANON, &len) != 0, "major type 1 key sorts after major type 0 (here first: refused)");
        p = unhex("a201022001", &n);
        FK_CHECK(wak_cbor_item_len(p, n, WAK_CBOR_CANON, &len) == 0, "uint key before negative key is canonical");
    }
}

static void kat_der(void)
{
    static const struct { const char* hex; int ok; uint32_t tag; size_t vn; } T[] = {
        { "0500", 1, 5, 0 }, { "020101", 1, 2, 1 }, { "3003020100", 1, 16, 3 }, { "bf845800", 1, 600, 0 }, { "bf853e00", 1, 702, 0 }, { "a003020101", 1, 0, 3 },
        { "04810100", 0, 0, 0 }, { "048200", 0, 0, 0 }, { "0480", 0, 0, 0 }, { "04820100", 0, 0, 0 }, { "0481", 0, 0, 0 }, { "04050102", 0, 0, 0 }, { "bf8000", 0, 0, 0 }, { "bf1f1e00", 0, 0, 0 },
        { "bf8080808080", 0, 0, 0 }, { "04850000000001", 0, 0, 0 }, { "0400", 1, 4, 0 }, { "", 0, 0, 0 }, { "04", 0, 0, 0 },
    };
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        size_t n;
        const uint8_t* p = unhex(T[i].hex, &n);
        wak_tlv_t t;
        size_t used = wak_der_next(p, n, &t);
        FK_CHECK((used != 0) == T[i].ok && (!T[i].ok || (t.tag == T[i].tag && t.vn == T[i].vn)), "DER %s: used %zu tag %u vn %zu", T[i].hex, used, t.tag, t.vn);
    }
}

static void kat_client_origin(void)
{
    static const struct { const char* o; int ok; } O[] = {
        { "https://example.com", 1 }, { "https://a.b.example.com:8443", 1 }, { "http://localhost", 1 }, { "http://localhost:3000", 1 }, { "http://a.localhost", 1 }, { "android:apk-key-hash:abc_-9", 1 },
        { "http://example.com", 0 }, { "https://example.com:443", 0 }, { "http://localhost:80", 0 }, { "https://example.com/", 0 }, { "https://Example.com", 0 }, { "https://example.com:0", 0 },
        { "https://example.com:65536", 0 }, { "https://example.com:08", 0 }, { "https://1.2.3.4", 0 }, { "https://a..b", 0 }, { "https://-a.com", 0 }, { "https://a-.com", 0 }, { "https://", 0 },
        { "android:apk-key-hash:", 0 }, { "ftp://example.com", 0 }, { "", 0 }, { "https://exa mple.com", 0 }, { "https://user@example.com", 0 }, { "https://example.com.", 0 },
    };
    size_t i;
    for (i = 0; i < sizeof O / sizeof O[0]; i++)
        FK_CHECK(wak_origin_valid(O[i].o, strlen(O[i].o)) == O[i].ok, "origin %s", O[i].o);
    FK_CHECK(wak_origin_in_rp("https://example.com", "example.com") == 1, "same host");
    FK_CHECK(wak_origin_in_rp("https://a.example.com", "example.com") == 1, "subdomain");
    FK_CHECK(wak_origin_in_rp("https://badexample.com", "example.com") == 0, "suffix without a dot boundary");
    FK_CHECK(wak_origin_in_rp("https://example.com.evil.org", "example.com") == 0, "rp as a prefix");
    FK_CHECK(wak_origin_in_rp("android:apk-key-hash:x", "example.com") == 1, "android origins are exempt");
    FK_CHECK(wak_rpid_valid("example.com", 11) && wak_rpid_valid("localhost", 9) && !wak_rpid_valid("Example.com", 11) && !wak_rpid_valid("1.2.3.4", 7) && !wak_rpid_valid("a.", 2) && !wak_rpid_valid("", 0), "rpId rules");
}

static void oom_paths(void)
{
    static const char* json = "{\"type\":\"webauthn.get\",\"challenge\":\"AAAA\",\"origin\":\"https://example.com\"}";
    wak_client_t c;
    long k;
    for (k = 0; k < 3; k++) {
        int rc;
        wt_fail_at = k;
        wt_count = 0;
        rc = wak_client_parse((const uint8_t*)json, strlen(json), &c);
        if (wt_count > k) {
            FK_CHECK(rc == WAK_E_NOMEM, "client parse with allocation %ld failing: %d", k, rc);
            FK_CHECK(c.arena == NULL, "no arena kept after NOMEM");
        } else {
            FK_CHECK(rc == 0, "client parse unaffected by a later allocation failure");
            wak_client_free(&c);
        }
    }
    wt_fail_at = -1;
    {
        wak_policy_t pol;
        uint8_t ad[37] = { 0 }, cdh[32] = { 0 }, sig[8] = { 1 };
        memset(&pol, 0, sizeof pol);
        pol.ops = &wm_ops;
        wt_fail_at = 0;
        wt_count = 0;
        FK_CHECK(wak_att_signed(&pol, WAK_ALG_ES256, ad, 4, ad, sizeof ad, cdh, sig, sizeof sig) == WAK_E_NOMEM, "signed-data buffer allocation failure");
        wt_fail_at = -1;
        FK_CHECK(wak_att_signed(&pol, WAK_ALG_ES256, ad, 4, ad, sizeof ad, cdh, sig, sizeof sig) == WAK_OK, "stub verify accepts");
    }
}

static void loops(void)
{
    static const char* const names[] = { "cbor_raw", "cbor_tree", "cose", "authdata", "client", "cert", "registration" };
    unsigned op;
    for (op = 0; op < 7; op++) {
        fk_rng_t r = fk_stream(names[op]);
        unsigned long it, iters = fk_iters(op == 5 ? 4000 : 6000);
        for (it = 0; it < iters; it++) {
            size_t n = 1 + fk_size(&r, op == 0 || op == 5 ? 300 : 4000);
            uint8_t* buf = (uint8_t*)malloc(n + 1);
            if (!buf)
                abort();
            buf[0] = (uint8_t)op;
            if (op == 0 && fk_chance(&r, 70)) {
                size_t i;
                for (i = 1; i < n; i++)
                    buf[i] = (uint8_t)(fk_chance(&r, 60) ? (uint8_t[]){ 0x00, 0x01, 0x20, 0x40, 0x60, 0x80, 0xa0, 0xf4, 0x18, 0x41, 0x61, 0x81, 0xa1 }[fk_below(&r, 13)] : fk_below(&r, 256));
            } else {
                fk_bytes(&r, buf + 1, n - 1);
            }
            wm_run(buf, n);
            free(buf);
        }
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    fk_init("test_webauthn_core");
    kat_cbor();
    kat_der();
    kat_client_origin();
    oom_paths();
    loops();
    return fk_done("test_webauthn_core");
}
