/*
 * test_ansik_core.c -- src/core/ansi (dyn-ansi.h), the escape-sequence encoder and untrusted-text sanitizer behind dyna:term ansi.
 *
 * Sources: xterm ctlseqs (CUP/CUU/CUF/CUB/CHA, ED/EL/ECH, SU/SD, DECSTBM, DECSET/DECRST, DECSC/DECRC, DECSTR, DECSCUSR values 0..6,
 * SGR 38/48 ';' and ':' forms, OSC 52 Pc/Pd with base64), kitty (4:0..4:5 underline styles, 58/59 underline colour, OSC 133 marks),
 * OSC 8 hyperlinks (egmontkob gist: bytes 32..126, id rules, 2083-byte URI limit, ST terminator), Windows Terminal OSC 9;4 (states
 * 0..4, progress 0..100), OSC 7 file:// URLs, OSC 777 notify, ConEmu OSC 9 sub-commands (9;1..9;12 collide with a body "<digits>;").
 *
 * [golden]      exact bytes of every encoder for typical and edge arguments.
 * [sizes]       size query == bytes written for every cap 0..need+2: never a byte past cap (canary), prefix identical to the full output.
 * [color]       ansi_color_down against a brute-force nearest-palette model (xterm 16, cube 16..231, greys 232..255, lowest index on a tie).
 * [sgr]         ansi_sgr output re-parsed by vtparse and interpreted by an independent SGR model equals the intended style after
 *               downsampling and capability gating, for random styles and profiles; both ';' and ':' colour forms.
 * [roundtrip]   every encoder's output parses with vtparse to exactly the intended event (kind, params, payload, ST terminator).
 * [sanitize]    a plain byte-scan oracle (valid UTF-8, no C0 bar kept, no DEL, no C2 80..9F, no ESC), idempotence, the 3n bound, a
 *               code-point reference implementation, and the injection property: vtparse over sanitized output sees only TEXT
 *               (and EXEC for a kept \n or \t); STRIP_SEQ against the vtparse TEXT concatenation for well-formed generated input.
 * [bound]       0 / 1 / max / max+1 for coordinates, modes, states, percentages, URI and id lengths, clipboard size, selection set,
 *               NUL, ESC, DEL, C1 (as UTF-8 and as raw bytes), invalid UTF-8, hostile schemes.
 * The core allocates nothing, so forced allocation failure does not apply here (the binding sweep covers it).
 * Seeded property tests (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies every loop.
 */
#include "dyn-ansi.h"
#include "dyn-vtparse.h"

#include "../lib/dyn-fuzzkit.h"
#include "vtp-fmt.h"
#include "ansi-model.h"

static int ngold, nround, nsan;

static char* enc_str(ptrdiff_t n, const char* buf)
{
    static char t[4][8192];
    static int k;
    char* o = t[k++ & 3];
    col_t c;
    memset(&c, 0, sizeof c);
    if (n < 0) {
        snprintf(o, sizeof t[0], "ERR%d", (int)n);
        return o;
    }
    esc_bytes(&c, (const uint8_t*)buf, (size_t)n);
    snprintf(o, sizeof t[0], "%s", c.b ? c.b : "");
    free(c.b);
    return o;
}

