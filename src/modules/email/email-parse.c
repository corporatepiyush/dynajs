#include "email-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// ---- arena: bump slabs for small allocs, direct blocks and adopted buffers for large ones ----

#define A_SLAB_SIZE 8192

typedef struct ASlab {
    struct ASlab* next;
    size_t used;
    uint8_t data[A_SLAB_SIZE];
} ASlab;

typedef struct ABlk {
    struct ABlk* next;
    size_t pad;
} ABlk;

typedef struct AOwned {
    struct AOwned* next;
    void* ptr;
} AOwned;

typedef struct {
    ASlab* slabs;
    ABlk* head;
    AOwned* owned;
} Arena;

static void* a_alloc(Arena* a, size_t n)
{
    size_t need;
    if (n > SIZE_MAX - sizeof(ABlk) - 16)
        return NULL;
    need = (n + 1 + 7) & ~(size_t)7;
    if (need <= 2048) {
        ASlab* s = a->slabs;
        if (!s || A_SLAB_SIZE - s->used < need) {
            s = calloc(1, sizeof *s);
            if (!s)
                return NULL;
            s->next = a->slabs;
            a->slabs = s;
        }
        {
            void* p = s->data + s->used;
            s->used += need;
            return p;
        }
    }
    {
        ABlk* b = calloc(1, sizeof *b + n + 1);
        if (!b)
            return NULL;
        b->next = a->head;
        a->head = b;
        return b + 1;
    }
}

static uint8_t* a_dup(Arena* a, const void* p, size_t n)
{
    uint8_t* d = a_alloc(a, n);
    if (d && n)
        memcpy(d, p, n);
    return d;
}

// Transfers ownership of an EBuf's heap allocation into the arena without copying its bytes.
static uint8_t* a_adopt(Arena* a, EBuf* eb, size_t* out_len)
{
    AOwned* o;
    uint8_t* p;
    *out_len = eb->n;
    if (!eb->p || eb->n == 0) {
        eb_free(eb);
        return a_dup(a, "", 0);
    }
    o = a_alloc(a, sizeof *o);
    if (!o) {
        eb_free(eb);
        return NULL;
    }
    p = eb->p;
    p[eb->n] = 0;
    o->ptr = p;
    o->next = a->owned;
    a->owned = o;
    eb->p = NULL;
    eb->n = eb->cap = 0;
    return p;
}

void email_arena_free(void* arena)
{
    Arena* a = arena;
    ASlab* s;
    ABlk* b;
    AOwned* o;
    if (!a)
        return;
    for (o = a->owned; o; o = o->next)
        free(o->ptr);
    for (b = a->head; b;) {
        ABlk* nx = b->next;
        free(b);
        b = nx;
    }
    for (s = a->slabs; s;) {
        ASlab* nx = s->next;
        free(s);
        s = nx;
    }
    free(a);
}

typedef struct {
    const EParseOpts* o;
    EParse* P;
    Arena* A;
    EmailErr* err;
    int top_done;
} PCtx;

static int set_nomem(PCtx* c)
{
    ee_set(c->err, ER_NOMEM, 0, "out of memory");
    return -1;
}

static int c_anom(PCtx* c, EAnomCode code, const char* header, const char* part, const char* msg)
{
    EAnom* a;
    if (c->o->strict) {
        ee_set(c->err, ER_ANOMALY, 0, msg);
        return -1;
    }
    if (c->P->nanoms >= 256)
        return 0;
    if (ec_grow((void**)&c->P->anoms, c->P->nanoms, sizeof *c->P->anoms))
        return set_nomem(c);
    a = &c->P->anoms[c->P->nanoms++];
    memset(a, 0, sizeof *a);
    a->code = code;
    if (header)
        snprintf(a->header, sizeof a->header, "%s", header);
    if (part)
        snprintf(a->part, sizeof a->part, "%s", part);
    snprintf(a->msg, sizeof a->msg, "%s", msg);
    return 0;
}

const char* anom_code_name(EAnomCode c)
{
    static const char* const n[] = { "DUPLICATE_SINGLETON_HEADER", "BARE_CR_OR_LF", "NON_ASCII_HEADER_WITHOUT_RFC2047", "UNSAFE_FILENAME", "UNTERMINATED_MULTIPART",
        "UNKNOWN_CHARSET", "INVALID_TRANSFER_ENCODING", "EXTERNAL_BODY_IGNORED", "MALFORMED_HEADER" };
    return n[c];
}

static int is_lws(uint8_t c)
{
    return c == ' ' || c == '\t';
}

static uint8_t lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

// ---- header blocks ----

static const char* const singletons[] = { "from", "sender", "date", "message-id", "subject", "mime-version", "content-type", "content-transfer-encoding" };

const EHdr* part_header(const EPart* p, const char* lname)
{
    size_t i, n = strlen(lname);
    for (i = 0; i < p->nhdrs; i++) {
        if (p->hdrs[i].name_len == n && memcmp(p->hdrs[i].lname, lname, n) == 0)
            return &p->hdrs[i];
    }
    return NULL;
}

