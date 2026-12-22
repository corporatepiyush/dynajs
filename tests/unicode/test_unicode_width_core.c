/*
 * test_unicode_width_core.c -- src/core/unicode-width (UAX #29 extended grapheme clusters, display width, slice/wrap) as a
 * standalone C library, against Unicode 18.0.0 data read from tests/corpus/ucd/18.0.0 (./dynajs tools/test-data.js fetch):
 *   GraphemeBreakTest.txt   every line: the exact boundaries of uw_next (also fed through uw_count and uw_width)
 *   emoji-test.txt          every fully-qualified, minimally-qualified and component sequence is one cluster of 2 columns,
 *                           every unqualified one is one cluster
 *   property table          all 0x110000 code points against an independent parse of UnicodeData, GraphemeBreakProperty,
 *                           DerivedCoreProperties (InCB), emoji-data and EastAsianWidth, plus the width policy
 *   decoder                 exhaustive 1-3 byte strings and a 4-byte window against a literal WHATWG state machine
 *   segmentation + width    random strings over an alphabet of every class against the naive pairwise model (src/fuzz/uw_model.h)
 *   slice, wrap, poll       invariants and fixtures; hostile random bytes
 * Oracles are the Unicode data files and UAX #29 / UAX #11 / UTS #51 text, not the library tables.
 */
#include "dyn-unicode-width.h"
#include "../../src/fuzz/uw_model.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-xalloc.h"

#include <stdio.h>

static long checks;
#define CK(c, ...)                \
    do {                          \
        checks++;                 \
        FK_CHECK(c, __VA_ARGS__); \
    } while (0)

static const char* ucd;

static char* slurp(const char* name, size_t* n)
{
    char path[512];
    FILE* f;
    char* p;
    long sz;
    snprintf(path, sizeof path, "%s/%s", ucd, name);
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "test_unicode_width_core: cannot open %s (./dynajs tools/test-data.js fetch)\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = xmalloc((size_t)sz + 1);
    if (fread(p, 1, (size_t)sz, f) != (size_t)sz)
        exit(2);
    p[sz] = 0;
    fclose(f);
    *n = (size_t)sz;
    return p;
}

#define NCP 0x110000
static uint8_t t_gcb[NCP], t_incb[NCP], t_eaw[NCP], t_emo[NCP];
static uint16_t t_gc[NCP];

static uint32_t file_prop(uint32_t cp)
{
    uint32_t w, g;
    uint16_t gc;
    uint32_t e = t_emo[cp];
    if (cp >= 0xD800 && cp <= 0xDFFF)
        w = 1;
    else if (cp == 0xAD)
        w = 1;
    else {
        gc = t_gc[cp];
        g = t_gcb[cp];
        if (gc == ('M' << 8 | 'n') || gc == ('M' << 8 | 'e') || gc == ('C' << 8 | 'f') || gc == ('C' << 8 | 'c') || gc == ('Z' << 8 | 'l') || gc == ('Z' << 8 | 'p') || g == UW_G_CONTROL || g == UW_G_V || g == UW_G_T)
            w = 0;
        else if (t_eaw[cp] == 'W' || t_eaw[cp] == 'F')
            w = 2;
        else if (t_eaw[cp] == 'A')
            w = 3;
        else
            w = 1;
    }
    return t_gcb[cp] | (uint32_t)t_incb[cp] << 4 | (e & 16 ? 1u << 6 : 0) | w << 7 | (e & 1 ? 1u << 9 : 0) | (e & 2 ? 1u << 10 : 0) | (e & 4 ? 1u << 11 : 0) | (e & 8 ? 1u << 12 : 0);
}

static int hexv(const char** pp, uint32_t* out)
{
    const char* p = *pp;
    uint32_t v = 0;
    int k = 0;
    while ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'F')) {
        v = v << 4 | (uint32_t)(*p <= '9' ? *p - '0' : *p - 'A' + 10);
        p++;
        k++;
    }
    *pp = p;
    *out = v;
    return k;
}

static void each_range(const char* name, void (*fn)(uint32_t, uint32_t, const char*))
{
    size_t n;
    char* txt = slurp(name, &n);
    char* line = txt;
    while (*line) {
        char* nl = strchr(line, '\n');
        const char *p = line, *f;
        uint32_t a, b;
        char field[64];
        size_t k = 0;
        if (nl)
            *nl = 0;
        if (hexv(&p, &a) >= 4) {
            b = a;
            if (p[0] == '.' && p[1] == '.') {
                p += 2;
                hexv(&p, &b);
            }
            while (*p == ' ')
                p++;
            if (*p == ';') {
                p++;
                while (*p == ' ')
                    p++;
                f = p;
                while (*f && *f != '#' && k < sizeof field - 1)
                    field[k++] = *f++;
                while (k && field[k - 1] == ' ')
                    k--;
                field[k] = 0;
                fn(a, b, field);
            }
        }
        if (!nl)
            break;
        line = nl + 1;
    }
    free(txt);
}

static void on_gcb(uint32_t a, uint32_t b, const char* v)
{
    static const char* names[] = { "Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend", "SpacingMark", "L", "V", "T", "LV", "LVT" };
    unsigned i;
    for (i = 0; i < 14; i++)
        if (!strcmp(names[i], v)) {
            while (a <= b)
                t_gcb[a++] = (uint8_t)i;
            return;
        }
    fprintf(stderr, "unknown GCB %s\n", v);
    exit(2);
}

static void on_incb(uint32_t a, uint32_t b, const char* v)
{
    uint8_t x;
    if (strncmp(v, "InCB;", 5))
        return;
    v += 5;
    while (*v == ' ')
        v++;
    x = !strcmp(v, "Linker") ? UW_INCB_LINKER : !strcmp(v, "Consonant") ? UW_INCB_CONSONANT : !strcmp(v, "Extend") ? UW_INCB_EXTEND : 0;
    if (!x) {
        fprintf(stderr, "unknown InCB %s\n", v);
        exit(2);
    }
    while (a <= b)
        t_incb[a++] = x;
}

static void on_emo(uint32_t a, uint32_t b, const char* v)
{
    uint8_t x = !strcmp(v, "Emoji") ? 1 : !strcmp(v, "Emoji_Presentation") ? 2 : !strcmp(v, "Emoji_Modifier_Base") ? 4 : !strcmp(v, "Emoji_Modifier") ? 8 : !strcmp(v, "Extended_Pictographic") ? 16 : 0;
    while (a <= b)
        t_emo[a++] |= x;
}

static void on_eaw(uint32_t a, uint32_t b, const char* v)
{
    uint8_t x;
    if (!strcmp(v, "W"))
        x = 'W';
    else if (!strcmp(v, "F"))
        x = 'F';
    else if (!strcmp(v, "A"))
        x = 'A';
    else if (!strcmp(v, "N"))
        x = 'N';
    else if (!strcmp(v, "Na"))
        x = 'a';
    else if (!strcmp(v, "H"))
        x = 'H';
    else {
        fprintf(stderr, "unknown EAW %s\n", v);
        exit(2);
    }
    while (a <= b)
        t_eaw[a++] = x;
}

