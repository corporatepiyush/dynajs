#include "natsk.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static inline int is_ws_or_nul(unsigned char c)
{
    return c == 0u || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static inline unsigned char ascii_upper(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ? (unsigned char)(c - ('a' - 'A')) : c;
}

static int eq_ci(const uint8_t* a, size_t alen, const char* lit, size_t llen)
{
    if (alen != llen)
        return 0;
    for (size_t i = 0; i < llen; i++) {
        if (ascii_upper(a[i]) != (unsigned char)lit[i])
            return 0;
    }
    return 1;
}

static size_t fmt_u64(uint64_t v, char out[24])
{
    char rev[24];
    size_t n = 0;

    do {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);

    for (size_t i = 0; i < n; i++)
        out[i] = rev[n - 1u - i];
    return n;
}

static int parse_u64_strict(const uint8_t* p, size_t len, uint64_t* out)
{
    uint64_t acc = 0;

    if (!p || len == 0 || !out)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = p[i];
        if (c < '0' || c > '9')
            return 0;
        uint64_t d = (uint64_t)(c - '0');
        if (acc > (UINT64_MAX - d) / 10u)
            return 0;
        acc = acc * 10u + d;
    }
    *out = acc;
    return 1;
}

void natsk_buf_init(natsk_buf_t* b)
{
    if (!b)
        return;
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void natsk_buf_free(natsk_buf_t* b)
{
    if (!b)
        return;
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void natsk_buf_reset(natsk_buf_t* b)
{
    if (!b)
        return;
    b->len = 0;
}

natsk_err_t natsk_buf_reserve(natsk_buf_t* b, size_t extra)
{
    size_t need;
    size_t ncap;
    uint8_t* np;

    if (!b)
        return NATSK_ERR_INVAL;
    if (extra > SIZE_MAX - b->len)
        return NATSK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return NATSK_OK;

    ncap = b->cap ? b->cap : 64u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }

    np = (uint8_t*)realloc(b->p, ncap);
    if (!np)
        return NATSK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return NATSK_OK;
}

natsk_err_t natsk_buf_put_bytes(natsk_buf_t* b, const void* data, size_t len)
{
    natsk_err_t rc;

    if (!b)
        return NATSK_ERR_INVAL;
    if (len == 0)
        return NATSK_OK;
    if (!data)
        return NATSK_ERR_INVAL;
    rc = natsk_buf_reserve(b, len);
    if (rc != NATSK_OK)
        return rc;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return NATSK_OK;
}

natsk_err_t natsk_buf_put_cstr(natsk_buf_t* b, const char* s)
{
    if (!b || !s)
        return NATSK_ERR_INVAL;
    return natsk_buf_put_bytes(b, s, strlen(s));
}

natsk_err_t natsk_buf_put_u64(natsk_buf_t* b, uint64_t v)
{
    char tmp[24];
    size_t n;

    if (!b)
        return NATSK_ERR_INVAL;
    n = fmt_u64(v, tmp);
    return natsk_buf_put_bytes(b, tmp, n);
}

int natsk_subject_valid(const char* s, size_t len)
{
    size_t tok_len = 0;

    if (!s || len == 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (is_ws_or_nul(c) || c == '*' || c == '>')
            return 0;
        if (c == '.') {
            if (tok_len == 0)
                return 0;
            tok_len = 0;
        } else {
            tok_len++;
        }
    }
    return tok_len > 0 ? 1 : 0;
}

int natsk_pattern_valid(const char* s, size_t len)
{
    size_t i = 0;

    if (!s || len == 0)
        return 0;
    while (i < len) {
        size_t start = i;
        int has_star = 0;
        int has_gt = 0;

        while (i < len && s[i] != '.') {
            unsigned char c = (unsigned char)s[i];
            if (is_ws_or_nul(c))
                return 0;
            if (c == '*')
                has_star = 1;
            else if (c == '>')
                has_gt = 1;
            i++;
        }

        size_t tlen = i - start;
        if (tlen == 0)
            return 0;
        if (has_star && tlen != 1)
            return 0;
        if (has_gt) {
            if (tlen != 1 || i != len)
                return 0;
        }

        if (i < len) {
            i++;
            if (i == len)
                return 0;
        }
    }
    return 1;
}

static int queue_valid(const char* q, size_t len)
{
    if (!q || len == 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        if (is_ws_or_nul((unsigned char)q[i]))
            return 0;
    }
    return 1;
}

int natsk_subject_match(const char* pat, size_t plen, const char* subj, size_t slen)
{
    size_t pi = 0;
    size_t si = 0;

    if (!natsk_pattern_valid(pat, plen) || !natsk_subject_valid(subj, slen))
        return 0;

    while (pi < plen && si < slen) {
        size_t ps = pi;
        while (pi < plen && pat[pi] != '.')
            pi++;
        size_t ptlen = pi - ps;

        if (ptlen == 1 && pat[ps] == '>')
            return 1;

        size_t ss = si;
        while (si < slen && subj[si] != '.')
            si++;
        size_t stlen = si - ss;

        if (!(ptlen == 1 && pat[ps] == '*')) {
            if (ptlen != stlen || memcmp(pat + ps, subj + ss, ptlen) != 0)
                return 0;
        }

        int p_more = (pi < plen);
        int s_more = (si < slen);
        if (p_more != s_more)
            return 0;
        if (p_more) {
            pi++;
            si++;
        }
    }
    return (pi == plen && si == slen) ? 1 : 0;
}

static int hdr_key_valid(const char* p, size_t len)
{
    if (!p || len == 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == 0u || c == '\r' || c == '\n' || c == ':' || c == ' ' || c == '\t')
            return 0;
    }
    return 1;
}

