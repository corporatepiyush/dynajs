#ifndef IMAP_INTERNAL_H
#define IMAP_INTERNAL_H

#include "dyna-nat.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#include "dyna-aio.h"
#include "core/dyn-imapk.h"
#include "core/dyn-mailk.h"
#include "core/dyn-timer.h"
#include "imap-set.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAP)
#include <stdlib.h>
#include <string.h>

#define IMAP_SAMPLES 1024u
#define IMAP_BUILD_MAX 64u
#define IMAP_SEARCH_DEPTH 32u
#define IMAP_ID_MAX 30u

extern _Thread_local int imap_in_final;

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

enum { IA_SP = 1, IA_OPEN, IA_CLOSE, IA_ATOM, IA_RAW, IA_ASTR, IA_STR, IA_MBOX, IA_FLAG, IA_NUM, IA_DATE, IA_DTIME, IA_LIT, IA_SEQ, IA_AUTH, IA_LOGIN };

typedef struct {
    uint8_t k, bin;
    char* s;
    size_t n;
    uint64_t v;
    int64_t t;
    uint32_t* u;
} imap_arg_t;

#define CF_BARRIER 1u
#define CF_SEQ 2u
#define CF_NOEXP 4u
#define CF_INTERNAL 8u
#define CF_UID 16u

#define W_LIST 1u
#define W_STATUS 2u
#define W_SEARCH 4u
#define W_FETCH 8u
#define W_NS 16u
#define W_EXPUNGE 32u
#define W_SELECT 64u
#define W_ESEARCH 128u
#define W_COPYUID 256u

enum {
    K_CAPA = 1,
    K_STARTTLS,
    K_AUTH,
    K_LOGIN,
    K_ENABLE,
    K_ID,
    K_NOOP,
    K_LOGOUT,
    K_NS,
    K_LIST,
    K_STATUS,
    K_SIMPLE,
    K_SELECT,
    K_UNSELECT,
    K_FETCH,
    K_SEARCH,
    K_STORE,
    K_COPY,
    K_MOVE,
    K_MOVEFB,
    K_APPEND,
    K_EXPUNGE,
    K_IDLE,
    K_DOWNLOAD
};

struct imap;

// Command queued in qh, then fh until its tag completes; imap_cmd_free or cmd_dispose frees it (dispose clears idle_c)
typedef struct imap_cmd {
    struct imap_cmd* next;
    const char* (*shape)(struct imap* s, struct imap_cmd* c);
    unsigned opt;
    uint8_t xi[16];
    uint8_t nx;
    // in_job: an offload job still reads wire; cmd_dispose then parks the command in s->zombies and job_done frees it
    int kind, step, built, berr, in_job, zombie, sent;
    unsigned fl, want;
    char tag[16];
    char verb[24];
    imap_arg_t* args;
    size_t nargs, acap;
    // wire: owned, zeroed before the free only for K_LOGIN and K_AUTH
    uint8_t* wire;
    size_t wn;
    size_t* sync;
    uint32_t nsync, seg;
    // resolve, reject, acc, iter, res: owned, released by cmd_release_js; iter is the object behind imap_iter_of
    JSValue resolve, reject, acc, iter, res;
    imapk_range_t* set;
    size_t nset;
    int anyset, ro, esearch;
    char* name;
    uint32_t* u;
    size_t un, ucap;
    uint64_t modseq;
    int has_modseq;
    uint64_t t_sent;
    uint64_t org;
    uint32_t chunk, dl_uid;
    int qr;
} imap_cmd_t;

typedef struct {
    imapk_cfg_t cfg;
    imapk_parser_t p;
    int mech, sub, inauth;
    mailk_scram_t scram;
    dyn_sb_t ir;
    int ir_pending;
    char *user, *pass, *token, *authzid, *host;
    unsigned port;
    uint32_t scram_max;
    char stop[16], atag[16];
} imap_eng_t;

typedef struct imap_frame {
    struct imap_frame* next;
    imapk_resp_t r;
    uint8_t* reply;
    size_t replyn;
    int sasl, vrc;
    uint32_t* van;
    size_t nvan;
} imap_frame_t;

typedef struct imap_job {
    struct imap* s;
    unsigned flags;
    uint8_t* in;
    size_t n;
    imap_cmd_t* b[IMAP_BUILD_MAX];
    size_t nb;
    imap_frame_t *fh, *ft;
    int rc, stopped, inq_slot;
    size_t rest;
    uint64_t t_sub, t_start, t_end;
} imap_job_t;

// Owned by its fetch iterator object (iter_finalizer frees q, waiters, err and it); commands borrow it via imap_iter_of
typedef struct imap_iter {
    int done, dropped;
    JSValue q, err, waiters;
    uint32_t qh, qn, wh, wn;
} imap_iter_t;

#define CAP_STARTTLS 0x1u
#define CAP_LOGINDISABLED 0x2u
#define CAP_SASLIR 0x4u
#define CAP_LITPLUS 0x8u
#define CAP_LITMINUS 0x10u
#define CAP_MOVE 0x20u
#define CAP_UIDPLUS 0x40u
#define CAP_ESEARCH 0x80u
#define CAP_LISTEXT 0x100u
#define CAP_LISTSTATUS 0x200u
#define CAP_SPECIALUSE 0x400u
#define CAP_CONDSTORE 0x800u
#define CAP_ENABLE 0x1000u
#define CAP_ID 0x2000u
#define CAP_NAMESPACE 0x4000u
#define CAP_BINARY 0x8000u
#define CAP_UTF8 0x10000u
#define CAP_REV2 0x20000u
#define CAP_REV1 0x40000u
#define CAP_UNSELECT 0x80000u
#define CAP_CREATESU 0x100000u
#define CAP_STATUSSIZE 0x200000u
#define CAP_SEARCHRES 0x400000u
#define CAP_QRESYNC 0x800000u
#define CAP_IDLE 0x1000000u

