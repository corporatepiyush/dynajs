// covers: c:src/core/meshk/mk-nat.c -- NAT traversal state machine, srflx STUN, disco ping/pong, relay fallback, upgrade-to-direct, expiry, roaming, 4 NAT types simulator
#include "dyn-meshk.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

enum {
    NAT_OPEN = 0,
    NAT_FULL_CONE = 1,
    NAT_ADDR_RESTRICTED = 2,
    NAT_PORT_RESTRICTED = 3,
    NAT_SYMMETRIC = 4
};

#define SIM_MAX_NODES 8
#define SIM_MAX_MAPS 64
#define SIM_MAX_PKTS 1024

typedef struct {
    rtc_addr lan;
    rtc_addr dst;
    uint16_t ext_port;
    uint8_t used;
} nat_map_t;

typedef struct {
    int type;
    uint8_t pub_ip[4];
    uint16_t next_port;
    nat_map_t maps[SIM_MAX_MAPS];
    rtc_addr allowed_dst[SIM_MAX_MAPS];
    unsigned nallowed;
    int blackhole;
} sim_nat_t;

typedef struct {
    uint64_t deliver_ms;
    rtc_addr src;
    rtc_addr dst;
    uint8_t data[MK_DISCO_MAX];
    size_t len;
} sim_pkt_t;

typedef struct {
    uint32_t id;
    uint8_t pub[MK_KEY];
    rtc_addr lan;
    sim_nat_t nat;
    mk_nat_t* eng;
    int path_changes;
    int ep_changes;
} sim_node_t;

typedef struct {
    sim_node_t nodes[SIM_MAX_NODES];
    unsigned nnodes;
    rtc_addr stun_addr;
    sim_pkt_t queue[SIM_MAX_PKTS];
    unsigned nqueue;
    uint64_t now_ms;
    uint64_t latency_ms;
    unsigned drop_pct;
    fk_rng_t rng;
} sim_net_t;

static rtc_addr mk_ip4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    rtc_addr r;
    memset(&r, 0, sizeof r);
    r.fam = 4;
    r.port = port;
    r.ip[0] = a;
    r.ip[1] = b;
    r.ip[2] = c;
    r.ip[3] = d;
    return r;
}

static void sim_nat_init(sim_nat_t* n, int type, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t base_port)
{
    memset(n, 0, sizeof *n);
    n->type = type;
    n->pub_ip[0] = a;
    n->pub_ip[1] = b;
    n->pub_ip[2] = c;
    n->pub_ip[3] = d;
    n->next_port = base_port;
}

static rtc_addr sim_nat_outbound(sim_nat_t* n, const rtc_addr* lan, const rtc_addr* dst)
{
    unsigned i;
    rtc_addr ext;
    if (n->type == NAT_OPEN)
        return *lan;
    if (n->nallowed < SIM_MAX_MAPS) {
        int seen = 0;
        for (i = 0; i < n->nallowed; i++)
            if (rtc_addr_eq(&n->allowed_dst[i], dst))
                seen = 1;
        if (!seen)
            n->allowed_dst[n->nallowed++] = *dst;
    }
    for (i = 0; i < SIM_MAX_MAPS; i++) {
        if (!n->maps[i].used)
            continue;
        if (!rtc_addr_eq(&n->maps[i].lan, lan))
            continue;
        if (n->type == NAT_SYMMETRIC && !rtc_addr_eq(&n->maps[i].dst, dst))
            continue;
        memset(&ext, 0, sizeof ext);
        ext.fam = 4;
        memcpy(ext.ip, n->pub_ip, 4);
        ext.port = n->maps[i].ext_port;
        return ext;
    }
    for (i = 0; i < SIM_MAX_MAPS; i++) {
        if (!n->maps[i].used) {
            n->maps[i].used = 1;
            n->maps[i].lan = *lan;
            n->maps[i].dst = *dst;
            n->maps[i].ext_port = n->next_port++;
            memset(&ext, 0, sizeof ext);
            ext.fam = 4;
            memcpy(ext.ip, n->pub_ip, 4);
            ext.port = n->maps[i].ext_port;
            return ext;
        }
    }
    return *lan;
}

