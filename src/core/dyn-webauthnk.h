#ifndef DYN_WEBAUTHNK_H
#define DYN_WEBAUTHNK_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-sb.h"

enum {
    WAK_OK = 0,
    WAK_E_CBOR,
    WAK_E_AUTHDATA,
    WAK_E_COSE,
    WAK_E_CLIENT_JSON,
    WAK_E_TYPE,
    WAK_E_CHALLENGE,
    WAK_E_ORIGIN,
    WAK_E_CROSS_ORIGIN,
    WAK_E_TOP_ORIGIN,
    WAK_E_RPID,
    WAK_E_UP,
    WAK_E_UV,
    WAK_E_BE_BS,
    WAK_E_ALG,
    WAK_E_FORMAT,
    WAK_E_ATT_STMT,
    WAK_E_ATT_SIG,
    WAK_E_ATT_CERT,
    WAK_E_ATT_TRUST,
    WAK_E_CRED_ID,
    WAK_E_SIG,
    WAK_E_COUNTER,
    WAK_E_EXT,
    WAK_E_LIMIT,
    WAK_E_NOMEM,
    WAK_E_ARG,
    WAK_E_COUNT
};

const char* wak_err_name(int err);

#define WAK_CBOR_MAX_DEPTH 16
#define WAK_CBOR_MAX_ITEMS 65536
#define WAK_CBOR_MAX_MAP_DEDUP 256
#define WAK_CBOR_CANON 1u

typedef struct {
    uint8_t major;
    uint8_t info;
    uint64_t v;
} wak_head_t;

size_t wak_cbor_head(const uint8_t* p, size_t n, wak_head_t* h);
int wak_cbor_item_len(const uint8_t* p, size_t n, unsigned flags, size_t* len);
int wak_cbor_map_find_int(const uint8_t* m, size_t n, int64_t key, const uint8_t** v, size_t* vn);
int wak_cbor_map_find_text(const uint8_t* m, size_t n, const char* key, const uint8_t** v, size_t* vn);
int wak_cbor_map_count(const uint8_t* m, size_t n, size_t* count);
int wak_cbor_array_count(const uint8_t* a, size_t n, size_t* count);
int wak_cbor_array_at(const uint8_t* a, size_t n, size_t idx, const uint8_t** v, size_t* vn);
int wak_cbor_get_int(const uint8_t* p, size_t n, int64_t* out);
int wak_cbor_get_bytes(const uint8_t* p, size_t n, const uint8_t** b, size_t* bn);
int wak_cbor_get_text(const uint8_t* p, size_t n, const uint8_t** b, size_t* bn);
int wak_cbor_get_bool(const uint8_t* p, size_t n, int* out);
int wak_cbor_is_map(const uint8_t* p, size_t n);
int wak_utf8_valid(const uint8_t* p, size_t n);

void wak_w_head(dyn_sb_t* sb, unsigned major, uint64_t v);
void wak_w_int(dyn_sb_t* sb, int64_t v);
void wak_w_bytes(dyn_sb_t* sb, const uint8_t* p, size_t n);
void wak_w_text(dyn_sb_t* sb, const char* s, size_t n);
void wak_w_bool(dyn_sb_t* sb, int v);

typedef struct {
    uint32_t cls;
    uint32_t tag;
    int cons;
    const uint8_t* v;
    size_t vn;
    size_t total;
} wak_tlv_t;

size_t wak_der_next(const uint8_t* p, size_t n, wak_tlv_t* t);
int wak_der_oid_is(const wak_tlv_t* t, const uint8_t* oid, size_t oidn);

enum {
    WAK_KTY_OKP = 1,
    WAK_KTY_EC2 = 2,
    WAK_KTY_RSA = 3,
    WAK_KTY_AKP = 7
};

enum {
    WAK_ALG_ES256 = -7,
    WAK_ALG_EDDSA = -8,
    WAK_ALG_PS256 = -37,
    WAK_ALG_PS384 = -38,
    WAK_ALG_PS512 = -39,
    WAK_ALG_ES384 = -35,
    WAK_ALG_ES512 = -36,
    WAK_ALG_RS256 = -257,
    WAK_ALG_RS384 = -258,
    WAK_ALG_RS512 = -259,
    WAK_ALG_RS1 = -65535,
    WAK_ALG_MLDSA44 = -48,
    WAK_ALG_MLDSA65 = -49,
    WAK_ALG_MLDSA87 = -50
};

