#include "dyna-tls.h"

#ifdef CONFIG_TLS

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#endif

#define DYNA_CA_BUNDLE_REL "tests/corpus/ca-bundle.pem"

static char* tls_bundle_path(void)
{
    char exebuf[4096] = { 0 };
    char* slash;
    char* out;
    size_t dirlen;
#if defined(__APPLE__)
    uint32_t sz = sizeof exebuf;
    if (_NSGetExecutablePath(exebuf, &sz) != 0)
        return NULL;
#elif defined(__linux__)
    ssize_t k = readlink("/proc/self/exe", exebuf, sizeof exebuf - 1);
    if (k <= 0 || (size_t)k >= sizeof exebuf - 1)
        return NULL;
    exebuf[k] = '\0';
#else
    return NULL;
#endif
    slash = strrchr(exebuf, '/');
    if (!slash)
        return NULL;
    dirlen = (size_t)(slash - exebuf);
    out = (char*)malloc(dirlen + 1 + sizeof(DYNA_CA_BUNDLE_REL));
    if (!out)
        return NULL;
    memcpy(out, exebuf, dirlen);
    out[dirlen] = '/';
    memcpy(out + dirlen + 1, DYNA_CA_BUNDLE_REL, sizeof(DYNA_CA_BUNDLE_REL));
    return out;
}

#define TLS_SESS_SLOTS 8

// Slot of the process-wide resumption cache, guarded by tls_sess_cache.lock
typedef struct {
    // owner: identity key only, never dereferenced; tls_ctx_destroy purges the slots keyed by the ctx
    dyn_tls_ctx_t* owner;
    // name, s: owned; lookups hand out an extra up_ref of s; both are freed on eviction, replacement or purge
    char* name;
    SSL_SESSION* s;
    unsigned long used;
} tls_sess_slot_t;

static struct {
    pthread_mutex_t lock;
    tls_sess_slot_t slot[TLS_SESS_SLOTS];
    unsigned long tick;
} tls_sess_cache = { PTHREAD_MUTEX_INITIALIZER, { { 0 } }, 0 };

static int tls_streq_opt(const char* a, const char* b)
{
    return (a == b) || (a && b && strcmp(a, b) == 0);
}

static void tls_sess_store(dyn_tls_ctx_t* c, const char* name, SSL_SESSION* s)
{
    int i, victim;
    char* copy;

    if (!s)
        return;
    if (!name || !*name || !SSL_SESSION_is_resumable(s)) {
        SSL_SESSION_free(s);
        return;
    }
    copy = strdup(name);
    if (!copy) {
        SSL_SESSION_free(s);
        return;
    }
    pthread_mutex_lock(&tls_sess_cache.lock);
    victim = -1;
    for (i = 0; i < TLS_SESS_SLOTS; i++) {
        if (!tls_sess_cache.slot[i].s && victim < 0)
            victim = i;
        if (tls_sess_cache.slot[i].s
            && tls_sess_cache.slot[i].owner == c
            && tls_streq_opt(tls_sess_cache.slot[i].name, name)) {
            free(tls_sess_cache.slot[i].name);
            SSL_SESSION_free(tls_sess_cache.slot[i].s);
            tls_sess_cache.slot[i].s = NULL;
            tls_sess_cache.slot[i].name = NULL;
            victim = i;
            break;
        }
    }
    if (victim < 0) {
        victim = 0;
        for (i = 1; i < TLS_SESS_SLOTS; i++)
            if (tls_sess_cache.slot[i].used < tls_sess_cache.slot[victim].used)
                victim = i;
        free(tls_sess_cache.slot[victim].name);
        SSL_SESSION_free(tls_sess_cache.slot[victim].s);
        tls_sess_cache.slot[victim].s = NULL;
        tls_sess_cache.slot[victim].name = NULL;
    }
    tls_sess_cache.slot[victim].owner = c;
    tls_sess_cache.slot[victim].name = copy;
    tls_sess_cache.slot[victim].s = s;
    tls_sess_cache.slot[victim].used = ++tls_sess_cache.tick;
    pthread_mutex_unlock(&tls_sess_cache.lock);
}

static SSL_SESSION* tls_sess_lookup(dyn_tls_ctx_t* c, const char* name)
{
    SSL_SESSION* s = NULL;
    int i;

    if (!name || !*name)
        return NULL;
    pthread_mutex_lock(&tls_sess_cache.lock);
    for (i = 0; i < TLS_SESS_SLOTS; i++) {
        if (tls_sess_cache.slot[i].s
            && tls_sess_cache.slot[i].owner == c
            && tls_streq_opt(tls_sess_cache.slot[i].name, name)) {
            s = tls_sess_cache.slot[i].s;
            SSL_SESSION_up_ref(s);
            tls_sess_cache.slot[i].used = ++tls_sess_cache.tick;
            break;
        }
    }
    pthread_mutex_unlock(&tls_sess_cache.lock);
    return s;
}

// Cached ctxs are shared through tls_ctx_cache; dyn_tls_ctx_free destroys the ctx when no holder or conn remains
struct dyn_tls_ctx {
    SSL_CTX* ctx;
    char* alpn_wire;
    size_t alpn_len;
    int insecure;
    // refs: guarded by tls_ctx_cache.lock; 2 when cached (slot + creator), +1 per cache hit; 0 for an uncached ctx
    int refs;
    // conn_refs: live dyn_tls_conn_t using the ctx (same lock); the ctx is not destroyed while it is above 0
    int conn_refs;
    // orphaned: dyn_tls_ctx_free ran while conns were live; the last tls_ctx_conn_release destroys the ctx
    int orphaned;
};

