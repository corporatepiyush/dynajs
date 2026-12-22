#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

#define S3_CRED_FILE_MAX (256 * 1024)
#define S3_IMDS_TIMEOUT_MS 1000

void s3_creds_free(s3_creds_t* c)
{
    if (c->sk)
        memset(c->sk, 0, strlen(c->sk));
    free(c->ak);
    free(c->sk);
    free(c->token);
    memset(c, 0, sizeof *c);
}

int s3_creds_copy(s3_creds_t* dst, const s3_creds_t* src)
{
    char *ak = NULL, *sk = NULL, *tk = NULL;
    memset(dst, 0, sizeof *dst);
    if (src->ak && !(ak = strdup(src->ak)))
        goto fail;
    if (src->sk && !(sk = strdup(src->sk)))
        goto fail;
    if (src->token && !(tk = strdup(src->token)))
        goto fail;
    dst->ak = ak;
    dst->sk = sk;
    dst->token = tk;
    dst->expiry = src->expiry;
    return 0;
fail:
    if (sk)
        memset(sk, 0, strlen(sk));
    free(ak);
    free(sk);
    free(tk);
    return -1;
}

static int s3_read_file(const char* path, dyn_sb_t* out)
{
    char buf[4096];
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 || out->n + (size_t)(r > 0 ? r : 0) > S3_CRED_FILE_MAX) {
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        dyn_sb_put(out, buf, (size_t)r);
    }
    close(fd);
    return out->oom ? -1 : 0;
}

static int s3_header_clean(const char* s)
{
    return !s || httpk_value_ok(s, strlen(s));
}

static int s3_take(s3_creds_t* c, const char* ak, size_t akn, const char* sk, size_t skn, const char* tk, size_t tkn)
{
    s3_creds_free(c);
    if (!akn || !skn || memchr(ak, 0, akn) || memchr(sk, 0, skn) || (tkn && memchr(tk, 0, tkn)))
        return -1;
    c->ak = strndup(ak, akn);
    c->sk = strndup(sk, skn);
    c->token = tkn ? strndup(tk, tkn) : NULL;
    if (!c->ak || !c->sk || (tkn && !c->token) || !s3_header_clean(c->ak) || !s3_header_clean(c->token)) {
        s3_creds_free(c);
        return -1;
    }
    return 0;
}

static int s3_http(s3_client_t* cl, const char* method, const char* url, const char* headers,
    const char* body, int64_t timeout_ms, dyn_sb_t* resp, int* status, char* why, size_t whyn)
{
    hc_call_req_t rq;
    hc_head_t hd;
    hc_stream_t* st = NULL;
    int rc;
    memset(&rq, 0, sizeof rq);
    rq.method = method;
    rq.url = url;
    rq.headers = headers;
    rq.body = (const uint8_t*)body;
    rq.body_len = body ? strlen(body) : 0;
    rq.timeout_ms = timeout_ms;
    rq.max_body = S3_CRED_FILE_MAX;
#ifdef CONFIG_TLS
    rq.tls = !strncmp(url, "https:", 6) ? s3_tls_ctx(cl) : NULL;
#endif
    rc = hc_call_open(&rq, &hd, &st, why, whyn);
    if (rc < 0)
        return -1;
    *status = hd.h.status;
    resp->n = 0;
    rc = hc_call_read_all(st, resp, why, whyn);
    hc_stream_dispose(st);
    hc_head_free(&hd);
    return rc < 0 ? -1 : 0;
}

static int s3_from_profile(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn)
{
    const char* paths[2] = { cl->cred_file, cl->config_file };
    int f;
    for (f = 0; f < 2; f++) {
        dyn_sb_t ini;
        const char *ak, *sk, *tk = NULL;
        size_t akn, skn, tkn = 0;
        int ok = 0;
        dyn_sb_init(&ini);
        if (paths[f] && s3_read_file(paths[f], &ini) == 0
            && s3k_ini_get(ini.p, ini.n, cl->profile, f, "aws_access_key_id", &ak, &akn)
            && s3k_ini_get(ini.p, ini.n, cl->profile, f, "aws_secret_access_key", &sk, &skn)) {
            if (!s3k_ini_get(ini.p, ini.n, cl->profile, f, "aws_session_token", &tk, &tkn))
                tkn = 0;
            ok = s3_take(out, ak, akn, sk, skn, tk, tkn) == 0;
        }
        dyn_sb_free(&ini);
        if (ok)
            return 0;
    }
    snprintf(why, whyn, "no usable keys for profile \"%.60s\"", cl->profile);
    return -1;
}