// Closes the header being built into the part's list.
static int hdr_commit(PCtx* c, EPart* p, EBuf* name, EBuf* val, size_t* cap, size_t max_headers)
{
    EHdr* h;
    size_t i;
    int high = 0;
    if (!name->n)
        return 0;
    if (p->nhdrs >= max_headers) {
        ee_set(c->err, ER_LIMIT, 0, "too many headers");
        return -1;
    }
    if (p->nhdrs == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        EHdr* nh = a_alloc(c->A, nc * sizeof *nh);
        if (!nh)
            return set_nomem(c);
        if (p->nhdrs)
            memcpy(nh, p->hdrs, p->nhdrs * sizeof *nh);
        p->hdrs = nh;
        *cap = nc;
    }
    while (val->n && is_lws(val->p[val->n - 1]))
        val->n--;
    for (i = 0; i < val->n; i++)
        if (val->p[i] >= 0x80)
            high = 1;
    h = &p->hdrs[p->nhdrs];
    memset(h, 0, sizeof *h);
    h->name = a_dup(c->A, name->p, name->n);
    h->lname = a_alloc(c->A, name->n);
    if (!h->name || !h->lname)
        return set_nomem(c);
    for (i = 0; i < name->n; i++)
        h->lname[i] = lower(name->p[i]);
    h->name_len = name->n;
    if (high && !utf8_valid(val->p, val->n)) {
        EBuf fixed;
        int known;
        eb_init(&fixed, val->max);
        if (charset_to_utf8("utf-8", 5, val->p, val->n, &fixed, &known)) {
            eb_free(&fixed);
            ee_set(c->err, ER_LIMIT, 0, "a header is too large");
            return -1;
        }
        h->value = a_dup(c->A, fixed.p, fixed.n);
        h->value_len = fixed.n;
        eb_free(&fixed);
    } else {
        h->value = a_dup(c->A, val->p, val->n);
        h->value_len = val->n;
    }
    if (!h->value)
        return set_nomem(c);
    if (high) {
        char nm[40];
        size_t k = name->n < 39 ? name->n : 39;
        memcpy(nm, name->p, k);
        nm[k] = 0;
        if (c_anom(c, AN_NON_ASCII_HEADER, nm, p->path, "a header holds raw non-ASCII bytes outside an RFC 2047 encoded word"))
            return -1;
    }
    p->nhdrs++;
    name->n = 0;
    val->n = 0;
    return 0;
}

// Reads the header lines of base[start..end) into p; *body is where the body starts.
static int parse_hdr_block(PCtx* c, const uint8_t* base, size_t start, size_t end, EPart* p, size_t* body, int top, size_t max_headers)
{
    size_t pos = start, cap = 0;
    EBuf name, val;
    int bare_cr = 0, rc = -1;
    eb_init(&name, 1024);
    eb_init(&val, (size_t)1 << 20);
    if (top && end - pos > 5 && memcmp(base + pos, "From ", 5) == 0) {
        const uint8_t* nl = memchr(base + pos, '\n', end - pos);
        pos = nl ? (size_t)(nl - base) + 1 : end;
    }
    *body = end;
    for (;;) {
        const uint8_t* nl;
        size_t line_end, content_end, next;
        if (pos >= end)
            break;
        nl = memchr(base + pos, '\n', end - pos);
        line_end = nl ? (size_t)(nl - base) : end;
        next = nl ? line_end + 1 : end;
        content_end = line_end > pos && base[line_end - 1] == '\r' ? line_end - 1 : line_end;
        if (content_end == pos) {
            *body = next;
            break;
        }
        if (!bare_cr && memchr(base + pos, '\r', content_end - pos)) {
            bare_cr = 1;
            if (c_anom(c, AN_BARE_CR_LF, NULL, p->path, "a bare CR inside the header block"))
                goto out;
        }
        if (is_lws(base[pos])) {
            size_t a = pos;
            while (a < content_end && is_lws(base[a]))
                a++;
            if (!name.n) {
                if (c_anom(c, AN_MALFORMED_HEADER, NULL, p->path, "a continuation line with no header before it"))
                    goto out;
            } else if (a < content_end) {
                if (eb_putc(&val, ' ') || eb_put(&val, base + a, content_end - a)) {
                    ee_set(c->err, ER_LIMIT, pos, "a header is too large");
                    goto out;
                }
            }
        } else {
            const uint8_t* colon = memchr(base + pos, ':', content_end - pos);
            size_t i, nlen;
            int ok = colon != NULL && colon > base + pos;
            if (hdr_commit(c, p, &name, &val, &cap, max_headers))
                goto out;
            if (ok) {
                nlen = (size_t)(colon - (base + pos));
                for (i = 0; i < nlen; i++)
                    if (base[pos + i] <= ' ' || base[pos + i] >= 0x7f)
                        ok = 0;
            }
            if (!ok) {
                if (c->o->strict) {
                    ee_set(c->err, ER_HEADER, pos, "a malformed header line");
                    goto out;
                }
                if (c_anom(c, AN_MALFORMED_HEADER, NULL, p->path, "a header line without a valid name was skipped"))
                    goto out;
            } else {
                size_t a = (size_t)(colon - base) + 1;
                while (a < content_end && is_lws(base[a]))
                    a++;
                if (eb_put(&name, base + pos, nlen) || eb_put(&val, base + a, content_end - a)) {
                    ee_set(c->err, ER_LIMIT, pos, "a header is too large");
                    goto out;
                }
            }
        }
        pos = next;
    }
    if (hdr_commit(c, p, &name, &val, &cap, max_headers))
        goto out;
    {
        size_t k, j;
        for (k = 0; k < sizeof singletons / sizeof *singletons; k++) {
            size_t cnt = 0, ln = strlen(singletons[k]);
            for (j = 0; j < p->nhdrs; j++)
                if (p->hdrs[j].name_len == ln && memcmp(p->hdrs[j].lname, singletons[k], ln) == 0)
                    cnt++;
            if (cnt > 1) {
                char msg[100];
                snprintf(msg, sizeof msg, "the %s header appears %zu times", singletons[k], cnt);
                if (c_anom(c, AN_DUP_SINGLETON, singletons[k], p->path, msg))
                    goto out;
            }
        }
    }
    rc = 0;
out:
    eb_free(&name);
    eb_free(&val);
    return rc;
}

