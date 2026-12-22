#include <math.h>

#include "../core/dyn-compress.h"
#include "../../tests/term/img-model.h"
#include "../../tests/term/img-diacritics.h"

#include <sanitizer/allocator_interface.h>

#define MAXN 16384

typedef struct {
    const uint8_t* p;
    size_t n, pos;
} bytes_t;

static bytes_t B;
static long live, fail_in;

static uint32_t rd(uint32_t n)
{
    uint32_t v = 0;
    if (B.pos < B.n)
        v = B.p[B.pos++];
    if (n > 256 && B.pos < B.n)
        v = v << 8 | B.p[B.pos++];
    if (n > 65536 && B.pos < B.n)
        v = v << 8 | B.p[B.pos++];
    if (n > 16777216 && B.pos < B.n)
        v = v << 8 | B.p[B.pos++];
    return n ? v % n : 0;
}

static void die(const char* m, const char* why)
{
    fprintf(stderr, "oracle: %s %s\n", m, why);
    abort();
}

static void* fz_alloc(void* p, size_t n)
{
    void* r;
    if (!n) {
        if (p)
            live--;
        free(p);
        return NULL;
    }
    if (fail_in > 0 && --fail_in == 0)
        return NULL;
    r = realloc(p, n);
    if (r && !p)
        live++;
    return r;
}

#define ENC(buf, n, ...)                                               \
    do {                                                               \
        char* O_ = NULL;                                               \
        size_t C_ = 0;                                                 \
        ptrdiff_t n1_;                                                 \
        size_t k_;                                                     \
        buf = NULL;                                                    \
        n = (__VA_ARGS__);                                             \
        if (n >= 0) {                                                  \
            buf = (char*)ima_malloc((size_t)n + 33);                   \
            memset(buf, 0xA5, (size_t)n + 33);                         \
            O_ = buf;                                                  \
            C_ = (size_t)n;                                            \
            n1_ = (__VA_ARGS__);                                       \
            if (n1_ != n)                                              \
                die("exact call differs from the size query", "");     \
            for (k_ = 0; k_ < 33; k_++)                                \
                if ((uint8_t)buf[(size_t)n + k_] != 0xA5)              \
                    die("wrote past cap", "");                         \
            if (n > 0) {                                               \
                memset(buf, 0xA5, (size_t)n + 33);                     \
                C_ = (size_t)n - 1;                                    \
                n1_ = (__VA_ARGS__);                                   \
                if (n1_ != n)                                          \
                    die("short call differs from the size query", ""); \
                for (k_ = (size_t)n - 1; k_ < (size_t)n + 33; k_++)    \
                    if ((uint8_t)buf[k_] != 0xA5)                      \
                        die("wrote past a short cap", "");             \
                memset(buf, 0, (size_t)n);                             \
                C_ = (size_t)n;                                        \
                n1_ = (__VA_ARGS__);                                   \
                if (n1_ != n)                                          \
                    die("third call differs", "");                     \
            }                                                          \
        } else if (n < IC_E_FORMAT || n > IC_E_RANGE)                  \
            die("unknown error code", "");                             \
        if (n >= 0)                                                    \
            buf[(size_t)n] = 0;                                        \
    } while (0)

static unsigned snap_model(unsigned v)
{
    unsigned pct = (v * 100 + 127) / 255;
    return (pct * 255 + 50) / 100;
}

static uint8_t* png_new(uint32_t w, uint32_t h, size_t total)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    uint8_t* p = (uint8_t*)ima_calloc(total < 33 ? 33 : total, 1);
    size_t i;
    memcpy(p, sig, 8);
    p[11] = 13;
    memcpy(p + 12, "IHDR", 4);
    p[16] = (uint8_t)(w >> 24);
    p[17] = (uint8_t)(w >> 16);
    p[18] = (uint8_t)(w >> 8);
    p[19] = (uint8_t)w;
    p[20] = (uint8_t)(h >> 24);
    p[21] = (uint8_t)(h >> 16);
    p[22] = (uint8_t)(h >> 8);
    p[23] = (uint8_t)h;
    p[24] = 8;
    p[25] = 6;
    for (i = 33; i < total; i++)
        p[i] = (uint8_t)rd(256);
    return p;
}

static void expect_key(const imk_t* t, int k, int64_t v, const char* what)
{
    if (!t->has[k] || t->v[k] != v)
        die("kitty key missing or wrong:", what);
}