#define EN_UTF8 1u
#define EN_CONDSTORE 2u
#define EN_REV2 4u
#define EN_QRESYNC 8u

enum { ST_IDLE = 0, ST_CONNECTING, ST_SETUP, ST_READY, ST_LOGOUT, ST_DEAD };

#define IMAP_TLS_NONE 0
#define IMAP_TLS_STARTTLS 1
#define IMAP_TLS_IMPLICIT 2

// Client: owned by its DynResource (imap_dispose); freed by imap_free at refs 0 once cb_depth is 0 (imap_leave)
typedef struct imap {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    // refs: 1 JS object + 1 per offload job in flight + 1 per pending connect; cb_depth > 0 defers the free to imap_leave
    int refs, cb_depth, hooked, released, self_held, strong;
    // self: strong ref (Dup) while self_held, dropped by imap_release_if_idle, imap_dispose or the sweep; rest owned
    JSValue self, onevent, conn_p, conn_res, conn_rej, close_res, close_p, selv;
    char *host, *ca, *servername;
    uint16_t port;
    int tls;
    unsigned mechs, want_enable;
    int insecure_auth, pipelining, condstore, litplus, binary, litnul;
    uint64_t connect_ms, command_ms;
    char** id_kv;
    uint32_t nid;
    int st, fd, busy, tls_on, tls_wait, eof, preauth, authed, caps_known, enable_done, id_done, closing, bye, greeted, sasl_bad;
    unsigned capfl, authfl, enabled;
    char** caps;
    uint32_t ncaps;
    char* byetext;
    dyn_sb_t inq[2];
    int inq_idx;
    imap_eng_t eng;
    imap_cmd_t *qh, *qt, *fh, *zombies;
    uint32_t tagn;
    uint64_t deadline_ms, conn_deadline_ms;
    uint64_t commands, bytes_in, bytes_out;
    uint32_t rtt[IMAP_SAMPLES];
    uint64_t rttn;
    // parked: 1 if job could not be offloaded; imap_run_parked runs it at the outermost imap_leave
    int parked;
    imap_job_t job;
    imap_cmd_t* idle_c;
    int idle_want, idle_acc, idle_done;
    uint64_t idle_ms, idle_until, selgen;
    JSValue idle_h, idle_p0, idle_res, idle_rej;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls_ctx;
#endif
} imap_t;

uint64_t imap_now_ns(void);
void imap_enter(imap_t* s);
void imap_leave(imap_t* s);
void imap_release_if_idle(imap_t* s);
void imap_pump(imap_t* s);
void imap_step(imap_t* s);
void imap_kill(imap_t* s, const char* code, const char* msg);
void imap_kill_r(imap_t* s, const char* code, const char* msg, const imapk_resp_t* rp);
void imap_tick(void* ud);
void imap_run_parked(imap_t* s);
int imap_open(imap_t* s);
void imap_write(imap_t* s, const void* p, size_t n);
void imap_write_seg(imap_t* s, imap_cmd_t* c);
void imap_idle_kick(imap_t* s);
void imap_idle_end(imap_t* s, JSValue err);
void imap_idle_accept(imap_t* s);
void imap_idle_silent(imap_t* s);
void imap_dl_take(imap_t* s, imap_cmd_t* c, const imapk_resp_t* r);

void imap_eng_init(imap_eng_t* e, const imapk_cfg_t* cfg);
void imap_eng_free(imap_eng_t* e);
void imap_eng_build(imap_eng_t* e, imap_cmd_t* c, unsigned flags);
void imap_eng_feed(imap_eng_t* e, imap_job_t* j);
void imap_frames_free(imap_frame_t* f);

imap_cmd_t* imap_cmd_new(const char* verb, int kind, unsigned fl, unsigned want);
void imap_cmd_free(JSRuntime* rt, imap_cmd_t* c);
int imap_arg(imap_cmd_t* c, int k, const char* s, size_t n);
int imap_arg_num(imap_cmd_t* c, int k, uint64_t v);
int imap_arg_at(imap_cmd_t* c, size_t at, int k, const char* s);
void imap_enqueue(imap_t* s, imap_cmd_t* c, int front);
void imap_settle(imap_t* s, imap_cmd_t* c, int reject, JSValue v);

JSValue imap_error(JSContext* ctx, const char* code, const char* msg, const imapk_resp_t* r);
void imap_untagged(imap_t* s, imap_frame_t* f);
void imap_complete(imap_t* s, imap_cmd_t* c, imap_frame_t* f);
void imap_event(imap_t* s, const char* type, const char* k1, JSValue v1, const char* k2, JSValue v2);
void imap_caps_set(imap_t* s, const imapk_resp_t* r, uint32_t first, uint32_t n);
void imap_caps_clear(imap_t* s);
JSValue imap_mbox_js(imap_t* s, const imapk_resp_t* r, uint32_t node);
JSValue imap_u32_array(JSContext* ctx, const uint32_t* v, size_t n);
int imap_u32_push(imap_cmd_t* c, uint32_t v);

imap_iter_t* imap_iter_new(JSContext* ctx, JSValue* obj);
void imap_iter_push(JSContext* ctx, imap_iter_t* it, JSValue v);
void imap_iter_end(JSContext* ctx, imap_iter_t* it, JSValue err);
imap_iter_t* imap_iter_of(JSValueConst obj);
#endif

#endif
