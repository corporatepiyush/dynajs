#ifndef SMPP_INTERNAL_H
#define SMPP_INTERNAL_H

#include "dyna-nat.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#include "dyna-aio.h"
#include "core/dyn-smppk.h"
#include "core/dyn-timer.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SMPP)
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SMPP_BUILD_MAX 64u
#define SMPP_TEXT_MAX 262144u
#define SMPP_TLV_USER_MAX 32u
#define SMPP_TLV_VALUE_MAX 1024u

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

extern _Thread_local int smpp_in_final;

enum { K_BIND = 1, K_SUBMIT, K_MULTI, K_QUERY, K_CANCEL, K_REPLACE, K_ENQUIRE, K_UNBIND, K_KEEP };
enum { CC_AUTO = 0, CC_UDH, CC_SAR, CC_PAYLOAD };
enum { EN_AUTO = -1, EN_GSM7 = SMPPK_ENC_GSM7, EN_ASCII = SMPPK_ENC_ASCII, EN_BINARY = SMPPK_ENC_BINARY, EN_LATIN1 = SMPPK_ENC_LATIN1, EN_UCS2 = SMPPK_ENC_UCS2 };
enum { MODE_TX = 1, MODE_RX = 2, MODE_TRX = 3 };
enum { F_NONE = 0, F_STATUS, F_TIMEOUT, F_CLOSED, F_CONN, F_THROTTLED, F_PROTO, F_ENCODING, F_LOCAL };
enum { PS_NEW = 0, PS_QUEUED, PS_FLIGHT, PS_DONE };
enum { FK_RESP = 1, FK_DELIVER, FK_UNBIND, FK_REPLY, FK_ALERT, FK_BADRESP };

typedef struct {
    int gsm7_packed;
    int smsc_alphabet;
    int rx;
    uint32_t pdu_max;
    uint32_t max_segments;
    uint32_t reasm_msgs;
    uint32_t reasm_bytes;
    uint64_t reasm_ms;
} smpp_cfg_t;

struct smpp;
struct smpp_cmd;
struct smpp_frame;

typedef struct smpp_part {
    struct smpp_part* next;
    struct smpp_cmd* cmd;
    uint8_t* wire;
    size_t wn;
    uint32_t seq, status;
    unsigned tries;
    uint64_t not_before;
    int state, fail;
    int congestion;
    struct smpp_frame* resp;
} smpp_part_t;

typedef struct smpp_cmd {
    struct smpp_cmd* next;
    int kind, internal;
    smppk_pdu_t tmpl;
    void** own;
    size_t nown, capown;
    smppk_tlv_t* utlv;
    uint32_t nutlv;
    uint8_t* text;
    size_t text_n;
    uint8_t* data;
    size_t data_n;
    int is_text, enc_req, concat, udhi, dc_override, mode_bits;
    uint16_t ref;
    smpp_part_t* parts;
    uint32_t nparts, ndone;
    int enc_err, enc_used;
    char enc_msg[96];
    JSValue resolve, reject;
    struct smpp_cmd *lprev, *lnext;
    struct smpp* owner;
    int reclaim;
} smpp_cmd_t;

typedef struct smpp_frame {
    struct smpp_frame* next;
    int kind;
    uint8_t* raw;
    size_t rawn;
    smppk_pdu_t pdu;
    uint32_t seq, ack_status;
    uint8_t* reply;
    size_t replyn;
    dyn_sb_t text, data;
    int has_text, encoding, is_receipt, partial;
    unsigned parts, total;
    smppk_dlr_t dlr;
    int have_dlr;
} smpp_frame_t;

typedef struct {
    smpp_cfg_t cfg;
    smppk_frame_t frame;
    smppk_reasm_t* reasm;
} smpp_eng_t;

typedef struct smpp_job {
    struct smpp* s;
    uint8_t* in;
    size_t n;
    smpp_cmd_t* cmds[SMPP_BUILD_MAX];
    size_t ncmd;
    smpp_frame_t *fh, *ft;
    int rc, sweep, inq_slot;
    uint64_t now;
} smpp_job_t;

