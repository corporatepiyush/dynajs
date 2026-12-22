/*
 * test_imgcells_core.c -- src/core/image-cells (dyn-image-cells.h): kitty graphics, sixel, iTerm2 and half-block/quadrant/braille encoders behind dyna:term image.
 *
 * Sources: kitty graphics protocol (sw.kovidgoyal.net/kitty/graphics-protocol: keys, chunking at 4096 base64 bytes, delete specifiers, animation a=f/a=a/a=c,
 * a=q probes, unicode placeholders U+10EEEE with rowcolumn-diacritics.txt), DEC VT330/VT340 Programmer Reference chapter 14 (DCS q, raster attributes,
 * #Pc;2;Pr;Pg;Pb percent colours, !Pn RLE, $ and -), iTerm2 OSC 1337 File=, Unicode block elements U+2580..259F and braille U+2800..28FF.
 *
 * [png]      IHDR check: goldens and every field mutated against an independent rule table; truncated inputs; size caps.
 * [kitty]    goldens (spec examples: 1x1 RGB, a=T with placement keys, the a=q probe and the e= feature query, placeholder rows for id 42 and 33554474),
 *            chunk boundaries 0..3 bytes around 3072 and 4096 multiples, every control-key combination validated, decoded back by an independent APC reader.
 * [sixel]    goldens, then random indexed images through ic_sixel and an independent DEC interpreter (every pixel, palette percent lattice, P2, raster size).
 * [quant]    exact path is lossless up to the percent lattice, median cut and fixed grids stay inside their error bounds, dithers keep the mean, determinism.
 * [cells]    half/quadrant/braille against brute-force references (best two-colour partition, luminance split), resampling, alpha, profiles 0/4/8/24.
 * [iterm]    goldens and an independent OSC reader.
 * [alloc]    failing allocation n of every allocating entry point: IC_E_NOMEM, nothing leaked, no partial output.
 * [limits]   0, 1, max, max+1 for every dimension and count; size queries and short buffers never write past cap.
 * Seeded loops use tests/lib/dyn-fuzzkit.h (DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies).
 * MUTANTS: see the report of the patch (each red here or in test_imgcells_fuzz).
 */
#include <stdarg.h>
#include "dyn-image-cells.h"

#include "../lib/dyn-fuzzkit.h"
#include "img-model.h"
#include "dyn-compress.h"
#ifdef IMK_ZLIB
#include <zlib.h>
#endif

#include <time.h>
#include <math.h>

void simd_init(void);

static long live_allocs, alloc_calls, fail_at;

static void* count_alloc(void* p, size_t n)
{
    if (!n) {
        if (p)
            live_allocs--;
        free(p);
        return NULL;
    }
    alloc_calls++;
    if (fail_at && alloc_calls == fail_at)
        return NULL;
    if (!p)
        live_allocs++;
    return realloc(p, n);
}

#define ENCODE(buf, len, CALL)                                                                  \
    do {                                                                                        \
        char* O_ = NULL;                                                                        \
        size_t C_ = 0;                                                                          \
        ptrdiff_t n0_, n1_;                                                                     \
        buf = NULL;                                                                             \
        n0_ = (CALL);                                                                           \
        len = n0_;                                                                              \
        if (n0_ >= 0) {                                                                         \
            size_t k_;                                                                          \
            buf = (char*)ima_malloc((size_t)n0_ + 33);                                          \
            memset(buf, 0xA5, (size_t)n0_ + 33);                                                \
            O_ = buf;                                                                           \
            C_ = (size_t)n0_;                                                                   \
            n1_ = (CALL);                                                                       \
            FK_CHECK(n1_ == n0_, "exact call returned %td, size query %td", n1_, n0_);          \
            for (k_ = 0; k_ < 33; k_++)                                                         \
                FK_CHECK((uint8_t)buf[(size_t)n0_ + k_] == 0xA5, "wrote past cap at +%zu", k_); \
            if (n0_ > 0) {                                                                      \
                char* sv_ = (char*)ima_malloc((size_t)n0_);                                     \
                memcpy(sv_, buf, (size_t)n0_);                                                  \
                memset(buf, 0xA5, (size_t)n0_ + 33);                                            \
                C_ = (size_t)n0_ - 1;                                                           \
                n1_ = (CALL);                                                                   \
                FK_CHECK(n1_ == n0_, "short buffer returned %td", n1_);                         \
                for (k_ = (size_t)n0_ - 1; k_ < (size_t)n0_ + 33; k_++)                         \
                    FK_CHECK((uint8_t)buf[k_] == 0xA5, "short buffer wrote at %zu", k_);        \
                memcpy(buf, sv_, (size_t)n0_);                                                  \
                free(sv_);                                                                      \
            }                                                                                   \
        }                                                                                       \
    } while (0)

static int streq(const char* a, ptrdiff_t n, const char* b)
{
    return (size_t)n == strlen(b) && !memcmp(a, b, (size_t)n);
}

static void show_esc(const char* s, ptrdiff_t n)
{
    ptrdiff_t i;
    for (i = 0; i < n && i < 300; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 27)
            printf("\\e");
        else if (c < 32 || c > 126)
            printf("\\x%02x", c);
        else
            putchar(c);
    }
    printf("\n");
}

#define GOLDEN(buf, n, want)                                         \
    do {                                                             \
        FK_CHECK(streq(buf, n, want), "golden mismatch for " #want); \
        if (!streq(buf, n, want)) {                                  \
            printf("  got : ");                                      \
            show_esc(buf, n);                                        \
        }                                                            \
    } while (0)

static uint8_t* png_hdr(uint32_t w, uint32_t h, uint8_t depth, uint8_t ct, uint8_t comp, uint8_t filt, uint8_t inter, size_t total)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    uint8_t* p = (uint8_t*)ima_calloc(total < 33 ? 33 : total, 1);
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
    p[24] = depth;
    p[25] = ct;
    p[26] = comp;
    p[27] = filt;
    p[28] = inter;
    return p;
}

static int png_model(uint32_t w, uint32_t h, int depth, int ct, int comp, int filt, int inter)
{
    int ok_depth = 0;
    if (comp || filt || inter > 1)
        return IC_E_FORMAT;
    switch (ct) {
    case 0:
        ok_depth = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
        break;
    case 2:
    case 4:
    case 6:
        ok_depth = depth == 8 || depth == 16;
        break;
    case 3:
        ok_depth = depth == 1 || depth == 2 || depth == 4 || depth == 8;
        break;
    default:
        break;
    }
    if (!ok_depth || !w || !h)
        return IC_E_FORMAT;
    if (w > 65535 || h > 65535 || (uint64_t)w * h > ((uint64_t)1 << 25))
        return IC_E_RANGE;
    return 0;
}

static void t_png(void)
{
    fk_rng_t r = fk_stream("png");
    uint8_t* p;
    int w = 0, h = 0, rc;
    unsigned long it;
    static const uint32_t dims[] = { 0, 1, 2, 255, 256, 4096, 8192, 4096 * 2, 65535, 65536, 0x7fffffffu, 0xffffffffu };
    p = png_hdr(300, 200, 8, 6, 0, 0, 0, 64);
    rc = ic_png_info(p, 64, &w, &h);
    FK_CHECK(rc == 0 && w == 300 && h == 200, "plain header: rc %d %dx%d", rc, w, h);
    FK_CHECK(ic_png_info(p, 33, NULL, NULL) == 0, "exactly 33 bytes is enough, outputs optional");
    FK_CHECK(ic_png_info(p, 32, NULL, NULL) == IC_E_FORMAT, "32 bytes is short");
    FK_CHECK(ic_png_info(p, 0, NULL, NULL) == IC_E_FORMAT, "empty");
    FK_CHECK(ic_png_info(NULL, 100, NULL, NULL) == IC_E_FORMAT, "NULL");
    p[0] = 0x88;
    FK_CHECK(ic_png_info(p, 64, NULL, NULL) == IC_E_FORMAT, "bad signature byte 0");
    p[0] = 0x89;
    p[11] = 12;
    FK_CHECK(ic_png_info(p, 64, NULL, NULL) == IC_E_FORMAT, "IHDR length 12");
    p[11] = 13;
    p[8] = 1;
    FK_CHECK(ic_png_info(p, 64, NULL, NULL) == IC_E_FORMAT, "IHDR length high byte");
    p[8] = 0;
    memcpy(p + 12, "IHDS", 4);
    FK_CHECK(ic_png_info(p, 64, NULL, NULL) == IC_E_FORMAT, "chunk type");
    free(p);
    for (it = 0; it < fk_iters(4000); it++) {
        uint32_t pw = fk_chance(&r, 70) ? dims[fk_below(&r, sizeof dims / sizeof dims[0])] : fk_below(&r, 70000), ph = fk_chance(&r, 70) ? dims[fk_below(&r, sizeof dims / sizeof dims[0])] : fk_below(&r, 70000);
        int d = fk_chance(&r, 60) ? (1 << fk_below(&r, 5)) : (int)fk_below(&r, 20), ct = fk_chance(&r, 70) ? (int)(fk_below(&r, 4) * 2 - (fk_chance(&r, 25) ? 0 : 0)) : (int)fk_below(&r, 9);
        int comp = fk_chance(&r, 90) ? 0 : (int)fk_below(&r, 3), filt = fk_chance(&r, 90) ? 0 : (int)fk_below(&r, 3), inter = fk_chance(&r, 70) ? (int)fk_below(&r, 2) : (int)fk_below(&r, 4);
        int want = png_model(pw, ph, d, ct, comp, filt, inter), got;
        p = png_hdr(pw, ph, (uint8_t)d, (uint8_t)ct, (uint8_t)comp, (uint8_t)filt, (uint8_t)inter, 40);
        w = h = -7;
        got = ic_png_info(p, 40, &w, &h);
        FK_CHECK(got == want, "ihdr %ux%u depth %d ct %d comp %d filt %d inter %d: got %d want %d", pw, ph, d, ct, comp, filt, inter, got, want);
        if (got == 0)
            FK_CHECK((uint32_t)w == pw && (uint32_t)h == ph, "dims %dx%d vs %ux%u", w, h, pw, ph);
        else
            FK_CHECK(w == -7 && h == -7, "outputs touched on failure");
        free(p);
    }
    p = png_hdr(8192, 4096, 8, 6, 0, 0, 0, 33);
    FK_CHECK(ic_png_info(p, 33, NULL, NULL) == 0, "8192x4096 is exactly IC_PIXELS_MAX");
    free(p);
    p = png_hdr(8193, 4096, 8, 6, 0, 0, 0, 33);
    FK_CHECK(ic_png_info(p, 33, NULL, NULL) == IC_E_RANGE, "8193x4096 is over IC_PIXELS_MAX");
    free(p);
}

static ic_ksend_t base_send(int action, int format, int w, int h)
{
    ic_ksend_t s;
    memset(&s, 0, sizeof s);
    s.action = action;
    s.format = format;
    s.width = w;
    s.height = h;
    return s;
}