#define TLS_CTX_CACHE_MAX 8

typedef struct {
    char *ca_file, *ca_dir, *ca_pem, *alpn;
    char *cert, *key;
    int insecure, min_version;
    dyn_tls_ctx_t* ctx;
    unsigned long used;
} tls_cache_slot_t;

static struct {
    pthread_mutex_t lock;
    tls_cache_slot_t slot[TLS_CTX_CACHE_MAX];
    int n;
    unsigned long tick;
} tls_ctx_cache = { PTHREAD_MUTEX_INITIALIZER, { { 0 } }, 0, 0 };

static int tls_key_eq(const tls_cache_slot_t* s, const dyn_tls_opts_t* o)
{
    return s->insecure == o->insecure
        && s->min_version == o->min_version
        && tls_streq_opt(s->ca_file, o->ca_file)
        && tls_streq_opt(s->ca_dir, o->ca_dir)
        && tls_streq_opt(s->ca_pem, o->ca_pem)
        && tls_streq_opt(s->alpn, o->alpn)
        && tls_streq_opt(s->cert, o->cert)
        && tls_streq_opt(s->key, o->key);
}

// ssl owns rbio and wbio (SSL_set_bio); dyn_tls_conn_free is the only release
struct dyn_tls_conn {
    SSL* ssl;
    BIO* rbio;
    BIO* wbio;
    int handshake_done;
    int fatal;
    int peer_closed;
    uint8_t bind[16];
    uint8_t bind_n;
    char err[192];
    // owner: ctx kept alive by one conn_refs count (taken in dyn_tls_conn_new); NULL for accepted conns
    dyn_tls_ctx_t* owner;
    // sess_name: owned server name keying the resumption slot; freed by dyn_tls_conn_free
    char* sess_name;
};

const char* dyn_tls_runtime_version(void)
{
    return OpenSSL_version(OPENSSL_VERSION);
}

const char* dyn_tls_backend(void) { return "openssl"; }

static void tls_err(char* dst, size_t cap, const char* what)
{
    unsigned long e = ERR_get_error();
    char buf[128];
    size_t off;
    int k;

    if (!e) {
        snprintf(dst, cap, "%s", what);
        ERR_clear_error();
        return;
    }
    off = (size_t)snprintf(dst, cap, "%s: ", what);
    for (k = 0; e; k++) {
        if (k == 3)
            break;
        ERR_error_string_n(e, buf, sizeof buf);
        if (off < cap)
            off += (size_t)snprintf(dst + off, cap - off, "%s%s",
                k ? "; " : "", buf);
        e = ERR_get_error();
    }
    ERR_clear_error();
}

static int alpn_encode(const char* csv, char** out, size_t* outlen)
{
    size_t n = strlen(csv), i = 0, w = 0;
    char* buf;
    *out = NULL;
    *outlen = 0;
    if (n == 0)
        return 0;
    buf = (char*)malloc(n + 2);
    if (!buf)
        return -1;
    while (i <= n) {
        size_t start = i;
        while (i < n && csv[i] != ',')
            i++;
        if (i == start || i - start > 255) {
            free(buf);
            return -1;
        }
        buf[w++] = (char)(i - start);
        memcpy(buf + w, csv + start, i - start);
        w += i - start;
        if (i >= n)
            break;
        i++;
    }
    *out = buf;
    *outlen = w;
    return 0;
}

static int tls_alpn_select(SSL* ssl, const unsigned char** out,
    unsigned char* outlen, const unsigned char* in,
    unsigned int inlen, void* arg)
{
    const dyn_tls_ctx_t* c = (const dyn_tls_ctx_t*)arg;
    const unsigned char *p = in, *end = in + inlen;
    (void)ssl;

    if (!c->alpn_wire || c->alpn_len == 0)
        return SSL_TLSEXT_ERR_NOACK;
    while (p < end) {
        unsigned char l = *p;
        size_t w = 0;
        if (p + 1 + l > end)
            break;
        while (w + 1 <= c->alpn_len) {
            unsigned char ml = (unsigned char)c->alpn_wire[w];
            if (w + 1u + ml > c->alpn_len)
                break;
            if (ml == l && memcmp(c->alpn_wire + w + 1, p + 1, l) == 0) {
                *out = p + 1;
                *outlen = l;
                return SSL_TLSEXT_ERR_OK;
            }
            w += 1u + ml;
        }
        p += 1u + l;
    }
    return SSL_TLSEXT_ERR_NOACK;
}

#if defined(__APPLE__)
typedef long CFIndex;
typedef struct __CFArray* CFArrayRef;
typedef struct __CFData* CFDataRef;
typedef struct OpaqueSecCertificateRef* SecCertificateRef;