static int hdr_val_valid(const char* p, size_t len)
{
    if (len == 0)
        return 1;
    if (!p)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == 0u || c == '\r' || c == '\n')
            return 0;
    }
    return 1;
}

static natsk_err_t measure_headers(const natsk_hdr_t* hdrs, size_t nhdrs, size_t* out_len)
{
    size_t total = 12u;

    if (nhdrs > 0 && !hdrs)
        return NATSK_ERR_INVAL;
    for (size_t i = 0; i < nhdrs; i++) {
        if (!hdr_key_valid(hdrs[i].key.p, hdrs[i].key.len))
            return NATSK_ERR_INVAL;
        if (!hdr_val_valid(hdrs[i].val.p, hdrs[i].val.len))
            return NATSK_ERR_INVAL;
        size_t klen = hdrs[i].key.len;
        size_t vlen = hdrs[i].val.len;
        if (klen > SIZE_MAX - 4u || vlen > SIZE_MAX - (klen + 4u))
            return NATSK_ERR_OVERFLOW;
        size_t line = klen + vlen + 4u;
        if (line > SIZE_MAX - total)
            return NATSK_ERR_OVERFLOW;
        total += line;
    }
    *out_len = total;
    return NATSK_OK;
}

static void write_headers_unchecked(natsk_buf_t* out, const natsk_hdr_t* hdrs, size_t nhdrs)
{
    uint8_t* dst = out->p + out->len;

    memcpy(dst, "NATS/1.0\r\n", 10u);
    dst += 10u;
    for (size_t i = 0; i < nhdrs; i++) {
        size_t klen = hdrs[i].key.len;
        size_t vlen = hdrs[i].val.len;
        memcpy(dst, hdrs[i].key.p, klen);
        dst += klen;
        dst[0] = ':';
        dst[1] = ' ';
        dst += 2u;
        if (vlen > 0) {
            memcpy(dst, hdrs[i].val.p, vlen);
            dst += vlen;
        }
        dst[0] = '\r';
        dst[1] = '\n';
        dst += 2u;
    }
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);
}

natsk_err_t natsk_encode_headers(natsk_buf_t* out, const natsk_hdr_t* hdrs, size_t nhdrs)
{
    size_t total = 0;
    natsk_err_t rc;

    if (!out)
        return NATSK_ERR_INVAL;
    rc = measure_headers(hdrs, nhdrs, &total);
    if (rc != NATSK_OK)
        return rc;
    rc = natsk_buf_reserve(out, total);
    if (rc != NATSK_OK)
        return rc;
    write_headers_unchecked(out, hdrs, nhdrs);
    return NATSK_OK;
}

