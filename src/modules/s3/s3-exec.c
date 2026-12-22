#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

static const char S3_EMPTY_SHA[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

s3_client_t* s3_client_ref(s3_client_t* cl)
{
    atomic_fetch_add_explicit(&cl->refs, 1, memory_order_relaxed);
    return cl;
}

void s3_client_drop_idle(s3_client_t* cl)
{
    int i;
    pthread_mutex_lock(&cl->mu);
    for (i = 0; i < S3_IDLE_SLOTS; i++)
        if (cl->idle[i].key[0]) {
            hc_conn_close(&cl->idle[i].conn);
            cl->idle[i].key[0] = 0;
        }
    pthread_mutex_unlock(&cl->mu);
}

void s3_client_unref(s3_client_t* cl)
{
    if (!cl || atomic_fetch_sub_explicit(&cl->refs, 1, memory_order_acq_rel) > 1)
        return;
    s3_client_drop_idle(cl);
    s3_creds_free(&cl->fixed);
    s3_creds_free(&cl->cached);
    free(cl->region);
    free(cl->host);
    free(cl->profile);
    free(cl->cred_file);
    free(cl->config_file);
    free(cl->web_token_file);
    free(cl->role_arn);
    free(cl->session_name);
    free(cl->imds_url);
    free(cl->sts_url);
#ifdef CONFIG_TLS
    dyn_tls_ctx_free(cl->tls);
    free(cl->ca);
#endif
    pthread_mutex_destroy(&cl->mu);
    free(cl);
}

#ifdef CONFIG_TLS
dyn_tls_ctx_t* s3_tls_ctx(s3_client_t* cl)
{
    dyn_tls_ctx_t* t;
    pthread_mutex_lock(&cl->mu);
    if (!cl->tls && !cl->tls_failed) {
        char why[192];
        why[0] = 0;
        cl->tls = hc_tls_client_ctx(cl->ca, why, sizeof why);
        cl->tls_failed = cl->tls == NULL;
    }
    t = cl->tls;
    pthread_mutex_unlock(&cl->mu);
    return t;
}
#endif

void s3_op_init(s3_op_t* op, s3_client_t* cl, const char* method)
{
    memset(op, 0, sizeof *op);
    op->cl = s3_client_ref(cl);
    op->method = method;
    op->body.fd = -1;
    op->max_resp = S3_XML_MAX;
    dyn_sb_init(&op->query);
    dyn_sb_init(&op->headers);
    dyn_sb_init(&op->resp);
}

void s3_op_reset(s3_op_t* op)
{
    if (op->pstate && op->prc == S3K_XML_OK)
        s3k_doc_free(&op->pdoc);
    op->pstate = 0;
    if (op->st)
        hc_stream_dispose(op->st);
    op->st = NULL;
    hc_head_free(&op->hd);
    memset(&op->hd.h, 0, sizeof op->hd.h);
    op->resp.n = 0;
    op->code = 0;
    op->status = 0;
    op->why[0] = 0;
    op->err_code[0] = 0;
}

void s3_op_free(s3_op_t* op)
{
    s3_op_reset(op);
    free(op->bucket);
    free(op->key);
    free(op->body.own);
    if (op->body.fd >= 0)
        close(op->body.fd);
    free(op->scratch);
    dyn_sb_free(&op->query);
    dyn_sb_free(&op->headers);
    dyn_sb_free(&op->resp);
    s3_client_unref(op->cl);
}

int s3_op_ok(const s3_op_t* op)
{
    return op->code == 0 && op->status >= 200 && op->status < 300 && !op->err_code[0];
}

void s3_op_preparse(s3_op_t* op)
{
    if (op->pstate)
        return;
    op->prc = op->resp.n ? s3k_xml_parse(&op->pdoc, op->resp.p, op->resp.n, S3_XML_NODES) : S3K_XML_BAD;
    op->pstate = 1;
}

static int s3_dns_bucket(const char* b)
{
    size_t i, n = strlen(b);
    if (n < 3 || n > 63 || b[0] == '-' || b[0] == '.' || b[n - 1] == '-' || b[n - 1] == '.')
        return 0;
    for (i = 0; i < n; i++)
        if (!((b[i] >= 'a' && b[i] <= 'z') || (b[i] >= '0' && b[i] <= '9') || b[i] == '-' || b[i] == '.'))
            return 0;
    return 1;
}

int s3_target(const s3_client_t* cl, const char* bucket, const char* key, size_t key_len, dyn_sb_t* host, dyn_sb_t* path)
{
    int virt = bucket && !cl->path_style && s3_dns_bucket(bucket) && !(cl->https && strchr(bucket, '.'));
    char num[8];
    if (virt) {
        dyn_sb_puts(host, bucket);
        dyn_sb_putc(host, '.');
    }
    dyn_sb_puts(host, cl->host);
    if (!cl->default_port) {
        snprintf(num, sizeof num, ":%u", (unsigned)cl->port);
        dyn_sb_puts(host, num);
    }
    if (bucket && !virt) {
        dyn_sb_putc(path, '/');
        s3k_uri_encode(path, bucket, strlen(bucket), 0);
    }
    if (key) {
        dyn_sb_putc(path, '/');
        s3k_uri_encode(path, key, key_len, 1);
    } else if (!path->n) {
        dyn_sb_putc(path, '/');
    }
    dyn_sb_putc(host, 0);
    dyn_sb_putc(path, 0);
    return host->oom || path->oom ? -1 : 0;
}

static int s3_conn_take(s3_client_t* cl, const char* key, hc_conn_t* out)
{
    uint64_t now = dyn_timer_now_ms();
    int i, got = 0;
    pthread_mutex_lock(&cl->mu);
    for (i = 0; i < S3_IDLE_SLOTS; i++) {
        s3_idle_t* s = &cl->idle[i];
        if (!s->key[0])
            continue;
        if (now - s->since > S3_IDLE_MS) {
            hc_conn_close(&s->conn);
            s->key[0] = 0;
        } else if (!got && !strcmp(s->key, key)) {
            *out = s->conn;
            s->key[0] = 0;
            got = 1;
        }
    }
    pthread_mutex_unlock(&cl->mu);
    return got;
}

void s3_conn_release(s3_client_t* cl, const char* key, hc_stream_t* st, const hc_head_t* hd, int bodyless)
{
    hc_conn_t c;
    int i, at = 0;
    if (key[0] && hd->h.minor >= 1 && !hd->h.conn_close && !atomic_load(&cl->closed)
        && hc_stream_take_conn(st, bodyless, &c)) {
        pthread_mutex_lock(&cl->mu);
        for (i = 0; i < S3_IDLE_SLOTS; i++) {
            if (!cl->idle[i].key[0]) {
                at = i;
                break;
            }
            if (cl->idle[i].since < cl->idle[at].since)
                at = i;
        }
        if (cl->idle[at].key[0])
            hc_conn_close(&cl->idle[at].conn);
        cl->idle[at].conn = c;
        cl->idle[at].since = dyn_timer_now_ms();
        snprintf(cl->idle[at].key, sizeof cl->idle[at].key, "%s", key);
        pthread_mutex_unlock(&cl->mu);
    }
    hc_stream_dispose(st);
}

static int s3_hash_body(s3_op_t* op, int unsigned_payload)
{
    s3k_sum_t sum;
    dyn_hash_ctx_t sha, md5;
    uint64_t done = 0;
    uint8_t d[32];
    int want_sha = !unsigned_payload, from_file = op->body.kind == S3_BODY_FILE;
    if (op->hashed)
        return 0;
    if (!op->sum_algo && !op->want_md5 && !want_sha) {
        op->hashed = 1;
        return 0;
    }
    if (from_file && !op->scratch) {
        op->scratch = (uint8_t*)malloc(S3_CHUNK);
        if (!op->scratch)
            return S3_E_OOM;
    }
    if (op->sum_algo)
        s3k_sum_init(&sum, op->sum_algo);
    if (want_sha)
        dyn_hash_init(&sha, dyn_hash_algo_by_id(DYN_HASH_SHA256));
    if (op->want_md5)
        dyn_hash_init(&md5, dyn_hash_algo_by_id(DYN_HASH_MD5));
    while (done < op->body.len) {
        const uint8_t* p;
        size_t n;
        if (from_file) {
            size_t want = op->body.len - done < S3_CHUNK ? (size_t)(op->body.len - done) : S3_CHUNK;
            ssize_t r = pread(op->body.fd, op->scratch, want, (off_t)(op->body.off + done));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0) {
                snprintf(op->why, sizeof op->why, "reading the file failed or it shrank");
                return S3_E_INPUT;
            }
            p = op->scratch;
            n = (size_t)r;
        } else {
            p = op->body.data + done;
            n = (size_t)(op->body.len - done);
        }
        if (op->sum_algo)
            s3k_sum_update(&sum, p, n);
        if (want_sha)
            dyn_hash_update(&sha, p, n);
        if (op->want_md5)
            dyn_hash_update(&md5, p, n);
        done += n;
    }
    if (op->sum_algo)
        s3k_sum_b64(&sum, op->sum_b64);
    if (want_sha) {
        dyn_hash_final(&sha, d);
        dyn_codec_hex_encode(d, 32, op->sha_hex);
        op->sha_hex[S3K_HEX_LEN] = 0;
    }
    if (op->want_md5) {
        dyn_hash_final(&md5, d);
        op->md5_b64[dyn_codec_base64_encode(d, 16, op->md5_b64)] = 0;
    }
    op->hashed = 1;
    return 0;
}

