#include "mk-wire.h"

void mk_w_init(mk_w_t* w, uint8_t* p, size_t cap)
{
    w->p = p;
    w->cap = cap;
    w->n = 0;
    w->err = 0;
}

void mk_r_init(mk_r_t* r, const uint8_t* p, size_t n)
{
    r->p = p;
    r->n = n;
    r->off = 0;
    r->err = 0;
}

static void w_bytes(mk_w_t* w, const void* b, size_t n)
{
    if (w->err)
        return;
    if (n > w->cap - w->n) {
        w->err = MK_E_FULL;
        return;
    }
    if (n)
        memcpy(w->p + w->n, b, n);
    w->n += n;
}

static void w_u8(mk_w_t* w, unsigned v)
{
    uint8_t b = (uint8_t)v;
    w_bytes(w, &b, 1);
}

static void w_u16(mk_w_t* w, unsigned v)
{
    uint8_t b[2];
    rtc_wr16(b, v);
    w_bytes(w, b, 2);
}

static void w_u32(mk_w_t* w, uint32_t v)
{
    uint8_t b[4];
    rtc_wr32(b, v);
    w_bytes(w, b, 4);
}

static void w_u64(mk_w_t* w, uint64_t v)
{
    uint8_t b[8];
    rtc_wr64(b, v);
    w_bytes(w, b, 8);
}

int mk_printable(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if ((uint8_t)s[i] < 0x21 || (uint8_t)s[i] > 0x7e)
            return 0;
    return 1;
}

static void w_str(mk_w_t* w, const char* s, size_t n, size_t max, size_t min)
{
    if (w->err)
        return;
    if (n > max || n < min || !mk_printable(s, n)) {
        w->err = MK_E_FORMAT;
        return;
    }
    w_u8(w, (unsigned)n);
    w_bytes(w, s, n);
}

static void w_ep(mk_w_t* w, const rtc_addr* a)
{
    if (w->err)
        return;
    if ((a->fam != 4 && a->fam != 6) || a->port == 0) {
        w->err = MK_E_FORMAT;
        return;
    }
    w_u8(w, a->fam);
    w_u16(w, a->port);
    w_bytes(w, a->ip, a->fam == 4 ? 4u : 16u);
}

static void w_eps(mk_w_t* w, const rtc_addr* ep, unsigned n)
{
    unsigned i;
    if (n > MK_MAX_EPS) {
        w->err = MK_E_FORMAT;
        return;
    }
    w_u8(w, n);
    for (i = 0; i < n; i++)
        w_ep(w, &ep[i]);
}

static int w_done(mk_w_t* w)
{
    return w->err ? w->err : (int)w->n;
}

static int r_need(mk_r_t* r, size_t n)
{
    if (r->err)
        return 0;
    if (n > r->n - r->off) {
        r->err = MK_E_SHORT;
        return 0;
    }
    return 1;
}

static unsigned r_u8(mk_r_t* r)
{
    return r_need(r, 1) ? r->p[r->off++] : 0;
}

static unsigned r_u16(mk_r_t* r)
{
    unsigned v;
    if (!r_need(r, 2))
        return 0;
    v = rtc_rd16(r->p + r->off);
    r->off += 2;
    return v;
}

static uint32_t r_u32(mk_r_t* r)
{
    uint32_t v;
    if (!r_need(r, 4))
        return 0;
    v = rtc_rd32(r->p + r->off);
    r->off += 4;
    return v;
}

static uint64_t r_u64(mk_r_t* r)
{
    uint64_t v;
    if (!r_need(r, 8))
        return 0;
    v = rtc_rd64(r->p + r->off);
    r->off += 8;
    return v;
}

static const uint8_t* r_bytes(mk_r_t* r, size_t n)
{
    const uint8_t* p;
    if (!r_need(r, n))
        return NULL;
    p = r->p + r->off;
    r->off += n;
    return p;
}

static size_t r_str(mk_r_t* r, char* out, size_t max, size_t min)
{
    size_t n = r_u8(r);
    const uint8_t* p;
    if (r->err)
        return 0;
    if (n > max || n < min) {
        r->err = MK_E_FORMAT;
        return 0;
    }
    p = r_bytes(r, n);
    if (!p)
        return 0;
    if (!mk_printable((const char*)p, n)) {
        r->err = MK_E_FORMAT;
        return 0;
    }
    memcpy(out, p, n);
    out[n] = 0;
    return n;
}