static void t_kitty_golden(void)
{
    char* b;
    ptrdiff_t n;
    uint8_t red[3] = { 255, 0, 0 }, px[12] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255 };
    ic_ksend_t s = base_send('t', 24, 1, 1);
    ic_kquery_t q;
    ic_kplace_t pl;
    ic_kph_t ph;
    ic_kdelete_t d;
    ic_kanim_t a;
    ic_kcompose_t c;
    s.place.id = 1;
    ENCODE(b, n, ic_kitty_send(O_, C_, &s, red, 3));
    GOLDEN(b, n, "\x1b_Ga=t,f=24,s=1,v=1,i=1;/wAA\x1b\\");
    free(b);
    s = base_send('T', 24, 2, 2);
    s.place.id = 7;
    s.place.cols = 4;
    s.place.flags = IC_KP_NOMOVE | IC_KP_Z;
    s.place.z = -1;
    ENCODE(b, n, ic_kitty_send(O_, C_, &s, px, 12));
    GOLDEN(b, n, "\x1b_Ga=T,f=24,s=2,v=2,i=7,c=4,z=-1,C=1;/wAAAP8AAAD/////\x1b\\");
    free(b);
    s.place.quiet = 2;
    s.place.placement = 3;
    s.place.flags |= IC_KP_VIRTUAL;
    s.place.rows = 2;
    s.place.x = 1;
    s.place.y = 2;
    s.place.w = 3;
    s.place.h = 4;
    s.place.xoff = 5;
    s.place.yoff = 6;
    ENCODE(b, n, ic_kitty_send(O_, C_, &s, px, 12));
    GOLDEN(b, n, "\x1b_Ga=T,f=24,s=2,v=2,i=7,p=3,q=2,x=1,y=2,w=3,h=4,X=5,Y=6,c=4,r=2,z=-1,U=1,C=1;/wAAAP8AAAD/////\x1b\\");
    free(b);
    s = base_send('T', 24, 1, 1);
    s.place.id = 9;
    s.place.flags = IC_KP_RELATIVE;
    s.place.parent_id = 4;
    s.place.parent_placement = 2;
    s.place.hoff = -3;
    s.place.voff = 5;
    ENCODE(b, n, ic_kitty_send(O_, C_, &s, red, 3));
    GOLDEN(b, n, "\x1b_Ga=T,f=24,s=1,v=1,i=9,P=4,Q=2,H=-3,V=5;/wAA\x1b\\");
    free(b);
    memset(&q, 0, sizeof q);
    q.id = 31;
    ENCODE(b, n, ic_kitty_query(O_, C_, &q));
    GOLDEN(b, n, "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\");
    free(b);
    q.feature = 'T';
    q.place.flags = IC_KP_VIRTUAL | IC_KP_NOMOVE;
    ENCODE(b, n, ic_kitty_query(O_, C_, &q));
    GOLDEN(b, n, "\x1b_Ga=q,i=31,e=T,U=1,C=1\x1b\\");
    free(b);
    memset(&pl, 0, sizeof pl);
    pl.id = 5;
    pl.placement = 2;
    pl.cols = 10;
    pl.rows = 3;
    ENCODE(b, n, ic_kitty_place(O_, C_, &pl));
    GOLDEN(b, n, "\x1b_Ga=p,i=5,p=2,c=10,r=3\x1b\\");
    free(b);
    memset(&pl, 0, sizeof pl);
    pl.number = 8;
    pl.flags = IC_KP_Z;
    ENCODE(b, n, ic_kitty_place(O_, C_, &pl));
    GOLDEN(b, n, "\x1b_Ga=p,I=8,z=0\x1b\\");
    free(b);
    memset(&d, 0, sizeof d);
    d.what = 'a';
    ENCODE(b, n, ic_kitty_delete(O_, C_, &d));
    GOLDEN(b, n, "\x1b_Ga=d,d=a\x1b\\");
    free(b);
    d.what = 'I';
    d.id = 5;
    d.placement = 2;
    ENCODE(b, n, ic_kitty_delete(O_, C_, &d));
    GOLDEN(b, n, "\x1b_Ga=d,d=I,i=5,p=2\x1b\\");
    free(b);
    memset(&d, 0, sizeof d);
    d.what = 'Q';
    d.x = 3;
    d.y = 4;
    d.z = -2;
    d.has_z = 1;
    d.quiet = 1;
    ENCODE(b, n, ic_kitty_delete(O_, C_, &d));
    GOLDEN(b, n, "\x1b_Ga=d,d=Q,x=3,y=4,z=-2,q=1\x1b\\");
    free(b);
    memset(&d, 0, sizeof d);
    d.what = 'r';
    d.x = 10;
    d.y = 4000000000u;
    ENCODE(b, n, ic_kitty_delete(O_, C_, &d));
    GOLDEN(b, n, "\x1b_Ga=d,d=r,x=10,y=4000000000\x1b\\");
    free(b);
    memset(&a, 0, sizeof a);
    a.id = 2;
    a.state = IC_KS_LOOP;
    a.edit = 3;
    a.gap = 100;
    a.has_gap = 1;
    a.current = 2;
    a.loops = 5;
    ENCODE(b, n, ic_kitty_animate(O_, C_, &a));
    GOLDEN(b, n, "\x1b_Ga=a,i=2,s=3,r=3,z=100,c=2,v=5\x1b\\");
    free(b);
    memset(&c, 0, sizeof c);
    c.id = 2;
    c.src = 1;
    c.dst = 2;
    c.dx = 4;
    c.dy = 5;
    c.w = 6;
    c.h = 7;
    c.sx = 8;
    c.sy = 9;
    c.overwrite = 1;
    ENCODE(b, n, ic_kitty_compose(O_, C_, &c));
    GOLDEN(b, n, "\x1b_Ga=c,i=2,r=1,c=2,x=4,y=5,w=6,h=7,X=8,Y=9,C=1\x1b\\");
    free(b);
    s = base_send('f', 24, 1, 1);
    s.place.id = 2;
    s.frame.x = 3;
    s.frame.y = 4;
    s.frame.base = 1;
    s.frame.edit = 2;
    s.frame.gap = -1;
    s.frame.has_gap = 1;
    s.frame.overwrite = 1;
    s.frame.bg = 0xFF0000FFu;
    s.frame.has_bg = 1;
    ENCODE(b, n, ic_kitty_send(O_, C_, &s, red, 3));
    GOLDEN(b, n, "\x1b_Ga=f,f=24,s=1,v=1,i=2,x=3,y=4,c=1,r=2,z=-1,X=1,Y=4278190335;/wAA\x1b\\");
    free(b);
    ph.id = 42;
    ph.placement = 0;
    ph.cols = 2;
    ph.rows = 2;
    ph.indexed = 1;
    ENCODE(b, n, ic_kitty_placeholders(O_, C_, &ph));
    GOLDEN(b, n,
        "\x1b[0;38;5;42m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d\x1b[0m\n"
        "\x1b[0;38;5;42m\xf4\x8e\xbb\xae\xcc\x8d\xcc\x85\xf4\x8e\xbb\xae\xcc\x8d\xcc\x8d\x1b[0m");
    free(b);
    ph.id = 42u + (2u << 24);
    ph.indexed = 0;
    ph.placement = 7;
    ph.cols = 1;
    ph.rows = 1;
    ENCODE(b, n, ic_kitty_placeholders(O_, C_, &ph));
    GOLDEN(b, n, "\x1b[0;38;2;0;0;42;58;2;0;0;7m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xcc\x8e\x1b[0m");
    free(b);
    s = base_send('t', 100, 0, 0);
    s.place.id = 13;
    {
        uint8_t* big = png_hdr(10, 10, 8, 6, 0, 0, 0, 9000);
        char* tail;
        size_t i, nch = 0;
        imk_t k;
        ENCODE(b, n, ic_kitty_send(O_, C_, &s, big, 9000));
        FK_CHECK(!strncmp(b, "\x1b_Ga=t,f=100,i=13,m=1;", 22), "first chunk header");
        for (i = 0; i + 1 < (size_t)n; i++)
            if (b[i] == 0x1b && b[i + 1] == '_')
                nch++;
        FK_CHECK(nch == 3, "9000 bytes are 3 chunks, got %zu", nch);
        tail = strstr(b + 22, "\x1b_Gm=1;");
        FK_CHECK(tail != NULL, "middle chunk carries only m=1");
        FK_CHECK(strstr(b, "\x1b_Gm=0;") != NULL, "last chunk carries only m=0");
        imk_read((const uint8_t*)b, (size_t)n, &k);
        FK_CHECK(!k.bad && k.n == 9000 && !memcmp(k.data, big, 9000) && k.maxchunk == 4096, "decoded %zu bad %d %s maxchunk %d", k.n, k.bad, k.why, k.maxchunk);
        free(k.data);
        free(b);
        free(big);
    }
}

static void t_kitty_chunks(void)
{
    fk_rng_t r = fk_stream("kitty-chunks");
    static const size_t edges[] = { 1, 2, 3, 4, 3071, 3072, 3073, 3074, 6143, 6144, 6145, 9215, 9216, 9217, 12288, 12289, 100000, 3 * 4096 * 3 };
    size_t i;
    for (i = 0; i < sizeof edges / sizeof edges[0] + fk_iters(300); i++) {
        size_t len = i < sizeof edges / sizeof edges[0] ? edges[i] : 1 + fk_size(&r, 70000);
        int fmt = i % 3 == 0 ? 100 : i % 3 == 1 ? 24
                                                : 32,
            w, h, act = i % 5 == 4 ? 'f' : i % 2 ? 'T'
                                                 : 't';
        uint8_t* d;
        ic_ksend_t s;
        char* b;
        ptrdiff_t n;
        imk_t k;
        if (fmt == 100) {
            d = png_hdr(1 + (uint32_t)(len % 100), 1 + (uint32_t)(len % 77), 8, 6, 0, 0, 0, len < 33 ? 33 : len);
            len = len < 33 ? 33 : len;
            w = h = 0;
        } else {
            int bpp = fmt == 24 ? 3 : 4;
            w = 1 + (int)(len % 211);
            h = 1 + (int)((len / 211) % 97);
            len = (size_t)w * (size_t)h * (size_t)bpp;
            d = (uint8_t*)ima_malloc(len);
            fk_bytes(&r, d, len);
        }
        s = base_send(act, fmt, w, h);
        s.place.id = 1 + fk_below(&r, 1000);
        if (act == 'f')
            s.frame.edit = 2;
        ENCODE(b, n, ic_kitty_send(O_, C_, &s, d, len));
        FK_CHECK(n > 0, "send len %zu fmt %d -> %td", len, fmt, n);
        if (n > 0) {
            imk_read((const uint8_t*)b, (size_t)n, &k);
            FK_CHECK(!k.bad, "reader rejects len %zu fmt %d act %c: %s", len, fmt, act, k.why);
            FK_CHECK(k.n == len && (!len || !memcmp(k.data, d, len)), "payload round trip len %zu fmt %d", len, fmt);
            FK_CHECK(k.has['a'] && k.v['a'] == act && k.has['f'] && k.v['f'] == fmt, "keys a=%c f=%d", act, fmt);
            free(k.data);
        }
        free(b);
        free(d);
    }
}

static ptrdiff_t send_rc(const ic_ksend_t* s, const uint8_t* d, size_t n)
{
    return ic_kitty_send(NULL, 0, s, d, n);
}

#define EXPECT_RC(call, want, what)                                             \
    do {                                                                        \
        ptrdiff_t rc_ = (call);                                                 \
        FK_CHECK(rc_ == (want), "%s: got %td want %d", what, rc_, (int)(want)); \
    } while (0)