enum { ST_IDLE = 0, ST_CONNECTING, ST_BINDING, ST_BOUND, ST_UNBINDING, ST_DEAD };

typedef struct smpp {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int refs, cb_depth, hooked, released, self_held, strong;
    JSValue self, conn_p, conn_res, conn_rej, close_p, close_res, close_rej, on_deliver, on_close;
    char *host, *ca, *servername, *system_id, *password, *system_type, *address_range;
    uint8_t addr_ton, addr_npi, version;
    uint16_t port;
    int tls, mode, st, fd, busy, tls_wait, eof, closing, bound_ok;
    uint32_t window, max_queue, max_pending, pending_acks;
    uint32_t throttle_retries;
    uint64_t throttle_base, throttle_max, throttle_until;
    uint64_t connect_ms, response_ms, keepalive_ms, last_activity, conn_deadline_ms, close_deadline_ms;
    smpp_eng_t eng;
    smppk_win_t* win;
    smpp_cmd_t *encq_h, *encq_t, *live_h;
    int final;
    smpp_part_t *sendq_h, *sendq_t;
    uint32_t nqueued;
    int keep_out;
    uint16_t ref_ctr;
    dyn_sb_t inq[2];
    int inq_idx;
    uint64_t st_submitted, st_responses, st_delivered, st_receipts, st_bytes_in, st_bytes_out, st_throttled, st_timeouts, st_unmatched, st_alerts;
    int last_congestion;
    int sweep_due;
    uint64_t next_sweep;
    char dead_code[24], dead_msg[160];
    char peer_id[17];
    uint8_t peer_version;
    int parked;
    smpp_job_t job;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls_ctx;
    dyn_tls_conn_t* tconn;
#endif
} smpp_t;

void smpp_strong(smpp_t* s, int on);
void smpp_enter(smpp_t* s);
void smpp_leave(smpp_t* s);
void smpp_release_if_idle(smpp_t* s);
void smpp_pump(smpp_t* s);
void smpp_kill(smpp_t* s, const char* code, const char* msg);
void smpp_tick(void* ud);
void smpp_run_parked(smpp_t* s);
int smpp_open(smpp_t* s);
void smpp_flush(smpp_t* s);
void smpp_begin_close(smpp_t* s);

void smpp_eng_init(smpp_eng_t* e, const smpp_cfg_t* cfg);
void smpp_eng_free(smpp_eng_t* e);
void smpp_eng_work(smpp_eng_t* e, smpp_job_t* j);
void smpp_frames_free(smpp_frame_t* f);
void smpp_frame_free(smpp_frame_t* f);

smpp_cmd_t* smpp_cmd_new(int kind);
void smpp_cmd_free(JSRuntime* rt, smpp_cmd_t* c);
void smpp_cmd_adopt(struct smpp* s, smpp_cmd_t* c);
char* smpp_cmd_dup(smpp_cmd_t* c, const char* p, size_t n);
void* smpp_cmd_alloc(smpp_cmd_t* c, size_t n);
void smpp_part_release(smpp_part_t* p);
void smpp_enqueue(smpp_t* s, smpp_cmd_t* c, int front);
void smpp_cmd_fail_all(smpp_t* s, smpp_cmd_t* c, int fail, const char* msg);

JSValue smpp_error(JSContext* ctx, const char* code, const char* msg, int64_t status, int uncertain);
void smpp_cmd_finish(smpp_t* s, smpp_cmd_t* c);
void smpp_deliver_js(smpp_t* s, smpp_frame_t* f);
void smpp_send_ack(smpp_t* s, uint32_t seq, uint32_t status);
void smpp_bind_done(smpp_t* s, smpp_part_t* p);
const char* smpp_fail_code(int fail);
JSValue smpp_result(smpp_t* s, smpp_cmd_t* c);
#endif

#endif