static void r_ep(mk_r_t* r, rtc_addr* a)
{
    const uint8_t* ip;
    unsigned fam = r_u8(r), port = r_u16(r);
    memset(a, 0, sizeof *a);
    if (r->err)
        return;
    if ((fam != 4 && fam != 6) || port == 0) {
        r->err = MK_E_FORMAT;
        return;
    }
    ip = r_bytes(r, fam == 4 ? 4u : 16u);
    if (!ip)
        return;
    a->fam = (uint8_t)fam;
    a->port = (uint16_t)port;
    memcpy(a->ip, ip, fam == 4 ? 4u : 16u);
}

static unsigned r_eps(mk_r_t* r, rtc_addr* ep)
{
    unsigned n = r_u8(r), i;
    if (r->err)
        return 0;
    if (n > MK_MAX_EPS) {
        r->err = MK_E_FORMAT;
        return 0;
    }
    for (i = 0; i < n && !r->err; i++)
        r_ep(r, &ep[i]);
    return n;
}

static int r_end(mk_r_t* r)
{
    if (r->err)
        return r->err;
    return r->off == r->n ? MK_E_OK : MK_E_FORMAT;
}

static int r_head(mk_r_t* r, const uint8_t* msg, size_t n, int type)
{
    mk_r_init(r, msg, n);
    if (n < 1 || n > MK_MSG_MAX || msg[0] != type)
        return MK_E_FORMAT;
    r->off = 1;
    return MK_E_OK;
}

int mk_msg_type(const uint8_t* msg, size_t n)
{
    return n >= 1 ? msg[0] : -1;
}

int mk_enc_register(mk_w_t* w, const mk_register_t* m)
{
    w_u8(w, MK_M_REGISTER);
    w_bytes(w, m->authkey, 32);
    w_bytes(w, m->dsa_pub, DYN_DSA_PUB);
    w_bytes(w, m->sig, DYN_DSA_SIG);
    w_str(w, m->name, m->name_n, MK_NAME_MAX, 0);
    w_eps(w, m->ep, m->nep);
    return w_done(w);
}

int mk_dec_register(const uint8_t* msg, size_t n, mk_register_t* m)
{
    mk_r_t r;
    const uint8_t* k;
    int rc = r_head(&r, msg, n, MK_M_REGISTER);
    if (rc)
        return rc;
    memset(m, 0, sizeof *m);
    k = r_bytes(&r, 32);
    if (k)
        memcpy(m->authkey, k, 32);
    if ((k = r_bytes(&r, DYN_DSA_PUB)) != NULL)
        memcpy(m->dsa_pub, k, DYN_DSA_PUB);
    if ((k = r_bytes(&r, DYN_DSA_SIG)) != NULL)
        memcpy(m->sig, k, DYN_DSA_SIG);
    m->name_n = (uint8_t)r_str(&r, m->name, MK_NAME_MAX, 0);
    m->nep = (uint8_t)r_eps(&r, m->ep);
    return r_end(&r);
}

int mk_enc_registered(mk_w_t* w, const mk_registered_t* m)
{
    w_u8(w, MK_M_REGISTERED);
    w_u32(w, m->id);
    w_bytes(w, m->ip4, 4);
    w_bytes(w, m->ip6, 16);
    w_str(w, m->domain, m->domain_n, MK_NAME_MAX, 1);
    w_u64(w, m->version);
    w_u64(w, m->expiry_ms);
    return w_done(w);
}

int mk_dec_registered(const uint8_t* msg, size_t n, mk_registered_t* m)
{
    mk_r_t r;
    const uint8_t* p;
    int rc = r_head(&r, msg, n, MK_M_REGISTERED);
    if (rc)
        return rc;
    memset(m, 0, sizeof *m);
    m->id = r_u32(&r);
    if ((p = r_bytes(&r, 4)) != NULL)
        memcpy(m->ip4, p, 4);
    if ((p = r_bytes(&r, 16)) != NULL)
        memcpy(m->ip6, p, 16);
    m->domain_n = (uint8_t)r_str(&r, m->domain, MK_NAME_MAX, 1);
    m->version = r_u64(&r);
    m->expiry_ms = r_u64(&r);
    if (!r.err && m->id == 0)
        r.err = MK_E_FORMAT;
    return r_end(&r);
}

int mk_enc_error(mk_w_t* w, uint16_t code, const char* msg)
{
    w_u8(w, MK_M_ERROR);
    w_u16(w, code);
    w_str(w, msg, strlen(msg), MK_ERRMSG_MAX, 0);
    return w_done(w);
}

int mk_dec_error(const uint8_t* msg, size_t n, mk_error_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_ERROR);
    if (rc)
        return rc;
    memset(m, 0, sizeof *m);
    m->code = (uint16_t)r_u16(&r);
    m->msg_n = (uint8_t)r_str(&r, m->msg, MK_ERRMSG_MAX, 0);
    return r_end(&r);
}

