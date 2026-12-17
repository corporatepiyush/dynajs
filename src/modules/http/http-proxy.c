#include "http-internal.h"
#include "../../core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_HTTP)
#define DYN_PROXY_STACK_HEAD 4096
#define DYN_PROXY_HEAD_MAX (64 * 1024)
#define DYN_PROXY_MAX_INTERIM 8
#define DYN_PROXY_DEFAULT_TIMEOUT_MS 30000

typedef struct {
    size_t head_len;
    int have_te;
    int te_chunked;
    int have_cl;
    int cl_ok;
    int bad_cl;
    int64_t clen;
} dyn_proxy_frame_t;

typedef struct {
    char* data;
    size_t len;
    size_t cap;
    char stack[DYN_PROXY_STACK_HEAD];
} dyn_proxy_buf_t;

static const char* const http_proxy_keys[] = { "host", "port", "timeoutMs" };

static void dyn_proxy_buf_init(dyn_proxy_buf_t* b)
{
    b->data = b->stack;
    b->len = 0;
    b->cap = sizeof(b->stack);
}

static void dyn_proxy_buf_free(dyn_proxy_buf_t* b)
{
    if (b->data != b->stack)
        free(b->data);
    b->data = b->stack;
    b->len = 0;
    b->cap = sizeof(b->stack);
}

static int dyn_proxy_buf_append(dyn_proxy_buf_t* b, const char* src, size_t n)
{
    if (n > DYN_PROXY_HEAD_MAX || b->len > DYN_PROXY_HEAD_MAX - n)
        return -1;
    if (b->len + n > b->cap) {
        size_t nc = b->cap * 2;
        char* nb;
        while (nc < b->len + n)
            nc *= 2;
        if (nc > DYN_PROXY_HEAD_MAX)
            nc = DYN_PROXY_HEAD_MAX;
        if (b->data == b->stack) {
            nb = (char*)malloc(nc);
            if (!nb)
                return -2;
            memcpy(nb, b->stack, b->len);
        } else {
            nb = (char*)realloc(b->data, nc);
            if (!nb)
                return -2;
        }
        b->data = nb;
        b->cap = nc;
    }
    if (n) {
        memcpy(b->data + b->len, src, n);
        b->len += n;
    }
    return 0;
}

static int dyn_proxy_hop_common(const char* n, size_t len)
{
    static const char* const hop[] = {
        "connection",
        "keep-alive",
        "proxy-connection",
        "te",
        "trailer",
        "transfer-encoding",
        "upgrade",
        "proxy-authenticate",
        "proxy-authorization",
        "content-length",
    };
    size_t i;
    for (i = 0; i < countof(hop); i++)
        if (strlen(hop[i]) == len && dyn_ci_eq(n, hop[i], len))
            return 1;
    return 0;
}

static int dyn_proxy_hop_req(const char* n, size_t len)
{
    static const char* const req_strip[] = {
        "host",
        "x-forwarded-for",
        "x-forwarded-proto",
        "x-forwarded-host",
        "x-real-ip",
        "via",
        "forwarded",
    };
    size_t i;
    if (dyn_proxy_hop_common(n, len))
        return 1;
    for (i = 0; i < countof(req_strip); i++)
        if (strlen(req_strip[i]) == len && dyn_ci_eq(n, req_strip[i], len))
            return 1;
    return 0;
}

static int dyn_proxy_conn_has_token(const char* head, size_t head_len,
    size_t start_ls, const char* name, size_t nlen)
{
    size_t ls = start_ls;
    while (ls + 1 < head_len) {
        size_t le = ls, colon;
        while (le + 1 < head_len && !(head[le] == '\r' && head[le + 1] == '\n'))
            le++;
        if (le == ls)
            break;
        for (colon = ls; colon < le && head[colon] != ':'; colon++)
            ;
        if (colon < le && dyn_ci_equal(head + ls, colon - ls, "connection")) {
            size_t p = colon + 1;
            while (p < le) {
                size_t ts, te;
                while (p < le && (head[p] == ',' || head[p] == ' ' || head[p] == '\t'))
                    p++;
                ts = p;
                while (p < le && head[p] != ',')
                    p++;
                te = p;
                while (te > ts && (head[te - 1] == ' ' || head[te - 1] == '\t'))
                    te--;
                if (te - ts == nlen && dyn_ci_eq(head + ts, name, nlen))
                    return 1;
            }
        }
        ls = le + 2;
    }
    return 0;
}

