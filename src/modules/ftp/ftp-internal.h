#ifndef FTP_INTERNAL_H
#define FTP_INTERNAL_H

#include "dyna-nat.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#include "dyna-aio.h"
#include "core/dyn-ftpk.h"
#include "core/dyn-sb.h"

#define PUTS(b, s) ftpk_buf_put((b), (s), sizeof(s) - 1)
#include "core/dyn-timer.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define FTP_P_E 1u
#define FTP_P_L 2u
#define FTP_P_R 4u
#define FTP_P_A 8u
#define FTP_P_D 16u
#define FTP_P_F 32u
#define FTP_P_M 64u
#define FTP_P_W 128u

enum { FTP_TLS_NONE, FTP_TLS_EXPLICIT, FTP_TLS_IMPLICIT };

typedef struct {
    int tls, require_tls, require_prot, require_reuse, active, strict_peer, sendfile, has_cmd_hook;
    uint32_t line_max, max_fails, login_delay_ms, idle_ms, data_ms, max_conns, max_per_ip;
    uint64_t bandwidth, list_max;
    uint16_t pasv_lo, pasv_hi;
    uint8_t pasv_ip[4];
    int has_pasv_ip;
    const char* name;
} ftp_cfg_t;

enum { PE_NONE, PE_AUTH, PE_HOOK, PE_PASV, PE_XFER, PE_TLS, PE_CLOSE };

#define EV_DELAY 1u
#define EV_ABORT 2u
#define EV_XSTAT 4u
#define EV_DATA_RESET 8u
#define EV_QUIT_AFTER 16u
#define EV_FATAL 32u

enum { XK_NONE, XK_RETR, XK_STOR, XK_APPE, XK_LIST };

typedef struct {
    const ftp_cfg_t* cfg;
    ftpk_lex_t lx;
    int held, held_rc;
    int authed, tls_on, pbsz, prot_p, utf8, epsv_all, type_a, ctl_fam;
    uint32_t fails;
    char* user;
    char cwd[FTPK_PATH_MAX];
    size_t cwdn;
    char* rnfr;
    uint64_t rest;
    int rest_spent;
    unsigned facts, perms;
    int rootfd;
    ftpk_addr_t peer, port;
    int dmode;
    ftpk_cmd_t cmd;
    uint8_t* cmdline;
    size_t cmdlinen;
    char path[FTPK_PATH_MAX];
    size_t pathn;
    int has_path;
    ftpk_buf_t out;
    unsigned ev;
    int pend;
    int dec_ok, dec_code;
    char* dec_root;
    char* dec_text;
    unsigned dec_perms;
    int pasv_kind;
    int xkind, xfd, xascii;
    uint64_t xoff, xsize;
    ftpk_buf_t listing;
} ftpe_t;

void ftpe_init(ftpe_t* e, const ftp_cfg_t* cfg, uint8_t* linebuf);
void ftpe_free(ftpe_t* e);
void ftpe_greet(ftpe_t* e);
void ftpe_feed(ftpe_t* e, const uint8_t* p, size_t n, size_t* used);
void ftpe_resume(ftpe_t* e);
void ftpe_timeout(ftpe_t* e);
void ftpe_reply(ftpe_t* e, int code, const char* text);

struct ftp_srv;

// Embedded in ftp_conn_t.x; xfer_begin zeroes it, xfer_release resets it (and returns early while busy)
typedef struct ftp_xfer {
    // fd: local file owned by the transfer, closed by xfer_release
    int kind, fd, data_fd, pasv_fd, ascii, tls, sending, eof, aborted, busy, done, connecting, hs_wait, stage, in_step, again;
    ftpk_ascii_t as;
    uint64_t off, end, bytes, t0_ms, deadline_ms, next_ms;
    // buf: borrowed from c->xmem (owned by the conn, freed in conn_free); xfer_release does not free it
    uint8_t* buf;
    size_t bufn, bufcap;
    // listing: owned, freed by xfer_release
    ftpk_buf_t listing;
    void* tls_conn;
    int err;
} ftp_xfer_t;

struct ftp_conn;

typedef struct {
    struct ftp_conn* c;
    int op, inq_slot;
    uint8_t* data;
    size_t n, used;
} ftp_job_t;

typedef struct {
    struct ftp_conn* c;
    int write, err;
    uint8_t* p;
    size_t n, len, cap;
    uint64_t off;
    int fd, ascii, last;
    ftpk_ascii_t as;
} ftp_xjob_t;

// Control connection: freed by conn_free at refs 0; it leaves sv->conns and drops its ref on sv
typedef struct ftp_conn {
    struct ftp_conn* next;
    struct ftp_srv* sv;
    // refs: 1 base (dropped by close_fd) + 1 per offload job, pending send or tick loop; busy: a job runs on the engine
    // dead: set by close_fd (fd closed, sv->nconns decremented); in-flight code must test it before using fd or sockets
    int fd, refs, busy, dead, closing, tls_wait, implicit_hs, waiting, paused, holding, quit_after, in_after, fin, inq_idx, parked;
    uint32_t wait_seq;
    uint64_t deadline_ms, hold_until;
    struct sockaddr_storage peer_ss, local_ss;
    socklen_t peer_len, local_len;
    char peer_ip[64];
    int peer_port;
    ftpe_t eng;
    uint8_t* linebuf;
    dyn_sb_t inq[2];
    // session: owned JSValue, freed in conn_free
    JSValue session;
    ftp_job_t job;
    ftp_xjob_t xjob;
    void* ctl_tls;
    uint8_t* xmem;
    uint64_t xmem_idle_ms;
    ftp_xfer_t x;
    int pasv_fd, data_fd;
} ftp_conn_t;

// Server: owned by its DynResource (ftp_dispose); freed by ftp_srv_free once refs is 0 and cb_depth is 0
typedef struct ftp_srv {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    // refs: 1 JS object (ftp_dispose) + 1 per live conn + 1 per running job or tick; cb_depth > 0 defers the free
    int refs, cb_depth, listening, closing, hooked, released, listen_fd, nconns;
    // self: borrowed JS object (pinned by dyn_res_pin), no reference; on_auth and on_command are owned
    JSValue self, on_auth, on_command;
    char *host, *cert, *key, *name;
    uint16_t port;
    ftp_cfg_t cfg;
    uint32_t seq;
    ftp_conn_t* conns;
    uint64_t jobs, sessions, refused, logins, login_failures, hook_errors, files_in, files_out, bytes_in, bytes_out;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls_ctx;
#endif
} ftp_srv_t;

int ftp_server_register(JSContext* ctx, JSModuleDef* m);
int ftp_client_register(JSContext* ctx, JSModuleDef* m);
int ftp_opts(JSContext* ctx, ftp_srv_t* sv, JSValueConst o);
void ftp_on_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
void ftp_kill(ftp_conn_t* c, int bye);
void ftp_kick(ftp_conn_t* c);
void ftp_tick(void* ud);
void ftp_run_parked(ftp_srv_t* sv);
void ftp_srv_unref(ftp_srv_t* sv);
void ftp_conn_unref(ftp_conn_t* c);
void ftp_dispatch(ftp_conn_t* c);
void ftp_decided(ftp_conn_t* c);
int ftp_session_new(ftp_conn_t* c);
#endif

#endif