natsk_err_t natsk_parse_headers(const uint8_t* p, size_t len,
    int* out_status, natsk_str_t* out_desc,
    natsk_hdr_t* out_hdrs, size_t max_hdrs, size_t* out_nhdrs)
{
    size_t pos = 0;
    size_t count = 0;

    if (out_status)
        *out_status = 0;
    if (out_desc) {
        out_desc->p = NULL;
        out_desc->len = 0;
    }
    if (out_nhdrs)
        *out_nhdrs = 0;

    if (!p || len < 12u)
        return NATSK_ERR_PROTO;
    if (memcmp(p, "NATS/1.0", 8u) != 0)
        return NATSK_ERR_PROTO;

    const uint8_t* nl = (const uint8_t*)memchr(p, '\n', len);
    if (!nl || nl == p || nl[-1] != '\r')
        return NATSK_ERR_PROTO;

    size_t first_len = (size_t)(nl - p) - 1u;
    if (first_len > 8u) {
        size_t i = 8u;
        if (p[i] != ' ' && p[i] != '\t')
            return NATSK_ERR_PROTO;
        while (i < first_len && (p[i] == ' ' || p[i] == '\t'))
            i++;
        if (i < first_len) {
            size_t st_start = i;
            while (i < first_len && p[i] != ' ' && p[i] != '\t')
                i++;
            size_t st_len = i - st_start;
            uint64_t code = 0;
            if (st_len != 3u || !parse_u64_strict(p + st_start, st_len, &code))
                return NATSK_ERR_PROTO;
            if (out_status)
                *out_status = (int)code;
            while (i < first_len && (p[i] == ' ' || p[i] == '\t'))
                i++;
            if (i < first_len && out_desc) {
                size_t d_end = first_len;
                while (d_end > i && (p[d_end - 1u] == ' ' || p[d_end - 1u] == '\t'))
                    d_end--;
                out_desc->p = (const char*)(p + i);
                out_desc->len = d_end - i;
            }
        }
    }

    pos = (size_t)(nl - p) + 1u;
    while (pos < len) {
        const uint8_t* lnl = (const uint8_t*)memchr(p + pos, '\n', len - pos);
        if (!lnl || lnl == p + pos || lnl[-1] != '\r')
            return NATSK_ERR_PROTO;

        size_t line_len = (size_t)(lnl - (p + pos)) - 1u;
        if (line_len == 0) {
            pos = (size_t)(lnl - p) + 1u;
            if (pos != len)
                return NATSK_ERR_PROTO;
            if (out_nhdrs)
                *out_nhdrs = count;
            return NATSK_OK;
        }

        const uint8_t* line = p + pos;
        const uint8_t* colon = (const uint8_t*)memchr(line, ':', line_len);
        if (!colon || colon == line)
            return NATSK_ERR_PROTO;

        size_t klen = (size_t)(colon - line);
        for (size_t k = 0; k < klen; k++) {
            if (line[k] == 0u || line[k] == ' ' || line[k] == '\t')
                return NATSK_ERR_PROTO;
        }

        size_t vpos = klen + 1u;
        while (vpos < line_len && (line[vpos] == ' ' || line[vpos] == '\t'))
            vpos++;
        size_t vend = line_len;
        while (vend > vpos && (line[vend - 1u] == ' ' || line[vend - 1u] == '\t'))
            vend--;
        for (size_t v = vpos; v < vend; v++) {
            if (line[v] == 0u)
                return NATSK_ERR_PROTO;
        }

        if (count >= max_hdrs) {
            if (out_nhdrs)
                *out_nhdrs = count;
            return NATSK_ERR_LIMIT;
        }
        if (out_hdrs) {
            out_hdrs[count].key.p = (const char*)line;
            out_hdrs[count].key.len = klen;
            out_hdrs[count].val.p = (const char*)(line + vpos);
            out_hdrs[count].val.len = vend - vpos;
        }
        count++;
        pos = (size_t)(lnl - p) + 1u;
    }

    return NATSK_ERR_PROTO;
}