static void kitty_send(void)
{
    ic_ksend_t s;
    char* b;
    ptrdiff_t n;
    uint8_t* data;
    uint8_t* z = NULL;
    size_t len, zn = 0, rawlen = 0;
    imk_t t;
    int valid = rd(4) != 0, i;
    memset(&s, 0, sizeof s);
    s.action = "tTf"[rd(3)];
    s.format = rd(3) == 0 ? IC_FMT_PNG : rd(2) ? IC_FMT_RGBA
                                               : IC_FMT_RGB;
    if (s.format != IC_FMT_PNG && s.action != 'f' && rd(3) == 0)
        s.format = rd(2) ? IC_FMT_INDEXED : IC_FMT_INDEXED_ALPHA;
    s.medium = IC_KM_DIRECT;
    if (s.format != IC_FMT_PNG) {
        s.width = 1 + (int)rd(24);
        s.height = 1 + (int)rd(24);
        len = (size_t)s.width * (size_t)s.height * (size_t)(s.format == IC_FMT_RGBA ? 4 : s.format == IC_FMT_RGB ? 3 : s.format == IC_FMT_INDEXED ? 1 : 2);
        data = (uint8_t*)ima_malloc(len ? len : 1);
        for (i = 0; (size_t)i < len; i++)
            data[i] = (uint8_t)rd(256);
    } else {
        len = 33 + (rd(3) == 0 ? rd(9000) : rd(200));
        data = png_new(1 + rd(500), 1 + rd(500), len);
    }
    s.place.id = s.action == 'f' ? 1 + rd(1000) : rd(1000);
    if (s.action == 'T') {
        s.place.cols = (int)rd(5);
        s.place.rows = (int)rd(5);
        if (rd(2)) {
            s.place.flags |= IC_KP_Z;
            s.place.z = (int)rd(2001) - 1000;
        }
        if (rd(3) == 0)
            s.place.flags |= IC_KP_NOMOVE;
        if (rd(5) == 0)
            s.place.flags |= IC_KP_VIRTUAL;
        s.place.quiet = (int)rd(3);
    }
    if (s.action == 'f') {
        s.frame.edit = rd(3);
        s.frame.base = rd(3);
    }
    if (!valid) {
        s.width = (int)rd(70000) - 3;
        s.height = (int)rd(70000) - 3;
        s.format = rd(2) ? (int)rd(130) : s.format;
        s.medium = rd(2) ? (int)(32 + rd(95)) : s.medium;
        s.size = rd(3) ? 0 : rd(100000);
        s.offset = rd(3) ? 0 : rd(100000);
        s.place.id = rd(3) ? s.place.id : rd(0x7fffffffu) * 2u + rd(2);
        s.place.number = rd(4) ? 0 : rd(100);
        s.place.cols = rd(2) ? s.place.cols : (int)rd(70000) - 2;
        s.place.parent_id = rd(5) ? 0 : rd(10);
        s.place.flags = rd(2) ? s.place.flags : rd(16);
        s.place.quiet = rd(2) ? s.place.quiet : (int)rd(5) - 1;
        if (rd(2))
            len = rd((uint32_t)len + 1);
        if (rd(3) == 0)
            s.inflated = rd(3) ? rd(4000) : IC_DATA_MAX + rd(3);
    }
    if (valid && rd(3) == 0) {
        dyn_outbuf_t ob = { NULL, 0, 0, (size_t)1 << 20, 0 };
        rawlen = len;
        if (ic_kitty_deflate(&s, data, len, &z, &zn) || s.inflated != len)
            die("valid deflate refused", "");
        if (dyn_zlib_inflate(z, zn, &ob) || ob.len != len || memcmp(ob.buf, data, len))
            die("deflate round trip differs", "");
        free(ob.buf);
        free(data);
        data = z;
        len = zn;
    }
    ENC(b, n, ic_kitty_send(O_, C_, &s, data, len));
    if (valid && n <= 0)
        die("valid transmission refused:", "");
    if (n > 0) {
        imk_read((const uint8_t*)b, (size_t)n, &t);
        if (t.bad)
            die("kitty reader rejects the output:", t.why);
        if (t.nseq > 1 && t.maxchunk != 4096)
            die("kitty chunks are not 4096 base64 bytes", "");
        if (s.medium == IC_KM_DIRECT) {
            if (t.n != len || (len && memcmp(t.data, data, len)))
                die("kitty payload differs from the input", "");
        }
        expect_key(&t, 'a', s.action, "a");
        expect_key(&t, 'f', s.format, "f");
        if (rawlen) {
            expect_key(&t, 'o', 'z', "o");
            if (s.format == IC_FMT_PNG)
                expect_key(&t, 'S', (int64_t)rawlen, "S");
        } else if (valid && (t.has['o'] || t.has['S']))
            die("o or S without compression", "");
        if (valid) {
            if (s.format != IC_FMT_PNG) {
                expect_key(&t, 's', s.width, "s");
                expect_key(&t, 'v', s.height, "v");
            }
            if (s.place.id)
                expect_key(&t, 'i', s.place.id, "i");
            if (s.action == 'T') {
                if (s.place.cols)
                    expect_key(&t, 'c', s.place.cols, "c");
                if (s.place.rows)
                    expect_key(&t, 'r', s.place.rows, "r");
                if (s.place.flags & IC_KP_Z)
                    expect_key(&t, 'z', s.place.z, "z");
                if (s.place.flags & IC_KP_NOMOVE)
                    expect_key(&t, 'C', 1, "C");
                if (s.place.flags & IC_KP_VIRTUAL)
                    expect_key(&t, 'U', 1, "U");
                if (s.place.quiet)
                    expect_key(&t, 'q', s.place.quiet, "q");
            }
        }
        for (i = 0; i < 128; i++)
            if (t.has[i] && !strchr("afstvSOiIpqomxywhXYcrzCUPQHV", i ? i : '?'))
                die("unknown kitty key", (char[2]) { (char)i, 0 });
        free(t.data);
    }
    free(b);
    free(data);
}

