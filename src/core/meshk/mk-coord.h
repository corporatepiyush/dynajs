#ifndef DYN_MESHK_COORD_H
#define DYN_MESHK_COORD_H

#include "mk-acl.h"
#include "mk-names.h"
#include "mk-wire.h"

enum {
    MK_LOG_CAP = 1 << 16,
    MK_CHUNK_PEERS = 64,
    MK_CHUNK_REMOVED = 64,
    MK_NETMAP_MIN_CAP = 1024,
    MK_COORD_MAX_NODES = 0x3FFFF0
};

enum {
    MK_CUR_NEW = 0,
    MK_CUR_FULL = 1,
    MK_CUR_DELTA = 2
};

typedef struct {
    const char* domain;
    uint32_t max_nodes;
    uint64_t ephemeral_ms;
    uint64_t key_ttl_ms;
    uint64_t seed;
} mk_coord_cfg_t;

typedef struct {
    uint64_t ver, pol_ver, target, target_pos, pos;
    uint32_t scan;
    uint8_t state;
} mk_cursor_t;

typedef struct mk_coord mk_coord_t;

mk_coord_t* mk_coord_new(const mk_coord_cfg_t* cfg);
void mk_coord_free(mk_coord_t* c);
void mk_cursor_init(mk_cursor_t* cur);
// borrows p: the caller keeps it unchanged until the next set_policy or mk_coord_free, and frees it
int mk_coord_set_policy(mk_coord_t* c, mk_policy_t* p);
int mk_coord_authkey_add(mk_coord_t* c, const uint8_t key[32], const char* user, const char* const* tags, size_t ntags, int reusable, int ephemeral, uint64_t expires_ms);
int mk_coord_authkey_revoke(mk_coord_t* c, const uint8_t key[32]);
/* who is what mk_auth_check established for this session; a known key resumes only with the same fingerprint */
int mk_coord_register(mk_coord_t* c, const mk_auth_t* who, const mk_register_t* reg, uint64_t now_ms, mk_registered_t* out, int* code);
int mk_coord_remove(mk_coord_t* c, uint32_t id);
int mk_coord_set_eps(mk_coord_t* c, uint32_t id, const rtc_addr* ep, unsigned n);
int mk_coord_set_online(mk_coord_t* c, uint32_t id, int online, uint64_t now_ms);
/* old is the session's own proof and names the node; fresh is the proof the new identity gave inside that session */
int mk_coord_rotate(mk_coord_t* c, const mk_auth_t* old, const mk_auth_t* fresh);
int mk_coord_tick(mk_coord_t* c, uint64_t now_ms);
uint32_t mk_coord_find_pub(const mk_coord_t* c, const uint8_t pub[32]);
int mk_coord_get(const mk_coord_t* c, uint32_t id, mk_peer_t* out);
int mk_coord_next(const mk_coord_t* c, size_t* cursor, mk_peer_t* out);
uint32_t mk_coord_count(const mk_coord_t* c);
const char* mk_coord_domain(const mk_coord_t* c);
uint64_t mk_coord_version(const mk_coord_t* c);
uint64_t mk_coord_pol_version(const mk_coord_t* c);
int mk_coord_netmap(mk_coord_t* c, uint32_t self, mk_cursor_t* cur, uint8_t* out, size_t cap);
int mk_coord_filter_msg(const mk_coord_t* c, uint32_t id, uint8_t* out, size_t cap);
int mk_coord_can_relay(mk_coord_t* c, uint32_t a, uint32_t b);
int mk_coord_dns(const mk_coord_t* c, const uint8_t* q, size_t qn, uint8_t* out, size_t cap);
int mk_coord_resolve(const mk_coord_t* c, const char* name, size_t n, uint32_t* id, uint8_t ip4[4], uint8_t ip6[16], char out_name[MK_NAME_MAX + 1]);
int mk_coord_snapshot(const mk_coord_t* c, uint8_t** out, size_t* out_n);
int mk_coord_restore(const uint8_t* blob, size_t n, const mk_coord_cfg_t* cfg, mk_coord_t** out);
void mk_ip_of(uint32_t slot, uint8_t ip4[4], uint8_t ip6[16]);

#endif