#define E(expr, want)                                                                         \
    do {                                                                                      \
        ptrdiff_t n_ = (expr);                                                                \
        const char* got_ = enc_str(n_ <= (ptrdiff_t)sizeof b ? n_ : -99, b);                  \
        FK_CHECK(!strcmp(got_, (want)), "golden %s:\n    got : %s\n    want: %s", #expr, got_, (want)); \
        ngold++;                                                                              \
    } while (0)

#define EB(call, want)                                                                        \
    do {                                                                                      \
        char b_[4096];                                                                        \
        ptrdiff_t n_;                                                                         \
        const char* got_;                                                                     \
        n_ = call(b_, sizeof b_);                                                             \
        got_ = enc_str(n_, b_);                                                               \
        FK_CHECK(!strcmp(got_, (want)), "golden %s:\n    got : %s\n    want: %s", #call, got_, (want)); \
        ngold++;                                                                              \
    } while (0)

static ptrdiff_t sgr_(char* o, size_t c, ansi_style_t st, int depth, unsigned caps)
{
    ansi_profile_t pr = { depth, caps };
    return ansi_sgr(o, c, &st, pr);
}

#define RGB(r, g, b) ((ansi_color_t) { 2, (uint8_t)(r), (uint8_t)(g), (uint8_t)(b) })
#define IDX(i) ((ansi_color_t) { 1, (uint8_t)(i), 0, 0 })
#define DEF ((ansi_color_t) { 0, 0, 0, 0 })

static void goldens(void)
{
    char b[4096];
    const char* sch[] = { "gemini", "http", NULL };
    const char* none[] = { NULL };
    fk_case = "golden";
    {
        ansi_style_t z = { DEF, DEF, DEF, 0 };
        E(sgr_(b, sizeof b, z, 24, ANSI_CAP_MODERN), "\\x1b[0m");
    }
    {
        ansi_style_t s = { IDX(1), IDX(12), DEF, ANSI_BOLD | ANSI_ITALIC | (ANSI_UL_SINGLE << ANSI_UL_SHIFT) | ANSI_STRIKE };
        E(sgr_(b, sizeof b, s, 24, ANSI_CAP_MODERN), "\\x1b[0;1;3;4;9;31;104m");
        E(sgr_(b, sizeof b, s, 0, ANSI_CAP_MODERN), "\\x1b[0;1;3;4;9m");
    }
    {
        ansi_style_t s = { IDX(200), IDX(9), IDX(5), ANSI_DIM | ANSI_BLINK | ANSI_INVERSE | ANSI_HIDDEN | ANSI_OVERLINE };
        E(sgr_(b, sizeof b, s, 24, ANSI_CAP_MODERN), "\\x1b[0;2;5;7;8;53;38;5;200;101;58;5;5m");
        E(sgr_(b, sizeof b, s, 24, ANSI_CAP_UL_COLOR), "\\x1b[0;2;5;7;8;38;5;200;101;58;5;5m");
        E(sgr_(b, sizeof b, s, 24, 0), "\\x1b[0;2;5;7;8;38;5;200;101m");
        E(sgr_(b, sizeof b, s, 4, ANSI_CAP_MODERN), "\\x1b[0;2;5;7;8;53;95;101;58;5;5m");
    }
    {
        ansi_style_t s = { RGB(255, 0, 10), RGB(1, 2, 3), RGB(0, 128, 255), (ANSI_UL_CURLY << ANSI_UL_SHIFT) };
        E(sgr_(b, sizeof b, s, 24, ANSI_CAP_MODERN), "\\x1b[0;4:3;38;2;255;0;10;48;2;1;2;3;58;2;0;128;255m");
        E(sgr_(b, sizeof b, s, 24, ANSI_CAP_MODERN | ANSI_CAP_COLON), "\\x1b[0;4:3;38:2::255:0:10;48:2::1:2:3;58:2::0:128:255m");
        E(sgr_(b, sizeof b, s, 24, 0), "\\x1b[0;4;38;2;255;0;10;48;2;1;2;3m");
        E(sgr_(b, sizeof b, s, 8, ANSI_CAP_UL_STYLES), "\\x1b[0;4:3;38;5;196;48;5;16m");
        E(sgr_(b, sizeof b, s, 4, 0), "\\x1b[0;4;91;40m");
    }
    {
        int u;
        const char* want[6] = { "\\x1b[0m", "\\x1b[0;4m", "\\x1b[0;4:2m", "\\x1b[0;4:3m", "\\x1b[0;4:4m", "\\x1b[0;4:5m" };
        for (u = 0; u < 6; u++) {
            ansi_style_t s = { DEF, DEF, DEF, (unsigned)u << ANSI_UL_SHIFT };
            E(sgr_(b, sizeof b, s, 24, ANSI_CAP_UL_STYLES), want[u]);
        }
        {
            ansi_style_t s = { DEF, DEF, DEF, ANSI_UL_DASHED << ANSI_UL_SHIFT };
            E(sgr_(b, sizeof b, s, 24, 0), "\\x1b[0;4m");
        }
    }
    EB(ansi_sgr_reset, "\\x1b[0m");
    E(ansi_cursor_to(b, sizeof b, 1, 1), "\\x1b[1;1H");
    E(ansi_cursor_to(b, sizeof b, 24, 80), "\\x1b[24;80H");
    E(ansi_cursor_to(b, sizeof b, 65535, 65535), "\\x1b[65535;65535H");
    E(ansi_cursor_move(b, sizeof b, ANSI_UP, 3), "\\x1b[3A");
    E(ansi_cursor_move(b, sizeof b, ANSI_DOWN, 1), "\\x1b[1B");
    E(ansi_cursor_move(b, sizeof b, ANSI_FORWARD, 65535), "\\x1b[65535C");
    E(ansi_cursor_move(b, sizeof b, ANSI_BACK, 12), "\\x1b[12D");
    E(ansi_cursor_move(b, sizeof b, ANSI_UP, 0), "");
    E(ansi_cursor_col(b, sizeof b, 7), "\\x1b[7G");
    EB(ansi_cursor_save, "\\x1b" "7");
    EB(ansi_cursor_restore, "\\x1b" "8");
    {
        int k;
        const char* want[7] = { "\\x1b[0 q", "\\x1b[1 q", "\\x1b[2 q", "\\x1b[3 q", "\\x1b[4 q", "\\x1b[5 q", "\\x1b[6 q" };
        for (k = 0; k < 7; k++)
            E(ansi_cursor_shape(b, sizeof b, k), want[k]);
    }
    E(ansi_erase_display(b, sizeof b, 0), "\\x1b[0J");
    E(ansi_erase_display(b, sizeof b, 2), "\\x1b[2J");
    E(ansi_erase_display(b, sizeof b, 3), "\\x1b[3J");
    E(ansi_erase_line(b, sizeof b, 0), "\\x1b[0K");
    E(ansi_erase_line(b, sizeof b, 2), "\\x1b[2K");
    E(ansi_erase_chars(b, sizeof b, 5), "\\x1b[5X");
    E(ansi_scroll(b, sizeof b, 3), "\\x1b[3S");
    E(ansi_scroll(b, sizeof b, -3), "\\x1b[3T");
    E(ansi_scroll(b, sizeof b, 0), "");
    E(ansi_scroll_region(b, sizeof b, 2, 20), "\\x1b[2;20r");
    E(ansi_scroll_region(b, sizeof b, 0, 0), "\\x1b[r");
    E(ansi_mode(b, sizeof b, ANSI_MODE_ALT_SCREEN, 1, 1), "\\x1b[?1049h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_ALT_SCREEN, 0, 1), "\\x1b[?1049l");
    E(ansi_mode(b, sizeof b, ANSI_MODE_PASTE, 1, 1), "\\x1b[?2004h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_FOCUS, 1, 1), "\\x1b[?1004h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_MOUSE_SGR, 1, 1), "\\x1b[?1006h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_MOUSE_ANY, 0, 1), "\\x1b[?1003l");
    E(ansi_mode(b, sizeof b, ANSI_MODE_SYNC, 1, 1), "\\x1b[?2026h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_GRAPHEMES, 1, 1), "\\x1b[?2027h");
    E(ansi_mode(b, sizeof b, ANSI_MODE_CURSOR, 0, 1), "\\x1b[?25l");
    E(ansi_mode(b, sizeof b, 4, 1, 0), "\\x1b[4h");
    E(ansi_mode(b, sizeof b, 9999, 0, 1), "\\x1b[?9999l");
    EB(ansi_soft_reset, "\\x1b[!p");
    E(ansi_link_open(b, sizeof b, "https://example.com/a?b=c;d", 27, NULL, 0, NULL), "\\x1b]8;;https://example.com/a?b=c;d\\x1b\\x5c");
    E(ansi_link_open(b, sizeof b, "HTTP://X.ORG", 12, "a.b_c-1", 7, NULL), "\\x1b]8;id=a.b_c-1;HTTP://X.ORG\\x1b\\x5c");
    E(ansi_link_open(b, sizeof b, "mailto:a@b.c", 12, NULL, 0, NULL), "\\x1b]8;;mailto:a@b.c\\x1b\\x5c");
    E(ansi_link_open(b, sizeof b, "gemini://x", 10, NULL, 0, sch), "\\x1b]8;;gemini://x\\x1b\\x5c");
    E(ansi_link_open(b, sizeof b, "gemini://x", 10, NULL, 0, NULL), "ERR-3");
    E(ansi_link_open(b, sizeof b, "http://x", 8, NULL, 0, none), "ERR-3");
    EB(ansi_link_close, "\\x1b]8;;\\x1b\\x5c");
    E(ansi_notify9(b, sizeof b, "build done", 10), "\\x1b]9;build done\\x1b\\x5c");
    E(ansi_notify9(b, sizeof b, "h\xc3\xa9", 3), "\\x1b]9;h\\xc3\\xa9\\x1b\\x5c");
    E(ansi_notify777(b, sizeof b, "T", 1, "a;b", 3), "\\x1b]777;notify;T;a;b\\x1b\\x5c");
    E(ansi_notify777(b, sizeof b, "T", 1, "", 0), "\\x1b]777;notify;T;\\x1b\\x5c");
    E(ansi_progress(b, sizeof b, 1, 50), "\\x1b]9;4;1;50\\x1b\\x5c");
    E(ansi_progress(b, sizeof b, 0, 77), "\\x1b]9;4;0;0\\x1b\\x5c");
    E(ansi_progress(b, sizeof b, 2, 100), "\\x1b]9;4;2;100\\x1b\\x5c");
    E(ansi_progress(b, sizeof b, 3, 30), "\\x1b]9;4;3;0\\x1b\\x5c");
    E(ansi_progress(b, sizeof b, 4, 0), "\\x1b]9;4;4;0\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'A', -1, NULL, 0), "\\x1b]133;A\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'A', -1, "aid=7;cl=line", 13), "\\x1b]133;A;aid=7;cl=line\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'B', -1, NULL, 0), "\\x1b]133;B\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'C', -1, NULL, 0), "\\x1b]133;C\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'D', 0, NULL, 0), "\\x1b]133;D;0\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'D', 255, NULL, 0), "\\x1b]133;D;255\\x1b\\x5c");
    E(ansi_mark(b, sizeof b, 'D', -1, NULL, 0), "\\x1b]133;D\\x1b\\x5c");
    E(ansi_cwd(b, sizeof b, "host", 4, "/a b/c", 6), "\\x1b]7;file://host/a%20b/c\\x1b\\x5c");
    E(ansi_cwd(b, sizeof b, "", 0, "/", 1), "\\x1b]7;file:///\\x1b\\x5c");
    E(ansi_cwd(b, sizeof b, "h", 1, "/\xc3\xa9%;?#\n", 8), "\\x1b]7;file://h/%C3%A9%25%3B%3F%23%0A\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, NULL, 0, (const uint8_t*)"hello", 5), "\\x1b]52;c;aGVsbG8=\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, "p", 1, (const uint8_t*)"hi", 2), "\\x1b]52;p;aGk=\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, "cs0", 3, (const uint8_t*)"abc", 3), "\\x1b]52;cs0;YWJj\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, "c", 1, (const uint8_t*)"", 0), "\\x1b]52;c;\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, "c", 1, (const uint8_t*)"\xff\xfe", 2), "\\x1b]52;c;//4=\\x1b\\x5c");
    E(ansi_clip_write(b, sizeof b, "c", 1, (const uint8_t*)"\x00", 1), "\\x1b]52;c;AA==\\x1b\\x5c");
}