typedef struct {
    s3_op_t* op;
    int chunked;
    int is_signed;
    int input_failed;
} s3_writer_t;

static long s3_fill(s3_body_t* b, uint8_t* dst, size_t cap)
{
    size_t have = 0;
    while (have < cap) {
        long got = b->pull(b->pull_ud, dst + have, cap - have);
        if (got < 0)
            return -1;
        if (got == 0)
            break;
        have += (size_t)got;
        b->pulled += (uint64_t)got;
    }
    return (long)have;
}

#define S3_HEAD_ROOM 100

static int s3_write_pull(void* ud, hc_conn_t* c, char* why, size_t whyn)
{
    s3_writer_t* w = (s3_writer_t*)ud;
    s3_op_t* op = w->op;
    uint8_t* data = op->scratch + S3_HEAD_ROOM;
    uint64_t total = 0;
    char head[S3_HEAD_ROOM], sig[S3K_HEX_LEN + 1];
    s3k_chain_t chain = op->chain;
    s3k_sum_t sum;
    if (op->sum_algo)
        s3k_sum_init(&sum, op->sum_algo);
    for (;;) {
        long n = s3_fill(&op->body, data, S3_CHUNK);
        if (n < 0) {
            w->input_failed = 1;
            snprintf(why, whyn, "reading the body stream failed");
            return -1;
        }
        if (n == 0)
            break;
        total += (uint64_t)n;
        if (total > op->body.len)
            break;
        if (op->sum_algo)
            s3k_sum_update(&sum, data, (size_t)n);
        if (w->chunked) {
            size_t hn;
            if (w->is_signed)
                s3k_chunk_sign(&chain, data, (size_t)n, sig);
            hn = s3k_chunk_head(head, (uint64_t)n, w->is_signed ? sig : NULL);
            memcpy(data - hn, head, hn);
            memcpy(data + n, "\r\n", 2);
            if (hc_send(c, data - hn, hn + (size_t)n + 2) < 0)
                return -1;
        } else if (hc_send(c, data, (size_t)n) < 0) {
            return -1;
        }
        if ((size_t)n < S3_CHUNK)
            break;
    }
    if (total == op->body.len) {
        long extra = op->body.pull(op->body.pull_ud, data, 1);
        if (extra != 0) {
            w->input_failed = 1;
            snprintf(why, whyn, extra < 0 ? "reading the body stream failed" : "the body is longer than contentLength");
            return -1;
        }
    } else {
        w->input_failed = 1;
        snprintf(why, whyn, total < op->body.len ? "the body ended before contentLength" : "the body is longer than contentLength");
        return -1;
    }
    if (w->chunked) {
        dyn_sb_t tail;
        int rc;
        dyn_sb_init(&tail);
        if (w->is_signed)
            s3k_chunk_sign(&chain, data, 0, sig);
        dyn_sb_put(&tail, head, s3k_chunk_head(head, 0, w->is_signed ? sig : NULL));
        if (op->sum_algo) {
            char b64[S3K_SUM_B64_MAX], canon[128];
            int cn;
            s3k_sum_b64(&sum, b64);
            memcpy(op->sum_b64, b64, sizeof b64);
            cn = snprintf(canon, sizeof canon, "%s:%s\n", s3k_sum_header(op->sum_algo), b64);
            dyn_sb_put(&tail, canon, (size_t)cn - 1);
            dyn_sb_put(&tail, "\r\n", 2);
            if (w->is_signed) {
                s3k_trailer_sign(&chain, canon, (size_t)cn, sig);
                dyn_sb_puts(&tail, "x-amz-trailer-signature:");
                dyn_sb_puts(&tail, sig);
                dyn_sb_put(&tail, "\r\n", 2);
            }
        }
        dyn_sb_put(&tail, "\r\n", 2);
        rc = tail.oom || hc_send(c, tail.p, tail.n) < 0 ? -1 : 0;
        dyn_sb_free(&tail);
        return rc;
    }
    return 0;
}

