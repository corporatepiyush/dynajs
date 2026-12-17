#ifndef DYN_CTAPK_H
#define DYN_CTAPK_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-sb.h"
#include "dyn-webauthnk.h"

#define CTAP_PKT 64
#define CTAP_INIT_DATA 57
#define CTAP_CONT_DATA 59
#define CTAP_MSG_MAX 7609
#define CTAP_BROADCAST 0xFFFFFFFFu
#define CTAP_SLICE_MS 50
#define CTAP_CANCEL_GRACE_MS 500
#define CTAP_LIST_MAX 64
#define CTAP_ASSERT_MAX 128
#define CTAP_PIN_MAX 63
#define CTAP_FIDO_USAGE 0xF1D00001u

enum {
    CTAPHID_PING = 0x01,
    CTAPHID_INIT = 0x06,
    CTAPHID_CBOR = 0x10,
    CTAPHID_CANCEL = 0x11,
    CTAPHID_KEEPALIVE = 0x3B,
    CTAPHID_ERROR = 0x3F
};

enum {
    CTAP_OK = 0,
    CTAP_E_STATUS,
    CTAP_E_HID,
    CTAP_E_TIMEOUT,
    CTAP_E_CANCELLED,
    CTAP_E_TRANSPORT,
    CTAP_E_PROTOCOL,
    CTAP_E_UNSUPPORTED,
    CTAP_E_PIN_NOT_SET,
    CTAP_E_PIN_POLICY,
    CTAP_E_LIMIT,
    CTAP_E_NO_CREDENTIALS,
    CTAP_E_CRYPTO,
    CTAP_E_NOMEM,
    CTAP_E_ABORT,
    CTAP_E_COUNT
};

const char* ctap_err_name(int err);
const char* ctap_status_name(int status);
void ctap_wipe(void* p, size_t n);

size_t ctap_hid_npackets(size_t n);
void ctap_hid_pack(uint8_t pkt[CTAP_PKT], uint32_t cid, uint8_t cmd, const uint8_t* msg, size_t n, size_t index);

typedef struct {
    uint32_t cid;
    uint8_t active;
    uint8_t cmd;
    uint8_t seq;
    size_t total;
    size_t got;
    uint8_t buf[CTAP_MSG_MAX];
} ctap_rx_t;

void ctap_rx_reset(ctap_rx_t* rx, uint32_t cid);
/* 1: a message is complete (cmd, buf, total); 0: more needed or not ours; -1: broken framing. */
int ctap_rx_feed(ctap_rx_t* rx, const uint8_t pkt[CTAP_PKT]);

int ctap_rdesc_is_fido(const uint8_t* d, size_t n);

/* One unnumbered 64-byte report per call over a hidraw-like descriptor; recv: 1, 0 or -CTAP_E_TRANSPORT. */
int ctap_fd_send(int fd, const uint8_t pkt[CTAP_PKT]);
int ctap_fd_recv(int fd, uint8_t pkt[CTAP_PKT], int timeout_ms);

/* send: 0 or -CTAP_E_*; recv: 1 packet, 0 nothing within timeout_ms, or -CTAP_E_*. */
typedef struct {
    void* u;
    int (*send)(void* u, const uint8_t pkt[CTAP_PKT]);
    int (*recv)(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms);
    int (*cancelled)(void* u);
    int64_t (*now_ms)(void* u);
} ctap_io_t;

typedef struct {
    const ctap_io_t* io;
    int64_t deadline;
    uint32_t cid;
    int hid_error;
    ctap_rx_t rx;
} ctap_chan_t;

int ctap_hid_open_channel(ctap_chan_t* ch, const uint8_t nonce[8]);
int ctap_hid_transact(ctap_chan_t* ch, uint8_t cmd, const uint8_t* msg, size_t n);

typedef struct {
    const uint8_t* p;
    size_t n;
    size_t pos;
    size_t left;
    int map;
} ctap_iter_t;

int ctap_iter_init(ctap_iter_t* it, const uint8_t* p, size_t n, unsigned major);
/* 1 with the next entry (k is NULL for arrays), 0 at the end, -1 malformed. */
int ctap_iter_next(ctap_iter_t* it, const uint8_t** k, size_t* kn, const uint8_t** v, size_t* vn);

typedef struct {
    int rk, up, uv, plat, client_pin, puat, no_mcga, always_uv, mc_uv_not_rqd;
    int cred_mgmt, cred_mgmt_pre;
    int proto1, proto2;
    int force_pin_change;
    int ext_hmac_secret, ext_cred_protect, ext_min_pin_len;
    uint64_t max_msg, max_list, max_id, min_pin;
    const uint8_t* aaguid;
} ctap_info_t;

int ctap_info_parse(const uint8_t* p, size_t n, ctap_info_t* o);

typedef struct {
    const uint8_t* fmt;
    size_t fmt_n;
    const uint8_t* auth_data;
    size_t auth_data_n;
    const uint8_t* att_stmt;
    size_t att_stmt_n;
    wak_authdata_t ad;
    wak_key_t key;
} ctap_att_t;

