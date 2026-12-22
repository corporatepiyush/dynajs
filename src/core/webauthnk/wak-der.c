#include <string.h>

#include "../dyn-webauthnk.h"

size_t wak_der_next(const uint8_t* p, size_t n, wak_tlv_t* t)
{
    size_t i = 0, len, k;
    uint32_t tag;
    uint8_t b;
    if (n < 2)
        return 0;
    b = p[i++];
    t->cls = (uint32_t)(b >> 6);
    t->cons = (b >> 5) & 1;
    tag = (uint32_t)(b & 31u);
    if (tag == 31) {
        int cnt = 0;
        tag = 0;
        do {
            if (i >= n || cnt++ >= 4)
                return 0;
            b = p[i++];
            if (cnt == 1 && b == 0x80)
                return 0;
            tag = (tag << 7) | (uint32_t)(b & 0x7Fu);
        } while (b & 0x80u);
        if (tag < 31)
            return 0;
    }
    if (i >= n)
        return 0;
    b = p[i++];
    if (b < 0x80) {
        len = b;
    } else {
        k = (size_t)(b & 0x7Fu);
        if (k == 0 || k > 4 || k > n - i || p[i] == 0)
            return 0;
        len = 0;
        while (k--)
            len = (len << 8) | p[i++];
        if (len < 0x80)
            return 0;
    }
    if (len > n - i)
        return 0;
    t->tag = tag;
    t->v = p + i;
    t->vn = len;
    t->total = i + len;
    return t->total;
}

int wak_der_oid_is(const wak_tlv_t* t, const uint8_t* oid, size_t oidn)
{
    return t->cls == 0 && t->tag == 6 && !t->cons && t->vn == oidn && memcmp(t->v, oid, oidn) == 0;
}

static const uint8_t OID_BC[] = { 0x55, 0x1D, 0x13 };
static const uint8_t OID_EKU[] = { 0x55, 0x1D, 0x25 };
static const uint8_t OID_SAN[] = { 0x55, 0x1D, 0x11 };
static const uint8_t OID_AAGUID[] = { 0x2B, 0x06, 0x01, 0x04, 0x01, 0x82, 0xE5, 0x1C, 0x01, 0x01, 0x04 };
static const uint8_t OID_ANDROID[] = { 0x2B, 0x06, 0x01, 0x04, 0x01, 0xD6, 0x79, 0x02, 0x01, 0x11 };
static const uint8_t OID_APPLE[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x63, 0x64, 0x08, 0x02 };

static int one(const uint8_t* p, size_t n, wak_tlv_t* t, unsigned tag, int cons)
{
    if (wak_der_next(p, n, t) == 0 || t->cls != 0 || t->tag != tag || t->cons != cons)
        return 0;
    return 1;
}

static int take_ext(const wak_tlv_t* oid, int critical, const wak_tlv_t* val, wak_cert_t* c)
{
    wak_tlv_t in, e;
    if (wak_der_oid_is(oid, OID_BC, sizeof OID_BC)) {
        if (c->has_bc || !one(val->v, val->vn, &in, 0x10, 1) || in.total != val->vn)
            return 0;
        c->has_bc = 1;
        c->bc_ca = 0;
        if (in.vn > 0) {
            if (wak_der_next(in.v, in.vn, &e) == 0)
                return 0;
            if (e.cls == 0 && e.tag == 1 && !e.cons) {
                if (e.vn != 1 || (e.v[0] != 0 && e.v[0] != 0xFF))
                    return 0;
                c->bc_ca = e.v[0] != 0;
            }
        }
        return 1;
    }
    if (wak_der_oid_is(oid, OID_EKU, sizeof OID_EKU)) {
        if (c->has_eku || !one(val->v, val->vn, &in, 0x10, 1) || in.total != val->vn)
            return 0;
        c->has_eku = 1;
        c->eku = in.v;
        c->eku_n = in.vn;
        return 1;
    }
    if (wak_der_oid_is(oid, OID_SAN, sizeof OID_SAN)) {
        if (c->has_san || !one(val->v, val->vn, &in, 0x10, 1) || in.total != val->vn)
            return 0;
        c->has_san = 1;
        c->san_critical = critical;
        c->san = in.v;
        c->san_n = in.vn;
        return 1;
    }
    if (wak_der_oid_is(oid, OID_AAGUID, sizeof OID_AAGUID)) {
        if (c->has_aaguid || !one(val->v, val->vn, &in, 0x04, 0) || in.total != val->vn || in.vn != 16)
            return 0;
        c->has_aaguid = 1;
        c->aaguid_critical = critical;
        c->aaguid = in.v;
        c->aaguid_n = in.vn;
        return 1;
    }
    if (wak_der_oid_is(oid, OID_ANDROID, sizeof OID_ANDROID)) {
        if (c->ext_android)
            return 0;
        c->ext_android = val->v;
        c->ext_android_n = val->vn;
        return 1;
    }
    if (wak_der_oid_is(oid, OID_APPLE, sizeof OID_APPLE)) {
        if (c->ext_apple)
            return 0;
        c->ext_apple = val->v;
        c->ext_apple_n = val->vn;
        return 1;
    }
    return 1;
}