static int s3_write_file(void* ud, hc_conn_t* c, char* why, size_t whyn)
{
    s3_writer_t* w = (s3_writer_t*)ud;
    s3_op_t* op = w->op;
    if (hc_send_file(c, op->body.fd, op->body.off, op->body.len, op->scratch, S3_CHUNK) != 0) {
        snprintf(why, whyn, "sending the file failed");
        return -1;
    }
    return 0;
}

static int s3_line(dyn_sb_t* h, const char* name, const char* value)
{
    dyn_sb_puts(h, name);
    dyn_sb_put(h, ": ", 2);
    dyn_sb_puts(h, value);
    dyn_sb_put(h, "\r\n", 2);
    return h->oom;
}

static int s3_prepare(s3_op_t* op, const s3_creds_t* cr, const char* host, const char* path,
    s3_writer_t* w, dyn_sb_t* wire, uint64_t* content_length)
{
    s3_client_t* cl = op->cl;
    int unsigned_payload = cl->unsigned_payload && op->body.kind != S3_BODY_NONE;
    int pull = op->body.kind == S3_BODY_PULL;
    char date[17], num[32];
    const char* sha = S3_EMPTY_SHA;
    int rc;
    w->op = op;
    w->is_signed = pull && !unsigned_payload && cr->ak;
    w->chunked = pull && (w->is_signed || op->sum_algo);
    *content_length = op->body.len;
    if (!pull && op->body.kind != S3_BODY_NONE) {
        rc = s3_hash_body(op, unsigned_payload || !cr->ak);
        if (rc)
            return rc;
    }
    if (pull) {
        if (w->chunked)
            sha = !w->is_signed ? "STREAMING-UNSIGNED-PAYLOAD-TRAILER"
                : op->sum_algo  ? "STREAMING-AWS4-HMAC-SHA256-PAYLOAD-TRAILER"
                                : "STREAMING-AWS4-HMAC-SHA256-PAYLOAD";
        else
            sha = "UNSIGNED-PAYLOAD";
    } else if (unsigned_payload) {
        sha = "UNSIGNED-PAYLOAD";
    } else if (op->body.kind != S3_BODY_NONE && cr->ak) {
        sha = op->sha_hex;
    }
    s3k_amz_date((int64_t)time(NULL) + cl->skew_s, date);
    s3_line(wire, "x-amz-content-sha256", sha);
    s3_line(wire, "x-amz-date", date);
    if (cr->token)
        s3_line(wire, "x-amz-security-token", cr->token);
    if (!pull && op->sum_algo)
        s3_line(wire, s3k_sum_header(op->sum_algo), op->sum_b64);
    if (op->want_md5)
        s3_line(wire, "content-md5", op->md5_b64);
    if (w->chunked) {
        s3_line(wire, "content-encoding", "aws-chunked");
        snprintf(num, sizeof num, "%llu", (unsigned long long)op->body.len);
        s3_line(wire, "x-amz-decoded-content-length", num);
        if (op->sum_algo)
            s3_line(wire, "x-amz-trailer", s3k_sum_header(op->sum_algo));
        *content_length = s3k_chunked_length(op->body.len, S3_CHUNK, w->is_signed,
            op->sum_algo ? strlen(s3k_sum_header(op->sum_algo)) : 0,
            s3k_sum_b64_len(op->sum_algo));
    }
    dyn_sb_put(wire, op->headers.p, op->headers.n);
    if (cr->ak) {
        s3k_cred_t c = { cr->ak, cr->sk, cl->region, "s3" };
        s3k_req_t r = { op->method, path, op->query.n ? op->query.p : "", host, wire->p, wire->n, sha };
        dyn_sb_t auth;
        dyn_sb_init(&auth);
        if (s3k_sign(&c, &r, date, &auth, &op->chain) < 0) {
            dyn_sb_free(&auth);
            snprintf(op->why, sizeof op->why, "signing failed (too many headers or query parameters)");
            return S3_E_INPUT;
        }
        dyn_sb_putc(&auth, 0);
        if (!auth.oom)
            s3_line(wire, "Authorization", auth.p);
        rc = auth.oom;
        dyn_sb_free(&auth);
        if (rc)
            return S3_E_OOM;
    }
    dyn_sb_putc(wire, 0);
    return wire->oom ? S3_E_OOM : 0;
}