static int s3_profile_web(s3_client_t* cl, dyn_sb_t* token_file, dyn_sb_t* role)
{
    dyn_sb_t ini;
    const char *v, *r;
    size_t vn, rn;
    int ok = 0;
    dyn_sb_init(&ini);
    if (cl->config_file && s3_read_file(cl->config_file, &ini) == 0
        && s3k_ini_get(ini.p, ini.n, cl->profile, 1, "web_identity_token_file", &v, &vn)
        && s3k_ini_get(ini.p, ini.n, cl->profile, 1, "role_arn", &r, &rn)) {
        dyn_sb_put(token_file, v, vn);
        dyn_sb_put(role, r, rn);
        ok = vn && rn;
    }
    dyn_sb_free(&ini);
    dyn_sb_putc(token_file, 0);
    dyn_sb_putc(role, 0);
    return ok && !token_file->oom && !role->oom;
}

static int s3_sts_field(const s3k_doc_t* d, int32_t at, const char* name, const char** p, size_t* n)
{
    *p = s3k_child_text(d, at, name, n);
    return *n != 0;
}

static int s3_from_web(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn)
{
    dyn_sb_t tf, role, token, body, resp;
    const char *token_file = cl->web_token_file, *role_arn = cl->role_arn;
    int rc = -1, status = 0;
    s3k_doc_t d;
    dyn_sb_init(&tf);
    dyn_sb_init(&role);
    dyn_sb_init(&token);
    dyn_sb_init(&body);
    dyn_sb_init(&resp);
    if ((!token_file || !role_arn) && s3_profile_web(cl, &tf, &role)) {
        token_file = tf.p;
        role_arn = role.p;
    }
    if (!token_file || !role_arn) {
        snprintf(why, whyn, "web identity needs a token file and a role ARN");
        goto out;
    }
    if (s3_read_file(token_file, &token) != 0) {
        snprintf(why, whyn, "cannot read the web identity token file");
        goto out;
    }
    while (token.n && (token.p[token.n - 1] == '\n' || token.p[token.n - 1] == '\r' || token.p[token.n - 1] == ' '))
        token.n--;
    dyn_sb_puts(&body, "Action=AssumeRoleWithWebIdentity&Version=2011-06-15&RoleArn=");
    s3k_uri_encode(&body, role_arn, strlen(role_arn), 0);
    dyn_sb_puts(&body, "&RoleSessionName=");
    s3k_uri_encode(&body, cl->session_name, strlen(cl->session_name), 0);
    dyn_sb_puts(&body, "&WebIdentityToken=");
    s3k_uri_encode(&body, token.p, token.n, 0);
    dyn_sb_putc(&body, 0);
    if (body.oom
        || s3_http(cl, "POST", cl->sts_url, "Content-Type: application/x-www-form-urlencoded\r\n", body.p,
               cl->timeout_ms, &resp, &status, why, whyn)
            != 0)
        goto out;
    if (status != 200 || s3k_xml_parse(&d, resp.p, resp.n, 4096) != S3K_XML_OK) {
        snprintf(why, whyn, "STS AssumeRoleWithWebIdentity failed with status %d", status);
        goto out;
    }
    {
        int32_t at = s3k_child(&d, s3k_child(&d, 0, "AssumeRoleWithWebIdentityResult"), "Credentials");
        const char *ak, *sk, *tk, *ex;
        size_t akn, skn, tkn, exn;
        if (s3_sts_field(&d, at, "AccessKeyId", &ak, &akn) && s3_sts_field(&d, at, "SecretAccessKey", &sk, &skn)
            && s3_sts_field(&d, at, "SessionToken", &tk, &tkn) && s3_take(out, ak, akn, sk, skn, tk, tkn) == 0) {
            ex = s3k_child_text(&d, at, "Expiration", &exn);
            out->expiry = s3k_iso8601(ex, exn);
            if (out->expiry == INT64_MIN)
                out->expiry = (int64_t)time(NULL) + 900;
            rc = 0;
        } else {
            snprintf(why, whyn, "STS response holds no credentials");
        }
    }
    s3k_doc_free(&d);
out:
    dyn_sb_free(&tf);
    dyn_sb_free(&role);
    dyn_sb_free(&token);
    dyn_sb_free(&body);
    dyn_sb_free(&resp);
    return rc;
}

static int s3_imds_get(s3_client_t* cl, const char* method, const char* path, const char* headers,
    dyn_sb_t* resp, char* why, size_t whyn)
{
    char url[512];
    int status = 0, n = snprintf(url, sizeof url, "%s%s", cl->imds_url, path);
    if (n < 0 || (size_t)n >= sizeof url)
        return -1;
    if (s3_http(cl, method, url, headers, NULL, S3_IMDS_TIMEOUT_MS, resp, &status, why, whyn) != 0)
        return -1;
    if (status != 200) {
        snprintf(why, whyn, "instance metadata answered %d", status);
        return -1;
    }
    return 0;
}