static void kitty_other(void)
{
    char* b;
    ptrdiff_t n;
    ic_kplace_t p;
    ic_kdelete_t d;
    ic_kanim_t a;
    ic_kcompose_t c;
    ic_kquery_t q;
    int which = (int)rd(5), valid = rd(3) != 0;
    memset(&p, 0, sizeof p);
    memset(&d, 0, sizeof d);
    memset(&a, 0, sizeof a);
    memset(&c, 0, sizeof c);
    memset(&q, 0, sizeof q);
    if (which == 0) {
        p.id = 1 + rd(100000);
        p.placement = rd(4);
        p.cols = (int)rd(50);
        p.rows = (int)rd(50);
        p.x = (int)rd(100);
        p.w = (int)rd(100);
        p.xoff = (int)rd(10);
        if (rd(2)) {
            p.flags |= IC_KP_Z;
            p.z = (int)rd(2001) - 1000;
        }
        if (!valid) {
            p.number = rd(3) ? 0 : rd(10);
            p.cols = (int)rd(2000000) - 5;
            p.flags = rd(32);
        }
        ENC(b, n, ic_kitty_place(O_, C_, &p));
        if (valid && n <= 0)
            die("valid place refused", "");
        if (n > 0) {
            if (n < 6 || b[0] != 0x1b || b[1] != '_' || b[2] != 'G' || b[n - 2] != 0x1b || b[n - 1] != '\\')
                die("place is not one APC", "");
            if (!strstr(b, "a=p"))
                die("place lacks a=p", "");
        }
    } else if (which == 1) {
        static const char W[] = "aAiInNcCfFpPqQrRxXyYzZ";
        d.what = valid ? W[rd(sizeof W - 1)] : (int)rd(128);
        d.id = rd(4) ? 1 + rd(100) : 0;
        d.number = rd(4) ? 0 : rd(100);
        d.placement = rd(3) ? 0 : rd(10);
        d.x = rd(50);
        d.y = d.x + rd(50);
        d.z = (int)rd(100) - 50;
        d.has_z = (int)rd(2);
        d.quiet = (int)rd(3);
        ENC(b, n, ic_kitty_delete(O_, C_, &d));
        if (n > 0) {
            if (b[0] != 0x1b || b[1] != '_' || b[2] != 'G' || b[n - 2] != 0x1b || b[n - 1] != '\\')
                die("delete is not one APC", "");
            if (!strstr(b, "a=d"))
                die("delete lacks a=d", "");
        }
    } else if (which == 2) {
        a.id = 1 + rd(1000);
        a.state = valid ? 1 + (int)rd(3) : (int)rd(6);
        a.edit = rd(3);
        a.gap = (int)rd(1000);
        a.has_gap = (int)rd(2);
        a.loops = rd(4);
        a.current = rd(3);
        ENC(b, n, ic_kitty_animate(O_, C_, &a));
        if (n > 0 && !strstr(b, "a=a"))
            die("animate lacks a=a", "");
    } else if (which == 3) {
        c.id = 1 + rd(1000);
        c.src = 1 + rd(4);
        c.dst = 1 + rd(4);
        c.w = (int)rd(50);
        c.h = (int)rd(50);
        c.sx = (int)rd(20);
        c.sy = (int)rd(20);
        c.dx = (int)rd(20);
        c.dy = (int)rd(20);
        c.overwrite = (int)rd(2);
        if (!valid)
            c.src = rd(3);
        ENC(b, n, ic_kitty_compose(O_, C_, &c));
        if (n > 0 && !strstr(b, "a=c"))
            die("compose lacks a=c", "");
    } else {
        q.id = 1 + rd(100000);
        q.feature = rd(2) ? 0 : "tTpfdc"[rd(6)];
        if (q.feature)
            q.place.cols = (int)rd(5);
        ENC(b, n, ic_kitty_query(O_, C_, &q));
        if (valid && n <= 0)
            die("valid query refused", "");
        if (n > 0 && !strstr(b, "a=q"))
            die("query lacks a=q", "");
    }
    if (n > 0) {
        char* z = (char*)ima_malloc((size_t)n + 1);
        size_t i, apcs = 0;
        memcpy(z, b, (size_t)n);
        z[n] = 0;
        for (i = 0; i + 2 < (size_t)n; i++)
            if (z[i] == 0x1b && z[i + 1] == '_' && z[i + 2] == 'G')
                apcs++;
        if (apcs != 1)
            die("not exactly one APC", "");
        free(z);
    }
    free(b);
}