static int sim_nat_inbound(const sim_nat_t* n, const rtc_addr* src, const rtc_addr* dst, rtc_addr* lan_out)
{
    unsigned i;
    int mapped = -1;
    if (n->blackhole)
        return 0;
    if (n->type == NAT_OPEN) {
        *lan_out = *dst;
        return 1;
    }
    if (dst->fam != 4 || memcmp(dst->ip, n->pub_ip, 4) != 0)
        return 0;
    for (i = 0; i < SIM_MAX_MAPS; i++) {
        if (n->maps[i].used && n->maps[i].ext_port == dst->port) {
            mapped = (int)i;
            break;
        }
    }
    if (mapped < 0)
        return 0;
    if (n->type == NAT_FULL_CONE) {
        *lan_out = n->maps[mapped].lan;
        return 1;
    }
    if (n->type == NAT_ADDR_RESTRICTED) {
        for (i = 0; i < n->nallowed; i++) {
            if (rtc_addr_ip_eq(&n->allowed_dst[i], src)) {
                *lan_out = n->maps[mapped].lan;
                return 1;
            }
        }
        return 0;
    }
    if (n->type == NAT_PORT_RESTRICTED) {
        for (i = 0; i < n->nallowed; i++) {
            if (rtc_addr_eq(&n->allowed_dst[i], src)) {
                *lan_out = n->maps[mapped].lan;
                return 1;
            }
        }
        return 0;
    }
    if (n->type == NAT_SYMMETRIC) {
        if (rtc_addr_eq(&n->maps[mapped].dst, src)) {
            *lan_out = n->maps[mapped].lan;
            return 1;
        }
        return 0;
    }
    return 0;
}

static void sim_enqueue(sim_net_t* net, const rtc_addr* src, const rtc_addr* dst, const uint8_t* pkt, size_t len)
{
    sim_pkt_t* q;
    if (len > MK_DISCO_MAX || net->nqueue >= SIM_MAX_PKTS)
        return;
    if (net->drop_pct > 0 && fk_below(&net->rng, 100) < net->drop_pct)
        return;
    q = &net->queue[net->nqueue++];
    q->deliver_ms = net->now_ms + net->latency_ms;
    q->src = *src;
    q->dst = *dst;
    memcpy(q->data, pkt, len);
    q->len = len;
}

typedef struct {
    sim_net_t* net;
    unsigned idx;
} sim_emit_ctx_t;

static sim_emit_ctx_t g_emit_ctx[SIM_MAX_NODES];

static void sim_on_emit(void* ud, const mk_nat_ev_t* ev)
{
    sim_emit_ctx_t* c = ud;
    sim_node_t* node = &c->net->nodes[c->idx];
    if (ev->kind == MK_NAT_EV_SEND_UDP) {
        rtc_addr ext_src;
        if (node->nat.blackhole)
            return;
        ext_src = sim_nat_outbound(&node->nat, &node->lan, &ev->dst);
        sim_enqueue(c->net, &ext_src, &ev->dst, ev->pkt, ev->pkt_n);
    } else if (ev->kind == MK_NAT_EV_PATH_CHANGE) {
        node->path_changes++;
    } else if (ev->kind == MK_NAT_EV_ENDPOINTS_CHANGED) {
        node->ep_changes++;
    }
}

static void sim_step(sim_net_t* net, uint64_t dt_ms)
{
    unsigned i;
    net->now_ms += dt_ms;
    for (i = 0; i < net->nnodes; i++)
        mk_nat_tick(net->nodes[i].eng, net->now_ms);
    i = 0;
    while (i < net->nqueue) {
        if (net->queue[i].deliver_ms <= net->now_ms) {
            sim_pkt_t p = net->queue[i];
            net->queue[i] = net->queue[--net->nqueue];
            if (rtc_addr_eq(&p.dst, &net->stun_addr)) {
                if (mk_stun_is(p.data, p.len)) {
                    uint8_t resp[64];
                    int rlen = mk_stun_encode_resp(p.data + 8, &p.src, resp, sizeof resp);
                    if (rlen > 0)
                        sim_enqueue(net, &net->stun_addr, &p.src, resp, (size_t)rlen);
                }
            } else {
                unsigned k;
                for (k = 0; k < net->nnodes; k++) {
                    rtc_addr lan_dst;
                    sim_node_t* target = &net->nodes[k];
                    int ok = 0;
                    if (target->nat.type == NAT_OPEN) {
                        ok = rtc_addr_eq(&p.dst, &target->lan) && !target->nat.blackhole;
                    } else {
                        ok = sim_nat_inbound(&target->nat, &p.src, &p.dst, &lan_dst)
                            && rtc_addr_eq(&lan_dst, &target->lan);
                    }
                    if (ok) {
                        (void)mk_nat_on_udp(target->eng, &p.src, p.data, p.len, net->now_ms);
                        break;
                    }
                }
            }
        } else {
            i++;
        }
    }
}