static size_t split_tokens(const uint8_t* p, size_t len, natsk_str_t* toks, size_t max_toks)
{
    size_t i = 0;
    size_t n = 0;

    while (i < len) {
        while (i < len && (p[i] == ' ' || p[i] == '\t'))
            i++;
        if (i == len)
            break;
        size_t start = i;
        while (i < len && p[i] != ' ' && p[i] != '\t')
            i++;
        if (n < max_toks) {
            toks[n].p = (const char*)(p + start);
            toks[n].len = i - start;
        }
        n++;
    }
    return n;
}

natsk_err_t natsk_parse_frame(const uint8_t* buf, size_t len, size_t max_payload,
    size_t* consumed, natsk_frame_t* out)
{
    size_t max_line = NATSK_MAX_CONTROL_LINE;

    if (!consumed || !out)
        return NATSK_ERR_INVAL;
    *consumed = 0;
    memset(out, 0, sizeof(*out));

    if (len == 0)
        return NATSK_MORE;
    if (!buf)
        return NATSK_ERR_INVAL;

    const uint8_t* nl = (const uint8_t*)memchr(buf, '\n', len);
    if (!nl)
        return (len > max_line) ? NATSK_ERR_LIMIT : NATSK_MORE;
    if ((size_t)(nl - buf) > max_line)
        return NATSK_ERR_LIMIT;
    if (nl == buf || nl[-1] != '\r')
        return NATSK_ERR_PROTO;

    size_t line_len = (size_t)(nl - buf) - 1u;
    size_t line_end = (size_t)(nl - buf) + 1u;
    if (line_len == 0)
        return NATSK_ERR_PROTO;

    size_t op_end = 0;
    while (op_end < line_len && buf[op_end] != ' ' && buf[op_end] != '\t')
        op_end++;

    if (eq_ci(buf, op_end, "PING", 4u)) {
        if (op_end != line_len)
            return NATSK_ERR_PROTO;
        out->op = NATSK_OP_PING;
        *consumed = line_end;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "PONG", 4u)) {
        if (op_end != line_len)
            return NATSK_ERR_PROTO;
        out->op = NATSK_OP_PONG;
        *consumed = line_end;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "+OK", 3u)) {
        if (op_end != line_len)
            return NATSK_ERR_PROTO;
        out->op = NATSK_OP_OK;
        *consumed = line_end;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "-ERR", 4u)) {
        size_t i = op_end;
        while (i < line_len && (buf[i] == ' ' || buf[i] == '\t'))
            i++;
        out->op = NATSK_OP_ERR;
        out->err_msg.p = (const char*)(buf + i);
        out->err_msg.len = line_len - i;
        *consumed = line_end;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "INFO", 4u)) {
        size_t i = op_end;
        if (i == line_len)
            return NATSK_ERR_PROTO;
        while (i < line_len && (buf[i] == ' ' || buf[i] == '\t'))
            i++;
        if (i == line_len)
            return NATSK_ERR_PROTO;
        out->op = NATSK_OP_INFO;
        out->info_json.p = (const char*)(buf + i);
        out->info_json.len = line_len - i;
        *consumed = line_end;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "MSG", 3u)) {
        natsk_str_t toks[5];
        size_t ntok = split_tokens(buf + op_end, line_len - op_end, toks, 5u);
        if (ntok != 3u && ntok != 4u)
            return NATSK_ERR_PROTO;

        natsk_str_t subj = toks[0];
        natsk_str_t sid = toks[1];
        natsk_str_t reply = { NULL, 0 };
        natsk_str_t sz_tok = (ntok == 3u) ? toks[2] : toks[3];
        if (ntok == 4u)
            reply = toks[2];

        if (!natsk_subject_valid(subj.p, subj.len))
            return NATSK_ERR_PROTO;
        if (reply.len > 0 && !natsk_subject_valid(reply.p, reply.len))
            return NATSK_ERR_PROTO;

        uint64_t nbytes = 0;
        if (!parse_u64_strict((const uint8_t*)sz_tok.p, sz_tok.len, &nbytes))
            return NATSK_ERR_PROTO;
        if (nbytes > (uint64_t)SIZE_MAX)
            return NATSK_ERR_OVERFLOW;
        if (max_payload > 0 && (size_t)nbytes > max_payload)
            return NATSK_ERR_LIMIT;

        size_t plen = (size_t)nbytes;
        if (plen > SIZE_MAX - line_end || (line_end + plen) > SIZE_MAX - 2u)
            return NATSK_ERR_OVERFLOW;
        size_t total_needed = line_end + plen + 2u;
        if (len < total_needed)
            return NATSK_MORE;
        if (buf[line_end + plen] != '\r' || buf[line_end + plen + 1u] != '\n')
            return NATSK_ERR_PROTO;

        out->op = NATSK_OP_MSG;
        out->subject = subj;
        out->sid = sid;
        out->reply_to = reply;
        out->payload = buf + line_end;
        out->payload_len = plen;
        *consumed = total_needed;
        return NATSK_OK;
    }

    if (eq_ci(buf, op_end, "HMSG", 4u)) {
        natsk_str_t toks[6];
        size_t ntok = split_tokens(buf + op_end, line_len - op_end, toks, 6u);
        if (ntok != 4u && ntok != 5u)
            return NATSK_ERR_PROTO;

        natsk_str_t subj = toks[0];
        natsk_str_t sid = toks[1];
        natsk_str_t reply = { NULL, 0 };
        natsk_str_t hdr_tok = (ntok == 4u) ? toks[2] : toks[3];
        natsk_str_t tot_tok = (ntok == 4u) ? toks[3] : toks[4];
        if (ntok == 5u)
            reply = toks[2];

        if (!natsk_subject_valid(subj.p, subj.len))
            return NATSK_ERR_PROTO;
        if (reply.len > 0 && !natsk_subject_valid(reply.p, reply.len))
            return NATSK_ERR_PROTO;

        uint64_t hbytes = 0;
        uint64_t tbytes = 0;
        if (!parse_u64_strict((const uint8_t*)hdr_tok.p, hdr_tok.len, &hbytes))
            return NATSK_ERR_PROTO;
        if (!parse_u64_strict((const uint8_t*)tot_tok.p, tot_tok.len, &tbytes))
            return NATSK_ERR_PROTO;
        if (hbytes > tbytes)
            return NATSK_ERR_PROTO;
        if (tbytes > (uint64_t)SIZE_MAX)
            return NATSK_ERR_OVERFLOW;
        if (max_payload > 0 && (size_t)tbytes > max_payload)
            return NATSK_ERR_LIMIT;

        size_t hlen = (size_t)hbytes;
        size_t tlen = (size_t)tbytes;
        if (tlen > SIZE_MAX - line_end || (line_end + tlen) > SIZE_MAX - 2u)
            return NATSK_ERR_OVERFLOW;
        size_t total_needed = line_end + tlen + 2u;
        if (len < total_needed)
            return NATSK_MORE;
        if (buf[line_end + tlen] != '\r' || buf[line_end + tlen + 1u] != '\n')
            return NATSK_ERR_PROTO;

        out->op = NATSK_OP_HMSG;
        out->subject = subj;
        out->sid = sid;
        out->reply_to = reply;
        out->hdr_bytes = buf + line_end;
        out->hdr_len = hlen;
        out->payload = buf + line_end + hlen;
        out->payload_len = tlen - hlen;
        *consumed = total_needed;
        return NATSK_OK;
    }

    return NATSK_ERR_PROTO;
}