static void t_kitty_validation(void)
{
    uint8_t px[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    uint8_t* png = png_hdr(5, 5, 8, 6, 0, 0, 0, 40);
    ic_ksend_t s = base_send('t', 24, 2, 2);
    ic_ksend_t t;
    const char* path = "/var/img/a/tty-graphics-protocol-x.png";
    FK_CHECK(send_rc(&s, px, 12) > 0, "baseline send");
    EXPECT_RC(send_rc(&s, px, 11), IC_E_RANGE, "RGB 2x2 needs exactly 12 bytes (11)");
    EXPECT_RC(send_rc(&s, px, 13), IC_E_RANGE, "RGB 2x2 needs exactly 12 bytes (13)");
    EXPECT_RC(send_rc(&s, px, 0), IC_E_INVAL, "no data");
    EXPECT_RC(send_rc(&s, NULL, 12), IC_E_INVAL, "NULL data");
    t = s;
    t.action = 'x';
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "bad action");
    t = s;
    t.action = 'p';
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "a=p is not a send");
    t = s;
    t.format = 9;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "format 9 is not offered");
    t = s;
    t.format = 0;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "format 0");
    t = s;
    t.medium = 'x';
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "bad medium");
    t = s;
    t.place.id = 1;
    t.place.number = 1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "i and I together");
    t = s;
    t.place.placement = 4;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "p without an id");
    t = s;
    t.place.id = 1;
    t.place.placement = 4;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "a=t carries no placement id");
    t = s;
    t.place.quiet = 3;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "q=3");
    t.place.quiet = -1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "q=-1");
    t = s;
    t.place.cols = 3;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "placement key on a=t");
    t = s;
    t.frame.x = 1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "frame key on a=t");
    t = s;
    t.size = 5;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "S with direct medium");
    t = s;
    t.offset = 5;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "O with direct medium");
    t = s;
    t.width = 0;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_RANGE, "width 0");
    t.width = 65536;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_RANGE, "width max+1");
    t.width = -1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_RANGE, "width -1");
    t = s;
    t.width = 8193;
    t.height = 4096;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_RANGE, "pixels over the cap");
    t = s;
    t.format = 100;
    EXPECT_RC(send_rc(&t, png, 40), IC_E_INVAL, "PNG with s and v");
    t.width = t.height = 0;
    EXPECT_RC(send_rc(&t, px, 16), IC_E_FORMAT, "PNG that is not a PNG");
    EXPECT_RC(send_rc(&t, png, 40) > 0 ? 1 : 0, 1, "PNG ok");
    png[16] = 0xff;
    EXPECT_RC(send_rc(&t, png, 40), IC_E_RANGE, "PNG with a huge width");
    t = base_send('T', 24, 2, 2);
    t.place.flags = 16;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "unknown placement flag");
    t.place.flags = IC_KP_RELATIVE;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "relative without a parent");
    t.place.parent_id = 3;
    EXPECT_RC(send_rc(&t, px, 12) > 0 ? 1 : 0, 1, "relative with a parent");
    t.place.flags |= IC_KP_VIRTUAL;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "relative and virtual");
    t.place.flags = IC_KP_RELATIVE;
    t.place.hoff = IC_POS_MAX + 1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "hoff max+1");
    t.place.hoff = -IC_POS_MAX;
    t.place.voff = IC_POS_MAX;
    EXPECT_RC(send_rc(&t, px, 12) > 0 ? 1 : 0, 1, "hoff/voff at the limits");
    t = base_send('T', 24, 2, 2);
    t.place.parent_id = 3;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "parent without the flag");
    t = base_send('T', 24, 2, 2);
    t.place.z = 3;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "z without the flag");
    t.place.z = 0;
    t.place.flags = IC_KP_Z;
    EXPECT_RC(send_rc(&t, px, 12) > 0 ? 1 : 0, 1, "z = 0 with the flag");
    t = base_send('T', 24, 2, 2);
    t.place.cols = IC_DIM_MAX + 1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "cols max+1");
    t.place.cols = IC_DIM_MAX;
    EXPECT_RC(send_rc(&t, px, 12) > 0 ? 1 : 0, 1, "cols max");
    t.place.cols = -1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "cols -1");
    t = base_send('f', 24, 2, 2);
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "frame without an image id");
    t.place.id = 4;
    t.frame.gap = 5;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "gap without has_gap");
    t.frame.has_gap = 1;
    EXPECT_RC(send_rc(&t, px, 12) > 0 ? 1 : 0, 1, "frame with gap");
    t.frame.bg = 4;
    t.frame.has_bg = 0;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "bg without has_bg");
    t = base_send('f', 24, 2, 2);
    t.place.id = 4;
    t.place.placement = 1;
    EXPECT_RC(send_rc(&t, px, 12), IC_E_INVAL, "frame with a placement id");
    t = base_send('t', 24, 2, 2);
    t.medium = 'f';
    EXPECT_RC(send_rc(&t, (const uint8_t*)"rel/path.rgb", 12), IC_E_INVAL, "relative path");
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a\x01.rgb", 6), IC_E_INVAL, "control byte in a path");
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a\0b", 4), IC_E_INVAL, "NUL byte in a path");
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a\x7f", 3), IC_E_INVAL, "DEL in a path");
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a/b.rgb", 8) > 0 ? 1 : 0, 1, "absolute file path");
    t.size = 12;
    t.offset = 4;
    {
        char* b;
        ptrdiff_t n;
        ENCODE(b, n, ic_kitty_send(O_, C_, &t, (const uint8_t*)"/a/b.rgb", 8));
        GOLDEN(b, n, "\x1b_Ga=t,f=24,t=f,s=2,v=2,S=12,O=4;L2EvYi5yZ2I=\x1b\\");
        free(b);
    }
    t.size = IC_DATA_MAX + 1;
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a/b.rgb", 8), IC_E_INVAL, "S over the data cap");
    t.size = 0;
    t.offset = ((size_t)1 << 48) + 1;
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/a/b.rgb", 8), IC_E_INVAL, "O over its cap");
    t.offset = 0;
    t.medium = 't';
    EXPECT_RC(send_rc(&t, (const uint8_t*)"/var/img/x.rgb", 10), IC_E_INVAL, "temp file without tty-graphics-protocol in the path");
    EXPECT_RC(send_rc(&t, (const uint8_t*)path, strlen(path)) > 0 ? 1 : 0, 1, "temp file with the tag");
    t.medium = 's';
    EXPECT_RC(send_rc(&t, (const uint8_t*)"shm-name", 8) > 0 ? 1 : 0, 1, "shared memory name");
    {
        uint8_t* big = (uint8_t*)ima_calloc(IC_PATH_MAX + 2, 1);
        memset(big, 'a', IC_PATH_MAX + 1);
        big[0] = '/';
        t.medium = 'f';
        EXPECT_RC(send_rc(&t, big, IC_PATH_MAX) > 0 ? 1 : 0, 1, "path at the limit");
        EXPECT_RC(send_rc(&t, big, IC_PATH_MAX + 1), IC_E_INVAL, "path max+1");
        free(big);
    }
    free(png);
}

static void t_kitty_other(void)
{
    ic_kplace_t p;
    ic_kdelete_t d;
    ic_kanim_t a;
    ic_kcompose_t c;
    ic_kquery_t q;
    ic_kph_t ph;
    char* b;
    ptrdiff_t n;
    static const char kinds[] = "aAiInNcCfFpPqQrRxXyYzZ";
    const char* k;
    memset(&p, 0, sizeof p);
    EXPECT_RC(ic_kitty_place(NULL, 0, &p), IC_E_INVAL, "place without an id");
    p.id = 1;
    p.number = 2;
    EXPECT_RC(ic_kitty_place(NULL, 0, &p), IC_E_INVAL, "place with i and I");
    p.number = 0;
    p.x = IC_SIDE_MAX + 1;
    EXPECT_RC(ic_kitty_place(NULL, 0, &p), IC_E_INVAL, "x max+1");
    p.x = IC_SIDE_MAX;
    EXPECT_RC(ic_kitty_place(NULL, 0, &p) > 0 ? 1 : 0, 1, "x max");
    memset(&d, 0, sizeof d);
    for (k = kinds; *k; k++) {
        int up = (*k | 0x20) != *k;
        d.what = *k;
        memset(&d.id, 0, sizeof d - offsetof(ic_kdelete_t, id));
        switch (*k | 0x20) {
        case 'i':
            d.id = 3;
            break;
        case 'n':
            d.number = 3;
            break;
        case 'p':
            d.x = 2;
            d.y = 2;
            break;
        case 'q':
            d.x = 2;
            d.y = 2;
            d.z = 1;
            d.has_z = 1;
            break;
        case 'r':
            d.x = 2;
            d.y = 9;
            break;
        case 'x':
            d.x = 2;
            break;
        case 'y':
            d.y = 2;
            break;
        case 'z':
            d.z = -4;
            d.has_z = 1;
            break;
        default:
            break;
        }
        ENCODE(b, n, ic_kitty_delete(O_, C_, &d));
        FK_CHECK(n > 0 && !strncmp(b, "\x1b_Ga=d,d=", 9) && b[9] == *k, "delete %c -> %td", *k, n);
        free(b);
        (void)up;
        d.quiet = 2;
        EXPECT_RC(ic_kitty_delete(NULL, 0, &d) > 0 ? 1 : 0, 1, "delete with quiet");
        d.quiet = 0;
        d.number = (*k | 0x20) == 'n' ? d.number : 5;
        if ((*k | 0x20) != 'n' && (*k | 0x20) != 'f')
            EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "a field the specifier does not use");
    }
    memset(&d, 0, sizeof d);
    d.what = 'i';
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "d=i without an id");
    d.what = 'n';
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "d=n without a number");
    d.what = 'p';
    d.x = 1;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "d=p without y (cells are 1-based)");
    d.what = 'z';
    d.x = 0;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "d=z without z");
    d.what = 'r';
    d.x = 5;
    d.y = 4;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_RANGE, "d=r with x > y");
    d.what = 'x';
    d.y = 0;
    d.x = IC_DIM_MAX + 1;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_RANGE, "column max+1");
    d.x = IC_DIM_MAX;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d) > 0 ? 1 : 0, 1, "column max");
    d.what = 'b';
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "unknown specifier");
    d.what = 0;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "specifier 0");
    d.what = 'a' + 256;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "specifier outside a byte");
    d.what = '\x01' | 0x20;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "specifier that only matches after |0x20");
    d.what = 'a';
    d.x = 0;
    d.z = 1;
    EXPECT_RC(ic_kitty_delete(NULL, 0, &d), IC_E_INVAL, "z without has_z");
    memset(&a, 0, sizeof a);
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a), IC_E_INVAL, "animate without an id");
    a.id = 1;
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a), IC_E_INVAL, "animate without any action key");
    a.number = 2;
    a.state = 1;
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a), IC_E_INVAL, "animate with i and I");
    a.number = 0;
    a.state = 4;
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a), IC_E_INVAL, "state 4");
    a.state = 1;
    a.gap = 3;
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a), IC_E_INVAL, "gap without has_gap");
    a.gap = 0;
    EXPECT_RC(ic_kitty_animate(NULL, 0, &a) > 0 ? 1 : 0, 1, "animate stop");
    a.id = 0;
    a.number = 77;
    ENCODE(b, n, ic_kitty_animate(O_, C_, &a));
    GOLDEN(b, n, "\x1b_Ga=a,I=77,s=1\x1b\\");
    free(b);
    memset(&c, 0, sizeof c);
    c.id = 1;
    EXPECT_RC(ic_kitty_compose(NULL, 0, &c), IC_E_INVAL, "compose without frames");
    c.src = 1;
    c.dst = 2;
    EXPECT_RC(ic_kitty_compose(NULL, 0, &c) > 0 ? 1 : 0, 1, "compose minimal");
    c.w = IC_SIDE_MAX + 1;
    EXPECT_RC(ic_kitty_compose(NULL, 0, &c), IC_E_INVAL, "w max+1");
    c.w = 0;
    c.number = 2;
    EXPECT_RC(ic_kitty_compose(NULL, 0, &c), IC_E_INVAL, "compose with i and I");
    memset(&q, 0, sizeof q);
    EXPECT_RC(ic_kitty_query(NULL, 0, &q), IC_E_INVAL, "query without an id");
    q.id = 1;
    q.feature = 'x';
    EXPECT_RC(ic_kitty_query(NULL, 0, &q), IC_E_INVAL, "unknown feature action");
    for (k = "acdfpqtT"; *k; k++) {
        q.feature = *k;
        EXPECT_RC(ic_kitty_query(NULL, 0, &q) > 0 ? 1 : 0, 1, "feature action");
    }
    q.feature = 0;
    q.place.cols = 3;
    EXPECT_RC(ic_kitty_query(NULL, 0, &q), IC_E_INVAL, "probe with placement keys");
    memset(&ph, 0, sizeof ph);
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_INVAL, "placeholders without an id");
    ph.id = 1;
    ph.cols = ph.rows = 1;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph) > 0 ? 1 : 0, 1, "1x1");
    ph.cols = IC_PLACEHOLDERS;
    ph.rows = IC_PLACEHOLDERS;
    ENCODE(b, n, ic_kitty_placeholders(O_, C_, &ph));
    FK_CHECK(n > 0, "297x297");
    free(b);
    ph.cols = IC_PLACEHOLDERS + 1;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_INVAL, "cols max+1");
    ph.cols = 0;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_INVAL, "cols 0");
    ph.cols = 1;
    ph.indexed = 1;
    ph.id = 256;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_RANGE, "indexed id 256");
    ph.id = 255;
    ph.placement = 256;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_RANGE, "indexed placement 256");
    ph.indexed = 0;
    ph.id = 0xFFFFFFFFu;
    ph.placement = 0x1000000u;
    EXPECT_RC(ic_kitty_placeholders(NULL, 0, &ph), IC_E_RANGE, "placement above 24 bits");
    ph.placement = 0xFFFFFFu;
    ENCODE(b, n, ic_kitty_placeholders(O_, C_, &ph));
    {
        static const char head[] = "\x1b[0;38;2;255;255;255;58;2;255;255;255m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85";
        FK_CHECK(n > (ptrdiff_t)sizeof head && !memcmp(b, head, sizeof head - 1), "id with every bit set starts like the 24-bit form");
    }
    free(b);
}

#include "img-diacritics.h"

extern const uint32_t ic_diacritics[IC_PLACEHOLDERS];

static void model_utf8(char* o, size_t* n, uint32_t c)
{
    if (c < 0x80)
        o[(*n)++] = (char)c;
    else if (c < 0x800) {
        o[(*n)++] = (char)(0xC0 | (c >> 6));
        o[(*n)++] = (char)(0x80 | (c & 63));
    } else if (c < 0x10000) {
        o[(*n)++] = (char)(0xE0 | (c >> 12));
        o[(*n)++] = (char)(0x80 | ((c >> 6) & 63));
        o[(*n)++] = (char)(0x80 | (c & 63));
    } else {
        o[(*n)++] = (char)(0xF0 | (c >> 18));
        o[(*n)++] = (char)(0x80 | ((c >> 12) & 63));
        o[(*n)++] = (char)(0x80 | ((c >> 6) & 63));
        o[(*n)++] = (char)(0x80 | (c & 63));
    }
}

static int reply_of(const char* s, ic_kreply_t* r)
{
    return ic_kitty_reply((const uint8_t*)s, strlen(s), r);
}

static int field_is(const char* s, size_t off, size_t len, const char* want)
{
    return strlen(want) == len && !memcmp(s + off, want, len);
}

