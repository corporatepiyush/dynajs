#ifndef DYN_MESHK_WIRE_H
#define DYN_MESHK_WIRE_H

#include "mk-noise.h"

enum {
    MK_M_REGISTER = 1,
    MK_M_REGISTERED = 2,
    MK_M_ERROR = 3,
    MK_M_ENDPOINTS = 4,
    MK_M_NETMAP = 5,
    MK_M_FILTER = 6,
    MK_M_SIGNAL = 7,
    MK_M_ROTATE = 8,
    MK_M_ROTATED = 9,
    MK_M_PING = 10,
    MK_M_PONG = 11,
    MK_M_KEEPALIVE = 12,
    MK_M_KEYREQ = 13,
    MK_M_KEY = 14,
    MK_M_RELAY_SEND = 0x40,
    MK_M_RELAY_RECV = 0x41,
    MK_M_RELAY_GONE = 0x42
};

enum {
    MK_PF_ONLINE = 1,
    MK_PF_EXPIRED = 2,
    MK_NM_RESET = 1,
    MK_NM_LAST = 2
};

enum {
    MK_SIGNAL_MAX = MK_SIGNAL_PT_MAX + MK_BOX_OVERHEAD,
    MK_NM_RESERVE = 832,
    MK_ROT_HS1 = 1,
    MK_ROT_HS2 = 2,
    MK_ROT_PROOF = 3,
    MK_ROT_PROOF_LEN = DYN_DSA_PUB + DYN_DSA_SIG + MK_TAG
};

enum {
    MK_E_OK = 0,
    MK_E_FORMAT = -1,
    MK_E_SHORT = -2,
    MK_E_FULL = -3,
    MK_E_AUTH = -4,
    MK_E_STATE = -5,
    MK_E_LIMIT = -6,
    MK_E_NOMEM = -7,
    MK_E_NAME = -8
};

enum {
    MK_ERR_AUTH = 1,
    MK_ERR_EXPIRED = 2,
    MK_ERR_LIMIT = 3,
    MK_ERR_BAD_REQUEST = 4,
    MK_ERR_NOT_REGISTERED = 5,
    MK_ERR_TAGS = 6,
    MK_ERR_ROTATE = 7,
    MK_ERR_INTERNAL = 8
};

typedef struct {
    uint8_t* p;
    size_t cap, n;
    int err;
} mk_w_t;

typedef struct {
    const uint8_t* p;
    size_t n, off;
    int err;
} mk_r_t;

typedef struct {
    uint32_t id;
    uint8_t flags;
    uint8_t pub[32];
    uint8_t fp[32];
    uint8_t ip4[4];
    uint8_t ip6[16];
    uint8_t name_n, user_n, ntags, nep;
    char name[MK_NAME_MAX + 1];
    char user[MK_USER_MAX + 1];
    char tag[MK_NODE_TAGS][MK_TAGNAME_MAX + 1];
    rtc_addr ep[MK_MAX_EPS];
} mk_peer_t;

typedef struct {
    uint8_t authkey[32];
    uint8_t dsa_pub[DYN_DSA_PUB];
    uint8_t sig[DYN_DSA_SIG];
    uint8_t name_n, nep;
    char name[MK_NAME_MAX + 1];
    rtc_addr ep[MK_MAX_EPS];
} mk_register_t;

typedef struct {
    uint32_t id;
    uint8_t ip4[4];
    uint8_t ip6[16];
    uint8_t domain_n;
    char domain[MK_NAME_MAX + 1];
    uint64_t version;
    uint64_t expiry_ms;
} mk_registered_t;

typedef struct {
    uint16_t code;
    uint8_t msg_n;
    char msg[MK_ERRMSG_MAX + 1];
} mk_error_t;

// r, blob and data below point into the decoded msg and live only as long as the caller keeps it
typedef struct {
    uint8_t flags;
    uint64_t version;
    uint16_t nup, nrm;
    mk_r_t r;
} mk_netmap_t;

typedef struct {
    uint64_t version;
    const uint8_t* blob;
    size_t blob_n;
} mk_filter_msg_t;

