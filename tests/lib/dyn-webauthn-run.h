#ifndef DYN_WEBAUTHN_RUN_H
#define DYN_WEBAUTHN_RUN_H

#include <stdio.h>

#include "dyn-webauthn-model.h"

static int wm_stub_verify(void* u, const uint8_t* s, size_t sn, int sig, int hash, const uint8_t* m, size_t mn, const uint8_t* g, size_t gn)
{
    (void)u; (void)s; (void)sn; (void)sig; (void)hash; (void)m; (void)mn; (void)g; (void)gn;
    return 1;
}

static int wm_stub_key(void* u, const uint8_t* s, size_t n)
{
    (void)u; (void)s; (void)n;
    return 1;
}

static int wm_stub_chain(void* u, const uint8_t* const* c, const size_t* cl, size_t cn, const uint8_t* const* r, const size_t* rl, size_t rn, int64_t at)
{
    (void)u; (void)c; (void)cl; (void)cn; (void)r; (void)rl; (void)rn; (void)at;
    return 1;
}

static const wak_ops_t wm_ops = { NULL, wm_stub_verify, wm_stub_key, wm_stub_chain };

static void wm_b64(const uint8_t* p, size_t n, char* out)
{
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    uint32_t acc = 0;
    int bits = 0;
    size_t i, o = 0;
    for (i = 0; i < n; i++) {
        acc = (acc << 8) | p[i];
        bits += 8;
        while (bits >= 6) {
            out[o++] = T[(acc >> (bits - 6)) & 63u];
            bits -= 6;
        }
    }
    if (bits)
        out[o++] = T[(acc << (6 - bits)) & 63u];
    out[o] = 0;
}

static void wm_gen(wm_in_t* in, wm_buf_t* b, int depth)
{
    unsigned k = wm_u8(in) % (depth >= 4 ? 5u : 8u), n, i;
    uint8_t tmp[40];
    switch (k) {
    case 0:
        wm_head(b, 0, (uint64_t)wm_below(in, 70000) * ((wm_u8(in) & 1) ? 100000u : 1u));
        break;
    case 1:
        wm_head(b, 1, wm_below(in, 300));
        break;
    case 2:
        n = wm_u8(in) % 30;
        for (i = 0; i < n; i++)
            tmp[i] = wm_u8(in);
        wm_bytes(b, tmp, n);
        break;
    case 3:
        n = wm_u8(in) % 30;
        for (i = 0; i < n; i++)
            tmp[i] = (uint8_t)('a' + wm_u8(in) % 26);
        wm_head(b, 3, n);
        wm_put(b, tmp, n);
        break;
    case 4:
        wm_putc(b, 0xf4 + (int)(wm_u8(in) % 3));
        break;
    case 5:
    case 7:
        n = wm_u8(in) % 4;
        wm_head(b, 4, n);
        for (i = 0; i < n; i++)
            wm_gen(in, b, depth + 1);
        break;
    default:
        n = wm_u8(in) % 4;
        wm_head(b, 5, n);
        for (i = 0; i < n; i++) {
            wm_head(b, 0, i);
            wm_gen(in, b, depth + 1);
        }
        break;
    }
}

static void wm_op_cbor_raw(wm_in_t* in)
{
    int canon = wm_u8(in) & 1;
    const uint8_t* p = in->p + in->i;
    size_t n = in->n - in->i, len = 0, items = 0;
    long m = wm_cbor_end(p, n, 0, 0, canon, &items);
    int rc = wak_cbor_item_len(p, n, canon ? WAK_CBOR_CANON : 0, &len);
    if (m < 0)
        WM_CHECK(rc != 0, "core accepted CBOR the model rejects (canon %d, %zu bytes)", canon, n);
    else
        WM_CHECK(rc == 0 && len == (size_t)m, "core rc %d len %zu, model len %ld", rc, len, m);
}

