#include "mk-nat.h"
#include "mk-wire.h"

#include <stdlib.h>

static const uint8_t k_disco_magic[MK_DISCO_MAGIC_LEN] = { 'D', 'M', 'K', 1 };

#define NAT_NONE 0xFFFFFFFFu

typedef struct {
    uint8_t txid[MK_DISCO_TXID];
    uint8_t live;
    uint64_t sent_ms;
} mk_probe_t;

typedef struct {
    uint32_t id;
    uint32_t next_id;
    uint32_t next_pub;
    uint8_t pub[MK_KEY];
    int state;
    rtc_addr ep_inl[2];
    rtc_addr* ep_ext;
    uint8_t nep;
    uint8_t ep_ext_cap;
    uint8_t phead;
    uint8_t rhead;
    uint8_t has_rev;
    rtc_addr best_ep;
    uint32_t rtt_ms;
    uint64_t probe_start_ms;
    uint64_t last_probe_ms;
    uint64_t last_rx_ms;
    uint64_t last_rev_ms;
    rtc_addr last_rev_dst;
    mk_probe_t pending[MK_NAT_MAX_PENDING];
    mk_probe_t rev[MK_NAT_REV_PENDING];
} mk_nat_peer_t;

typedef struct {
    uint8_t tid[MK_STUN_TXID];
    uint8_t live;
    uint64_t sent_ms;
} mk_stun_req_t;

struct mk_nat {
    uint8_t self_pub[MK_KEY];
    mk_nat_cfg_t cfg;
    mk_nat_emit_fn emit;
    void* ud;
    uint64_t rng;
    rtc_addr local_ep[MK_MAX_EPS];
    uint8_t nlocal;
    rtc_addr srflx;
    uint8_t has_srflx;
    rtc_addr stun_srv[MK_NAT_MAX_STUN];
    uint8_t nstun;
    mk_stun_req_t stun_req[MK_NAT_MAX_STUN];
    uint64_t last_stun_ms;
    uint8_t stun_sent;
    mk_nat_peer_t* peers;
    uint32_t* id_tab;
    uint32_t* pub_tab;
    size_t npeers;
    size_t cap;
    size_t nbuck;
};

static uint64_t nat_rand64(mk_nat_t* n)
{
    uint64_t x = n->rng;
    if (!x)
        x = UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    n->rng = x;
    return x * UINT64_C(0x2545F4914F6CDD1D);
}

static void nat_rand_bytes(mk_nat_t* n, uint8_t* out, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint64_t v = nat_rand64(n);
        size_t j;
        for (j = 0; j < 8 && i < len; j++, i++)
            out[i] = (uint8_t)(v >> (j * 8));
    }
}

static int addr_valid(const rtc_addr* a)
{
    return a && (a->fam == 4 || a->fam == 6) && a->port != 0;
}

int mk_disco_is(const uint8_t* p, size_t n)
{
    return p != NULL && n >= 5 && memcmp(p, k_disco_magic, MK_DISCO_MAGIC_LEN) == 0;
}

int mk_disco_encode(const mk_disco_msg_t* m, uint8_t* out, size_t cap)
{
    size_t off = 0;
    size_t need;
    if (!m || !out)
        return MK_E_FORMAT;
    if (m->type != MK_DISCO_PING && m->type != MK_DISCO_PONG && m->type != MK_DISCO_CALLME)
        return MK_E_FORMAT;
    need = MK_DISCO_MAGIC_LEN + 1 + MK_DISCO_TXID + MK_KEY + 1;
    if (m->has_src) {
        if (!addr_valid(&m->src))
            return MK_E_FORMAT;
        need += 1 + 2 + (size_t)(m->src.fam == 4 ? 4 : 16);
    }
    if (cap < need)
        return MK_E_FULL;
    memcpy(out + off, k_disco_magic, MK_DISCO_MAGIC_LEN);
    off += MK_DISCO_MAGIC_LEN;
    out[off++] = m->type;
    memcpy(out + off, m->txid, MK_DISCO_TXID);
    off += MK_DISCO_TXID;
    memcpy(out + off, m->pub, MK_KEY);
    off += MK_KEY;
    out[off++] = m->has_src ? 1 : 0;
    if (m->has_src) {
        size_t iplen = m->src.fam == 4 ? 4 : 16;
        out[off++] = m->src.fam;
        rtc_wr16(out + off, m->src.port);
        off += 2;
        memcpy(out + off, m->src.ip, iplen);
        off += iplen;
    }
    return (int)off;
}