static void placeholders(void)
{
    ic_kph_t p;
    char* b;
    ptrdiff_t n;
    int big = rd(40) == 0, rows, cols, x, y;
    size_t i, cells = 0, nl = 0;
    memset(&p, 0, sizeof p);
    p.id = rd(4) == 0 ? rd(0x7fffffffu) * 2u + rd(2) : rd(300);
    p.indexed = (int)rd(2);
    if (p.indexed)
        p.id &= 255;
    p.placement = rd(3) ? 0 : rd(0x1000000u);
    if (p.indexed)
        p.placement &= 255;
    if (!p.id)
        p.id = 1;
    p.cols = big ? 1 + (int)rd(297) : 1 + (int)rd(12);
    p.rows = big ? 1 + (int)rd(297) : 1 + (int)rd(12);
    cols = p.cols;
    rows = p.rows;
    ENC(b, n, ic_kitty_placeholders(O_, C_, &p));
    if (n <= 0)
        die("valid placeholders refused", "");
    for (i = 0; i + 3 < (size_t)n; i++)
        if (!memcmp(b + i, "\xf4\x8e\xbb\xae", 4)) {
            const uint8_t* q = (const uint8_t*)b + i + 4;
            uint32_t cp[3];
            int k;
            cells++;
            for (k = 0; k < 3; k++) {
                uint32_t c = 0;
                if ((q[0] & 0xe0) == 0xc0) {
                    c = (uint32_t)(q[0] & 0x1f) << 6 | (q[1] & 0x3f);
                    q += 2;
                } else if ((q[0] & 0xf0) == 0xe0) {
                    c = (uint32_t)(q[0] & 0x0f) << 12 | (uint32_t)(q[1] & 0x3f) << 6 | (q[2] & 0x3f);
                    q += 3;
                } else if ((q[0] & 0xf8) == 0xf0 && memcmp(q, "\xf4\x8e\xbb\xae", 4)) {
                    c = (uint32_t)(q[0] & 0x07) << 18 | (uint32_t)(q[1] & 0x3f) << 12 | (uint32_t)(q[2] & 0x3f) << 6 | (q[3] & 0x3f);
                    q += 4;
                } else
                    break;
                cp[k] = c;
            }
            y = (int)((cells - 1) / (size_t)cols);
            x = (int)((cells - 1) % (size_t)cols);
            if (k < 2 || cp[0] != IMG_DIAC[y] || cp[1] != IMG_DIAC[x])
                die("row or column diacritic wrong", "");
            if (k == 3 && cp[2] != IMG_DIAC[p.id >> 24])
                die("id high byte diacritic wrong", "");
            if (k == 2 && !p.indexed && (p.id >> 24))
                die("id high byte diacritic missing", "");
        } else if (b[i] == '\n')
            nl++;
    if (cells != (size_t)cols * (size_t)rows || nl != (size_t)rows - 1)
        die("placeholder cell or row count", "");
    free(b);
}

static unsigned img_value(uint8_t* px, int w, int h, int ch, int mode)
{
    int i, npal = mode == 0 ? 1 + (int)rd(6) : mode == 1 ? 2 + (int)rd(250)
                                                         : 200 + (int)rd(1000),
           x, y;
    uint8_t pal[1200][4];
    for (i = 0; i < npal; i++) {
        pal[i][0] = (uint8_t)rd(256);
        pal[i][1] = (uint8_t)rd(256);
        pal[i][2] = (uint8_t)rd(256);
        pal[i][3] = rd(4) ? 255 : (uint8_t)rd(256);
        if (rd(6) == 0)
            pal[i][3] = 0;
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t* p = px + ((size_t)y * (size_t)w + (size_t)x) * (size_t)ch;
            const uint8_t* c = pal[rd((uint32_t)npal)];
            p[0] = c[0];
            p[1] = c[1];
            p[2] = c[2];
            if (ch == 4)
                p[3] = c[3];
        }
    return (unsigned)npal;
}

static unsigned dist2(const uint8_t* a, const uint8_t* b)
{
    int d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    return (unsigned)(d0 * d0 + d1 * d1 + d2 * d2);
}