static void wm_op_cbor_tree(wm_in_t* in)
{
    wm_buf_t b = { NULL, 0, 0 };
    size_t len = 0, items = 0, pos;
    long m;
    int rc;
    wm_gen(in, &b, 0);
    rc = wak_cbor_item_len(b.p, b.n, WAK_CBOR_CANON, &len);
    WM_CHECK(rc == 0 && len == b.n, "valid generated tree refused: rc %d len %zu of %zu", rc, len, b.n);
    pos = wm_below(in, (uint32_t)b.n);
    b.p[pos] ^= (uint8_t)(1u << (wm_u8(in) & 7));
    items = 0;
    m = wm_cbor_end(b.p, b.n, 0, 0, 0, &items);
    rc = wak_cbor_item_len(b.p, b.n, 0, &len);
    if (m < 0)
        WM_CHECK(rc != 0, "mutated tree: core accepted what the model rejects");
    else
        WM_CHECK(rc == 0 && len == (size_t)m, "mutated tree: lengths differ");
    free(b.p);
}

static void wm_op_cose(wm_in_t* in)
{
    static const struct { int alg, kty, coord; } T[] = { { -7, 2, 32 }, { -35, 2, 48 }, { -36, 2, 66 }, { -8, 1, 32 }, { -257, 3, 0 }, { -258, 3, 0 }, { -259, 3, 0 },
        { -37, 3, 0 }, { -38, 3, 0 }, { -39, 3, 0 }, { -65535, 3, 0 }, { -48, 7, 1312 }, { -49, 7, 1952 }, { -50, 7, 2592 }, { -9, 2, 32 } };
    unsigned idx = wm_below(in, 15), i;
    int alg = T[idx].alg, kty = T[idx].kty, known = idx < 14, ok;
    wm_buf_t b = { NULL, 0, 0 };
    uint8_t fa[1100], fb[1100];
    size_t la = 0, lb = 0, want_a = 0, want_b = 0;
    int has_a = 1, has_b = 1, has_crv = 1, crv = 0, want_crv = 0, priv = 0, nent = 0;
    wak_key_t k;
    int rc;
    if (wm_u8(in) % 8 == 0)
        kty = (int[]){ 1, 2, 3, 7 }[wm_u8(in) % 4];
    if (kty == 2) {
        want_crv = alg == -7 ? 1 : alg == -35 ? 2 : 3;
        want_a = want_b = (size_t)T[idx].coord;
    } else if (kty == 1) {
        want_crv = 6;
        want_a = 32;
    } else if (kty == 7) {
        want_a = (size_t)T[idx].coord;
    }
    crv = want_crv;
    la = want_a;
    lb = want_b;
    if (kty == 3) {
        unsigned pick = wm_u8(in) % 4;
        la = pick == 0 ? 256 : pick == 1 ? 1024 : pick == 2 ? 257 : 256 + wm_below(in, 769);
        lb = 1 + wm_u8(in) % 4;
    }
    for (i = 0; i < 6; i++) {
        unsigned m = wm_u8(in) % 12, which = i % 4;
        if (m > 2)
            continue;
        if (which == 0)
            la = m == 0 ? la - 1 : m == 1 ? la + 1 : la;
        else if (which == 1)
            lb = m == 0 ? lb - 1 : m == 1 ? lb + 1 : lb;
        else if (which == 2)
            crv = m == 2 ? (int)(wm_u8(in) % 8) : crv;
        else
            priv = 1;
    }
    if (la > 1090)
        la = 1090;
    if (lb > 1090)
        lb = 1090;
    {
        unsigned sa = wm_u8(in), sb = wm_u8(in);
        for (i = 0; i < 1100; i++) {
            fa[i] = (uint8_t)(1 + (sa * 31 + i * 7) % 250);
            fb[i] = (uint8_t)(1 + (sb * 29 + i * 11) % 250);
        }
    }
    has_a = wm_u8(in) % 12 != 0;
    has_b = wm_u8(in) % 12 != 0;
    has_crv = wm_u8(in) % 12 != 0;
    if (kty == 3) {
        if (wm_u8(in) % 10 == 0)
            fa[0] = 0;
        if (lb > 0 && wm_u8(in) % 10 == 0)
            fb[0] = 0;
        if (lb > 0 && wm_u8(in) % 5 == 0)
            fb[lb - 1] &= 0xfe;
        if (lb == 1 && wm_u8(in) % 3 == 0)
            fb[0] = (uint8_t)(1 + wm_u8(in) % 3);
    }
    nent = 2;
    wm_head(&b, 5, 0);
    wm_head(&b, 0, 1);
    wm_head(&b, 0, (uint64_t)kty);
    wm_head(&b, 0, 3);
    wm_head(&b, 1, (uint64_t)(-1 - alg));
    if (kty == 2 || kty == 1) {
        if (has_crv) {
            wm_head(&b, 1, 0);
            wm_head(&b, 0, (uint64_t)crv);
            nent++;
        }
        if (has_a) {
            wm_head(&b, 1, 1);
            wm_bytes(&b, fa, la);
            nent++;
        }
        if (kty == 2 && has_b) {
            wm_head(&b, 1, 2);
            wm_bytes(&b, fb, lb);
            nent++;
        }
        if (priv) {
            wm_head(&b, 1, 3);
            wm_bytes(&b, fb, 32);
            nent++;
        }
    } else if (kty == 3) {
        if (has_a) {
            wm_head(&b, 1, 0);
            wm_bytes(&b, fa, la);
            nent++;
        }
        if (has_b) {
            wm_head(&b, 1, 1);
            wm_bytes(&b, fb, lb);
            nent++;
        }
        if (priv) {
            wm_head(&b, 1, 2 + wm_u8(in) % 6);
            wm_bytes(&b, fb, 32);
            nent++;
        }
    } else {
        if (has_a) {
            wm_head(&b, 1, 0);
            wm_bytes(&b, fa, la);
            nent++;
        }
        if (priv) {
            wm_head(&b, 1, 1);
            wm_bytes(&b, fb, 32);
            nent++;
        }
    }
    b.p[0] = (uint8_t)(0xa0 | nent);
    ok = known && (int)kty == T[idx].kty;
    if (ok && kty == 2)
        ok = has_crv && crv == want_crv && has_a && has_b && la == want_a && lb == want_b && !priv;
    else if (ok && kty == 1)
        ok = has_crv && crv == 6 && has_a && la == 32 && !priv;
    else if (ok && kty == 3)
        ok = has_a && has_b && la >= 256 && la <= 1024 && fa[0] != 0 && !(la == 256 && fa[0] < 0x80) && lb >= 1 && lb <= 4 && fb[0] != 0 && (fb[lb - 1] & 1) && !(lb == 1 && fb[0] < 3) && !priv;
    else if (ok && kty == 7)
        ok = has_a && la == want_a && !priv;
    rc = wak_cose_parse(b.p, b.n, &k);
    WM_CHECK((rc == 0) == (ok != 0), "COSE alg %d kty %d: core rc %d, model ok %d", alg, kty, rc, ok);
    if (rc == 0) {
        uint8_t spki[WAK_SPKI_MAX];
        size_t sn = 0;
        WM_CHECK(wak_cose_spki(&k, spki, sizeof spki, &sn) == 0 && sn > 20 && spki[0] == 0x30, "spki");
        if (kty == 2) {
            size_t c = want_a;
            WM_CHECK(spki[sn - 1 - 2 * c] == 4 && !memcmp(spki + sn - 2 * c, fa, 0) && !memcmp(spki + sn - 2 * c, k.x, c) && !memcmp(spki + sn - c, k.y, c), "EC point layout");
            WM_CHECK(!memcmp(k.x, fa, c) && !memcmp(k.y, fb, c), "EC coordinates");
        } else if (kty == 1) {
            WM_CHECK(!memcmp(spki + sn - 32, fa, 32), "Ed25519 key position");
        } else if (kty == 7) {
            WM_CHECK(!memcmp(spki + sn - want_a, fa, want_a), "ML-DSA key position");
        } else {
            WM_CHECK(k.nl == la && !memcmp(k.n, fa, la) && k.el == lb && !memcmp(k.e, fb, lb), "RSA fields");
        }
    }
    free(b.p);
}