static natsk_err_t put_json_escaped(natsk_buf_t* out, const char* s)
{
    static const char hex[] = "0123456789abcdef";
    size_t len = strlen(s);
    natsk_err_t rc;

    rc = natsk_buf_put_bytes(out, "\"", 1u);
    if (rc != NATSK_OK)
        return rc;

    size_t chunk_start = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        const char* esc = NULL;
        char ubuf[6];
        size_t esc_len = 0;

        if (c == '"') {
            esc = "\\\"";
            esc_len = 2u;
        } else if (c == '\\') {
            esc = "\\\\";
            esc_len = 2u;
        } else if (c == '\b') {
            esc = "\\b";
            esc_len = 2u;
        } else if (c == '\f') {
            esc = "\\f";
            esc_len = 2u;
        } else if (c == '\n') {
            esc = "\\n";
            esc_len = 2u;
        } else if (c == '\r') {
            esc = "\\r";
            esc_len = 2u;
        } else if (c == '\t') {
            esc = "\\t";
            esc_len = 2u;
        } else if (c < 0x20u) {
            ubuf[0] = '\\';
            ubuf[1] = 'u';
            ubuf[2] = '0';
            ubuf[3] = '0';
            ubuf[4] = hex[(c >> 4) & 0x0fu];
            ubuf[5] = hex[c & 0x0fu];
            esc = ubuf;
            esc_len = 6u;
        }

        if (esc) {
            if (i > chunk_start) {
                rc = natsk_buf_put_bytes(out, s + chunk_start, i - chunk_start);
                if (rc != NATSK_OK)
                    return rc;
            }
            rc = natsk_buf_put_bytes(out, esc, esc_len);
            if (rc != NATSK_OK)
                return rc;
            chunk_start = i + 1u;
        }
    }

    if (len > chunk_start) {
        rc = natsk_buf_put_bytes(out, s + chunk_start, len - chunk_start);
        if (rc != NATSK_OK)
            return rc;
    }
    return natsk_buf_put_bytes(out, "\"", 1u);
}