static void sizes(void)
{
    fk_rng_t r = fk_stream("sizes");
    unsigned long it, iters = fk_iters(3000);
    fk_case = "sizes";
    for (it = 0; it < iters; it++) {
        char big[600], buf[610];
        ptrdiff_t need;
        size_t cap, i;
        int which = (int)fk_below(&r, 12);
        uint8_t data[40];
        fk_bytes(&r, data, sizeof data);
#define CALL(o, c)                                                                               \
    (which == 0    ? ansi_cursor_to(o, c, 1 + (int)fk_below(&r, 300), 1 + (int)fk_below(&r, 300)) \
            : which == 1  ? ansi_mode(o, c, 1 + (int)fk_below(&r, 9999), (int)fk_below(&r, 2), (int)fk_below(&r, 2)) \
            : which == 2  ? ansi_progress(o, c, (int)fk_below(&r, 5), (int)fk_below(&r, 101))     \
            : which == 3  ? ansi_clip_write(o, c, "c", 1, data, fk_below(&r, 41))                 \
            : which == 4  ? ansi_cwd(o, c, "h", 1, "/a/b c", 6)                                   \
            : which == 5  ? ansi_link_open(o, c, "https://a.b/c", 13, "id1", 3, NULL)             \
            : which == 6  ? ansi_notify777(o, c, "t", 1, "bb", 2)                                 \
            : which == 7  ? ansi_sanitize(o, c, data, fk_below(&r, 41), (unsigned)fk_below(&r, 16)) \
            : which == 8  ? ansi_mark(o, c, 'D', (int)fk_below(&r, 256), "aid=1", 5)              \
            : which == 9  ? ansi_cursor_move(o, c, ANSI_FORWARD, (int)fk_below(&r, 70000))       \
            : which == 10 ? ansi_scroll_region(o, c, 1, 2 + (int)fk_below(&r, 5000))              \
                          : ansi_sgr(o, c, &(ansi_style_t) { RGB(fk_below(&r, 256), 3, 4), IDX(fk_below(&r, 256)), RGB(1, 2, fk_below(&r, 256)), (unsigned)fk_below(&r, 256) | ((unsigned)fk_below(&r, 6) << ANSI_UL_SHIFT) }, (ansi_profile_t) { 24, (unsigned)fk_below(&r, 16) }))
        {
            fk_rng_t save = r;
            need = CALL(NULL, 0);
            r = save;
            if (need < 0 || need > (ptrdiff_t)sizeof big)
                continue;
        }
        {
            fk_rng_t save = r;
            ptrdiff_t full = CALL(big, sizeof big);
            FK_CHECK(full == need, "size query %td != written %td (case %d)", need, full, which);
            for (cap = 0; cap <= (size_t)need + 2; cap++) {
                ptrdiff_t got;
                r = save;
                memset(buf, 0x5a, sizeof buf);
                got = CALL(buf, cap);
                FK_CHECK(got == need, "cap %zu returned %td want %td (case %d)", cap, got, need, which);
                for (i = cap; i < sizeof buf; i++)
                    if (buf[i] != 0x5a) {
                        FK_CHECK(0, "write past cap %zu at %zu (case %d)", cap, i, which);
                        break;
                    }
                if ((size_t)need <= cap)
                    FK_CHECK(!memcmp(buf, big, (size_t)need), "output differs at cap %zu (case %d)", cap, which);
                else
                    FK_CHECK(!memcmp(buf, big, cap), "prefix differs at cap %zu (case %d)", cap, which);
            }
            r = save;
            (void)CALL(NULL, 0);
        }
    }
}

static void colors(void)
{
    static const int V[] = { 0, 1, 7, 8, 9, 18, 47, 48, 94, 95, 96, 114, 115, 116, 134, 135, 136, 154, 155, 156, 174, 175, 176, 195, 196, 214, 215, 216, 235, 236, 238, 239, 247, 248, 254, 255 };
    fk_rng_t r = fk_stream("color");
    size_t a, b, c;
    unsigned long it;
    fk_case = "color";
    for (a = 0; a < sizeof V / sizeof V[0]; a++)
        for (b = 0; b < sizeof V / sizeof V[0]; b++)
            for (c = 0; c < sizeof V / sizeof V[0]; c++) {
                ansi_color_t x = RGB(V[a], V[b], V[c]), d256 = ansi_color_down(x, ANSI_DEPTH_256), d16 = ansi_color_down(x, ANSI_DEPTH_16);
                FK_CHECK(d256.kind == 1 && d256.a == brute(V[a], V[b], V[c], 16, 256), "rgb(%d,%d,%d)->256 got %d want %d", V[a], V[b], V[c], d256.a, brute(V[a], V[b], V[c], 16, 256));
                FK_CHECK(d16.kind == 1 && d16.a == brute(V[a], V[b], V[c], 0, 16), "rgb(%d,%d,%d)->16 got %d want %d", V[a], V[b], V[c], d16.a, brute(V[a], V[b], V[c], 0, 16));
            }
    for (it = 0; it < fk_iters(60000); it++) {
        int rr = (int)fk_below(&r, 256), gg = (int)fk_below(&r, 256), bb = (int)fk_below(&r, 256);
        ansi_color_t d256 = ansi_color_down(RGB(rr, gg, bb), ANSI_DEPTH_256);
        FK_CHECK(d256.a == brute(rr, gg, bb, 16, 256), "rgb(%d,%d,%d)->256 got %d want %d", rr, gg, bb, d256.a, brute(rr, gg, bb, 16, 256));
    }
    for (a = 0; a < 256; a++) {
        ansi_color_t x = IDX(a), d16 = ansi_color_down(x, ANSI_DEPTH_16), d256 = ansi_color_down(x, ANSI_DEPTH_256), dt = ansi_color_down(x, ANSI_DEPTH_TRUE), dn = ansi_color_down(x, ANSI_DEPTH_NONE);
        int rr, gg, bb;
        if (a < 16) {
            rr = gg = bb = 0;
            FK_CHECK(d16.a == a, "idx %zu below 16 stays", a);
        } else {
            unsigned best = ~0u;
            int i, bi = 0;
            if (a < 232) {
                rr = (int[]) { 0, 95, 135, 175, 215, 255 }[(a - 16) / 36];
                gg = (int[]) { 0, 95, 135, 175, 215, 255 }[((a - 16) / 6) % 6];
                bb = (int[]) { 0, 95, 135, 175, 215, 255 }[(a - 16) % 6];
            } else
                rr = gg = bb = 8 + 10 * ((int)a - 232);
            for (i = 0; i < 16; i++) {
                unsigned d = pal_dist(rr, gg, bb, i);
                if (d < best) {
                    best = d;
                    bi = i;
                }
            }
            FK_CHECK(d16.kind == 1 && d16.a == bi, "idx %zu ->16 got %d want %d", a, d16.a, bi);
        }
        FK_CHECK(d256.kind == 1 && d256.a == a && dt.kind == 1 && dt.a == a, "idx %zu unchanged at depth >= 256", a);
        FK_CHECK(dn.kind == 0, "depth none gives default");
    }
    FK_CHECK(ansi_color_down(DEF, 24).kind == 0 && ansi_color_down(RGB(1, 2, 3), 24).c == 3, "default and truecolor pass through");
}

typedef struct {
    ansi_color_t fg, bg, ul;
    unsigned bold, dim, ital, ulst, blink, inv, hid, strike, over;
} model_style_t;

static int sub_get(const vtp_event_t* e, int* i, int32_t* out, int max)
{
    int n = 0;
    out[n++] = e->params[*i];
    (*i)++;
    while (*i < e->nparams && ((e->colon >> *i) & 1) && n < max)
        out[n++] = e->params[(*i)++];
    return n;
}

static int model_color(int32_t* g, int n, ansi_color_t* c)
{
    if (n >= 3 && g[1] == 5) {
        if (g[2] < 0 || g[2] > 255)
            return 0;
        c->kind = 1;
        c->a = (uint8_t)g[2];
        return 1;
    }
    if (n >= 5 && g[1] == 2) {
        int o = n == 5 ? 2 : 3;
        if (n != 5 && n != 6)
            return 0;
        c->kind = 2;
        c->a = (uint8_t)g[o];
        c->b = (uint8_t)g[o + 1];
        c->c = (uint8_t)g[o + 2];
        return 1;
    }
    return 0;
}

static int interpret(const vtp_event_t* e, model_style_t* m)
{
    int i = 0;
    memset(m, 0, sizeof *m);
    if (e->kind != VTP_CSI || e->final != 'm' || e->priv || e->ninter)
        return 0;
    while (i < e->nparams) {
        int32_t g[8];
        int n, start = i;
        int32_t v;
        if (e->params[i] == 38 || e->params[i] == 48 || e->params[i] == 58) {
            int base = e->params[i];
            ansi_color_t c = { 0, 0, 0, 0 };
            if (((e->colon >> (i + 1)) & 1) && i + 1 < e->nparams) {
                n = sub_get(e, &i, g, 8);
                if (!model_color(g, n, &c))
                    return 0;
            } else if (i + 2 < e->nparams && e->params[i + 1] == 5) {
                g[0] = base;
                g[1] = 5;
                g[2] = e->params[i + 2];
                i += 3;
                if (!model_color(g, 3, &c))
                    return 0;
            } else if (i + 4 < e->nparams && e->params[i + 1] == 2) {
                g[0] = base;
                g[1] = 2;
                g[2] = e->params[i + 2];
                g[3] = e->params[i + 3];
                g[4] = e->params[i + 4];
                i += 5;
                if (!model_color(g, 5, &c))
                    return 0;
            } else
                return 0;
            if (base == 38)
                m->fg = c;
            else if (base == 48)
                m->bg = c;
            else
                m->ul = c;
            continue;
        }
        n = sub_get(e, &i, g, 8);
        v = g[0];
        (void)start;
        if (v == 4 && n == 2)
            m->ulst = (unsigned)g[1];
        else if (n != 1)
            return 0;
        else if (v == 0)
            memset(m, 0, sizeof *m);
        else if (v == 1)
            m->bold = 1;
        else if (v == 2)
            m->dim = 1;
        else if (v == 3)
            m->ital = 1;
        else if (v == 4)
            m->ulst = 1;
        else if (v == 5)
            m->blink = 1;
        else if (v == 7)
            m->inv = 1;
        else if (v == 8)
            m->hid = 1;
        else if (v == 9)
            m->strike = 1;
        else if (v == 53)
            m->over = 1;
        else if (v >= 30 && v <= 37) {
            m->fg.kind = 1;
            m->fg.a = (uint8_t)(v - 30);
        } else if (v >= 90 && v <= 97) {
            m->fg.kind = 1;
            m->fg.a = (uint8_t)(v - 90 + 8);
        } else if (v >= 40 && v <= 47) {
            m->bg.kind = 1;
            m->bg.a = (uint8_t)(v - 40);
        } else if (v >= 100 && v <= 107) {
            m->bg.kind = 1;
            m->bg.a = (uint8_t)(v - 100 + 8);
        } else
            return 0;
    }
    return 1;
}