static int dyn_proxy_head_has_conn(const char* head, size_t head_len, size_t start_ls)
{
    size_t ls = start_ls;
    while (ls + 1 < head_len) {
        size_t le = ls, colon;
        while (le + 1 < head_len && !(head[le] == '\r' && head[le + 1] == '\n'))
            le++;
        if (le == ls)
            break;
        for (colon = ls; colon < le && head[colon] != ':'; colon++)
            ;
        if (colon < le && dyn_ci_equal(head + ls, colon - ls, "connection"))
            return 1;
        ls = le + 2;
    }
    return 0;
}

static int dyn_hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

static int dyn_proxy_has_dotdot(const char* s, size_t n)
{
    size_t i = 0;
    int seg_len = 0;
    int all_dots = 1;

    while (i < n) {
        int ch;
        if (s[i] == '%' && i + 2 < n) {
            int hi = dyn_hex_val(s[i + 1]);
            int lo = dyn_hex_val(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                ch = (hi << 4) | lo;
                i += 3;
            } else {
                ch = (unsigned char)s[i++];
            }
        } else {
            ch = (unsigned char)s[i++];
        }
        if (ch == 0)
            return 1;
        if (ch == '/' || ch == '\\') {
            if (seg_len == 2 && all_dots)
                return 1;
            seg_len = 0;
            all_dots = 1;
        } else {
            seg_len++;
            if (ch != '.')
                all_dots = 0;
        }
    }
    return seg_len == 2 && all_dots;
}

static void dyn_proxy_timer_cancel(dyn_app_proxy_t* p)
{
    if (p->timer != DYN_TIMER_NONE && p->c && p->c->app && p->c->app->timers) {
        dyn_timer_cancel(p->c->app->timers, p->timer);
        p->timer = DYN_TIMER_NONE;
    }
}

void dyn_proxy_fail(dyn_app_proxy_t* p, int status, const char* msg)
{
    dyn_app_conn_t* c = p->c;
    dyn_proxy_timer_cancel(p);
    c->proxy = NULL;
    if (p->fd >= 0) {
        int fd = p->fd;
        p->fd = -1;
        dyn_aio_close(c->app->aio, fd);
    }
    if (!p->sent) {
        p->sent = 1;
        dyn_app_send_err(c, status, msg);
    }
    dyn_iobuf_free(&p->resp);
    free(p->req);
    free(p);
    // a 502/504 keeps the connection: serve what was pipelined behind the proxied request
    dyn_app_pump_resume(c);
    dyn_app_conn_unref(c);
}

static void dyn_proxy_on_timeout(void* arg)
{
    dyn_app_proxy_t* p = (dyn_app_proxy_t*)arg;
    p->timer = DYN_TIMER_NONE;
    dyn_proxy_fail(p, 504, "{\"error\":\"gateway timeout\"}");
}

static int dyn_proxy_scan_frame(const char* buf, size_t len,
    dyn_proxy_frame_t* f)
{
    size_t i, ls, first = 1;
    int te_count = 0;

    f->head_len = 0;
    f->have_te = 0;
    f->te_chunked = 0;
    f->have_cl = 0;
    f->cl_ok = 0;
    f->bad_cl = 0;
    f->clen = 0;
    for (i = 0; i + 3 < len; i++)
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            f->head_len = i + 4;
            break;
        }
    if (!f->head_len)
        return 1;

    for (ls = 0; ls + 1 < f->head_len; first = 0) {
        size_t le = ls, colon, nlen;
        while (le + 1 < f->head_len && !(buf[le] == '\r' && buf[le + 1] == '\n'))
            le++;
        if (le == ls)
            break;
        for (colon = ls; colon < le && buf[colon] != ':'; colon++)
            ;
        if (!first && colon < le) {
            const char* v = buf + colon + 1;
            size_t vlen = le - colon - 1;
            nlen = colon - ls;
            while (vlen > 0 && (*v == ' ' || *v == '\t')) {
                v++;
                vlen--;
            }
            while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t'))
                vlen--;
            if (dyn_ci_equal(buf + ls, nlen, "transfer-encoding") && vlen) {
                f->have_te = 1;
                te_count++;
                f->te_chunked = (te_count == 1 && dyn_ci_equal(v, vlen, "chunked"));
            } else if (dyn_ci_equal(buf + ls, nlen, "content-length")) {
                int64_t v2 = 0;
                int ok = 1;
                f->have_cl = 1;
                if (f->bad_cl || vlen == 0) {
                    ok = 0;
                } else {
                    for (i = 0; i < vlen; i++) {
                        if (v[i] < '0' || v[i] > '9') {
                            ok = 0;
                            break;
                        }
                        v2 = v2 * 10 + (v[i] - '0');
                        if (v2 > DYN_ACONN_MAX_REQ) {
                            ok = 0;
                            break;
                        }
                    }
                }
                if (!ok) {
                    f->cl_ok = 0;
                    f->bad_cl = 1;
                } else if (f->cl_ok && v2 != f->clen) {
                    f->cl_ok = 0;
                    f->bad_cl = 1;
                } else {
                    f->clen = v2;
                    f->cl_ok = 1;
                }
            }
        }
        ls = le + 2;
    }
    return 0;
}