static void t_kitty_reply(void)
{
    static const char* const bad[] = { "", "G", "Gi=1", "Gi=1;", "Gi=1OK", "Hi=1;OK", "G;OK", "Gp=3;OK", "Gi=0;OK", "Gi=;OK", "Gi=1,;OK", "Gi=1,i=2;OK",
        "Gi=4294967296;OK", "Gi=-1;OK", "Gi=1x;OK", "G1=1;OK", "Gi:1;OK", "Gi=1;O\x07K", "Gi=1;OK\x1b", "\x1b_Gi=1;OK", "\x1b_Gi=1;OK\x1b\\x",
        "\x1b]Gi=1;OK\x1b\\", "\x1b_\x1b\\", "\x1b\\" };
    const char* s = "\x1b_Gi=99,I=13,p=7;OK\x1b\\";
    ic_kreply_t r;
    static uint8_t big[IC_REPLY_MAX + 1];
    size_t i, head;
    FK_CHECK(reply_of(s, &r) == 0 && r.ok && r.id == 99 && r.number == 13 && r.placement == 7 && !r.code_len && field_is(s, r.msg, r.msg_len, "OK"), "ok reply");
    s = "Gi=31;ENOENT:Put command refers to non-existent image: x;y";
    FK_CHECK(reply_of(s, &r) == 0 && !r.ok && r.id == 31 && field_is(s, r.code, r.code_len, "ENOENT")
            && field_is(s, r.msg, r.msg_len, "Put command refers to non-existent image: x;y"), "error reply");
    s = "Gi=31;something odd: here";
    FK_CHECK(reply_of(s, &r) == 0 && !r.ok && !r.code_len && field_is(s, r.msg, r.msg_len, "something odd: here"), "error without a code");
    s = "Gi=4294967295,e=f,r=1,z=-3;OK";
    FK_CHECK(reply_of(s, &r) == 0 && r.id == 4294967295u && field_is(s, r.val['e' - 'a'], r.val_len['e' - 'a'], "f")
            && field_is(s, r.val['r' - 'a'], r.val_len['r' - 'a'], "1") && field_is(s, r.val['z' - 'a'], r.val_len['z' - 'a'], "-3") && !r.val_len['X' - 'A' + 26], "feature reply keys");
    s = "GI=5;OK";
    FK_CHECK(reply_of(s, &r) == 0 && r.number == 5 && !r.id, "number only");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        FK_CHECK(reply_of(bad[i], &r) == IC_E_FORMAT, "bad reply %zu accepted", i);
    FK_CHECK(ic_kitty_reply((const uint8_t*)"Gi=1;O\0K", 8, &r) == IC_E_FORMAT, "NUL in the message");
    FK_CHECK(ic_kitty_reply(NULL, 4, &r) == IC_E_FORMAT, "null input");
    memset(big, 'x', sizeof big);
    head = (size_t)snprintf((char*)big, sizeof big, "Gi=1;");
    big[head] = 'x';
    FK_CHECK(ic_kitty_reply(big, IC_REPLY_MAX, &r) == 0 && r.msg_len == IC_REPLY_MAX - head, "longest reply");
    FK_CHECK(ic_kitty_reply(big, IC_REPLY_MAX + 1, &r) == IC_E_BIG, "one over the cap");
}

static void t_kitty_deflate(void)
{
    static uint8_t raw[40000], back[40000];
    static char out[200000];
    ic_ksend_t o;
    uint8_t *z = NULL, *png = NULL;
    size_t zn = 0, i;
    ptrdiff_t n;
    for (i = 0; i < sizeof raw; i++)
        raw[i] = (uint8_t)((i / 7) ^ (i / 4096));
    memset(&o, 0, sizeof o);
    o.action = IC_KA_TRANSMIT;
    o.format = IC_FMT_RGBA;
    o.width = 100;
    o.height = 100;
    FK_CHECK(ic_kitty_deflate(&o, raw, sizeof raw, &z, &zn) == 0 && o.inflated == sizeof raw && zn > 0 && zn < sizeof raw, "deflate");
    {
        dyn_outbuf_t ob = { NULL, 0, 0, sizeof back, 0 };
        FK_CHECK(dyn_zlib_inflate(z, zn, &ob) == 0 && ob.len == sizeof raw && !memcmp(ob.buf, raw, sizeof raw), "round trip");
        free(ob.buf);
    }
#ifdef IMK_ZLIB
    {
        uLongf blen = sizeof back;
        FK_CHECK(uncompress(back, &blen, z, (uLong)zn) == Z_OK && blen == sizeof raw && !memcmp(back, raw, sizeof raw), "system zlib reads it");
    }
#else
    (void)back;
#endif
    n = ic_kitty_send(out, sizeof out, &o, z, zn);
    FK_CHECK(n > 0 && !memcmp(out, "\x1b_Ga=t,f=32,o=z,s=100,v=100", 27), "o=z keys");
    free(z);
    FK_CHECK(ic_kitty_deflate(&o, raw, sizeof raw, &z, &zn) == IC_E_INVAL, "already deflated");
    o.inflated = sizeof raw - 1;
    FK_CHECK(ic_kitty_send(out, sizeof out, &o, raw, 10) == IC_E_RANGE, "inflated size must match the pixels");
    o.inflated = IC_DATA_MAX + 1;
    FK_CHECK(ic_kitty_send(NULL, 0, &o, raw, 10) == IC_E_BIG, "inflated over the cap");
    o.width = 8192;
    o.height = 4096;
    o.inflated = IC_DATA_MAX;
    FK_CHECK(ic_kitty_send(NULL, 0, &o, raw, IC_DEFLATED_MAX) > 0, "largest deflated size");
    FK_CHECK(ic_kitty_send(NULL, 0, &o, raw, IC_DEFLATED_MAX + 1) == IC_E_BIG, "deflated over the cap");
    memset(&o, 0, sizeof o);
    o.action = IC_KA_TRANSMIT;
    o.format = IC_FMT_INDEXED;
    o.width = 100;
    o.height = 100;
    FK_CHECK(ic_kitty_deflate(&o, raw, 10001, &z, &zn) == IC_E_RANGE && !z && !o.inflated, "raw size is checked before deflating");
    o.medium = IC_KM_SHM;
    FK_CHECK(ic_kitty_deflate(&o, (const uint8_t*)"/x", 2, &z, &zn) == IC_E_INVAL, "direct only");
    o.medium = 0;
    n = ic_kitty_send(out, sizeof out, &o, raw, 10000);
    FK_CHECK(n > 0 && !memcmp(out, "\x1b_Ga=t,f=8,s=100,v=100,m=1;", 26), "indexed keys");
    o.format = IC_FMT_INDEXED_ALPHA;
    FK_CHECK(ic_kitty_send(out, sizeof out, &o, raw, 20000) > 0 && ic_kitty_send(out, sizeof out, &o, raw, 10000) == IC_E_RANGE, "two bytes per pixel");
    o.action = IC_KA_FRAME;
    o.place.id = 1;
    FK_CHECK(ic_kitty_send(out, sizeof out, &o, raw, 20000) == IC_E_INVAL, "no indexed frames");
    memset(&o, 0, sizeof o);
    o.action = IC_KA_TRANSMIT;
    o.format = IC_FMT_PNG;
    png = png_hdr(3, 2, 8, 6, 0, 0, 0, 4000);
    FK_CHECK(ic_kitty_deflate(&o, png, 4000, &z, &zn) == 0, "png deflate");
    n = ic_kitty_send(out, sizeof out, &o, z, zn);
    FK_CHECK(n > 0 && !memcmp(out, "\x1b_Ga=t,f=100,o=z,S=4000;", 23), "png carries its inflated size");
    free(z);
    free(png);
    {
        ic_kquery_t q;
        static const struct {
            int f;
            const char* want;
        } probe[] = { { 0, "\x1b_Gi=3,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\" }, { IC_FMT_INDEXED, "\x1b_Gi=3,s=1,v=1,a=q,t=d,f=8;AA==\x1b\\" },
            { IC_FMT_INDEXED_ALPHA, "\x1b_Gi=3,s=1,v=1,a=q,t=d,f=16;AAA=\x1b\\" }, { IC_FMT_RGBA, "\x1b_Gi=3,s=1,v=1,a=q,t=d,f=32;AAAAAA==\x1b\\" } };
        memset(&q, 0, sizeof q);
        q.id = 3;
        for (i = 0; i < 4; i++) {
            q.format = probe[i].f;
            n = ic_kitty_query(out, sizeof out, &q);
            FK_CHECK(n == (ptrdiff_t)strlen(probe[i].want) && !memcmp(out, probe[i].want, (size_t)n), "probe %zu", i);
        }
        q.format = IC_FMT_PNG;
        FK_CHECK(ic_kitty_query(out, sizeof out, &q) == IC_E_INVAL, "no png probe");
        q.format = IC_FMT_RGB;
        q.feature = 't';
        FK_CHECK(ic_kitty_query(out, sizeof out, &q) == IC_E_INVAL, "no format on a keys query");
    }
}

static void t_placeholders(void)
{
    fk_rng_t r = fk_stream("placeholders");
    unsigned long it;
    int i;
    for (i = 0; i < IC_PLACEHOLDERS; i++)
        FK_CHECK(ic_diacritics[i] == IMG_DIAC[i], "diacritic %d: %x vs pinned %x", i, ic_diacritics[i], IMG_DIAC[i]);
    for (i = 1; i < IC_PLACEHOLDERS; i++)
        FK_CHECK(IMG_DIAC[i] > IMG_DIAC[i - 1], "table is ascending at %d", i);
    for (it = 0; it < fk_iters(400); it++) {
        ic_kph_t ph;
        char *exp = (char*)ima_malloc(2000000), *b;
        size_t en = 0, row, col;
        ptrdiff_t n;
        int third;
        memset(&ph, 0, sizeof ph);
        ph.indexed = fk_chance(&r, 30);
        ph.id = ph.indexed ? 1 + fk_below(&r, 255) : fk_chance(&r, 30) ? 1 + fk_below(&r, 255)
                                                                       : (uint32_t)fk_next(&r) | 1;
        ph.placement = fk_chance(&r, 50) ? 0 : ph.indexed ? fk_below(&r, 256)
                                                          : (uint32_t)fk_next(&r) & 0xFFFFFFu;
        ph.cols = 1 + (int)fk_below(&r, fk_chance(&r, 20) ? IC_PLACEHOLDERS : 6);
        ph.rows = 1 + (int)fk_below(&r, fk_chance(&r, 20) ? IC_PLACEHOLDERS : 6);
        third = !ph.indexed && (ph.id >> 24) != 0;
        for (row = 0; row < (size_t)ph.rows; row++) {
            char sg[96];
            int sn;
            if (row)
                exp[en++] = '\n';
            char fgs[24];
            if (ph.indexed)
                snprintf(fgs, sizeof fgs, ph.id < 8 ? "%u" : ph.id < 16 ? "%u"
                                                                        : "38;5;%u",
                    ph.id < 8 ? 30 + ph.id : ph.id < 16 ? 90 + ph.id - 8
                                                        : ph.id);
            else
                fgs[0] = 0;
            if (ph.placement && !ph.indexed)
                sn = snprintf(sg, sizeof sg, "\x1b[0;38;2;%u;%u;%u;58;2;%u;%u;%um", (ph.id >> 16) & 255, (ph.id >> 8) & 255, ph.id & 255, (ph.placement >> 16) & 255, (ph.placement >> 8) & 255, ph.placement & 255);
            else if (!ph.placement && !ph.indexed)
                sn = snprintf(sg, sizeof sg, "\x1b[0;38;2;%u;%u;%um", (ph.id >> 16) & 255, (ph.id >> 8) & 255, ph.id & 255);
            else if (!ph.placement)
                sn = snprintf(sg, sizeof sg, "\x1b[0;%sm", fgs);
            else
                sn = snprintf(sg, sizeof sg, "\x1b[0;%s;58;5;%um", fgs, ph.placement);
            memcpy(exp + en, sg, (size_t)sn);
            en += (size_t)sn;
            for (col = 0; col < (size_t)ph.cols; col++) {
                model_utf8(exp, &en, 0x10EEEE);
                model_utf8(exp, &en, IMG_DIAC[row]);
                model_utf8(exp, &en, IMG_DIAC[col]);
                if (third)
                    model_utf8(exp, &en, IMG_DIAC[ph.id >> 24]);
            }
            memcpy(exp + en, "\x1b[0m", 4);
            en += 4;
        }
        ENCODE(b, n, ic_kitty_placeholders(O_, C_, &ph));
        FK_CHECK((size_t)n == en && !memcmp(b, exp, en), "placeholders id %u pl %u %dx%d indexed %d differ from the model (%td vs %zu)", ph.id, ph.placement, ph.cols, ph.rows, ph.indexed, n, en);
        free(b);
        free(exp);
    }
}

static unsigned snap_model(unsigned v)
{
    unsigned pct = (v * 100 + 127) / 255;
    return (pct * 255 + 50) / 100;
}

static ic_indexed_t rnd_indexed(fk_rng_t* r, int w, int h, int ncol, int tid, int pattern)
{
    ic_indexed_t im;
    int i, x, y;
    memset(&im, 0, sizeof im);
    im.w = w;
    im.h = h;
    im.ncol = ncol;
    im.transparent = tid;
    im.idx = (uint8_t*)ima_malloc((size_t)w * (size_t)h);
    for (i = 0; i < ncol; i++) {
        im.pal[i][0] = (uint8_t)fk_next(r);
        im.pal[i][1] = (uint8_t)fk_next(r);
        im.pal[i][2] = (uint8_t)fk_next(r);
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int v;
            if (pattern == 0)
                v = (int)fk_below(r, (uint32_t)ncol);
            else if (pattern == 1)
                v = (x / 5 + y / 7) % ncol;
            else if (pattern == 2)
                v = x > 0 && fk_chance(r, 85) ? im.idx[(size_t)y * (size_t)w + (size_t)x - 1] : (int)fk_below(r, (uint32_t)ncol);
            else
                v = y > 0 && fk_chance(r, 80) ? im.idx[(size_t)(y - 1) * (size_t)w + (size_t)x] : (int)fk_below(r, (uint32_t)ncol);
            im.idx[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)v;
        }
    return im;
}

static void check_sixel_against_model(const ic_indexed_t* im, const char* b, ptrdiff_t n, const char* what)
{
    ims_t t;
    int x, y;
    ims_decode((const uint8_t*)b, (size_t)n, &t);
    FK_CHECK(!t.bad, "%s: interpreter rejects the stream: %s", what, t.why);
    if (t.bad) {
        ims_free(&t);
        return;
    }
    FK_CHECK(t.rw == im->w && t.rh == im->h, "%s: raster %dx%d vs %dx%d", what, t.rw, t.rh, im->w, im->h);
    FK_CHECK(t.p2 == (im->transparent >= 0 ? 1 : 0), "%s: P2 %d", what, t.p2);
    for (y = 0; y < im->h; y++)
        for (x = 0; x < im->w; x++) {
            int idx = im->idx[(size_t)y * (size_t)im->w + (size_t)x];
            size_t o = (size_t)y * (size_t)t.w + (size_t)x;
            if (idx == im->transparent) {
                FK_CHECK(!t.painted[o], "%s: transparent pixel (%d,%d) was painted", what, x, y);
            } else {
                FK_CHECK(t.painted[o], "%s: pixel (%d,%d) idx %d was not painted", what, x, y, idx);
                if (t.painted[o])
                    FK_CHECK(t.rgb[o * 3] == snap_model(im->pal[idx][0]) && t.rgb[o * 3 + 1] == snap_model(im->pal[idx][1]) && t.rgb[o * 3 + 2] == snap_model(im->pal[idx][2]), "%s: pixel (%d,%d) idx %d colour %d,%d,%d", what, x, y, idx, t.rgb[o * 3], t.rgb[o * 3 + 1], t.rgb[o * 3 + 2]);
            }
        }
    ims_free(&t);
}

static void t_sixel(void)
{
    fk_rng_t r = fk_stream("sixel");
    ic_indexed_t im;
    char* b;
    ptrdiff_t n;
    unsigned long it;
    memset(&im, 0, sizeof im);
    im.w = 10;
    im.h = 1;
    im.ncol = 1;
    im.transparent = -1;
    im.idx = (uint8_t*)ima_calloc(10, 1);
    ENCODE(b, n, ic_sixel(O_, C_, &im, NULL));
    GOLDEN(b, n, "\x1bP0;0;0q\"1;1;10;1#0;2;0;0;0!10@\x1b\\");
    free(b);
    im.w = 3;
    ENCODE(b, n, ic_sixel(O_, C_, &im, NULL));
    GOLDEN(b, n, "\x1bP0;0;0q\"1;1;3;1#0;2;0;0;0@@@\x1b\\");
    free(b);
    im.w = 4;
    ENCODE(b, n, ic_sixel(O_, C_, &im, NULL));
    GOLDEN(b, n, "\x1bP0;0;0q\"1;1;4;1#0;2;0;0;0!4@\x1b\\");
    free(b);
    free(im.idx);
    im.w = 6;
    im.h = 1;
    im.ncol = 2;
    im.transparent = 0;
    im.pal[1][0] = 255;
    im.pal[1][1] = 128;
    im.pal[1][2] = 0;
    im.idx = (uint8_t*)ima_calloc(6, 1);
    im.idx[0] = 1;
    im.idx[5] = 1;
    ENCODE(b, n, ic_sixel(O_, C_, &im, NULL));
    GOLDEN(b, n, "\x1bP0;1;0q\"1;1;6;1#1;2;100;50;0@!4?@\x1b\\");
    free(b);
    free(im.idx);
    im.w = 2;
    im.h = 7;
    im.ncol = 2;
    im.transparent = -1;
    im.idx = (uint8_t*)ima_calloc(14, 1);
    memset(im.idx + 12, 1, 2);
    im.idx[1] = 1;
    ENCODE(b, n, ic_sixel(O_, C_, &im, NULL));
    GOLDEN(b, n, "\x1bP0;0;0q\"1;1;2;7#0;2;0;0;0~}$#1;2;100;50;0?@-#1@@\x1b\\");
    free(b);
    free(im.idx);
    for (it = 0; it < fk_iters(600); it++) {
        int w = 1 + (int)fk_size(&r, fk_chance(&r, 5) ? 300 : 40), h = 1 + (int)fk_size(&r, 30), nc = fk_chance(&r, 20) ? 256 : 1 + (int)fk_below(&r, 40);
        int tid = fk_chance(&r, 40) ? (int)fk_below(&r, (uint32_t)nc) : -1;
        ic_indexed_t m = rnd_indexed(&r, w, h, nc, tid, (int)fk_below(&r, 4));
        ENCODE(b, n, ic_sixel(O_, C_, &m, NULL));
        FK_CHECK(n > 0, "sixel -> %td", n);
        if (n > 0)
            check_sixel_against_model(&m, b, n, "random indexed");
        free(b);
        free(m.idx);
    }
}

static uint8_t* rnd_rgba(fk_rng_t* r, int w, int h, int ch, int kind)
{
    uint8_t* p = (uint8_t*)ima_malloc(ima_mul3((size_t)w, (size_t)h, (size_t)ch));
    int x, y, c;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t* q = p + ((size_t)y * (size_t)w + (size_t)x) * (size_t)ch;
            if (kind == 0) {
                for (c = 0; c < ch; c++)
                    q[c] = (uint8_t)fk_next(r);
            } else if (kind == 1) {
                q[0] = (uint8_t)(x * 255 / (w > 1 ? w - 1 : 1));
                q[1] = (uint8_t)(y * 255 / (h > 1 ? h - 1 : 1));
                q[2] = (uint8_t)((x + y) * 255 / (w + h > 2 ? w + h - 2 : 1));
                if (ch == 4)
                    q[3] = 255;
            } else {
                q[0] = (uint8_t)(x * 255 / (w > 1 ? w - 1 : 1)) ^ (uint8_t)fk_below(r, 6);
                q[1] = (uint8_t)(y * 255 / (h > 1 ? h - 1 : 1)) ^ (uint8_t)fk_below(r, 6);
                q[2] = (uint8_t)(128 + 100 * ((x / 3 + y / 3) & 1)) ^ (uint8_t)fk_below(r, 4);
                if (ch == 4)
                    q[3] = 255;
            }
        }
    return p;
}