static void load_ucd(void)
{
    size_t n, i;
    char *txt, *line;
    uint32_t first = 0, c;
    uint16_t firstgc = 0;
    for (i = 0; i < NCP; i++) {
        t_eaw[i] = 'N';
        t_gc[i] = 'C' << 8 | 'n';
    }
    for (c = 0x3400; c <= 0x4DBF; c++)
        t_eaw[c] = 'W';
    for (c = 0x4E00; c <= 0x9FFF; c++)
        t_eaw[c] = 'W';
    for (c = 0xF900; c <= 0xFAFF; c++)
        t_eaw[c] = 'W';
    for (c = 0x20000; c <= 0x2FFFD; c++)
        t_eaw[c] = 'W';
    for (c = 0x30000; c <= 0x3FFFD; c++)
        t_eaw[c] = 'W';
    txt = slurp("UnicodeData.txt", &n);
    for (line = txt; *line;) {
        char* nl = strchr(line, '\n');
        char* f1;
        const char* p = line;
        uint32_t cp;
        uint16_t gc;
        if (nl)
            *nl = 0;
        hexv(&p, &cp);
        f1 = strchr(line, ';');
        if (f1) {
            char* f2 = strchr(f1 + 1, ';');
            gc = (uint16_t)((uint8_t)f2[1] << 8 | (uint8_t)f2[2]);
            if (strstr(f1, ", First>")) {
                first = cp;
                firstgc = gc;
            } else if (strstr(f1, ", Last>")) {
                for (c = first; c <= cp; c++)
                    t_gc[c] = firstgc;
            } else
                t_gc[cp] = gc;
        }
        if (!nl)
            break;
        line = nl + 1;
    }
    free(txt);
    each_range("GraphemeBreakProperty.txt", on_gcb);
    each_range("DerivedCoreProperties.txt", on_incb);
    each_range("emoji-data.txt", on_emo);
    each_range("EastAsianWidth.txt", on_eaw);
}