static natsk_err_t put_json_bool(natsk_buf_t* out, const char* key, int val, int* first)
{
    natsk_err_t rc;

    if (!*first) {
        rc = natsk_buf_put_bytes(out, ",", 1u);
        if (rc != NATSK_OK)
            return rc;
    }
    *first = 0;
    rc = natsk_buf_put_bytes(out, "\"", 1u);
    if (rc != NATSK_OK)
        return rc;
    rc = natsk_buf_put_cstr(out, key);
    if (rc != NATSK_OK)
        return rc;
    return natsk_buf_put_cstr(out, val ? "\":true" : "\":false");
}

static natsk_err_t put_json_str_opt(natsk_buf_t* out, const char* key, const char* val, int* first)
{
    natsk_err_t rc;

    if (!val)
        return NATSK_OK;
    if (!*first) {
        rc = natsk_buf_put_bytes(out, ",", 1u);
        if (rc != NATSK_OK)
            return rc;
    }
    *first = 0;
    rc = natsk_buf_put_bytes(out, "\"", 1u);
    if (rc != NATSK_OK)
        return rc;
    rc = natsk_buf_put_cstr(out, key);
    if (rc != NATSK_OK)
        return rc;
    rc = natsk_buf_put_bytes(out, "\":", 2u);
    if (rc != NATSK_OK)
        return rc;
    return put_json_escaped(out, val);
}

natsk_err_t natsk_encode_connect(natsk_buf_t* out, const natsk_connect_opts_t* opts)
{
    size_t saved;
    int first = 1;
    int proto;
    const char* lang;
    const char* version;
    natsk_err_t rc;

    if (!out || !opts)
        return NATSK_ERR_INVAL;

    saved = out->len;
    proto = opts->protocol > 0 ? opts->protocol : 1;
    lang = opts->lang ? opts->lang : "dynajs";
    version = opts->version ? opts->version : "1.0.0";

    {
        const char* strs[9] = {
            lang,
            version,
            opts->name,
            opts->auth_token,
            opts->user,
            opts->pass,
            opts->jwt,
            opts->sig,
            opts->nkey,
        };
        size_t slen_sum = 0;
        for (size_t i = 0; i < 9u; i++) {
            if (strs[i]) {
                size_t l = strlen(strs[i]);
                if (l > SIZE_MAX - slen_sum)
                    return NATSK_ERR_OVERFLOW;
                slen_sum += l;
            }
        }
        if (slen_sum > (SIZE_MAX - 320u) / 6u)
            return NATSK_ERR_OVERFLOW;
        rc = natsk_buf_reserve(out, 320u + 6u * slen_sum);
        if (rc != NATSK_OK)
            return rc;
    }

    rc = natsk_buf_put_cstr(out, "CONNECT {");
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "verbose", opts->verbose, &first);
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "pedantic", opts->pedantic, &first);
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "tls_required", opts->tls_required, &first);
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "headers", opts->headers, &first);
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "no_responders", opts->no_responders, &first);
    if (rc == NATSK_OK)
        rc = put_json_bool(out, "echo", opts->echo, &first);
    if (rc == NATSK_OK) {
        rc = natsk_buf_put_cstr(out, ",\"protocol\":");
        if (rc == NATSK_OK)
            rc = natsk_buf_put_u64(out, (uint64_t)proto);
    }
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "lang", lang, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "version", version, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "name", opts->name, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "auth_token", opts->auth_token, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "user", opts->user, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "pass", opts->pass, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "jwt", opts->jwt, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "sig", opts->sig, &first);
    if (rc == NATSK_OK)
        rc = put_json_str_opt(out, "nkey", opts->nkey, &first);
    if (rc == NATSK_OK)
        rc = natsk_buf_put_bytes(out, "}\r\n", 3u);

    if (rc != NATSK_OK)
        out->len = saved;
    return rc;
}

