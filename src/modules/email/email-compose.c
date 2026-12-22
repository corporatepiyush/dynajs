#include "email-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

#define MAX_LINE 998

int email_random(void* buf, size_t n)
{
#ifdef __APPLE__
    arc4random_buf(buf, n);
    return 0;
#else
    int fd;
    size_t got = 0;
    uint8_t* p = buf;
    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        if (r <= 0) {
            close(fd);
            return -1;
        }
        got += (size_t)r;
    }
    close(fd);
    return 0;
#endif
}

int email_message_id(const uint8_t* domain, size_t dlen, EBuf* out)
{
    static const char hx[] = "0123456789abcdef";
    uint8_t r[12];
    char t[40];
    size_t i;
    if (email_random(r, sizeof r))
        return -1;
    for (i = 0; i < sizeof r; i++) {
        t[2 * i] = hx[r[i] >> 4];
        t[2 * i + 1] = hx[r[i] & 15];
    }
    t[2 * sizeof r] = 0;
    if (eb_putc(out, '<') || eb_puts(out, t) || eb_putc(out, '@') || eb_put(out, domain, dlen) || eb_putc(out, '>'))
        return -1;
    return 0;
}

static int has_high(const uint8_t* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] >= 0x80)
            return 1;
    return 0;
}

// Appends "Name: value" folded at spaces outside quotes to `width`; an unbreakable run may run on up to 998.
static int emit_folded(EBuf* out, const char* name, const uint8_t* v, size_t vn, size_t width, EmailErr* err)
{
    size_t col = strlen(name) + 2, i = 0, last_break = 0;
    int inq = 0;
    if (eb_puts(out, name) || eb_puts(out, ": "))
        return -1;
    last_break = 0;
    while (i < vn) {
        // Take the next word (up to a space outside quotes).
        size_t st = i;
        while (i < vn && (inq || v[i] != ' ')) {
            if (v[i] == '\\' && inq && i + 1 < vn)
                i++;
            else if (v[i] == '"')
                inq = !inq;
            i++;
        }
        if (col + (i - st) > width && col > strlen(name) + 2 && last_break) {
            if (eb_puts(out, "\r\n "))
                return -1;
            col = 1;
        } else if (last_break && st > 0) {
            if (eb_putc(out, ' '))
                return -1;
            col++;
        }
        if (col + (i - st) > MAX_LINE) {
            ee_set(err, ER_HEADER, st, "a header line is longer than 998 bytes");
            return -1;
        }
        if (eb_put(out, v + st, i - st))
            return -1;
        col += i - st;
        last_break = 1;
        while (i < vn && v[i] == ' ' && !inq)
            i++;
    }
    return eb_puts(out, "\r\n");
}

static int check_value(const uint8_t* v, size_t n, const char* what, EmailErr* err)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (v[i] == 0 || v[i] == '\r' || v[i] == '\n') {
            char m[80];
            snprintf(m, sizeof m, "%s contains a CR, LF or NUL", what);
            ee_set(err, ER_HEADER, i, m);
            return -1;
        }
    }
    return 0;
}

// An unstructured value: RFC 2047 words when it holds non-ASCII text and utf8 is off.
static int emit_unstructured(EBuf* out, const char* name, const uint8_t* v, size_t n, const ComposeOpts* o, EmailErr* err)
{
    EBuf enc;
    int rc;
    if (check_value(v, n, name, err))
        return -1;
    if (!has_high(v, n) || o->utf8_headers)
        return emit_folded(out, name, v, n, o->line_len, err);
    eb_init(&enc, n * 8 + 64);
    if (encode_words(v, n, words_prefer_b(v, n), &enc)) {
        eb_free(&enc);
        ee_set(err, ER_LIMIT, 0, "a header is too large");
        return -1;
    }
    rc = emit_folded(out, name, enc.p, enc.n, o->line_len, err);
    eb_free(&enc);
    return rc;
}

static int emit_addrs(EBuf* out, const char* name, const EAddrList* l, const ComposeOpts* o, EmailErr* err)
{
    EBuf v;
    size_t i;
    int rc;
    if (!l->n)
        return 0;
    eb_init(&v, 1 << 20);
    for (i = 0; i < l->n; i++) {
        if ((i && eb_puts(&v, ", ")) || format_mailbox(&l->v[i], o->utf8_headers, &v, err)) {
            if (err->rc == ER_OK)
                ee_set(err, ER_LIMIT, 0, "an address header is too large");
            eb_free(&v);
            return -1;
        }
    }
    rc = emit_folded(out, name, v.p, v.n, o->line_len, err);
    eb_free(&v);
    return rc;
}