static int dist2(const uint8_t* a, const uint8_t* b)
{
    int d = 0, i;
    for (i = 0; i < 3; i++)
        d += (a[i] - b[i]) * (a[i] - b[i]);
    return d;
}

static long long mse(const ic_img_t* im, const ic_indexed_t* ix, int cut)
{
    long long e = 0;
    int x, y;
    for (y = 0; y < im->h; y++)
        for (x = 0; x < im->w; x++) {
            const uint8_t* p = im->px + ((size_t)y * (size_t)im->w + (size_t)x) * (size_t)im->channels;
            int idx = ix->idx[(size_t)y * (size_t)im->w + (size_t)x];
            if (im->channels == 4 && p[3] < cut)
                continue;
            e += dist2(p, ix->pal[idx]);
        }
    return e;
}

static void t_quant(void)
{
    fk_rng_t r = fk_stream("quant");
    unsigned long it;
    ic_quant_t q;
    ic_indexed_t ix;
    int rc;
    memset(&q, 0, sizeof q);
    for (it = 0; it < fk_iters(300); it++) {
        int w = 1 + (int)fk_size(&r, 40), h = 1 + (int)fk_size(&r, 40), ch = fk_chance(&r, 50) ? 4 : 3, k = 1 + (int)fk_below(&r, 200), x, y, trans = 0;
        int colors = fk_chance(&r, 30) ? 0 : 2 + (int)fk_below(&r, 255), eff = colors ? colors : 256;
        uint8_t pal[256][4], *p;
        ic_img_t im;
        p = (uint8_t*)ima_malloc(ima_mul3((size_t)w, (size_t)h, (size_t)ch));
        for (x = 0; x < k; x++) {
            pal[x][0] = (uint8_t)fk_next(&r);
            pal[x][1] = (uint8_t)fk_next(&r);
            pal[x][2] = (uint8_t)fk_next(&r);
            pal[x][3] = ch == 4 && fk_chance(&r, 30) ? (uint8_t)fk_below(&r, 128) : 255;
        }
        for (y = 0; y < h * w; y++) {
            int c = (int)fk_below(&r, (uint32_t)k);
            memcpy(p + (size_t)y * (size_t)ch, pal[c], (size_t)ch);
            trans |= ch == 4 && pal[c][3] < 128;
        }
        im.px = p;
        im.w = w;
        im.h = h;
        im.channels = ch;
        im.stride = 0;
        q.colors = colors;
        q.method = IC_Q_MEDIAN;
        rc = ic_quantize(&ix, &im, &q);
        FK_CHECK(rc == 0, "exact quantize rc %d", rc);
        if (rc == 0) {
            int distinct = 0, bad = 0, seen[256];
            memset(seen, 0, sizeof seen);
            for (y = 0; y < h * w; y++) {
                const uint8_t* s = p + (size_t)y * (size_t)ch;
                int idx = ix.idx[y];
                if (ch == 4 && s[3] < 128) {
                    bad |= idx != ix.transparent;
                } else {
                    bad |= idx == ix.transparent || idx >= ix.ncol || ix.pal[idx][0] != snap_model(s[0]) || ix.pal[idx][1] != snap_model(s[1]) || ix.pal[idx][2] != snap_model(s[2]);
                }
            }
            for (x = 0; x < k; x++)
                if (pal[x][3] >= 128)
                    distinct++;
            (void)seen;
            if (distinct + trans <= eff)
                FK_CHECK(!bad, "image with %d distinct colours (+transparent %d) in %d is not lossless", distinct, trans, eff);
            FK_CHECK(ix.ncol <= eff, "ncol %d above the budget %d", ix.ncol, eff);
            FK_CHECK(ix.transparent == -1 ? !trans : trans, "transparent index %d with transparency %d", ix.transparent, trans);
            ic_indexed_free(&ix, NULL);
        }
        free(p);
    }
    for (it = 0; it < fk_iters(120); it++) {
        int w = 8 + (int)fk_size(&r, 48), h = 8 + (int)fk_size(&r, 48), ch = fk_chance(&r, 50) ? 4 : 3, colors = fk_chance(&r, 30) ? 0 : 8 + (int)fk_below(&r, 249);
        uint8_t* p = rnd_rgba(&r, w, h, ch, 1 + (int)fk_below(&r, 2));
        ic_img_t im;
        ic_indexed_t a, b;
        long long ea, eb;
        int x, y, eff = colors ? colors : 256;
        im.px = p;
        im.w = w;
        im.h = h;
        im.channels = ch;
        im.stride = 0;
        q.colors = colors;
        q.method = IC_Q_MEDIAN;
        q.dither = IC_D_NONE;
        FK_CHECK(ic_quantize(&a, &im, &q) == 0, "median quantize");
        FK_CHECK(a.ncol <= eff, "median ncol %d over %d", a.ncol, eff);
        for (y = 0; y < w * h; y++)
            if (a.idx[y] >= a.ncol)
                FK_CHECK(0, "index %d >= ncol %d", a.idx[y], a.ncol);
        for (x = 0; x < a.ncol; x++)
            FK_CHECK(a.pal[x][0] == snap_model(a.pal[x][0]) && a.pal[x][1] == snap_model(a.pal[x][1]) && a.pal[x][2] == snap_model(a.pal[x][2]), "palette entry %d is off the percent lattice", x);
        for (y = 0; y < h * w; y++) {
            const uint8_t* s = p + (size_t)y * (size_t)ch;
            int best = 1 << 30, d, c;
            for (c = 0; c < a.ncol; c++)
                if (c != a.transparent && (d = dist2(s, a.pal[c])) < best)
                    best = d;
            d = dist2(s, a.pal[a.idx[y]]);
            FK_CHECK(a.idx[y] != a.transparent && sqrt((double)d) <= sqrt((double)best) + 26.0, "error bound: pixel %d dist2 %d best %d", y, d, best);
        }
        q.method = IC_Q_FIXED;
        FK_CHECK(ic_quantize(&b, &im, &q) == 0, "fixed quantize");
        ea = mse(&im, &a, 128);
        eb = mse(&im, &b, 128);
        FK_CHECK(colors < 64 || ea <= eb, "median cut worse than the fixed grid: %lld vs %lld (colors %d)", ea, eb, colors);
        ic_indexed_free(&a, NULL);
        ic_indexed_free(&b, NULL);
        free(p);
    }
    {
        static const struct {
            int colors, n;
        } grid[] = { { 256, 256 }, { 255, 216 }, { 216, 216 }, { 215, 125 }, { 125, 125 }, { 124, 64 }, { 64, 64 }, { 63, 27 }, { 27, 27 }, { 26, 8 }, { 8, 8 }, { 7, 7 }, { 2, 2 } };
        size_t gi;
        for (gi = 0; gi < sizeof grid / sizeof grid[0]; gi++) {
            int w = 20, h = 12, x, y;
            uint8_t* p = rnd_rgba(&r, w, h, 3, 0);
            ic_img_t im = { p, 20, 12, 3, 0 };
            ic_indexed_t f;
            q.colors = grid[gi].colors;
            q.method = IC_Q_FIXED;
            q.dither = IC_D_NONE;
            FK_CHECK(ic_quantize(&f, &im, &q) == 0, "fixed grid colors %d", q.colors);
            FK_CHECK(f.ncol == grid[gi].n, "fixed colors %d gives %d entries, want %d", q.colors, f.ncol, grid[gi].n);
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++) {
                    const uint8_t* s = p + ((size_t)y * (size_t)w + (size_t)x) * 3;
                    int n = grid[gi].n, lv[3], want[3], j, idx;
                    if (n >= 8) {
                        lv[0] = lv[1] = lv[2] = n == 256 ? 8 : n == 216 ? 6
                            : n == 125                                  ? 5
                            : n == 64                                   ? 4
                            : n == 27                                   ? 3
                                                                        : 2;
                        if (n == 256)
                            lv[2] = 4;
                        for (j = 0; j < 3; j++)
                            want[j] = (s[j] * (lv[j] - 1) + 127) / 255;
                        idx = (want[0] * lv[1] + want[1]) * lv[2] + want[2];
                    } else {
                        int lum = (s[0] * 299 + s[1] * 587 + s[2] * 114) / 1000;
                        idx = (lum * (n - 1) + 127) / 255;
                    }
                    FK_CHECK(f.idx[(size_t)y * (size_t)w + (size_t)x] == idx, "fixed %d pixel (%d,%d): idx %d want %d", q.colors, x, y, f.idx[(size_t)y * (size_t)w + (size_t)x], idx);
                }
            ic_indexed_free(&f, NULL);
            free(p);
        }
    }
    {
        uint8_t flat[32 * 32 * 3];
        ic_img_t im = { flat, 32, 32, 3, 0 };
        int d, i, j;
        memset(flat, 100, sizeof flat);
        for (d = IC_D_NONE; d <= IC_D_FLOYD; d++) {
            ic_indexed_t f;
            long sum[3] = { 0, 0, 0 };
            q.colors = 8;
            q.method = IC_Q_FIXED;
            q.dither = d;
            FK_CHECK(ic_quantize(&f, &im, &q) == 0, "dither %d", d);
            for (i = 0; i < 32 * 32; i++)
                for (j = 0; j < 3; j++)
                    sum[j] += f.pal[f.idx[i]][j];
            for (j = 0; j < 3; j++) {
                long mean = sum[j] / (32 * 32);
                if (d == IC_D_NONE)
                    FK_CHECK(mean == 0, "no dither of 100 on a 2-level grid is flat 0, got %ld", mean);
                else
                    FK_CHECK(mean >= 92 && mean <= 108, "dither %d keeps the mean: %ld", d, mean);
            }
            ic_indexed_free(&f, NULL);
        }
        q.dither = IC_D_NONE;
    }
    {
        uint8_t* p = rnd_rgba(&r, 30, 30, 4, 0);
        ic_img_t im = { p, 30, 30, 4, 0 };
        ic_indexed_t a, b;
        int m, d;
        for (m = IC_Q_MEDIAN; m <= IC_Q_FIXED; m++)
            for (d = IC_D_NONE; d <= IC_D_FLOYD; d++) {
                q.method = m;
                q.dither = d;
                q.colors = 0;
                FK_CHECK(ic_quantize(&a, &im, &q) == 0 && ic_quantize(&b, &im, &q) == 0, "deterministic quantize");
                FK_CHECK(a.ncol == b.ncol && a.transparent == b.transparent && !memcmp(a.pal, b.pal, sizeof a.pal) && !memcmp(a.idx, b.idx, 900), "two runs differ (method %d dither %d)", m, d);
                ic_indexed_free(&a, NULL);
                ic_indexed_free(&b, NULL);
            }
        free(p);
    }
    {
        uint8_t px[4 * 3] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        ic_img_t im = { px, 2, 2, 3, 0 };
        q.method = IC_Q_MEDIAN;
        q.dither = IC_D_NONE;
        q.colors = 1;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "colors 1");
        q.colors = 257;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "colors 257");
        q.colors = 256;
        q.method = 2;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "method 2");
        q.method = 0;
        q.dither = 3;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "dither 3");
        q.dither = 0;
        q.alpha_cut = 256;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "alpha_cut 256");
        q.alpha_cut = 0;
        im.channels = 5;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "5 channels");
        im.channels = 3;
        im.stride = 5;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "stride below a row");
        im.stride = 0;
        im.px = NULL;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_INVAL, "NULL pixels");
        im.px = px;
        im.w = 0;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_RANGE, "w 0");
        im.w = 65536;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_RANGE, "w max+1");
        im.w = 8193;
        im.h = 4096;
        EXPECT_RC(ic_quantize(&ix, &im, &q), IC_E_RANGE, "pixels max+1 is refused before any read");
        im.w = 2;
        im.h = 2;
        EXPECT_RC(ic_quantize(&ix, &im, &q), 0, "ok");
        FK_CHECK(ix.ncol == 4 && ix.transparent == -1, "four flat colours");
        ic_indexed_free(&ix, NULL);
    }
    {
        uint8_t px[8 * 4];
        ic_img_t im = { px, 8, 1, 4, 0 };
        int i;
        for (i = 0; i < 8; i++) {
            px[i * 4] = (uint8_t)(i * 30);
            px[i * 4 + 1] = 10;
            px[i * 4 + 2] = 200;
            px[i * 4 + 3] = (uint8_t)(i * 36);
        }
        q.colors = 0;
        q.alpha_cut = 0;
        FK_CHECK(ic_quantize(&ix, &im, &q) == 0, "alpha image");
        for (i = 0; i < 8; i++)
            FK_CHECK((ix.idx[i] == ix.transparent) == (px[i * 4 + 3] < 128), "alpha %d cutoff 128", px[i * 4 + 3]);
        ic_indexed_free(&ix, NULL);
        q.alpha_cut = 200;
        FK_CHECK(ic_quantize(&ix, &im, &q) == 0, "alpha image");
        for (i = 0; i < 8; i++)
            FK_CHECK((ix.idx[i] == ix.transparent) == (px[i * 4 + 3] < 200), "alpha %d cutoff 200", px[i * 4 + 3]);
        ic_indexed_free(&ix, NULL);
        q.alpha_cut = 0;
        q.has_bg = 1;
        q.bg[0] = 255;
        q.bg[1] = 255;
        q.bg[2] = 255;
        FK_CHECK(ic_quantize(&ix, &im, &q) == 0 && ix.transparent == -1, "background composite leaves nothing transparent");
        FK_CHECK(!memcmp(ix.pal[ix.idx[0]], (uint8_t[3]) { 255, 255, 255 }, 3), "alpha 0 over white is white (%d,%d,%d)", ix.pal[ix.idx[0]][0], ix.pal[ix.idx[0]][1], ix.pal[ix.idx[0]][2]);
        ic_indexed_free(&ix, NULL);
        q.has_bg = 0;
    }
}