typedef struct {
    uint32_t peer;
    const uint8_t* blob;
    size_t blob_n;
} mk_signal_t;

/* one step of the handshake a new identity runs inside the old session; data points into the decoded msg */
typedef struct {
    uint8_t step;
    const uint8_t* data;
    size_t n;
} mk_rotate_t;

typedef struct {
    uint32_t peer;
    const uint8_t* kem_pub;
    const uint8_t* dsa_pub;
} mk_key_msg_t;

typedef struct {
    uint8_t status;
    uint64_t version;
} mk_rotated_t;

typedef struct {
    uint32_t peer;
    const uint8_t* data;
    size_t n;
} mk_relay_t;

void mk_w_init(mk_w_t* w, uint8_t* p, size_t cap);
void mk_r_init(mk_r_t* r, const uint8_t* p, size_t n);
int mk_msg_type(const uint8_t* msg, size_t n);
/* 1 when every byte is visible ASCII, which every string on the wire must be */
int mk_printable(const char* s, size_t n);

int mk_enc_register(mk_w_t* w, const mk_register_t* m);
int mk_dec_register(const uint8_t* msg, size_t n, mk_register_t* m);
int mk_enc_registered(mk_w_t* w, const mk_registered_t* m);
int mk_dec_registered(const uint8_t* msg, size_t n, mk_registered_t* m);
int mk_enc_error(mk_w_t* w, uint16_t code, const char* msg);
int mk_dec_error(const uint8_t* msg, size_t n, mk_error_t* m);
int mk_enc_endpoints(mk_w_t* w, const rtc_addr* ep, unsigned nep);
int mk_dec_endpoints(const uint8_t* msg, size_t n, rtc_addr* ep, uint8_t* nep);

int mk_netmap_begin(mk_w_t* w, uint8_t flags, uint64_t version);
int mk_netmap_add_peer(mk_w_t* w, const mk_peer_t* p);
int mk_netmap_add_removed(mk_w_t* w, uint32_t id);
int mk_netmap_end(mk_w_t* w);
int mk_dec_netmap(const uint8_t* msg, size_t n, mk_netmap_t* m);
int mk_netmap_next_peer(mk_netmap_t* m, mk_peer_t* p);
int mk_netmap_next_removed(mk_netmap_t* m, uint32_t* id);
int mk_netmap_done(const mk_netmap_t* m);

int mk_enc_filter(mk_w_t* w, uint64_t version, const uint8_t* blob, size_t n);
int mk_dec_filter(const uint8_t* msg, size_t n, mk_filter_msg_t* m);
int mk_enc_signal(mk_w_t* w, uint32_t peer, const uint8_t* blob, size_t n);
int mk_dec_signal(const uint8_t* msg, size_t n, mk_signal_t* m);
int mk_enc_rotate(mk_w_t* w, unsigned step, const uint8_t* data, size_t n);
int mk_dec_rotate(const uint8_t* msg, size_t n, mk_rotate_t* m);
int mk_enc_keyreq(mk_w_t* w, uint32_t peer);
int mk_dec_keyreq(const uint8_t* msg, size_t n, uint32_t* peer);
int mk_enc_key(mk_w_t* w, uint32_t peer, const uint8_t kem_pub[DYN_KEM_PUB], const uint8_t dsa_pub[DYN_DSA_PUB]);
int mk_dec_key(const uint8_t* msg, size_t n, mk_key_msg_t* m);
int mk_enc_rotated(mk_w_t* w, uint8_t status, uint64_t version);
int mk_dec_rotated(const uint8_t* msg, size_t n, mk_rotated_t* m);
int mk_enc_u64(mk_w_t* w, int type, uint64_t v);
int mk_dec_u64(const uint8_t* msg, size_t n, int type, uint64_t* v);
int mk_enc_empty(mk_w_t* w, int type);
int mk_dec_empty(const uint8_t* msg, size_t n, int type);
int mk_enc_relay(mk_w_t* w, int type, uint32_t peer, const uint8_t* data, size_t n);
int mk_dec_relay(const uint8_t* msg, size_t n, int type, mk_relay_t* m);

#endif