// ---- structured header values ----

typedef struct {
    uint8_t *k, *v;
    size_t klen, vlen;
    int idx, enc, star;
} RawParam;

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// Splits "main; k=v; k*=..." (comments dropped, quotes honoured) into the main token and the merged, UTF-8 parameters.
static int parse_structured(PCtx* c, const uint8_t* s, size_t n, uint8_t** main_out, size_t* main_len, EKV** params, size_t* nparams)
{
    EBuf clean;
    RawParam* rp = NULL;
    size_t nrp = 0, i = 0, cap = 0;
    int rc = -1, depth = 0, inq = 0;
    eb_init(&clean, n + 1);
    for (i = 0; i < n; i++) {
        uint8_t ch = s[i];
        if (inq) {
            if (ch == '\\' && i + 1 < n) {
                if (eb_putc(&clean, ch)) {
                    set_nomem(c);
                    goto out;
                }
                ch = s[++i];
            } else if (ch == '"')
                inq = 0;
        } else if (depth) {
            if (ch == '\\' && i + 1 < n)
                i++;
            else if (ch == '(')
                depth++;
            else if (ch == ')')
                depth--;
            continue;
        } else if (ch == '(') {
            depth = 1;
            continue;
        } else if (ch == '"')
            inq = 1;
        if (eb_putc(&clean, ch))
            goto out;
    }
    s = clean.p ? clean.p : (const uint8_t*)"";
    n = clean.n;
    // The main token runs to the first ';' outside quotes.
    i = 0;
    inq = 0;
    while (i < n && (inq || s[i] != ';')) {
        if (s[i] == '\\' && inq && i + 1 < n)
            i++;
        else if (s[i] == '"')
            inq = !inq;
        i++;
    }
    {
        size_t a = 0, b = i;
        while (a < b && (is_lws(s[a]) || s[a] == '\r' || s[a] == '\n'))
            a++;
        while (b > a && is_lws(s[b - 1]))
            b--;
        *main_out = a_dup(c->A, s + a, b - a);
        *main_len = b - a;
        if (!*main_out) {
            set_nomem(c);
            goto out;
        }
    }
    while (i < n) {
        size_t ks, ke, vs, ve;
        uint8_t* val = NULL;
        size_t vlen = 0;
        i++;
        while (i < n && (is_lws(s[i]) || s[i] == ';'))
            i++;
        ks = i;
        while (i < n && s[i] != '=' && s[i] != ';')
            i++;
        ke = i;
        while (ke > ks && is_lws(s[ke - 1]))
            ke--;
        if (i >= n || s[i] == ';') {
            if (ke > ks)
                continue;
            continue;
        }
        i++;
        while (i < n && is_lws(s[i]))
            i++;
        vs = i;
        if (i < n && s[i] == '"') {
            EBuf q;
            i++;
            eb_init(&q, n + 1);
            while (i < n && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < n)
                    i++;
                if (eb_putc(&q, s[i])) {
                    eb_free(&q);
                    set_nomem(c);
                    goto out;
                }
                i++;
            }
            if (i < n)
                i++;
            val = a_dup(c->A, q.p ? q.p : (const uint8_t*)"", q.n);
            vlen = q.n;
            eb_free(&q);
            if (!val) {
                set_nomem(c);
                goto out;
            }
            while (i < n && s[i] != ';')
                i++;
        } else {
            while (i < n && s[i] != ';')
                i++;
            ve = i;
            while (ve > vs && is_lws(s[ve - 1]))
                ve--;
            val = a_dup(c->A, s + vs, ve - vs);
            vlen = ve - vs;
            if (!val) {
                set_nomem(c);
                goto out;
            }
        }
        if (ke == ks || nrp >= 128)
            continue;
        if (nrp == cap) {
            size_t nc = cap ? cap * 2 : 8;
            RawParam* nr = realloc(rp, nc * sizeof *nr);
            if (!nr) {
                set_nomem(c);
                goto out;
            }
            rp = nr;
            cap = nc;
        }
        {
            RawParam* r = &rp[nrp++];
            size_t k, star = (size_t)-1;
            memset(r, 0, sizeof *r);
            for (k = ks; k < ke; k++)
                if (s[k] == '*') {
                    star = k;
                    break;
                }
            r->klen = (star == (size_t)-1 ? ke : star) - ks;
            r->k = a_alloc(c->A, r->klen);
            if (!r->k) {
                set_nomem(c);
                goto out;
            }
            for (k = 0; k < r->klen; k++)
                r->k[k] = lower(s[ks + k]);
            r->v = val;
            r->vlen = vlen;
            r->idx = -1;
            if (star != (size_t)-1) {
                size_t q = star + 1;
                int num = 0, digits = 0;
                r->star = 1;
                while (q < ke && s[q] >= '0' && s[q] <= '9' && digits < 4) {
                    num = num * 10 + (s[q] - '0');
                    q++;
                    digits++;
                }
                if (digits) {
                    r->idx = num;
                    if (q < ke && s[q] == '*') {
                        r->enc = 1;
                        q++;
                    }
                } else {
                    // "name*=" alone is the extended form of a single segment
                    r->enc = 1;
                    r->idx = 0;
                }
                if (q != ke)
                    r->star = -1;
            }
        }
    }
    // Merge: one entry per base name, in first-seen order.
    {
        EKV* out = a_alloc(c->A, (nrp ? nrp : 1) * sizeof *out);
        size_t no = 0, a, b;
        if (!out) {
            set_nomem(c);
            goto out;
        }
        for (a = 0; a < nrp; a++) {
            int seen = 0;
            EBuf joined;
            int have_ext = 0, known = 1, any_ext = 0;
            char cs[48] = "";
            size_t cslen = 0, seg;
            for (b = 0; b < a; b++)
                if (rp[b].klen == rp[a].klen && memcmp(rp[b].k, rp[a].k, rp[a].klen) == 0)
                    seen = 1;
            if (seen || rp[a].star < 0)
                continue;
            for (b = 0; b < nrp; b++)
                if (rp[b].klen == rp[a].klen && memcmp(rp[b].k, rp[a].k, rp[a].klen) == 0 && rp[b].star == 1)
                    any_ext = 1;
            eb_init(&joined, (size_t)1 << 20);
            for (seg = 0; seg < 64; seg++) {
                int found = 0;
                for (b = 0; b < nrp; b++) {
                    RawParam* r = &rp[b];
                    const uint8_t* v;
                    size_t vl;
                    if (r->klen != rp[a].klen || memcmp(r->k, rp[a].k, r->klen) != 0 || r->star < 0)
                        continue;
                    if ((r->star == 0 && (seg != 0 || any_ext)) || (r->star == 1 && (size_t)(r->idx < 0 ? 0 : r->idx) != seg))
                        continue;
                    found = 1;
                    v = r->v;
                    vl = r->vlen;
                    if (r->enc) {
                        size_t q = 0, e;
                        if (seg == 0) {
                            const uint8_t* ap = memchr(v, '\'', vl);
                            if (ap) {
                                size_t cl = (size_t)(ap - v);
                                const uint8_t* ap2 = memchr(ap + 1, '\'', vl - cl - 1);
                                if (ap2) {
                                    cslen = cl < sizeof cs - 1 ? cl : sizeof cs - 1;
                                    memcpy(cs, v, cslen);
                                    cs[cslen] = 0;
                                    q = (size_t)(ap2 - v) + 1;
                                }
                            }
                            have_ext = 1;
                        }
                        for (e = q; e < vl; e++) {
                            if (v[e] == '%' && e + 2 < vl && hexval(v[e + 1]) >= 0 && hexval(v[e + 2]) >= 0) {
                                (void)eb_putc(&joined, hexval(v[e + 1]) * 16 + hexval(v[e + 2]));
                                e += 2;
                            } else
                                (void)eb_putc(&joined, v[e]);
                        }
                    } else
                        (void)eb_put(&joined, v, vl);
                    break;
                }
                if (!found)
                    break;
            }
            if (joined.bad) {
                eb_free(&joined);
                ee_set(c->err, ER_LIMIT, 0, "a parameter is too large");
                goto out;
            }
            {
                EBuf u8;
                EBuf* src = &joined;
                eb_init(&u8, (size_t)1 << 20);
                if (have_ext) {
                    if (charset_to_utf8(cs[0] ? cs : "utf-8", cs[0] ? strlen(cs) : 5, joined.p ? joined.p : (const uint8_t*)"", joined.n, &u8, &known)) {
                        eb_free(&u8);
                        eb_free(&joined);
                        ee_set(c->err, ER_LIMIT, 0, "a parameter is too large");
                        goto out;
                    }
                    if (!known && c_anom(c, AN_UNKNOWN_CHARSET, NULL, NULL, "an unknown charset in a parameter")) {
                        eb_free(&u8);
                        eb_free(&joined);
                        goto out;
                    }
                    src = &u8;
                } else if (joined.n && memchr(joined.p, '=', joined.n) && joined.n > 4 && memcmp(joined.p, "=?", 2) == 0) {
                    int fl = 0;
                    if (decode_words(joined.p, joined.n, &u8, &c->P->words_left, &fl)) {
                        eb_free(&u8);
                        eb_free(&joined);
                        ee_set(c->err, ER_LIMIT, 0, "a parameter is too large");
                        goto out;
                    }
                    if ((fl & EC_ANOM_CHARSET) && c_anom(c, AN_UNKNOWN_CHARSET, NULL, NULL, "an unknown charset in a parameter")) {
                        eb_free(&u8);
                        eb_free(&joined);
                        goto out;
                    }
                    src = &u8;
                } else if (joined.n && !utf8_valid(joined.p, joined.n)) {
                    if (charset_to_utf8("utf-8", 5, joined.p, joined.n, &u8, &known)) {
                        eb_free(&u8);
                        eb_free(&joined);
                        goto out;
                    }
                    src = &u8;
                }
                out[no].k = rp[a].k;
                out[no].klen = rp[a].klen;
                out[no].v = a_dup(c->A, src->p ? src->p : (const uint8_t*)"", src->n);
                out[no].vlen = src->n;
                eb_free(&u8);
                eb_free(&joined);
                if (!out[no].v) {
                    set_nomem(c);
                    goto out;
                }
                no++;
            }
        }
        *params = out;
        *nparams = no;
    }
    rc = 0;