static void sim_sync_eps(sim_net_t* net)
{
    unsigned i, j;
    for (i = 0; i < net->nnodes; i++) {
        rtc_addr eps[MK_MAX_EPS];
        unsigned nep = mk_nat_local_eps(net->nodes[i].eng, eps);
        for (j = 0; j < net->nnodes; j++) {
            if (i == j)
                continue;
            (void)mk_nat_peer_set(net->nodes[j].eng, net->nodes[i].id, net->nodes[i].pub, eps, nep, net->now_ms);
        }
    }
}

static int run_pair_sim(int nat_a, int nat_b, mk_nat_status_t* st_a, mk_nat_status_t* st_b, int test_roam_or_expire)
{
    sim_net_t net;
    mk_nat_cfg_t cfg;
    unsigned step;
    memset(&net, 0, sizeof net);
    net.stun_addr = mk_ip4(203, 0, 113, 1, 3478);
    net.latency_ms = 20;
    net.nnodes = 2;
    net.now_ms = 1000;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 0x1001;
    cfg.probe_interval_ms = 100;
    cfg.relay_fallback_ms = 600;
    cfg.upgrade_probe_ms = 800;
    cfg.reprobe_ms = 1500;
    cfg.direct_expire_ms = 2500;
    cfg.stun_interval_ms = 5000;
    cfg.allow_relay = 1;

    net.nodes[0].id = 1;
    memset(net.nodes[0].pub, 0x11, MK_KEY);
    net.nodes[0].lan = mk_ip4(10, 0, 1, 10, 51820);
    sim_nat_init(&net.nodes[0].nat, nat_a, 198, 51, 100, 10, 41000);
    g_emit_ctx[0].net = &net;
    g_emit_ctx[0].idx = 0;
    net.nodes[0].eng = mk_nat_new(net.nodes[0].pub, &cfg, sim_on_emit, &g_emit_ctx[0]);

    cfg.seed = 0x2002;
    net.nodes[1].id = 2;
    memset(net.nodes[1].pub, 0x22, MK_KEY);
    net.nodes[1].lan = mk_ip4(10, 0, 2, 20, 51820);
    sim_nat_init(&net.nodes[1].nat, nat_b, 198, 51, 100, 20, 42000);
    g_emit_ctx[1].net = &net;
    g_emit_ctx[1].idx = 1;
    net.nodes[1].eng = mk_nat_new(net.nodes[1].pub, &cfg, sim_on_emit, &g_emit_ctx[1]);

    if (!net.nodes[0].eng || !net.nodes[1].eng)
        return -1;
    (void)mk_nat_set_local(net.nodes[0].eng, &net.nodes[0].lan, 1);
    (void)mk_nat_set_local(net.nodes[1].eng, &net.nodes[1].lan, 1);
    (void)mk_nat_set_stun(net.nodes[0].eng, &net.stun_addr, 1);
    (void)mk_nat_set_stun(net.nodes[1].eng, &net.stun_addr, 1);

    for (step = 0; step < 5; step++)
        sim_step(&net, 25);

    sim_sync_eps(&net);

    for (step = 0; step < 40; step++)
        sim_step(&net, 25);

    (void)mk_nat_peer_status(net.nodes[0].eng, 2, st_a);
    (void)mk_nat_peer_status(net.nodes[1].eng, 1, st_b);

    if (test_roam_or_expire == 1) {
        net.nodes[1].nat.blackhole = 1;
        for (step = 0; step < 120; step++)
            sim_step(&net, 25);
        (void)mk_nat_peer_status(net.nodes[0].eng, 2, st_a);
        net.nodes[1].nat.blackhole = 0;
        for (step = 0; step < 60; step++)
            sim_step(&net, 25);
        (void)mk_nat_peer_status(net.nodes[0].eng, 2, st_b);
    } else if (test_roam_or_expire == 2) {
        sim_nat_init(&net.nodes[1].nat, NAT_FULL_CONE, 198, 51, 100, 99, 45000);
        mk_nat_roam(net.nodes[1].eng, net.now_ms);
        for (step = 0; step < 5; step++)
            sim_step(&net, 25);
        sim_sync_eps(&net);
        for (step = 0; step < 60; step++)
            sim_step(&net, 25);
        (void)mk_nat_peer_status(net.nodes[0].eng, 2, st_a);
        (void)mk_nat_peer_status(net.nodes[1].eng, 1, st_b);
    }

    mk_nat_free(net.nodes[0].eng);
    mk_nat_free(net.nodes[1].eng);
    return 0;
}