static int same_color(ansi_color_t a, ansi_color_t b)
{
    return a.kind == b.kind && (a.kind == 0 || (a.a == b.a && (a.kind == 1 || (a.b == b.b && a.c == b.c))));
}

typedef struct {
    col_t c;
    vtp_event_t last;
    int n, other;
    uint8_t* dat;
} cap_t;

static void cap_free(cap_t* k)
{
    free(k->c.b);
    free(k->c.tx);
    free(k->dat);
}

static void on_cap(void* ud, const vtp_event_t* e)
{
    cap_t* k = (cap_t*)ud;
    k->n++;
    if (e->kind != VTP_TEXT && !(e->kind == VTP_EXEC && (e->final == '\n' || e->final == '\t')))
        k->other++;
    k->last = *e;
    if (e->data) {
        free(k->dat);
        k->dat = (uint8_t*)malloc(e->len + 1);
        memcpy(k->dat, e->data, e->len);
        k->last.data = k->dat;
    }
    on_event(&k->c, e);
}

static void parse1(const char* s, size_t n, cap_t* k)
{
    vtp_t* p = vtp_new(NULL);
    memset(k, 0, sizeof *k);
    (void)vtp_feed(p, (const uint8_t*)s, n, on_cap, k);
    vtp_finish(p, on_cap, k);
    flush(&k->c);
    vtp_free(p);
}