static int dyn_proxy_status_ok(const char* line, size_t len)
{
    if (len < 12)
        return 0;
    if (line[7] < '0' || line[7] > '9')
        return 0;
    if (line[8] != ' ')
        return 0;
    if (line[9] < '0' || line[9] > '9')
        return 0;
    if (line[10] < '0' || line[10] > '9')
        return 0;
    if (line[11] < '0' || line[11] > '9')
        return 0;
    if (len > 12 && line[12] != ' ')
        return 0;
    return 1;
}

static int dyn_proxy_status_digits(const char* buf, size_t len)
{
    if (len < 12 || memcmp(buf, "HTTP/1.", 7) != 0)
        return 0;
    if (buf[9] < '0' || buf[9] > '9' || buf[10] < '0' || buf[10] > '9' || buf[11] < '0' || buf[11] > '9')
        return 0;
    return (buf[9] - '0') * 100 + (buf[10] - '0') * 10 + (buf[11] - '0');
}

static int dyn_proxy_skip_interims(dyn_app_proxy_t* p, dyn_proxy_frame_t* f, int* pstatus)
{
    for (;;) {
        const char* buf = (const char*)p->resp.data;
        size_t len = p->resp.len;
        int status;
        if (dyn_proxy_scan_frame(buf, len, f))
            return 1;
        status = dyn_proxy_status_digits(buf, len);
        *pstatus = status;
        if (status >= 100 && status < 200 && status != 101) {
            if (++p->interims > DYN_PROXY_MAX_INTERIM)
                return -1;
            memmove(p->resp.data, p->resp.data + f->head_len,
                p->resp.len - f->head_len);
            p->resp.len -= f->head_len;
            continue;
        }
        return 0;
    }
}

static int dyn_proxy_parse_head(dyn_app_proxy_t* p)
{
    dyn_proxy_frame_t f;
    int status = 0, irc;

    if (p->head_ready)
        return 0;
    irc = dyn_proxy_skip_interims(p, &f, &status);
    if (irc != 0)
        return irc;
    p->resp_head_len = f.head_len;
    p->resp_status = status;
    p->resp_have_te = (uint8_t)f.have_te;
    p->resp_te_chunked = (uint8_t)f.te_chunked;
    p->resp_have_cl = (uint8_t)f.have_cl;
    p->resp_cl_ok = (uint8_t)f.cl_ok;
    p->resp_clen = f.clen;
    p->head_ready = 1;
    if (p->resp_have_cl && p->resp_cl_ok && !p->resp_have_te && p->resp_clen > 0) {
        size_t want = p->resp_head_len + (size_t)p->resp_clen;
        if (want <= (size_t)DYN_ACONN_MAX_REQ && want > p->resp.len
            && dyn_iobuf_reserve(&p->resp, want - p->resp.len) < 0) {
            p->head_ready = 0;
            return -2;
        }
    }
    return 0;
}

static int dyn_proxy_dechunk_step(dyn_app_proxy_t* p)
{
    size_t raw;
    if (!p->chunk_init) {
        httpk_dechunk_init(&p->dc);
        p->dc.strict = 1;
        p->chunk_out_len = 0;
        p->chunk_init = 1;
    }
    raw = p->resp.len - p->resp_head_len - p->chunk_out_len;
    if (raw > 0) {
        size_t used = 0, outn = 0;
        uint8_t* ptr = p->resp.data + p->resp_head_len + p->chunk_out_len;
        int rc = httpk_dechunk(&p->dc, ptr, raw, &used, &outn);
        if (rc == HTTPK_DC_BAD || p->dc.total + p->dc.left > (uint64_t)DYN_ACONN_MAX_REQ) {
            p->chunk_bad = 1;
            return 1;
        }
        memmove(ptr + outn, ptr + used, raw - used);
        p->resp.len -= used - outn;
        p->chunk_out_len += outn;
        if (rc == HTTPK_DC_DONE) {
            p->chunk_done = 1;
            return 1;
        }
    }
    return p->chunk_done || p->chunk_bad;
}