out:
    free(rp);
    eb_free(&clean);
    return rc;
}

static const EKV* find_param(const EKV* kv, size_t n, const char* key)
{
    size_t i, kl = strlen(key);
    for (i = 0; i < n; i++)
        if (kv[i].klen == kl && memcmp(kv[i].k, key, kl) == 0)
            return &kv[i];
    return NULL;
}

// ---- entities ----

static int valid_type_token(const uint8_t* s, size_t n)
{
    size_t i, slash = 0;
    int seen_slash = 0;
    if (n < 3 || n > 100)
        return 0;
    for (i = 0; i < n; i++) {
        uint8_t ch = s[i];
        if (ch == '/') {
            if (seen_slash || i == 0 || i + 1 == n)
                return 0;
            seen_slash = 1;
            slash = i;
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '!' || ch == '#' || ch == '$' || ch == '&'
                       || ch == '^' || ch == '_' || ch == '.' || ch == '+' || ch == '-'))
            return 0;
    }
    (void)slash;
    return seen_slash;
}

static int has_prefix(const char* s, const char* pre)
{
    return strncmp(s, pre, strlen(pre)) == 0;
}

static int decode_body(PCtx* c, EPart* p, const uint8_t* body, size_t bn, const char* enc, int identity_only, EBuf* out)
{
    int rc = 0;
    if (identity_only || !strcmp(enc, "7bit") || !strcmp(enc, "8bit") || !strcmp(enc, "binary"))
        rc = eb_put(out, body, bn);
    else if (!strcmp(enc, "base64"))
        rc = b64_decode_lenient(body, bn, out);
    else if (!strcmp(enc, "quoted-printable"))
        rc = qp_decode(body, bn, 0, out);
    else
        rc = eb_put(out, body, bn);
    (void)p;
    if (rc) {
        ee_set(c->err, out->bad == EB_NOMEM ? ER_NOMEM : ER_LIMIT, 0, "the decoded body is too large");
        return -1;
    }
    return 0;
}