int mk_enc_endpoints(mk_w_t* w, const rtc_addr* ep, unsigned nep)
{
    w_u8(w, MK_M_ENDPOINTS);
    w_eps(w, ep, nep);
    return w_done(w);
}

int mk_dec_endpoints(const uint8_t* msg, size_t n, rtc_addr* ep, uint8_t* nep)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_ENDPOINTS);
    if (rc)
        return rc;
    *nep = (uint8_t)r_eps(&r, ep);
    return r_end(&r);
}

static void w_peer(mk_w_t* w, const mk_peer_t* p)
{
    unsigned i;
    if (p->id == 0 || (p->flags & ~(unsigned)(MK_PF_ONLINE | MK_PF_EXPIRED)) || p->ntags > MK_NODE_TAGS) {
        w->err = MK_E_FORMAT;
        return;
    }
    w_u32(w, p->id);
    w_u8(w, p->flags);
    w_bytes(w, p->pub, 32);
    if (mk_key_zero(p->fp)) {
        w->err = MK_E_FORMAT;
        return;
    }
    w_bytes(w, p->fp, 32);
    w_bytes(w, p->ip4, 4);
    w_bytes(w, p->ip6, 16);
    w_str(w, p->name, p->name_n, MK_NAME_MAX, 1);
    w_str(w, p->user, p->user_n, MK_USER_MAX, 0);
    w_u8(w, p->ntags);
    for (i = 0; i < p->ntags && !w->err; i++)
        w_str(w, p->tag[i], strlen(p->tag[i]), MK_TAGNAME_MAX, 1);
    w_eps(w, p->ep, p->nep);
}

static int r_peer(mk_r_t* r, mk_peer_t* p)
{
    const uint8_t* b;
    unsigned i, nt;
    memset(p, 0, sizeof *p);
    p->id = r_u32(r);
    p->flags = (uint8_t)r_u8(r);
    if ((b = r_bytes(r, 32)) != NULL)
        memcpy(p->pub, b, 32);
    if ((b = r_bytes(r, 32)) != NULL)
        memcpy(p->fp, b, 32);
    if ((b = r_bytes(r, 4)) != NULL)
        memcpy(p->ip4, b, 4);
    if ((b = r_bytes(r, 16)) != NULL)
        memcpy(p->ip6, b, 16);
    p->name_n = (uint8_t)r_str(r, p->name, MK_NAME_MAX, 1);
    p->user_n = (uint8_t)r_str(r, p->user, MK_USER_MAX, 0);
    nt = r_u8(r);
    if (!r->err && nt > MK_NODE_TAGS)
        r->err = MK_E_FORMAT;
    for (i = 0; i < nt && !r->err; i++)
        r_str(r, p->tag[i], MK_TAGNAME_MAX, 1);
    p->ntags = (uint8_t)(r->err ? 0 : nt);
    p->nep = (uint8_t)r_eps(r, p->ep);
    if (!r->err && (p->id == 0 || mk_key_zero(p->fp) || (p->flags & ~(unsigned)(MK_PF_ONLINE | MK_PF_EXPIRED))))
        r->err = MK_E_FORMAT;
    return r->err;
}

enum { NM_HDR = 1 + 1 + 8 + 2 + 2 };

static int w_rollback(mk_w_t* w, size_t mark)
{
    int err = w->err;
    w->n = mark;
    if (err == MK_E_FULL)
        w->err = 0;
    return err;
}

int mk_netmap_begin(mk_w_t* w, uint8_t flags, uint64_t version)
{
    if (flags & ~(unsigned)(MK_NM_RESET | MK_NM_LAST))
        w->err = MK_E_FORMAT;
    w_u8(w, MK_M_NETMAP);
    w_u8(w, flags);
    w_u64(w, version);
    w_u16(w, 0);
    w_u16(w, 0);
    return w->err;
}

int mk_netmap_add_peer(mk_w_t* w, const mk_peer_t* p)
{
    unsigned nup, nrm;
    size_t mark = w->n;
    if (w->err)
        return w->err;
    nup = rtc_rd16(w->p + 1 + 1 + 8);
    nrm = rtc_rd16(w->p + 1 + 1 + 8 + 2);
    if (nrm || nup == 0xFFFF) {
        w->err = MK_E_STATE;
        return w->err;
    }
    w_peer(w, p);
    if (w->err)
        return w_rollback(w, mark);
    rtc_wr16(w->p + 1 + 1 + 8, nup + 1);
    return 0;
}