static int tls_add_macos_anchors(X509_STORE* store)
{
    void* sec;
    CFArrayRef anchors = NULL;
    CFIndex i, n;
    int (*copy_anchors)(CFArrayRef*);
    CFDataRef (*cert_data)(SecCertificateRef);
    long (*cf_count)(CFArrayRef);
    const void* (*cf_get)(CFArrayRef, CFIndex);
    const unsigned char* (*cf_ptr)(CFDataRef);
    long (*cf_len)(CFDataRef);
    void (*cf_rel)(const void*);
    int added = 0;

    sec = dlopen("/System/Library/Frameworks/Security.framework/Security",
        RTLD_LAZY);
    if (!sec)
        return -1;
    copy_anchors = (int (*)(CFArrayRef*))dlsym(sec,
        "SecTrustCopyAnchorCertificates");
    cert_data = (CFDataRef (*)(SecCertificateRef))dlsym(sec,
        "SecCertificateCopyData");
    cf_count = (long (*)(CFArrayRef))dlsym(RTLD_DEFAULT, "CFArrayGetCount");
    cf_get = (const void* (*)(CFArrayRef, CFIndex))dlsym(RTLD_DEFAULT,
        "CFArrayGetValueAtIndex");
    cf_ptr = (const unsigned char* (*)(CFDataRef))dlsym(RTLD_DEFAULT,
        "CFDataGetBytePtr");
    cf_len = (long (*)(CFDataRef))dlsym(RTLD_DEFAULT, "CFDataGetLength");
    cf_rel = (void (*)(const void*))dlsym(RTLD_DEFAULT, "CFRelease");
    if (!copy_anchors || !cert_data || !cf_count || !cf_get || !cf_ptr
        || !cf_len || !cf_rel || copy_anchors(&anchors) != 0 || !anchors)
        return -1;
    n = cf_count(anchors);
    for (i = 0; i < n; i++) {
        SecCertificateRef c = (SecCertificateRef)(void*)(uintptr_t)cf_get(anchors, i);
        CFDataRef d = cert_data(c);
        const unsigned char* p;
        X509* x;
        if (!d)
            continue;
        p = cf_ptr(d);
        x = d2i_X509(NULL, &p, (long)cf_len(d));
        if (x) {
            X509_STORE_add_cert(store, x);
            X509_free(x);
            added++;
        }
        cf_rel(d);
    }
    cf_rel(anchors);
    dlclose(sec);
    return added > 0 ? 0 : -1;
}
#else
static int tls_add_macos_anchors(X509_STORE* store)
{
    (void)store;
    return -1;
}
#endif

static int tls_load_default_roots(SSL_CTX* ctx, char* err, size_t errlen)
{
    X509_STORE* store = SSL_CTX_get_cert_store(ctx);
    int have = 0;

    if (tls_add_macos_anchors(store) == 0)
        have = 1;
    if (SSL_CTX_set_default_verify_paths(ctx))
        have = 1;
    {
        char* bundled = tls_bundle_path();
        if (bundled) {
            if (SSL_CTX_load_verify_locations(ctx, bundled, NULL))
                have = 1;
            else
                ERR_clear_error();
            free(bundled);
        }
    }
    if (!have) {
        snprintf(err, errlen, "no trust store: platform roots and vendored "
                              "Mozilla bundle both unavailable");
        return -1;
    }
    return 0;
}

static int tls_load_pem_roots(SSL_CTX* ctx, const char* pem, char* err,
    size_t errlen)
{
    X509_STORE* store = SSL_CTX_get_cert_store(ctx);
    BIO* b = BIO_new_mem_buf(pem, -1);
    X509* x;
    int added = 0;
    if (!b || !store) {
        BIO_free(b);
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    while ((x = PEM_read_bio_X509(b, NULL, NULL, NULL)) != NULL) {
        if (X509_STORE_add_cert(store, x) == 1)
            added++;
        X509_free(x);
    }
    ERR_clear_error();
    BIO_free(b);
    if (!added) {
        snprintf(err, errlen, "ca: no PEM certificate could be read");
        return -1;
    }
    return 0;
}

dyn_tls_ctx_t* dyn_tls_ctx_client(const dyn_tls_opts_t* o,
    char* err, size_t errlen)
{
    dyn_tls_ctx_t* c;
    dyn_tls_ctx_t* dead = NULL;
    long opts;
    int i, appended = 0;

    pthread_mutex_lock(&tls_ctx_cache.lock);
    for (i = 0; i < tls_ctx_cache.n; i++) {
        if (tls_key_eq(&tls_ctx_cache.slot[i], o)) {
            c = tls_ctx_cache.slot[i].ctx;
            if (!c)
                continue;
            c->refs++;
            tls_ctx_cache.slot[i].used = ++tls_ctx_cache.tick;
            pthread_mutex_unlock(&tls_ctx_cache.lock);
            return c;
        }
    }
    pthread_mutex_unlock(&tls_ctx_cache.lock);

    c = (dyn_tls_ctx_t*)calloc(1, sizeof(*c));
    if (!c) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }

    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) {
        tls_err(err, errlen, "SSL_CTX_new");
        free(c);
        return NULL;
    }

    if (!SSL_CTX_set_min_proto_version(c->ctx,
            o->min_version >= 13 ? TLS1_3_VERSION : TLS1_2_VERSION)) {
        tls_err(err, errlen, "set_min_proto_version");
        goto fail;
    }
    opts = SSL_OP_NO_COMPRESSION;
#ifdef SSL_OP_NO_RENEGOTIATION
    opts |= SSL_OP_NO_RENEGOTIATION;