static int s3_from_imds(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn)
{
    static const char* const keys[] = { "AccessKeyId", "SecretAccessKey", "Token", "Expiration" };
    dyn_sb_t resp, hdr, v[4];
    char path[400];
    int i, rc = -1;
    if (cl->imds_off) {
        snprintf(why, whyn, "instance metadata is disabled");
        return -1;
    }
    dyn_sb_init(&resp);
    dyn_sb_init(&hdr);
    for (i = 0; i < 4; i++)
        dyn_sb_init(&v[i]);
    if (s3_imds_get(cl, "PUT", "/latest/api/token", "x-aws-ec2-metadata-token-ttl-seconds: 21600\r\n", &resp, why, whyn))
        goto out;
    dyn_sb_puts(&hdr, "x-aws-ec2-metadata-token: ");
    dyn_sb_put(&hdr, resp.p, resp.n);
    dyn_sb_put(&hdr, "\r\n", 2);
    if (!resp.n || !httpk_value_ok(resp.p, resp.n)) {
        snprintf(why, whyn, "instance metadata returned a bad token");
        goto out;
    }
    dyn_sb_putc(&hdr, 0);
    if (hdr.oom || s3_imds_get(cl, "GET", "/latest/meta-data/iam/security-credentials/", hdr.p, &resp, why, whyn))
        goto out;
    for (i = 0; i < (int)resp.n && resp.p[i] != '\n' && resp.p[i] != '\r'; i++)
        ;
    {
        dyn_sb_t role;
        dyn_sb_init(&role);
        s3k_uri_encode(&role, resp.p, (size_t)i, 0);
        snprintf(path, sizeof path, "/latest/meta-data/iam/security-credentials/%.*s", (int)(role.n < 256 ? role.n : 256), role.p ? role.p : "");
        dyn_sb_free(&role);
    }
    if (!i) {
        snprintf(why, whyn, "the instance has no role");
        goto out;
    }
    if (s3_imds_get(cl, "GET", path, hdr.p, &resp, why, whyn))
        goto out;
    for (i = 0; i < 4; i++)
        if (s3k_json_get(resp.p, resp.n, keys[i], &v[i]) != 1) {
            snprintf(why, whyn, "instance metadata credentials lack %s", keys[i]);
            goto out;
        }
    if (s3_take(out, v[0].p, v[0].n, v[1].p, v[1].n, v[2].p, v[2].n) == 0) {
        out->expiry = s3k_iso8601(v[3].p, v[3].n);
        if (out->expiry == INT64_MIN)
            out->expiry = (int64_t)time(NULL) + 900;
        rc = 0;
    }
out:
    dyn_sb_free(&resp);
    dyn_sb_free(&hdr);
    for (i = 0; i < 4; i++)
        dyn_sb_free(&v[i]);
    return rc;
}

static int s3_fetch_creds(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn)
{
    char first[200];
    switch (cl->creds_mode) {
    case S3_CREDS_PROFILE:
        return s3_from_profile(cl, out, why, whyn);
    case S3_CREDS_WEB:
        return s3_from_web(cl, out, why, whyn);
    case S3_CREDS_IMDS:
        return s3_from_imds(cl, out, why, whyn);
    default:
        break;
    }
    if (s3_from_profile(cl, out, first, sizeof first) == 0)
        return 0;
    if (cl->web_token_file && cl->role_arn)
        return s3_from_web(cl, out, why, whyn);
    if (s3_from_web(cl, out, first, sizeof first) == 0)
        return 0;
    if (s3_from_imds(cl, out, why, whyn) == 0)
        return 0;
    snprintf(first, sizeof first, "%.120s", why);
    snprintf(why, whyn, "no credentials in the environment, profile or web identity, and %s", first);
    return -1;
}

int s3_creds_get(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn)
{
    int rc = 0;
    memset(out, 0, sizeof *out);
    if (cl->creds_mode == S3_CREDS_ANON)
        return 0;
    if (cl->fixed.ak) {
        if (s3_creds_copy(out, &cl->fixed))
            goto oom;
        return 0;
    }
    pthread_mutex_lock(&cl->mu);
    if (cl->cached.ak && (!cl->cached.expiry || (int64_t)time(NULL) + S3_CRED_SKEW_S < cl->cached.expiry)) {
        rc = s3_creds_copy(out, &cl->cached);
        pthread_mutex_unlock(&cl->mu);
        if (rc)
            goto oom;
        return 0;
    }
    pthread_mutex_unlock(&cl->mu);
    if (s3_fetch_creds(cl, out, why, whyn) != 0)
        return -1;
    pthread_mutex_lock(&cl->mu);
    s3_creds_free(&cl->cached);
    rc = s3_creds_copy(&cl->cached, out);
    pthread_mutex_unlock(&cl->mu);
    if (rc) {
        s3_creds_free(out);
        goto oom;
    }
    return 0;
oom:
    snprintf(why, whyn, "out of memory");
    return -1;
}
#endif