// Header parameters: a quoted value, plus an RFC 2231 extended copy when the text is not plain ASCII.
static int put_param(EBuf* out, const char* key, const uint8_t* v, size_t n)
{
    size_t i;
    int plain = 1;
    for (i = 0; i < n; i++)
        if (v[i] >= 0x80 || v[i] < ' ' || v[i] == 0x7f)
            plain = 0;
    if (eb_puts(out, "; ") || eb_puts(out, key) || eb_puts(out, "=\""))
        return -1;
    for (i = 0; i < n; i++) {
        uint8_t c = v[i] >= 0x80 || v[i] < ' ' || v[i] == 0x7f ? '_' : v[i];
        if ((c == '"' || c == '\\') && eb_putc(out, '\\'))
            return -1;
        if (eb_putc(out, c))
            return -1;
    }
    if (eb_putc(out, '"'))
        return -1;
    if (!plain) {
        static const char hx[] = "0123456789ABCDEF";
        if (eb_puts(out, ";\r\n ") || eb_puts(out, key) || eb_puts(out, "*=UTF-8''"))
            return -1;
        for (i = 0; i < n; i++) {
            uint8_t c = v[i];
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_' || c == '~') {
                if (eb_putc(out, c))
                    return -1;
            } else {
                char t[3] = { '%', hx[c >> 4], hx[c & 15] };
                if (eb_put(out, t, 3))
                    return -1;
            }
        }
    }
    return 0;
}

// Text with CRLF line ends, and whether it fits 7bit (ASCII, no NUL, no line over 998).
static int normalize_text(const uint8_t* s, size_t n, EBuf* out, int* seven)
{
    size_t i = 0, line = 0;
    *seven = 1;
    eb_reserve(out, n + 64);
    while (i < n) {
        size_t run = i;
        while (i < n) {
            uint8_t c = s[i];
            if (c == '\r' || c == '\n')
                break;
            if (c >= 0x80 || c == 0)
                *seven = 0;
            i++;
        }
        if (i > run) {
            line += i - run;
            if (line > MAX_LINE)
                *seven = 0;
            if (eb_put(out, s + run, i - run))
                return -1;
        }
        if (i < n) {
            if (s[i] == '\r' && i + 1 < n && s[i + 1] == '\n')
                i += 2;
            else
                i++;
            if (eb_put(out, "\r\n", 2))
                return -1;
            line = 0;
        }
    }
    return 0;
}

typedef struct {
    EBuf head, body;
} Ent;

static void ent_init(Ent* e)
{
    eb_init(&e->head, 1 << 20);
    eb_init(&e->body, (size_t)1 << 30);
}

static void ent_free(Ent* e)
{
    eb_free(&e->head);
    eb_free(&e->body);
}

static int text_ent(Ent* e, const char* subtype, const uint8_t* s, size_t n, EmailErr* err)
{
    EBuf norm;
    int seven, rc = -1;
    eb_init(&norm, (size_t)1 << 30);
    if (normalize_text(s, n, &norm, &seven)) {
        ee_set(err, ER_LIMIT, 0, "the body is too large");
        goto out;
    }
    if (eb_puts(&e->head, "Content-Type: text/") || eb_puts(&e->head, subtype) || eb_puts(&e->head, "; charset=utf-8\r\n"))
        goto out;
    if (seven) {
        if (eb_puts(&e->head, "Content-Transfer-Encoding: 7bit\r\n"))
            goto out;
        eb_free(&e->body);
        e->body = norm;
        memset(&norm, 0, sizeof norm);
    } else {
        if (eb_puts(&e->head, "Content-Transfer-Encoding: quoted-printable\r\n")
            || qp_encode(norm.p ? norm.p : (const uint8_t*)"", norm.n, 0, 76, &e->body)) {
            ee_set(err, ER_LIMIT, 0, "the body is too large");
            goto out;
        }
    }
    if (e->body.n && e->body.p[e->body.n - 1] != '\n' && eb_put(&e->body, "\r\n", 2))
        goto out;
    rc = 0;
out:
    eb_free(&norm);
    return rc;
}