static int dyn_proxy_relay_response(dyn_app_proxy_t* p)
{
    dyn_app_conn_t* c = p->c;
    const char* buf;
    size_t len, head_len, eol, body;
    dyn_proxy_buf_t out;
    char tail[128];
    int k, status, no_body, has_conn, irc, rc;

    irc = dyn_proxy_parse_head(p);
    if (irc > 0)
        return 1;
    if (irc < 0) {
        dyn_proxy_fail(p, 502, irc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"too many interim responses\"}");
        return 0;
    }
    buf = (const char*)p->resp.data;
    len = p->resp.len;
    head_len = p->resp_head_len;
    status = p->resp_status;

    if (status == 101) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream protocol upgrade not supported\"}");
        return 0;
    }
    if (p->resp_have_te && (!p->resp_te_chunked || p->resp_have_cl)) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream Transfer-Encoding is "
                               "not proxied\"}");
        return 0;
    }
    if (p->resp_have_cl && !p->resp_cl_ok) {
        dyn_proxy_fail(p, 502, "{\"error\":\"bad upstream Content-Length\"}");
        return 0;
    }

    no_body = (status >= 100 && status < 200) || status == 204 || status == 304;
    if (p->resp_have_te && p->resp_te_chunked && !no_body && !c->head_only) {
        dyn_proxy_dechunk_step(p);
        if (p->chunk_bad || !p->chunk_done || p->resp.len != head_len + p->chunk_out_len) {
            dyn_proxy_fail(p, 502, "{\"error\":\"bad upstream chunked body\"}");
            return 0;
        }
        buf = (const char*)p->resp.data;
        len = p->resp.len;
        body = p->chunk_out_len;
    } else {
        body = len - head_len;
        if (!no_body && !c->head_only && p->resp_have_cl && (int64_t)body != p->resp_clen) {
            dyn_proxy_fail(p, 502, "{\"error\":\"upstream body length does not "
                                   "match Content-Length\"}");
            return 0;
        }
    }

    for (eol = 0; eol + 1 < head_len; eol++)
        if (buf[eol] == '\r' && buf[eol + 1] == '\n')
            break;
    if (eol + 1 >= head_len || eol < 12 || memcmp(buf, "HTTP/1.", 7) != 0) {
        dyn_proxy_fail(p, 502, "{\"error\":\"bad upstream response\"}");
        return 0;
    }
    if (!httpk_value_gen_ok(buf, eol) || !dyn_proxy_status_ok(buf, eol)) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream status line rejected\"}");
        return 0;
    }

    dyn_proxy_buf_init(&out);
    rc = dyn_proxy_buf_append(&out, buf, eol);
    if (rc == 0)
        rc = dyn_proxy_buf_append(&out, "\r\n", 2);
    if (rc < 0) {
        dyn_proxy_buf_free(&out);
        dyn_proxy_fail(p, 502, rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"upstream headers too large\"}");
        return 0;
    }

    has_conn = dyn_proxy_head_has_conn(buf, head_len, eol + 2);
    {
        size_t ls = eol + 2;
        while (ls + 1 < head_len) {
            size_t le = ls, colon;
            while (le + 1 < head_len && !(buf[le] == '\r' && buf[le + 1] == '\n'))
                le++;
            if (le == ls)
                break;
            for (colon = ls; colon < le && buf[colon] != ':'; colon++)
                ;
            if (colon < le) {
                if (!httpk_name_ok(buf + ls, colon - ls) || !httpk_value_gen_ok(buf + colon, le - colon)) {
                    dyn_proxy_buf_free(&out);
                    dyn_proxy_fail(p, 502, "{\"error\":\"upstream header "
                                           "rejected\"}");
                    return 0;
                }
            }
            if (colon < le && !dyn_proxy_hop_common(buf + ls, colon - ls)
                && !(has_conn && dyn_proxy_conn_has_token(buf, head_len, eol + 2, buf + ls, colon - ls))) {
                rc = dyn_proxy_buf_append(&out, buf + ls, le - ls);
                if (rc == 0)
                    rc = dyn_proxy_buf_append(&out, "\r\n", 2);
                if (rc < 0) {
                    dyn_proxy_buf_free(&out);
                    dyn_proxy_fail(p, 502, rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"upstream headers too large\"}");
                    return 0;
                }
            }
            ls = le + 2;
        }
    }
    if (no_body) {
        k = snprintf(tail, sizeof(tail), "Connection: close\r\n\r\n");
    } else if (c->head_only) {
        if (p->resp_have_cl && p->resp_cl_ok)
            k = snprintf(tail, sizeof(tail),
                "Content-Length: %llu\r\nConnection: close\r\n\r\n",
                (unsigned long long)p->resp_clen);
        else
            k = snprintf(tail, sizeof(tail),
                "Connection: close\r\n\r\n");
    } else {
        k = snprintf(tail, sizeof(tail),
            "Content-Length: %llu\r\nConnection: close\r\n\r\n",
            (unsigned long long)body);
    }
    if (k < 0 || (size_t)k >= sizeof(tail)) {
        dyn_proxy_buf_free(&out);
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream headers too large\"}");
        return 0;
    }
    rc = dyn_proxy_buf_append(&out, tail, (size_t)k);
    if (rc < 0) {
        dyn_proxy_buf_free(&out);
        dyn_proxy_fail(p, 502, rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"upstream headers too large\"}");
        return 0;
    }

    dyn_proxy_timer_cancel(p);
    p->sent = 1;
    c->proxy = NULL;
    {
        int fd = p->fd;
        p->fd = -1;
        if (fd >= 0)
            dyn_aio_close(c->app->aio, fd);
    }

    c->close_after = 1;
    c->last_done = 1;
    c->refs++;
    if (body && !no_body && !c->head_only) {
        if (dyn_aio_send2(c->app->aio, c->fd, out.data, out.len,
                buf + head_len, body, DYN_AIO_HOLD, dyn_app_out_last, c)
            < 0)
            dyn_app_out_last(NULL, -ECONNRESET, NULL, 0, c);
    } else {
        if (dyn_aio_send(c->app->aio, c->fd, out.data, out.len,
                DYN_AIO_HOLD, dyn_app_out_last, c)
            < 0)
            dyn_app_out_last(NULL, -ECONNRESET, NULL, 0, c);
    }

    dyn_proxy_buf_free(&out);
    dyn_iobuf_free(&p->resp);
    free(p->req);
    free(p);
    dyn_app_conn_unref(c);
    return 0;
}

