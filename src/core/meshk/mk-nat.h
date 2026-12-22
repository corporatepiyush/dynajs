#ifndef DYN_MESHK_NAT_H
#define DYN_MESHK_NAT_H

#include "mk-base.h"

enum {
    MK_DISCO_MAGIC_LEN = 4,
    MK_DISCO_TXID = 12,
    MK_DISCO_PING = 1,
    MK_DISCO_PONG = 2,
    MK_DISCO_CALLME = 3,
    MK_DISCO_MAX = 96,
    MK_STUN_REQ_LEN = 20,
    MK_STUN_TXID = 12,
    MK_STUN_MAGIC = 0x2112A442u,
    MK_NAT_MAX_PEERS = 65536,
    MK_NAT_MAX_STUN = 8,
    MK_NAT_MAX_PENDING = 8,
    MK_NAT_REV_PENDING = 2
};

enum {
    MK_NAT_NONE = 0,
    MK_NAT_PROBING = 1,
    MK_NAT_DIRECT = 2,
    MK_NAT_RELAY = 3
};

enum {
    MK_NAT_EV_SEND_UDP = 1,
    MK_NAT_EV_PATH_CHANGE = 2,
    MK_NAT_EV_ENDPOINTS_CHANGED = 3
};

typedef struct {
    uint8_t type;
    uint8_t has_src;
    uint8_t txid[MK_DISCO_TXID];
    uint8_t pub[MK_KEY];
    rtc_addr src;
} mk_disco_msg_t;

typedef struct {
    uint64_t seed;
    uint64_t probe_interval_ms;
    uint64_t relay_fallback_ms;
    uint64_t upgrade_probe_ms;
    uint64_t reprobe_ms;
    uint64_t direct_expire_ms;
    uint64_t stun_interval_ms;
    int allow_relay;
} mk_nat_cfg_t;

typedef struct {
    int kind;
    int state;
    uint32_t peer_id;
    rtc_addr dst;
    const uint8_t* pkt;
    size_t pkt_n;
} mk_nat_ev_t;

typedef struct {
    uint32_t peer_id;
    int state;
    rtc_addr best_ep;
    uint32_t rtt_ms;
    uint64_t last_rx_ms;
    uint8_t nep;
} mk_nat_status_t;

typedef struct mk_nat mk_nat_t;
typedef void (*mk_nat_emit_fn)(void* ud, const mk_nat_ev_t* ev);

int mk_disco_is(const uint8_t* p, size_t n);
int mk_disco_encode(const mk_disco_msg_t* m, uint8_t* out, size_t cap);
int mk_disco_decode(const uint8_t* p, size_t n, mk_disco_msg_t* out);

int mk_stun_is(const uint8_t* p, size_t n);
int mk_stun_encode_req(const uint8_t tid[MK_STUN_TXID], uint8_t out[MK_STUN_REQ_LEN]);
int mk_stun_encode_resp(const uint8_t tid[MK_STUN_TXID], const rtc_addr* mapped, uint8_t* out, size_t cap);
int mk_stun_parse_resp(const uint8_t* p, size_t n, uint8_t tid_out[MK_STUN_TXID], rtc_addr* mapped_out);

/* emit is invoked synchronously during on_udp, tick, peer_set and roam; callback must not free n */
mk_nat_t* mk_nat_new(const uint8_t self_pub[MK_KEY], const mk_nat_cfg_t* cfg, mk_nat_emit_fn emit, void* ud);
void mk_nat_free(mk_nat_t* n);
int mk_nat_set_local(mk_nat_t* n, const rtc_addr* eps, unsigned nep);
void mk_nat_set_self_pub(mk_nat_t* n, const uint8_t self_pub[MK_KEY]);
int mk_nat_set_stun(mk_nat_t* n, const rtc_addr* servers, unsigned nservers);
unsigned mk_nat_local_eps(const mk_nat_t* n, rtc_addr out[MK_MAX_EPS]);
int mk_nat_has_srflx(const mk_nat_t* n, rtc_addr* out);
int mk_nat_peer_set(mk_nat_t* n, uint32_t peer_id, const uint8_t pub[MK_KEY], const rtc_addr* eps, unsigned nep, uint64_t now_ms);
int mk_nat_peer_del(mk_nat_t* n, uint32_t peer_id);
int mk_nat_peer_status(const mk_nat_t* n, uint32_t peer_id, mk_nat_status_t* out);
int mk_nat_peer_data_rx(mk_nat_t* n, uint32_t peer_id, const rtc_addr* src, uint64_t now_ms);
int mk_nat_on_udp(mk_nat_t* n, const rtc_addr* src, const uint8_t* pkt, size_t pkt_n, uint64_t now_ms);
int mk_nat_on_callme(mk_nat_t* n, uint32_t peer_id, const rtc_addr* eps, unsigned nep, uint64_t now_ms);
void mk_nat_tick(mk_nat_t* n, uint64_t now_ms);
void mk_nat_roam(mk_nat_t* n, uint64_t now_ms);
size_t mk_nat_peer_count(const mk_nat_t* n);

#endif