static void sixel_check(const ic_indexed_t* im, const char* b, ptrdiff_t n)
{
    ims_t t;
    int x, y;
    ims_decode((const uint8_t*)b, (size_t)n, &t);
    if (t.bad)
        die("sixel interpreter rejects the stream:", t.why);
    if (t.rw != im->w || t.rh != im->h)
        die("sixel raster differs", "");
    if (t.p2 != (im->transparent >= 0 ? 1 : 0))
        die("sixel P2 wrong", "");
    for (y = 0; y < im->h; y++)
        for (x = 0; x < im->w; x++) {
            int idx = im->idx[(size_t)y * (size_t)im->w + (size_t)x];
            size_t o = (size_t)y * (size_t)t.w + (size_t)x;
            if (idx == im->transparent) {
                if (t.painted[o])
                    die("transparent pixel painted", "");
            } else {
                if (!t.painted[o])
                    die("pixel not painted", "");
                if (t.rgb[o * 3] != snap_model(im->pal[idx][0]) || t.rgb[o * 3 + 1] != snap_model(im->pal[idx][1]) || t.rgb[o * 3 + 2] != snap_model(im->pal[idx][2]))
                    die("pixel colour differs", "");
            }
        }
    ims_free(&t);
}

static void sixel_pipeline(void)
{
    int w = 1 + (int)rd(rd(8) == 0 ? 200 : 40), h = 1 + (int)rd(rd(8) == 0 ? 100 : 30), ch = rd(2) ? 4 : 3, x, y, ncolors;
    uint8_t* px = (uint8_t*)ima_malloc(ima_mul3((size_t)w, (size_t)h, (size_t)ch));
    ic_img_t im;
    ic_quant_t q;
    ic_indexed_t ix;
    char* b;
    ptrdiff_t n;
    int rc;
    img_value(px, w, h, ch, (int)rd(3));
    im.px = px;
    im.w = w;
    im.h = h;
    im.channels = ch;
    im.stride = 0;
    memset(&q, 0, sizeof q);
    q.method = (int)rd(2);
    q.dither = (int)rd(3);
    q.colors = rd(3) == 0 ? 0 : 2 + (int)rd(255);
    q.alpha_cut = rd(3) ? 0 : 1 + (int)rd(255);
    q.has_bg = rd(4) == 0;
    q.bg[0] = (uint8_t)rd(256);
    q.bg[1] = (uint8_t)rd(256);
    q.bg[2] = (uint8_t)rd(256);
    q.alloc = fz_alloc;
    ncolors = q.colors ? q.colors : 256;
    live = 0;
    fail_in = rd(5) == 0 ? 1 + (long)rd(24) : 0;
    rc = ic_quantize(&ix, &im, &q);
    fail_in = 0;
    if (rc) {
        if (rc != IC_E_NOMEM || live != 0)
            die("quantize failed other than by allocation, or leaked", "");
        free(px);
        return;
    }
    if (ix.ncol < 1 || ix.ncol > ncolors || ix.w != w || ix.h != h)
        die("indexed image shape", "");
    if (ix.transparent >= ix.ncol)
        die("transparent index out of range", "");
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int idx = ix.idx[(size_t)y * (size_t)w + (size_t)x], op, i;
            uint8_t rgb[3];
            imq_px(&im, q.alpha_cut, q.has_bg, q.bg, x, y, rgb, &op);
            if (idx >= ix.ncol)
                die("index out of range", "");
            if (!op) {
                if (idx != ix.transparent)
                    die("transparent pixel not mapped to the transparent index", "");
            } else {
                if (idx == ix.transparent)
                    die("opaque pixel mapped to the transparent index", "");
                if (q.method == IC_Q_MEDIAN && q.dither == IC_D_NONE) {
                    unsigned best = ~0u, got = dist2(rgb, ix.pal[idx]);
                    for (i = 0; i < ix.ncol; i++)
                        if (i != ix.transparent && dist2(rgb, ix.pal[i]) < best)
                            best = dist2(rgb, ix.pal[i]);
                    if (sqrt((double)got) > sqrt((double)best) + 26.0)
                        die("median cut error bound", "");
                }
            }
        }
    {
        ic_indexed_t twin;
        rc = ic_quantize(&twin, &im, &q);
        if (rc || twin.ncol != ix.ncol || twin.transparent != ix.transparent || memcmp(twin.idx, ix.idx, (size_t)w * (size_t)h) || memcmp(twin.pal, ix.pal, (size_t)ix.ncol * 3))
            die("quantize not deterministic", "");
        ic_indexed_free(&twin, fz_alloc);
    }
    if (q.method == IC_Q_MEDIAN && q.dither == IC_D_NONE) {
        const char* mm = imq_median_map_check(&im, q.alpha_cut, q.has_bg, q.bg, ncolors, &ix);
        if (mm)
            die("median mapping:", mm);
    }
    ENC(b, n, ic_sixel(O_, C_, &ix, fz_alloc));
    if (n <= 0)
        die("sixel refused a quantised image", "");
    sixel_check(&ix, b, n);
    free(b);
    fail_in = 1 + (long)rd(12);
    n = ic_sixel(NULL, 0, &ix, fz_alloc);
    fail_in = 0;
    if (n < 0 && n != IC_E_NOMEM)
        die("sixel failed other than by allocation", "");
    ic_indexed_free(&ix, fz_alloc);
    if (live != 0)
        die("leak in quantise/sixel", "");
    free(px);
}

