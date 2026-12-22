#include "dyn-meshk.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    size_t udps;
    size_t changes;
    size_t ep_changes;
} fz_nat_obs_t;

static void fz_nat_emit(void* ud, const mk_nat_ev_t* ev)
{
    fz_nat_obs_t* obs = ud;
    if (!ev)
        abort();
    if (ev->kind == MK_NAT_EV_SEND_UDP) {
        if (!ev->pkt || ev->pkt_n == 0 || (ev->dst.fam != 4 && ev->dst.fam != 6) || ev->dst.port == 0)
            abort();
        obs->udps++;
    } else if (ev->kind == MK_NAT_EV_PATH_CHANGE) {
        if (ev->state < MK_NAT_NONE || ev->state > MK_NAT_RELAY)
            abort();
        if (ev->state == MK_NAT_DIRECT && ((ev->dst.fam != 4 && ev->dst.fam != 6) || ev->dst.port == 0))
            abort();
        obs->changes++;
    } else if (ev->kind == MK_NAT_EV_ENDPOINTS_CHANGED) {
        obs->ep_changes++;
    } else {
        abort();
    }
}

static rtc_addr fz_addr(const uint8_t* p, size_t n)
{
    rtc_addr a;
    memset(&a, 0, sizeof a);
    if (n < 7) {
        a.fam = 4;
        a.port = 40000;
        a.ip[0] = 198;
        a.ip[1] = 51;
        a.ip[2] = 100;
        a.ip[3] = 1;
        return a;
    }
    a.fam = (p[0] & 1) ? 6 : 4;
    a.port = (uint16_t)(((unsigned)p[1] << 8) | p[2]);
    if (a.port == 0)
        a.port = 1;
    if (a.fam == 4) {
        memcpy(a.ip, p + 3, 4);
    } else {
        size_t i;
        for (i = 0; i < 16; i++)
            a.ip[i] = p[3 + (i % (n - 3))];
    }
    return a;
}

static void fz_disco_roundtrip(const uint8_t* data, size_t size)
{
    mk_disco_msg_t m1, m2;
    uint8_t buf[MK_DISCO_MAX];
    int n;
    if (mk_disco_decode(data, size, &m1) != MK_E_OK)
        return;
    n = mk_disco_encode(&m1, buf, sizeof buf);
    if (n <= 0 || (size_t)n != size)
        abort();
    if (memcmp(buf, data, size) != 0)
        abort();
    if (mk_disco_decode(buf, (size_t)n, &m2) != MK_E_OK)
        abort();
    if (m1.type != m2.type || m1.has_src != m2.has_src
        || memcmp(m1.txid, m2.txid, MK_DISCO_TXID) != 0
        || memcmp(m1.pub, m2.pub, MK_KEY) != 0)
        abort();
    if (m1.has_src && !rtc_addr_eq(&m1.src, &m2.src))
        abort();
}

