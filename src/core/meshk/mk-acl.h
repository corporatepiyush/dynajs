#ifndef DYN_MESHK_ACL_H
#define DYN_MESHK_ACL_H

#include "mk-base.h"
#include "mk-wire.h"

enum {
    MK_ACL_MAX_RULES = 4096,
    MK_ACL_MAX_SEL = 256,
    MK_ACL_MAX_ATOMS = 8192,
    MK_ACL_MAX_PORTS = 8,
    MK_ACL_MAX_DEPTH = 8,
    MK_ACL_MAX_NAME = 63
};

enum {
    MK_A_ANY = 1,
    MK_A_USER,
    MK_A_TAG,
    MK_A_MEMBER,
    MK_A_TAGGED,
    MK_A_CIDR
};

enum {
    MK_P_ANY = 0,
    MK_P_ICMP = 1,
    MK_P_TCP = 6,
    MK_P_UDP = 17,
    MK_P_ICMP6 = 58
};

typedef struct {
    uint8_t kind, v6, prefix, sn;
    uint8_t addr[16];
    char s[MK_ACL_MAX_NAME + 1];
} mk_atom_t;

typedef struct {
    uint8_t proto, nports;
    uint16_t ports[MK_ACL_MAX_PORTS][2];
    uint32_t atom_off, atom_n;
} mk_frule_t;

typedef struct mk_filter mk_filter_t;
typedef struct mk_policy mk_policy_t;

typedef struct {
    uint8_t v6, proto, tcp_flags, icmp_type, frag;
    uint16_t sport, dport;
    uint8_t src[16], dst[16];
} mk_pkt_t;

mk_policy_t* mk_policy_new(void);
void mk_policy_free(mk_policy_t* p);
const char* mk_policy_errmsg(const mk_policy_t* p);
int mk_policy_group(mk_policy_t* p, const char* name, const char* const* members, size_t n);
int mk_policy_tag_owner(mk_policy_t* p, const char* tag, const char* const* owners, size_t n);
int mk_policy_host(mk_policy_t* p, const char* name, const char* cidr);
int mk_policy_rule(mk_policy_t* p, const char* proto, const char* const* src, size_t nsrc, const char* const* dst, size_t ndst);
int mk_policy_prepare(mk_policy_t* p);
int mk_policy_tag_ok(const mk_policy_t* p, const char* user, const char* tag);
int mk_policy_visible(const mk_policy_t* p, const mk_peer_t* a, const mk_peer_t* b);
int mk_policy_allows(const mk_policy_t* p, const mk_peer_t* src, const mk_peer_t* dst, int proto, unsigned port);
int mk_policy_filter(const mk_policy_t* p, const mk_peer_t* dst, mk_filter_t** out);
int mk_policy_filter_allow_all(mk_filter_t** out);

void mk_filter_free(mk_filter_t* f);
size_t mk_filter_nrules(const mk_filter_t* f);
int mk_filter_encode(const mk_filter_t* f, uint8_t* out, size_t cap);
int mk_filter_decode(const uint8_t* blob, size_t n, mk_filter_t** out);
int mk_filter_allows(const mk_filter_t* f, const mk_peer_t* src, int proto, unsigned port);
int mk_filter_in(mk_filter_t* f, const uint8_t* ip, size_t n, const mk_peer_t* src, uint64_t now_ms);
void mk_filter_out(mk_filter_t* f, const uint8_t* ip, size_t n, uint64_t now_ms);
int mk_pkt_parse(const uint8_t* ip, size_t n, mk_pkt_t* pk);
int mk_proto_parse(const char* s, int* proto);
int mk_cidr_parse(const char* s, size_t n, uint8_t* v6, uint8_t addr[16], uint8_t* prefix);
int mk_cidr_has(const mk_atom_t* a, const mk_peer_t* p);

#endif