int ctap_att_parse(const uint8_t* p, size_t n, ctap_att_t* o);

typedef struct {
    const uint8_t* cred_id;
    size_t cred_id_n;
    const uint8_t* auth_data;
    size_t auth_data_n;
    const uint8_t* sig;
    size_t sig_n;
    const uint8_t* user_id;
    size_t user_id_n;
    const uint8_t* user_name;
    size_t user_name_n;
    const uint8_t* display;
    size_t display_n;
    uint64_t count;
    int selected;
    wak_authdata_t ad;
} ctap_assert_t;

int ctap_assert_parse(const uint8_t* p, size_t n, ctap_assert_t* o);
int ctap_ec2_parse(const uint8_t* p, size_t n, uint8_t xy[64]);

typedef struct {
    const uint8_t* id;
    size_t n;
} ctap_bytes_t;

typedef struct {
    const uint8_t* cdh;
    const char* rp_id;
    const char* rp_name;
    const uint8_t* user_id;
    size_t user_id_n;
    const char* user_name;
    const char* user_display;
    const int32_t* algs;
    size_t nalgs;
    const ctap_bytes_t* exclude;
    size_t nexclude;
    int rk;
    int ext_cred_protect;
    int ext_hmac_secret;
    int ext_min_pin_len;
} ctap_mc_params_t;

typedef struct {
    const uint8_t* cdh;
    const char* rp_id;
    const ctap_bytes_t* allow;
    size_t nallow;
    int up;
    int ext_hmac_secret;
    uint8_t hmac_salt1[32];
    int has_salt2;
    uint8_t hmac_salt2[32];
} ctap_ga_params_t;

/* Every callback returns 0 on success. */
typedef struct {
    void* u;
    int (*sha256)(void* u, const uint8_t* p, size_t n, uint8_t out[32]);
    int (*hmac256)(void* u, const uint8_t* key, size_t kn, const uint8_t* msg, size_t mn, uint8_t out[32]);
    int (*ecdh_p256)(void* u, const uint8_t peer_xy[64], uint8_t own_xy[64], uint8_t z[32]);
    int (*aes256cbc)(void* u, int encrypt, const uint8_t key[32], const uint8_t iv[16], const uint8_t* in, size_t n, uint8_t* out);
    int (*random)(void* u, uint8_t* out, size_t n);
} ctap_crypto_t;

typedef struct {
    uint8_t z[32];
    uint8_t keys[64];
    uint8_t pin_hash[32];
    uint8_t token[32];
} ctap_secrets_t;

typedef struct {
    uint8_t* p;
    size_t n;
} ctap_blob_t;

typedef struct {
    uint8_t rp_id_hash[32];
    char* rp_id;
    char* rp_name;
    uint8_t cred_id[WAK_CRED_ID_MAX];
    size_t cred_id_n;
    uint8_t* cose_pub;
    size_t cose_pub_n;
    int alg;
    uint8_t user_id[64];
    size_t user_id_n;
    char* user_name;
    char* user_display;
    int cred_protect;
} ctap_cm_cred_t;

typedef struct {
    const ctap_io_t* io;
    const ctap_crypto_t* crypto;
    /* pin: borrowed NFC UTF-8, wiped by the caller; NULL for none. */
    const uint8_t* pin;
    size_t pin_n;
    size_t pin_points;
    int uv;
    int64_t timeout_ms;
    int status;
    uint8_t auth_proto;
    ctap_info_t info;
    /* info_raw, resp: owned, released by ctap_op_free; info.aaguid points into info_raw. */
    ctap_blob_t info_raw;
    ctap_blob_t resp[CTAP_ASSERT_MAX];
    size_t nresp;
    /* only: borrowed from params.allow when exactly one entry was sent. */
    const ctap_bytes_t* only;
    uint8_t hmac_out[64];
    size_t hmac_out_len;
    int pin_retries;
    int pin_power_cycle;
    int uv_retries;
    uint64_t cm_existing;
    uint64_t cm_remaining;
    ctap_cm_cred_t* cm_creds;
    size_t cm_ncreds;
    ctap_secrets_t sec;
    ctap_chan_t ch;
} ctap_op_t;

int ctap_op_get_info(ctap_op_t* op);
int ctap_op_make_credential(ctap_op_t* op, const ctap_mc_params_t* p);
int ctap_op_get_assertion(ctap_op_t* op, const ctap_ga_params_t* p);
int ctap_op_get_pin_retries(ctap_op_t* op);
int ctap_op_get_uv_retries(ctap_op_t* op);
int ctap_op_set_pin(ctap_op_t* op, const uint8_t* new_pin, size_t new_n, size_t new_points);
int ctap_op_change_pin(ctap_op_t* op, const uint8_t* new_pin, size_t new_n, size_t new_points);
int ctap_op_cred_meta(ctap_op_t* op);
int ctap_op_cred_enum(ctap_op_t* op);
int ctap_op_cred_delete(ctap_op_t* op, const uint8_t* cred_id, size_t cred_id_n);
void ctap_op_free(ctap_op_t* op);

#endif