static int dyn_proxy_response_complete(dyn_app_proxy_t* p)
{
    int irc = dyn_proxy_parse_head(p);

    if (irc > 0)
        return 0;
    if (irc < 0)
        return 1;
    if (p->resp_status == 101)
        return 1;
    if (p->c->head_only || p->resp_status == 204 || p->resp_status == 304)
        return 1;
    if (p->resp_have_te && (!p->resp_te_chunked || p->resp_have_cl))
        return 1;
    if (p->resp_have_cl && !p->resp_cl_ok)
        return 1;
    if (p->resp_have_te && p->resp_te_chunked)
        return dyn_proxy_dechunk_step(p);
    if (!p->resp_have_cl)
        return 0;
    return p->resp.len >= p->resp_head_len + (size_t)p->resp_clen;
}

static void dyn_proxy_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* udata)
{
    dyn_app_proxy_t* p = (dyn_app_proxy_t*)udata;
    (void)aio;

    if (p->fd < 0)
        return;
    if (res < 0) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream read failed\"}");
        return;
    }
    if (res == 0) {
        if (dyn_proxy_relay_response(p))
            dyn_proxy_fail(p, 502, "{\"error\":\"truncated upstream response\"}");
        return;
    }
    if (p->resp.len + len > (size_t)DYN_ACONN_MAX_REQ) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream response too large\"}");
        return;
    }
    if (dyn_iobuf_append(&p->resp, buf, len) < 0) {
        dyn_proxy_fail(p, 502, "{\"error\":\"out of memory\"}");
        return;
    }
    if (dyn_proxy_response_complete(p))
        dyn_proxy_relay_response(p);
}

static void dyn_proxy_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* udata)
{
    dyn_app_proxy_t* p = (dyn_app_proxy_t*)udata;
    (void)aio;
    (void)buf;
    (void)len;

    if (res < 0 || p->fd < 0) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream connect failed\"}");
        return;
    }
    if (dyn_aio_send(p->c->app->aio, p->fd, p->req, p->req_len, 0, NULL, NULL) < 0) {
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream write failed\"}");
        return;
    }
    free(p->req);
    p->req = NULL;
    p->req_len = 0;
    if (dyn_aio_recv(p->c->app->aio, p->fd, 0, 1, dyn_proxy_on_recv, p) < 0)
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream read failed\"}");
}

