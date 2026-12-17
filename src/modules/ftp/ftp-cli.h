#ifndef FTP_CLI_H
#define FTP_CLI_H

#include "ftp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <stdatomic.h>

#define FC_IO 65536u
#define FC_REC 17000u
#define FC_ENTRIES_MAX (1u << 20)

enum { FC_E_NONE, FC_E_REPLY, FC_E_AUTH, FC_E_CONNECTION, FC_E_TLS, FC_E_TIMEOUT, FC_E_PROTOCOL, FC_E_CLOSED, FC_E_LIMIT, FC_E_LOCAL, FC_E_STATE, FC_E_NOMEM };

enum { FC_CONNECT, FC_LIST, FC_STAT, FC_SIZE, FC_PWD, FC_CWD, FC_MKD, FC_RMD, FC_DELE, FC_RENAME, FC_RETR, FC_STOR, FC_QUIT };

typedef struct {
    int kind, reply;
    char msg[200];
} fc_err_t;

typedef struct {
    int tls;
    uint16_t port;
    uint32_t timeout_ms;
    uint64_t list_max, get_max;
    // host, servername, ca, user, password: owned, freed by fc_free; password is wiped after login
    char *host, *servername, *ca, *user, *password;
} fc_cfg_t;

typedef struct {
    int op;
    // a, b, data: owned, freed by fc_op_free; a is the remote path, b the new remote path or the local file
    char *a, *b;
    uint8_t* data;
    size_t datan;
    uint64_t offset;
    int resume, append;
    // out, ent: results owned by the op, freed by fc_op_free; ent points into out
    uint8_t* out;
    size_t outn, outcap;
    ftpk_mlsx_t* ent;
    size_t nent;
    uint64_t num;
    fc_err_t err;
} fc_op_t;

typedef struct {
    int fd;
    // tls: owned dyn_tls_conn_t, freed by the channel close
    void* tls;
} fc_ch_t;

// One connection: used by one thread at a time (the worker while a job runs); only fc_cancel may be called concurrently
typedef struct {
    fc_cfg_t cfg;
    atomic_int cancelled;
    // wake: owned pipe written by fc_cancel, closed by fc_free
    int wake[2];
    fc_ch_t ctl;
    // tctx: owned reference on the TLS client context, dropped by fc_free
    void* tctx;
    int broken, no_epsv;
    struct sockaddr_storage peer;
    socklen_t peer_len;
    ftpk_rp_t rp;
    size_t rlen, rpos;
    // err: borrowed from the running op
    fc_err_t* err;
    uint8_t rbuf[4096], ibuf[FC_REC], obuf[FC_REC];
} fc_t;

int fc_init(fc_t* c);
void fc_cancel(fc_t* c);
void fc_close(fc_t* c);
void fc_free(fc_t* c);
void fc_run(fc_t* c, fc_op_t* op);
void fc_op_free(fc_op_t* op);
#endif

#endif