static void sixel_raw(void)
{
    ic_indexed_t ix;
    char* b;
    ptrdiff_t n;
    int bad = 0, i;
    size_t cnt;
    memset(&ix, 0, sizeof ix);
    ix.w = 1 + (int)rd(rd(10) == 0 ? 3000 : 60);
    ix.h = 1 + (int)rd(30);
    ix.ncol = 1 + (int)rd(256);
    ix.transparent = rd(2) ? -1 : (int)rd((uint32_t)ix.ncol);
    cnt = ima_mul((size_t)ix.w, (size_t)ix.h);
    ix.idx = (uint8_t*)ima_malloc(cnt);
    for (i = 0; i < 256; i++) {
        ix.pal[i][0] = (uint8_t)rd(256);
        ix.pal[i][1] = (uint8_t)rd(256);
        ix.pal[i][2] = (uint8_t)rd(256);
    }
    {
        int mode = (int)rd(4);
        uint8_t cur = 0;
        size_t k;
        for (k = 0; k < cnt; k++) {
            if (mode == 0 || rd(5) == 0)
                cur = (uint8_t)rd((uint32_t)ix.ncol);
            ix.idx[k] = mode == 3 ? (uint8_t)rd((uint32_t)ix.ncol) : cur;
        }
        if (rd(8) == 0) {
            ix.idx[rd((uint32_t)cnt)] = (uint8_t)(ix.ncol + (int)rd(256 - (unsigned)(ix.ncol > 255 ? 255 : ix.ncol)));
        }
    }
    for (i = 0; (size_t)i < cnt; i++)
        if (ix.idx[i] >= ix.ncol)
            bad = 1;
    ENC(b, n, ic_sixel(O_, C_, &ix, fz_alloc));
    if (bad && n != IC_E_INVAL)
        die("an index past ncol was accepted", "");
    if (!bad) {
        if (n <= 0)
            die("valid indexed image refused", "");
        sixel_check(&ix, b, n);
    }
    free(b);
    free(ix.idx);
}

static void cells(void)
{
    int w = 1 + (int)rd(rd(8) == 0 ? 300 : 40), h = 1 + (int)rd(rd(8) == 0 ? 200 : 30), ch = rd(2) ? 4 : 3, cols, rows, cx, cy, i;
    uint8_t* px = (uint8_t*)ima_malloc(ima_mul3((size_t)w, (size_t)h, (size_t)ch));
    ic_img_t im;
    ic_cells_t o;
    char* b;
    ptrdiff_t n;
    imc_t t;
    img_value(px, w, h, ch, (int)rd(3));
    im.px = px;
    im.w = w;
    im.h = h;
    im.channels = ch;
    im.stride = 0;
    memset(&o, 0, sizeof o);
    o.mode = (int)rd(3);
    o.cols = rd(2) ? 0 : (int)rd(40);
    o.rows = rd(2) ? 0 : (int)rd(20);
    o.alpha_cut = rd(3) ? 0 : 1 + (int)rd(255);
    o.has_bg = rd(4) == 0;
    o.bg[0] = (uint8_t)rd(256);
    o.bg[1] = (uint8_t)rd(256);
    o.bg[2] = (uint8_t)rd(256);
    o.profile.depth = rd(2) ? ANSI_DEPTH_TRUE : "\0\4\10\30"[rd(4)];
    if (ic_cells_dims(&im, &o, &cols, &rows))
        die("dims refused", "");
    if (cols < 1 || rows < 1)
        die("empty cell grid", "");
    if ((o.cols && cols > o.cols) || (o.rows && rows > o.rows))
        die("cell grid over the budget", "");
    ENC(b, n, ic_cells(O_, C_, &im, &o, fz_alloc));
    if (n <= 0)
        die("cells refused", "");
    if ((size_t)n > (size_t)cols * (size_t)rows * IC_CELL_BYTES + (size_t)rows * IC_ROW_BYTES)
        die("output over the documented bound", "");
    imc_decode((const uint8_t*)b, (size_t)n, o.profile.depth, &t);
    if (t.bad)
        die("cell reader rejects the output:", t.why);
    if (t.cols != cols || t.rows != rows)
        die("cell grid size differs from dims", "");
    for (cy = 0; cy < rows; cy++)
        for (cx = 0; cx < cols; cx++) {
            uint32_t cp = t.c[(size_t)cy * (size_t)cols + (size_t)cx].cp;
            int ok = cp == 0x20;
            if (o.mode == IC_C_HALF)
                ok = ok || cp == 0x2580 || cp == 0x2584;
            else if (o.mode == IC_C_QUAD)
                ok = ok || (cp >= 0x2596 && cp <= 0x259F) || cp == 0x2580 || cp == 0x2584 || cp == 0x2588 || cp == 0x258C || cp == 0x2590;
            else
                ok = ok || (cp >= 0x2800 && cp <= 0x28FF);
            if (!ok)
                die("glyph outside the mode's set", "");
        }
    imc_free(&t);
    free(b);
    live = 0;
    for (i = 0; i < 6; i++) {
        fail_in = 1 + (long)rd(20);
        n = ic_cells(NULL, 0, &im, &o, fz_alloc);
        fail_in = 0;
        if (n < 0 && n != IC_E_NOMEM)
            die("cells failed other than by allocation", "");
        if (live != 0)
            die("leak in cells", "");
    }
    free(px);
}