static int att_ent(Ent* e, const CAtt* a, EmailErr* err)
{
    int enc = a->enc ? a->enc : 1;
    const uint8_t* d = a->data ? a->data : (const uint8_t*)"";
    if (eb_puts(&e->head, "Content-Type: ") || eb_puts(&e->head, a->ctype))
        return -1;
    if (a->fnlen && put_param(&e->head, "name", a->filename, a->fnlen))
        return -1;
    if (eb_puts(&e->head, "\r\nContent-Disposition: ") || eb_puts(&e->head, a->inline_disp ? "inline" : "attachment"))
        return -1;
    if (a->fnlen && put_param(&e->head, "filename", a->filename, a->fnlen))
        return -1;
    if (eb_puts(&e->head, "\r\n"))
        return -1;
    if (a->cidlen && (eb_puts(&e->head, "Content-ID: <") || eb_put(&e->head, a->cid, a->cidlen) || eb_puts(&e->head, ">\r\n")))
        return -1;
    if (enc == 1) {
        if (eb_puts(&e->head, "Content-Transfer-Encoding: base64\r\n") || b64_encode_lines(d, a->dlen, 76, &e->body)) {
            ee_set(err, ER_LIMIT, 0, "the attachment is too large");
            return -1;
        }
    } else if (enc == 2) {
        if (eb_puts(&e->head, "Content-Transfer-Encoding: quoted-printable\r\n") || qp_encode(d, a->dlen, 0, 76, &e->body)) {
            ee_set(err, ER_LIMIT, 0, "the attachment is too large");
            return -1;
        }
        if (a->dlen && eb_put(&e->body, "\r\n", 2))
            return -1;
    } else {
        const char* nm = enc == 3 ? "7bit" : enc == 4 ? "8bit" : "binary";
        size_t i;
        for (i = 0; i < a->dlen; i++) {
            if (d[i] == 0 || (enc == 3 && d[i] >= 0x80)) {
                ee_set(err, ER_ENCODING, i, "the content does not fit the chosen transfer encoding");
                return -1;
            }
        }
        if (eb_puts(&e->head, "Content-Transfer-Encoding: ") || eb_puts(&e->head, nm) || eb_puts(&e->head, "\r\n")
            || eb_put(&e->body, d, a->dlen) || eb_put(&e->body, "\r\n", 2))
            return -1;
    }
    return 0;
}