static void t_sixel_pipeline(void)
{
    fk_rng_t r = fk_stream("sixel-pipeline");
    unsigned long it;
    for (it = 0; it < fk_iters(120); it++) {
        int w = 1 + (int)fk_size(&r, 70), h = 1 + (int)fk_size(&r, 40), ch = fk_chance(&r, 50) ? 4 : 3;
        uint8_t* p = rnd_rgba(&r, w, h, ch, (int)fk_below(&r, 3));
        ic_img_t im = { p, w, h, ch, 0 };
        ic_quant_t q;
        ic_indexed_t ix;
        char* b;
        ptrdiff_t n;
        memset(&q, 0, sizeof q);
        q.method = (int)fk_below(&r, 2);
        q.dither = (int)fk_below(&r, 3);
        q.colors = fk_chance(&r, 50) ? 0 : 8 + (int)fk_below(&r, 249);
        FK_CHECK(ic_quantize(&ix, &im, &q) == 0, "quantize");
        if (q.method == IC_Q_MEDIAN && q.dither == IC_D_NONE) {
            const char* mm = imq_median_map_check(&im, q.alpha_cut, q.has_bg, q.bg, q.colors ? q.colors : 256, &ix);
            FK_CHECK(!mm, "median mapping %dx%d colors %d: %s", w, h, q.colors, mm ? mm : "");
        }
        ENCODE(b, n, ic_sixel(O_, C_, &ix, NULL));
        FK_CHECK(n > 0, "sixel %td", n);
        if (n > 0)
            check_sixel_against_model(&ix, b, n, "pipeline");
        free(b);
        ic_indexed_free(&ix, NULL);
        free(p);
    }
}

static const uint32_t QUAD_CP[16] = { 0x20, 0x2598, 0x259D, 0x2580, 0x2596, 0x258C, 0x259E, 0x259B, 0x2597, 0x259A, 0x2590, 0x259C, 0x2584, 0x2599, 0x259F, 0x2588 };

static int quad_mask_of(uint32_t cp)
{
    int m;
    for (m = 0; m < 16; m++)
        if (QUAD_CP[m] == cp)
            return m;
    return -1;
}

static void rgb_of(ansi_color_t c, uint8_t* o)
{
    o[0] = c.a;
    o[1] = c.b;
    o[2] = c.c;
}