static int parse_entity(PCtx* c, const uint8_t* base, size_t start, size_t end, size_t depth, const char* path, int in_digest, int is_root, EPart** outp);

static int add_kid(PCtx* c, EPart* p, EPart* kid)
{
    if (p->nkids % 8 == 0) {
        EPart** nk = a_alloc(c->A, (p->nkids + 8) * sizeof *nk);
        if (!nk)
            return set_nomem(c);
        if (p->nkids)
            memcpy(nk, p->kids, p->nkids * sizeof *nk);
        p->kids = nk;
    }
    p->kids[p->nkids++] = kid;
    return 0;
}

static int line_is_delim(const uint8_t* ln, size_t n, const char* bnd, size_t bl, int* closing)
{
    size_t i;
    if (n < bl + 2 || ln[0] != '-' || ln[1] != '-' || memcmp(ln + 2, bnd, bl) != 0)
        return 0;
    i = bl + 2;
    *closing = 0;
    if (i + 2 <= n && ln[i] == '-' && ln[i + 1] == '-') {
        *closing = 1;
        i += 2;
    }
    while (i < n && (is_lws(ln[i]) || ln[i] == '\r'))
        i++;
    return i == n;
}

static int parse_multipart(PCtx* c, EPart* p, const uint8_t* base, size_t start, size_t end, size_t depth, const char* bnd, const char* path, int digest)
{
    size_t bl = strlen(bnd), pos = start, part_start = 0, k = 0;
    int in_part = 0, terminated = 0;
    while (pos < end) {
        const uint8_t* nl = memchr(base + pos, '\n', end - pos);
        size_t line_end = nl ? (size_t)(nl - base) : end, next = nl ? line_end + 1 : end;
        int closing = 0;
        if (line_is_delim(base + pos, line_end - pos, bnd, bl, &closing)) {
            if (in_part) {
                size_t pe = pos;
                EPart* kid;
                char kp[48];
                if (pe > part_start && base[pe - 1] == '\n')
                    pe--;
                if (pe > part_start && base[pe - 1] == '\r')
                    pe--;
                k++;
                if (path[0])
                    snprintf(kp, sizeof kp, "%s.%zu", path, k);
                else
                    snprintf(kp, sizeof kp, "%zu", k);
                if (parse_entity(c, base, part_start, pe, depth + 1, kp, digest, 0, &kid) || add_kid(c, p, kid))
                    return -1;
            }
            if (closing) {
                terminated = 1;
                break;
            }
            in_part = 1;
            part_start = next;
        }
        pos = next;
    }
    if (in_part && !terminated) {
        EPart* kid;
        char kp[48];
        if (c_anom(c, AN_UNTERMINATED, NULL, path, "a multipart body has no closing boundary"))
            return -1;
        k++;
        if (path[0])
            snprintf(kp, sizeof kp, "%s.%zu", path, k);
        else
            snprintf(kp, sizeof kp, "%zu", k);
        if (parse_entity(c, base, part_start, end, depth + 1, kp, digest, 0, &kid) || add_kid(c, p, kid))
            return -1;
    } else if (!in_part && !terminated) {
        if (c_anom(c, AN_UNTERMINATED, NULL, path, "a multipart body has no boundary line"))
            return -1;
    }
    return 0;
}