int mk_disco_decode(const uint8_t* p, size_t n, mk_disco_msg_t* out)
{
    size_t off = 0;
    size_t base = MK_DISCO_MAGIC_LEN + 1 + MK_DISCO_TXID + MK_KEY + 1;
    if (!p || !out || n < base)
        return MK_E_SHORT;
    if (memcmp(p, k_disco_magic, MK_DISCO_MAGIC_LEN) != 0)
        return MK_E_FORMAT;
    memset(out, 0, sizeof *out);
    off = MK_DISCO_MAGIC_LEN;
    out->type = p[off++];
    if (out->type != MK_DISCO_PING && out->type != MK_DISCO_PONG && out->type != MK_DISCO_CALLME)
        return MK_E_FORMAT;
    memcpy(out->txid, p + off, MK_DISCO_TXID);
    off += MK_DISCO_TXID;
    memcpy(out->pub, p + off, MK_KEY);
    off += MK_KEY;
    out->has_src = p[off++];
    if (out->has_src != 0 && out->has_src != 1)
        return MK_E_FORMAT;
    if (out->has_src) {
        uint8_t fam;
        size_t iplen;
        if (n - off < 3)
            return MK_E_SHORT;
        fam = p[off++];
        if (fam != 4 && fam != 6)
            return MK_E_FORMAT;
        iplen = fam == 4 ? 4 : 16;
        if (n - off != 2 + iplen)
            return MK_E_FORMAT;
        out->src.fam = fam;
        out->src.port = rtc_rd16(p + off);
        off += 2;
        if (out->src.port == 0)
            return MK_E_FORMAT;
        memcpy(out->src.ip, p + off, iplen);
    } else if (off != n) {
        return MK_E_FORMAT;
    }
    return MK_E_OK;
}

int mk_stun_is(const uint8_t* p, size_t n)
{
    if (!p || n < MK_STUN_REQ_LEN)
        return 0;
    if ((p[0] & 0xC0u) != 0)
        return 0;
    return rtc_rd32(p + 4) == MK_STUN_MAGIC;
}

int mk_stun_encode_req(const uint8_t tid[MK_STUN_TXID], uint8_t out[MK_STUN_REQ_LEN])
{
    if (!tid || !out)
        return MK_E_FORMAT;
    rtc_wr16(out, 0x0001u);
    rtc_wr16(out + 2, 0u);
    rtc_wr32(out + 4, MK_STUN_MAGIC);
    memcpy(out + 8, tid, MK_STUN_TXID);
    return MK_STUN_REQ_LEN;
}

int mk_stun_encode_resp(const uint8_t tid[MK_STUN_TXID], const rtc_addr* mapped, uint8_t* out, size_t cap)
{
    size_t alen;
    size_t total;
    size_t i;
    if (!tid || !out || !addr_valid(mapped))
        return MK_E_FORMAT;
    alen = mapped->fam == 4 ? 8 : 20;
    total = MK_STUN_REQ_LEN + 4 + alen;
    if (cap < total)
        return MK_E_FULL;
    rtc_wr16(out, 0x0101u);
    rtc_wr16(out + 2, (uint32_t)(4 + alen));
    rtc_wr32(out + 4, MK_STUN_MAGIC);
    memcpy(out + 8, tid, MK_STUN_TXID);
    rtc_wr16(out + 20, 0x0020u);
    rtc_wr16(out + 22, (uint32_t)alen);
    out[24] = 0;
    out[25] = mapped->fam == 4 ? 0x01u : 0x02u;
    rtc_wr16(out + 26, (uint32_t)(mapped->port ^ (uint16_t)(MK_STUN_MAGIC >> 16)));
    if (mapped->fam == 4) {
        for (i = 0; i < 4; i++)
            out[28 + i] = (uint8_t)(mapped->ip[i] ^ out[4 + i]);
    } else {
        for (i = 0; i < 4; i++)
            out[28 + i] = (uint8_t)(mapped->ip[i] ^ out[4 + i]);
        for (i = 0; i < 12; i++)
            out[32 + i] = (uint8_t)(mapped->ip[4 + i] ^ tid[i]);
    }
    return (int)total;
}

static int stun_parse_addr_attr(const uint8_t* v, size_t len, int xored, const uint8_t hdr[20], rtc_addr* out)
{
    uint8_t fam;
    uint16_t port;
    size_t i;
    if (len < 4)
        return MK_E_FORMAT;
    fam = v[1];
    port = rtc_rd16(v + 2);
    if (xored)
        port ^= (uint16_t)(MK_STUN_MAGIC >> 16);
    if (port == 0)
        return MK_E_FORMAT;
    memset(out, 0, sizeof *out);
    out->port = port;
    if (fam == 0x01u) {
        if (len != 8)
            return MK_E_FORMAT;
        out->fam = 4;
        for (i = 0; i < 4; i++)
            out->ip[i] = xored ? (uint8_t)(v[4 + i] ^ hdr[4 + i]) : v[4 + i];
        return MK_E_OK;
    }
    if (fam == 0x02u) {
        if (len != 20)
            return MK_E_FORMAT;
        out->fam = 6;
        for (i = 0; i < 16; i++)
            out->ip[i] = xored ? (uint8_t)(v[4 + i] ^ hdr[4 + i]) : v[4 + i];
        return MK_E_OK;
    }
    return MK_E_FORMAT;
}