typedef struct {
    int err;
} wm_exp_t;

static void wm_op_authdata(wm_in_t* in)
{
    wm_buf_t b = { NULL, 0, 0 };
    uint8_t rp[32], aaguid[16], cred[1100], cose[80];
    unsigned flags = wm_u8(in), mode = wm_u8(in) % 12, i;
    int want_att = wm_u8(in) & 1, expect = WAK_OK;
    size_t idlen = 0, cose_n = 0, ext_n = 0;
    uint32_t sc = ((uint32_t)wm_u8(in) << 24) | ((uint32_t)wm_u8(in) << 16) | ((uint32_t)wm_u8(in) << 8) | wm_u8(in);
    wm_buf_t cb = { NULL, 0, 0 }, eb = { NULL, 0, 0 };
    wak_authdata_t ad;
    int rc;
    {
        unsigned s1 = wm_u8(in), s2 = wm_u8(in), s3 = wm_u8(in);
        for (i = 0; i < 32; i++)
            rp[i] = (uint8_t)(i * 7 + s1);
        for (i = 0; i < 16; i++)
            aaguid[i] = (uint8_t)(s2 + i);
        for (i = 0; i < sizeof cred; i++)
            cred[i] = (uint8_t)(s3 * 13 + i * 5);
    }
    if (mode == 0 || mode == 1)
        flags &= ~(unsigned)WAK_FLAG_RFU;
    if (mode == 2)
        flags = (flags & ~(unsigned)WAK_FLAG_RFU) | WAK_FLAG_AT;
    if (mode == 3)
        flags = (flags & ~(unsigned)(WAK_FLAG_RFU | WAK_FLAG_AT));
    wm_head(&cb, 5, 2);
    wm_head(&cb, 0, 1);
    wm_head(&cb, 0, 2);
    wm_head(&cb, 0, 3);
    wm_head(&cb, 1, 6);
    memcpy(cose, cb.p, cb.n);
    cose_n = cb.n;
    wm_head(&eb, 5, 1);
    wm_text(&eb, "k");
    wm_head(&eb, 0, 7);
    ext_n = eb.n;
    wm_put(&b, rp, 32);
    wm_putc(&b, (int)flags);
    for (i = 0; i < 4; i++)
        wm_putc(&b, (int)((sc >> (24 - 8 * i)) & 0xff));
    if (flags & WAK_FLAG_AT) {
        idlen = mode == 4 ? 0 : mode == 5 ? 1024 : mode == 6 ? 1023 : 1 + wm_below(in, 40);
        wm_put(&b, aaguid, 16);
        wm_putc(&b, (int)(idlen >> 8));
        wm_putc(&b, (int)(idlen & 255));
        wm_put(&b, cred, mode == 7 ? idlen / 2 : idlen);
        if (mode != 8)
            wm_put(&b, cose, cose_n);
        if (mode == 9)
            wm_putc(&b, 0xf4);
    }
    if (flags & WAK_FLAG_ED) {
        if (mode != 10)
            wm_put(&b, eb.p, ext_n);
        else
            wm_putc(&b, 0x01);
    } else if (mode == 11) {
        wm_putc(&b, 0x00);
    }
    if (flags & WAK_FLAG_RFU)
        expect = WAK_E_AUTHDATA;
    else if (!!(flags & WAK_FLAG_AT) != want_att)
        expect = WAK_E_AUTHDATA;
    else if (flags & WAK_FLAG_AT) {
        size_t have = b.n - 37 - 18;
        if (idlen == 0 || idlen > 1023)
            expect = WAK_E_CRED_ID;
        else if (mode == 7 && have < idlen)
            expect = WAK_E_COSE;
        else if (mode == 8)
            expect = (flags & WAK_FLAG_ED) && mode != 10 ? WAK_E_COSE : WAK_E_COSE;
        else if (mode == 9)
            expect = (flags & WAK_FLAG_ED) ? WAK_E_EXT : WAK_E_AUTHDATA;
        else if ((flags & WAK_FLAG_ED) && mode == 10)
            expect = WAK_E_EXT;
        else if (!(flags & WAK_FLAG_ED) && mode == 11)
            expect = WAK_E_AUTHDATA;
    } else {
        if ((flags & WAK_FLAG_ED) && mode == 10)
            expect = WAK_E_EXT;
        else if (!(flags & WAK_FLAG_ED) && mode == 11)
            expect = WAK_E_AUTHDATA;
    }
    if (mode == 7 && (flags & WAK_FLAG_AT) && idlen > 0 && idlen <= 1023) {
        free(cb.p);
        free(eb.p);
        rc = wak_authdata_parse(b.p, b.n, want_att, &ad);
        WM_CHECK(rc != 0, "truncated credential id accepted");
        free(b.p);
        return;
    }
    rc = wak_authdata_parse(b.p, b.n, want_att, &ad);
    WM_CHECK(rc == expect || (expect != WAK_OK && rc != 0 && (mode == 7 || mode == 8 || mode == 9)), "authData mode %u flags %02x want_att %d: core %d, model %d", mode, flags, want_att, rc, expect);
    if (rc == 0) {
        WM_CHECK(ad.flags == flags && ad.sign_count == sc && ad.rp_id_hash == b.p, "authData header");
        if (flags & WAK_FLAG_AT)
            WM_CHECK(ad.cred_id_n == idlen && !memcmp(ad.cred_id, cred, idlen) && !memcmp(ad.aaguid, aaguid, 16) && ad.cose_n == cose_n, "attested data");
        if (flags & WAK_FLAG_ED)
            WM_CHECK(ad.ext_n == ext_n && !memcmp(ad.ext, eb.p, ext_n), "extensions");
    }
    free(cb.p);
    free(eb.p);
    free(b.p);
}