static size_t enc(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | c >> 6);
        o[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | c >> 12);
        o[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | c >> 18);
    o[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

static size_t enc_all(const uint32_t* c, size_t m, uint8_t* o)
{
    size_t i, n = 0;
    for (i = 0; i < m; i++)
        n += enc(c[i], o + n);
    return n;
}

static uw_opts OPT;

static void check_units(const uint32_t* cp, size_t m)
{
    uint16_t u[UM_UNITS];
    size_t i, k = 0;
    const char* why;
    uw_opts o = uw_opts_default();
    for (i = 0; i < m && k + 2 <= UM_UNITS; i++) {
        if (cp[i] >= 0x10000) {
            u[k++] = (uint16_t)(0xD800 + ((cp[i] - 0x10000) >> 10));
            u[k++] = (uint16_t)(0xDC00 + (cp[i] & 0x3FF));
        } else
            u[k++] = (uint16_t)cp[i];
    }
    why = um_diff_utf16(u, k, &OPT);
    CK(!why, "%s (first cp U+%04X, %zu units)", why ? why : "", (unsigned)cp[0], k);
    o.ambiguous = 2;
    o.tab = 4;
    o.multiline = 1;
    why = um_diff_utf16(u, k, &o);
    CK(!why, "options: %s (first cp U+%04X, %zu units)", why ? why : "", (unsigned)cp[0], k);
}

static size_t ref_clusters(const uint8_t* s, size_t n, size_t* ends, uint32_t* widths)
{
    size_t pos = 0, k = 0;
    while (pos < n) {
        uint32_t w;
        size_t e = uw_next(&OPT, s, n, pos, &w);
        ends[k] = e;
        widths[k++] = w;
        pos = e;
    }
    return k;
}

static uint64_t sum_widths(const uw_opts* o, const uint8_t* s, size_t n)
{
    uint64_t col = 0;
    size_t pos = 0;
    while (pos < n) {
        uint32_t w;
        size_t e = uw_next(o, s, n, pos, &w);
        if (w == UW_W_TAB)
            col += o->tab ? o->tab - col % o->tab : 0;
        else if (w != UW_W_NL)
            col += w;
        pos = e;
    }
    return col;
}

static void t_grapheme_file(void)
{
    size_t n, lines = 0, bad = 0;
    char* txt = slurp("GraphemeBreakTest.txt", &n);
    char* line = txt;
    static uint32_t cp[256];
    static uint8_t buf[2048];
    static size_t ends[256];
    static uint32_t ws[256];
    while (*line) {
        char* nl = strchr(line, '\n');
        const char* p = line;
        size_t m = 0, i, nb, k;
        uint8_t brk[260];
        if (nl)
            *nl = 0;
        if (!strncmp(p, "\xC3\xB7", 2)) {
            brk[0] = 1;
            p += 2;
            for (;;) {
                uint32_t v;
                while (*p == ' ')
                    p++;
                if (!hexv(&p, &v))
                    break;
                cp[m++] = v;
                while (*p == ' ')
                    p++;
                if (!strncmp(p, "\xC3\xB7", 2)) {
                    brk[m] = 1;
                    p += 2;
                } else if (!strncmp(p, "\xC3\x97", 2)) {
                    brk[m] = 0;
                    p += 2;
                } else
                    break;
            }
            lines++;
            nb = enc_all(cp, m, buf);
            check_units(cp, m);
            k = ref_clusters(buf, nb, ends, ws);
            {
                size_t cs = 0, want = 0, off = 0, boff[260];
                uint64_t cnt, wid;
                for (i = 0; i < m; i++) {
                    boff[i] = off;
                    off += cp[i] < 0x80 ? 1 : cp[i] < 0x800 ? 2 : cp[i] < 0x10000 ? 3 : 4;
                }
                boff[m] = off;
                for (i = 1; i <= m; i++)
                    if (brk[i] || i == m)
                        want++;
                for (i = 1; i <= m; i++)
                    if (brk[i] || i == m) {
                        if (cs >= k || ends[cs] != boff[i]) {
                            bad++;
                            CK(0, "GraphemeBreakTest line %zu: boundary mismatch at code point %zu", lines, i);
                            break;
                        }
                        cs++;
                    }
                CK(k == want, "GraphemeBreakTest line %zu: %zu clusters, want %zu", lines, k, want);
                CK(uw_count(&OPT, buf, nb, &cnt) == 0 && cnt == want, "GraphemeBreakTest line %zu: uw_count", lines);
                CK(uw_width(&OPT, buf, nb, &wid) == 0 && wid == sum_widths(&OPT, buf, nb), "GraphemeBreakTest line %zu: uw_width != sum of cluster widths", lines);
            }
        }
        if (!nl)
            break;
        line = nl + 1;
    }
    CK(lines >= 800, "GraphemeBreakTest: only %zu test lines parsed", lines);
    printf("  GraphemeBreakTest.txt: %zu lines, %zu with a wrong boundary\n", lines, bad);
    free(txt);
}

static void t_emoji_file(void)
{
    size_t n, seqs[4] = { 0, 0, 0, 0 };
    char* txt = slurp("emoji-test.txt", &n);
    char* line = txt;
    while (*line) {
        char* nl = strchr(line, '\n');
        const char* p = line;
        if (nl)
            *nl = 0;
        if (*p && *p != '#') {
            uint32_t cp[64], v;
            size_t m = 0, nb, k, ends[64];
            uint32_t ws[64];
            uint8_t buf[512];
            int kind;
            const char* st;
            for (;;) {
                while (*p == ' ')
                    p++;
                if (!hexv(&p, &v))
                    break;
                cp[m++] = v;
            }
            st = strchr(p, ';');
            if (st) {
                st++;
                while (*st == ' ')
                    st++;
                kind = !strncmp(st, "fully-qualified", 15) ? 0 : !strncmp(st, "minimally-qualified", 19) ? 1 : !strncmp(st, "unqualified", 11) ? 2 : !strncmp(st, "component", 9) ? 3 : -1;
                CK(kind >= 0, "emoji-test: unknown status in %s", line);
                if (kind >= 0) {
                    uint64_t wid;
                    nb = enc_all(cp, m, buf);
                    k = ref_clusters(buf, nb, ends, ws);
                    seqs[kind]++;
                    CK(k == 1 && ends[0] == nb, "emoji-test %s: %zu clusters (kind %d)", line, k, kind);
                    if (kind != 2 && k == 1)
                        CK(ws[0] == 2, "emoji-test %s: width %u, want 2 (kind %d)", line, ws[0], kind);
                    CK(uw_width(&OPT, buf, nb, &wid) == 0 && (kind == 2 ? (wid == 1 || wid == 2) : wid == 2), "emoji-test %s: uw_width %llu", line, (unsigned long long)wid);
                }
            }
        }
        if (!nl)
            break;
        line = nl + 1;
    }
    CK(seqs[0] > 3000 && seqs[1] > 500 && seqs[2] > 100 && seqs[3] >= 9, "emoji-test counts %zu %zu %zu %zu", seqs[0], seqs[1], seqs[2], seqs[3]);
    printf("  emoji-test.txt: %zu fully-qualified, %zu minimally-qualified, %zu unqualified, %zu component\n", seqs[0], seqs[1], seqs[2], seqs[3]);
    free(txt);
}

static void t_props(void)
{
    uint32_t c, bad = 0;
    for (c = 0; c < NCP; c++) {
        uint32_t want = file_prop(c), got = uw_prop(c);
        if (c >= 0xD800 && c <= 0xDFFF)
            continue;
        if (want != got) {
            bad++;
            CK(0, "U+%04X: prop 0x%04X, data says 0x%04X", c, got, want);
        }
    }
    CK(uw_prop(0xD800) == uw_prop(0xFFFD) && uw_prop(0x110000) == uw_prop(0xFFFD) && uw_prop(0xFFFFFFFFu) == uw_prop(0xFFFD), "out-of-range and surrogate props read as U+FFFD");
    printf("  property table: %u code points differ from the data files\n", bad);
}

static void t_widths(void)
{
    struct {
        uint32_t cp, w, amb;
    } fx[] = {
        { 'a', 1, 1 }, { ' ', 1, 1 }, { 0x7F, 0, 0 }, { 0, 0, 0 }, { 0x1F, 0, 0 }, { 0x80, 0, 0 }, { 0x9F, 0, 0 },
        { 0xA0, 1, 1 }, { 0xAD, 1, 1 }, { 0xA1, 1, 2 }, { 0xB1, 1, 2 }, { 0x300, 0, 0 }, { 0x301, 0, 0 }, { 0x200B, 0, 0 }, { 0x200D, 0, 0 },
        { 0x2028, 0, 0 }, { 0x2029, 0, 0 }, { 0xFEFF, 0, 0 }, { 0xFE0F, 0, 0 }, { 0xE9, 1, 2 }, { 0x4E2D, 2, 2 }, { 0x3042, 2, 2 }, { 0xFF21, 2, 2 },
        { 0xFF61, 1, 1 }, { 0xAC00, 2, 2 }, { 0x1100, 2, 2 }, { 0x115F, 2, 2 }, { 0x1160, 0, 0 }, { 0x11A8, 0, 0 }, { 0x1F600, 2, 2 }, { 0x1F3FB, 2, 2 },
        { 0x231A, 2, 2 }, { 0x2764, 1, 1 }, { 0x1F1E6, 1, 1 }, { 0x20000, 2, 2 }, { 0x3FFFD, 2, 2 }, { 0x30000, 2, 2 }, { 0xE000, 1, 2 },
        { 0xFFFD, 1, 2 }, { 0xD800, 1, 2 }, { 0x110000, 1, 2 }, { 0x302A, 0, 0 }, { 0x2E80, 2, 2 }, { 0x0600, 0, 0 }, { 0xE0001, 0, 0 }, { 0xE0100, 0, 0 },
    };
    size_t i;
    for (i = 0; i < sizeof fx / sizeof fx[0]; i++) {
        uint32_t w1 = uw_cp_width(fx[i].cp, 1), w2 = uw_cp_width(fx[i].cp, 2);
        CK(w1 == fx[i].w, "U+%04X width %u want %u", fx[i].cp, w1, fx[i].w);
        CK(w2 == fx[i].amb, "U+%04X ambiguous-2 width %u want %u", fx[i].cp, w2, fx[i].amb);
    }
}

static void t_decoder(void)
{
    uint8_t b[4];
    uint32_t cp[8];
    size_t off[9], len, i, k, bad = 0;
    uint32_t a, c, d, e, got;
    for (a = 0; a < 256; a++) {
        b[0] = (uint8_t)a;
        um_decode_all(b, 1, cp, off);
        CK(uw_decode(b, 1, &len) == cp[0] && len == 1, "decode 1 byte %02X", a);
    }
    for (a = 0; a < 256; a++)
        for (c = 0; c < 256; c++) {
            b[0] = (uint8_t)a;
            b[1] = (uint8_t)c;
            um_decode_all(b, 2, cp, off);
            got = uw_decode(b, 2, &len);
            if (got != cp[0] || len != off[1] - off[0]) {
                bad++;
                CK(0, "decode %02X %02X: U+%X len %zu, model U+%X len %zu", a, c, got, len, cp[0], off[1] - off[0]);
            }
        }
    for (a = 0xC0; a < 0xF8; a++)
        for (c = 0; c < 256; c++)
            for (d = 0; d < 256; d++) {
                b[0] = (uint8_t)a;
                b[1] = (uint8_t)c;
                b[2] = (uint8_t)d;
                um_decode_all(b, 3, cp, off);
                got = uw_decode(b, 3, &len);
                if (got != cp[0] || len != off[1] - off[0]) {
                    bad++;
                    CK(0, "decode %02X %02X %02X: U+%X len %zu, model U+%X len %zu", a, c, d, got, len, cp[0], off[1] - off[0]);
                }
            }
    for (a = 0xEF; a < 0xF8; a++)
        for (c = 0x70; c < 0xC0; c++)
            for (d = 0x70; d < 0xC0; d++)
                for (e = 0x70; e < 0xC0; e++) {
                    b[0] = (uint8_t)a;
                    b[1] = (uint8_t)c;
                    b[2] = (uint8_t)d;
                    b[3] = (uint8_t)e;
                    um_decode_all(b, 4, cp, off);
                    got = uw_decode(b, 4, &len);
                    if (got != cp[0] || len != off[1] - off[0]) {
                        bad++;
                        CK(0, "decode %02X %02X %02X %02X: U+%X len %zu, model U+%X len %zu", a, c, d, e, got, len, cp[0], off[1] - off[0]);
                    }
                }
    for (i = 0; i < NCP; i++) {
        uint8_t o[4];
        if (i >= 0xD800 && i <= 0xDFFF)
            continue;
        k = enc((uint32_t)i, o);
        CK(uw_decode(o, k, &len) == i && len == k, "round trip U+%zX", i);
        if (k > 1) {
            CK(uw_decode(o, k - 1, &len) == 0xFFFD && len == k - 1, "truncated U+%zX", i);
        }
    }
    printf("  decoder: exhaustive 1-3 byte strings, EF-F7 x 4 byte window, every code point round trip: %zu mismatches\n", bad);
}

static char dumpbuf[1024];
static const char* dump(const uint32_t* c, size_t m)
{
    size_t i, k = 0;
    for (i = 0; i < m && k + 10 < sizeof dumpbuf; i++) {
        int w = snprintf(dumpbuf + k, sizeof dumpbuf - k, "%X ", c[i]);
        if (w < 0 || (size_t)w >= sizeof dumpbuf - k)
            break;
        k += (size_t)w;
    }
    dumpbuf[k] = 0;
    return dumpbuf;
}

static void ref_check_string(const uint32_t* cps, size_t m, uint32_t amb)
{
    static uint8_t buf[4096], brk[1024];
    static size_t off[1025];
    static uint32_t dc[1025];
    size_t nb = enc_all(cps, m, buf), i, mm, pos = 0, cl = 0;
    uw_opts o = uw_opts_default();
    uint64_t sum = 0, wid, cnt;
    o.ambiguous = amb;
    mm = um_decode_all(buf, nb, dc, off);
    CK(mm == m, "model decode count %zu != %zu", mm, m);
    um_segment(cps, m, brk);
    for (i = 0; i < m;) {
        size_t j = i + 1, e;
        uint32_t w, mw;
        while (j < m && !brk[j])
            j++;
        e = uw_next(&o, buf, nb, pos, &w);
        mw = um_cluster_width(cps, i, j, amb);
        CK(e == off[j], "cluster at cp %zu ends at byte %zu, model %zu", i, e, off[j]);
        CK(w == mw, "cluster at cp %zu width %u, model %u in [%s]", i, w, mw, dump(cps, m));
        if (e != off[j])
            return;
        sum += mw == UW_W_TAB ? 8 - sum % 8 : mw == UW_W_NL ? 0 : mw;
        pos = e;
        i = j;
        cl++;
    }
    CK(uw_width(&o, buf, nb, &wid) == 0 && wid == sum, "uw_width %llu, model %llu", (unsigned long long)wid, (unsigned long long)sum);
    CK(uw_count(&o, buf, nb, &cnt) == 0 && cnt == cl, "uw_count %llu, model %zu", (unsigned long long)cnt, cl);
}

static const uint32_t ALPHA[] = {
    'a', 'b', ' ', '\t', '\n', '\r', 0x7F, 0x01, 0xE9, 0x301, 0x300, 0x308, 0x200D, 0x200C, 0x200B, 0xFE0F, 0xFE0E, 0x20E3, '#', '1', '*',
    0x1F1E6, 0x1F1E7, 0x1F1E8, 0x1F1E9, 0x1F600, 0x1F468, 0x1F469, 0x1F3FB, 0x1F3FF, 0x2764, 0x1F525, 0x261D, 0x2640, 0x2642, 0x231A, 0x00A9,
    0x1100, 0x1160, 0x11A8, 0xAC00, 0xAC01, 0xD7B0, 0xD7CB, 0x4E2D, 0x3042, 0xFF21, 0x0600, 0x110BD, 0x0D4E, 0x0915, 0x094D, 0x0937, 0x093C, 0x0A15, 0x0A4D,
    0x09BE, 0x0903, 0x1B05, 0x1B44, 0x1B13, 0x0E33, 0xE0067, 0xE007F, 0x1F3F4, 0xA1, 0xE000, 0xFFFD, 0x3000, 0xA0, 0xAD, 0x2028, 0x302A, 0x1F9D1, 0x2695,
};

static uint32_t rnd_cp(fk_rng_t* r)
{
    uint32_t k = fk_below(r, 100);
    if (k < 70)
        return ALPHA[fk_below(r, sizeof ALPHA / sizeof ALPHA[0])];
    if (k < 85)
        return fk_below(r, 0x800);
    if (k < 95)
        return 0x20000 + fk_below(r, 0x10000);
    {
        uint32_t c = fk_below(r, 0x110000);
        return c >= 0xD800 && c <= 0xDFFF ? 0xFFFD : c;
    }
}

static void t_random_model(void)
{
    fk_rng_t r = fk_stream("random_model");
    unsigned long it, n = fk_iters(60000);
    uint32_t cps[64];
    for (it = 0; it < n; it++) {
        size_t m = 1 + fk_below(&r, 14), i;
        for (i = 0; i < m; i++)
            cps[i] = rnd_cp(&r);
        ref_check_string(cps, m, 1 + fk_below(&r, 2));
        if (fk_fails > 10)
            return;
    }
}

static int poll_abort(void* ud)
{
    (void)ud;
    return 1;
}

static void t_units(void)
{
    fk_rng_t r = fk_stream("units");
    unsigned long it, n = fk_iters(60000);
    uint32_t cps[64], c;
    uint8_t l[UM_UNITS];
    const char* why = NULL;
    uint64_t cols;
    uw_opts o = uw_opts_default();
    uint16_t* big;
    size_t i, m, bn = UW_POLL_BYTES * 2;
    for (c = 0; c < 0x110000 && fk_fails <= 10; c++) {
        uint32_t seq[8];
        seq[0] = 'a';
        seq[1] = c;
        seq[2] = c;
        seq[3] = 0x0915;
        seq[4] = 0x094D;
        seq[5] = c;
        seq[6] = 0x200D;
        seq[7] = c;
        check_units(seq, 8);
        check_units(seq + 1, 1);
    }
    for (it = 0; it < n && fk_fails <= 10; it++) {
        m = 1 + fk_below(&r, 14);
        for (i = 0; i < m; i++)
            cps[i] = fk_below(&r, 8) ? rnd_cp(&r) : 0xD800 + fk_below(&r, 0x800);
        check_units(cps, m);
    }
    for (i = 0; i < 65536 && !why; i++) {
        l[0] = (uint8_t)(i >> 8);
        l[1] = (uint8_t)i;
        why = um_diff_latin1(l, 2, 1 + (uint32_t)(i & 1));
    }
    CK(!why, "latin1 pairs: %s at %zu", why ? why : "", i);
    for (it = 0; it < n && !why; it++) {
        m = fk_below(&r, 40);
        for (i = 0; i < m; i++)
            l[i] = (uint8_t)(fk_below(&r, 3) ? "a \t\n\r\x1b\x85\xa0\xad\xa9\xe9\x80\x00\x7f"[fk_below(&r, 15)] : fk_below(&r, 256));
        why = um_diff_latin1(l, m, 1 + fk_below(&r, 2));
    }
    CK(!why, "latin1 random: %s", why ? why : "");
    big = xmalloc(bn * sizeof *big);
    for (i = 0; i < bn; i++)
        big[i] = (uint16_t)('a' + i % 3);
    o.poll = poll_abort;
    CK(uw_width16(&o, big, bn, &cols) == -1, "poll aborts uw_width16");
    o.poll = NULL;
    CK(uw_width16(&o, big, bn, &cols) == 0 && cols == bn, "uw_width16 of a long ASCII run");
    free(big);
}

static void t_hostile_bytes(void)
{
    fk_rng_t r = fk_stream("hostile_bytes");
    unsigned long it, n = fk_iters(40000);
    static uint8_t buf[1024];
    static uint32_t dc[1025];
    static size_t off[1025];
    static uint8_t brk[1025];
    for (it = 0; it < n; it++) {
        size_t nb = fk_below(&r, 40), m, i, pos = 0, ci = 0;
        uint64_t wid, sum = 0;
        uw_opts o = uw_opts_default();
        o.ambiguous = 1 + fk_below(&r, 2);
        for (i = 0; i < nb; i++)
            buf[i] = fk_chance(&r, 50) ? (uint8_t)(0x80 + fk_below(&r, 0x80)) : fk_chance(&r, 50) ? (uint8_t)ALPHA[fk_below(&r, 6)] : (uint8_t)fk_next(&r);
        if (fk_chance(&r, 30)) {
            size_t k = 0;
            for (i = 0; i < nb / 3 + 1; i++)
                k += enc(rnd_cp(&r), buf + k);
            nb = k;
            fk_mutate(&r, buf, nb, fk_below(&r, 4));
        }
        m = um_decode_all(buf, nb, dc, off);
        um_segment(dc, m, brk);
        while (pos < nb) {
            uint32_t w, mw;
            size_t e = uw_next(&o, buf, nb, pos, &w), j = ci + 1;
            while (j < m && !brk[j])
                j++;
            mw = um_cluster_width(dc, ci, j, o.ambiguous);
            CK(e > pos && e <= nb, "uw_next did not advance");
            CK(e == off[j] && w == mw, "hostile: cluster %zu ends %zu (model %zu) width %u (model %u)", ci, e, off[j], w, mw);
            if (e != off[j])
                break;
            sum += mw == UW_W_TAB ? 8 - sum % 8 : mw == UW_W_NL ? 0 : mw;
            pos = e;
            ci = j;
        }
        CK(uw_width(&o, buf, nb, &wid) == 0 && wid == sum, "hostile uw_width %llu model %llu", (unsigned long long)wid, (unsigned long long)sum);
        if (fk_fails > 10)
            return;
    }
}

static void t_ascii_fast_path(void)
{
    fk_rng_t r = fk_stream("ascii_fast");
    unsigned long it, n = fk_iters(30000);
    static uint8_t buf[600];
    for (it = 0; it < n; it++) {
        size_t nb = fk_below(&r, 400), i, pos = 0;
        uint64_t a, b, cnt = 0, cnt2, col = 0, best = 0;
        uw_opts o = uw_opts_default();
        for (i = 0; i < nb; i++) {
            uint32_t k = fk_below(&r, 100);
            buf[i] = k < 80 ? (uint8_t)(0x20 + fk_below(&r, 0x5F)) : k < 85 ? (uint8_t)fk_below(&r, 0x20) : k < 87 ? 0x7F : (uint8_t)(0x80 + fk_below(&r, 0x80));
        }
        o.multiline = (int)fk_below(&r, 2);
        while (pos < nb) {
            uint32_t w;
            size_t e = uw_next(&o, buf, nb, pos, &w);
            if (w == UW_W_TAB)
                col += 8 - col % 8;
            else if (w == UW_W_NL) {
                if (o.multiline) {
                    if (col > best)
                        best = col;
                    col = 0;
                }
            } else
                col += w;
            cnt++;
            pos = e;
        }
        a = o.multiline && best > col ? best : col;
        CK(uw_width(&o, buf, nb, &b) == 0 && a == b, "ascii fast path: width %llu vs per-cluster %llu", (unsigned long long)b, (unsigned long long)a);
        CK(uw_count(&o, buf, nb, &cnt2) == 0 && cnt == cnt2, "ascii fast path: count %llu vs per-cluster %llu", (unsigned long long)cnt2, (unsigned long long)cnt);
        if (fk_fails > 10)
            return;
    }
}

static void t_options(void)
{
    uw_opts o = uw_opts_default();
    uint64_t w;
    CK(o.ambiguous == 1 && o.tab == 8 && !o.multiline && !o.poll, "defaults");
    CK(uw_width(&o, (const uint8_t*)"", 0, &w) == 0 && w == 0, "empty");
    CK(uw_width(&o, (const uint8_t*)"a\tb", 3, &w) == 0 && w == 9, "tab to 8: %llu", (unsigned long long)w);
    CK(uw_width(&o, (const uint8_t*)"abcdefg\tb", 9, &w) == 0 && w == 9, "tab at col 7 -> 8: %llu", (unsigned long long)w);
    CK(uw_width(&o, (const uint8_t*)"abcdefgh\tb", 10, &w) == 0 && w == 17, "tab at col 8 -> 16: %llu", (unsigned long long)w);
    o.tab = 4;
    CK(uw_width(&o, (const uint8_t*)"a\tb", 3, &w) == 0 && w == 5, "tab 4");
    o.tab = 0;
    CK(uw_width(&o, (const uint8_t*)"a\tb", 3, &w) == 0 && w == 2, "tab 0");
    o = uw_opts_default();
    CK(uw_width(&o, (const uint8_t*)"ab\ncde", 6, &w) == 0 && w == 5, "single line sums: %llu", (unsigned long long)w);
    o.multiline = 1;
    CK(uw_width(&o, (const uint8_t*)"ab\ncde\nf", 8, &w) == 0 && w == 3, "multiline widest: %llu", (unsigned long long)w);
    CK(uw_width(&o, (const uint8_t*)"ab\r\ncde\r\n", 9, &w) == 0 && w == 3, "multiline CRLF: %llu", (unsigned long long)w);
    CK(uw_width(&o, (const uint8_t*)"a\n\tb", 4, &w) == 0 && w == 9, "tab after newline restarts column: %llu", (unsigned long long)w);
    o = uw_opts_default();
    CK(uw_width(&o, (const uint8_t*)"\xC2\xA1", 2, &w) == 0 && w == 1, "ambiguous 1");
    o.ambiguous = 2;
    CK(uw_width(&o, (const uint8_t*)"\xC2\xA1", 2, &w) == 0 && w == 2, "ambiguous 2");
    CK(uw_width(&o, (const uint8_t*)"\xEF\xBF\xBD", 3, &w) == 0 && w == 2, "FFFD is ambiguous");
    CK(uw_width(&o, (const uint8_t*)"\xFF", 1, &w) == 0 && w == 2, "invalid byte reads as FFFD");
    o = uw_opts_default();
    {
        struct {
            const char* s;
            size_t n;
            uint64_t w, c;
        } fx[] = {
            { "e\xCC\x81", 3, 1, 1 },
            { "\xE4\xB8\xAD\xE6\x96\x87", 6, 4, 2 },
            { "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", 18, 2, 1 },
            { "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5", 8, 2, 1 },
            { "\xF0\x9F\x87\xAF", 4, 1, 1 },
            { "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5\xF0\x9F\x87\xAF", 12, 3, 2 },
            { "\xE2\x9D\xA4", 3, 1, 1 },
            { "\xE2\x9D\xA4\xEF\xB8\x8F", 6, 2, 1 },
            { "\xE2\x9D\xA4\xEF\xB8\x8E", 6, 1, 1 },
            { "\xE2\x8C\x9A\xEF\xB8\x8E", 6, 1, 1 },
            { "\xE2\x8C\x9A\xEF\xB8\x8F", 6, 2, 1 },
            { "1\xEF\xB8\x8F\xE2\x83\xA3", 7, 2, 1 },
            { "1\xE2\x83\xA3", 4, 1, 1 },
            { "\xE2\x98\x9D\xF0\x9F\x8F\xBD", 7, 2, 1 },
            { "a\xF0\x9F\x8F\xBD", 5, 1, 1 },
            { "\xE1\x84\x80\xE1\x85\xA1\xE1\x86\xA8", 9, 2, 1 },
            { "\xEA\xB0\x80", 3, 2, 1 },
            { "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7", 9, 1, 1 },
            { "a\xE0\xA5\x8D\xE0\xA4\xB7", 7, 1, 1 },
            { "\xCC\x81", 2, 0, 1 },
            { "\xE2\x80\x8B", 3, 0, 1 },
            { "\xC2\xAD", 2, 1, 1 },
            { "\r\n", 2, 0, 1 },
            { "\x01\x02", 2, 0, 2 },
            { "\xD8\x80"
              "1",
                3, 1, 1 },
            { "\xDB\x9D"
              "1",
                3, 1, 1 },
            { "\xF0\x9F\x8F\xB4\xF3\xA0\x81\xA7\xF3\xA0\x81\xA2\xF3\xA0\x81\xA5\xF3\xA0\x81\xAE\xF3\xA0\x81\xA7\xF3\xA0\x81\xBF", 28, 2, 1 },
        };
        size_t i;
        uint64_t c;
        for (i = 0; i < sizeof fx / sizeof fx[0]; i++) {
            CK(uw_width(&o, (const uint8_t*)fx[i].s, fx[i].n, &w) == 0 && w == fx[i].w, "fixture %zu width %llu want %llu", i, (unsigned long long)w, (unsigned long long)fx[i].w);
            CK(uw_count(&o, (const uint8_t*)fx[i].s, fx[i].n, &c) == 0 && c == fx[i].c, "fixture %zu clusters %llu want %llu", i, (unsigned long long)c, (unsigned long long)fx[i].c);
        }
    }
}

static void t_slice(void)
{
    uw_opts o = uw_opts_default();
    size_t b0, b1;
    const uint8_t* s = (const uint8_t*)"ab\xE4\xB8\xAD"
                                       "cd";
    CK(uw_slice(&o, s, 7, 0, 100, &b0, &b1) == 0 && b0 == 0 && b1 == 7, "slice all");
    CK(uw_slice(&o, s, 7, 0, 3, &b0, &b1) == 0 && b0 == 0 && b1 == 2, "wide cluster crossing c1 is excluded: %zu %zu", b0, b1);
    CK(uw_slice(&o, s, 7, 3, 100, &b0, &b1) == 0 && b0 == 5 && b1 == 7, "wide cluster crossing c0 is excluded: %zu %zu", b0, b1);
    CK(uw_slice(&o, s, 7, 2, 4, &b0, &b1) == 0 && b0 == 2 && b1 == 5, "exact wide: %zu %zu", b0, b1);
    CK(uw_slice(&o, s, 7, 4, 4, &b0, &b1) == 0 && b1 == b0, "empty range");
    CK(uw_slice(&o, s, 7, 5, 2, &b0, &b1) == 0 && b1 == b0, "inverted range");
    CK(uw_slice(&o, s, 7, 100, 200, &b0, &b1) == 0 && b1 == b0, "beyond the end");
    CK(uw_slice(&o, s, 0, 0, 5, &b0, &b1) == 0 && b0 == 0 && b1 == 0, "empty text");
    s = (const uint8_t*)"e\xCC\x81x";
    CK(uw_slice(&o, s, 4, 0, 1, &b0, &b1) == 0 && b0 == 0 && b1 == 3, "combining stays with its base: %zu %zu", b0, b1);
    CK(uw_slice(&o, s, 4, 1, 2, &b0, &b1) == 0 && b0 == 3 && b1 == 4, "after the cluster: %zu %zu", b0, b1);
}

typedef struct {
    size_t off[4096], len[4096];
    int n;
    int stop_at;
} lines_t;

static int on_line(void* ud, size_t off, size_t len)
{
    lines_t* l = ud;
    if (l->n < 4096) {
        l->off[l->n] = off;
        l->len[l->n] = len;
    }
    l->n++;
    return l->stop_at && l->n >= l->stop_at;
}

static int wrap_str(const char* s, uint64_t cols, unsigned fl, lines_t* l, char* out, size_t cap)
{
    uw_opts o = uw_opts_default();
    size_t i, k = 0;
    memset(l, 0, sizeof *l);
    if (uw_wrap(&o, (const uint8_t*)s, strlen(s), cols, fl, on_line, l))
        return -1;
    out[0] = 0;
    for (i = 0; i < (size_t)l->n && i < 4096; i++) {
        if (i && k + 2 < cap) {
            out[k++] = '|';
            out[k] = 0;
        }
        if (k + l->len[i] + 1 > cap)
            break;
        memcpy(out + k, s + l->off[i], l->len[i]);
        k += l->len[i];
        out[k] = 0;
    }
    return l->n;
}

static void t_wrap_fixtures(void)
{
    static lines_t l;
    char out[1024];
    CK(wrap_str("", 5, 0, &l, out, sizeof out) == 1 && !strcmp(out, ""), "empty -> one empty line: '%s'", out);
    CK(wrap_str("hello world", 20, 0, &l, out, sizeof out) == 1 && !strcmp(out, "hello world"), "fits: '%s'", out);
    CK(wrap_str("hello world", 5, 0, &l, out, sizeof out) == 2 && !strcmp(out, "hello|world"), "soft break drops the space: '%s'", out);
    CK(wrap_str("hello world", 8, 0, &l, out, sizeof out) == 2 && !strcmp(out, "hello|world"), "greedy: '%s'", out);
    CK(wrap_str("aa bb cc dd", 5, 0, &l, out, sizeof out) == 2 && !strcmp(out, "aa bb|cc dd"), "two per line: '%s'", out);
    CK(wrap_str("aa bb cc dd", 4, 0, &l, out, sizeof out) == 4 && !strcmp(out, "aa|bb|cc|dd"), "'%s'", out);
    CK(wrap_str("abcdefghij", 4, 0, &l, out, sizeof out) == 1 && !strcmp(out, "abcdefghij"), "long word overflows without HARD: '%s'", out);
    CK(wrap_str("abcdefghij", 4, UW_WRAP_HARD, &l, out, sizeof out) == 3 && !strcmp(out, "abcd|efgh|ij"), "long word hard: '%s'", out);
    CK(wrap_str("ab abcdefghij", 4, UW_WRAP_HARD, &l, out, sizeof out) == 4 && !strcmp(out, "ab|abcd|efgh|ij"), "'%s'", out);
    CK(wrap_str("abcdefghij kl", 4, UW_WRAP_HARD, &l, out, sizeof out) == 4 && !strcmp(out, "abcd|efgh|ij|kl"), "'%s'", out);
    CK(wrap_str("a\nb", 5, 0, &l, out, sizeof out) == 2 && !strcmp(out, "a|b"), "hard newline: '%s'", out);
    CK(wrap_str("a\r\nb", 5, 0, &l, out, sizeof out) == 2 && !strcmp(out, "a|b"), "CRLF: '%s'", out);
    CK(wrap_str("a\n", 5, 0, &l, out, sizeof out) == 2 && !strcmp(out, "a|"), "trailing newline gives an empty last line: '%s'", out);
    CK(wrap_str("\n\n", 5, 0, &l, out, sizeof out) == 3, "two newlines three lines");
    CK(wrap_str("  ab  cd  ", 20, 0, &l, out, sizeof out) == 1 && !strcmp(out, "  ab  cd  "), "no trim keeps blanks: '%s'", out);
    CK(wrap_str("  ab  cd  ", 20, UW_WRAP_TRIM, &l, out, sizeof out) == 1 && !strcmp(out, "ab  cd"), "trim: '%s'", out);
    CK(wrap_str("ab  cd", 3, 0, &l, out, sizeof out) == 2 && !strcmp(out, "ab|cd"), "'%s'", out);
    CK(wrap_str("\xE4\xB8\xAD\xE6\x96\x87\xE5\xAD\x97", 4, UW_WRAP_HARD, &l, out, sizeof out) == 2 && !strcmp(out, "\xE4\xB8\xAD\xE6\x96\x87|\xE5\xAD\x97"), "wide: '%s'", out);
    CK(wrap_str("\xE4\xB8\xAD\xE6\x96\x87", 1, UW_WRAP_HARD, &l, out, sizeof out) == 2 && !strcmp(out, "\xE4\xB8\xAD|\xE6\x96\x87"), "a cluster wider than the line stands alone: '%s'", out);
    CK(wrap_str("a b", 0, 0, &l, out, sizeof out) == 2 && !strcmp(out, "a|b"), "cols 0 acts as 1: '%s'", out);
    CK(wrap_str("a\xC2\xA0"
                "b c",
           3, 0, &l, out, sizeof out)
            == 2
            && !strcmp(out, "a\xC2\xA0"
                            "b|c"),
        "no-break space does not break: '%s'", out);
    CK(wrap_str("a\xE3\x80\x80"
                "b",
           1, 0, &l, out, sizeof out)
            == 2,
        "ideographic space breaks");
    CK(wrap_str("e\xCC\x81 e\xCC\x81", 1, UW_WRAP_HARD, &l, out, sizeof out) == 2 && !strcmp(out, "e\xCC\x81|e\xCC\x81"), "combining marks never split: '%s'", out);
}

static int poll_count;
static int poll_stop_at;

static int poll_cb(void* ud)
{
    (void)ud;
    poll_count++;
    return poll_stop_at && poll_count >= poll_stop_at;
}

static void t_poll(void)
{
    size_t n = (size_t)(5 * UW_POLL_BYTES) + 123;
    uint8_t* s = xmalloc(n);
    uw_opts o = uw_opts_default();
    uint64_t w;
    size_t b0, b1, i;
    static lines_t l;
    int rc;
    memset(s, 'a', n);
    o.poll = poll_cb;
    poll_count = 0;
    poll_stop_at = 0;
    CK(uw_width(&o, s, n, &w) == 0 && w == n, "5 MiB ASCII width");
    CK(poll_count == 5, "width polls between MiB chunks: %d", poll_count);
    poll_count = 0;
    poll_stop_at = 3;
    CK(uw_width(&o, s, n, &w) == -1, "poll abort stops uw_width");
    CK(poll_count == 3, "stopped at the third poll: %d", poll_count);
    poll_count = 0;
    poll_stop_at = 2;
    CK(uw_count(&o, s, n, &w) == -1, "poll abort stops uw_count");
    for (i = 0; i < n; i += 7)
        s[i] = ' ';
    memset(&l, 0, sizeof l);
    poll_count = 0;
    poll_stop_at = 2;
    rc = uw_wrap(&o, s, 3 * UW_POLL_BYTES, 40, 0, on_line, &l);
    CK(rc == -1, "poll abort stops uw_wrap: %d", rc);
    poll_count = 0;
    poll_stop_at = 2;
    CK(uw_slice(&o, s, n, 0, (uint64_t)n, &b0, &b1) == -1, "poll abort stops uw_slice");
    memset(&l, 0, sizeof l);
    l.stop_at = 2;
    o.poll = NULL;
    CK(uw_wrap(&o, s, n, 40, 0, on_line, &l) == -1 && l.n == 2, "emit abort stops uw_wrap after %d lines", l.n);
    free(s);
}

static void t_poll_cluster(void)
{
    size_t n = (size_t)(3 * UW_POLL_BYTES) + 64, i, e, b0, b1;
    uint8_t* s = xmalloc(n);
    uw_opts o = uw_opts_default();
    uint64_t w64;
    uint32_t w;
    static lines_t l;
    s[0] = 'a';
    for (i = 1; i + 1 < n; i += 2) {
        s[i] = 0xCC;
        s[i + 1] = 0x81;
    }
    n = i;
    o.poll = poll_cb;
    poll_count = 0;
    poll_stop_at = 0;
    e = uw_next(&o, s, n, 0, &w);
    CK(e == n && w == 1, "one 3 MiB cluster: end %zu of %zu width %u", e, n, (unsigned)w);
    CK(poll_count == 3, "uw_next polls inside a cluster every MiB: %d", poll_count);
    poll_count = 0;
    poll_stop_at = 2;
    CK(uw_next(&o, s, n, 0, &w) == 0, "poll abort inside a cluster makes uw_next return pos");
    poll_count = 0;
    poll_stop_at = 1;
    CK(uw_width(&o, s, n, &w64) == -1 && poll_count == 1, "poll abort inside a cluster stops uw_width: %d", poll_count);
    poll_count = 0;
    poll_stop_at = 1;
    CK(uw_count(&o, s, n, &w64) == -1, "poll abort inside a cluster stops uw_count");
    poll_count = 0;
    poll_stop_at = 1;
    CK(uw_slice(&o, s, n, 0, 5, &b0, &b1) == -1, "poll abort inside a cluster stops uw_slice");
    memset(&l, 0, sizeof l);
    poll_count = 0;
    poll_stop_at = 1;
    CK(uw_wrap(&o, s, n, 10, 0, on_line, &l) == -1, "poll abort inside a cluster stops uw_wrap");
    memset(&l, 0, sizeof l);
    poll_count = 0;
    poll_stop_at = 1;
    CK(uw_wrap(&o, s, n, 10, UW_WRAP_HARD, on_line, &l) == -1, "poll abort inside a cluster stops hard uw_wrap");
    o.poll = NULL;
    CK(uw_width(&o, s, n, &w64) == 0 && w64 == 1, "no poll: the huge cluster is one column");
    free(s);
}

static int is_ws_cp(uint32_t c)
{
    return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x200A && c != 0x2007) || c == 0x205F || c == 0x3000;
}

