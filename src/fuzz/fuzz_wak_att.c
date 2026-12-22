#include "core/dyn-webauthnk.h"
#include "core/dyn-hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define CHECK(c) ((c) ? (void)0 : fz_die(__LINE__))

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_wak_att: oracle failed at line %d\n", line);
    abort();
}

typedef struct {
    uint8_t p[2048];
    size_t n;
} buf_t;

static void put(buf_t* b, const void* v, size_t n)
{
    CHECK(n <= sizeof b->p - b->n);
    if (n)
        memcpy(b->p + b->n, v, n);
    b->n += n;
}

static void be(buf_t* b, uint64_t v, size_t k)
{
    while (k--) {
        uint8_t c = (uint8_t)(v >> (8 * k));
        put(b, &c, 1);
    }
}

static void der(buf_t* b, uint32_t tag, const void* v, size_t n)
{
    be(b, tag, tag > 0xFFFFu ? 3 : tag > 0xFFu ? 2 : 1);
    if (n < 128) {
        be(b, n, 1);
    } else {
        be(b, n < 256 ? 0x81 : 0x82, 1);
        be(b, n, n < 256 ? 1 : 2);
    }
    put(b, v, n);
}

static void wrap(buf_t* out, uint32_t tag, const buf_t* in) { der(out, tag, in->p, in->n); }

static void extension(buf_t* exts, const char* oid, size_t oidn, int critical, const buf_t* val)
{
    buf_t e = { { 0 }, 0 };
    static const uint8_t yes = 0xFF;
    der(&e, 0x06, oid, oidn);
    if (critical)
        der(&e, 0x01, &yes, 1);
    wrap(&e, 0x04, val);
    wrap(exts, 0x30, &e);
}

static void certificate(buf_t* cert, const buf_t* subject, const buf_t* spki_body, const buf_t* exts)
{
    buf_t tbs = { { 0 }, 0 }, v = { { 0 }, 0 }, seq = { { 0 }, 0 };
    static const uint8_t two = 2, one = 1;
    der(&v, 0x02, &two, 1);
    wrap(&tbs, 0xA0, &v);
    der(&tbs, 0x02, &one, 1);
    der(&tbs, 0x30, NULL, 0);
    der(&tbs, 0x30, NULL, 0);
    der(&tbs, 0x30, NULL, 0);
    wrap(&tbs, 0x30, subject);
    wrap(&tbs, 0x30, spki_body);
    wrap(&seq, 0x30, exts);
    wrap(&tbs, 0xA3, &seq);
    seq.n = 0;
    wrap(&seq, 0x30, &tbs);
    wrap(cert, 0x30, &seq);
}

static int verify_says;
static uint8_t seen_msg[256];
static size_t seen_n;

static int stub_verify(void* u, const uint8_t* spki, size_t spkin, int sig, int hash,
    const uint8_t* msg, size_t msgn, const uint8_t* sigb, size_t sign)
{
    (void)u;
    (void)spki;
    (void)spkin;
    (void)sig;
    (void)hash;
    (void)sigb;
    (void)sign;
    seen_n = msgn <= sizeof seen_msg ? msgn : 0;
    if (seen_n)
        memcpy(seen_msg, msg, seen_n);
    return verify_says;
}

static const wak_ops_t OPS = { NULL, stub_verify, NULL, NULL };

typedef struct {
    const uint8_t* p;
    size_t n, i;
} in_t;

static unsigned u8(in_t* in) { return in->i < in->n ? in->p[in->i++] : 0; }

static void edits(in_t* in, uint8_t* p, size_t n)
{
    while (in->i + 3 <= in->n) {
        size_t at = ((size_t)u8(in) << 8 | u8(in)) % n;
        p[at] ^= (uint8_t)u8(in);
    }
}

typedef struct {
    int has_origin, origin_ok, has_sign, all_apps;
} list_t;

