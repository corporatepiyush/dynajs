#ifndef DYN_MESHK_VIEW_H
#define DYN_MESHK_VIEW_H

#include "mk-wire.h"

enum {
    MK_V_ADD = 1,
    MK_V_CHANGE = 2,
    MK_V_REMOVE = 3,
    MK_VIEW_MAX_PEERS = 1 << 20
};

typedef struct mk_view mk_view_t;
typedef void (*mk_view_fn)(void* ud, int ev, const mk_peer_t* old, const mk_peer_t* cur);

// peers handed to fn and returned by the lookups belong to the view until the next apply; fn must not re-enter it
mk_view_t* mk_view_new(mk_view_fn fn, void* ud);
void mk_view_free(mk_view_t* v);
int mk_view_apply(mk_view_t* v, const uint8_t* msg, size_t n);
size_t mk_view_count(const mk_view_t* v);
uint64_t mk_view_version(const mk_view_t* v);
const mk_peer_t* mk_view_by_id(const mk_view_t* v, uint32_t id);
const mk_peer_t* mk_view_by_ip4(const mk_view_t* v, const uint8_t ip[4]);
const mk_peer_t* mk_view_by_ip6(const mk_view_t* v, const uint8_t ip[16]);
const mk_peer_t* mk_view_by_pub(const mk_view_t* v, const uint8_t pub[32]);
const mk_peer_t* mk_view_next(const mk_view_t* v, size_t* it);
int mk_peer_eq(const mk_peer_t* a, const mk_peer_t* b);
/* accepts keys fetched from a peer only when they hash to the fingerprint the netmap gave for it */
int mk_peer_keys(const mk_peer_t* p, const uint8_t kem_pub[DYN_KEM_PUB], const uint8_t dsa_pub[DYN_DSA_PUB], mk_keys_t* out);

#endif