natsk_err_t natsk_encode_pub(natsk_buf_t* out,
    const char* subj, size_t slen,
    const char* reply, size_t rlen,
    const uint8_t* payload, size_t plen)
{
    char len_buf[24];
    size_t len_n;
    size_t extra;
    natsk_err_t rc;

    if (!out || !natsk_subject_valid(subj, slen))
        return NATSK_ERR_INVAL;
    if (rlen > 0 && !natsk_subject_valid(reply, rlen))
        return NATSK_ERR_INVAL;
    if (plen > 0 && !payload)
        return NATSK_ERR_INVAL;

    len_n = fmt_u64((uint64_t)plen, len_buf);
    extra = 4u + (rlen > 0 ? 1u : 0u) + 1u + len_n + 4u;
    if (slen > SIZE_MAX - extra)
        return NATSK_ERR_OVERFLOW;
    extra += slen;
    if (rlen > SIZE_MAX - extra)
        return NATSK_ERR_OVERFLOW;
    extra += rlen;
    if (plen > SIZE_MAX - extra)
        return NATSK_ERR_OVERFLOW;
    extra += plen;

    rc = natsk_buf_reserve(out, extra);
    if (rc != NATSK_OK)
        return rc;

    uint8_t* dst = out->p + out->len;
    memcpy(dst, "PUB ", 4u);
    dst += 4u;
    memcpy(dst, subj, slen);
    dst += slen;
    if (rlen > 0) {
        *dst++ = ' ';
        memcpy(dst, reply, rlen);
        dst += rlen;
    }
    *dst++ = ' ';
    memcpy(dst, len_buf, len_n);
    dst += len_n;
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    if (plen > 0) {
        memcpy(dst, payload, plen);
        dst += plen;
    }
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);
    return NATSK_OK;
}

natsk_err_t natsk_encode_hpub(natsk_buf_t* out,
    const char* subj, size_t slen,
    const char* reply, size_t rlen,
    const natsk_hdr_t* hdrs, size_t nhdrs,
    const uint8_t* payload, size_t plen)
{
    size_t hdr_len = 0;
    size_t total_len;
    char hbuf[24];
    char tbuf[24];
    size_t hn;
    size_t tn;
    size_t prefix;
    natsk_err_t rc;

    if (!out || !natsk_subject_valid(subj, slen))
        return NATSK_ERR_INVAL;
    if (rlen > 0 && !natsk_subject_valid(reply, rlen))
        return NATSK_ERR_INVAL;
    if (plen > 0 && !payload)
        return NATSK_ERR_INVAL;

    rc = measure_headers(hdrs, nhdrs, &hdr_len);
    if (rc != NATSK_OK)
        return rc;
    if (plen > SIZE_MAX - hdr_len)
        return NATSK_ERR_OVERFLOW;
    total_len = hdr_len + plen;

    hn = fmt_u64((uint64_t)hdr_len, hbuf);
    tn = fmt_u64((uint64_t)total_len, tbuf);
    prefix = 5u + (rlen > 0 ? 1u : 0u) + 1u + hn + 1u + tn + 4u;
    if (slen > SIZE_MAX - prefix)
        return NATSK_ERR_OVERFLOW;
    prefix += slen;
    if (rlen > SIZE_MAX - prefix)
        return NATSK_ERR_OVERFLOW;
    prefix += rlen;
    if (total_len > SIZE_MAX - prefix)
        return NATSK_ERR_OVERFLOW;

    rc = natsk_buf_reserve(out, prefix + total_len);
    if (rc != NATSK_OK)
        return rc;

    uint8_t* dst = out->p + out->len;
    memcpy(dst, "HPUB ", 5u);
    dst += 5u;
    memcpy(dst, subj, slen);
    dst += slen;
    if (rlen > 0) {
        *dst++ = ' ';
        memcpy(dst, reply, rlen);
        dst += rlen;
    }
    *dst++ = ' ';
    memcpy(dst, hbuf, hn);
    dst += hn;
    *dst++ = ' ';
    memcpy(dst, tbuf, tn);
    dst += tn;
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);

    write_headers_unchecked(out, hdrs, nhdrs);

    dst = out->p + out->len;
    if (plen > 0) {
        memcpy(dst, payload, plen);
        dst += plen;
    }
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);
    return NATSK_OK;
}

