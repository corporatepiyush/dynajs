#include "tf-int.h"

int tf_ascii(const char* s, size_t n)
{
    unsigned bad = 0;
    size_t i;
    for (i = 0; i < n; i++)
        bad |= (unsigned)((uint8_t)(s[i] - 0x20) > 0x5e);
    return !bad;
}

static uw_opts tf_uw(void)
{
    uw_opts o = uw_opts_default();
    o.tab = 8;
    return o;
}

static int tf_expand_tabs(dyn_sb_t* out, const char* s, size_t n)
{
    uw_opts o = tf_uw();
    size_t pos = 0;
    uint64_t col = 0;
    while (pos < n) {
        uint32_t w;
        size_t e = uw_next(&o, (const uint8_t*)s, n, pos, &w);
        if (w == UW_W_TAB) {
            size_t pad = 8 - (size_t)(col % 8);
            tf_spaces(out, pad);
            col += pad;
        } else {
            dyn_sb_put(out, s + pos, e - pos);
            col = w == UW_W_NL ? 0 : col + w;
        }
        pos = e;
    }
    return tf_ok(out);
}

int tf_clean(dyn_sb_t* out, const char* s, size_t n)
{
    char* tmp;
    ptrdiff_t r;
    int rc;
    if (tf_ascii(s, n)) {
        dyn_sb_put(out, s, n);
        return tf_ok(out);
    }
    if (n > TF_TEXT_MAX)
        return TF_E_BIG;
    tmp = (char*)malloc(n * 3 + 1);
    if (!tmp)
        return TF_E_NOMEM;
    r = ansi_sanitize(tmp, n * 3, (const uint8_t*)s, n, ANSI_SAN_KEEP_NL | ANSI_SAN_KEEP_TAB | ANSI_SAN_STRIP_SEQ);
    if (r < 0) {
        free(tmp);
        return TF_E_BIG;
    }
    if (memchr(tmp, '\t', (size_t)r))
        rc = tf_expand_tabs(out, tmp, (size_t)r);
    else {
        dyn_sb_put(out, tmp, (size_t)r);
        rc = tf_ok(out);
    }
    free(tmp);
    return rc;
}

int tf_line_clean(dyn_sb_t* out, const char* s, size_t n)
{
    size_t i, mark = out->n;
    char* c = NULL;
    int rc;
    for (i = 0; i < n && s[i] != '\n' && s[i] != '\t'; i++)
        ;
    if (i < n) {
        c = (char*)malloc(n);
        if (!c)
            return TF_E_NOMEM;
        for (i = 0; i < n; i++)
            c[i] = s[i] == '\n' || s[i] == '\t' ? ' ' : s[i];
        s = c;
    }
    rc = tf_clean(out, s, n);
    free(c);
    if (rc) {
        out->n = mark;
        return rc;
    }
    return tf_ok(out);
}

uint32_t tf_width(const char* s, size_t n)
{
    uw_opts o = tf_uw();
    uint64_t c = 0;
    if (tf_ascii(s, n))
        return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
    (void)uw_width(&o, (const uint8_t*)s, n, &c);
    return c > UINT32_MAX ? UINT32_MAX : (uint32_t)c;
}

uint32_t tf_widest(const char* s, size_t n)
{
    uw_opts o = tf_uw();
    size_t pos = 0;
    uint32_t m = 0;
    if (tf_ascii(s, n))
        return n != 0;
    while (pos < n && m < 2) {
        uint32_t w;
        size_t e = uw_next(&o, (const uint8_t*)s, n, pos, &w);
        if (w != UW_W_NL && w != UW_W_TAB && w > m)
            m = w;
        pos = e;
    }
    return m;
}

size_t tf_cut(const char* s, size_t n, uint32_t cols, uint32_t* used)
{
    uw_opts o = tf_uw();
    size_t pos = 0;
    uint32_t c = 0;
    while (pos < n) {
        uint32_t w;
        size_t e = uw_next(&o, (const uint8_t*)s, n, pos, &w);
        if (w == UW_W_NL || w == UW_W_TAB)
            w = 0;
        if (c + w > cols)
            break;
        c += w;
        pos = e;
    }
    if (used)
        *used = c;
    return pos;
}

void tf_spaces(dyn_sb_t* out, size_t n)
{
    static const char sp[] = "                                                                ";
    while (n && !out->oom && out->n <= TF_OUT_MAX) {
        size_t k = n < sizeof sp - 1 ? n : sizeof sp - 1;
        dyn_sb_put(out, sp, k);
        n -= k;
    }
}

void tf_repeat(dyn_sb_t* out, const char* g, size_t n)
{
    size_t len = strlen(g);
    while (n-- && !out->oom && out->n <= TF_OUT_MAX)
        dyn_sb_put(out, g, len);
}

typedef struct {
    tf_segs_t* v;
    const char* s;
    size_t base;
    int rc;
} tf_wrap_ud;

static void tf_seg_push(tf_segs_t* v, size_t off, size_t len, uint32_t w)
{
    v->v[v->n].off = (uint32_t)off;
    v->v[v->n].len = (uint32_t)len;
    v->v[v->n].w = w;
    v->n++;
}

static int tf_seg_reserve(tf_segs_t* v)
{
    if (v->n < v->cap)
        return 0;
    if (v->cap > TF_CELLS_MAX)
        return TF_E_BIG;
    {
        size_t nc = v->cap ? v->cap * 2 : 16;
        tf_seg_t* p = (tf_seg_t*)realloc(v->v, nc * sizeof *p);
        if (!p)
            return TF_E_NOMEM;
        v->v = p;
        v->cap = nc;
    }
    return 0;
}

static int tf_wrap_emit(void* ud, size_t off, size_t len)
{
    tf_wrap_ud* u = (tf_wrap_ud*)ud;
    u->rc = tf_tick(u->v->poll, &u->v->work, len + 64);
    if (!u->rc)
        u->rc = tf_seg_reserve(u->v);
    if (!u->rc)
        tf_seg_push(u->v, u->base + off, len, tf_width(u->s + off, len));
    return u->rc != 0;
}

int tf_split(tf_segs_t* v, const char* s, size_t n, uint32_t w, int wrap)
{
    size_t at = 0;
    uw_opts o = tf_uw();
    for (;;) {
        const char* nl = at < n ? (const char*)memchr(s + at, '\n', n - at) : NULL;
        size_t len = nl ? (size_t)(nl - (s + at)) : n - at;
        uint32_t lw = tf_width(s + at, len);
        int rc;
        if (lw <= w || !wrap) {
            rc = tf_seg_reserve(v);
            if (rc)
                return rc;
            tf_seg_push(v, at, len, lw);
        } else {
            tf_wrap_ud u;
            u.v = v;
            u.s = s + at;
            u.base = at;
            u.rc = 0;
            if (uw_wrap(&o, (const uint8_t*)s + at, len, w ? w : 1, UW_WRAP_HARD | UW_WRAP_TRIM, tf_wrap_emit, &u))
                return u.rc ? u.rc : TF_E_INVAL;
        }
        if (!nl)
            return 0;
        at += len + 1;
    }
}