static int make_boundary(const ComposeOpts* o, int salt, char out[80])
{
    static const char al[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint8_t r[24];
    size_t i, k = 0;
    const char* pre = o->boundary_prefix ? o->boundary_prefix : "";
    (void)salt;
    if (email_random(r, sizeof r))
        return -1;
    while (pre[k] && k < 40) {
        out[k] = pre[k];
        k++;
    }
    out[k++] = '=';
    out[k++] = '_';
    for (i = 0; i < sizeof r; i++)
        out[k++] = al[r[i] % 62];
    out[k] = 0;
    return 0;
}

static int buf_has_bnd(const uint8_t* p, size_t n, const char* bnd, size_t bl)
{
    size_t pos = 0;
    if (!p || n < bl + 2)
        return 0;
    while (pos + bl + 2 <= n) {
        const uint8_t* hit = memchr(p + pos, '-', n - pos - bl - 1);
        size_t off;
        if (!hit)
            return 0;
        off = (size_t)(hit - p);
        if (p[off + 1] == '-' && memcmp(p + off + 2, bnd, bl) == 0)
            return 1;
        pos = off + 1;
    }
    return 0;
}

// Wraps entities directly into a multipart body without intermediate serialization buffers.
static int ent_multipart(Ent* out, const char* subtype, const Ent* kids, size_t nk, const ComposeOpts* o, EmailErr* err)
{
    char bnd[80];
    int attempt, clash = 0;
    size_t i, bl = 0, total = 0;
    for (attempt = 0; attempt < 8; attempt++) {
        if (make_boundary(o, attempt, bnd)) {
            ee_set(err, ER_NOMEM, 0, "no random bytes for a boundary");
            return -1;
        }
        bl = strlen(bnd);
        clash = 0;
        for (i = 0; i < nk && !clash; i++) {
            if (buf_has_bnd(kids[i].head.p, kids[i].head.n, bnd, bl) || buf_has_bnd(kids[i].body.p, kids[i].body.n, bnd, bl))
                clash = 1;
        }
        if (!clash)
            break;
    }
    if (clash) {
        ee_set(err, ER_NOMEM, 0, "no free boundary");
        return -1;
    }
    if (eb_puts(&out->head, "Content-Type: multipart/") || eb_puts(&out->head, subtype) || eb_puts(&out->head, "; boundary=\"") || eb_puts(&out->head, bnd)
        || eb_puts(&out->head, "\"\r\n"))
        goto limit;
    total = bl + 6;
    for (i = 0; i < nk; i++)
        total += bl + 8 + kids[i].head.n + kids[i].body.n;
    eb_reserve(&out->body, total);
    for (i = 0; i < nk; i++) {
        if (eb_put(&out->body, "--", 2) || eb_put(&out->body, bnd, bl) || eb_put(&out->body, "\r\n", 2) || eb_put(&out->body, kids[i].head.p, kids[i].head.n)
            || eb_put(&out->body, "\r\n", 2) || eb_put(&out->body, kids[i].body.p, kids[i].body.n) || eb_put(&out->body, "\r\n", 2))
            goto limit;
    }
    if (eb_put(&out->body, "--", 2) || eb_put(&out->body, bnd, bl) || eb_put(&out->body, "--\r\n", 4))
        goto limit;
    return 0;
limit:
    ee_set(err, ER_LIMIT, 0, "the message is too large");
    return -1;
}

static int is_related_att(const ComposeIn* in, size_t i)
{
    return in->atts[i].inline_disp && in->atts[i].cidlen && in->has_html;
}

// The message's content entity: alternative text and html, inline images related to it, attachments around it.
static int build_body(const ComposeIn* in, const ComposeOpts* o, Ent* result, EmailErr* err)
{
    Ent cur, *kids = NULL;
    size_t i, nrel = 0, nmix = 0, k;
    int rc = -1;
    ent_init(&cur);
    if (in->has_text && in->has_html) {
        Ent pair[2];
        ent_init(&pair[0]);
        ent_init(&pair[1]);
        if (text_ent(&pair[0], "plain", in->text, in->text_len, err) || text_ent(&pair[1], "html", in->html, in->html_len, err)
            || ent_multipart(&cur, "alternative", pair, 2, o, err)) {
            ent_free(&pair[0]);
            ent_free(&pair[1]);
            goto out;
        }
        ent_free(&pair[0]);
        ent_free(&pair[1]);
    } else if (in->has_html) {
        if (text_ent(&cur, "html", in->html, in->html_len, err))
            goto out;
    } else if (text_ent(&cur, "plain", in->has_text ? in->text : (const uint8_t*)"", in->has_text ? in->text_len : 0, err))
        goto out;
    for (i = 0; i < in->natt; i++) {
        if (is_related_att(in, i))
            nrel++;
        else
            nmix++;
    }
    kids = calloc(nrel + nmix + 1, sizeof *kids);
    if (!kids) {
        ee_set(err, ER_NOMEM, 0, "out of memory");
        goto out;
    }
    if (nrel) {
        Ent rel;
        k = 0;
        ent_init(&kids[k++]);
        kids[0] = cur;
        memset(&cur, 0, sizeof cur);
        for (i = 0; i < in->natt; i++) {
            if (!is_related_att(in, i))
                continue;
            ent_init(&kids[k]);
            if (att_ent(&kids[k], &in->atts[i], err)) {
                k++;
                goto free_kids;
            }
            k++;
        }
        ent_init(&rel);
        if (ent_multipart(&rel, "related", kids, k, o, err)) {
            ent_free(&rel);
            goto free_kids;
        }
        for (i = 0; i < k; i++)
            ent_free(&kids[i]);
        cur = rel;
    }
    if (nmix) {
        Ent mix;
        k = 0;
        kids[k++] = cur;
        memset(&cur, 0, sizeof cur);
        for (i = 0; i < in->natt; i++) {
            if (is_related_att(in, i))
                continue;
            ent_init(&kids[k]);
            if (att_ent(&kids[k], &in->atts[i], err)) {
                k++;
                goto free_kids;
            }
            k++;
        }
        ent_init(&mix);
        if (ent_multipart(&mix, "mixed", kids, k, o, err)) {
            ent_free(&mix);
            goto free_kids;
        }
        for (i = 0; i < k; i++)
            ent_free(&kids[i]);
        cur = mix;
    }
    *result = cur;
    memset(&cur, 0, sizeof cur);
    rc = 0;
    goto out;
free_kids:
    for (i = 0; i < k; i++)
        ent_free(&kids[i]);
out:
    free(kids);
    ent_free(&cur);
    return rc;
}

int email_compose(const ComposeIn* in, const ComposeOpts* o, EBuf* out, EmailErr* err)
{
    Ent ent;
    EBuf gen;
    char dbuf[40];
    size_t i;
    int rc = -1;
    memset(&ent, 0, sizeof ent);
    eb_init(&gen, 1 << 12);
    if (!in->from.n) {
        ee_set(err, ER_HEADER, 0, "from is required");
        goto out;
    }
    format_date(in->has_date ? in->date_ms : (double)time(NULL) * 1000.0, dbuf);
    if (emit_folded(out, "Date", (const uint8_t*)dbuf, strlen(dbuf), o->line_len, err) || emit_addrs(out, "From", &in->from, o, err)
        || emit_addrs(out, "To", &in->to, o, err) || emit_addrs(out, "Cc", &in->cc, o, err) || emit_addrs(out, "Reply-To", &in->reply_to, o, err))
        goto out;
    if (in->subject && emit_unstructured(out, "Subject", in->subject, in->subject_len, o, err))
        goto out;
    if (in->message_id) {
        if (check_value(in->message_id, in->mid_len, "messageId", err))
            goto out;
        if (in->mid_len && in->message_id[0] == '<') {
            if (emit_folded(out, "Message-ID", in->message_id, in->mid_len, o->line_len, err))
                goto out;
        } else if (eb_putc(&gen, '<') || eb_put(&gen, in->message_id, in->mid_len) || eb_putc(&gen, '>')
            || emit_folded(out, "Message-ID", gen.p, gen.n, o->line_len, err))
            goto out;
    } else {
        const EAddr* f = &in->from.v[0];
        const uint8_t* at = memchr(f->addr, '@', f->addr_len);
        if (email_message_id(at ? at + 1 : (const uint8_t*)"localhost", at ? f->addr_len - (size_t)(at - f->addr) - 1 : 9, &gen)
            || emit_folded(out, "Message-ID", gen.p, gen.n, o->line_len, err)) {
            if (err->rc == ER_OK)
                ee_set(err, ER_NOMEM, 0, "no random bytes for a Message-ID");
            goto out;
        }
    }
    if (in->in_reply_to) {
        if (check_value(in->in_reply_to, in->irt_len, "inReplyTo", err) || emit_folded(out, "In-Reply-To", in->in_reply_to, in->irt_len, o->line_len, err))
            goto out;
    }
    if (in->nrefs) {
        EBuf r;
        eb_init(&r, 1 << 20);
        for (i = 0; i < in->nrefs; i++) {
            if (check_value(in->refs[i], in->refs_len[i], "references", err) || (i && eb_putc(&r, ' ')) || eb_put(&r, in->refs[i], in->refs_len[i])) {
                if (err->rc == ER_OK)
                    ee_set(err, ER_LIMIT, 0, "references is too large");
                eb_free(&r);
                goto out;
            }
        }
        if (emit_folded(out, "References", r.p, r.n, o->line_len, err)) {
            eb_free(&r);
            goto out;
        }
        eb_free(&r);
    }
    for (i = 0; i < in->nextra; i++) {
        char nm[80];
        size_t nl = in->extra[i].nlen < sizeof nm - 1 ? in->extra[i].nlen : sizeof nm - 1;
        memcpy(nm, in->extra[i].name, nl);
        nm[nl] = 0;
        if (emit_unstructured(out, nm, in->extra[i].val, in->extra[i].vlen, o, err))
            goto out;
    }
    if (build_body(in, o, &ent, err))
        goto out;
    eb_reserve(out, 21 + ent.head.n + ent.body.n);
    if (eb_puts(out, "MIME-Version: 1.0\r\n") || eb_put(out, ent.head.p, ent.head.n) || eb_puts(out, "\r\n") || eb_put(out, ent.body.p, ent.body.n)) {
        ee_set(err, ER_LIMIT, 0, "the message is too large");
        goto out;
    }
    rc = 0;
out:
    ent_free(&ent);
    eb_free(&gen);
    return rc;
}