natsk_err_t natsk_encode_sub(natsk_buf_t* out,
    const char* pat, size_t plen,
    const char* queue, size_t qlen,
    uint64_t sid)
{
    char sid_buf[24];
    size_t sid_n;
    size_t extra;
    natsk_err_t rc;

    if (!out || !natsk_pattern_valid(pat, plen))
        return NATSK_ERR_INVAL;
    if (qlen > 0 && !queue_valid(queue, qlen))
        return NATSK_ERR_INVAL;

    sid_n = fmt_u64(sid, sid_buf);
    extra = 4u + (qlen > 0 ? 1u : 0u) + 1u + sid_n + 2u;
    if (plen > SIZE_MAX - extra)
        return NATSK_ERR_OVERFLOW;
    extra += plen;
    if (qlen > SIZE_MAX - extra)
        return NATSK_ERR_OVERFLOW;
    extra += qlen;

    rc = natsk_buf_reserve(out, extra);
    if (rc != NATSK_OK)
        return rc;

    uint8_t* dst = out->p + out->len;
    memcpy(dst, "SUB ", 4u);
    dst += 4u;
    memcpy(dst, pat, plen);
    dst += plen;
    if (qlen > 0) {
        *dst++ = ' ';
        memcpy(dst, queue, qlen);
        dst += qlen;
    }
    *dst++ = ' ';
    memcpy(dst, sid_buf, sid_n);
    dst += sid_n;
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);
    return NATSK_OK;
}

natsk_err_t natsk_encode_unsub(natsk_buf_t* out, uint64_t sid, uint64_t max_msgs)
{
    char sid_buf[24];
    char max_buf[24];
    size_t sid_n;
    size_t max_n = 0;
    size_t extra;
    natsk_err_t rc;

    if (!out)
        return NATSK_ERR_INVAL;

    sid_n = fmt_u64(sid, sid_buf);
    if (max_msgs > 0)
        max_n = fmt_u64(max_msgs, max_buf);
    extra = 6u + sid_n + (max_msgs > 0 ? (1u + max_n) : 0u) + 2u;

    rc = natsk_buf_reserve(out, extra);
    if (rc != NATSK_OK)
        return rc;

    uint8_t* dst = out->p + out->len;
    memcpy(dst, "UNSUB ", 6u);
    dst += 6u;
    memcpy(dst, sid_buf, sid_n);
    dst += sid_n;
    if (max_msgs > 0) {
        *dst++ = ' ';
        memcpy(dst, max_buf, max_n);
        dst += max_n;
    }
    dst[0] = '\r';
    dst[1] = '\n';
    dst += 2u;
    out->len = (size_t)(dst - out->p);
    return NATSK_OK;
}

natsk_err_t natsk_encode_ping(natsk_buf_t* out)
{
    if (!out)
        return NATSK_ERR_INVAL;
    return natsk_buf_put_bytes(out, "PING\r\n", 6u);
}

natsk_err_t natsk_encode_pong(natsk_buf_t* out)
{
    if (!out)
        return NATSK_ERR_INVAL;
    return natsk_buf_put_bytes(out, "PONG\r\n", 6u);
}