static void wm_json_member(wm_in_t* in, wm_buf_t* b, const char* name, const char* quoted_value, int raw_value)
{
    unsigned ws = wm_u8(in) % 3;
    wm_putc(b, '"');
    if (!strcmp(name, "type") && wm_u8(in) % 6 == 0) {
        wm_put(b, "t\\u0079pe", 9);
    } else {
        wm_put(b, name, strlen(name));
    }
    wm_putc(b, '"');
    if (ws)
        wm_put(b, " \t\n", ws);
    wm_putc(b, ':');
    if (ws)
        wm_put(b, " ", 1);
    if (raw_value)
        wm_put(b, quoted_value, strlen(quoted_value));
    else {
        wm_putc(b, '"');
        wm_put(b, quoted_value, strlen(quoted_value));
        wm_putc(b, '"');
    }
}

static void wm_op_client(wm_in_t* in)
{
    static const char* const ESC[] = { "a", "b", "\\u0063", "\\\"", "\\\\", "\\/", "\xc3\xa9", "\\ud83d\\ude00", "\\n", "-", "_" };
    static const char* const DEC[] = { "a", "b", "c", "\"", "\\", "/", "\xc3\xa9", "\xf0\x9f\x98\x80", "\n", "-", "_" };
    char enc[4][160], dec[4][96];
    static const char* const NAMES[5] = { "type", "challenge", "origin", "topOrigin", "crossOrigin" };
    int present[5], dup[5], i, order[6], k, expect_ok = 1, cross_kind = wm_u8(in) % 4;
    wm_buf_t b = { NULL, 0, 0 };
    wak_client_t c;
    int rc;
    size_t extra_at = wm_u8(in) % 6;
    for (i = 0; i < 4; i++) {
        unsigned n = wm_u8(in) % 7, t;
        enc[i][0] = 0;
        dec[i][0] = 0;
        for (t = 0; t < n; t++) {
            unsigned e = wm_u8(in) % 11;
            strcat(enc[i], ESC[e]);
            strcat(dec[i], DEC[e]);
        }
        present[i] = (i < 3) ? (wm_u8(in) % 10 != 0) : (wm_u8(in) % 2);
        dup[i] = wm_u8(in) % 14 == 0;
    }
    present[4] = cross_kind != 0;
    dup[4] = wm_u8(in) % 14 == 0;
    for (i = 0; i < 6; i++)
        order[i] = i;
    for (i = 5; i > 0; i--) {
        int j = (int)(wm_u8(in) % (unsigned)(i + 1)), tmp = order[i];
        order[i] = order[j];
        order[j] = tmp;
    }
    wm_putc(&b, '{');
    {
        int first = 1;
        for (k = 0; k < 6; k++) {
            int id = order[k], rep;
            if (id == 5) {
                const char* extra[] = { "1", "-0.5e+3", "[1,{\"a\":[null,true,false]},\"s\"]", "{\"x\":{\"y\":{}}}", "\"\\u00e9\"", "null" };
                if (!first)
                    wm_putc(&b, ',');
                first = 0;
                wm_json_member(in, &b, "extra", extra[extra_at], 1);
                continue;
            }
            if (!present[id])
                continue;
            for (rep = 0; rep < (dup[id] ? 2 : 1); rep++) {
                if (!first)
                    wm_putc(&b, ',');
                first = 0;
                if (id == 4)
                    wm_json_member(in, &b, "crossOrigin", cross_kind == 1 ? "true" : cross_kind == 2 ? "false" : "1", 1);
                else
                    wm_json_member(in, &b, NAMES[id], enc[id], 0);
            }
        }
    }
    wm_putc(&b, '}');
    for (i = 0; i < 5; i++)
        if (dup[i] && present[i])
            expect_ok = 0;
    if (!present[0] || !present[1] || !present[2] || (present[4] && cross_kind == 3))
        expect_ok = 0;
    rc = wak_client_parse(b.p, b.n, &c);
    WM_CHECK((rc == 0) == (expect_ok != 0), "clientData: core rc %d, model ok %d for %.*s", rc, expect_ok, (int)b.n, b.p);
    if (rc == 0) {
        WM_CHECK(!strcmp(c.type, dec[0]) && !strcmp(c.challenge, dec[1]) && !strcmp(c.origin, dec[2]), "decoded strings");
        WM_CHECK((c.top_origin != NULL) == (present[3] != 0) && (!c.top_origin || !strcmp(c.top_origin, dec[3])), "topOrigin");
        WM_CHECK(c.has_cross == present[4] && c.cross == (cross_kind == 1), "crossOrigin");
        wak_client_free(&c);
    }
    if (wm_u8(in) % 3 == 0 && b.n > 0) {
        size_t at = wm_below(in, (uint32_t)b.n);
        int valid, cr;
        b.p[at] = (uint8_t)(b.p[at] ^ (1u << (wm_u8(in) & 7)));
        if (wm_u8(in) % 4 == 0)
            b.n = at;
        cr = wak_client_parse(b.p, b.n, &c);
        valid = wm_utf8(b.p, b.n) && wm_json_valid(b.p, b.n);
        if (cr == 0) {
            WM_CHECK(valid, "core accepted JSON the model rejects: %.*s", (int)b.n, b.p);
            wak_client_free(&c);
        }
        if (!valid)
            WM_CHECK(cr != 0, "core accepted invalid JSON %.*s", (int)b.n, b.p);
    }
    free(b.p);
}