static void check_cells(const ic_img_t* im, const ic_cells_t* o, const char* b, ptrdiff_t n, const char* what)
{
    imc_t t;
    int cols, rows, pw = o->mode == IC_C_HALF ? 1 : 2, ph = o->mode == IC_C_BRAILLE ? 4 : 2, cx, cy, i;
    FK_CHECK(ic_cells_dims(im, o, &cols, &rows) == 0, "%s: dims", what);
    imc_decode((const uint8_t*)b, (size_t)n, o->profile.depth, &t);
    FK_CHECK(!t.bad, "%s: reader rejects the output: %s", what, t.why);
    if (t.bad || t.cols != cols || t.rows != rows) {
        FK_CHECK(t.bad || (t.cols == cols && t.rows == rows), "%s: %dx%d cells vs dims %dx%d", what, t.cols, t.rows, cols, rows);
        imc_free(&t);
        return;
    }
    for (cy = 0; cy < rows; cy++)
        for (cx = 0; cx < cols; cx++) {
            const imc_cell_t* c = &t.c[(size_t)cy * (size_t)cols + (size_t)cx];
            uint8_t px[8][3];
            int op[8], np = pw * ph, opq = 0, depth = o->profile.depth;
            ansi_color_t fgs = c->fg, bgs = c->bg;
            for (i = 0; i < np; i++) {
                imq_px(im, o->alpha_cut, o->has_bg, o->bg, cx * pw + i % pw, cy * ph + i / pw, px[i], &op[i]);
                opq |= op[i] << i;
            }
            if (o->mode == IC_C_HALF) {
                uint32_t want_cp = !opq ? 0x20 : opq == 1 ? 0x2580
                    : opq == 2                            ? 0x2584
                    : !memcmp(px[0], px[1], 3)            ? 0x20
                                                          : 0x2580;
                ansi_color_t e0 = ansi_color_down((ansi_color_t) { 2, px[0][0], px[0][1], px[0][2] }, depth), e1 = ansi_color_down((ansi_color_t) { 2, px[1][0], px[1][1], px[1][2] }, depth);
                FK_CHECK(c->cp == want_cp, "%s: half cell (%d,%d) glyph %x want %x", what, cx, cy, c->cp, want_cp);
                if (c->cp == 0x2580 && opq == 3)
                    FK_CHECK(!memcmp(&fgs, &e0, 4) && !memcmp(&bgs, &e1, 4), "%s: half cell (%d,%d) colours", what, cx, cy);
                if (c->cp == 0x2580 && opq == 1)
                    FK_CHECK(!memcmp(&fgs, &e0, 4) && bgs.kind == 0, "%s: half cell (%d,%d) top only", what, cx, cy);
                if (c->cp == 0x2584)
                    FK_CHECK(!memcmp(&fgs, &e1, 4) && bgs.kind == 0, "%s: half cell (%d,%d) bottom only", what, cx, cy);
                if (c->cp == 0x20 && opq == 3)
                    FK_CHECK(!memcmp(&bgs, &e0, 4) && fgs.kind == 0, "%s: half cell (%d,%d) flat", what, cx, cy);
                if (!opq)
                    FK_CHECK(fgs.kind == 0 && bgs.kind == 0, "%s: empty half cell has default colours", what);
            } else if (o->mode == IC_C_QUAD) {
                int m = quad_mask_of(c->cp);
                FK_CHECK(m >= 0, "%s: quad cell (%d,%d) glyph %x", what, cx, cy, c->cp);
                if (m >= 0 && depth == ANSI_DEPTH_TRUE) {
                    if (!opq)
                        FK_CHECK(m == 0, "%s: empty quad cell", what);
                    else if (opq != 15) {
                        int mean[3];
                        uint8_t fg[3];
                        imq_sse_mask((const uint8_t (*)[3])px, 4, (unsigned)opq, mean);
                        rgb_of(fgs, fg);
                        FK_CHECK(m == opq && fg[0] == mean[0] && fg[1] == mean[1] && fg[2] == mean[2] && bgs.kind == 0, "%s: partly transparent quad cell (%d,%d): mask %d want %d", what, cx, cy, m, opq);
                    } else {
                        uint32_t best = 1u << 31, got;
                        unsigned mk;
                        uint8_t fgc[3], bgc[3];
                        int rendered[4][3], j;
                        for (mk = 1; mk < 16; mk++) {
                            uint32_t e = imq_sse_mask((const uint8_t (*)[3])px, 4, mk, NULL) + imq_sse_mask((const uint8_t (*)[3])px, 4, 15u ^ mk, NULL);
                            if (e < best)
                                best = e;
                        }
                        best = best < imq_sse_mask((const uint8_t (*)[3])px, 4, 15, NULL) ? best : imq_sse_mask((const uint8_t (*)[3])px, 4, 15, NULL);
                        rgb_of(fgs, fgc);
                        rgb_of(bgs, bgc);
                        got = 0;
                        for (i = 0; i < 4; i++) {
                            const uint8_t* src = m >> i & 1 ? fgc : bgc;
                            if (m == 0)
                                src = bgc;
                            for (j = 0; j < 3; j++) {
                                rendered[i][j] = src[j];
                                got += (uint32_t)((px[i][j] - src[j]) * (px[i][j] - src[j]));
                            }
                        }
                        FK_CHECK(got == best, "%s: quad cell (%d,%d) error %u, optimal two-colour error %u (glyph %x)", what, cx, cy, got, best, c->cp);
                    }
                }
            } else {
                int lit = 0, lt = c->cp - 0x2800;
                static const int dot[8] = { 0x01, 0x08, 0x02, 0x10, 0x04, 0x20, 0x40, 0x80 };
                FK_CHECK(c->cp == 0x20 || (c->cp >= 0x2800 && c->cp <= 0x28FF), "%s: braille cell glyph %x", what, c->cp);
                if (!opq)
                    FK_CHECK(c->cp == 0x20, "%s: empty braille cell", what);
                else if (depth == ANSI_DEPTH_TRUE) {
                    long sum = 0;
                    int cnt = 0, mask = 0, mean[3];
                    for (i = 0; i < 8; i++)
                        if (op[i]) {
                            sum += px[i][0] * 299 + px[i][1] * 587 + px[i][2] * 114;
                            cnt++;
                        }
                    for (i = 0; i < 8; i++)
                        if (op[i] && (opq != 255 || (long)(px[i][0] * 299 + px[i][1] * 587 + px[i][2] * 114) * cnt > sum))
                            lit |= 1 << i;
                    if (!lit)
                        lit = opq;
                    for (i = 0; i < 8; i++)
                        if (lit >> i & 1)
                            mask |= dot[i];
                    FK_CHECK(lt == mask, "%s: braille cell (%d,%d) dots %02x want %02x", what, cx, cy, lt, mask);
                    {
                        uint8_t fg[3];
                        imq_sse_mask((const uint8_t (*)[3])px, 8, (unsigned)lit, mean);
                        rgb_of(fgs, fg);
                        FK_CHECK(fg[0] == mean[0] && fg[1] == mean[1] && fg[2] == mean[2], "%s: braille cell (%d,%d) fg", what, cx, cy);
                        if (opq == 255 && lit != 255) {
                            uint8_t bg[3];
                            imq_sse_mask((const uint8_t (*)[3])px, 8, 255u ^ (unsigned)lit, mean);
                            rgb_of(bgs, bg);
                            FK_CHECK(bg[0] == mean[0] && bg[1] == mean[1] && bg[2] == mean[2], "%s: braille cell (%d,%d) bg", what, cx, cy);
                        } else if (opq != 255)
                            FK_CHECK(bgs.kind == 0, "%s: partly transparent braille cell has the default background", what);
                    }
                }
            }
        }
    imc_free(&t);
}

static void t_cells(void)
{
    fk_rng_t r = fk_stream("cells");
    unsigned long it;
    char* b;
    ptrdiff_t n;
    {
        uint8_t px[12] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255 };
        ic_img_t im = { px, 2, 2, 3, 0 };
        ic_cells_t o;
        memset(&o, 0, sizeof o);
        o.profile.depth = 24;
        ENCODE(b, n, ic_cells(O_, C_, &im, &o, NULL));
        GOLDEN(b, n, "\x1b[0;38;2;255;0;0;48;2;0;0;255m\xe2\x96\x80\x1b[0;38;2;0;255;0;48;2;255;255;255m\xe2\x96\x80\x1b[0m");
        free(b);
        o.profile.depth = 8;
        ENCODE(b, n, ic_cells(O_, C_, &im, &o, NULL));
        GOLDEN(b, n, "\x1b[0;38;5;196;48;5;21m\xe2\x96\x80\x1b[0;38;5;46;48;5;231m\xe2\x96\x80\x1b[0m");
        free(b);
        o.profile.depth = 0;
        ENCODE(b, n, ic_cells(O_, C_, &im, &o, NULL));
        GOLDEN(b, n, "\xe2\x96\x80\xe2\x96\x80");
        free(b);
        o.profile.depth = 24;
        o.mode = IC_C_QUAD;
        ENCODE(b, n, ic_cells(O_, C_, &im, &o, NULL));
        FK_CHECK(n > 0, "quad golden image");
        free(b);
    }
    for (it = 0; it < fk_iters(500); it++) {
        int w = 1 + (int)fk_size(&r, 18), h = 1 + (int)fk_size(&r, 18), ch = fk_chance(&r, 50) ? 4 : 3, kind = (int)fk_below(&r, 3);
        uint8_t* p = rnd_rgba(&r, w, h, ch, kind);
        ic_img_t im = { p, w, h, ch, 0 };
        ic_cells_t o;
        int depth[4] = { 24, 24, 8, 4 };
        if (ch == 4 && fk_chance(&r, 40)) {
            int i;
            for (i = 0; i < w * h; i++)
                p[i * 4 + 3] = fk_chance(&r, 50) ? 255 : (uint8_t)fk_below(&r, 256);
        }
        memset(&o, 0, sizeof o);
        o.mode = (int)fk_below(&r, 3);
        o.profile.depth = depth[fk_below(&r, 4)];
        o.profile.caps = ANSI_CAP_MODERN;
        o.alpha_cut = fk_chance(&r, 70) ? 0 : 1 + (int)fk_below(&r, 255);
        if (ch == 4 && fk_chance(&r, 20)) {
            o.has_bg = 1;
            o.bg[0] = (uint8_t)fk_next(&r);
            o.bg[1] = (uint8_t)fk_next(&r);
            o.bg[2] = (uint8_t)fk_next(&r);
        }
        ENCODE(b, n, ic_cells(O_, C_, &im, &o, NULL));
        FK_CHECK(n >= 0, "cells -> %td", n);
        if (n >= 0) {
            int cols, rows;
            check_cells(&im, &o, b, n, "random");
            if (ic_cells_dims(&im, &o, &cols, &rows) == 0)
                FK_CHECK((size_t)n <= (size_t)cols * (size_t)rows * IC_CELL_BYTES + (size_t)rows * IC_ROW_BYTES, "output %td over the documented bound", n);
        }
        free(b);
        free(p);
    }
}

static int iterm_read(const uint8_t* s, size_t n, char* args, size_t acap, uint8_t* data, size_t* dn, int* st)
{
    size_t i = 0, a = 0;
    long m;
    static const char pre[] = "\x1b]1337;File=";
    if (n < sizeof pre || memcmp(s, pre, sizeof pre - 1))
        return -1;
    i = sizeof pre - 1;
    while (i < n && s[i] != ':') {
        if (a + 1 >= acap)
            return -2;
        args[a++] = (char)s[i++];
    }
    args[a] = 0;
    if (i >= n)
        return -3;
    i++;
    if (n >= 1 && s[n - 1] == 7) {
        *st = 0;
        n--;
    } else if (n >= 2 && s[n - 2] == 0x1b && s[n - 1] == '\\') {
        *st = 1;
        n -= 2;
    } else
        return -4;
    m = imb_decode(s + i, n - i, data);
    if (m < 0)
        return -5;
    *dn = (size_t)m;
    return 0;
}

static size_t apf(char* b, size_t w, size_t cap, const char* fmt, ...) __attribute__((format(printf, 4, 5)));

static size_t apf(char* b, size_t w, size_t cap, const char* fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(b + w, cap - w, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - w)
        ima_die("expected-string buffer too small");
    return w + (size_t)n;
}