#endif
    SSL_CTX_set_options(c->ctx, opts);

    if (!SSL_CTX_set_cipher_list(c->ctx,
            "ECDHE+AESGCM:ECDHE+CHACHA20:!aNULL:!eNULL:!MD5:!RC4:!3DES")) {
        tls_err(err, errlen, "set_cipher_list");
        goto fail;
    }

    c->insecure = o->insecure;
    if (o->insecure) {
        SSL_CTX_set_verify(c->ctx, SSL_VERIFY_NONE, NULL);
    } else {
        SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
        SSL_CTX_set_verify_depth(c->ctx, 8);
        if (o->ca_pem) {
            if (tls_load_pem_roots(c->ctx, o->ca_pem, err, errlen))
                goto fail;
        } else if (o->ca_file || o->ca_dir) {
            if (!SSL_CTX_load_verify_locations(c->ctx, o->ca_file, o->ca_dir)) {
                tls_err(err, errlen, "load_verify_locations");
                goto fail;
            }
        } else if (tls_load_default_roots(c->ctx, err, errlen)) {
            goto fail;
        }
    }

    if (o->cert || o->key) {
        if (!o->cert || !o->key) {
            snprintf(err, errlen, "tls: `cert` and `key` must be given together");
            goto fail;
        }
        if (SSL_CTX_use_certificate_chain_file(c->ctx, o->cert) != 1) {
            tls_err(err, errlen, "cannot read the client certificate");
            goto fail;
        }
        if (SSL_CTX_use_PrivateKey_file(c->ctx, o->key, SSL_FILETYPE_PEM) != 1) {
            tls_err(err, errlen, "cannot read the client key");
            goto fail;
        }
        if (SSL_CTX_check_private_key(c->ctx) != 1) {
            tls_err(err, errlen, "the client key does not match the certificate");
            goto fail;
        }
    }

    if (o->alpn && *o->alpn) {
        if (alpn_encode(o->alpn, &c->alpn_wire, &c->alpn_len) != 0) {
            snprintf(err, errlen, "bad alpn list");
            goto fail;
        }
        if (SSL_CTX_set_alpn_protos(c->ctx,
                (const unsigned char*)c->alpn_wire, (unsigned)c->alpn_len)) {
            tls_err(err, errlen, "set_alpn_protos");
            goto fail;
        }
    }

    c->refs = 1;
    pthread_mutex_lock(&tls_ctx_cache.lock);
    for (i = 0; i < tls_ctx_cache.n; i++) {
        if (tls_key_eq(&tls_ctx_cache.slot[i], o)) {
            dyn_tls_ctx_t* winner = tls_ctx_cache.slot[i].ctx;
            winner->refs++;
            tls_ctx_cache.slot[i].used = ++tls_ctx_cache.tick;
            pthread_mutex_unlock(&tls_ctx_cache.lock);
            dyn_tls_ctx_free(c);
            return winner;
        }
    }
    if (tls_ctx_cache.n < TLS_CTX_CACHE_MAX) {
        i = tls_ctx_cache.n++;
        appended = 1;
    } else {
        int ev = 0, k;
        for (k = 1; k < tls_ctx_cache.n; k++)
            if (tls_ctx_cache.slot[k].used < tls_ctx_cache.slot[ev].used)
                ev = k;
        dead = tls_ctx_cache.slot[ev].ctx;
        free(tls_ctx_cache.slot[ev].ca_file);
        free(tls_ctx_cache.slot[ev].ca_dir);
        free(tls_ctx_cache.slot[ev].ca_pem);
        free(tls_ctx_cache.slot[ev].alpn);
        free(tls_ctx_cache.slot[ev].cert);
        free(tls_ctx_cache.slot[ev].key);
        i = ev;
    }
    tls_ctx_cache.slot[i].ca_file = o->ca_file ? strdup(o->ca_file) : NULL;
    tls_ctx_cache.slot[i].ca_dir = o->ca_dir ? strdup(o->ca_dir) : NULL;
    tls_ctx_cache.slot[i].ca_pem = o->ca_pem ? strdup(o->ca_pem) : NULL;
    tls_ctx_cache.slot[i].alpn = o->alpn ? strdup(o->alpn) : NULL;
    tls_ctx_cache.slot[i].cert = o->cert ? strdup(o->cert) : NULL;
    tls_ctx_cache.slot[i].key = o->key ? strdup(o->key) : NULL;
    if ((!o->ca_file || tls_ctx_cache.slot[i].ca_file)
        && (!o->ca_dir || tls_ctx_cache.slot[i].ca_dir)
        && (!o->ca_pem || tls_ctx_cache.slot[i].ca_pem)
        && (!o->alpn || tls_ctx_cache.slot[i].alpn)
        && (!o->cert || tls_ctx_cache.slot[i].cert)
        && (!o->key || tls_ctx_cache.slot[i].key)) {
        tls_ctx_cache.slot[i].insecure = o->insecure;
        tls_ctx_cache.slot[i].min_version = o->min_version;
        tls_ctx_cache.slot[i].ctx = c;
        tls_ctx_cache.slot[i].used = ++tls_ctx_cache.tick;
        c->refs = 2;
    } else {
        free(tls_ctx_cache.slot[i].ca_file);
        free(tls_ctx_cache.slot[i].ca_dir);
        free(tls_ctx_cache.slot[i].ca_pem);
        free(tls_ctx_cache.slot[i].alpn);
        free(tls_ctx_cache.slot[i].cert);
        free(tls_ctx_cache.slot[i].key);
        tls_ctx_cache.slot[i].ca_file = NULL;
        tls_ctx_cache.slot[i].ca_dir = NULL;
        tls_ctx_cache.slot[i].ca_pem = NULL;
        tls_ctx_cache.slot[i].alpn = NULL;
        tls_ctx_cache.slot[i].cert = NULL;
        tls_ctx_cache.slot[i].key = NULL;
        tls_ctx_cache.slot[i].ctx = NULL;
        tls_ctx_cache.slot[i].used = 0;
        if (appended)
            tls_ctx_cache.n--;
        c->refs = 0;
    }
    pthread_mutex_unlock(&tls_ctx_cache.lock);
    if (dead)
        dyn_tls_ctx_free(dead);
    return c;