int mk_netmap_add_removed(mk_w_t* w, uint32_t id)
{
    unsigned nrm;
    size_t mark = w->n;
    if (w->err)
        return w->err;
    nrm = rtc_rd16(w->p + 1 + 1 + 8 + 2);
    if (id == 0 || nrm == 0xFFFF) {
        w->err = MK_E_FORMAT;
        return w->err;
    }
    w_u32(w, id);
    if (w->err)
        return w_rollback(w, mark);
    rtc_wr16(w->p + 1 + 1 + 8 + 2, nrm + 1);
    return 0;
}

int mk_netmap_end(mk_w_t* w)
{
    return w_done(w);
}

int mk_netmap_done(const mk_netmap_t* m)
{
    return m->nup == 0 && m->nrm == 0;
}

int mk_netmap_next_peer(mk_netmap_t* m, mk_peer_t* p)
{
    if (m->nup == 0 || m->r.err)
        return MK_E_STATE;
    if (r_peer(&m->r, p))
        return m->r.err;
    m->nup--;
    return 0;
}

int mk_netmap_next_removed(mk_netmap_t* m, uint32_t* id)
{
    if (m->nup != 0 || m->nrm == 0 || m->r.err)
        return MK_E_STATE;
    *id = r_u32(&m->r);
    if (m->r.err)
        return m->r.err;
    if (*id == 0)
        return MK_E_FORMAT;
    m->nrm--;
    return 0;
}

int mk_dec_netmap(const uint8_t* msg, size_t n, mk_netmap_t* m)
{
    mk_r_t r;
    mk_netmap_t t;
    mk_peer_t p;
    uint32_t id;
    unsigned i;
    int rc = r_head(&r, msg, n, MK_M_NETMAP);
    if (rc)
        return rc;
    memset(m, 0, sizeof *m);
    m->flags = (uint8_t)r_u8(&r);
    m->version = r_u64(&r);
    m->nup = (uint16_t)r_u16(&r);
    m->nrm = (uint16_t)r_u16(&r);
    if (r.err)
        return r.err;
    if (m->flags & ~(unsigned)(MK_NM_RESET | MK_NM_LAST))
        return MK_E_FORMAT;
    m->r = r;
    t = *m;
    for (i = 0; i < m->nup; i++)
        if (mk_netmap_next_peer(&t, &p))
            return MK_E_FORMAT;
    for (i = 0; i < m->nrm; i++)
        if (mk_netmap_next_removed(&t, &id))
            return MK_E_FORMAT;
    return t.r.off == t.r.n ? MK_E_OK : MK_E_FORMAT;
}

int mk_enc_filter(mk_w_t* w, uint64_t version, const uint8_t* blob, size_t n)
{
    if (n > 60000)
        w->err = MK_E_LIMIT;
    w_u8(w, MK_M_FILTER);
    w_u64(w, version);
    w_bytes(w, blob, n);
    return w_done(w);
}

int mk_dec_filter(const uint8_t* msg, size_t n, mk_filter_msg_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_FILTER);
    if (rc)
        return rc;
    m->version = r_u64(&r);
    if (r.err)
        return r.err;
    m->blob = msg + r.off;
    m->blob_n = n - r.off;
    return MK_E_OK;
}

int mk_enc_signal(mk_w_t* w, uint32_t peer, const uint8_t* blob, size_t n)
{
    if (peer == 0 || n == 0 || n > MK_SIGNAL_MAX)
        w->err = MK_E_FORMAT;
    w_u8(w, MK_M_SIGNAL);
    w_u32(w, peer);
    w_bytes(w, blob, n);
    return w_done(w);
}

int mk_dec_signal(const uint8_t* msg, size_t n, mk_signal_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_SIGNAL);
    if (rc)
        return rc;
    m->peer = r_u32(&r);
    if (r.err)
        return r.err;
    m->blob = msg + r.off;
    m->blob_n = n - r.off;
    if (m->peer == 0 || m->blob_n == 0 || m->blob_n > MK_SIGNAL_MAX)
        return MK_E_FORMAT;
    return MK_E_OK;
}

static size_t rot_len(unsigned step)
{
    return step == MK_ROT_HS1 ? MK_HS1_LEN : step == MK_ROT_HS2 ? MK_HS2_LEN : step == MK_ROT_PROOF ? MK_ROT_PROOF_LEN : 0;
}

int mk_enc_rotate(mk_w_t* w, unsigned step, const uint8_t* data, size_t n)
{
    if (!n || n != rot_len(step))
        w->err = MK_E_FORMAT;
    w_u8(w, MK_M_ROTATE);
    w_u8(w, step);
    w_bytes(w, data, n);
    return w_done(w);
}