static void t_slice_wrap_random(void)
{
    fk_rng_t r = fk_stream("slice_wrap_random");
    unsigned long it, n = fk_iters(30000);
    static uint8_t buf[1200], isb[1201];
    static uint8_t brk[40];
    static uint32_t cps[40], dc[40];
    static size_t off[41];
    static lines_t l;
    for (it = 0; it < n; it++) {
        size_t m = 1 + fk_below(&r, 16), nb, i, nd;
        uw_opts o = uw_opts_default();
        uint64_t total, c0, c1, cols = 1 + fk_below(&r, 12);
        size_t b0, b1;
        unsigned fl = fk_below(&r, 4);
        for (i = 0; i < m; i++)
            cps[i] = rnd_cp(&r);
        nb = enc_all(cps, m, buf);
        o.tab = 0;
        o.ambiguous = 1 + fk_below(&r, 2);
        nd = um_decode_all(buf, nb, dc, off);
        um_segment(dc, nd, brk);
        memset(isb, 0, nb + 1);
        for (i = 0; i < nd; i++)
            if (brk[i])
                isb[off[i]] = 1;
        isb[nb] = 1;
        if (uw_width(&o, buf, nb, &total))
            return;
        c0 = fk_below(&r, (uint32_t)total + 3);
        c1 = c0 + fk_below(&r, (uint32_t)total + 3);
        CK(uw_slice(&o, buf, nb, c0, c1, &b0, &b1) == 0 && b0 <= b1 && b1 <= nb, "slice bounds");
        {
            size_t ci = 0, wb0 = 0, wb1 = 0;
            uint64_t col = 0, want_w = 0, sw = 0;
            int have = 0;
            while (ci < nd) {
                size_t cj = ci + 1;
                uint32_t mw;
                uint64_t cw;
                int in;
                while (cj < nd && !brk[cj])
                    cj++;
                mw = um_cluster_width(dc, ci, cj, o.ambiguous);
                cw = mw == UW_W_NL || mw == UW_W_TAB ? 0 : mw;
                in = col >= c0 && col + cw <= c1 && (cw ? 1 : col < c1);
                if (in) {
                    if (!have) {
                        wb0 = off[ci];
                        have = 1;
                    }
                    wb1 = off[cj];
                    want_w += cw;
                }
                col += cw;
                ci = cj;
            }
            CK(b0 == wb0 && b1 == wb1, "slice [%llu,%llu) = bytes [%zu,%zu), model [%zu,%zu)", (unsigned long long)c0, (unsigned long long)c1, b0, b1, wb0, wb1);
            if (uw_width(&o, buf + b0, b1 - b0, &sw) == 0)
                CK(sw == want_w && sw <= (c1 > c0 ? c1 - c0 : 0), "slice width %llu, bound %llu", (unsigned long long)sw, (unsigned long long)(c1 - c0));
        }
        {
            size_t li, pos_prev = 0, ci;
            uint64_t kept_in = 0, kept_out = 0;
            uint8_t keep_in[1200], keep_out[1200];
            size_t ki = 0, ko = 0;
            memset(&l, 0, sizeof l);
            CK(uw_wrap(&o, buf, nb, cols, fl, on_line, &l) == 0 && l.n >= 1 && l.n < 4096, "wrap rc %d", l.n);
            for (ci = 0; ci < nd;) {
                size_t cj = ci + 1;
                uint32_t mw;
                while (cj < nd && !brk[cj])
                    cj++;
                mw = um_cluster_width(dc, ci, cj, o.ambiguous);
                if (!(is_ws_cp(dc[ci]) && cj == ci + 1) && mw != UW_W_NL) {
                    memcpy(keep_in + ki, buf + off[ci], off[cj] - off[ci]);
                    ki += off[cj] - off[ci];
                }
                ci = cj;
            }
            for (li = 0; li < (size_t)l.n && li < 4096; li++) {
                size_t a = l.off[li], z = l.off[li] + l.len[li], first = (size_t)-1, last = 0, nz = 0, lfi = (size_t)-1, lli = 0;
                uint64_t lw = 0;
                CK(a >= pos_prev && z <= nb && isb[a] && isb[z], "wrap line %zu [%zu,%zu) not ordered or not on cluster boundaries", li, a, z);
                pos_prev = z;
                for (ci = 0; ci < nd;) {
                    size_t cj = ci + 1;
                    uint32_t mw;
                    uint64_t cw;
                    while (cj < nd && !brk[cj])
                        cj++;
                    if (off[ci] >= a && off[cj] <= z) {
                        mw = um_cluster_width(dc, ci, cj, o.ambiguous);
                        if (lfi == (size_t)-1)
                            lfi = ci;
                        lli = ci;
                        cw = mw == UW_W_NL || mw == UW_W_TAB ? 0 : mw;
                        if (!(is_ws_cp(dc[ci]) && cj == ci + 1) && mw != UW_W_NL) {
                            memcpy(keep_out + ko, buf + off[ci], off[cj] - off[ci]);
                            ko += off[cj] - off[ci];
                            if (first == (size_t)-1)
                                first = ci;
                            last = cj;
                            if (cw)
                                nz++;
                        }
                        (void)lw;
                    }
                    ci = cj;
                }
                if (first != (size_t)-1) {
                    uint64_t tw = 0;
                    size_t cj;
                    for (ci = 0; ci < nd;) {
                        cj = ci + 1;
                        while (cj < nd && !brk[cj])
                            cj++;
                        if (off[ci] >= a && off[cj] <= z && ci < last) {
                            uint32_t mw = um_cluster_width(dc, ci, cj, o.ambiguous);
                            tw += mw == UW_W_NL || mw == UW_W_TAB ? 0 : mw;
                        }
                        ci = cj;
                    }
                    if ((fl & UW_WRAP_HARD) && tw > cols)
                        CK(nz <= 1, "hard wrap line %zu has width %llu > %llu with %zu wide clusters", li, (unsigned long long)tw, (unsigned long long)cols, nz);
                }
                if ((fl & UW_WRAP_TRIM) && lfi != (size_t)-1) {
                    CK(!(is_ws_cp(dc[lfi]) && (lfi + 1 == nd || brk[lfi + 1])), "trimmed line %zu starts with a blank", li);
                    CK(!(is_ws_cp(dc[lli]) && (lli + 1 == nd || brk[lli + 1])), "trimmed line %zu ends with a blank", li);
                }
            }
            kept_in = ki;
            kept_out = ko;
            CK(kept_in == kept_out && !memcmp(keep_in, keep_out, ki), "wrap lost or reordered content: %llu vs %llu bytes", (unsigned long long)kept_in, (unsigned long long)kept_out);
        }
        if (fk_fails > 10)
            return;
    }
}

int main(void)
{
    const char* d = getenv("UCD_DIR");
    ucd = d && *d ? d : "tests/corpus/ucd/18.0.0";
    fk_init("test_unicode_width_core");
    OPT = uw_opts_default();
    load_ucd();
    um_prop = uw_prop;
    t_props();
    t_widths();
    t_decoder();
    t_grapheme_file();
    t_emoji_file();
    t_options();
    t_slice();
    t_wrap_fixtures();
    t_poll();
    t_poll_cluster();
    t_units();
    um_prop = file_prop;
    t_random_model();
    t_hostile_bytes();
    t_ascii_fast_path();
    t_slice_wrap_random();
    printf("test_unicode_width_core: %ld checks\n", checks);
    return fk_done("test_unicode_width_core");
}