static void test_codecs(void)
{
    mk_disco_msg_t in, out;
    uint8_t buf[MK_DISCO_MAX];
    int n;
    uint8_t tid[MK_STUN_TXID], tid2[MK_STUN_TXID];
    rtc_addr mapped, mapped2;
    uint8_t sbuf[64];

    memset(&in, 0, sizeof in);
    in.type = MK_DISCO_PONG;
    memset(in.txid, 0xA5, MK_DISCO_TXID);
    memset(in.pub, 0x33, MK_KEY);
    in.has_src = 1;
    in.src = mk_ip4(198, 51, 100, 7, 54321);
    n = mk_disco_encode(&in, buf, sizeof buf);
    FK_CHECK(n > 0, "disco encode");
    FK_CHECK(mk_disco_is(buf, (size_t)n), "disco is");
    FK_CHECK(mk_disco_decode(buf, (size_t)n, &out) == MK_E_OK, "disco decode");
    FK_CHECK(out.type == MK_DISCO_PONG && out.has_src == 1 && rtc_addr_eq(&out.src, &in.src), "disco roundtrip");
    FK_CHECK(mk_disco_decode(buf, (size_t)n - 1, &out) != MK_E_OK, "disco truncated");
    buf[0] ^= 1;
    FK_CHECK(!mk_disco_is(buf, (size_t)n), "disco bad magic");

    memset(tid, 0x5A, sizeof tid);
    FK_CHECK(mk_stun_encode_req(tid, sbuf) == MK_STUN_REQ_LEN, "stun req");
    FK_CHECK(mk_stun_is(sbuf, MK_STUN_REQ_LEN), "stun is");
    mapped = mk_ip4(203, 0, 113, 42, 49152);
    n = mk_stun_encode_resp(tid, &mapped, sbuf, sizeof sbuf);
    FK_CHECK(n > 0, "stun resp encode");
    FK_CHECK(mk_stun_parse_resp(sbuf, (size_t)n, tid2, &mapped2) == MK_E_OK, "stun resp parse");
    FK_CHECK(memcmp(tid, tid2, MK_STUN_TXID) == 0 && rtc_addr_eq(&mapped, &mapped2), "stun resp roundtrip v4");

    memset(&mapped, 0, sizeof mapped);
    mapped.fam = 6;
    mapped.port = 51820;
    mapped.ip[0] = 0x20;
    mapped.ip[1] = 0x01;
    mapped.ip[15] = 0x09;
    n = mk_stun_encode_resp(tid, &mapped, sbuf, sizeof sbuf);
    FK_CHECK(n > 0 && mk_stun_parse_resp(sbuf, (size_t)n, tid2, &mapped2) == MK_E_OK, "stun resp v6");
    FK_CHECK(rtc_addr_eq(&mapped, &mapped2), "stun resp roundtrip v6");
}

static void test_nat_matrix(void)
{
    mk_nat_status_t sa, sb;

    FK_CHECK(run_pair_sim(NAT_OPEN, NAT_OPEN, &sa, &sb, 0) == 0, "open-open");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "open-open direct");

    FK_CHECK(run_pair_sim(NAT_FULL_CONE, NAT_FULL_CONE, &sa, &sb, 0) == 0, "fullcone-fullcone");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "fullcone-fullcone direct");
    FK_CHECK(sa.best_ep.ip[0] == 198 && sa.best_ep.ip[3] == 20, "fullcone srflx learned");

    FK_CHECK(run_pair_sim(NAT_ADDR_RESTRICTED, NAT_PORT_RESTRICTED, &sa, &sb, 0) == 0, "addr-port");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "addr-port hole punch direct");

    FK_CHECK(run_pair_sim(NAT_PORT_RESTRICTED, NAT_PORT_RESTRICTED, &sa, &sb, 0) == 0, "port-port");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "port-port hole punch direct");

    FK_CHECK(run_pair_sim(NAT_SYMMETRIC, NAT_FULL_CONE, &sa, &sb, 0) == 0, "sym-fullcone");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "sym-fullcone direct");

    FK_CHECK(run_pair_sim(NAT_SYMMETRIC, NAT_SYMMETRIC, &sa, &sb, 0) == 0, "sym-sym");
    FK_CHECK(sa.state == MK_NAT_RELAY && sb.state == MK_NAT_RELAY, "sym-sym relay fallback");

    FK_CHECK(run_pair_sim(NAT_FULL_CONE, NAT_FULL_CONE, &sa, &sb, 1) == 0, "expire-upgrade");
    FK_CHECK(sa.state == MK_NAT_RELAY, "direct expires to relay when blackholed");
    FK_CHECK(sb.state == MK_NAT_DIRECT, "relay upgrades back to direct when unblocked");

    FK_CHECK(run_pair_sim(NAT_SYMMETRIC, NAT_SYMMETRIC, &sa, &sb, 2) == 0, "sym-roam-upgrade");
    FK_CHECK(sa.state == MK_NAT_DIRECT && sb.state == MK_NAT_DIRECT, "roaming from symmetric upgrades to direct");
    FK_CHECK(sa.best_ep.ip[3] == 99, "roamed endpoint updated");
}