static int dyn_proxy_append_chain_hdr(dyn_proxy_buf_t* head, const char* base,
    size_t head_len, size_t start_ls, const char* hdr_name, const char* hdr_label,
    const char* append_val)
{
    size_t ls = start_ls;
    int first = 1, rc;

    rc = dyn_proxy_buf_append(head, hdr_label, strlen(hdr_label));
    if (rc < 0)
        return rc;
    while (ls + 1 < head_len) {
        size_t le = ls, colon;
        while (le + 1 < head_len && !(base[le] == '\r' && base[le + 1] == '\n'))
            le++;
        if (le == ls)
            break;
        for (colon = ls; colon < le && base[colon] != ':'; colon++)
            ;
        if (colon < le && dyn_ci_equal(base + ls, colon - ls, hdr_name)) {
            const char* v = base + colon + 1;
            size_t vlen = le - colon - 1;
            while (vlen > 0 && (*v == ' ' || *v == '\t')) {
                v++;
                vlen--;
            }
            while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t'))
                vlen--;
            if (vlen > 0) {
                if (!first) {
                    rc = dyn_proxy_buf_append(head, ", ", 2);
                    if (rc < 0)
                        return rc;
                }
                rc = dyn_proxy_buf_append(head, v, vlen);
                if (rc < 0)
                    return rc;
                first = 0;
            }
        }
        ls = le + 2;
    }
    if (!first) {
        rc = dyn_proxy_buf_append(head, ", ", 2);
        if (rc < 0)
            return rc;
    }
    rc = dyn_proxy_buf_append(head, append_val, strlen(append_val));
    if (rc < 0)
        return rc;
    return dyn_proxy_buf_append(head, "\r\n", 2);
}