static void authz_list(buf_t* out, unsigned sel, list_t* m)
{
    buf_t l = { { 0 }, 0 }, a = { { 0 }, 0 }, set = { { 0 }, 0 };
    static const uint8_t two = 2, three = 3, zero = 0, one = 1;
    unsigned purpose = sel & 3, origin = (sel >> 2) & 3;
    memset(m, 0, sizeof *m);
    m->origin_ok = 1;
    if (purpose) {
        if (purpose & 2)
            der(&set, 0x02, &three, 1);
        if (purpose & 1)
            der(&set, 0x02, &two, 1);
        wrap(&a, 0x31, &set);
        wrap(&l, 0xA1, &a);
        m->has_sign = (purpose & 1) != 0;
    }
    if (origin == 1 || origin == 2) {
        a.n = 0;
        der(&a, 0x02, origin == 1 ? &zero : &one, 1);
        wrap(&l, 0xBF853E, &a);
        m->has_origin = 1;
        m->origin_ok = origin == 1;
    }
    if ((sel >> 4 & 7) == 7) {
        a.n = 0;
        der(&a, 0x05, NULL, 0);
        wrap(&l, 0xBF8458, &a);
        m->all_apps = 1;
    }
    wrap(out, 0x30, &l);
}

typedef struct {
    wak_policy_t pol;
    wak_authdata_t ad;
    wak_key_t key;
    uint8_t auth_data[64], cdh[32], aaguid[16];
    wak_reg_t out;
} env_t;

static void env_init(env_t* e, in_t* in)
{
    unsigned s = u8(in), i;
    memset(e, 0, sizeof *e);
    for (i = 0; i < sizeof e->auth_data; i++)
        e->auth_data[i] = (uint8_t)(s + i);
    for (i = 0; i < 32; i++)
        e->cdh[i] = (uint8_t)(s * 3 + i);
    for (i = 0; i < 16; i++)
        e->aaguid[i] = (uint8_t)(s * 7 + i);
    e->ad.aaguid = e->aaguid;
    e->pol.ops = &OPS;
    verify_says = 1;
    seen_n = 0;
}