int mk_stun_parse_resp(const uint8_t* p, size_t n, uint8_t tid_out[MK_STUN_TXID], rtc_addr* mapped_out)
{
    uint16_t mtype;
    uint16_t mlen;
    size_t off = MK_STUN_REQ_LEN;
    int got_xor = 0;
    int got_plain = 0;
    rtc_addr xor_addr;
    rtc_addr plain_addr;
    if (!p || !tid_out || !mapped_out || !mk_stun_is(p, n))
        return MK_E_FORMAT;
    mtype = rtc_rd16(p);
    mlen = rtc_rd16(p + 2);
    if (mtype != 0x0101u || (mlen & 3u) != 0 || (size_t)mlen + MK_STUN_REQ_LEN != n)
        return MK_E_FORMAT;
    memcpy(tid_out, p + 8, MK_STUN_TXID);
    memset(&xor_addr, 0, sizeof xor_addr);
    memset(&plain_addr, 0, sizeof plain_addr);
    while (off < n) {
        uint16_t atype;
        uint16_t alen;
        size_t padded;
        if (n - off < 4)
            return MK_E_FORMAT;
        atype = rtc_rd16(p + off);
        alen = rtc_rd16(p + off + 2);
        off += 4;
        padded = ((size_t)alen + 3u) & ~(size_t)3u;
        if (padded > n - off)
            return MK_E_FORMAT;
        if (atype == 0x0020u && !got_xor) {
            if (stun_parse_addr_attr(p + off, alen, 1, p, &xor_addr) == MK_E_OK)
                got_xor = 1;
        } else if (atype == 0x0001u && !got_plain) {
            if (stun_parse_addr_attr(p + off, alen, 0, p, &plain_addr) == MK_E_OK)
                got_plain = 1;
        }
        off += padded;
    }
    if (got_xor) {
        *mapped_out = xor_addr;
        return MK_E_OK;
    }
    if (got_plain) {
        *mapped_out = plain_addr;
        return MK_E_OK;
    }
    return MK_E_FORMAT;
}

static void nat_emit(const mk_nat_t* n, const mk_nat_ev_t* ev)
{
    if (n->emit)
        n->emit(n->ud, ev);
}

static void nat_emit_udp(const mk_nat_t* n, uint32_t peer_id, const rtc_addr* dst, const uint8_t* pkt, size_t pkt_n)
{
    mk_nat_ev_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = MK_NAT_EV_SEND_UDP;
    ev.peer_id = peer_id;
    ev.dst = *dst;
    ev.pkt = pkt;
    ev.pkt_n = pkt_n;
    nat_emit(n, &ev);
}

static void nat_set_state(mk_nat_t* n, mk_nat_peer_t* p, int next_state)
{
    mk_nat_ev_t ev;
    if (p->state == next_state)
        return;
    p->state = next_state;
    if (next_state != MK_NAT_DIRECT) {
        memset(&p->best_ep, 0, sizeof p->best_ep);
        p->rtt_ms = 0;
    }
    memset(&ev, 0, sizeof ev);
    ev.kind = MK_NAT_EV_PATH_CHANGE;
    ev.peer_id = p->id;
    ev.state = p->state;
    ev.dst = p->best_ep;
    nat_emit(n, &ev);
}