void dyn_app_proxy_start(dyn_app_conn_t* c, const dyn_app_route_t* rt,
    const char* base, size_t head_len,
    const char* path, int64_t clen)
{
    dyn_app_proxy_t* p;
    dyn_proxy_buf_t head;
    size_t ls, start_ls, sp1 = 0, i, sub_len = 0, qlen = 0;
    const char *sub, *q = NULL;
    char host_line[512];
    char peer[INET6_ADDRSTRLEN];
    char cl_line[64];
    int k, rc, has_conn, emit_cl;
    uint64_t timeout_ms;

    for (i = 0; i < head_len && base[i] != ' '; i++)
        ;
    sp1 = i;
    if (sp1 > 24) {
        dyn_app_send_err(c, 400, "{\"error\":\"bad method\"}");
        dyn_app_conn_close(c);
        return;
    }
    {
        const char* tstart = base + sp1 + 1;
        size_t tlen = 0, path_len = strlen(path), plen = strlen(rt->path);
        const char* pq;
        while (tstart + tlen < base + head_len && tstart[tlen] != ' '
            && tstart[tlen] != '\r')
            tlen++;
        q = (const char*)memchr(tstart, '?', tlen);
        if (q)
            qlen = (size_t)((tstart + tlen) - q);
        pq = (const char*)memchr(path, '?', path_len);
        if (pq)
            path_len = (size_t)(pq - path);
        if (dyn_proxy_has_dotdot(path, path_len)) {
            dyn_app_send_err(c, 400, "{\"error\":\"bad path\"}");
            dyn_app_conn_close(c);
            return;
        }
        if (plen > path_len)
            plen = path_len;
        sub = path + plen;
        sub_len = path_len - plen;
    }
    if (sub_len == 0) {
        sub = "/";
        sub_len = 1;
    }

    dyn_proxy_buf_init(&head);
    rc = dyn_proxy_buf_append(&head, base, sp1);
    if (rc == 0)
        rc = dyn_proxy_buf_append(&head, " ", 1);
    if (rc == 0 && sub[0] != '/')
        rc = dyn_proxy_buf_append(&head, "/", 1);
    if (rc == 0)
        rc = dyn_proxy_buf_append(&head, sub, sub_len);
    if (rc == 0 && qlen > 0)
        rc = dyn_proxy_buf_append(&head, q, qlen);
    if (rc == 0) {
        int ipv6 = strchr(rt->up_host, ':') != NULL && rt->up_host[0] != '[';
        k = snprintf(host_line, sizeof(host_line),
            ipv6 ? " HTTP/1.1\r\nHost: [%s]:%u\r\n" : " HTTP/1.1\r\nHost: %s:%u\r\n",
            rt->up_host, (unsigned)rt->up_port);
        if (k < 0 || (size_t)k >= sizeof(host_line))
            rc = -1;
        else
            rc = dyn_proxy_buf_append(&head, host_line, (size_t)k);
    }
    if (rc < 0) {
        dyn_proxy_buf_free(&head);
        dyn_app_send_err(c, rc == -2 ? 500 : 431,
            rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"request head too large\"}");
        dyn_app_conn_close(c);
        return;
    }

    for (ls = 0; ls + 1 < head_len;) {
        if (base[ls] == '\r' && base[ls + 1] == '\n') {
            ls += 2;
            break;
        }
        ls++;
    }
    start_ls = ls;
    has_conn = dyn_proxy_head_has_conn(base, head_len, start_ls);
    while (ls + 1 < head_len) {
        size_t le = ls, colon;
        while (le + 1 < head_len && !(base[le] == '\r' && base[le + 1] == '\n'))
            le++;
        if (le == ls)
            break;
        for (colon = ls; colon < le && base[colon] != ':'; colon++)
            ;
        if (colon < le && (!httpk_name_ok(base + ls, colon - ls)
                || !httpk_value_ok(base + colon + 1, le - colon - 1))) {
            dyn_proxy_buf_free(&head);
            dyn_app_send_err(c, 400, "{\"error\":\"bad header\"}");
            dyn_app_conn_close(c);
            return;
        }
        if (colon < le && !dyn_proxy_hop_req(base + ls, colon - ls)
            && !(has_conn && dyn_proxy_conn_has_token(base, head_len, start_ls, base + ls, colon - ls))) {
            rc = dyn_proxy_buf_append(&head, base + ls, le - ls);
            if (rc == 0)
                rc = dyn_proxy_buf_append(&head, "\r\n", 2);
            if (rc < 0) {
                dyn_proxy_buf_free(&head);
                dyn_app_send_err(c, rc == -2 ? 500 : 431,
                    rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"request head too large\"}");
                dyn_app_conn_close(c);
                return;
            }
        }
        ls = le + 2;
    }

    if (dyn_net_peer_ip(c->fd, peer, sizeof peer, 0) != 0)
        snprintf(peer, sizeof peer, "%s", "127.0.0.1");
    rc = dyn_proxy_append_chain_hdr(&head, base, head_len, start_ls,
        "x-forwarded-for", "X-Forwarded-For: ", peer);
    if (rc == 0)
        rc = dyn_proxy_buf_append(&head,
            c->is_tls ? "X-Forwarded-Proto: https\r\n" : "X-Forwarded-Proto: http\r\n",
            c->is_tls ? 26 : 25);
    if (rc == 0)
        rc = dyn_proxy_append_chain_hdr(&head, base, head_len, start_ls,
            "via", "Via: ", "1.1 dynajs");
    emit_cl = clen > 0
        || !((sp1 == 3 && memcmp(base, "GET", 3) == 0)
            || (sp1 == 4 && memcmp(base, "HEAD", 4) == 0)
            || (sp1 == 6 && memcmp(base, "DELETE", 6) == 0));
    if (rc == 0 && emit_cl) {
        k = snprintf(cl_line, sizeof(cl_line), "Content-Length: %lld\r\n", (long long)clen);
        if (k < 0 || (size_t)k >= sizeof(cl_line))
            rc = -1;
        else
            rc = dyn_proxy_buf_append(&head, cl_line, (size_t)k);
    }
    if (rc == 0)
        rc = dyn_proxy_buf_append(&head, "Connection: close\r\n\r\n", 21);
    if (rc < 0) {
        dyn_proxy_buf_free(&head);
        dyn_app_send_err(c, rc == -2 ? 500 : 431,
            rc == -2 ? "{\"error\":\"out of memory\"}" : "{\"error\":\"request head too large\"}");
        dyn_app_conn_close(c);
        return;
    }

    p = (dyn_app_proxy_t*)calloc(1, sizeof(*p));
    if (!p) {
        dyn_proxy_buf_free(&head);
        dyn_app_send_err(c, 500, "{\"error\":\"out of memory\"}");
        dyn_app_conn_close(c);
        return;
    }
    p->c = c;
    p->fd = -1;
    p->timer = DYN_TIMER_NONE;
    dyn_iobuf_init(&p->resp);
    p->req_len = head.len + (size_t)clen;
    p->req = (uint8_t*)malloc(p->req_len ? p->req_len : 1);
    if (!p->req) {
        dyn_proxy_buf_free(&head);
        free(p);
        dyn_app_send_err(c, 500, "{\"error\":\"out of memory\"}");
        dyn_app_conn_close(c);
        return;
    }
    memcpy(p->req, head.data, head.len);
    if (clen > 0)
        memcpy(p->req + head.len, base + head_len, (size_t)clen);
    dyn_proxy_buf_free(&head);

    c->refs++;
    c->proxy = p;
    timeout_ms = rt->up_timeout_ms ? rt->up_timeout_ms : DYN_PROXY_DEFAULT_TIMEOUT_MS;
    if (c->app->timers)
        p->timer = dyn_timer_add(c->app->timers, dyn_timer_now_ms(),
            timeout_ms, dyn_proxy_on_timeout, p);
    p->fd = dyn_aio_connect(c->app->aio, rt->up_host, rt->up_port,
        dyn_proxy_on_connect, p);
    if (p->fd < 0)
        dyn_proxy_fail(p, 502, "{\"error\":\"upstream connect failed\"}");
}