fail:
    dyn_tls_ctx_free(c);
    return NULL;
}

dyn_tls_ctx_t* dyn_tls_ctx_server(const dyn_tls_srv_opts_t* o,
    char* err, size_t errlen)
{
    dyn_tls_ctx_t* c;
    long opts;

    if (!o->cert || !o->key) {
        snprintf(err, errlen, "a TLS server needs both `cert` and `key`");
        return NULL;
    }
    c = (dyn_tls_ctx_t*)calloc(1, sizeof(*c));
    if (!c) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    c->ctx = SSL_CTX_new(TLS_server_method());
    if (!c->ctx) {
        tls_err(err, errlen, "SSL_CTX_new");
        free(c);
        return NULL;
    }

    if (!SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION)) {
        tls_err(err, errlen, "set_min_proto_version");
        goto fail;
    }
    opts = SSL_OP_NO_COMPRESSION | SSL_OP_CIPHER_SERVER_PREFERENCE;
#ifdef SSL_OP_NO_RENEGOTIATION
    opts |= SSL_OP_NO_RENEGOTIATION;
#endif
    SSL_CTX_set_options(c->ctx, opts);
    if (!SSL_CTX_set_cipher_list(c->ctx,
            "ECDHE+AESGCM:ECDHE+CHACHA20:!aNULL:!eNULL:!MD5:!RC4:!3DES")) {
        tls_err(err, errlen, "set_cipher_list");
        goto fail;
    }
    SSL_CTX_set_session_id_context(c->ctx,
        (const unsigned char*)"dynajs-tls-server", 17);
    if (SSL_CTX_use_certificate_chain_file(c->ctx, o->cert) != 1) {
        tls_err(err, errlen, "cannot read the certificate chain");
        goto fail;
    }
    if (SSL_CTX_use_PrivateKey_file(c->ctx, o->key, SSL_FILETYPE_PEM) != 1) {
        tls_err(err, errlen, "cannot read the private key");
        goto fail;
    }
    if (SSL_CTX_check_private_key(c->ctx) != 1) {
        tls_err(err, errlen, "the private key does not match the certificate");
        goto fail;
    }
    if (o->request_cert) {
        if (!o->ca_file) {
            snprintf(err, errlen, "requestCert needs `ca` (a PEM trust store): "
                                  "a client certificate cannot be verified "
                                  "without one");
            goto fail;
        }
        if (!SSL_CTX_load_verify_locations(c->ctx, o->ca_file, NULL)) {
            tls_err(err, errlen, "cannot read the client-cert trust store");
            goto fail;
        }
        SSL_CTX_set_verify(c->ctx,
            SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
        SSL_CTX_set_verify_depth(c->ctx, 8);
    }
    if (o->alpn && *o->alpn) {
        if (alpn_encode(o->alpn, &c->alpn_wire, &c->alpn_len) != 0) {
            snprintf(err, errlen, "bad alpn list");
            goto fail;
        }
        SSL_CTX_set_alpn_select_cb(c->ctx, tls_alpn_select, c);
    }
    return c;
fail:
    dyn_tls_ctx_free(c);
    return NULL;
}

static void tls_ctx_destroy(dyn_tls_ctx_t* c);

void dyn_tls_ctx_free(dyn_tls_ctx_t* c)
{
    int last, held;
    if (!c)
        return;
    if (c->refs > 0) {
        pthread_mutex_lock(&tls_ctx_cache.lock);
        last = (--c->refs == 0);
        pthread_mutex_unlock(&tls_ctx_cache.lock);
        if (!last)
            return;
    }
    pthread_mutex_lock(&tls_ctx_cache.lock);
    held = c->conn_refs > 0;
    if (held)
        c->orphaned = 1;
    pthread_mutex_unlock(&tls_ctx_cache.lock);
    if (!held)
        tls_ctx_destroy(c);
}

static void tls_ctx_conn_release(dyn_tls_ctx_t* c)
{
    int destroy;
    pthread_mutex_lock(&tls_ctx_cache.lock);
    destroy = (--c->conn_refs == 0) && c->orphaned;
    pthread_mutex_unlock(&tls_ctx_cache.lock);
    if (destroy)
        tls_ctx_destroy(c);
}

static void tls_ctx_destroy(dyn_tls_ctx_t* c)
{
    {
        int i;
        pthread_mutex_lock(&tls_sess_cache.lock);
        for (i = 0; i < TLS_SESS_SLOTS; i++)
            if (tls_sess_cache.slot[i].s && tls_sess_cache.slot[i].owner == c) {
                SSL_SESSION_free(tls_sess_cache.slot[i].s);
                tls_sess_cache.slot[i].s = NULL;
                free(tls_sess_cache.slot[i].name);
                tls_sess_cache.slot[i].name = NULL;
                tls_sess_cache.slot[i].owner = NULL;
            }
        pthread_mutex_unlock(&tls_sess_cache.lock);
    }
    if (c->ctx)
        SSL_CTX_free(c->ctx);
    free(c->alpn_wire);
    free(c);
}