static int s3_error_code(const char* xml, size_t n, char* out, size_t cap)
{
    s3k_doc_t d;
    size_t len;
    const char* t;
    int is_error;
    out[0] = 0;
    if (!n || s3k_xml_parse(&d, xml, n, 4096) != S3K_XML_OK)
        return 0;
    is_error = s3k_name_is(&d, 0, "Error");
    if (is_error) {
        t = s3k_child_text(&d, 0, "Code", &len);
        snprintf(out, cap, "%.*s", (int)(len < cap ? len : cap - 1), len ? t : "Error");
        if (!len)
            snprintf(out, cap, "Error");
    }
    s3k_doc_free(&d);
    return is_error;
}

static int s3_root_is_error(const char* p, size_t n)
{
    size_t i = 0, k;
    for (k = 0; k < 4 && i < n; k++) {
        while (i < n && p[i] != '<')
            i++;
        if (i + 1 >= n)
            return 0;
        if (p[i + 1] == '?' || p[i + 1] == '!') {
            i++;
            continue;
        }
        return n - i > 6 && !memcmp(p + i, "<Error", 6) && (p[i + 6] == '>' || p[i + 6] == ' ' || p[i + 6] == '/');
    }
    return 0;
}

static const char* s3_status_code(int status)
{
    switch (status) {
    case 301:
        return "PermanentRedirect";
    case 304:
        return "NotModified";
    case 307:
        return "TemporaryRedirect";
    case 400:
        return "BadRequest";
    case 403:
        return "AccessDenied";
    case 404:
        return "NotFound";
    case 405:
        return "MethodNotAllowed";
    case 409:
        return "Conflict";
    case 412:
        return "PreconditionFailed";
    case 416:
        return "InvalidRange";
    case 501:
        return "NotImplemented";
    case 503:
        return "SlowDown";
    default:
        return status >= 500 ? "InternalError" : "UnknownError";
    }
}