static inline uint32_t nat_hash_id(const mk_nat_t* n, uint32_t id)
{
    uint64_t h = (uint64_t)id ^ n->cfg.seed;
    h = (h ^ (h >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    h = (h ^ (h >> 27)) * UINT64_C(0x94d049bb133111eb);
    h ^= h >> 31;
    return (uint32_t)h & (uint32_t)(n->nbuck - 1u);
}

static inline uint32_t nat_hash_pub(const mk_nat_t* n, const uint8_t pub[MK_KEY])
{
    uint64_t a, b, c, d, h;
    memcpy(&a, pub, 8);
    memcpy(&b, pub + 8, 8);
    memcpy(&c, pub + 16, 8);
    memcpy(&d, pub + 24, 8);
    h = a ^ (b * UINT64_C(0x9e3779b97f4a7c15)) ^ (c * UINT64_C(0xbf58476d1ce4e5b9)) ^ d ^ n->cfg.seed;
    h = (h ^ (h >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    h = (h ^ (h >> 27)) * UINT64_C(0x94d049bb133111eb);
    h ^= h >> 31;
    return (uint32_t)h & (uint32_t)(n->nbuck - 1u);
}

static void nat_hash_attach(mk_nat_t* n, uint32_t idx)
{
    mk_nat_peer_t* p = &n->peers[idx];
    uint32_t bi = nat_hash_id(n, p->id);
    uint32_t bp = nat_hash_pub(n, p->pub);
    p->next_id = n->id_tab[bi];
    n->id_tab[bi] = idx;
    p->next_pub = n->pub_tab[bp];
    n->pub_tab[bp] = idx;
}

static void nat_hash_detach_id(mk_nat_t* n, uint32_t idx, uint32_t id)
{
    uint32_t* pp = &n->id_tab[nat_hash_id(n, id)];
    while (*pp != NAT_NONE && *pp != idx)
        pp = &n->peers[*pp].next_id;
    if (*pp == idx)
        *pp = n->peers[idx].next_id;
}

static void nat_hash_detach_pub(mk_nat_t* n, uint32_t idx, const uint8_t pub[MK_KEY])
{
    uint32_t* pp = &n->pub_tab[nat_hash_pub(n, pub)];
    while (*pp != NAT_NONE && *pp != idx)
        pp = &n->peers[*pp].next_pub;
    if (*pp == idx)
        *pp = n->peers[idx].next_pub;
}

static int nat_hash_grow(mk_nat_t* n, size_t want)
{
    size_t i;
    uint32_t *it, *pt;
    it = mk_realloc_arr(NULL, want, sizeof *it);
    pt = mk_realloc_arr(NULL, want, sizeof *pt);
    if (!it || !pt) {
        free(it);
        free(pt);
        return MK_E_NOMEM;
    }
    for (i = 0; i < want; i++) {
        it[i] = NAT_NONE;
        pt[i] = NAT_NONE;
    }
    free(n->id_tab);
    free(n->pub_tab);
    n->id_tab = it;
    n->pub_tab = pt;
    n->nbuck = want;
    for (i = 0; i < n->npeers; i++)
        nat_hash_attach(n, (uint32_t)i);
    return MK_E_OK;
}

static mk_nat_peer_t* find_peer_id(mk_nat_t* n, uint32_t id)
{
    uint32_t idx;
    if (!n->nbuck)
        return NULL;
    for (idx = n->id_tab[nat_hash_id(n, id)]; idx != NAT_NONE; idx = n->peers[idx].next_id)
        if (n->peers[idx].id == id)
            return &n->peers[idx];
    return NULL;
}

static const mk_nat_peer_t* find_peer_id_c(const mk_nat_t* n, uint32_t id)
{
    uint32_t idx;
    if (!n->nbuck)
        return NULL;
    for (idx = n->id_tab[nat_hash_id(n, id)]; idx != NAT_NONE; idx = n->peers[idx].next_id)
        if (n->peers[idx].id == id)
            return &n->peers[idx];
    return NULL;
}

static mk_nat_peer_t* find_peer_pub(mk_nat_t* n, const uint8_t pub[MK_KEY])
{
    uint32_t idx;
    if (!n->nbuck)
        return NULL;
    for (idx = n->pub_tab[nat_hash_pub(n, pub)]; idx != NAT_NONE; idx = n->peers[idx].next_pub)
        if (mk_ct_eq(n->peers[idx].pub, pub, MK_KEY))
            return &n->peers[idx];
    return NULL;
}

static inline const rtc_addr* peer_ep_c(const mk_nat_peer_t* p, unsigned idx)
{
    return idx < 2u ? &p->ep_inl[idx] : &p->ep_ext[idx - 2u];
}

static int peer_set_eps(mk_nat_peer_t* p, const rtc_addr* eps, unsigned nc)
{
    unsigned i;
    if (nc > 2u) {
        unsigned need = nc - 2u;
        if (need > p->ep_ext_cap) {
            rtc_addr* ne = mk_realloc_arr(p->ep_ext, need, sizeof *ne);
            if (!ne)
                return MK_E_NOMEM;
            p->ep_ext = ne;
            p->ep_ext_cap = (uint8_t)need;
        }
    }
    p->nep = (uint8_t)nc;
    for (i = 0; i < nc; i++) {
        if (i < 2u)
            p->ep_inl[i] = eps[i];
        else
            p->ep_ext[i - 2u] = eps[i];
    }
    return MK_E_OK;
}

static int peer_has_ep(const mk_nat_peer_t* p, const rtc_addr* a)
{
    unsigned i;
    for (i = 0; i < p->nep; i++)
        if (rtc_addr_eq(peer_ep_c(p, i), a))
            return 1;
    return 0;
}

static void peer_add_ep(mk_nat_peer_t* p, const rtc_addr* a)
{
    if (!addr_valid(a) || peer_has_ep(p, a) || p->nep >= MK_MAX_EPS)
        return;
    if (p->nep < 2u) {
        p->ep_inl[p->nep++] = *a;
        return;
    }
    {
        unsigned need = (unsigned)(p->nep - 1u);
        if (need > p->ep_ext_cap) {
            unsigned ncap = need < 6u ? 6u : (MK_MAX_EPS - 2u);
            rtc_addr* ne = mk_realloc_arr(p->ep_ext, ncap, sizeof *ne);
            if (!ne)
                return;
            p->ep_ext = ne;
            p->ep_ext_cap = (uint8_t)ncap;
        }
        p->ep_ext[p->nep - 2u] = *a;
        p->nep++;
    }
}

static void nat_send_probe(mk_nat_t* n, mk_nat_peer_t* p, const rtc_addr* dst, uint64_t now_ms, int is_rev)
{
    mk_disco_msg_t msg;
    uint8_t buf[MK_DISCO_MAX];
    int len;
    mk_probe_t* slot;
    if (!addr_valid(dst))
        return;
    memset(&msg, 0, sizeof msg);
    msg.type = MK_DISCO_PING;
    nat_rand_bytes(n, msg.txid, MK_DISCO_TXID);
    memcpy(msg.pub, n->self_pub, MK_KEY);
    len = mk_disco_encode(&msg, buf, sizeof buf);
    if (len <= 0)
        return;
    if (is_rev) {
        slot = &p->rev[p->rhead];
        p->rhead = (uint8_t)((p->rhead + 1u) % MK_NAT_REV_PENDING);
    } else {
        slot = &p->pending[p->phead];
        p->phead = (uint8_t)((p->phead + 1u) % MK_NAT_MAX_PENDING);
    }
    memcpy(slot->txid, msg.txid, MK_DISCO_TXID);
    slot->sent_ms = now_ms;
    slot->live = 1;
    nat_emit_udp(n, p->id, dst, buf, (size_t)len);
}

static void nat_send_ping(mk_nat_t* n, mk_nat_peer_t* p, const rtc_addr* dst, uint64_t now_ms)
{
    nat_send_probe(n, p, dst, now_ms, 0);
}

static void nat_probe_all(mk_nat_t* n, mk_nat_peer_t* p, uint64_t now_ms)
{
    unsigned i;
    p->last_probe_ms = now_ms;
    for (i = 0; i < p->nep; i++)
        nat_send_probe(n, p, peer_ep_c(p, i), now_ms, 0);
}

static void nat_send_stun_all(mk_nat_t* n, uint64_t now_ms)
{
    unsigned i;
    if (n->nstun == 0)
        return;
    n->last_stun_ms = now_ms;
    n->stun_sent = 1;
    for (i = 0; i < n->nstun; i++) {
        uint8_t req[MK_STUN_REQ_LEN];
        nat_rand_bytes(n, n->stun_req[i].tid, MK_STUN_TXID);
        n->stun_req[i].sent_ms = now_ms;
        n->stun_req[i].live = 1;
        if (mk_stun_encode_req(n->stun_req[i].tid, req) == MK_STUN_REQ_LEN)
            nat_emit_udp(n, 0, &n->stun_srv[i], req, MK_STUN_REQ_LEN);
    }
}

mk_nat_t* mk_nat_new(const uint8_t self_pub[MK_KEY], const mk_nat_cfg_t* cfg, mk_nat_emit_fn emit, void* ud)
{
    mk_nat_t* n;
    if (!self_pub || mk_key_zero(self_pub))
        return NULL;
    n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    memcpy(n->self_pub, self_pub, MK_KEY);
    n->emit = emit;
    n->ud = ud;
    n->cfg.probe_interval_ms = 250;
    n->cfg.relay_fallback_ms = 1500;
    n->cfg.upgrade_probe_ms = 5000;
    n->cfg.reprobe_ms = 10000;
    n->cfg.direct_expire_ms = 15000;
    n->cfg.stun_interval_ms = 15000;
    n->cfg.allow_relay = 1;
    if (cfg) {
        if (cfg->seed)
            n->cfg.seed = cfg->seed;
        if (cfg->probe_interval_ms)
            n->cfg.probe_interval_ms = cfg->probe_interval_ms;
        if (cfg->relay_fallback_ms)
            n->cfg.relay_fallback_ms = cfg->relay_fallback_ms;
        if (cfg->upgrade_probe_ms)
            n->cfg.upgrade_probe_ms = cfg->upgrade_probe_ms;
        if (cfg->reprobe_ms)
            n->cfg.reprobe_ms = cfg->reprobe_ms;
        if (cfg->direct_expire_ms)
            n->cfg.direct_expire_ms = cfg->direct_expire_ms;
        if (cfg->stun_interval_ms)
            n->cfg.stun_interval_ms = cfg->stun_interval_ms;
        n->cfg.allow_relay = cfg->allow_relay ? 1 : 0;
    }
    n->rng = n->cfg.seed ? n->cfg.seed : UINT64_C(0x243f6a8885a308d3);
    return n;
}

void mk_nat_free(mk_nat_t* n)
{
    size_t i;
    if (!n)
        return;
    for (i = 0; i < n->npeers; i++)
        free(n->peers[i].ep_ext);
    free(n->peers);
    free(n->id_tab);
    free(n->pub_tab);
    free(n);
}

int mk_nat_set_local(mk_nat_t* n, const rtc_addr* eps, unsigned nep)
{
    unsigned i;
    unsigned out = 0;
    if (!n || (nep > 0 && !eps))
        return MK_E_FORMAT;
    if (nep > MK_MAX_EPS)
        nep = MK_MAX_EPS;
    for (i = 0; i < nep; i++) {
        unsigned j;
        int dup = 0;
        if (!addr_valid(&eps[i]))
            continue;
        for (j = 0; j < out; j++)
            if (rtc_addr_eq(&n->local_ep[j], &eps[i]))
                dup = 1;
        if (!dup)
            n->local_ep[out++] = eps[i];
    }
    n->nlocal = (uint8_t)out;
    return MK_E_OK;
}

void mk_nat_set_self_pub(mk_nat_t* n, const uint8_t self_pub[MK_KEY])
{
    if (!n || !self_pub || mk_key_zero(self_pub))
        return;
    memcpy(n->self_pub, self_pub, MK_KEY);
}

int mk_nat_set_stun(mk_nat_t* n, const rtc_addr* servers, unsigned nservers)
{
    unsigned i;
    unsigned out = 0;
    if (!n || (nservers > 0 && !servers))
        return MK_E_FORMAT;
    if (nservers > MK_NAT_MAX_STUN)
        nservers = MK_NAT_MAX_STUN;
    for (i = 0; i < nservers; i++) {
        if (!addr_valid(&servers[i]))
            continue;
        n->stun_srv[out++] = servers[i];
    }
    n->nstun = (uint8_t)out;
    n->stun_sent = 0;
    memset(n->stun_req, 0, sizeof n->stun_req);
    return MK_E_OK;
}

unsigned mk_nat_local_eps(const mk_nat_t* n, rtc_addr out[MK_MAX_EPS])
{
    unsigned i;
    unsigned k = 0;
    if (!n || !out)
        return 0;
    if (n->has_srflx && addr_valid(&n->srflx))
        out[k++] = n->srflx;
    for (i = 0; i < n->nlocal && k < MK_MAX_EPS; i++) {
        if (k > 0 && rtc_addr_eq(&out[0], &n->local_ep[i]))
            continue;
        out[k++] = n->local_ep[i];
    }
    return k;
}

int mk_nat_has_srflx(const mk_nat_t* n, rtc_addr* out)
{
    if (!n || !n->has_srflx)
        return 0;
    if (out)
        *out = n->srflx;
    return 1;
}

int mk_nat_peer_set(mk_nat_t* n, uint32_t peer_id, const uint8_t pub[MK_KEY], const rtc_addr* eps, unsigned nep, uint64_t now_ms)
{
    mk_nat_peer_t* p;
    unsigned i;
    int changed = 0;
    int is_new = 0;
    if (!n || !peer_id || !pub || mk_key_zero(pub) || (nep > 0 && !eps))
        return MK_E_FORMAT;
    p = find_peer_id(n, peer_id);
    if (!p) {
        if (n->npeers >= MK_NAT_MAX_PEERS)
            return MK_E_LIMIT;
        if (!n->nbuck || (n->npeers + 1u) * 2u > n->nbuck) {
            size_t want = n->nbuck ? n->nbuck * 2u : 32u;
            if (want > MK_NAT_MAX_PEERS * 2u)
                want = MK_NAT_MAX_PEERS * 2u;
            if (nat_hash_grow(n, want) != MK_E_OK)
                return MK_E_NOMEM;
        }
        if (n->npeers == n->cap) {
            size_t ncap = n->cap ? n->cap * 2 : 16;
            mk_nat_peer_t* np;
            if (ncap > MK_NAT_MAX_PEERS)
                ncap = MK_NAT_MAX_PEERS;
            np = mk_realloc_arr(n->peers, ncap, sizeof *np);
            if (!np)
                return MK_E_NOMEM;
            n->peers = np;
            n->cap = ncap;
        }
        p = &n->peers[n->npeers++];
        memset(p, 0, sizeof *p);
        p->id = peer_id;
        memcpy(p->pub, pub, MK_KEY);
        p->state = MK_NAT_NONE;
        nat_hash_attach(n, (uint32_t)(n->npeers - 1u));
        is_new = 1;
    } else if (!mk_ct_eq(p->pub, pub, MK_KEY)) {
        uint32_t idx = (uint32_t)(p - n->peers);
        nat_hash_detach_pub(n, idx, p->pub);
        memcpy(p->pub, pub, MK_KEY);
        {
            uint32_t bp = nat_hash_pub(n, p->pub);
            p->next_pub = n->pub_tab[bp];
            n->pub_tab[bp] = idx;
        }
        changed = 1;
    }
    if (nep > MK_MAX_EPS)
        nep = MK_MAX_EPS;
    {
        rtc_addr clean[MK_MAX_EPS];
        unsigned nc = 0;
        for (i = 0; i < nep; i++) {
            unsigned j;
            int dup = 0;
            if (!addr_valid(&eps[i]))
                continue;
            for (j = 0; j < nc; j++)
                if (rtc_addr_eq(&clean[j], &eps[i]))
                    dup = 1;
            if (!dup)
                clean[nc++] = eps[i];
        }
        if (nc != p->nep) {
            changed = 1;
        } else {
            for (i = 0; i < nc; i++)
                if (!rtc_addr_eq(&clean[i], peer_ep_c(p, i)))
                    changed = 1;
        }
        if (changed) {
            if (peer_set_eps(p, clean, nc) != MK_E_OK) {
                if (is_new) {
                    uint32_t idx = (uint32_t)(--n->npeers);
                    nat_hash_detach_id(n, idx, p->id);
                    nat_hash_detach_pub(n, idx, p->pub);
                }
                return MK_E_NOMEM;
            }
        }
    }
    if (p->nep == 0) {
        if (n->cfg.allow_relay)
            nat_set_state(n, p, MK_NAT_RELAY);
        else
            nat_set_state(n, p, MK_NAT_NONE);
        return MK_E_OK;
    }
    if (is_new || changed || p->state == MK_NAT_NONE) {
        if (p->state == MK_NAT_DIRECT && !peer_has_ep(p, &p->best_ep)) {
            p->probe_start_ms = now_ms;
            nat_set_state(n, p, MK_NAT_PROBING);
            nat_probe_all(n, p, now_ms);
        } else if (p->state == MK_NAT_NONE) {
            p->probe_start_ms = now_ms;
            nat_set_state(n, p, MK_NAT_PROBING);
            nat_probe_all(n, p, now_ms);
        } else {
            nat_probe_all(n, p, now_ms);
        }
    }
    return MK_E_OK;
}

int mk_nat_peer_del(mk_nat_t* n, uint32_t peer_id)
{
    mk_nat_peer_t* p;
    uint32_t idx, last;
    if (!n || !peer_id)
        return 0;
    p = find_peer_id(n, peer_id);
    if (!p)
        return 0;
    idx = (uint32_t)(p - n->peers);
    last = (uint32_t)(n->npeers - 1u);
    nat_hash_detach_id(n, idx, p->id);
    nat_hash_detach_pub(n, idx, p->pub);
    free(p->ep_ext);
    if (idx != last) {
        nat_hash_detach_id(n, last, n->peers[last].id);
        nat_hash_detach_pub(n, last, n->peers[last].pub);
        n->peers[idx] = n->peers[last];
        n->npeers--;
        nat_hash_attach(n, idx);
    } else {
        n->npeers--;
    }
    return 1;
}

int mk_nat_peer_status(const mk_nat_t* n, uint32_t peer_id, mk_nat_status_t* out)
{
    const mk_nat_peer_t* p;
    if (!n || !out)
        return 0;
    p = find_peer_id_c(n, peer_id);
    if (!p)
        return 0;
    memset(out, 0, sizeof *out);
    out->peer_id = p->id;
    out->state = p->state;
    out->best_ep = p->best_ep;
    out->rtt_ms = p->rtt_ms;
    out->last_rx_ms = p->last_rx_ms;
    out->nep = p->nep;
    return 1;
}

int mk_nat_peer_data_rx(mk_nat_t* n, uint32_t peer_id, const rtc_addr* src, uint64_t now_ms)
{
    mk_nat_peer_t* p;
    if (!n || !peer_id)
        return 0;
    p = find_peer_id(n, peer_id);
    if (!p)
        return 0;
    if (src && addr_valid(src)) {
        peer_add_ep(p, src);
        p->last_rx_ms = now_ms;
        if (p->state == MK_NAT_DIRECT && !rtc_addr_eq(&p->best_ep, src)) {
            p->best_ep = *src;
            nat_send_ping(n, p, src, now_ms);
        }
    }
    return 1;
}

static int handle_stun_resp(mk_nat_t* n, const uint8_t* pkt, size_t pkt_n)
{
    uint8_t tid[MK_STUN_TXID];
    rtc_addr mapped;
    unsigned i;
    int matched = 0;
    if (mk_stun_parse_resp(pkt, pkt_n, tid, &mapped) != MK_E_OK)
        return MK_E_FORMAT;
    for (i = 0; i < n->nstun; i++) {
        if (n->stun_req[i].live && mk_ct_eq(n->stun_req[i].tid, tid, MK_STUN_TXID)) {
            n->stun_req[i].live = 0;
            matched = 1;
            break;
        }
    }
    if (!matched)
        return MK_E_AUTH;
    if (!n->has_srflx || !rtc_addr_eq(&n->srflx, &mapped)) {
        mk_nat_ev_t ev;
        n->srflx = mapped;
        n->has_srflx = 1;
        memset(&ev, 0, sizeof ev);
        ev.kind = MK_NAT_EV_ENDPOINTS_CHANGED;
        ev.dst = mapped;
        nat_emit(n, &ev);
    }
    return MK_E_OK;
}

int mk_nat_on_udp(mk_nat_t* n, const rtc_addr* src, const uint8_t* pkt, size_t pkt_n, uint64_t now_ms)
{
    mk_disco_msg_t msg;
    mk_nat_peer_t* p;
    if (!n || !addr_valid(src) || !pkt || pkt_n == 0)
        return MK_E_FORMAT;
    if (mk_stun_is(pkt, pkt_n))
        return handle_stun_resp(n, pkt, pkt_n);
    if (!mk_disco_is(pkt, pkt_n))
        return MK_E_FORMAT;
    if (mk_disco_decode(pkt, pkt_n, &msg) != MK_E_OK)
        return MK_E_FORMAT;
    p = find_peer_pub(n, msg.pub);
    if (!p)
        return MK_E_AUTH;
    if (msg.type == MK_DISCO_PING) {
        mk_disco_msg_t pong;
        uint8_t out[MK_DISCO_MAX];
        int len;
        memset(&pong, 0, sizeof pong);
        pong.type = MK_DISCO_PONG;
        memcpy(pong.txid, msg.txid, MK_DISCO_TXID);
        memcpy(pong.pub, n->self_pub, MK_KEY);
        pong.has_src = 1;
        pong.src = *src;
        len = mk_disco_encode(&pong, out, sizeof out);
        if (len > 0)
            nat_emit_udp(n, p->id, src, out, (size_t)len);
        if ((p->state != MK_NAT_DIRECT || !rtc_addr_eq(&p->best_ep, src))
            && !(p->has_rev && p->last_rev_ms == now_ms && rtc_addr_eq(&p->last_rev_dst, src))) {
            p->has_rev = 1;
            p->last_rev_ms = now_ms;
            p->last_rev_dst = *src;
            nat_send_probe(n, p, src, now_ms, 1);
        }
        return MK_E_OK;
    }
    if (msg.type == MK_DISCO_PONG) {
        unsigned i;
        mk_probe_t* hit = NULL;
        uint64_t rtt = 0;
        for (i = 0; i < MK_NAT_MAX_PENDING; i++) {
            if (p->pending[i].live && mk_ct_eq(p->pending[i].txid, msg.txid, MK_DISCO_TXID)) {
                hit = &p->pending[i];
                break;
            }
        }
        if (!hit) {
            for (i = 0; i < MK_NAT_REV_PENDING; i++) {
                if (p->rev[i].live && mk_ct_eq(p->rev[i].txid, msg.txid, MK_DISCO_TXID)) {
                    hit = &p->rev[i];
                    break;
                }
            }
        }
        if (!hit)
            return MK_E_AUTH;
        if (now_ms >= hit->sent_ms)
            rtt = now_ms - hit->sent_ms;
        if (rtt > UINT32_MAX)
            rtt = UINT32_MAX;
        hit->live = 0;
        peer_add_ep(p, src);
        p->last_rx_ms = now_ms;
        if (p->state != MK_NAT_DIRECT) {
            p->best_ep = *src;
            p->rtt_ms = (uint32_t)rtt;
            nat_set_state(n, p, MK_NAT_DIRECT);
        } else if (rtc_addr_eq(&p->best_ep, src) || (uint32_t)rtt < p->rtt_ms) {
            int ep_changed = !rtc_addr_eq(&p->best_ep, src);
            p->best_ep = *src;
            p->rtt_ms = (uint32_t)rtt;
            if (ep_changed) {
                mk_nat_ev_t ev;
                memset(&ev, 0, sizeof ev);
                ev.kind = MK_NAT_EV_PATH_CHANGE;
                ev.peer_id = p->id;
                ev.state = p->state;
                ev.dst = p->best_ep;
                nat_emit(n, &ev);
            }
        }
        return MK_E_OK;
    }
    if (msg.type == MK_DISCO_CALLME) {
        if (!(p->has_rev && p->last_rev_ms == now_ms && rtc_addr_eq(&p->last_rev_dst, src))) {
            p->has_rev = 1;
            p->last_rev_ms = now_ms;
            p->last_rev_dst = *src;
            nat_send_probe(n, p, src, now_ms, 1);
        }
        return MK_E_OK;
    }
    return MK_E_FORMAT;
}

int mk_nat_on_callme(mk_nat_t* n, uint32_t peer_id, const rtc_addr* eps, unsigned nep, uint64_t now_ms)
{
    mk_nat_peer_t* p;
    unsigned i;
    if (!n || !peer_id || (nep > 0 && !eps))
        return MK_E_FORMAT;
    p = find_peer_id(n, peer_id);
    if (!p)
        return MK_E_AUTH;
    if (nep > MK_MAX_EPS)
        nep = MK_MAX_EPS;
    for (i = 0; i < nep; i++)
        peer_add_ep(p, &eps[i]);
    nat_probe_all(n, p, now_ms);
    return MK_E_OK;
}

void mk_nat_tick(mk_nat_t* n, uint64_t now_ms)
{
    size_t i;
    if (!n)
        return;
    if (n->nstun > 0 && (!n->stun_sent || (now_ms >= n->last_stun_ms && now_ms - n->last_stun_ms >= n->cfg.stun_interval_ms)))
        nat_send_stun_all(n, now_ms);
    for (i = 0; i < n->npeers; i++) {
        mk_nat_peer_t* p = &n->peers[i];
        if (p->state == MK_NAT_PROBING) {
            if (n->cfg.allow_relay && now_ms >= p->probe_start_ms
                && now_ms - p->probe_start_ms >= n->cfg.relay_fallback_ms) {
                nat_set_state(n, p, MK_NAT_RELAY);
                p->last_probe_ms = now_ms;
            } else if (now_ms >= p->last_probe_ms && now_ms - p->last_probe_ms >= n->cfg.probe_interval_ms) {
                nat_probe_all(n, p, now_ms);
            }
        } else if (p->state == MK_NAT_DIRECT) {
            if (now_ms >= p->last_rx_ms && now_ms - p->last_rx_ms >= n->cfg.direct_expire_ms) {
                if (n->cfg.allow_relay) {
                    nat_set_state(n, p, MK_NAT_RELAY);
                } else {
                    p->probe_start_ms = now_ms;
                    nat_set_state(n, p, MK_NAT_PROBING);
                }
                nat_probe_all(n, p, now_ms);
            } else if (now_ms >= p->last_rx_ms && now_ms - p->last_rx_ms >= n->cfg.reprobe_ms
                && now_ms >= p->last_probe_ms && now_ms - p->last_probe_ms >= n->cfg.probe_interval_ms) {
                nat_send_ping(n, p, &p->best_ep, now_ms);
                p->last_probe_ms = now_ms;
            }
        } else if (p->state == MK_NAT_RELAY) {
            if (p->nep > 0 && now_ms >= p->last_probe_ms && now_ms - p->last_probe_ms >= n->cfg.upgrade_probe_ms)
                nat_probe_all(n, p, now_ms);
        }
    }
}

void mk_nat_roam(mk_nat_t* n, uint64_t now_ms)
{
    size_t i;
    if (!n)
        return;
    if (n->has_srflx) {
        mk_nat_ev_t ev;
        n->has_srflx = 0;
        memset(&n->srflx, 0, sizeof n->srflx);
        memset(&ev, 0, sizeof ev);
        ev.kind = MK_NAT_EV_ENDPOINTS_CHANGED;
        nat_emit(n, &ev);
    }
    n->stun_sent = 0;
    nat_send_stun_all(n, now_ms);
    for (i = 0; i < n->npeers; i++) {
        mk_nat_peer_t* p = &n->peers[i];
        memset(p->pending, 0, sizeof p->pending);
        memset(p->rev, 0, sizeof p->rev);
        p->phead = 0;
        p->rhead = 0;
        p->has_rev = 0;
        if (p->nep > 0) {
            if (p->state == MK_NAT_DIRECT) {
                p->probe_start_ms = now_ms;
                nat_set_state(n, p, MK_NAT_PROBING);
            }
            nat_probe_all(n, p, now_ms);
        }
    }
}

size_t mk_nat_peer_count(const mk_nat_t* n)
{
    return n ? n->npeers : 0;
}