typedef struct {
    uint8_t txid[MK_DISCO_TXID];
    int captured;
} dos_cap_t;

static void dos_emit_cb(void* ud, const mk_nat_ev_t* ev)
{
    dos_cap_t* cap = (dos_cap_t*)ud;
    mk_disco_msg_t m;
    if (ev->kind != MK_NAT_EV_SEND_UDP || cap->captured)
        return;
    if (mk_disco_decode(ev->pkt, ev->pkt_n, &m) == MK_E_OK && m.type == MK_DISCO_PING) {
        memcpy(cap->txid, m.txid, MK_DISCO_TXID);
        cap->captured = 1;
    }
}

static void test_dos_hardening(void)
{
    uint8_t self[MK_KEY], peer[MK_KEY];
    mk_nat_cfg_t cfg;
    mk_nat_t* nat;
    rtc_addr cfg_ep = mk_ip4(198, 51, 100, 10, 51820);
    rtc_addr spoof;
    mk_nat_status_t st;
    uint8_t pkt[MK_DISCO_MAX];
    mk_disco_msg_t msg;
    dos_cap_t cap;
    int len, i;

    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 0xdeadbeefULL;
    memset(self, 0x11, MK_KEY);
    memset(peer, 0x22, MK_KEY);
    memset(&msg, 0, sizeof msg);
    memset(&cap, 0, sizeof cap);
    /* Capture first probe txid from primary peer_set */
    nat = mk_nat_new(self, &cfg, dos_emit_cb, &cap);
    FK_CHECK(nat != NULL, "nat alloc");
    FK_CHECK(mk_nat_peer_set(nat, 1, peer, &cfg_ep, 1, 1000) == MK_E_OK, "peer_set");
    FK_CHECK(cap.captured == 1, "primary ping txid captured");
    /* Send 64 spoofed PINGs and CALLMEs from random sources: must not grow endpoints or clobber primary probe */
    for (i = 0; i < 64; i++) {
        spoof = mk_ip4(203, 0, 113, (uint8_t)(i + 1), (uint16_t)(40000 + i));
        msg.type = (i & 1) ? MK_DISCO_PING : MK_DISCO_CALLME;
        memset(msg.txid, (uint8_t)i, MK_DISCO_TXID);
        memcpy(msg.pub, peer, MK_KEY);
        len = mk_disco_encode(&msg, pkt, sizeof pkt);
        FK_CHECK(len > 0, "encode spoof");
        FK_CHECK(mk_nat_on_udp(nat, &spoof, pkt, (size_t)len, (uint64_t)(1000 + i)) == MK_E_OK, "spoof udp");
    }
    FK_CHECK(mk_nat_peer_status(nat, 1, &st) && st.nep == 1 && st.state == MK_NAT_PROBING, "ep slots protected from unauth flood");
    /* Genuine PONG matching the original primary probe txid must still transition peer to DIRECT */
    memset(&msg, 0, sizeof msg);
    msg.type = MK_DISCO_PONG;
    memcpy(msg.txid, cap.txid, MK_DISCO_TXID);
    memcpy(msg.pub, peer, MK_KEY);
    len = mk_disco_encode(&msg, pkt, sizeof pkt);
    FK_CHECK(len > 0, "encode pong");
    FK_CHECK(mk_nat_on_udp(nat, &cfg_ep, pkt, (size_t)len, 1070) == MK_E_OK, "primary pong accepted after flood");
    FK_CHECK(mk_nat_peer_status(nat, 1, &st) && st.state == MK_NAT_DIRECT && rtc_addr_eq(&st.best_ep, &cfg_ep), "primary probe txid survived spoof flood");
    mk_nat_free(nat);
}

static void test_fuzz_loop(void)
{
    fk_rng_t r = fk_stream("meshk-nat");
    size_t iters = fk_iters(200);
    size_t i;
    uint8_t buf[256];
    for (i = 0; i < iters; i++) {
        size_t n = fk_size(&r, sizeof buf);
        fk_bytes(&r, buf, n);
        LLVMFuzzerTestOneInput(buf, n);
    }
}

int main(void)
{
    fk_init("test_meshk_nat");
    test_codecs();
    test_nat_matrix();
    test_dos_hardening();
    test_fuzz_loop();
    return fk_done("test_meshk_nat");
}