static int s3_retryable(const s3_op_t* op)
{
    static const char* const codes[] = { "RequestTimeout", "SlowDown", "InternalError", "ConditionalRequestConflict",
        "OperationAborted", "RequestTimeTooSkewed", "ServiceUnavailable", "Throttling", "ThrottlingException" };
    size_t i;
    if (op->code)
        return op->code == HC_CALL_E_CONNECT || op->code == HC_CALL_E_SEND || op->code == HC_CALL_E_RECV
            || op->code == HC_CALL_E_RESOLVE;
    if (op->status == 408 || op->status == 429 || op->status == 500 || op->status == 502 || op->status == 503
        || op->status == 504)
        return 1;
    for (i = 0; i < countof(codes); i++)
        if (!strcmp(op->err_code, codes[i]))
            return 1;
    return 0;
}

static void s3_clock_skew(s3_op_t* op)
{
    size_t n = 0;
    const char* d = hc_head_get(&op->hd, "date", &n);
    int64_t server = d ? httpk_http_date(d, n) : -1;
    if (server > 0)
        op->cl->skew_s = server - (int64_t)time(NULL);
}

static int s3_date_skewed(const s3_op_t* op)
{
    size_t n = 0;
    const char* d = hc_head_get(&op->hd, "date", &n);
    int64_t server = d ? httpk_http_date(d, n) : -1, local = (int64_t)time(NULL) + op->cl->skew_s;
    return server > 0 && (server > local ? server - local : local - server) > 300;
}