static void stmt_begin(dyn_sb_t* sb, unsigned pairs, int64_t alg, const buf_t* cert)
{
    static const uint8_t sig[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    wak_w_head(sb, 5, pairs);
    wak_w_text(sb, "alg", 3);
    wak_w_int(sb, alg);
    wak_w_text(sb, "sig", 3);
    wak_w_bytes(sb, sig, sizeof sig);
    if (cert) {
        wak_w_text(sb, "x5c", 3);
        wak_w_head(sb, 4, 1);
        wak_w_bytes(sb, cert->p, cert->n);
    }
}

static void signed_over_data(const env_t* e)
{
    CHECK(seen_n == sizeof e->auth_data + 32 && !memcmp(seen_msg, e->auth_data, sizeof e->auth_data)
        && !memcmp(seen_msg + sizeof e->auth_data, e->cdh, 32));
}

/* a key description built from the input, judged by a model of the authorization list rules */
static void op_android(in_t* in)
{
    static env_t e;
    buf_t kd = { { 0 }, 0 }, body = { { 0 }, 0 }, exts = { { 0 }, 0 }, cert = { { 0 }, 0 };
    buf_t subject = { { 0 }, 0 }, spki = { { 0 }, 0 };
    static const uint8_t one = 1, chal_off[1] = { 0 };
    unsigned flags, hostile;
    uint8_t chal[32];
    list_t sw, tee;
    dyn_sb_t sb;
    int ok, want, rc;
    env_init(&e, in);
    flags = u8(in);
    hostile = u8(in) % 4;
    memcpy(chal, e.cdh, 32);
    if (flags & 1)
        chal[u8(in) % 32] ^= 1;
    der(&body, 0x02, &one, 1);
    der(&body, 0x0A, &one, 1);
    der(&body, 0x02, &one, 1);
    der(&body, 0x0A, &one, 1);
    der(&body, 0x04, chal, 32);
    der(&body, 0x04, chal_off, 0);
    authz_list(&body, u8(in), &sw);
    authz_list(&body, u8(in), &tee);
    if (hostile == 1)
        edits(in, body.p, body.n);
    wrap(&kd, 0x30, &body);
    if (hostile == 2) {
        kd.n = 0;
        while (in->i < in->n && kd.n < sizeof kd.p / 2)
            be(&kd, u8(in), 1);
    }
    if (!(flags & 2))
        extension(&exts, "\x2B\x06\x01\x04\x01\xD6\x79\x02\x01\x11", 10, 0, &kd);
    put(&spki, "\x06\x01\x2A\x02\x01", 5);
    der(&spki, 0x02, e.cdh, 8);
    certificate(&cert, &subject, &spki, &exts);
    {
        buf_t whole = { { 0 }, 0 };
        wrap(&whole, 0x30, &spki);
        memcpy(e.out.spki, whole.p, whole.n);
        e.out.spki_n = whole.n;
    }
    if (flags & 4)
        e.out.spki[e.out.spki_n - 1] ^= 1;
    verify_says = !(flags & 8);
    e.pol.policy = (flags & 16 ? WAK_POL_REQUIRE_HW_KEY : 0) | (flags & 32 ? WAK_POL_REQUIRE_TRUSTED : 0);
    dyn_sb_init(&sb);
    stmt_begin(&sb, 3, WAK_ALG_ES256, &cert);
    if (hostile == 3)
        edits(in, (uint8_t*)sb.p, sb.n);
    rc = wak_android_verify(&e.pol, &e.ad, &e.key, e.auth_data, sizeof e.auth_data, e.cdh, (uint8_t*)sb.p, sb.n, &e.out);
    ok = !(flags & 3) && !sw.all_apps && !tee.all_apps;
    if (flags & 16)
        ok = ok && tee.has_origin && tee.origin_ok && tee.has_sign;
    else
        ok = ok && (sw.has_origin || tee.has_origin) && sw.origin_ok && tee.origin_ok && (sw.has_sign || tee.has_sign);
    want = (flags & 4) || !ok ? WAK_E_ATT_CERT : flags & 8 ? WAK_E_ATT_SIG
        : flags & 32 ? WAK_E_ATT_TRUST : WAK_OK;
    if (!hostile) {
        CHECK(rc == want);
        if (rc == WAK_OK) {
            CHECK(e.out.att_type == WAK_ATT_BASIC);
            signed_over_data(&e);
        }
    }
    dyn_sb_free(&sb);
}

static void name_attr(buf_t* rdns, const char* oid)
{
    buf_t atv = { { 0 }, 0 }, seq = { { 0 }, 0 };
    der(&atv, 0x06, oid, 5);
    der(&atv, 0x0C, "id", 2);
    wrap(&seq, 0x30, &atv);
    wrap(rdns, 0x31, &seq);
}

enum { T_NONE, T_VER, T_EXTRA, T_NAME, T_MAGIC, T_TYPE, T_KEY, T_CI_TAIL, T_PA_TAIL, T_ECDAA, T_SUBJECT, T_SAN,
    T_EKU, T_CA, T_NO_BC, T_AAGUID, T_AAGUID_CRIT, T_SIG, T_TRUST, T_ALG, T_NO_X5C, T_COUNT };

/* a TPM 2.0 statement built to pass, then broken in at most one way */
static void op_tpm(in_t* in)
{
    static env_t e;
    static uint8_t x[32], y[32], mod[32], rsa_e[3] = { 1, 0, 1 };
    buf_t pa = { { 0 }, 0 }, ci = { { 0 }, 0 }, cert = { { 0 }, 0 }, exts = { { 0 }, 0 };
    buf_t subject = { { 0 }, 0 }, spki = { { 0 }, 0 }, v = { { 0 }, 0 }, w = { { 0 }, 0 }, rdns = { { 0 }, 0 };
    static const uint8_t ff = 0xFF;
    unsigned fault, flags, hostile, rsa, i;
    uint8_t dg[32], name[32];
    const dyn_hash_algo_t* sha = dyn_hash_algo_by_id(DYN_HASH_SHA256);
    dyn_hash_ctx_t h;
    dyn_sb_t sb;
    int want, rc;
    env_init(&e, in);
    fault = u8(in) % T_COUNT;
    flags = u8(in);
    hostile = u8(in) % 5;
    rsa = flags & 1;
    for (i = 0; i < 32; i++) {
        x[i] = (uint8_t)(flags + i);
        y[i] = (uint8_t)(flags * 5 + i);
        mod[i] = (uint8_t)(0x80 + i);
    }
    be(&pa, rsa ? 0x0001 : 0x0023, 2);
    be(&pa, 0x000B, 2);
    be(&pa, 0, 4);
    be(&pa, 0, 2);
    be(&pa, 0x0010, 2);
    be(&pa, 0x0010, 2);
    if (rsa) {
        be(&pa, 256, 2);
        be(&pa, flags & 2 ? 65537u : 0, 4);
        be(&pa, 32, 2);
        put(&pa, mod, 32);
        e.key.kty = WAK_KTY_RSA;
        e.key.n = mod;
        e.key.nl = 32;
        e.key.e = rsa_e;
        e.key.el = 3;
    } else {
        be(&pa, 3, 2);
        be(&pa, 0x0010, 2);
        be(&pa, 32, 2);
        put(&pa, x, 32);
        be(&pa, 32, 2);
        put(&pa, y, 32);
        e.key.kty = WAK_KTY_EC2;
        e.key.crv = 1;
        e.key.x = x;
        e.key.y = y;
        e.key.xl = e.key.yl = 32;
    }
    if (fault == T_KEY)
        pa.p[pa.n - 1] ^= 1;
    if (fault == T_PA_TAIL)
        be(&pa, 0, 1);
    dyn_hash_init(&h, sha);
    dyn_hash_update(&h, e.auth_data, sizeof e.auth_data);
    dyn_hash_update(&h, e.cdh, 32);
    dyn_hash_final(&h, dg);
    dyn_hash_oneshot(sha, pa.p, pa.n, name);
    if (fault == T_EXTRA)
        dg[u8(in) % 32] ^= 1;
    if (fault == T_NAME)
        name[u8(in) % 32] ^= 1;
    be(&ci, fault == T_MAGIC ? 0xFF544348u : 0xFF544347u, 4);
    be(&ci, fault == T_TYPE ? 0x8018u : 0x8017u, 2);
    be(&ci, 0, 2);
    be(&ci, 32, 2);
    put(&ci, dg, 32);
    be(&ci, 0, 8);
    be(&ci, 0, 8);
    be(&ci, 0, 1);
    be(&ci, 0, 8);
    be(&ci, 34, 2);
    be(&ci, 0x000B, 2);
    put(&ci, name, 32);
    be(&ci, 0, 2);
    if (fault == T_CI_TAIL)
        be(&ci, 0, 1);

    name_attr(&rdns, "\x67\x81\x05\x02\x01");
    name_attr(&rdns, "\x67\x81\x05\x02\x02");
    if (fault != T_SAN)
        name_attr(&rdns, "\x67\x81\x05\x02\x03");
    wrap(&v, 0x30, &rdns);
    wrap(&w, 0xA4, &v);
    v.n = 0;
    wrap(&v, 0x30, &w);
    extension(&exts, "\x55\x1D\x11", 3, 1, &v);
    v.n = w.n = 0;
    der(&w, 0x06, fault == T_EKU ? "\x67\x81\x05\x08\x04" : "\x67\x81\x05\x08\x03", 5);
    wrap(&v, 0x30, &w);
    extension(&exts, "\x55\x1D\x25", 3, 0, &v);
    v.n = w.n = 0;
    if (fault == T_CA)
        der(&w, 0x01, &ff, 1);
    wrap(&v, 0x30, &w);
    if (fault != T_NO_BC)
        extension(&exts, "\x55\x1D\x13", 3, 0, &v);
    if ((flags & 4) || fault == T_AAGUID || fault == T_AAGUID_CRIT) {
        uint8_t g[16];
        memcpy(g, e.aaguid, 16);
        if (fault == T_AAGUID)
            g[u8(in) % 16] ^= 1;
        v.n = 0;
        der(&v, 0x04, g, 16);
        extension(&exts, "\x2B\x06\x01\x04\x01\x82\xE5\x1C\x01\x01\x04", 11, fault == T_AAGUID_CRIT, &v);
    }
    if (fault == T_SUBJECT)
        name_attr(&subject, "\x67\x81\x05\x02\x01");
    put(&spki, "\x06\x01\x2A\x02\x01\x05", 6);
    if (hostile == 1)
        edits(in, exts.p, exts.n);
    certificate(&cert, &subject, &spki, &exts);
    if (hostile == 2)
        edits(in, pa.p, pa.n);
    if (hostile == 3)
        edits(in, ci.p, ci.n);

    verify_says = fault != T_SIG;
    e.pol.policy = fault == T_TRUST ? WAK_POL_REQUIRE_TRUSTED : 0;
    dyn_sb_init(&sb);
    stmt_begin(&sb, 6 + (fault != T_NO_X5C) + (fault == T_ECDAA) - 1, fault == T_ALG ? -9999 : WAK_ALG_ES256, fault == T_NO_X5C ? NULL : &cert);
    wak_w_text(&sb, "ver", 3);
    wak_w_text(&sb, fault == T_VER ? "1.0" : "2.0", 3);
    wak_w_text(&sb, "certInfo", 8);
    wak_w_bytes(&sb, ci.p, ci.n);
    wak_w_text(&sb, "pubArea", 7);
    wak_w_bytes(&sb, pa.p, pa.n);
    if (fault == T_ECDAA) {
        wak_w_text(&sb, "ecdaaKeyId", 10);
        wak_w_bytes(&sb, dg, 4);
    }
    if (hostile == 4)
        edits(in, (uint8_t*)sb.p, sb.n);
    rc = wak_tpm_verify(&e.pol, &e.ad, &e.key, e.auth_data, sizeof e.auth_data, e.cdh, (uint8_t*)sb.p, sb.n, &e.out);
    switch (fault) {
    case T_NONE: want = WAK_OK; break;
    case T_SUBJECT: case T_SAN: case T_EKU: case T_CA: case T_NO_BC: case T_AAGUID: case T_AAGUID_CRIT: want = WAK_E_ATT_CERT; break;
    case T_SIG: want = WAK_E_ATT_SIG; break;
    case T_TRUST: want = WAK_E_ATT_TRUST; break;
    case T_ALG: want = WAK_E_ALG; break;
    default: want = WAK_E_ATT_STMT; break;
    }
    if (!hostile) {
        CHECK(rc == want);
        if (rc == WAK_OK) {
            CHECK(e.out.att_type == WAK_ATT_BASIC && seen_n == ci.n && !memcmp(seen_msg, ci.p, ci.n));
        }
    }
    dyn_sb_free(&sb);
}

/* any bytes as the statement, in a buffer of exactly their size */
static void op_raw(in_t* in)
{
    static env_t e;
    size_t n;
    uint8_t* s;
    env_init(&e, in);
    n = in->n - in->i;
    s = malloc(n ? n : 1);
    if (!s)
        return;
    if (n)
        memcpy(s, in->p + in->i, n);
    wak_android_verify(&e.pol, &e.ad, &e.key, e.auth_data, sizeof e.auth_data, e.cdh, s, n, &e.out);
    wak_tpm_verify(&e.pol, &e.ad, &e.key, e.auth_data, sizeof e.auth_data, e.cdh, s, n, &e.out);
    free(s);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    in_t in = { data, size, 0 };
    if (size > 4096)
        return 0;
    switch (u8(&in) % 3) {
    case 0: op_android(&in); break;
    case 1: op_tpm(&in); break;
    default: op_raw(&in); break;
    }
    return 0;
}