static void sgr_model(void)
{
    fk_rng_t r = fk_stream("sgr");
    unsigned long it;
    fk_case = "sgr";
    for (it = 0; it < fk_iters(20000); it++) {
        ansi_style_t s;
        ansi_profile_t pr;
        char buf[512];
        ptrdiff_t n;
        cap_t k;
        model_style_t m;
        ansi_color_t fg, bg, ul;
        static const int depths[] = { 0, 4, 8, 24 };
        unsigned ulst;
        s.fg = fk_chance(&r, 25) ? DEF : fk_chance(&r, 50) ? IDX(fk_below(&r, 256)) : RGB(fk_below(&r, 256), fk_below(&r, 256), fk_below(&r, 256));
        s.bg = fk_chance(&r, 25) ? DEF : fk_chance(&r, 50) ? IDX(fk_below(&r, 256)) : RGB(fk_below(&r, 256), fk_below(&r, 256), fk_below(&r, 256));
        s.ul = fk_chance(&r, 50) ? DEF : fk_chance(&r, 50) ? IDX(fk_below(&r, 256)) : RGB(fk_below(&r, 256), fk_below(&r, 256), fk_below(&r, 256));
        s.attrs = (unsigned)fk_below(&r, 256) | ((unsigned)fk_below(&r, 6) << ANSI_UL_SHIFT);
        pr.depth = depths[fk_below(&r, 4)];
        pr.caps = (unsigned)fk_below(&r, 16);
        n = ansi_sgr(buf, sizeof buf, &s, pr);
        FK_CHECK(n > 0 && (size_t)n <= sizeof buf, "sgr size %td", n);
        parse1(buf, (size_t)n, &k);
        FK_CHECK(k.n == 1 && interpret(&k.last, &m), "sgr output is not exactly one parsable SGR: %s", k.c.b ? k.c.b : "");
        fg = ansi_color_down(s.fg, pr.depth);
        bg = ansi_color_down(s.bg, pr.depth);
        ul = (pr.caps & ANSI_CAP_UL_COLOR) ? ansi_color_down(s.ul, pr.depth) : DEF;
        ulst = (s.attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT;
        if (ulst > 1 && !(pr.caps & ANSI_CAP_UL_STYLES))
            ulst = 1;
        FK_CHECK(same_color(m.fg, fg) && same_color(m.bg, bg) && same_color(m.ul, ul), "sgr colours differ: %s", k.c.b ? k.c.b : "");
        FK_CHECK(m.bold == !!(s.attrs & ANSI_BOLD) && m.dim == !!(s.attrs & ANSI_DIM) && m.ital == !!(s.attrs & ANSI_ITALIC) && m.blink == !!(s.attrs & ANSI_BLINK) && m.inv == !!(s.attrs & ANSI_INVERSE) && m.hid == !!(s.attrs & ANSI_HIDDEN) && m.strike == !!(s.attrs & ANSI_STRIKE), "sgr attrs differ: %s", k.c.b ? k.c.b : "");
        FK_CHECK(m.ulst == ulst && m.over == (unsigned)(!!(s.attrs & ANSI_OVERLINE) && (pr.caps & ANSI_CAP_OVERLINE) != 0), "sgr underline/overline differ: %s", k.c.b ? k.c.b : "");
        cap_free(&k);
    }
    {
        ansi_style_t bad = { DEF, DEF, DEF, 0x800 };
        char b[64];
        FK_CHECK(sgr_(b, sizeof b, bad, 24, 0) == ANSI_E_RANGE, "unknown attr bit refused");
        bad.attrs = 6u << ANSI_UL_SHIFT;
        FK_CHECK(sgr_(b, sizeof b, bad, 24, 0) == ANSI_E_RANGE, "underline style 6 refused");
        bad.attrs = 0;
        bad.fg.kind = 3;
        FK_CHECK(sgr_(b, sizeof b, bad, 24, 0) == ANSI_E_RANGE, "colour kind 3 refused");
        bad.fg.kind = 0;
        FK_CHECK(sgr_(b, sizeof b, bad, 7, 0) == ANSI_E_RANGE, "depth 7 refused");
        FK_CHECK(sgr_(b, sizeof b, bad, 24, 16) == ANSI_E_RANGE, "unknown cap refused");
    }
}

static void rt(const char* what, ptrdiff_t n, const char* buf, const char* want)
{
    cap_t k;
    FK_CHECK(n > 0, "%s: encode failed %td", what, n);
    if (n <= 0)
        return;
    parse1(buf, (size_t)n, &k);
    FK_CHECK(!strcmp(k.c.b ? k.c.b : "", want), "%s: parsed differently\n    got : %s\n    want: %s", what, k.c.b ? k.c.b : "", want);
    cap_free(&k);
    nround++;
}

#define RT(what, expr, want)                       \
    do {                                           \
        char b_[8192];                             \
        ptrdiff_t n_ = (expr);                     \
        rt(what, n_, b_, want);                    \
    } while (0)

static void roundtrip(void)
{
    char b[8192];
    unsigned long it;
    fk_rng_t r = fk_stream("roundtrip");
    fk_case = "roundtrip";
    RT("cup", ansi_cursor_to(b_, sizeof b_, 5, 7), "C-[5;7]/H ");
    RT("cuu", ansi_cursor_move(b_, sizeof b_, ANSI_UP, 4), "C-[4]/A ");
    RT("cud", ansi_cursor_move(b_, sizeof b_, ANSI_DOWN, 4), "C-[4]/B ");
    RT("cuf", ansi_cursor_move(b_, sizeof b_, ANSI_FORWARD, 4), "C-[4]/C ");
    RT("cub", ansi_cursor_move(b_, sizeof b_, ANSI_BACK, 4), "C-[4]/D ");
    RT("cha", ansi_cursor_col(b_, sizeof b_, 9), "C-[9]/G ");
    RT("save", ansi_cursor_save(b_, sizeof b_), "E/7 ");
    RT("restore", ansi_cursor_restore(b_, sizeof b_), "E/8 ");
    RT("decscusr", ansi_cursor_shape(b_, sizeof b_, 5), "C-[5] /q ");
    RT("ed", ansi_erase_display(b_, sizeof b_, 3), "C-[3]/J ");
    RT("el", ansi_erase_line(b_, sizeof b_, 1), "C-[1]/K ");
    RT("ech", ansi_erase_chars(b_, sizeof b_, 8), "C-[8]/X ");
    RT("su", ansi_scroll(b_, sizeof b_, 2), "C-[2]/S ");
    RT("sd", ansi_scroll(b_, sizeof b_, -2), "C-[2]/T ");
    RT("decstbm", ansi_scroll_region(b_, sizeof b_, 3, 9), "C-[3;9]/r ");
    RT("decstbm reset", ansi_scroll_region(b_, sizeof b_, 0, 0), "C-[]/r ");
    RT("decset", ansi_mode(b_, sizeof b_, 2004, 1, 1), "C?[2004]/h ");
    RT("decrst", ansi_mode(b_, sizeof b_, 1049, 0, 1), "C?[1049]/l ");
    RT("sm", ansi_mode(b_, sizeof b_, 4, 1, 0), "C-[4]/h ");
    RT("decstr", ansi_soft_reset(b_, sizeof b_), "C-[]!/p ");
    RT("link", ansi_link_open(b_, sizeof b_, "https://a.example/x", 19, "k1", 2, NULL), "O\"8;id=k1;https://a.example/x\" S ");
    RT("link close", ansi_link_close(b_, sizeof b_), "O\"8;;\" S ");
    RT("notify9", ansi_notify9(b_, sizeof b_, "done \xc3\xa9", 7), "O\"9;done \\xc3\\xa9\" S ");
    RT("notify777", ansi_notify777(b_, sizeof b_, "T", 1, "b;c", 3), "O\"777;notify;T;b;c\" S ");
    RT("progress", ansi_progress(b_, sizeof b_, 1, 42), "O\"9;4;1;42\" S ");
    RT("mark A", ansi_mark(b_, sizeof b_, 'A', -1, "aid=1", 5), "O\"133;A;aid=1\" S ");
    RT("mark D", ansi_mark(b_, sizeof b_, 'D', 3, NULL, 0), "O\"133;D;3\" S ");
    RT("cwd", ansi_cwd(b_, sizeof b_, "h", 1, "/x y", 4), "O\"7;file://h/x%20y\" S ");
    RT("clip", ansi_clip_write(b_, sizeof b_, "c", 1, (const uint8_t*)"hi", 2), "O\"52;c;aGk=\" S ");
    RT("sgr reset", ansi_sgr_reset(b_, sizeof b_), "C-[0]/m ");
    for (it = 0; it < fk_iters(4000); it++) {
        size_t n = fk_size(&r, 200), i;
        uint8_t data[200];
        char out[700];
        ptrdiff_t k;
        cap_t c;
        fk_bytes(&r, data, n);
        k = ansi_clip_write(out, sizeof out, "c", 1, data, n);
        FK_CHECK(k > 0, "clip encode");
        if (k > 0) {
            parse1(out, (size_t)k, &c);
            FK_CHECK(c.n == 1 && c.last.kind == VTP_OSC && c.last.term == VTP_TERM_ST, "clip is one OSC with ST: %s", c.c.b ? c.c.b : "");
            {
                size_t rest;
                int32_t code;
                (void)code;
                (void)rest;
            }
            {
                static const char inv[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                size_t j, nb = c.last.len - 5, pad = 0;
                const uint8_t* d = c.last.data + 5;
                FK_CHECK(c.last.len >= 5 && !memcmp(c.last.data, "52;c;", 5) && nb == 4 * ((n + 2) / 3), "clip payload length %zu for %zu bytes", nb, n);
                for (j = 0; j < nb; j++)
                    if (d[j] == '=')
                        pad++;
                    else
                        FK_CHECK(strchr(inv, d[j]) != NULL, "clip alphabet");
                FK_CHECK(pad == (n % 3 ? 3 - n % 3 : 0), "clip padding %zu for %zu bytes", pad, n);
            }
            cap_free(&c);
        }
        (void)i;
    }
    (void)b;
}

static void injection(const uint8_t* p, size_t n, unsigned fl, const char* what)
{
    cap_t k;
    parse1((const char*)p, n, &k);
    FK_CHECK(!k.other, "%s: sanitized text parses as more than text (flags %u): %.300s", what, fl, k.c.b ? k.c.b : "");
    cap_free(&k);
}

static const char* const SAN_ALPHA[] = {
    "\x1b[]P_^X\\\x07;:0123456789 mHhlqp?<>=!$%&'()*+,-./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz{|}~\x18\x1a\x7f\n\t\r\x01\x00",
    "\xc2\x80\x9f\xa0\xc3\xa9\xe2\x9c\x93\xed\xa0\xf0\x9f\x98\x80\xf4\x90\xff\xc0\xaf\xe0\x80 aZ",
    "\x1b]8;;http://x\x1b\\hello\x1b]8;;\x1b\\ \x1b[31mred\x1b[0m \x1b]0;t\x07 \x1bP1$r\x1b\\ \x1b_G\x1b\\",
};

static void sanitize(void)
{
    fk_rng_t r = fk_stream("sanitize");
    unsigned long it;
    uint8_t *in = (uint8_t*)malloc(2048), *ref = (uint8_t*)malloc(3 * 2048 + 8), *o1 = (uint8_t*)malloc(3 * 2048 + 8), *o2 = (uint8_t*)malloc(3 * 2048 + 8);
    fk_case = "sanitize";
    for (it = 0; it < fk_iters(20000); it++) {
        size_t n = fk_size(&r, 1500), rn = 0;
        unsigned fl = (unsigned)fk_below(&r, 16);
        const char* al = SAN_ALPHA[fk_below(&r, 3)];
        ptrdiff_t k1, k2;
        if (fk_chance(&r, 25))
            fk_bytes(&r, in, n);
        else
            fk_pick_bytes(&r, in, n, al);
        k1 = ansi_sanitize((char*)o1, 3 * 2048 + 8, in, n, fl);
        FK_CHECK(k1 >= 0 && (size_t)k1 <= 3 * n, "sanitize size %td for %zu input bytes", k1, n);
        if (k1 < 0)
            continue;
        FK_CHECK(scan_clean(o1, (size_t)k1, fl), "sanitize output holds a control byte (flags %u)", fl);
        {
            col_t c;
            memset(&c, 0, sizeof c);
            {
                size_t i = 0;
                int valid = 1;
                while (i < (size_t)k1 && valid) {
                    int ok;
                    size_t l;
                    uint8_t b = o1[i];
                    if (b < 0x80) {
                        i++;
                        continue;
                    }
                    if (b < 0xc2 || b > 0xf4) {
                        valid = 0;
                        break;
                    }
                    l = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
                    ok = i + l <= (size_t)k1;
                    {
                        size_t q;
                        for (q = 1; ok && q < l; q++)
                            ok = (o1[i + q] & 0xc0) == 0x80;
                    }
                    if (!ok) {
                        valid = 0;
                        break;
                    }
                    i += l;
                }
                FK_CHECK(valid, "sanitize output is not UTF-8");
            }
        }
        if (ref_san(in, n, fl, ref, &rn) && ((size_t)k1 != rn || memcmp(o1, ref, rn))) {
            size_t d = 0, q;
            while (d < rn && d < (size_t)k1 && o1[d] == ref[d])
                d++;
            FK_CHECK(0, "sanitize differs from the code-point reference at %zu (flags %u, %zu in, %td out, ref %zu)", d, fl, n, k1, rn);
            if (fk_fails < 4) {
                for (q = 0; q < n && q < 80; q++)
                    printf("%02x", in[q]);
                printf("\n  out: ");
                for (q = d > 8 ? d - 8 : 0; q < (size_t)k1 && q < d + 8; q++)
                    printf("%02x", o1[q]);
                printf("\n  ref: ");
                for (q = d > 8 ? d - 8 : 0; q < rn && q < d + 8; q++)
                    printf("%02x", ref[q]);
                printf("\n");
            }
        }
        k2 = ansi_sanitize((char*)o2, 3 * 2048 + 8, o1, (size_t)k1, fl);
        FK_CHECK(k2 == k1 && !memcmp(o1, o2, (size_t)k1), "sanitize is not idempotent (flags %u)", fl);
        injection(o1, (size_t)k1, fl, "random");
        nsan++;
    }
    free(in);
    free(ref);
    free(o1);
    free(o2);
}

static void gen_piece(fk_rng_t* r, col_t* want, uint8_t* out, size_t* on, unsigned fl)
{
    static const char* const words[] = { "hello", "w\xc3\xb6rld", "\xe2\x9c\x93 ok", "\xf0\x9f\x98\x80", "a b  c", "" };
    uint8_t* p = out + *on;
    size_t k = 0;
    switch (fk_below(r, 7)) {
    case 0:
    case 1: {
        const char* w = words[fk_below(r, 6)];
        memcpy(p, w, strlen(w));
        k = strlen(w);
        if (k)
            acc(want, 1, (const uint8_t*)w, k);
        break;
    }
    case 2: {
        int np = (int)fk_below(r, 5), i;
        p[k++] = 0x1b;
        p[k++] = '[';
        if (fk_chance(r, 20))
            p[k++] = '?';
        for (i = 0; i < np; i++) {
            if (i)
                p[k++] = fk_chance(r, 20) ? ':' : ';';
            k += (size_t)snprintf((char*)p + k, 40, "%u", (unsigned)fk_below(r, 300));
        }
        p[k++] = (uint8_t)(0x40 + fk_below(r, 0x3f));
        break;
    }
    case 3:
        p[k++] = 0x1b;
        p[k++] = ']';
        k += (size_t)snprintf((char*)p + k, 40, "%u;pay load\xc3\xa9", (unsigned)fk_below(r, 150));
        if (fk_chance(r, 50))
            p[k++] = 0x07;
        else {
            p[k++] = 0x1b;
            p[k++] = '\\';
        }
        break;
    case 4:
        p[k++] = 0x1b;
        p[k++] = "P_^X"[fk_below(r, 4)];
        k += (size_t)snprintf((char*)p + k, 40, "data;1");
        p[k++] = 0x1b;
        p[k++] = '\\';
        break;
    case 5:
        p[k++] = 0x1b;
        if (fk_chance(r, 50))
            p[k++] = (uint8_t)(0x20 + fk_below(r, 16));
        p[k++] = "78=>cDEFHM"[fk_below(r, 10)];
        break;
    default:
        if (fk_chance(r, 50)) {
            p[k++] = '\n';
            if (fl & ANSI_SAN_KEEP_NL)
                m_exec(want, '\n');
        } else {
            p[k++] = '\t';
            if (fl & ANSI_SAN_KEEP_TAB)
                m_exec(want, '\t');
        }
        break;
    }
    *on += k;
}

static void strip_model(void)
{
    fk_rng_t r = fk_stream("strip");
    unsigned long it;
    uint8_t in[4096];
    fk_case = "strip";
    for (it = 0; it < fk_iters(8000); it++) {
        col_t want;
        size_t n = 0, pieces = fk_below(&r, 12), i;
        unsigned fl = ANSI_SAN_STRIP_SEQ | ((unsigned)fk_below(&r, 4));
        uint8_t out[8192];
        ptrdiff_t k;
        cap_t c;
        memset(&want, 0, sizeof want);
        for (i = 0; i < pieces; i++)
            gen_piece(&r, &want, in, &n, fl);
        k = ansi_sanitize((char*)out, sizeof out, in, n, fl);
        flush(&want);
        FK_CHECK(k >= 0, "strip failed");
        if (k < 0)
            continue;
        if (k == 0) {
            FK_CHECK(!want.b || !want.b[0], "strip produced nothing but the model has text: %s", want.b);
        } else {
            parse1((const char*)out, (size_t)k, &c);
            FK_CHECK(!strcmp(c.c.b ? c.c.b : "", want.b ? want.b : ""), "strip differs from the vtparse text model:\n    got : %s\n    want: %s", c.c.b ? c.c.b : "", want.b ? want.b : "");
            cap_free(&c);
        }
        free(want.b);
        free(want.tx);
        nsan++;
    }
}

static void bounds(void)
{
    char b[8192];
    char* big = (char*)malloc(ANSI_URI_MAX + 8);
    uint8_t* clip;
    size_t i;
    const char* sch[] = { "http", "https", NULL };
    fk_case = "bound";
    FK_CHECK(ansi_cursor_to(b, sizeof b, 0, 1) == ANSI_E_RANGE, "row 0");
    FK_CHECK(ansi_cursor_to(b, sizeof b, 1, 0) == ANSI_E_RANGE, "col 0");
    FK_CHECK(ansi_cursor_to(b, sizeof b, 65536, 1) == ANSI_E_RANGE, "row max+1");
    FK_CHECK(ansi_cursor_to(b, sizeof b, 1, 65536) == ANSI_E_RANGE, "col max+1");
    FK_CHECK(ansi_cursor_to(b, sizeof b, -1, 1) == ANSI_E_RANGE, "row -1");
    FK_CHECK(ansi_cursor_move(b, sizeof b, ANSI_UP, 65536) == ANSI_E_RANGE, "move max+1");
    FK_CHECK(ansi_cursor_move(b, sizeof b, ANSI_UP, -1) == ANSI_E_RANGE, "move -1");
    FK_CHECK(ansi_cursor_move(b, sizeof b, 'E', 1) == ANSI_E_RANGE, "bad direction");
    FK_CHECK(ansi_cursor_move(b, sizeof b, 'E', 0) == ANSI_E_RANGE, "bad direction with n=0");
    FK_CHECK(ansi_cursor_col(b, sizeof b, 0) == ANSI_E_RANGE && ansi_cursor_col(b, sizeof b, 65536) == ANSI_E_RANGE, "col edges");
    FK_CHECK(ansi_cursor_shape(b, sizeof b, 7) == ANSI_E_RANGE && ansi_cursor_shape(b, sizeof b, -1) == ANSI_E_RANGE, "shape edges");
    FK_CHECK(ansi_erase_display(b, sizeof b, 4) == ANSI_E_RANGE && ansi_erase_display(b, sizeof b, -1) == ANSI_E_RANGE, "ED edges");
    FK_CHECK(ansi_erase_line(b, sizeof b, 3) == ANSI_E_RANGE, "EL edge");
    FK_CHECK(ansi_erase_chars(b, sizeof b, 0) == ANSI_E_RANGE && ansi_erase_chars(b, sizeof b, 65536) == ANSI_E_RANGE, "ECH edges");
    FK_CHECK(ansi_scroll(b, sizeof b, 65536) == ANSI_E_RANGE && ansi_scroll(b, sizeof b, -65536) == ANSI_E_RANGE, "scroll edges");
    FK_CHECK(ansi_scroll(b, sizeof b, 65535) > 0 && ansi_scroll(b, sizeof b, -65535) > 0, "scroll max");
    FK_CHECK(ansi_scroll_region(b, sizeof b, 1, 1) == ANSI_E_RANGE && ansi_scroll_region(b, sizeof b, 5, 4) == ANSI_E_RANGE && ansi_scroll_region(b, sizeof b, 0, 5) == ANSI_E_RANGE && ansi_scroll_region(b, sizeof b, 1, 65536) == ANSI_E_RANGE && ansi_scroll_region(b, sizeof b, 5, 0) == ANSI_E_RANGE, "region edges");
    FK_CHECK(ansi_scroll_region(b, sizeof b, 1, 2) > 0 && ansi_scroll_region(b, sizeof b, 65534, 65535) > 0, "region ok edges");
    FK_CHECK(ansi_mode(b, sizeof b, 0, 1, 1) == ANSI_E_RANGE && ansi_mode(b, sizeof b, 10000, 1, 1) == ANSI_E_RANGE && ansi_mode(b, sizeof b, 1, 1, 1) > 0 && ansi_mode(b, sizeof b, 9999, 1, 1) > 0, "mode edges");
    FK_CHECK(ansi_progress(b, sizeof b, -1, 0) == ANSI_E_RANGE && ansi_progress(b, sizeof b, 5, 0) == ANSI_E_RANGE && ansi_progress(b, sizeof b, 1, -1) == ANSI_E_RANGE && ansi_progress(b, sizeof b, 1, 101) == ANSI_E_RANGE, "progress edges");
    FK_CHECK(ansi_progress(b, sizeof b, 0, 101) == ANSI_E_RANGE, "progress pct validated even when ignored");
    FK_CHECK(ansi_mark(b, sizeof b, 'E', -1, NULL, 0) == ANSI_E_RANGE && ansi_mark(b, sizeof b, 'D', 256, NULL, 0) == ANSI_E_RANGE && ansi_mark(b, sizeof b, 'D', -2, NULL, 0) == ANSI_E_RANGE && ansi_mark(b, sizeof b, 'A', 0, NULL, 0) == ANSI_E_RANGE, "mark edges");
    FK_CHECK(ansi_mark(b, sizeof b, 'A', -1, "a\x1b", 2) == ANSI_E_INVAL && ansi_mark(b, sizeof b, 'A', -1, "a b", 3) == ANSI_E_INVAL, "mark opts alphabet");
    {
        char o[300];
        memset(o, 'a', sizeof o);
        FK_CHECK(ansi_mark(b, sizeof b, 'A', -1, o, 256) > 0 && ansi_mark(b, sizeof b, 'A', -1, o, 257) == ANSI_E_INVAL, "mark opts 256/257");
    }
    for (i = 0; i < (size_t)ANSI_URI_MAX + 8; i++)
        big[i] = 'a';
    memcpy(big, "http://", 7);
    FK_CHECK(ansi_link_open(b, sizeof b, big, ANSI_URI_MAX - 1, NULL, 0, NULL) > 0, "uri max-1");
    FK_CHECK(ansi_link_open(b, sizeof b, big, ANSI_URI_MAX, NULL, 0, NULL) > 0, "uri max");
    FK_CHECK(ansi_link_open(b, sizeof b, big, ANSI_URI_MAX + 1, NULL, 0, NULL) == ANSI_E_INVAL, "uri max+1");
    FK_CHECK(ansi_link_open(b, sizeof b, big, 0, NULL, 0, NULL) == ANSI_E_INVAL, "uri empty");
    {
        char id[260];
        memset(id, 'i', sizeof id);
        FK_CHECK(ansi_link_open(b, sizeof b, "http://x", 8, id, ANSI_ID_MAX, NULL) > 0, "id max");
        FK_CHECK(ansi_link_open(b, sizeof b, "http://x", 8, id, ANSI_ID_MAX + 1, NULL) == ANSI_E_INVAL, "id max+1");
        FK_CHECK(ansi_link_open(b, sizeof b, "http://x", 8, "a;b", 3, NULL) == ANSI_E_INVAL && ansi_link_open(b, sizeof b, "http://x", 8, "a:b", 3, NULL) == ANSI_E_INVAL && ansi_link_open(b, sizeof b, "http://x", 8, "a=b", 3, NULL) == ANSI_E_INVAL && ansi_link_open(b, sizeof b, "http://x", 8, "a b", 3, NULL) == ANSI_E_INVAL, "id separators");
    }
    {
        static const char* const badu[] = { "http://a b", "http://a\x7f", "http://a\x1b\\x", "http://a\x07", "http://\xc3\xa9", "http://a\n", "http://a\x80", "http://a\x9c" };
        static const char* const badsch[] = { "javascript:alert(1)", "data:text/html,x", "vbscript:x", "x:y", ":x", "nocolon", "ht tp://x", "1http://x", "h@ttp://x", "view-source:http://x", "file2://x" };
        for (i = 0; i < sizeof badu / sizeof badu[0]; i++)
            FK_CHECK(ansi_link_open(b, sizeof b, badu[i], strlen(badu[i]), NULL, 0, NULL) == ANSI_E_INVAL, "hostile uri bytes %zu", i);
        for (i = 0; i < sizeof badsch / sizeof badsch[0]; i++) {
            ptrdiff_t k = ansi_link_open(b, sizeof b, badsch[i], strlen(badsch[i]), NULL, 0, NULL);
            FK_CHECK(k == ANSI_E_SCHEME || k == ANSI_E_INVAL, "hostile scheme %s accepted (%td)", badsch[i], k);
        }
        FK_CHECK(ansi_link_open(b, sizeof b, "HtTpS://x", 9, NULL, 0, sch) > 0, "scheme match is case-insensitive");
        FK_CHECK(ansi_link_open(b, sizeof b, "mailto:a@b", 10, NULL, 0, sch) == ANSI_E_SCHEME, "custom list replaces the default");
        FK_CHECK(ansi_link_open(b, sizeof b, "http://x", 8, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "ssh://x", 7, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "file:///x", 9, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "tel:+1", 6, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "ftps://x", 8, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "sftp://x", 8, NULL, 0, NULL) > 0 && ansi_link_open(b, sizeof b, "ftp://x", 7, NULL, 0, NULL) > 0, "default schemes");
        {
            char longs[80];
            memset(longs, 'a', sizeof longs);
            longs[40] = ':';
            FK_CHECK(ansi_link_open(b, sizeof b, longs, 60, NULL, 0, NULL) == ANSI_E_SCHEME, "scheme longer than 31 bytes");
        }
    }
    {
        static const char* const badt[] = { "a\x1b[31m", "a\x07", "a\x00z", "\x7f", "a\xc2\x9b", "a\xc2\x80", "a\xc2\x9f", "a\xff", "a\xc3", "a\xed\xa0\x80", "\x01", "a\nb", "a\rb", "a\tb" };
        size_t lens[] = { 6, 2, 3, 1, 3, 3, 3, 2, 2, 4, 1, 3, 3, 3 };
        for (i = 0; i < sizeof badt / sizeof badt[0]; i++) {
            FK_CHECK(ansi_notify9(b, sizeof b, badt[i], lens[i]) == ANSI_E_INVAL, "notify9 accepted hostile text %zu", i);
            FK_CHECK(ansi_notify777(b, sizeof b, badt[i], lens[i], "x", 1) == ANSI_E_INVAL, "notify777 title accepted hostile text %zu", i);
            FK_CHECK(ansi_notify777(b, sizeof b, "t", 1, badt[i], lens[i]) == ANSI_E_INVAL, "notify777 body accepted hostile text %zu", i);
        }
        FK_CHECK(ansi_notify9(b, sizeof b, "a\xc2\xa0", 3) > 0, "U+00A0 is text");
        FK_CHECK(ansi_notify9(b, sizeof b, "4;1;50", 6) == ANSI_E_INVAL && ansi_notify9(b, sizeof b, "4", 1) == ANSI_E_INVAL && ansi_notify9(b, sizeof b, "12;x", 4) == ANSI_E_INVAL && ansi_notify9(b, sizeof b, "0;", 2) == ANSI_E_INVAL && ansi_notify9(b, sizeof b, ";4", 2) > 0 && ansi_notify9(b, sizeof b, "4x", 2) > 0 && ansi_notify9(b, sizeof b, "a4;1", 4) > 0 && ansi_notify9(b, sizeof b, " 4;1", 4) > 0, "notify9 sub-command collisions");
        FK_CHECK(ansi_notify9(b, sizeof b, "", 0) == ANSI_E_INVAL, "notify9 empty");
        FK_CHECK(ansi_notify777(b, sizeof b, "", 0, "x", 1) == ANSI_E_INVAL && ansi_notify777(b, sizeof b, "a;b", 3, "x", 1) == ANSI_E_INVAL, "notify777 title rules");
        {
            char* t = (char*)malloc(ANSI_TEXT_MAX + 2);
            char* o = (char*)malloc(2 * ANSI_TEXT_MAX + 64);
            if (!t || !o)
                abort();
            memset(t, 'x', ANSI_TEXT_MAX + 2);
            FK_CHECK(ansi_notify9(o, 2 * ANSI_TEXT_MAX + 64, t, ANSI_TEXT_MAX) > 0 && ansi_notify9(o, 2 * ANSI_TEXT_MAX + 64, t, ANSI_TEXT_MAX + 1) == ANSI_E_INVAL, "notify9 text max/max+1");
            FK_CHECK(ansi_notify777(o, 2 * ANSI_TEXT_MAX + 64, t, ANSI_TEXT_MAX, t, ANSI_TEXT_MAX) > 0 && ansi_notify777(o, 2 * ANSI_TEXT_MAX + 64, t, ANSI_TEXT_MAX + 1, "", 0) == ANSI_E_INVAL && ansi_notify777(o, 2 * ANSI_TEXT_MAX + 64, "t", 1, t, ANSI_TEXT_MAX + 1) == ANSI_E_INVAL, "notify777 text max/max+1");
            free(t);
            free(o);
        }
    }
    FK_CHECK(ansi_cwd(b, sizeof b, "", 0, "", 0) == ANSI_E_INVAL && ansi_cwd(b, sizeof b, "", 0, "rel", 3) == ANSI_E_INVAL && ansi_cwd(b, sizeof b, "a/b", 3, "/x", 2) == ANSI_E_INVAL && ansi_cwd(b, sizeof b, "a b", 3, "/x", 2) == ANSI_E_INVAL && ansi_cwd(b, sizeof b, "a\x1b", 2, "/x", 2) == ANSI_E_INVAL, "cwd bad args");
    FK_CHECK(ansi_cwd(b, sizeof b, "", 0, "/a\x1b]0;x\x07", 9) > 0 && strchr(b, 0x07) == NULL, "cwd escapes control bytes");
    {
        char* host = (char*)malloc(300);
        char* path = (char*)malloc(ANSI_URI_MAX + 4);
        char* o = (char*)malloc(4 * ANSI_URI_MAX);
        if (!host || !path || !o)
            abort();
        memset(host, 'h', 300);
        memset(path, 'p', ANSI_URI_MAX + 4);
        path[0] = '/';
        FK_CHECK(ansi_cwd(o, 4 * ANSI_URI_MAX, host, 253, "/", 1) > 0 && ansi_cwd(o, 4 * ANSI_URI_MAX, host, 254, "/", 1) == ANSI_E_INVAL, "cwd host 253/254");
        FK_CHECK(ansi_cwd(o, 4 * ANSI_URI_MAX, "", 0, path, ANSI_URI_MAX) > 0 && ansi_cwd(o, 4 * ANSI_URI_MAX, "", 0, path, ANSI_URI_MAX + 1) == ANSI_E_INVAL, "cwd path max/max+1");
        free(host);
        free(path);
        free(o);
    }
    FK_CHECK(ansi_clip_write(b, sizeof b, "x", 1, (const uint8_t*)"a", 1) == ANSI_E_INVAL && ansi_clip_write(b, sizeof b, "8", 1, (const uint8_t*)"a", 1) == ANSI_E_INVAL && ansi_clip_write(b, sizeof b, "c;", 2, (const uint8_t*)"a", 1) == ANSI_E_INVAL && ansi_clip_write(b, sizeof b, "?", 1, (const uint8_t*)"a", 1) == ANSI_E_INVAL && ansi_clip_write(b, sizeof b, "ccccccccc", 9, (const uint8_t*)"a", 1) == ANSI_E_INVAL, "clip selection set");
    FK_CHECK(ansi_clip_write(b, sizeof b, "cpqs01234567", 8, (const uint8_t*)"a", 1) > 0, "clip 8 selections");
    clip = (uint8_t*)calloc(ANSI_CLIP_MAX + 1, 1);
    {
        char* o = (char*)malloc(4 * (size_t)ANSI_CLIP_MAX / 3 * 2 + 64);
        FK_CHECK(ansi_clip_write(o, 0, "c", 1, clip, ANSI_CLIP_MAX) > 0, "clip max");
        FK_CHECK(ansi_clip_write(o, 0, "c", 1, clip, ANSI_CLIP_MAX + 1) == ANSI_E_INVAL, "clip max+1");
        free(o);
    }
    free(clip);
    free(big);
    {
        uint8_t z[4] = { 1, 2, 3, 4 };
        FK_CHECK(ansi_sanitize(b, sizeof b, z, 4, 16) == ANSI_E_RANGE && ansi_sanitize(b, sizeof b, z, 4, 0x80) == ANSI_E_RANGE, "sanitize unknown flag");
        FK_CHECK(ansi_sanitize(b, sizeof b, z, ANSI_IN_MAX + 1, 0) == ANSI_E_BIG, "sanitize input max+1");
        FK_CHECK(ansi_sanitize(b, 0, z, 0, 0) == 0 && ansi_sanitize(NULL, 0, NULL, 0, 0) == 0, "sanitize empty and NULL");
    }
    {
        static const struct {
            const char* in;
            size_t n;
            unsigned fl;
            const char* want;
        } t[] = {
            { "a\x1b[31mb", 7, 0, "a[31mb" },
            { "a\x1b[31mb", 7, ANSI_SAN_STRIP_SEQ, "ab" },
            { "a\x1b]0;x\x07z", 8, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b]0;x\x1b\\z", 9, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b]0;xz", 7, ANSI_SAN_STRIP_SEQ, "a" },
            { "a\x1bP1$rz\x1b\\q", 11, ANSI_SAN_STRIP_SEQ, "aq" },
            { "a\x1b_Gx\x18z", 7, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b]0;x\x1b[1mz", 11, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b", 2, ANSI_SAN_STRIP_SEQ, "a" },
            { "a\x1b[", 3, ANSI_SAN_STRIP_SEQ, "a" },
            { "a\x1b[1\n" "b", 6, ANSI_SAN_STRIP_SEQ | ANSI_SAN_KEEP_NL, "a\nb" },
            { "a\x1b(Bz", 5, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b\x01z", 4, ANSI_SAN_STRIP_SEQ, "az" },
            { "a\x1b\x1b[1mz", 8, ANSI_SAN_STRIP_SEQ, "az" },
            { "\x1b\\x", 3, ANSI_SAN_STRIP_SEQ, "x" },
            { "a\x00z", 3, 0, "az" },
            { "a\x00z", 3, ANSI_SAN_VISIBLE, "a\xe2\x90\x80z" },
            { "a\x1bz", 3, ANSI_SAN_VISIBLE, "a\xe2\x90\x9bz" },
            { "a\x7fz", 3, ANSI_SAN_VISIBLE, "a\xe2\x90\xa1z" },
            { "a\xc2\x9bz", 4, 0, "az" },
            { "a\xc2\x9bz", 4, ANSI_SAN_VISIBLE, "a\xef\xbf\xbdz" },
            { "a\x9bz", 3, 0, "a\xef\xbf\xbdz" },
            { "a\r\nb", 4, ANSI_SAN_KEEP_NL, "a\nb" },
            { "a\tb\nc", 5, 0, "abc" },
            { "a\tb\nc", 5, ANSI_SAN_KEEP_TAB, "a\tbc" },
            { "\xe2\x82", 2, 0, "\xef\xbf\xbd" },
            { "\xed\xa0\x80", 3, 0, "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" },
            { "\xef\xbf\xbd", 3, 0, "\xef\xbf\xbd" },
            { "\xc2\xa0", 2, 0, "\xc2\xa0" },
            { "\xf0\x9f\x98\x80", 4, 0, "\xf0\x9f\x98\x80" },
        };
        char o[64];
        for (i = 0; i < sizeof t / sizeof t[0]; i++) {
            ptrdiff_t k = ansi_sanitize(o, sizeof o, (const uint8_t*)t[i].in, t[i].n, t[i].fl);
            FK_CHECK(k == (ptrdiff_t)strlen(t[i].want) && !memcmp(o, t[i].want, (size_t)k), "sanitize golden %zu: got %td bytes", i, k);
        }
    }
}

static const char* const ENVS[] = { NULL, "", "0", "false", "1", "true", "2", "3", "9", "00", " 0", "dumb", "xterm", "xterm-256color",
    "screen.256color", "truecolor", "24bit", "xtruecolorx", "TrueColor", "yes", "\x1b[31m", "\xff\xfe", "2\0x" };
#define NENV (sizeof ENVS / sizeof ENVS[0])

static int depth_model(const char* force, const char* nc, const char* ct, const char* term, int tty)
{
    static const struct {
        const char* v;
        int d;
    } F[] = { { "0", 0 }, { "false", 0 }, { "2", 8 }, { "3", 24 } };
    size_t i;
    if (force && force[0] != 0) {
        for (i = 0; i < sizeof F / sizeof F[0]; i++)
            if (!strcmp(force, F[i].v))
                return F[i].d;
        return 4;
    }
    if (nc && nc[0] != 0)
        return 0;
    if (!tty)
        return 0;
    if (term && !strcmp(term, "dumb"))
        return 0;
    if (ct && (strstr(ct, "truecolor") != NULL || strstr(ct, "24bit") != NULL))
        return 24;
    return term && strstr(term, "256color") != NULL ? 8 : 4;
}

static void depth_detect(void)
{
    size_t a, b, c, d;
    int tty;
    for (a = 0; a < NENV; a++)
        for (b = 0; b < NENV; b++)
            for (c = 0; c < NENV; c++)
                for (d = 0; d < NENV; d++)
                    for (tty = 0; tty < 2; tty++) {
                        int got = ansi_depth_detect(ENVS[a], ENVS[b], ENVS[c], ENVS[d], tty);
                        int want = depth_model(ENVS[a], ENVS[b], ENVS[c], ENVS[d], tty);
                        FK_CHECK(got == want, "depth(%zu, %zu, %zu, %zu, %d) = %d, want %d", a, b, c, d, tty, got, want);
                    }
    FK_CHECK(ansi_depth_detect(NULL, NULL, NULL, NULL, 1) == ANSI_DEPTH_16, "a terminal with nothing set has 16 colours");
    FK_CHECK(ansi_depth_detect(NULL, NULL, "truecolor", "xterm", 1) == ANSI_DEPTH_TRUE, "COLORTERM");
    FK_CHECK(ansi_depth_detect(NULL, NULL, NULL, "xterm-256color", 1) == ANSI_DEPTH_256, "TERM 256color");
    FK_CHECK(ansi_depth_detect(NULL, NULL, "truecolor", "dumb", 1) == ANSI_DEPTH_NONE, "TERM=dumb wins over COLORTERM");
    FK_CHECK(ansi_depth_detect("3", "1", NULL, "dumb", 0) == ANSI_DEPTH_TRUE, "FORCE_COLOR first");
    FK_CHECK(ansi_depth_detect(NULL, "1", "truecolor", "xterm", 1) == ANSI_DEPTH_NONE, "NO_COLOR");
    FK_CHECK(ansi_depth_detect(NULL, NULL, "truecolor", "xterm", 0) == ANSI_DEPTH_NONE, "not a terminal");
}

int main(void)
{
    fk_init("test_ansik_core");
    depth_detect();
    goldens();
    bounds();
    colors();
    sizes();
    sgr_model();
    roundtrip();
    sanitize();
    strip_model();
    printf("test_ansik_core: %d goldens, %d roundtrips, %d sanitize cases\n", ngold, nround, nsan);
    return fk_done("test_ansik_core");
}