int wak_cert_parse(const uint8_t* der, size_t n, wak_cert_t* c)
{
    wak_tlv_t cert, tbs, t, ext, oid, crit, val;
    const uint8_t* p;
    size_t rem, used;
    memset(c, 0, sizeof *c);
    if (n == 0 || n > WAK_CERT_MAX || !one(der, n, &cert, 0x10, 1) || cert.total != n)
        return WAK_E_ATT_CERT;
    if (!one(cert.v, cert.vn, &tbs, 0x10, 1))
        return WAK_E_ATT_CERT;
    p = tbs.v;
    rem = tbs.vn;
    c->version = 1;
    used = wak_der_next(p, rem, &t);
    if (!used)
        return WAK_E_ATT_CERT;
    if (t.cls == 2 && t.tag == 0 && t.cons) {
        wak_tlv_t vi;
        if (!one(t.v, t.vn, &vi, 0x02, 0) || vi.vn != 1 || vi.v[0] > 2 || vi.total != t.vn)
            return WAK_E_ATT_CERT;
        c->version = (int)vi.v[0] + 1;
        p += used;
        rem -= used;
        used = wak_der_next(p, rem, &t);
        if (!used)
            return WAK_E_ATT_CERT;
    }
    if (t.cls != 0 || t.tag != 2)
        return WAK_E_ATT_CERT;
    p += used;
    rem -= used;
    for (int skip = 0; skip < 2; skip++) {
        used = wak_der_next(p, rem, &t);
        if (!used || t.tag != 0x10 || !t.cons)
            return WAK_E_ATT_CERT;
        p += used;
        rem -= used;
    }
    used = wak_der_next(p, rem, &t);
    if (!used || t.tag != 0x10)
        return WAK_E_ATT_CERT;
    p += used;
    rem -= used;
    used = wak_der_next(p, rem, &t);
    if (!used || t.tag != 0x10)
        return WAK_E_ATT_CERT;
    c->subject = t.v;
    c->subject_n = t.vn;
    p += used;
    rem -= used;
    used = wak_der_next(p, rem, &t);
    if (!used || t.tag != 0x10 || !t.cons)
        return WAK_E_ATT_CERT;
    c->spki = p;
    c->spki_n = used;
    p += used;
    rem -= used;
    while (rem > 0) {
        used = wak_der_next(p, rem, &t);
        if (!used)
            return WAK_E_ATT_CERT;
        if (t.cls == 2 && t.tag == 3 && t.cons) {
            const uint8_t* ep;
            size_t er;
            if (c->version != 3 || c->exts || !one(t.v, t.vn, &ext, 0x10, 1) || ext.total != t.vn)
                return WAK_E_ATT_CERT;
            c->exts = ext.v;
            c->exts_n = ext.vn;
            ep = ext.v;
            er = ext.vn;
            while (er > 0) {
                wak_tlv_t one_ext;
                size_t eu = wak_der_next(ep, er, &one_ext), q;
                const uint8_t* ip;
                size_t ir;
                int critical = 0;
                if (!eu || one_ext.tag != 0x10 || !one_ext.cons)
                    return WAK_E_ATT_CERT;
                ip = one_ext.v;
                ir = one_ext.vn;
                q = wak_der_next(ip, ir, &oid);
                if (!q || oid.tag != 6)
                    return WAK_E_ATT_CERT;
                ip += q;
                ir -= q;
                q = wak_der_next(ip, ir, &crit);
                if (!q)
                    return WAK_E_ATT_CERT;
                if (crit.cls == 0 && crit.tag == 1 && !crit.cons) {
                    if (crit.vn != 1 || (crit.v[0] != 0 && crit.v[0] != 0xFF))
                        return WAK_E_ATT_CERT;
                    critical = crit.v[0] != 0;
                    ip += q;
                    ir -= q;
                    q = wak_der_next(ip, ir, &val);
                    if (!q)
                        return WAK_E_ATT_CERT;
                } else {
                    val = crit;
                }
                if (val.cls != 0 || val.tag != 4 || val.cons || q != ir)
                    return WAK_E_ATT_CERT;
                if (!take_ext(&oid, critical, &val, c))
                    return WAK_E_ATT_CERT;
                ep += eu;
                er -= eu;
            }
        }
        p += used;
        rem -= used;
    }
    return WAK_OK;
}