static void t_iterm(void)
{
    fk_rng_t r = fk_stream("iterm");
    unsigned long it;
    char* b;
    ptrdiff_t n;
    uint8_t* png = png_hdr(7, 9, 8, 6, 0, 0, 0, 40);
    ic_iterm_t o;
    memset(&o, 0, sizeof o);
    ENCODE(b, n, ic_iterm(O_, C_, &o, png, 40));
    FK_CHECK(!strncmp(b, "\x1b]1337;File=size=40;inline=1:", 29) && b[n - 1] == 7, "plain form");
    free(b);
    o.name = "a b.png";
    o.name_len = 7;
    o.width.kind = IC_DIM_CELLS;
    o.width.n = 20;
    o.height.kind = IC_DIM_PX;
    o.height.n = 100;
    o.stretch = 1;
    o.no_move = 1;
    o.st = 1;
    ENCODE(b, n, ic_iterm(O_, C_, &o, png, 40));
    FK_CHECK(!strncmp(b, "\x1b]1337;File=name=YSBiLnBuZw==;size=40;width=20;height=100px;preserveAspectRatio=0;doNotMoveCursor=1;inline=1:", 104), "full form head");
    FK_CHECK(n > 2 && b[n - 2] == 0x1b && b[n - 1] == '\\', "ST terminator");
    free(b);
    for (it = 0; it < fk_iters(400); it++) {
        size_t len = fk_chance(&r, 20) ? 33 + fk_size(&r, 30000) : 33 + fk_below(&r, 200);
        uint8_t *d = png_hdr(1 + fk_below(&r, 500), 1 + fk_below(&r, 500), 8, 6, 0, 0, 0, len), out[40000];
        char name[300], args[600];
        size_t dn = 0;
        int st = -1, rc;
        ic_iterm_t q;
        memset(&q, 0, sizeof q);
        fk_bytes(&r, d + 33, len - 33);
        if (fk_chance(&r, 50)) {
            size_t k, nl = 1 + fk_below(&r, 255);
            for (k = 0; k < nl; k++)
                name[k] = (char)(0x20 + fk_below(&r, 0x5f));
            q.name = name;
            q.name_len = nl;
        }
        q.width.kind = (int)fk_below(&r, 4);
        q.width.n = q.width.kind ? 1 + (int)fk_below(&r, q.width.kind == IC_DIM_PERCENT ? 100 : 65535) : 0;
        q.height.kind = (int)fk_below(&r, 4);
        q.height.n = q.height.kind ? 1 + (int)fk_below(&r, q.height.kind == IC_DIM_PERCENT ? 100 : 65535) : 0;
        q.stretch = (int)fk_below(&r, 2);
        q.no_move = (int)fk_below(&r, 2);
        q.st = (int)fk_below(&r, 2);
        ENCODE(b, n, ic_iterm(O_, C_, &q, d, len));
        FK_CHECK(n > 0, "iterm %td", n);
        if (n > 0 && len <= sizeof out) {
            rc = iterm_read((const uint8_t*)b, (size_t)n, args, sizeof args, out, &dn, &st);
            FK_CHECK(rc == 0 && dn == len && !memcmp(out, d, len) && st == q.st, "iterm round trip rc %d len %zu/%zu st %d", rc, dn, len, st);
            if (rc == 0) {
                char want[600];
                size_t w = 0;
                if (q.name) {
                    uint8_t nb[400];
                    size_t k;
                    static const char* tb = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                    w = apf(want, w, sizeof want, "name=");
                    memcpy(nb, q.name, q.name_len);
                    for (k = 0; k < q.name_len; k += 3) {
                        unsigned v = (unsigned)nb[k] << 16 | (k + 1 < q.name_len ? (unsigned)nb[k + 1] << 8 : 0) | (k + 2 < q.name_len ? nb[k + 2] : 0u);
                        want[w++] = tb[v >> 18 & 63];
                        want[w++] = tb[v >> 12 & 63];
                        want[w++] = k + 1 < q.name_len ? tb[v >> 6 & 63] : '=';
                        want[w++] = k + 2 < q.name_len ? tb[v & 63] : '=';
                    }
                    want[w++] = ';';
                }
                w = apf(want, w, sizeof want, "size=%zu", len);
                if (q.width.kind)
                    w = apf(want, w, sizeof want, ";width=%d%s", q.width.n, q.width.kind == IC_DIM_PX ? "px" : q.width.kind == IC_DIM_PERCENT ? "%"
                                                                                                                                              : "");
                if (q.height.kind)
                    w = apf(want, w, sizeof want, ";height=%d%s", q.height.n, q.height.kind == IC_DIM_PX ? "px" : q.height.kind == IC_DIM_PERCENT ? "%"
                                                                                                                                                  : "");
                if (q.stretch)
                    w = apf(want, w, sizeof want, ";preserveAspectRatio=0");
                if (q.no_move)
                    w = apf(want, w, sizeof want, ";doNotMoveCursor=1");
                w = apf(want, w, sizeof want, ";inline=1");
                FK_CHECK(!strcmp(args, want), "iterm args '%s' want '%s'", args, want);
            }
        }
        free(b);
        free(d);
    }
    memset(&o, 0, sizeof o);
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 32), IC_E_FORMAT, "32 bytes");
    EXPECT_RC(ic_iterm(NULL, 0, &o, NULL, 40), IC_E_INVAL, "NULL data");
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, IC_DATA_MAX + 1), IC_E_BIG, "data max+1 (refused before any read)");
    o.width.kind = 4;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "dim kind 4");
    o.width.kind = IC_DIM_AUTO;
    o.width.n = 3;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "auto with a number");
    o.width.n = 0;
    o.width.kind = IC_DIM_PERCENT;
    o.width.n = 101;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "101%");
    o.width.n = 100;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40) > 0 ? 1 : 0, 1, "100%");
    o.width.kind = IC_DIM_PX;
    o.width.n = 65536;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "px max+1");
    o.width.n = 0;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "0px");
    memset(&o, 0, sizeof o);
    o.name = "x\x01";
    o.name_len = 2;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "control byte in the name");
    o.name = "a";
    o.name_len = IC_NAME_MAX + 1;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "name max+1");
    o.name = NULL;
    o.name_len = 1;
    EXPECT_RC(ic_iterm(NULL, 0, &o, png, 40), IC_E_INVAL, "NULL name with a length");
    free(png);
}

static void t_alloc(void)
{
    fk_rng_t r = fk_stream("alloc");
    int scen;
    for (scen = 0; scen < 6; scen++) {
        int w = 40, h = 30, ch = scen == 5 ? 4 : 3;
        uint8_t* p = rnd_rgba(&r, w, h, ch, scen == 0 ? 1 : 0);
        ic_img_t im = { p, w, h, ch, 0 };
        long k;
        int done = 0;
        for (k = 1; k < 400 && !done; k++) {
            ic_quant_t q;
            ic_indexed_t ix;
            ic_cells_t c;
            int rc;
            ptrdiff_t n = 0;
            char big[1 << 16];
            memset(&q, 0, sizeof q);
            memset(&c, 0, sizeof c);
            q.alloc = count_alloc;
            q.method = scen == 3 ? IC_Q_FIXED : IC_Q_MEDIAN;
            q.dither = scen == 3 ? IC_D_FLOYD : scen == 2 ? IC_D_FLOYD
                                                          : IC_D_NONE;
            c.profile.depth = 24;
            c.mode = scen % 3;
            c.cols = 7;
            live_allocs = 0;
            alloc_calls = 0;
            fail_at = k;
            if (scen <= 3) {
                rc = ic_quantize(&ix, &im, &q);
                if (rc == 0) {
                    n = ic_sixel(big, sizeof big, &ix, count_alloc);
                    ic_indexed_free(&ix, count_alloc);
                    done = alloc_calls < k;
                    FK_CHECK(n > 0 || n == IC_E_NOMEM, "sixel under failure %ld: %td", k, n);
                } else
                    FK_CHECK(rc == IC_E_NOMEM, "quantize under failure %ld rc %d", k, rc);
            } else {
                n = ic_cells(big, sizeof big, &im, &c, count_alloc);
                done = alloc_calls < k;
                FK_CHECK(n >= 0 || n == IC_E_NOMEM, "cells under failure %ld: %td", k, n);
            }
            fail_at = 0;
            FK_CHECK(live_allocs == 0, "scenario %d failure at %ld leaks %ld allocations", scen, k, live_allocs);
        }
        FK_CHECK(done, "scenario %d never completed without failure within 400 allocations", scen);
        free(p);
    }
}

static void t_never_enlarged(void)
{
    static const uint8_t px[2 * 2 * 4] = { 1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255 };
    ic_img_t im = { px, 2, 2, 4, 0 };
    ic_cells_t o;
    int cols = 0, rows = 0, mode;
    memset(&o, 0, sizeof o);
    for (mode = IC_C_HALF; mode <= IC_C_BRAILLE; mode++) {
        int pw = mode == IC_C_HALF ? 1 : 2, ph = mode == IC_C_BRAILLE ? 4 : 2;
        o.mode = mode;
        o.cols = 100;
        o.rows = 0;
        FK_CHECK(ic_cells_dims(&im, &o, &cols, &rows) == 0 && cols == (2 + pw - 1) / pw && rows == (2 + ph - 1) / ph, "mode %d: cols budget 100 never enlarges a 2x2 image: %dx%d", mode, cols, rows);
        o.cols = 0;
        o.rows = 50;
        FK_CHECK(ic_cells_dims(&im, &o, &cols, &rows) == 0 && cols == (2 + pw - 1) / pw && rows == (2 + ph - 1) / ph, "mode %d: rows budget 50 never enlarges: %dx%d", mode, cols, rows);
        o.cols = 1;
        o.rows = 1;
        FK_CHECK(ic_cells_dims(&im, &o, &cols, &rows) == 0 && cols == 1 && rows == 1, "mode %d: 1x1 budget: %dx%d", mode, cols, rows);
    }
}

static void t_limits(void)
{
    uint8_t dummy[64];
    ic_img_t im = { dummy, 1, 1, 4, 0 };
    ic_cells_t c;
    ic_quant_t q;
    ic_indexed_t ix;
    int cols, rows, w;
    ic_ksend_t s;
    memset(&c, 0, sizeof c);
    memset(&q, 0, sizeof q);
    c.profile.depth = 24;
    for (w = 0; w <= 3; w++) {
        static const int ws[4] = { 0, 1, 65535, 65536 };
        im.w = ws[w];
        im.h = 1;
        EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), ws[w] == 0 || ws[w] > 65535 ? IC_E_RANGE : 0, "width edge");
    }
    im.w = 65535;
    im.h = 65535;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_RANGE, "65535x65535");
    im.w = 8192;
    im.h = 4096;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_RANGE, "exactly IC_PIXELS_MAX gives 16.7M half-block cells: over the cell cap");
    c.cols = 100;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), 0, "a column budget brings it under");
    FK_CHECK(cols == 100 && rows == 25, "8192x4096 in 100 columns is %dx%d cells", cols, rows);
    im.h = 4097;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_RANGE, "pixels max+1");
    c.cols = IC_DIM_MAX + 1;
    im.w = im.h = 4;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_INVAL, "cols max+1");
    c.cols = -1;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_INVAL, "cols -1");
    c.cols = 0;
    c.mode = 3;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), IC_E_INVAL, "mode 3");
    c.mode = IC_C_BRAILLE;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), 0, "braille 4x4");
    FK_CHECK(cols == 2 && rows == 1, "4x4 braille is 2x1 cells, got %dx%d", cols, rows);
    im.w = 5;
    im.h = 5;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), 0, "braille 5x5");
    FK_CHECK(cols == 3 && rows == 2, "5x5 braille is 3x2 cells, got %dx%d", cols, rows);
    c.mode = IC_C_HALF;
    c.cols = 3;
    c.rows = 1;
    im.w = 100;
    im.h = 100;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), 0, "box");
    FK_CHECK(cols == 2 && rows == 1, "a square image in a 3x1 box (3x2 px) keeps its aspect: 2x1 cells, got %dx%d", cols, rows);
    c.cols = 0;
    c.rows = 5;
    im.w = 200;
    im.h = 100;
    EXPECT_RC(ic_cells_dims(&im, &c, &cols, &rows), 0, "rows only");
    FK_CHECK(cols == 20 && rows == 5, "200x100 in 5 rows (10 px high) is 20x5 cells, got %dx%d", cols, rows);
    memset(&s, 0, sizeof s);
    s.action = 't';
    s.format = 32;
    s.width = 8192;
    s.height = 4096;
    {
        ptrdiff_t n = ic_kitty_send(NULL, 0, &s, dummy, (size_t)8192 * 4096 * 4);
        FK_CHECK(n > (ptrdiff_t)(((size_t)8192 * 4096 * 4 + 2) / 3 * 4), "128 MiB direct data size query (not read): %td", n);
        s.format = 24;
        EXPECT_RC(ic_kitty_send(NULL, 0, &s, dummy, IC_DATA_MAX + 1), IC_E_BIG, "data max+1");
        s.format = 100;
        s.width = s.height = 0;
        EXPECT_RC(ic_kitty_send(NULL, 0, &s, dummy, IC_DATA_MAX + 1), IC_E_BIG, "PNG data max+1");
    }
    memset(&ix, 0, sizeof ix);
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_RANGE, "sixel of nothing");
    ix.w = 1;
    ix.h = 1;
    ix.idx = dummy;
    ix.ncol = 0;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_INVAL, "ncol 0");
    ix.ncol = 257;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_INVAL, "ncol 257");
    ix.ncol = 2;
    ix.transparent = 2;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_INVAL, "transparent == ncol");
    ix.transparent = -2;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_INVAL, "transparent -2");
    ix.transparent = -1;
    dummy[0] = 2;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_INVAL, "index outside the palette");
    dummy[0] = 1;
    EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL) > 0 ? 1 : 0, 1, "ok");
    ix.w = 65535;
    ix.h = 1;
    {
        uint8_t* row = (uint8_t*)ima_calloc(65535, 1);
        char* b;
        ptrdiff_t n;
        ix.idx = row;
        ix.ncol = 1;
        static const char head[] = "\x1bP0;0;0q\"1;1;65535;1#0;2;0;0;0!65535@\x1b\\";
        ENCODE(b, n, ic_sixel(O_, C_, &ix, NULL));
        FK_CHECK(n == (ptrdiff_t)sizeof head - 1 && !memcmp(b, head, sizeof head - 1), "65535 wide row");
        free(b);
        ix.w = 65536;
        EXPECT_RC(ic_sixel(NULL, 0, &ix, NULL), IC_E_RANGE, "sixel 65536 wide");
        free(row);
    }
}

int main(void)
{
    simd_init();
    fk_init("test_imgcells_core");
    img_diac_load();
    t_kitty_deflate();
    t_kitty_reply();
    t_png();
    t_kitty_golden();
    t_kitty_chunks();
    t_kitty_validation();
    t_kitty_other();
    t_placeholders();
    t_sixel();
    t_quant();
    t_sixel_pipeline();
    t_cells();
    t_iterm();
    t_alloc();
    t_never_enlarged();
    t_limits();
    return fk_done("test_imgcells_core");
}