enum {
    WAK_HASH_NONE = 0,
    WAK_HASH_SHA1,
    WAK_HASH_SHA256,
    WAK_HASH_SHA384,
    WAK_HASH_SHA512
};

enum {
    WAK_SIG_ECDSA = 1,
    WAK_SIG_EDDSA,
    WAK_SIG_PKCS1,
    WAK_SIG_PSS,
    WAK_SIG_MLDSA44,
    WAK_SIG_MLDSA65,
    WAK_SIG_MLDSA87
};

typedef struct {
    int alg;
    int sig;
    int hash;
    int kty;
} wak_algspec_t;

const wak_algspec_t* wak_alg_lookup(int64_t alg);

#define WAK_KEY_MAX 4096
#define WAK_SPKI_MAX 4352
#define WAK_COORD_MAX 66

typedef struct {
    int kty;
    int alg;
    int crv;
    const uint8_t* x;
    const uint8_t* y;
    size_t xl, yl;
    const uint8_t* n;
    size_t nl;
    const uint8_t* e;
    size_t el;
    const uint8_t* pub;
    size_t publ;
} wak_key_t;

int wak_cose_parse(const uint8_t* p, size_t n, wak_key_t* k);
int wak_cose_spki(const wak_key_t* k, uint8_t* out, size_t cap, size_t* len);

#define WAK_FLAG_UP 0x01u
#define WAK_FLAG_UV 0x04u
#define WAK_FLAG_BE 0x08u
#define WAK_FLAG_BS 0x10u
#define WAK_FLAG_AT 0x40u
#define WAK_FLAG_ED 0x80u
#define WAK_FLAG_RFU 0x22u
#define WAK_CRED_ID_MAX 1023

typedef struct {
    const uint8_t* rp_id_hash;
    unsigned flags;
    uint32_t sign_count;
    const uint8_t* aaguid;
    const uint8_t* cred_id;
    size_t cred_id_n;
    const uint8_t* cose;
    size_t cose_n;
    const uint8_t* ext;
    size_t ext_n;
} wak_authdata_t;

int wak_authdata_parse(const uint8_t* p, size_t n, int want_attested, wak_authdata_t* a);

#define WAK_CLIENT_MAX 65536
#define WAK_JSON_MAX_DEPTH 32

typedef struct {
    char* arena;
    const char* type;
    const char* challenge;
    const char* origin;
    const char* top_origin;
    int has_cross;
    int cross;
} wak_client_t;

int wak_client_parse(const uint8_t* p, size_t n, wak_client_t* c);
void wak_client_free(wak_client_t* c);
size_t wak_b64url_encode(const uint8_t* p, size_t n, char* out);
int wak_origin_valid(const char* origin, size_t n);
int wak_rpid_valid(const char* rp, size_t n);
int wak_origin_in_rp(const char* origin, const char* rp);

typedef struct {
    void* u;
    int (*verify)(void* u, const uint8_t* spki, size_t spkin, int sig, int hash,
        const uint8_t* msg, size_t msgn, const uint8_t* sigb, size_t sign);
    int (*key_ok)(void* u, const uint8_t* spki, size_t spkin);
    int (*chain)(void* u, const uint8_t* const* certs, const size_t* lens, size_t ncerts,
        const uint8_t* const* roots, const size_t* rootlens, size_t nroots, int64_t at_sec);
} wak_ops_t;

typedef struct {
    int has_aaguid;
    uint8_t aaguid[16];
    const uint8_t* const* der;
    const size_t* len;
    size_t n;
} wak_roots_t;

#define WAK_X5C_MAX 8
#define WAK_CERT_MAX 16384

