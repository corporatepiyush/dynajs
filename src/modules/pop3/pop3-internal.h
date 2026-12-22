#ifndef POP3_INTERNAL_H
#define POP3_INTERNAL_H

#include "dyna-nat.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#include "dyna-aio.h"
#include "core/dyn-mailk.h"
#include "core/dyn-timer.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_POP3)
#include <stdlib.h>
#include <string.h>

#define POP3_BUILD_MAX 64u
#define POP3_WINDOW 64u
#define POP3_XQ 256u
#define POP3_CMD_MAX 255u
#define POP3_STAMP_MAX 255u
#define POP3_UID_MAX 70u
#define POP3_STREAM_HIGH 65536u

extern _Thread_local int pop3_in_final;

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

enum {
    P3_OK = 0,
    P3_NEED = 1,
    P3_EBAD = -1,
    P3_ELONG = -2,
    P3_ENOMEM = -3,
    P3_EORPHAN = -4,
    P3_EFULL = -5
};

enum { RK_OK = 1, RK_ERR, RK_CONT };

enum {
    K_GREET = 1,
    K_CAPA,
    K_STLS,
    K_UTF8,
    K_USER,
    K_PASS,
    K_APOP,
    K_AUTH,
    K_STAT,
    K_LIST,
    K_LISTN,
    K_UIDL,
    K_UIDLN,
    K_RETR,
    K_TOP,
    K_DELE,
    K_NOOP,
    K_RSET,
    K_QUIT,
    K_LANG,
    K_LANGN,
    K_RETRS
};

#define POP3_LANG_MAX 248u

#define CAP_TOP 0x1u
#define CAP_UIDL 0x2u
#define CAP_USER 0x4u
#define CAP_PIPE 0x8u
#define CAP_STLS 0x10u
#define CAP_SASL 0x20u
#define CAP_RESPCODES 0x40u
#define CAP_AUTHRESP 0x80u
#define CAP_UTF8 0x100u
#define CAP_UTF8USER 0x200u
#define CAP_EXPIRE 0x400u
#define CAP_LOGINDELAY 0x800u

#define M_USER 0x10000u
#define M_APOP 0x20000u

typedef struct {
    size_t line_max;
    uint64_t body_max;
} pop3_cfg_t;

typedef struct {
    pop3_cfg_t cfg;
    mailk_line_t line;
    mailk_unstuff_t un;
    int in_body, rk, kind;
    uint8_t xq[POP3_XQ];
    uint32_t xh, xn;
    dyn_sb_t text, body;
} pop3p_t;

void pop3p_init(pop3p_t* p, const pop3_cfg_t* cfg);
void pop3p_free(pop3p_t* p);
int pop3p_expect(pop3p_t* p, int kind);
int pop3p_multi(int kind);
int pop3p_feed(pop3p_t* p, const uint8_t* in, size_t n, size_t* used);

typedef struct pop3_frame {
    struct pop3_frame* next;
    int kind, rk, bad, sasl;
    char* text;
    size_t textn, rc_off, rc_len;
    dyn_sb_t body;
    uint32_t n;
    uint32_t* msg;
    uint64_t* size;
    uint32_t* uoff;
    uint64_t a, b;
    unsigned capfl, mechs;
    uint32_t* tok;
    uint32_t ntok;
    uint8_t* reply;
    size_t replyn;
    int partial;
} pop3_frame_t;

pop3_frame_t* pop3_frame_take(pop3p_t* p);
int pop3_frame_part(pop3p_t* p, pop3_frame_t** out);
void pop3_frames_free(pop3_frame_t* f);
int pop3_resp_code(const char* s, size_t n, size_t* len);
int pop3_listing(pop3_frame_t* f, size_t max);
int pop3_stamp(const char* s, size_t n, size_t* off, size_t* len);
int pop3_lang_range(const char* s, size_t n);

// Command queued in qh, then fh until its reply; pop3_cmd_free or pop3_cmd_dispose (after settle) releases it
typedef struct pop3_cmd {
    struct pop3_cmd* next;
    // in_job: an offload job still reads wire; dispose then parks the command in s->zombies and job_done frees it
    int kind, built, berr, in_job, zombie, sent;
    unsigned fl;
    uint32_t a, b;
    int has_a;
    // wire: owned, zeroed before the free because it may carry a password
    uint8_t* wire;
    size_t wn;
    char* arg;
    JSValue resolve, reject, rs_pin;
    void* rs;
    uint64_t t_sent;
} pop3_cmd_t;

#define CF_BARRIER 1u
#define CF_INTERNAL 2u