static int tls_name_is_ip(const char* s, char* ipbuf, size_t ipbuf_sz)
{
    struct in_addr a4;
    struct in6_addr a6;
    const char* pct;
    if (!s || !*s)
        return 0;
    if (inet_pton(AF_INET, s, &a4) == 1 || inet_pton(AF_INET6, s, &a6) == 1) {
        if (ipbuf && ipbuf_sz) {
            size_t n = strlen(s);
            if (n >= ipbuf_sz)
                return 0;
            memcpy(ipbuf, s, n + 1);
        }
        return 1;
    }
    pct = strchr(s, '%');
    if (pct && pct > s) {
        size_t n = (size_t)(pct - s);
        char tmp[64];
        if (n < sizeof(tmp)) {
            memcpy(tmp, s, n);
            tmp[n] = '\0';
            if (inet_pton(AF_INET6, tmp, &a6) == 1) {
                if (ipbuf && ipbuf_sz) {
                    if (n >= ipbuf_sz)
                        return 0;
                    memcpy(ipbuf, tmp, n + 1);
                }
                return 1;
            }
        }
    }
    return 0;
}

dyn_tls_conn_t* dyn_tls_conn_new(dyn_tls_ctx_t* c, const char* servername,
    char* err, size_t errlen)
{
    char ipbuf[64];
    int is_ip;
    dyn_tls_conn_t* t = (dyn_tls_conn_t*)calloc(1, sizeof(*t));
    if (!t) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }

    t->ssl = SSL_new(c->ctx);
    if (!t->ssl) {
        tls_err(err, errlen, "SSL_new");
        free(t);
        return NULL;
    }

    t->owner = c;
    pthread_mutex_lock(&tls_ctx_cache.lock);
    c->conn_refs++;
    pthread_mutex_unlock(&tls_ctx_cache.lock);
    if (!c->insecure && servername && *servername) {
        SSL_SESSION* s = tls_sess_lookup(c, servername);
        if (s) {
            SSL_set_session(t->ssl, s);
            SSL_SESSION_free(s);
        }
    }

    is_ip = tls_name_is_ip(servername, ipbuf, sizeof(ipbuf));
    if (!c->insecure) {
        if (!servername || !*servername) {
            snprintf(err, errlen,
                "servername is required when verification is on");
            goto fail;
        }
        if (is_ip) {
            X509_VERIFY_PARAM* vp = SSL_get0_param(t->ssl);
            if (!vp || !X509_VERIFY_PARAM_set1_ip_asc(vp, ipbuf)) {
                tls_err(err, errlen, "set1_ip_asc");
                goto fail;
            }
        } else {
            SSL_set_hostflags(t->ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
            X509_VERIFY_PARAM* vp = SSL_get0_param(t->ssl);
            if (!vp || !X509_VERIFY_PARAM_set1_host(vp, servername, 0)) {
                tls_err(err, errlen, "set1_host");
                goto fail;
            }
        }
    }
    if (servername && *servername && !is_ip)
        SSL_set_tlsext_host_name(t->ssl, (void*)(uintptr_t)servername);

    t->sess_name = (servername && *servername) ? strdup(servername) : NULL;
    t->rbio = BIO_new(BIO_s_mem());
    t->wbio = BIO_new(BIO_s_mem());
    if (!t->rbio || !t->wbio) {
        snprintf(err, errlen, "BIO_new");
        if (t->rbio)
            BIO_free(t->rbio);
        if (t->wbio)
            BIO_free(t->wbio);
        goto fail;
    }
    BIO_set_mem_eof_return(t->rbio, -1);
    BIO_set_mem_eof_return(t->wbio, -1);
    SSL_set_bio(t->ssl, t->rbio, t->wbio);
    SSL_set_connect_state(t->ssl);
    return t;
fail:
    SSL_free(t->ssl);
    free(t->sess_name);
    tls_ctx_conn_release(c);
    free(t);
    return NULL;
}

dyn_tls_conn_t* dyn_tls_conn_accept(dyn_tls_ctx_t* c, char* err, size_t errlen)
{
    dyn_tls_conn_t* t = (dyn_tls_conn_t*)calloc(1, sizeof(*t));
    if (!t) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    t->ssl = SSL_new(c->ctx);
    if (!t->ssl) {
        tls_err(err, errlen, "SSL_new");
        free(t);
        return NULL;
    }
    t->rbio = BIO_new(BIO_s_mem());
    t->wbio = BIO_new(BIO_s_mem());
    if (!t->rbio || !t->wbio) {
        snprintf(err, errlen, "BIO_new");
        if (t->rbio)
            BIO_free(t->rbio);
        if (t->wbio)
            BIO_free(t->wbio);
        SSL_free(t->ssl);
        free(t);
        return NULL;
    }
    BIO_set_mem_eof_return(t->rbio, -1);
    BIO_set_mem_eof_return(t->wbio, -1);
    SSL_set_bio(t->ssl, t->rbio, t->wbio);
    SSL_set_accept_state(t->ssl);
    return t;
}