static void iterm(void)
{
    size_t len = 33 + (rd(4) == 0 ? rd(30000) : rd(300)), k;
    uint8_t* png = png_new(1 + rd(500), 1 + rd(500), len);
    ic_iterm_t o;
    char name[300], *b;
    ptrdiff_t n;
    int bad = rd(5) == 0;
    memset(&o, 0, sizeof o);
    if (rd(2)) {
        size_t nl = 1 + rd(255);
        for (k = 0; k < nl; k++)
            name[k] = (char)(0x20 + rd(0x5f));
        o.name = name;
        o.name_len = nl;
    }
    o.width.kind = (int)rd(4);
    o.width.n = o.width.kind ? 1 + (int)rd(o.width.kind == IC_DIM_PERCENT ? 100 : 65535) : 0;
    o.height.kind = (int)rd(4);
    o.height.n = o.height.kind ? 1 + (int)rd(o.height.kind == IC_DIM_PERCENT ? 100 : 65535) : 0;
    o.stretch = (int)rd(2);
    o.no_move = (int)rd(2);
    o.st = (int)rd(2);
    if (bad) {
        o.width.n = (int)rd(200000) - 3;
        png[(int)rd(33)] ^= (uint8_t)(1 + rd(255));
    }
    ENC(b, n, ic_iterm(O_, C_, &o, png, len));
    if (!bad && n <= 0)
        die("valid iterm2 refused", "");
    if (n > 0) {
        const char* p = b;
        const char* colon = memchr(b, ':', (size_t)n);
        uint8_t* back;
        long m;
        size_t term = o.st ? 2 : 1;
        if (strncmp(p, "\x1b]1337;File=", 12) || !colon || (size_t)n < term)
            die("iterm2 envelope", "");
        if (o.st ? (b[n - 2] != 0x1b || b[n - 1] != '\\') : b[n - 1] != 7)
            die("iterm2 terminator", "");
        back = (uint8_t*)ima_malloc(len + 4);
        m = imb_decode((const uint8_t*)colon + 1, (size_t)(b + n - colon - 1) - term, back);
        if (m < 0 || (size_t)m < len || (size_t)m > len + 2)
            die("iterm2 payload length", "");
        if (memcmp(back, png, len))
            die("iterm2 payload differs", "");
        free(back);
    }
    free(b);
    free(png);
}