static int parse_entity(PCtx* c, const uint8_t* base, size_t start, size_t end, size_t depth, const char* path, int in_digest, int is_root, EPart** outp)
{
    EPart* p;
    size_t bs = 0, mlen = 0;
    const EHdr* h;
    uint8_t* main_tok = NULL;
    const char* ct;
    int multipart, is_msg;
    if (depth > c->o->max_depth) {
        ee_set(c->err, ER_LIMIT, start, "MIME nesting is deeper than maxDepth");
        return -1;
    }
    if (++c->P->parts > c->o->max_parts) {
        ee_set(c->err, ER_LIMIT, start, "more MIME parts than maxParts");
        return -1;
    }
    p = a_alloc(c->A, sizeof *p);
    if (!p)
        return set_nomem(c);
    p->path = (char*)a_dup(c->A, path, strlen(path));
    if (!p->path)
        return set_nomem(c);
    if (parse_hdr_block(c, base, start, end, p, &bs, is_root && !c->top_done, c->o->max_headers))
        return -1;
    c->top_done = 1;
    p->header_end = bs;
    // Content-Type
    p->ctype = in_digest ? "message/rfc822" : "text/plain";
    if ((h = part_header(p, "content-type")) != NULL) {
        if (parse_structured(c, h->value, h->value_len, &main_tok, &mlen, &p->params, &p->nparams))
            return -1;
        if (valid_type_token(main_tok, mlen)) {
            size_t i;
            char* lc = a_alloc(c->A, mlen);
            if (!lc)
                return set_nomem(c);
            for (i = 0; i < mlen; i++)
                lc[i] = (char)lower(main_tok[i]);
            p->ctype = lc;
        } else if (c_anom(c, AN_MALFORMED_HEADER, "content-type", path, "an invalid Content-Type; text/plain is assumed"))
            return -1;
    }
    ct = p->ctype;
    // Content-Disposition
    if ((h = part_header(p, "content-disposition")) != NULL) {
        uint8_t* dm;
        size_t dl;
        if (parse_structured(c, h->value, h->value_len, &dm, &dl, &p->dparams, &p->ndparams))
            return -1;
        if (dl == 6 && strncasecmp((const char*)dm, "inline", 6) == 0)
            p->disp = 1;
        else if (dl == 10 && strncasecmp((const char*)dm, "attachment", 10) == 0)
            p->disp = 2;
    }
    {
        const EKV* fn = find_param(p->dparams, p->ndparams, "filename");
        if (!fn)
            fn = find_param(p->params, p->nparams, "name");
        if (fn) {
            size_t sl;
            uint8_t* sf = safe_filename(fn->v, fn->vlen, &sl);
            p->raw_fn = fn->v;
            p->raw_fn_len = fn->vlen;
            if (sf) {
                p->safe_fn = a_dup(c->A, sf, sl);
                p->safe_fn_len = sl;
                free(sf);
                if (!p->safe_fn)
                    return set_nomem(c);
            }
            if (!sf || sl != fn->vlen || memcmp(p->safe_fn, fn->v, sl) != 0) {
                if (c_anom(c, AN_UNSAFE_FILENAME, NULL, path, "the declared filename is not a safe basename"))
                    return -1;
            }
        }
    }
    if ((h = part_header(p, "content-id")) != NULL) {
        size_t a = 0, b = h->value_len;
        while (a < b && (h->value[a] == '<' || is_lws(h->value[a])))
            a++;
        while (b > a && (h->value[b - 1] == '>' || is_lws(h->value[b - 1])))
            b--;
        p->cid = a_dup(c->A, h->value + a, b - a);
        if (!p->cid)
            return set_nomem(c);
        p->cid_len = b - a;
    }
    p->encoding = "7bit";
    if ((h = part_header(p, "content-transfer-encoding")) != NULL) {
        size_t i;
        char* e = a_alloc(c->A, h->value_len);
        static const char* const known[] = { "7bit", "8bit", "binary", "quoted-printable", "base64" };
        int ok = 0;
        if (!e)
            return set_nomem(c);
        for (i = 0; i < h->value_len; i++)
            e[i] = (char)lower(h->value[i]);
        for (i = 0; i < 5; i++)
            if (strcmp(e, known[i]) == 0)
                ok = 1;
        if (ok)
            p->encoding = e;
        else if (c_anom(c, AN_BAD_ENCODING, "content-transfer-encoding", path, "an unknown transfer encoding; the body is read as is"))
            return -1;
        else
            p->encoding = e;
    }
    multipart = has_prefix(ct, "multipart/");
    is_msg = !strcmp(ct, "message/rfc822") || !strcmp(ct, "message/global");
    p->is_message = is_msg;
    if (multipart) {
        const EKV* b = find_param(p->params, p->nparams, "boundary");
        if (!b || b->vlen == 0 || b->vlen > 200 || memchr(b->v, 0, b->vlen)) {
            if (c_anom(c, AN_MALFORMED_HEADER, "content-type", path, "a multipart type without a usable boundary is read as a leaf"))
                return -1;
            multipart = 0;
        } else {
            if (strcmp(p->encoding, "7bit") && strcmp(p->encoding, "8bit") && strcmp(p->encoding, "binary")
                && c_anom(c, AN_BAD_ENCODING, "content-transfer-encoding", path, "a multipart entity must not be transfer-encoded"))
                return -1;
            if (parse_multipart(c, p, base, bs, end, depth, (const char*)b->v, path, !strcmp(ct, "multipart/digest")))
                return -1;
            *outp = p;
            return 0;
        }
    }
    if (has_prefix(ct, "message/external-body")) {
        if (c_anom(c, AN_EXTERNAL_BODY, "content-type", path, "message/external-body is not followed"))
            return -1;
    }
    // Leaf (or message/rfc822 container): the body.
    {
        EBuf d;
        uint8_t* body = NULL;
        size_t bl = 0;
        eb_init(&d, c->o->max_decoded > c->P->decoded_total ? c->o->max_decoded - c->P->decoded_total : 0);
        if (c->o->decode_bodies || is_msg) {
            if (decode_body(c, p, base + bs, end - bs, p->encoding, 0, &d)) {
                eb_free(&d);
                return -1;
            }
            c->P->decoded_total += d.n;
            body = a_adopt(c->A, &d, &bl);
        }
        eb_free(&d);
        if ((c->o->decode_bodies || is_msg) && !body)
            return set_nomem(c);
        if (c->o->decode_bodies) {
            p->body = body;
            p->blen = bl;
        }
        if (is_msg && body) {
            EPart* kid;
            // Like IMAP: an embedded multipart shares this part's path (its parts are "<path>.k"), an embedded leaf is "<path>.1".
            if (parse_entity(c, body, 0, bl, depth + 1, path, 0, 0, &kid) || add_kid(c, p, kid))
                return -1;
            if (!kid->nkids) {
                char kp[48];
                snprintf(kp, sizeof kp, "%s%s1", path, path[0] ? "." : "");
                kid->path = (char*)a_dup(c->A, kp, strlen(kp));
                if (!kid->path)
                    return set_nomem(c);
            }
        }
        if (c->o->decode_bodies && has_prefix(ct, "text/")) {
            const EKV* cs = find_param(p->params, p->nparams, "charset");
            const uint8_t* bp = p->body ? p->body : (const uint8_t*)"";
            int is_utf8_cs = cs && ((cs->vlen == 5 && strncasecmp((const char*)cs->v, "utf-8", 5) == 0)
                || (cs->vlen == 4 && strncasecmp((const char*)cs->v, "utf8", 4) == 0));
            int is_default_cs = !cs || (cs->vlen == 8 && strncasecmp((const char*)cs->v, "us-ascii", 8) == 0);
            if ((is_utf8_cs || is_default_cs) && utf8_valid(bp, p->blen)) {
                p->text = p->body;
                p->text_len = p->blen;
            } else {
                EBuf t;
                int known = 1;
                eb_init(&t, c->o->max_decoded * 3 + 16);
                if (!is_default_cs) {
                    if (charset_to_utf8((const char*)cs->v, cs->vlen, bp, p->blen, &t, &known)) {
                        eb_free(&t);
                        ee_set(c->err, ER_LIMIT, 0, "the decoded text is too large");
                        return -1;
                    }
                    if (!known && c_anom(c, AN_UNKNOWN_CHARSET, "content-type", path, "an unknown charset; the text is read as Latin-1")) {
                        eb_free(&t);
                        return -1;
                    }
                } else {
                    if (charset_to_utf8("windows-1252", 12, bp, p->blen, &t, &known)) {
                        eb_free(&t);
                        ee_set(c->err, ER_LIMIT, 0, "the decoded text is too large");
                        return -1;
                    }
                }
                p->text = a_adopt(c->A, &t, &p->text_len);
                if (!p->text)
                    return set_nomem(c);
            }
        }
    }
    *outp = p;
    return 0;
}