static void s3_attempt(s3_op_t* op, const s3_creds_t* cr, const char* host, const char* path)
{
    s3_client_t* cl = op->cl;
    int tries;
    for (tries = 0; tries < 2; tries++) {
        hc_call_req_t rq;
        hc_conn_t reuse;
        s3_writer_t w;
        dyn_sb_t wire, url;
        uint64_t clen = 0;
        int rc, pooled = 0, bodyless;
        memset(&w, 0, sizeof w);
        dyn_sb_init(&wire);
        dyn_sb_init(&url);
        s3_op_reset(op);
        rc = s3_prepare(op, cr, host, path, &w, &wire, &clen);
        if (rc) {
            op->code = rc;
            goto done;
        }
        dyn_sb_puts(&url, cl->https ? "https://" : "http://");
        dyn_sb_puts(&url, host);
        dyn_sb_puts(&url, path);
        if (op->query.n) {
            dyn_sb_putc(&url, '?');
            dyn_sb_puts(&url, op->query.p);
        }
        dyn_sb_putc(&url, 0);
        if (url.oom) {
            op->code = S3_E_OOM;
            goto done;
        }
        snprintf(op->conn_key, sizeof op->conn_key, "%.8s%s", cl->https ? "s" : "p", host);
        memset(&rq, 0, sizeof rq);
        rq.method = op->method;
        rq.url = url.p;
        rq.headers = wire.p;
        rq.timeout_ms = cl->timeout_ms;
        rq.max_body = op->stream_out ? 0 : op->max_resp;
        rq.keep_alive = 1;
#ifdef CONFIG_TLS
        rq.tls = cl->https ? s3_tls_ctx(cl) : NULL;
#endif
        if (op->body.kind == S3_BODY_PULL) {
            rq.write_body = s3_write_pull;
            rq.body_ud = &w;
            rq.body_len = (size_t)clen;
        } else if (op->body.kind == S3_BODY_FILE) {
            rq.write_body = s3_write_file;
            rq.body_ud = &w;
            rq.body_len = (size_t)clen;
        } else if (op->body.kind == S3_BODY_BYTES) {
            rq.body = op->body.data ? op->body.data : (const uint8_t*)"";
            rq.body_len = (size_t)op->body.len;
        } else if (!strcmp(op->method, "PUT") || !strcmp(op->method, "POST")) {
            rq.body = (const uint8_t*)"";
        }
        if (op->body.kind != S3_BODY_PULL && s3_conn_take(cl, op->conn_key, &reuse)) {
            pooled = 1;
            rq.reuse = &reuse;
        }
        op->attempts++;
        rc = hc_call_open(&rq, &op->hd, &op->st, op->why, sizeof op->why);
        if (rc < 0) {
            op->code = w.input_failed ? S3_E_INPUT : rc;
            if (pooled && (rc == HC_CALL_E_SEND || rc == HC_CALL_E_RECV)) {
                op->attempts--;
                dyn_sb_free(&wire);
                dyn_sb_free(&url);
                continue;
            }
            goto done;
        }
        op->status = op->hd.h.status;
        bodyless = httpk_bodyless(op->status, op->method);
        if (op->status >= 200 && op->status < 300 && op->stream_out && !bodyless)
            goto done;
        if (!bodyless && !op->resp.cap && op->st->clen != UINT64_MAX && op->st->clen > 0 && op->st->clen <= op->max_resp) {
            op->resp.p = (char*)malloc((size_t)op->st->clen + 1);
            if (op->resp.p)
                op->resp.cap = (size_t)op->st->clen + 1;
        }
        if (!bodyless && hc_call_read_all(op->st, &op->resp, op->why, sizeof op->why) < 0) {
            op->code = op->resp.oom ? S3_E_OOM : strstr(op->why, "exceeds") ? S3_E_TOO_BIG
                                                                            : HC_CALL_E_RECV;
            goto done;
        }
        if (op->status < 200 || op->status >= 300) {
            if (!s3_error_code(op->resp.p, op->resp.n, op->err_code, sizeof op->err_code))
                snprintf(op->err_code, sizeof op->err_code, "%s",
                    bodyless && op->status == 403 && s3_date_skewed(op) ? "RequestTimeTooSkewed" : s3_status_code(op->status));
        } else if (op->embedded_error && s3_root_is_error(op->resp.p, op->resp.n)) {
            if (!s3_error_code(op->resp.p, op->resp.n, op->err_code, sizeof op->err_code))
                snprintf(op->err_code, sizeof op->err_code, "InternalError");
        }
        s3_conn_release(cl, op->conn_key, op->st, &op->hd, bodyless);
        op->st = NULL;
    done:
        dyn_sb_free(&wire);
        dyn_sb_free(&url);
        break;
    }
}