void dyn_tls_conn_free(dyn_tls_conn_t* t)
{
    if (!t)
        return;
    if (t->ssl && t->handshake_done && !t->fatal)
        SSL_shutdown(t->ssl);
    if (t->ssl && t->handshake_done && !t->fatal && t->owner && t->sess_name
        && !t->owner->insecure)
        tls_sess_store(t->owner, t->sess_name, SSL_get1_session(t->ssl));
    SSL_free(t->ssl);
    free(t->sess_name);
    if (t->owner)
        tls_ctx_conn_release(t->owner);
    free(t);
}

const char* dyn_tls_error(const dyn_tls_conn_t* t)
{
    return t->err[0] ? t->err : NULL;
}

#define TLS_CHUNK_MAX (1 << 24)

static int tls_clamp(size_t n)
{
    return n > (size_t)TLS_CHUNK_MAX ? TLS_CHUNK_MAX : (int)n;
}

int dyn_tls_feed(dyn_tls_conn_t* t, const uint8_t* cipher, size_t n)
{
    size_t off = 0;
    if (t->fatal)
        return -1;
    while (off < n) {
        int want = tls_clamp(n - off);
        int w = BIO_write(t->rbio, cipher + off, want);
        if (w <= 0)
            return -1;
        off += (size_t)w;
    }
    return 0;
}

int dyn_tls_pull(dyn_tls_conn_t* t, uint8_t* out, size_t cap)
{
    int r = BIO_read(t->wbio, out, tls_clamp(cap));
    if (r > 0)
        return r;
    return 0;
}

const uint8_t* dyn_tls_wbio_peek(dyn_tls_conn_t* t, size_t* out_len)
{
    char* ptr = NULL;
    long n;
    if (!t || !t->wbio) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    n = BIO_get_mem_data(t->wbio, &ptr);
    if (n <= 0 || !ptr) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    if (out_len)
        *out_len = (size_t)n;
    return (const uint8_t*)ptr;
}

void dyn_tls_wbio_reset(dyn_tls_conn_t* t)
{
    if (t && t->wbio)
        (void)BIO_reset(t->wbio);
}

static int tls_status(dyn_tls_conn_t* t, int rc, const char* what)
{
    int e = SSL_get_error(t->ssl, rc);
    long v;
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE)
        return 0;
    if (e == SSL_ERROR_ZERO_RETURN) {
        t->peer_closed = 1;
        t->fatal = 1;
        snprintf(t->err, sizeof t->err, "peer closed the TLS session");
        return -1;
    }
    v = SSL_get_verify_result(t->ssl);
    if (v != X509_V_OK)
        snprintf(t->err, sizeof t->err, "certificate rejected: %s",
            X509_verify_cert_error_string(v));
    else
        tls_err(t->err, sizeof t->err, what);
    t->fatal = 1;
    return -1;
}

int dyn_tls_handshake(dyn_tls_conn_t* t)
{
    int rc;
    if (t->fatal)
        return -1;
    if (t->handshake_done)
        return 1;
    ERR_clear_error();
    rc = SSL_do_handshake(t->ssl);
    if (rc == 1) {
        t->handshake_done = 1;
        if (t->owner && t->sess_name && !t->owner->insecure)
            tls_sess_store(t->owner, t->sess_name, SSL_get1_session(t->ssl));
        return 1;
    }
    return tls_status(t, rc, "handshake");
}

int dyn_tls_peer_closed(const dyn_tls_conn_t* t)
{
    return t ? t->peer_closed : 0;
}

static int tls_tkt_gen(SSL* s, void* arg)
{
    dyn_tls_conn_t* t = (dyn_tls_conn_t*)SSL_get_app_data(s);
    SSL_SESSION* ss = SSL_get0_session(s);
    (void)arg;
    if (t && t->bind_n && (!ss || !SSL_SESSION_set1_ticket_appdata(ss, t->bind, t->bind_n)))
        return 0;
    return 1;
}

static int tls_bind_eq(const dyn_tls_conn_t* t, SSL_SESSION* ss)
{
    void* p = NULL;
    size_t n = 0;
    return ss && SSL_SESSION_get0_ticket_appdata(ss, &p, &n) && n == t->bind_n && p && !memcmp(p, t->bind, n);
}

static SSL_TICKET_RETURN tls_tkt_dec(SSL* s, SSL_SESSION* ss, const unsigned char* kn, size_t knl, SSL_TICKET_STATUS st, void* arg)
{
    dyn_tls_conn_t* t = (dyn_tls_conn_t*)SSL_get_app_data(s);
    (void)kn;
    (void)knl;
    (void)arg;
    if (st == SSL_TICKET_FATAL_ERR_MALLOC || st == SSL_TICKET_FATAL_ERR_OTHER)
        return SSL_TICKET_RETURN_ABORT;
    if (st != SSL_TICKET_SUCCESS && st != SSL_TICKET_SUCCESS_RENEW)
        return SSL_TICKET_RETURN_IGNORE_RENEW;
    if (t && t->bind_n && !tls_bind_eq(t, ss))
        return SSL_TICKET_RETURN_IGNORE_RENEW;
    return st == SSL_TICKET_SUCCESS ? SSL_TICKET_RETURN_USE : SSL_TICKET_RETURN_USE_RENEW;
}