static const char wm_cert_hex[] = "308201a63082014ca0030201020204050d84c7300a06082a8648ce3d0403023038310b300906035504060c02555331123010060355040a0c095465737420526f6f743115301306035504030c0c5465737420526f6f74204341301e170d3230303130313030303030305a170d3430303130313030303030305a3049310b300906035504060c025553310a3008060355040a0c015431223020060355040b0c1941757468656e74696361746f72204174746573746174696f6e310a300806035504030c014c3059301306072a8648ce3d020106082a8648ce3d0301070342000409d5beab10100da73e5c15fe04d7ee7ba236d106ef4b48143ae8e9eca2e24fc29445f3804153c91374b002fac9393e826e2c58e1ae0c1bb57423f980a5cf2ec4a3333031300c0603551d130101ff040230003021060b2b0601040182e51c01010404120410a0a1a2a3a4a5a6a7a8a9aaabacadaeaf300a06082a8648ce3d0403020348003045022074f05e9a1a40d319b52ae7903478f7f5b99051d559ac51750cb4f97bfb9b56cc022100cc4ffec7ff7a3f9461cb364b9d92f229a1f3f3427145599ca3cd4f74107be4ee";

static size_t wm_cert_bytes(uint8_t* out)
{
    size_t i, n = (sizeof wm_cert_hex - 1) / 2;
    for (i = 0; i < n; i++) {
        unsigned v = 0;
        sscanf(wm_cert_hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void wm_op_cert(wm_in_t* in)
{
    wak_cert_t c;
    uint8_t own[512];
    const uint8_t* p = in->p + in->i;
    size_t n = in->n - in->i;
    unsigned mode = wm_u8(in) % 3;
    if (mode != 0) {
        unsigned edits = wm_u8(in) % 4, e;
        n = wm_cert_bytes(own);
        for (e = 0; e < edits; e++) {
            size_t at = wm_below(in, (uint32_t)n);
            own[at] ^= (uint8_t)(wm_u8(in) | 1u);
        }
        if (mode == 2 && wm_u8(in) % 2)
            n -= 1 + wm_below(in, (uint32_t)n - 1);
        p = own;
        if (edits == 0 && mode == 1) {
            WM_CHECK(wak_cert_parse(p, n, &c) == 0 && c.version == 3 && c.has_aaguid && c.aaguid_n >= 16 && !c.bc_ca && c.spki_n == 91, "the unmutated certificate parses with its known fields");
        }
    } else {
        p = in->p + in->i;
        n = in->n - in->i;
    }
    if (wak_cert_parse(p, n, &c) == 0) {
        WM_CHECK(c.spki >= p && c.spki + c.spki_n <= p + n && c.spki_n >= 2, "spki outside the input");
        WM_CHECK(c.subject >= p && c.subject + c.subject_n <= p + n, "subject outside the input");
        WM_CHECK(!c.has_aaguid || (c.aaguid >= p && c.aaguid + 16 <= p + n), "aaguid outside the input");
        WM_CHECK(c.version >= 1 && c.version <= 3, "version");
    }
}

static void wm_op_registration(wm_in_t* in)
{
    static const char* const FORMATS[] = { "none", "packed", "tpm" };
    unsigned fault = wm_u8(in) % 19;
    uint8_t challenge[32], hash[32], aaguid[16], cred[64], x[32], y[32];
    char b64[64], cd[512];
    wm_buf_t ad = { NULL, 0, 0 }, ao = { NULL, 0, 0 };
    const char* type = "webauthn.create";
    const char* origin = "https://example.com";
    const char* fmt = "none";
    const char* const origins[1] = { "https://example.com" };
    unsigned flags = 0x45, policy = 0, formats = WAK_FMT_ALL;
    size_t idlen = 16 + wm_u8(in) % 40, i;
    int expect = WAK_OK, rc, stmt_n = 0, cross = 0;
    int32_t algs[1] = { WAK_ALG_EDDSA };
    size_t nalgs = 0;
    wak_policy_t pol;
    static wak_reg_t out;
    wm_buf_t cose = { NULL, 0, 0 };
    char chal_in_cd[64];
    {
        unsigned s1 = wm_u8(in), s2 = wm_u8(in), s3 = wm_u8(in), s4 = wm_u8(in), s5 = wm_u8(in);
        for (i = 0; i < 32; i++) {
            challenge[i] = (uint8_t)(s1 + i * 3);
            x[i] = (uint8_t)(s2 * 5 + i);
            y[i] = (uint8_t)(s3 * 7 + i * 2);
        }
        for (i = 0; i < 16; i++)
            aaguid[i] = (uint8_t)(s4 + i);
        for (i = 0; i < 64; i++)
            cred[i] = (uint8_t)(s5 * 3 + i);
    }
    dyn_hash_oneshot(dyn_hash_algo_by_id(DYN_HASH_SHA256), (const uint8_t*)"example.com", 11, hash);
    wm_b64(challenge, 32, chal_in_cd);
    switch (fault) {
    case 1: type = "webauthn.get"; expect = WAK_E_TYPE; break;
    case 2: chal_in_cd[3] = chal_in_cd[3] == 'A' ? 'B' : 'A'; expect = WAK_E_CHALLENGE; break;
    case 3: origin = "https://example.org"; expect = WAK_E_ORIGIN; break;
    case 4: cross = 1; expect = WAK_E_CROSS_ORIGIN; break;
    case 5: hash[wm_u8(in) % 32] ^= 1; expect = WAK_E_RPID; break;
    case 6: flags = 0x44; expect = WAK_E_UP; break;
    case 7: policy |= WAK_POL_REQUIRE_UV; flags = 0x41; expect = WAK_E_UV; break;
    case 8: flags = 0x55; expect = WAK_E_BE_BS; break;
    case 9: fmt = "unknown"; expect = WAK_E_FORMAT; break;
    case 10: stmt_n = 1; expect = WAK_E_ATT_STMT; break;
    case 11: nalgs = 1; expect = WAK_E_ALG; break;
    case 12: idlen = 0; expect = WAK_E_CRED_ID; break;
    case 13: policy |= WAK_POL_REQUIRE_TRUSTED; expect = WAK_E_ATT_TRUST; break;
    case 14: formats = WAK_FMT_PACKED | WAK_FMT_TPM; expect = WAK_E_FORMAT; break;
    case 15: flags = 0x47; expect = WAK_E_AUTHDATA; break;
    case 16: flags = 0x4d; policy |= WAK_POL_FORBID_BE; expect = WAK_E_BE_BS; break;
    case 17: flags = 0x45; policy |= WAK_POL_REQUIRE_BE; expect = WAK_E_BE_BS; break;
    default: fmt = FORMATS[0]; break;
    }
    wm_b64(challenge, 32, b64);
    snprintf(cd, sizeof cd, "{\"type\":\"%s\",\"challenge\":\"%s\",\"origin\":\"%s\"%s}", type, fault == 2 ? chal_in_cd : b64, origin, cross ? ",\"crossOrigin\":true" : "");
    wm_head(&cose, 5, 5);
    wm_head(&cose, 0, 1);
    wm_head(&cose, 0, 2);
    wm_head(&cose, 0, 3);
    wm_head(&cose, 1, 6);
    wm_head(&cose, 1, 0);
    wm_head(&cose, 0, 1);
    wm_head(&cose, 1, 1);
    wm_bytes(&cose, x, 32);
    wm_head(&cose, 1, 2);
    wm_bytes(&cose, y, 32);
    wm_put(&ad, hash, 32);
    wm_putc(&ad, (int)flags);
    wm_put(&ad, "\0\0\0\1", 4);
    wm_put(&ad, aaguid, 16);
    wm_putc(&ad, (int)(idlen >> 8));
    wm_putc(&ad, (int)(idlen & 255));
    wm_put(&ad, cred, idlen);
    wm_put(&ad, cose.p, cose.n);
    wm_head(&ao, 5, 3);
    wm_text(&ao, "fmt");
    wm_text(&ao, fmt);
    wm_text(&ao, "attStmt");
    if (stmt_n) {
        wm_head(&ao, 5, 1);
        wm_text(&ao, "a");
        wm_head(&ao, 0, 1);
    } else {
        wm_head(&ao, 5, 0);
    }
    wm_text(&ao, "authData");
    wm_bytes(&ao, ad.p, ad.n);
    if (fault == 18) {
        wm_putc(&ao, 0);
        expect = WAK_E_CBOR;
    }
    memset(&pol, 0, sizeof pol);
    pol.client_json = (const uint8_t*)cd;
    pol.client_json_n = strlen(cd);
    pol.challenge = challenge;
    pol.challenge_n = 32;
    pol.origins = origins;
    pol.norigins = 1;
    pol.rp_id = "example.com";
    pol.policy = policy;
    pol.algs = algs;
    pol.nalgs = nalgs;
    pol.formats = formats;
    pol.ops = &wm_ops;
    pol.now_sec = 1700000000;
    rc = wak_verify_registration(&pol, ao.p, ao.n, &out);
    WM_CHECK(rc == expect, "registration fault %u: core %s (%d), model %s (%d)", fault, wak_err_name(rc), rc, wak_err_name(expect), expect);
    if (rc == 0)
        WM_CHECK(out.ad.cred_id_n == idlen && !memcmp(out.ad.cred_id, cred, idlen) && out.att_type == WAK_ATT_NONE && out.fmt == WAK_FMT_NONE, "registration result");
    free(cose.p);
    free(ad.p);
    free(ao.p);
}

static void wm_run(const uint8_t* d, size_t n)
{
    wm_in_t in = { d, n, 0 };
    switch (wm_u8(&in) % 7) {
    case 0: wm_op_cbor_raw(&in); break;
    case 1: wm_op_cbor_tree(&in); break;
    case 2: wm_op_cose(&in); break;
    case 3: wm_op_authdata(&in); break;
    case 4: wm_op_client(&in); break;
    case 5: wm_op_cert(&in); break;
    default: wm_op_registration(&in); break;
    }
}

#endif