static void s3_sleep_ms(s3_client_t* cl, double ms)
{
    while (ms > 0 && !atomic_load(&cl->closed)) {
        double step = ms < 50 ? ms : 50;
        struct timespec ts = { 0, (long)(step * 1e6) };
        nanosleep(&ts, NULL);
        ms -= step;
    }
}

void s3_exec(s3_op_t* op)
{
    s3_client_t* cl = op->cl;
    dyn_sb_t host, path;
    uint64_t rng = (uint64_t)(uintptr_t)op ^ dyn_timer_now_ms() ^ 0x9E3779B97F4A7C15ull;
    int attempt, refreshed = 0;
    dyn_sb_init(&host);
    dyn_sb_init(&path);
    if (op->body.kind == S3_BODY_PULL && !op->scratch) {
        op->scratch = (uint8_t*)malloc(S3_HEAD_ROOM + S3_CHUNK + 2);
        if (!op->scratch) {
            op->code = S3_E_OOM;
            goto out;
        }
    }
    if (s3_target(cl, op->bucket, op->key, op->key_len, &host, &path) < 0) {
        op->code = S3_E_OOM;
        goto out;
    }
    for (attempt = 0;; attempt++) {
        s3_creds_t cr;
        double delay = -1;
        if (s3_creds_get(cl, &cr, op->why, sizeof op->why) < 0) {
            op->code = S3_E_CREDS;
            break;
        }
        s3_attempt(op, &cr, host.p, path.p);
        s3_creds_free(&cr);
        if (s3_op_ok(op))
            break;
        if (!strcmp(op->err_code, "ExpiredToken") && !refreshed && cl->creds_mode != S3_CREDS_STATIC) {
            pthread_mutex_lock(&cl->mu);
            cl->cached.expiry = 1;
            pthread_mutex_unlock(&cl->mu);
            refreshed = 1;
        } else if (!s3_retryable(op)) {
            break;
        }
        if (!strcmp(op->err_code, "RequestTimeTooSkewed"))
            s3_clock_skew(op);
        if (attempt + 1 >= cl->max_attempts || (op->body.kind == S3_BODY_PULL && op->body.pulled)
            || atomic_load(&cl->closed))
            break;
        if (!op->code) {
            size_t al = 0;
            const char* a = hc_head_get(&op->hd, "retry-after", &al);
            delay = httpk_retry_after_ms(a, a ? al : 0, NULL, 0, (int64_t)time(NULL));
        }
        if (!(delay >= 0 && delay <= S3_BACKOFF_CAP_MS))
            delay = httpk_backoff_ms(S3_BACKOFF_BASE_MS, S3_BACKOFF_CAP_MS, attempt, &rng);
        s3_sleep_ms(cl, delay);
    }
out:
    dyn_sb_free(&host);
    dyn_sb_free(&path);
}
#endif