static int tls_bind_arm(dyn_tls_conn_t* t)
{
    SSL_CTX* x = t && t->ssl ? SSL_get_SSL_CTX(t->ssl) : NULL;
    if (!x || !SSL_CTX_set_session_ticket_cb(x, tls_tkt_gen, tls_tkt_dec, NULL) || !SSL_set_app_data(t->ssl, t))
        return -1;
    return 0;
}

int dyn_tls_bind_new(dyn_tls_conn_t* t)
{
    if (!t || t->handshake_done || RAND_bytes(t->bind, (int)sizeof t->bind) != 1)
        return -1;
    t->bind_n = (uint8_t)sizeof t->bind;
    return tls_bind_arm(t);
}

int dyn_tls_bind_from(dyn_tls_conn_t* t, const dyn_tls_conn_t* from)
{
    if (!t || !from || !from->bind_n || t->handshake_done)
        return -1;
    memcpy(t->bind, from->bind, from->bind_n);
    t->bind_n = from->bind_n;
    return tls_bind_arm(t);
}

int dyn_tls_resume_from(dyn_tls_conn_t* t, const dyn_tls_conn_t* from)
{
    SSL_SESSION* s;
    int rc;
    if (!t || !from || !from->ssl || !from->handshake_done || t->handshake_done)
        return -1;
    s = SSL_get1_session(from->ssl);
    if (!s)
        return -1;
    rc = SSL_SESSION_is_resumable(s) && SSL_set_session(t->ssl, s) ? 0 : -1;
    SSL_SESSION_free(s);
    return rc;
}

int dyn_tls_bound(const dyn_tls_conn_t* t)
{
    return t && t->ssl && t->handshake_done && t->bind_n && SSL_session_reused(t->ssl) == 1 && tls_bind_eq(t, SSL_get0_session(t->ssl));
}

int dyn_tls_shutdown(dyn_tls_conn_t* t)
{
    if (!t || !t->ssl || !t->handshake_done || t->fatal)
        return -1;
    ERR_clear_error();
    return SSL_shutdown(t->ssl) < 0 ? -1 : 0;
}

int dyn_tls_pending(const dyn_tls_conn_t* t)
{
    return t->handshake_done && !t->fatal && (SSL_has_pending(t->ssl) || BIO_ctrl_pending(t->rbio) > 0);
}

int dyn_tls_read(dyn_tls_conn_t* t, uint8_t* out, size_t cap)
{
    int rc;
    if (t->fatal)
        return -1;
    if (!t->handshake_done)
        return 0;
    ERR_clear_error();
    rc = SSL_read(t->ssl, out, tls_clamp(cap));
    if (rc > 0)
        return rc;
    return tls_status(t, rc, "read");
}

int dyn_tls_write(dyn_tls_conn_t* t, const uint8_t* in, size_t n)
{
    int rc;
    if (t->fatal)
        return -1;
    if (!t->handshake_done) {
        snprintf(t->err, sizeof t->err,
            "write before the TLS handshake completed");
        return -1;
    }
    if (n == 0)
        return 0;
    ERR_clear_error();
    rc = SSL_write(t->ssl, in, tls_clamp(n));
    if (rc > 0)
        return rc;
    return tls_status(t, rc, "write");
}

int dyn_tls_handshake_done(const dyn_tls_conn_t* t) { return t->handshake_done; }

const char* dyn_tls_alpn_selected(const dyn_tls_conn_t* t, char* dst,
    size_t cap)
{
    const unsigned char* p = NULL;
    unsigned len = 0;
    if (!dst || cap == 0)
        return NULL;
    SSL_get0_alpn_selected(t->ssl, &p, &len);
    if (!p || len == 0 || len >= cap)
        return NULL;
    memcpy(dst, p, len);
    dst[len] = 0;
    return dst;
}

const char* dyn_tls_version_negotiated(const dyn_tls_conn_t* t)
{
    return SSL_get_version(t->ssl);
}


static int tls_ep_hash_x509(X509* x, uint8_t* out, size_t cap)
{
    int mdnid = NID_undef;
    const EVP_MD* md;
    unsigned int n = 0;
    if (!x)
        return -1;
    if (!X509_get_signature_info(x, &mdnid, NULL, NULL, NULL))
        return -2;
    if (mdnid == NID_md5 || mdnid == NID_sha1)
        mdnid = NID_sha256;
    if (mdnid == NID_undef || (md = EVP_get_digestbynid(mdnid)) == NULL)
        return -2;
    if ((size_t)EVP_MD_get_size(md) > cap || !X509_digest(x, md, out, &n))
        return -1;
    return (int)n;
}

int dyn_tls_end_point_hash(const dyn_tls_conn_t* t, uint8_t* out, size_t cap)
{
    if (!t || !t->ssl)
        return -1;
    return tls_ep_hash_x509(SSL_get0_peer_certificate(t->ssl), out, cap);
}

int dyn_tls_der_end_point_hash(const uint8_t* der, size_t n, uint8_t* out, size_t cap)
{
    const unsigned char* p = der;
    X509* x;
    int rc;
    if (!der || n == 0 || n > (size_t)INT32_MAX)
        return -1;
    x = d2i_X509(NULL, &p, (long)n);
    if (!x)
        return -1;
    rc = (size_t)(p - der) == n ? tls_ep_hash_x509(x, out, cap) : -1;
    X509_free(x);
    return rc;
}
#endif