static void fz_stun_roundtrip(const uint8_t* data, size_t size)
{
    uint8_t tid[MK_STUN_TXID], tid2[MK_STUN_TXID];
    rtc_addr mapped, mapped2;
    uint8_t buf[64];
    int n;
    if (mk_stun_parse_resp(data, size, tid, &mapped) != MK_E_OK)
        return;
    if ((mapped.fam != 4 && mapped.fam != 6) || mapped.port == 0)
        abort();
    n = mk_stun_encode_resp(tid, &mapped, buf, sizeof buf);
    if (n <= 0)
        abort();
    if (mk_stun_parse_resp(buf, (size_t)n, tid2, &mapped2) != MK_E_OK)
        abort();
    if (memcmp(tid, tid2, MK_STUN_TXID) != 0 || !rtc_addr_eq(&mapped, &mapped2))
        abort();
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint8_t self_pub[MK_KEY];
    mk_nat_cfg_t cfg;
    fz_nat_obs_t obs;
    mk_nat_t* nat;
    size_t off = 1;
    uint64_t now_ms = 1000;
    if (size < 2)
        return 0;
    if ((data[0] & 3) == 0) {
        fz_disco_roundtrip(data + 1, size - 1);
        return 0;
    }
    if ((data[0] & 3) == 1) {
        fz_stun_roundtrip(data + 1, size - 1);
        return 0;
    }
    memset(self_pub, 0x42, sizeof self_pub);
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 0x123456789abcdef0ULL;
    cfg.probe_interval_ms = 100;
    cfg.relay_fallback_ms = 400;
    cfg.upgrade_probe_ms = 800;
    cfg.reprobe_ms = 1200;
    cfg.direct_expire_ms = 2000;
    cfg.stun_interval_ms = 1500;
    cfg.allow_relay = (data[0] & 4) ? 1 : 0;
    memset(&obs, 0, sizeof obs);
    nat = mk_nat_new(self_pub, &cfg, fz_nat_emit, &obs);
    if (!nat)
        return 0;
    while (off < size) {
        uint8_t op = data[off++] & 7u;
        if (op == 0) {
            uint32_t pid = (off < size) ? (uint32_t)(data[off++] & 7u) + 1u : 1u;
            uint8_t pub[MK_KEY];
            rtc_addr ep;
            unsigned nep = (off < size) ? (unsigned)(data[off++] & 1u) : 0u;
            memset(pub, (int)(pid + 0x10), sizeof pub);
            ep = fz_addr(data + off, size - off);
            if (off + 7 <= size)
                off += 7;
            (void)mk_nat_peer_set(nat, pid, pub, nep ? &ep : NULL, nep, now_ms);
        } else if (op == 1) {
            uint32_t pid = (off < size) ? (uint32_t)(data[off++] & 7u) + 1u : 1u;
            (void)mk_nat_peer_del(nat, pid);
        } else if (op == 2) {
            rtc_addr srv = fz_addr(data + off, size - off);
            if (off + 7 <= size)
                off += 7;
            (void)mk_nat_set_stun(nat, &srv, 1);
        } else if (op == 3) {
            rtc_addr src = fz_addr(data + off, size - off);
            size_t plen = 0;
            if (off + 7 <= size)
                off += 7;
            if (off < size) {
                plen = data[off++];
                if (plen > size - off)
                    plen = size - off;
            }
            (void)mk_nat_on_udp(nat, &src, data + off, plen, now_ms);
            off += plen;
        } else if (op == 4) {
            uint32_t dt = (off < size) ? (uint32_t)data[off++] * 25u : 100u;
            now_ms += dt;
            mk_nat_tick(nat, now_ms);
        } else if (op == 5) {
            mk_nat_roam(nat, now_ms);
        } else if (op == 6) {
            uint32_t pid = (off < size) ? (uint32_t)(data[off++] & 7u) + 1u : 1u;
            rtc_addr src = fz_addr(data + off, size - off);
            if (off + 7 <= size)
                off += 7;
            (void)mk_nat_peer_data_rx(nat, pid, &src, now_ms);
        } else {
            rtc_addr loc = fz_addr(data + off, size - off);
            rtc_addr out[MK_MAX_EPS];
            unsigned nloc;
            if (off + 7 <= size)
                off += 7;
            (void)mk_nat_set_local(nat, &loc, 1);
            nloc = mk_nat_local_eps(nat, out);
            if (nloc > MK_MAX_EPS)
                abort();
        }
        {
            uint32_t pid;
            for (pid = 1; pid <= 8; pid++) {
                mk_nat_status_t st;
                if (mk_nat_peer_status(nat, pid, &st)) {
                    if (st.state < MK_NAT_NONE || st.state > MK_NAT_RELAY)
                        abort();
                    if (st.nep > MK_MAX_EPS)
                        abort();
                    if (st.state == MK_NAT_DIRECT && ((st.best_ep.fam != 4 && st.best_ep.fam != 6) || st.best_ep.port == 0))
                        abort();
                }
            }
        }
    }
    mk_nat_free(nat);
    return 0;
}