JSValue dyn_app_proxy(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    dyn_app_t* app;
    const char *prefix = NULL, *host = NULL;
    size_t prefix_len = 0;
    dyn_app_route_t* nr;
    JSValue jh = JS_UNDEFINED, jp = JS_UNDEFINED, jt = JS_UNDEFINED;
    int64_t port = 0;
    uint64_t timeout_ms = DYN_PROXY_DEFAULT_TIMEOUT_MS;

    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "proxy(prefix, { host, port })");
    if (dyn_opts_strict(ctx, argv[1], http_proxy_keys, countof(http_proxy_keys)))
        return JS_EXCEPTION;
    prefix = JS_ToCStringLen(ctx, &prefix_len, argv[0]);
    if (!prefix)
        return JS_EXCEPTION;
    if (prefix_len == 0 || prefix[0] != '/' || memchr(prefix, 0, prefix_len)
        || memchr(prefix, '?', prefix_len) || memchr(prefix, '#', prefix_len)) {
        JS_FreeCString(ctx, prefix);
        return JS_ThrowTypeError(ctx,
            "proxy: prefix must be a non-empty path starting with '/'");
    }
    jh = JS_GetPropertyStr(ctx, argv[1], "host");
    jp = JS_GetPropertyStr(ctx, argv[1], "port");
    jt = JS_GetPropertyStr(ctx, argv[1], "timeoutMs");
    if (JS_IsException(jh) || JS_IsException(jp) || JS_IsException(jt))
        goto fail;
    if (JS_IsUndefined(jh))
        jh = JS_NewString(ctx, "127.0.0.1");
    host = dyn_nat_cstring_nonul(ctx, jh, "proxy: upstream host");
    if (!host)
        goto fail;
    if (dyn_nat_to_port(ctx, jp, &port) < 0)
        goto fail;
    if (port <= 0 || port > 65535) {
        JS_ThrowRangeError(ctx, "proxy: upstream port out of range");
        goto fail;
    }
    if (!JS_IsUndefined(jt)) {
        double d;
        if (JS_ToFloat64(ctx, &d, jt) < 0)
            goto fail;
        if (!(d >= 1.0 && d <= (double)INT32_MAX) || (double)(int32_t)d != d) {
            JS_ThrowRangeError(ctx, "proxy: timeoutMs must be an integer in 1..%d", INT32_MAX);
            goto fail;
        }
        timeout_ms = (uint64_t)(int32_t)d;
    }

    app = (dyn_app_t*)dyn_res_native(ctx, this_val, dyn_app_class_id);
    if (!app)
        goto fail;
    nr = (dyn_app_route_t*)realloc(app->routes,
        (app->n_routes + 1) * sizeof(*nr));
    if (!nr) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    app->routes = nr;
    nr = &app->routes[app->n_routes];
    memset(nr, 0, sizeof(*nr));
    nr->path = strdup(prefix);
    nr->type = APP_PROXY;
    nr->handler = JS_UNDEFINED;
    nr->up_host = strdup(host);
    nr->up_port = (uint16_t)port;
    nr->up_timeout_ms = timeout_ms;
    if (!nr->path || !nr->up_host) {
        free(nr->path);
        free(nr->up_host);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    app->n_routes++;
    JS_FreeValue(ctx, jh);
    JS_FreeValue(ctx, jp);
    JS_FreeValue(ctx, jt);
    JS_FreeCString(ctx, host);
    JS_FreeCString(ctx, prefix);
    return JS_DupValue(ctx, this_val);
fail:
    JS_FreeValue(ctx, jh);
    JS_FreeValue(ctx, jp);
    JS_FreeValue(ctx, jt);
    if (host)
        JS_FreeCString(ctx, host);
    JS_FreeCString(ctx, prefix);
    return JS_EXCEPTION;
}
#endif