static int model_alnum(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

typedef struct {
    uint64_t id, number, placement;
    int ok;
    char code[IC_REPLY_MAX], msg[IC_REPLY_MAX], val[128][32];
    int vlen[128];
} mreply_t;

static int model_reply(const uint8_t* p, size_t n, mreply_t* m)
{
    const uint8_t *e, *semi, *tok;
    size_t i, k;
    memset(m, 0, sizeof *m);
    if (!n || n > IC_REPLY_MAX)
        return 0;
    e = p + n;
    if (p[0] == 0x1b) {
        if (n < 4 || p[1] != '_' || e[-2] != 0x1b || e[-1] != '\\')
            return 0;
        p += 2;
        e -= 2;
    }
    if (p == e || *p++ != 'G' || !(semi = (const uint8_t*)memchr(p, ';', (size_t)(e - p))))
        return 0;
    tok = p;
    for (;;) {
        const uint8_t* comma = (const uint8_t*)memchr(tok, ',', (size_t)(semi - tok));
        const uint8_t* end = comma ? comma : semi;
        int key;
        if (end - tok < 3 || !model_alnum(tok[0]) || (tok[0] >= '0' && tok[0] <= '9') || tok[1] != '=')
            return 0;
        key = tok[0];
        if (m->vlen[key])
            return 0;
        for (i = 2; tok + i < end; i++)
            if (!model_alnum(tok[i]) && tok[i] != '-')
                return 0;
        m->vlen[key] = (int)(end - tok - 2);
        memcpy(m->val[key], tok + 2, m->vlen[key] < 31 ? (size_t)m->vlen[key] : 31);
        if (key == 'i' || key == 'I' || key == 'p') {
            uint64_t v = 0;
            for (i = 2; tok + i < end; i++) {
                if (tok[i] < '0' || tok[i] > '9' || (v = v * 10 + (uint64_t)(tok[i] - '0')) > 0xFFFFFFFFu)
                    return 0;
            }
            *(key == 'i' ? &m->id : key == 'I' ? &m->number : &m->placement) = v;
        }
        if (!comma)
            break;
        tok = comma + 1;
    }
    if ((!m->id && !m->number) || semi + 1 == e)
        return 0;
    for (i = 0; semi + 1 + i < e; i++)
        if (semi[1 + i] < 32 || semi[1 + i] >= 127)
            return 0;
    memcpy(m->msg, semi + 1, i);
    m->ok = !strcmp(m->msg, "OK");
    k = strspn(m->msg, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
    if (!m->ok && k && m->msg[k] == ':') {
        memcpy(m->code, m->msg, k);
        memmove(m->msg, m->msg + k + 1, i - k);
    }
    return 1;
}

static void kitty_reply(void)
{
    static const char* const tok[] = { "G", "i=", "I=", "p=", "e=", "r=", ",", ";", "OK", "ENOENT", ":", "msg", " ", "0", "7", "4294967295", "4294967296",
        "-", "=", "\x1b_", "\x1b\\", "\x07", "x" };
    static uint8_t in[IC_REPLY_MAX + 64];
    static mreply_t m;
    ic_kreply_t r;
    size_t n = 0, i;
    int mode = (int)rd(3), rc, want, k;
    if (mode == 0) {
        while (B.pos < B.n && n < 600)
            in[n++] = (uint8_t)rd(256);
    } else {
        if (mode == 2) {
            int wrap = (int)rd(2);
            unsigned id = 1 + rd(0xFFFFFF), ni = rd(2) ? 1 + rd(100) : 0, np = rd(2) ? 1 + rd(100) : 0;
            const char *code = rd(2) ? "OK" : "EINVAL:bad ", *tail = rd(2) ? "" : "tail";
            char num[24] = "", pl[24] = "";
            if (ni)
                snprintf(num, sizeof num, ",I=%u", ni - 1);
            if (np)
                snprintf(pl, sizeof pl, ",p=%u", np - 1);
            n = (size_t)snprintf((char*)in, sizeof in, "%sGi=%u%s%s;%s%s%s", wrap ? "\x1b_" : "", id, num, pl, code, tail, wrap ? "\x1b\\" : "");
            if (rd(3) == 0)
                in[rd((uint32_t)n)] = (uint8_t)rd(256);
        } else
            while (B.pos < B.n && n < 300) {
                const char* t = tok[rd((uint32_t)(sizeof tok / sizeof tok[0]))];
                memcpy(in + n, t, strlen(t));
                n += strlen(t);
            }
    }
    {
        uint8_t* exact = (uint8_t*)ima_malloc(n ? n : 1);
        memcpy(exact, in, n);
        rc = ic_kitty_reply(exact, n, &r);
        free(exact);
    }
    want = model_reply(in, n, &m);
    if ((rc == 0) != want)
        die("reply accepted differently from the model", "");
    if (rc)
        return;
    if (r.id != m.id || r.number != m.number || r.placement != m.placement || r.ok != m.ok)
        die("reply fields differ", "");
    if (r.code_len != strlen(m.code) || memcmp(in + r.code, m.code, r.code_len) || r.msg_len != strlen(m.msg) || memcmp(in + r.msg, m.msg, r.msg_len))
        die("reply message differs", "");
    for (i = 0; i < IC_REPLY_KEYS; i++) {
        k = (int)(i < 26 ? 'a' + i : 'A' + i - 26);
        if (r.val_len[i] != m.vlen[k] || memcmp(in + r.val[i], m.val[k], r.val_len[i] < 31 ? r.val_len[i] : 31))
            die("reply key differs", "");
    }
}

static long drift;

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    int sel;
    if (size < 4)
        return 0;
    if (size > MAXN)
        size = MAXN;
    if (!IMG_DIAC[0])
        img_diac_load();
    before = __sanitizer_get_current_allocated_bytes();
    B.p = data;
    B.n = size;
    B.pos = 0;
    sel = (int)rd(9);
    switch (sel) {
    case 0:
    case 1:
        kitty_send();
        break;
    case 2:
        kitty_other();
        break;
    case 3:
        placeholders();
        break;
    case 4:
    case 5:
        sixel_pipeline();
        break;
    case 6:
        if (rd(2))
            sixel_raw();
        else
            cells();
        break;
    case 7:
        if (rd(2))
            iterm();
        else
            cells();
        break;
    default:
        kitty_reply();
        break;
    }
    drift += (long)__sanitizer_get_current_allocated_bytes() - (long)before;
    if (drift > 4096)
        die("leak", "");
    return 0;
}