int mk_dec_rotate(const uint8_t* msg, size_t n, mk_rotate_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_ROTATE);
    if (rc)
        return rc;
    m->step = (uint8_t)r_u8(&r);
    if (r.err)
        return r.err;
    m->data = msg + r.off;
    m->n = n - r.off;
    if (!rot_len(m->step))
        return MK_E_FORMAT;
    return m->n == rot_len(m->step) ? MK_E_OK : m->n < rot_len(m->step) ? MK_E_SHORT : MK_E_FORMAT;
}

int mk_enc_keyreq(mk_w_t* w, uint32_t peer)
{
    if (!peer)
        w->err = MK_E_FORMAT;
    w_u8(w, MK_M_KEYREQ);
    w_u32(w, peer);
    return w_done(w);
}

int mk_dec_keyreq(const uint8_t* msg, size_t n, uint32_t* peer)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_KEYREQ);
    if (rc)
        return rc;
    *peer = r_u32(&r);
    if (!r.err && !*peer)
        r.err = MK_E_FORMAT;
    return r_end(&r);
}

int mk_enc_key(mk_w_t* w, uint32_t peer, const uint8_t kem_pub[DYN_KEM_PUB], const uint8_t dsa_pub[DYN_DSA_PUB])
{
    if (!peer)
        w->err = MK_E_FORMAT;
    w_u8(w, MK_M_KEY);
    w_u32(w, peer);
    w_bytes(w, kem_pub, DYN_KEM_PUB);
    w_bytes(w, dsa_pub, DYN_DSA_PUB);
    return w_done(w);
}

int mk_dec_key(const uint8_t* msg, size_t n, mk_key_msg_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_KEY);
    if (rc)
        return rc;
    m->peer = r_u32(&r);
    m->kem_pub = r_bytes(&r, DYN_KEM_PUB);
    m->dsa_pub = r_bytes(&r, DYN_DSA_PUB);
    if (!r.err && !m->peer)
        r.err = MK_E_FORMAT;
    return r_end(&r);
}

int mk_enc_rotated(mk_w_t* w, uint8_t status, uint64_t version)
{
    w_u8(w, MK_M_ROTATED);
    w_u8(w, status);
    w_u64(w, version);
    return w_done(w);
}

int mk_dec_rotated(const uint8_t* msg, size_t n, mk_rotated_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, MK_M_ROTATED);
    if (rc)
        return rc;
    m->status = (uint8_t)r_u8(&r);
    m->version = r_u64(&r);
    return r_end(&r);
}

int mk_enc_u64(mk_w_t* w, int type, uint64_t v)
{
    if (type != MK_M_PING && type != MK_M_PONG)
        w->err = MK_E_FORMAT;
    w_u8(w, (unsigned)type);
    w_u64(w, v);
    return w_done(w);
}

int mk_dec_u64(const uint8_t* msg, size_t n, int type, uint64_t* v)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, type);
    if (rc)
        return rc;
    *v = r_u64(&r);
    return r_end(&r);
}

int mk_enc_empty(mk_w_t* w, int type)
{
    if (type != MK_M_KEEPALIVE)
        w->err = MK_E_FORMAT;
    w_u8(w, (unsigned)type);
    return w_done(w);
}

int mk_dec_empty(const uint8_t* msg, size_t n, int type)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, type);
    if (rc)
        return rc;
    return r_end(&r);
}

int mk_enc_relay(mk_w_t* w, int type, uint32_t peer, const uint8_t* data, size_t n)
{
    if ((type != MK_M_RELAY_SEND && type != MK_M_RELAY_RECV && type != MK_M_RELAY_GONE) || peer == 0 || n > MK_RELAY_MAX
        || (type == MK_M_RELAY_GONE) != (n == 0))
        w->err = MK_E_FORMAT;
    w_u8(w, (unsigned)type);
    w_u32(w, peer);
    w_bytes(w, data, n);
    return w_done(w);
}

int mk_dec_relay(const uint8_t* msg, size_t n, int type, mk_relay_t* m)
{
    mk_r_t r;
    int rc = r_head(&r, msg, n, type);
    if (rc)
        return rc;
    m->peer = r_u32(&r);
    if (r.err)
        return r.err;
    m->data = msg + r.off;
    m->n = n - r.off;
    if (m->peer == 0 || m->n > MK_RELAY_MAX || (type == MK_M_RELAY_GONE) != (m->n == 0))
        return MK_E_FORMAT;
    return MK_E_OK;
}