// ---- whole messages ----

static void classify(EParse* P, EPart* p, int* have_text, int* have_html, EPart** list, size_t* nl)
{
    size_t i;
    if (p->is_message) {
        p->is_attachment = 1;
        list[(*nl)++] = p;
        return;
    }
    if (p->nkids > 0) {
        for (i = 0; i < p->nkids; i++)
            classify(P, p->kids[i], have_text, have_html, list, nl);
        return;
    }
    if (!strncmp(p->ctype, "multipart/", 10))
        return;
    if (!p->is_message && p->disp != 2 && !p->raw_fn) {
        if (!*have_text && !strcmp(p->ctype, "text/plain")) {
            *have_text = 1;
            P->text_part = p;
            return;
        }
        if (!*have_html && !strcmp(p->ctype, "text/html")) {
            *have_html = 1;
            P->html_part = p;
            return;
        }
    }
    p->is_attachment = 1;
    list[(*nl)++] = p;
}

static size_t count_leaves(const EPart* p)
{
    size_t n = 1, i;
    for (i = 0; i < p->nkids; i++)
        n += count_leaves(p->kids[i]);
    return n;
}

void email_parse_free(EParse* p)
{
    free(p->anoms);
    free(p->attachments);
    email_arena_free(p->arena);
    memset(p, 0, sizeof *p);
}