typedef struct {
    pop3p_t p;
    int mech, sub, ir_pending, utf8;
    mailk_scram_t scram;
    dyn_sb_t ir;
    char *user, *pass, *token, *authzid, *host;
    unsigned port;
    uint32_t scram_max;
    char stamp[POP3_STAMP_MAX + 1];
    unsigned capfl;
} pop3_eng_t;

struct pop3;

typedef struct pop3_job {
    struct pop3* s;
    uint8_t* in;
    size_t n;
    pop3_cmd_t* b[POP3_BUILD_MAX];
    size_t nb;
    pop3_frame_t *fh, *ft;
    int rc, stopped, inq_slot;
    size_t rest;
} pop3_job_t;

enum { ST_IDLE = 0, ST_CONNECTING, ST_SETUP, ST_READY, ST_QUIT, ST_DEAD };

#define POP3_TLS_NONE 0
#define POP3_TLS_STARTTLS 1
#define POP3_TLS_IMPLICIT 2

// Client: owned by its DynResource (pop3_dispose); freed by pop3_free at refs 0 once cb_depth is 0 (pop3_leave)
typedef struct pop3 {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    // refs: 1 JS object + 1 per offload job in flight + 1 per pending connect; cb_depth > 0 defers the free to pop3_leave
    int refs, cb_depth, hooked, released, self_held, strong;
    // self: strong ref (Dup) while self_held, dropped by pop3_release_if_idle, pop3_dispose or the sweep; rest owned
    JSValue self, conn_p, conn_res, conn_rej, close_p, close_res, close_rej, caps_v;
    char *host, *ca, *servername;
    uint16_t port;
    int tls;
    unsigned mechs;
    int insecure_auth, pipelining, utf8opt;
    uint64_t connect_ms, command_ms;
    int st, fd, busy, tls_on, tls_wait, eof, quit_wait, authed, caps_known, capa_none, utf8_done, closing, greeted, sasl_bad, auth_sent, post_caps;
    unsigned capfl, authfl;
    uint32_t nfh;
    dyn_sb_t inq[2];
    int inq_idx;
    pop3_eng_t eng;
    pop3_cmd_t *qh, *qt, *fh, *zombies;
    uint64_t deadline_ms, conn_deadline_ms;
    uint64_t commands, bytes_in, bytes_out;
    // parked: 1 if job could not be offloaded; pop3_run_parked runs it at the outermost pop3_leave
    int parked;
    pop3_job_t job;
    int rx_paused;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls_ctx;
    dyn_tls_conn_t* tconn;
#endif
} pop3_t;

void pop3_strong(pop3_t* s, int on);
void pop3_rx_pause(pop3_t* s);
void pop3_rx_resume(pop3_t* s);
void pop3_stream_data(pop3_t* s, pop3_cmd_t* c, const pop3_frame_t* f);
void pop3_stream_settle(pop3_t* s, pop3_cmd_t* c, int reject, JSValueConst v);
void pop3_stream_detach(pop3_cmd_t* c);
size_t pop3_stream_held(const pop3_t* s);

void pop3_enter(pop3_t* s);
void pop3_leave(pop3_t* s);
void pop3_release_if_idle(pop3_t* s);
void pop3_pump(pop3_t* s);
void pop3_step(pop3_t* s);
void pop3_kill(pop3_t* s, const char* code, const char* msg);
void pop3_tick(void* ud);
void pop3_run_parked(pop3_t* s);
int pop3_open(pop3_t* s);

void pop3_eng_init(pop3_eng_t* e, const pop3_cfg_t* cfg);
void pop3_eng_free(pop3_eng_t* e);
void pop3_eng_build(pop3_eng_t* e, pop3_cmd_t* c);
void pop3_eng_feed(pop3_eng_t* e, pop3_job_t* j);

pop3_cmd_t* pop3_cmd_new(int kind, unsigned fl);
void pop3_cmd_free(JSRuntime* rt, pop3_cmd_t* c);
void pop3_enqueue(pop3_t* s, pop3_cmd_t* c, int front);
void pop3_settle(pop3_t* s, pop3_cmd_t* c, int reject, JSValue v);
void pop3_cmd_dispose(pop3_t* s, pop3_cmd_t* c);
void pop3_setup_done(pop3_t* s, pop3_cmd_t* c, pop3_frame_t* f);

JSValue pop3_error(JSContext* ctx, const char* code, const char* msg, const pop3_frame_t* f, int with_code);
void pop3_complete(pop3_t* s, pop3_cmd_t* c, pop3_frame_t* f);
void pop3_caps_set(pop3_t* s, pop3_frame_t* f);
void pop3_caps_clear(pop3_t* s);
#endif

#endif