typedef struct {
    int version;
    const uint8_t* spki;
    size_t spki_n;
    const uint8_t* subject;
    size_t subject_n;
    const uint8_t* exts;
    size_t exts_n;
    int has_bc;
    int bc_ca;
    int has_eku;
    const uint8_t* eku;
    size_t eku_n;
    int has_san;
    int san_critical;
    const uint8_t* san;
    size_t san_n;
    int has_aaguid;
    int aaguid_critical;
    const uint8_t* aaguid;
    size_t aaguid_n;
    const uint8_t* ext_android;
    size_t ext_android_n;
    const uint8_t* ext_apple;
    size_t ext_apple_n;
} wak_cert_t;

int wak_cert_parse(const uint8_t* der, size_t n, wak_cert_t* c);

enum {
    WAK_ATT_NONE = 0,
    WAK_ATT_SELF,
    WAK_ATT_BASIC
};

enum {
    WAK_FMT_NONE = 1,
    WAK_FMT_PACKED = 2,
    WAK_FMT_TPM = 4,
    WAK_FMT_ANDROID_KEY = 8,
    WAK_FMT_APPLE = 16,
    WAK_FMT_FIDO_U2F = 32,
    WAK_FMT_ALL = 63
};

#define WAK_POL_REQUIRE_UV 1u
#define WAK_POL_ALLOW_CROSS 2u
#define WAK_POL_NO_UP 4u
#define WAK_POL_REQUIRE_TRUSTED 8u
#define WAK_POL_REQUIRE_HW_KEY 16u
#define WAK_POL_ALLOW_REGRESSION 32u
#define WAK_POL_REQUIRE_BE 64u
#define WAK_POL_FORBID_BE 128u

typedef struct {
    const uint8_t* client_json;
    size_t client_json_n;
    const uint8_t* challenge;
    size_t challenge_n;
    const char* const* origins;
    size_t norigins;
    const char* const* top_origins;
    size_t ntop;
    const char* rp_id;
    unsigned policy;
    const int32_t* algs;
    size_t nalgs;
    unsigned formats;
    const wak_roots_t* roots;
    size_t nroots;
    int64_t now_sec;
    const wak_ops_t* ops;
} wak_policy_t;

typedef struct {
    const uint8_t* att_obj;
    size_t att_obj_n;
    wak_authdata_t ad;
    const uint8_t* auth_data;
    size_t auth_data_n;
    wak_key_t key;
    int fmt;
    int att_type;
    int trusted;
    const uint8_t* x5c[WAK_X5C_MAX];
    size_t x5c_n[WAK_X5C_MAX];
    size_t nx5c;
    uint8_t spki[WAK_SPKI_MAX];
    size_t spki_n;
    int detail;
} wak_reg_t;

int wak_verify_registration(const wak_policy_t* pol, const uint8_t* att_obj, size_t att_obj_n, wak_reg_t* out);

typedef struct {
    const uint8_t* auth_data;
    size_t auth_data_n;
    const uint8_t* signature;
    size_t signature_n;
    const uint8_t* cose;
    size_t cose_n;
    uint32_t stored_count;
    int stored_be;
    int stored_bs;
    int check_be;
} wak_assert_in_t;

typedef struct {
    wak_authdata_t ad;
    wak_key_t key;
    int regression;
    int detail;
} wak_assert_t;

int wak_verify_assertion(const wak_policy_t* pol, const wak_assert_in_t* in, wak_assert_t* out);

int wak_att_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh, int fmt,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out);
int wak_tpm_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out);
int wak_android_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out);
int wak_att_x5c(const uint8_t* stmt, size_t n, wak_reg_t* out);
int wak_att_trust(const wak_policy_t* pol, const wak_authdata_t* ad, wak_reg_t* out);
int wak_att_check(const wak_policy_t* pol, const uint8_t* spki, size_t spki_n, int alg,
    const uint8_t* msg, size_t msg_n, const uint8_t* sig, size_t sig_n);
int wak_att_signed(const wak_policy_t* pol, int alg, const uint8_t* spki, size_t spki_n,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh, const uint8_t* sig, size_t sig_n);
int wak_name_attr(const uint8_t* name, size_t n, const uint8_t* oid, size_t oidn, const uint8_t** val, size_t* vn);

#endif