int email_parse(const uint8_t* raw, size_t n, const EParseOpts* o, EParse* out, EmailErr* err)
{
    PCtx c;
    Arena* a;
    int ht = 0, hh = 0, rc;
    size_t nl = 0;
    memset(out, 0, sizeof *out);
    if (n > o->max_message) {
        ee_set(err, ER_LIMIT, 0, "the message is larger than maxMessageBytes");
        return -1;
    }
    a = calloc(1, sizeof *a);
    if (!a) {
        ee_set(err, ER_NOMEM, 0, "out of memory");
        return -1;
    }
    out->arena = a;
    out->words_left = o->max_words;
    c.o = o;
    c.P = out;
    c.A = a;
    c.err = err;
    c.top_done = 0;
    rc = parse_entity(&c, raw, 0, n, 1, "", 0, 1, &out->root);
    if (rc) {
        email_parse_free(out);
        return -1;
    }
    out->header_end = out->root->header_end;
    if (!out->root->nkids && !out->root->is_message) {
        // A single-part message is part "1".
        out->root->path = (char*)a_dup(a, "1", 1);
        if (!out->root->path) {
            ee_set(err, ER_NOMEM, 0, "out of memory");
            email_parse_free(out);
            return -1;
        }
    }
    out->attachments = calloc(count_leaves(out->root) + 1, sizeof *out->attachments);
    if (!out->attachments) {
        ee_set(err, ER_NOMEM, 0, "out of memory");
        email_parse_free(out);
        return -1;
    }
    classify(out, out->root, &ht, &hh, out->attachments, &nl);
    out->nattach = nl;
    return 0;
}

int email_parse_headers_only(const uint8_t* raw, size_t n, size_t max_bytes, size_t max_headers, int strict, EHdr** hdrs, size_t* nh, void** arena,
    EAnom** anoms, size_t* nanoms, EmailErr* err)
{
    PCtx c;
    EParse P;
    EParseOpts o;
    Arena* a;
    EPart* p;
    size_t bs;
    int rc;
    memset(&P, 0, sizeof P);
    memset(&o, 0, sizeof o);
    o.strict = strict;
    o.max_headers = max_headers;
    a = calloc(1, sizeof *a);
    if (!a) {
        ee_set(err, ER_NOMEM, 0, "out of memory");
        return -1;
    }
    p = a_alloc(a, sizeof *p);
    c.o = &o;
    c.P = &P;
    c.A = a;
    c.err = err;
    c.top_done = 0;
    if (!p) {
        email_arena_free(a);
        ee_set(err, ER_NOMEM, 0, "out of memory");
        return -1;
    }
    p->path = "";
    {
        // The block ends at the first blank line, but never past max_bytes.
        size_t lim = n < max_bytes ? n : max_bytes;
        rc = parse_hdr_block(&c, raw, 0, lim, p, &bs, 1, max_headers);
        if (!rc && bs >= lim && lim == max_bytes && n > max_bytes) {
            ee_set(err, ER_LIMIT, lim, "the header block is larger than maxHeaderBytes");
            rc = -1;
        }
    }
    if (rc) {
        free(P.anoms);
        email_arena_free(a);
        return -1;
    }
    *hdrs = p->hdrs;
    *nh = p->nhdrs;
    *arena = a;
    *anoms = P.anoms;
    *nanoms = P.nanoms;
    return 0;
}
