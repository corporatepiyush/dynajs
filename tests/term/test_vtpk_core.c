/*
 * test_vtpk_core.c -- src/core/vtparse (dyn-vtparse.h), the byte-stream escape-sequence parser behind dyna:term vtparse.
 *
 * Sources: Paul Williams' VT500-series parser diagram (vt100.net/emu/dec_ansi_parser: states, byte ranges, anywhere
 * transitions), xterm ctlseqs (CSI/OSC/DCS syntax, DECSCUSR, modes 1004/1049/2004, SGR 38/48 colon forms, OSC 52),
 * kitty (4:n underline styles, 58 colour, CSI u key events with ':' fields, APC G graphics), OSC 8 hyperlinks (egmontkob
 * gist), OSC 9;4 progress (Windows Terminal doc), WHATWG Encoding (UTF-8 decoder, one U+FFFD per maximal subpart).
 * Deliberate departures from the diagram (documented in dyn-vtparse.h and dyna:term d.ts): CAN/SUB cancel a sequence or
 * string without dispatching it (ECMA-48), ESC ends a string with dispatch and a following "\" is swallowed, DEL is ignored in
 * every state, ':' inside CSI parameters is a sub-parameter separator, a byte >= 0x80 inside ESC/CSI aborts the sequence,
 * VTP_C1 selects 8-bit mode (0x80..0x9f are C1 controls, 0xa0..0xff are Latin-1 text).
 *
 * [golden]      one line per sequence family above: the exact event list.
 * [model]       an independent byte-at-a-time model (if-ladders on byte ranges, WHATWG UTF-8 decoder that re-encodes
 *               code points) must give the same event text as the parser: one shot, split at every byte, random chunks,
 *               both C1 modes, default and tiny limits, on random inputs from sequence-heavy alphabets.
 * [stream]      adjacent TEXT and DCS_DATA events are coalesced before comparison (the only chunking-dependent part).
 * [invariant]   every TEXT payload is non-empty valid UTF-8, nparams <= 32, ninter <= 4, params >= -1, DCS_START
 *               precedes DCS_END, OVERFLOW emitted at most once per sequence.
 * [bound]       OSC/APC/DCS limit-1/limit/limit+1, 32/33 params, 4/5 intermediates, saturation, vtp_new argument edges.
 * [alloc]       forced allocation failure on every allocation of a buffer-growing run: no crash, OVERFLOW, parser reusable.
 * [reset]       vtp_reset / vtp_finish semantics; a freed NULL parser; reuse after finish.
 * Seeded property tests (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies every loop.
 * Mutants (each red here, proven by tmp/mutate.sh): see the table in the dyna:term test header tests/term/test_term_vtparse.js.
 */
#include "dyn-vtparse.h"

#include "../lib/dyn-fuzzkit.h"
#include "vtp-fmt.h"

#include "vtp-model.h"

static void* nth_alloc_cnt;
static long alloc_calls, alloc_fail_at;

static void* failing_alloc(void* p, size_t n)
{
    if (!n) {
        free(p);
        return NULL;
    }
    alloc_calls++;
    if (alloc_fail_at && alloc_calls == alloc_fail_at)
        return NULL;
    return realloc(p, n);
}

static int ngold, nmodel;

static void show(const uint8_t* s, size_t n)
{
    col_t t;
    memset(&t, 0, sizeof t);
    esc_bytes(&t, s, n);
    printf("    input: %.300s\n", t.b ? t.b : "");
    col_free(&t);
}

static void check_input(const char* what, const uint8_t* s, size_t n, lim_t l, fk_rng_t* r)
{
    col_t a, b, d, m;
    size_t sp;
    const char* ra;
    int before = fk_fails;
    memset(&m, 0, sizeof m);
    model_run(s, n, l.c1, l.mo ? l.mo : VTP_OSC_DEFAULT, l.ma ? l.ma : VTP_APC_DEFAULT, l.md ? l.md : VTP_DCS_DEFAULT, &m);
    ra = parse_chunks(s, n, l, 0, NULL, &a);
    {
        const char* mb = m.b ? m.b : "";
        size_t d = 0;
        while (ra[d] && ra[d] == mb[d])
            d++;
        FK_CHECK(!strcmp(ra, mb), "%s: one-shot differs from model at %zu\n    parser: %.200s\n    model : %.200s", what, d, ra + (d > 60 ? d - 60 : 0), mb + (d > 60 ? d - 60 : 0));
    }
    FK_CHECK(!a.inv_fail, "%s: event invariant broken (%d)", what, a.inv_fail);
    if (fk_fails != before && fk_fails < 4)
        show(s, n);
    if (n <= 600) {
        ra = parse_chunks(s, n, l, 1, NULL, &b);
        FK_CHECK(!strcmp(ra, a.b ? a.b : ""), "%s: byte-split differs from one-shot\n    split : %.400s\n    whole : %.400s", what, ra, a.b ? a.b : "");
        col_free(&b);
    }
    for (sp = 0; sp < 3 && r; sp++) {
        ra = parse_chunks(s, n, l, 0, r, &d);
        FK_CHECK(!strcmp(ra, a.b ? a.b : ""), "%s: random chunking differs from one-shot", what);
        col_free(&d);
    }
    col_free(&a);
    col_free(&m);
    nmodel++;
}

static void gold(const char* name, const char* in, size_t n, int c1, const char* want)
{
    col_t a;
    lim_t l = { c1, 0, 0, 0 };
    const char* got = parse_chunks((const uint8_t*)in, n, l, 0, NULL, &a);
    FK_CHECK(!strcmp(got, want), "golden %s:\n    got : %s\n    want: %s", name, got, want);
    col_free(&a);
    {
        lim_t l2 = { c1, 0, 0, 0 };
        check_input(name, (const uint8_t*)in, n, l2, NULL);
    }
    ngold++;
}

#define G(name, lit, want) gold(name, lit, sizeof(lit) - 1, 0, want)
#define G1(name, lit, want) gold(name, lit, sizeof(lit) - 1, 1, want)

static void goldens(void)
{
    fk_case = "golden";
    G("cup", "\x1b[1;2H", "C-[1;2]/H ");
    G("cup default", "\x1b[H", "C-[]/H ");
    G("empty params", "\x1b[;m", "C-[;]/m ");
    G("trailing semicolon", "\x1b[1;m", "C-[1;]/m ");
    G("alt screen on", "\x1b[?1049h", "C?[1049]/h ");
    G("alt screen off", "\x1b[?1049l", "C?[1049]/l ");
    G("bracketed paste on", "\x1b[?2004h", "C?[2004]/h ");
    G("focus", "\x1b[?1004h\x1b[I\x1b[O", "C?[1004]/h C-[]/I C-[]/O ");
    G("sync 2026", "\x1b[?2026h\x1b[?2026l", "C?[2026]/h C?[2026]/l ");
    G("decscusr", "\x1b[2 q", "C-[2] /q ");
    G("decstr", "\x1b[!p", "C-[]!/p ");
    G("decrpm reply", "\x1b[?2026;2$y", "C?[2026;2]$/y ");
    G("sgr colon underline", "\x1b[4:3m", "C-[4:3]/m ");
    G("sgr colon rgb with colorspace slot", "\x1b[38:2::1:2:3m", "C-[38:2::1:2:3]/m ");
    G("sgr 256 semicolon", "\x1b[48;5;196m", "C-[48;5;196]/m ");
    G("sgr rgb semicolon", "\x1b[38;2;255;0;10m", "C-[38;2;255;0;10]/m ");
    G("sgr underline color", "\x1b[58:5:196;4:5m", "C-[58:5:196;4:5]/m ");
    G("sgr overline", "\x1b[53m\x1b[55m", "C-[53]/m C-[55]/m ");
    G("sgr mouse press", "\x1b[<0;10;20M", "C<[0;10;20]/M ");
    G("sgr mouse release", "\x1b[<0;10;20m", "C<[0;10;20]/m ");
    G("kitty key", "\x1b[97;5u", "C-[97;5]/u ");
    G("kitty key release", "\x1b[97;1:3u", "C-[97;1:3]/u ");
    G("kitty alternates", "\x1b[97:65;2:1;97u", "C-[97:65;2:1;97]/u ");
    G("kitty flags query", "\x1b[?u", "C?[]/u ");
    G("modifyOtherKeys", "\x1b[27;5;13~", "C-[27;5;13]/~ ");
    G("bracketed paste markers", "\x1b[200~hi\x1b[201~", "C-[200]/~ T\"hi\" C-[201]/~ ");
    G("da1 reply", "\x1b[?64;1;2;6;9;15;18;21;22c", "C?[64;1;2;6;9;15;18;21;22]/c ");
    G("xtversion", "\x1bP>|XTerm(1)\x1b\\", "D>[]/| d\"XTerm(1)\" eS ");
    G("osc title bel", "\x1b]0;hello\x07", "O\"0;hello\" B ");
    G("osc title st", "\x1b]2;hello\x1b\\", "O\"2;hello\" S ");
    G("osc 8 open close", "\x1b]8;;http://x.example/a\x1b\\link\x1b]8;;\x1b\\", "O\"8;;http://x.example/a\" S T\"link\" O\"8;;\" S ");
    G("osc 8 id", "\x1b]8;id=a1;https://e.org\x07", "O\"8;id=a1;https://e.org\" B ");
    G("osc 52", "\x1b]52;c;aGVsbG8=\x1b\\", "O\"52;c;aGVsbG8=\" S ");
    G("osc 9 notify", "\x1b]9;build done\x07", "O\"9;build done\" B ");
    G("osc 777 notify", "\x1b]777;notify;T;B\x1b\\", "O\"777;notify;T;B\" S ");
    G("osc 9;4 progress", "\x1b]9;4;1;50\x07", "O\"9;4;1;50\" B ");
    G("osc 133 marks", "\x1b]133;A\x1b\\\x1b]133;D;0\x1b\\", "O\"133;A\" S O\"133;D;0\" S ");
    G("osc 7 cwd", "\x1b]7;file://host/a%20b\x1b\\", "O\"7;file://host/a%20b\" S ");
    G("osc utf8 title", "\x1b]0;h\xc3\xa9\x07", "O\"0;h\\xc3\\xa9\" B ");
    G("dcs decrqss", "\x1bP1$r0m\x1b\\", "D-[1]$/r d\"0m\" eS ");
    G("dcs sixel", "\x1bPq#0;2;0;0;0\x1b\\", "D-[]/q d\"#0;2;0;0;0\" eS ");
    G("dcs xtgettcap", "\x1bP1+r\x1b\\", "D-[1]+/r eS ");
    G("apc kitty graphics", "\x1b_Gi=1,a=T;AAAA\x1b\\", "A\"Gi=1,a=T;AAAA\" S ");
    G("pm", "\x1b^hi\x1b\\", "P\"hi\" S ");
    G("sos", "\x1bXhi\x1b\\", "S\"hi\" S ");
    G("esc save restore", "\x1b" "7\x1b" "8", "E/7 E/8 ");
    G("esc ris", "\x1b" "c", "E/c ");
    G("esc charset", "\x1b(B", "E(/B ");
    G("esc keypad", "\x1b=\x1b>", "E/= E/> ");
    G("esc stray st", "\x1b\\", "E/\\x5c ");
    G("text and controls", "a\r\nb\tc", "T\"a\" X0d X0a T\"b\" X09 T\"c\" ");
    G("utf8 text", "h\xc3\xa9llo \xe2\x9c\x93 \xf0\x9f\x98\x80", "T\"h\\xc3\\xa9llo \\xe2\\x9c\\x93 \\xf0\\x9f\\x98\\x80\" ");
    G("invalid ff", "a\xff" "b", "T\"a\\xef\\xbf\\xbdb\" ");
    G("overlong c0 af", "\xc0\xaf", "T\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ");
    G("truncated e2 82", "\xe2\x82" "A", "T\"\\xef\\xbf\\xbdA\" ");
    G("surrogate ed a0 80", "\xed\xa0\x80", "T\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ");
    G("beyond 10ffff f4 90", "\xf4\x90\x80\x80", "T\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ");
    G("dangling prefix at end", "x\xf0\x9f", "T\"x\\xef\\xbf\\xbd\" ");
    G("cancel in csi", "\x1b[1\x18m", "X18 T\"m\" ");
    G("sub in csi", "\x1b[1\x1a" "m", "X1a T\"m\" ");
    G("esc restarts csi", "\x1b[1\x1b[2m", "C-[2]/m ");
    G("c0 inside csi", "\x1b[1\n;2H", "X0a C-[1;2]/H ");
    G("del ignored", "a\x7f" "b", "T\"ab\" ");
    G("del in csi", "\x1b[1\x7f;2H", "C-[1;2]/H ");
    G("colon in csi entry ignored", "\x1b[:1mX", "T\"X\" ");
    G("private after param ignored", "\x1b[1?hX", "T\"X\" ");
    G("digit after intermediate ignored", "\x1b[ 1qX", "T\"X\" ");
    G("high byte aborts csi", "\x1b[1\xc3\xa9m", "T\"\\xc3\\xa9m\" ");
    G("high byte aborts esc", "\x1b\xc3\xa9", "T\"\\xc3\\xa9\" ");
    G("esc in osc dispatches", "\x1b]0;t\x1b[1m", "O\"0;t\" S C-[1]/m ");
    G("esc esc", "\x1b\x1b[1m", "C-[1]/m ");
    G("cancel osc drops", "\x1b]0;t\x18X", "X18 T\"X\" ");
    G("c0 in osc ignored", "\x1b]0;a\x01" "b\x07", "O\"0;ab\" B ");
    G("bel in apc ignored", "\x1b_a\x07" "b\x1b\\", "A\"ab\" S ");
    G("dcs cancel", "\x1bPq abc\x18", "D-[]/q d\" abc\" eA X18 ");
    G("dcs entry c0 ignored", "\x1bP\x01q\x1b\\", "D-[]/q eS ");
    G("dcs colon ignored", "\x1bP1:2qabc\x1b\\X", "T\"X\" ");
    G("dcs ignore then st", "\x1bP1:2qabc\x1b\\", "");
    G("csi saturates", "\x1b[99999999999m", "C-[2147483647]/m ");
    G("csi saturates exactly", "\x1b[2147483647;2147483648m", "C-[2147483647;2147483647]/m ");
    G("dcs saturates", "\x1bP99999999999;2147483648q\x1b\\", "D-[2147483647;2147483647]/q eS ");
    G("params 32", "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32m",
      "C-[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32]/m ");
    G("params 33", "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33mX", "!C T\"X\" ");
    G("params 33 ending in semicolon", "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33;mX", "!C T\"X\" ");
    G("colon after 32 parameters", "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32:mX", "!C T\"X\" ");
    G("semicolon after 32 parameters", "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;mX", "!C T\"X\" ");
    G("inter 4", "\x1b[!!!!p", "C-[]!!!!/p ");
    G("inter 5", "\x1b[!!!!!pX", "!C T\"X\" ");
    G("esc inter 4", "\x1b    A", "E    /A ");
    G("esc inter 5", "\x1b     AX", "!E T\"X\" ");
    G("unterminated dropped", "\x1b[1;2", "");
    G("trailing esc dropped", "ab\x1b", "T\"ab\" ");
    G("split utf8 inside sequence free text", "\xf0\x9f\x98\x80\x1b[m\xe2\x9c\x93", "T\"\\xf0\\x9f\\x98\\x80\" C-[]/m T\"\\xe2\\x9c\\x93\" ");
    G1("c1 csi", "\x9b" "31m", "C-[31]/m ");
    G1("c1 osc st", "\x9d" "0;t\x9c", "O\"0;t\" C ");
    G1("c1 dcs st", "\x90q ab\x9c", "D-[]/q d\" ab\" eC ");
    G1("c1 apc st", "\x9f" "Gx\x9c", "A\"Gx\" C ");
    G1("c1 exec", "\x84\x85", "X84 X85 ");
    G1("c1 aborts csi", "\x9b" "1\x84" "m", "X84 T\"m\" ");
    G1("c1 latin1 text", "a\xe9\xa0z", "T\"a\\xc3\\xa9\\xc2\\xa0z\" ");
    G1("c1 gr is gl in csi", "\x9b\xb1m", "C-[1]/m ");
    G1("c1 introducer ends osc", "\x9d" "0;t\x9b" "m", "O\"0;t\" C C-[]/m ");
    G1("c1 esc bracket", "\x1b[1m", "C-[1]/m ");
}

typedef struct {
    uint8_t data[256];
    size_t n;
    int bad, events;
} dcsu_t;

static void dcsu_cb(void* ud, const vtp_event_t* e)
{
    dcsu_t* d = (dcsu_t*)ud;
    if (e->kind != VTP_DCS_DATA)
        return;
    d->events++;
    if (!utf8_valid(e->data, e->len))
        d->bad++;
    memcpy(d->data + d->n, e->data, e->len);
    d->n += e->len;
}

static void dcs_utf8(void)
{
    static const char* const pay[] = { "a\xc3\xa9z", "\xe2\x82\xac\xf0\x9f\x98\x80", "\xf0\x9f\x98\x80\xf0\x9f\x98\x80x", "\xc3", "\xe2\x82", "\xe2\x82q", "\x80\xc3\xa9", "\xf0\x9f\x98\xf0\x9f\x98\x80" };
    size_t k;
    int mode;
    fk_case = "dcs-utf8";
    for (mode = 0; mode < 2; mode++)
        for (k = 0; k < sizeof pay / sizeof pay[0]; k++) {
            const char* pl = pay[k];
            if (mode && k != 0 && k != 3)
                continue;
            size_t pn = strlen(pl), cut, i;
            uint8_t in[64];
            size_t n = 0;
            in[n++] = 0x1b;
            in[n++] = 'P';
            in[n++] = 'q';
            memcpy(in + n, pl, pn);
            n += pn;
            in[n++] = 0x1b;
            in[n++] = '\\';
            for (cut = 0; cut <= n; cut++) {
                dcsu_t d;
                vtp_cfg_t cfg;
                vtp_t* v;
                memset(&d, 0, sizeof d);
                memset(&cfg, 0, sizeof cfg);
                cfg.flags = mode ? VTP_C1 : 0;
                v = vtp_new(&cfg);
                (void)vtp_feed(v, in, cut, dcsu_cb, &d);
                (void)vtp_feed(v, in + cut, n - cut, dcsu_cb, &d);
                vtp_finish(v, dcsu_cb, &d);
                vtp_free(v);
                FK_CHECK(d.n == pn && !memcmp(d.data, pl, pn), "dcs payload %zu mode %d cut %zu changed", k, mode, cut);
                if (k < 3)
                    FK_CHECK(d.bad == 0, "valid payload %zu mode %d cut %zu split a character across events", k, mode, cut);
            }
            {
                dcsu_t d;
                vtp_cfg_t cfg;
                vtp_t* v;
                memset(&d, 0, sizeof d);
                memset(&cfg, 0, sizeof cfg);
                cfg.flags = mode ? VTP_C1 : 0;
                v = vtp_new(&cfg);
                for (i = 0; i < n; i++)
                    (void)vtp_feed(v, in + i, 1, dcsu_cb, &d);
                vtp_finish(v, dcsu_cb, &d);
                vtp_free(v);
                FK_CHECK(d.n == pn && !memcmp(d.data, pl, pn), "dcs payload %zu byte-wise changed", k);
                if (k < 3)
                    FK_CHECK(d.bad == 0, "valid payload %zu byte-wise split a character", k);
            }
        }
}

static void bounds(void)
{
    col_t a;
    uint8_t* big;
    lim_t l;
    size_t k;
    char want[128];
    fk_case = "bound";
    big = (uint8_t*)malloc(VTP_OSC_DEFAULT + 64);
    if (!big)
        abort();
    for (k = 0; k < 3; k++) {
        size_t n = (size_t)VTP_OSC_DEFAULT - 2 + k;
        size_t o = 0, i;
        l = (lim_t) { 0, 0, 0, 0 };
        big[o++] = 0x1b;
        big[o++] = ']';
        big[o++] = '0';
        big[o++] = ';';
        for (i = 4; i < n + 3; i++)
            big[o++] = 'a';
        big[o++] = 0x07;
        (void)parse_chunks(big, o, l, 0, NULL, &a);
        snprintf(want, sizeof want, "%s", k < 2 ? "O\"0;" : "!O ");
        FK_CHECK(!strncmp(a.b, want, strlen(want)), "osc default limit edge %zu: %.20s", k, a.b);
        if (k < 2)
            FK_CHECK(strstr(a.b, "!O") == NULL, "osc at limit must not overflow (%zu)", k);
        else
            FK_CHECK(a.n == 3, "osc over limit yields only the overflow event, got %zu bytes", a.n);
        col_free(&a);
    }
    free(big);
    {
        lim_t t = { 0, 16, 16, 16 };
        const char* z16 = "0123456789abcdef";
        char in[128];
        int n;
        n = snprintf(in, sizeof in, "\x1b]%s\x07", z16);
        (void)parse_chunks((const uint8_t*)in, (size_t)n, t, 0, NULL, &a);
        FK_CHECK(strstr(a.b, "O\"0123456789abcdef\" B") != NULL, "osc 16 of 16: %s", a.b);
        col_free(&a);
        n = snprintf(in, sizeof in, "\x1b]%s7\x07X", z16);
        (void)parse_chunks((const uint8_t*)in, (size_t)n, t, 0, NULL, &a);
        FK_CHECK(!strcmp(a.b, "!O T\"X\" "), "osc 17 of 16: %s", a.b);
        col_free(&a);
        n = snprintf(in, sizeof in, "\x1b_%s7\x1b\\X", z16);
        (void)parse_chunks((const uint8_t*)in, (size_t)n, t, 0, NULL, &a);
        FK_CHECK(!strcmp(a.b, "!A T\"X\" "), "apc 17 of 16: %s", a.b);
        col_free(&a);
        n = snprintf(in, sizeof in, "\x1bPq%s\x1b\\X", z16);
        (void)parse_chunks((const uint8_t*)in, (size_t)n, t, 0, NULL, &a);
        FK_CHECK(!strcmp(a.b, "D-[]/q d\"0123456789abcdef\" eS T\"X\" "), "dcs 16 of 16: %s", a.b);
        col_free(&a);
        n = snprintf(in, sizeof in, "\x1bPq%s7\x1b\\X", z16);
        (void)parse_chunks((const uint8_t*)in, (size_t)n, t, 0, NULL, &a);
        FK_CHECK(!strcmp(a.b, "D-[]/q d\"0123456789abcdef\" !D eL T\"X\" "), "dcs 17 of 16: %s", a.b);
        col_free(&a);
    }
    {
        vtp_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        {
            vtp_t* z = vtp_new(&cfg);
            FK_CHECK(z != NULL, "zero cfg is the default");
            vtp_free(z);
        }
        cfg.max_osc = 15;
        FK_CHECK(vtp_new(&cfg) == NULL, "limit 15 refused");
        cfg.max_osc = VTP_LIMIT_MAX + 1;
        FK_CHECK(vtp_new(&cfg) == NULL, "limit max+1 refused");
        cfg.max_osc = 16;
        {
            vtp_t* p = vtp_new(&cfg);
            FK_CHECK(p != NULL, "limit 16 ok");
            vtp_free(p);
        }
        cfg.max_osc = VTP_LIMIT_MAX;
        {
            vtp_t* p = vtp_new(&cfg);
            FK_CHECK(p != NULL, "limit max ok");
            vtp_free(p);
        }
        cfg.max_osc = 0;
        cfg.flags = 2;
        FK_CHECK(vtp_new(&cfg) == NULL, "unknown flag refused");
        vtp_free(NULL);
    }
    {
        size_t rest = 99;
        FK_CHECK(vtp_osc_split((const uint8_t*)"52;c;x", 6, &rest) == 52 && rest == 3, "osc_split 52");
        FK_CHECK(vtp_osc_split((const uint8_t*)"8", 1, &rest) == 8 && rest == 1, "osc_split bare number");
        FK_CHECK(vtp_osc_split((const uint8_t*)"x;1", 3, &rest) == -1 && rest == 0, "osc_split non numeric");
        FK_CHECK(vtp_osc_split((const uint8_t*)"1x;1", 4, &rest) == -1 && rest == 0, "osc_split junk after digits");
        FK_CHECK(vtp_osc_split((const uint8_t*)"", 0, &rest) == -1 && rest == 0, "osc_split empty");
        FK_CHECK(vtp_osc_split((const uint8_t*)"2147483647;", 11, &rest) == 2147483647 && rest == 11, "osc_split max");
        FK_CHECK(vtp_osc_split((const uint8_t*)"2147483648;", 11, &rest) == -1, "osc_split max+1");
        FK_CHECK(vtp_osc_split((const uint8_t*)"99999999999999999999;", 21, &rest) == -1, "osc_split huge");
    }
}

static void alloc_failures(void)
{
    uint8_t in[400];
    long at;
    int saw_fail = 0, saw_ok = 0;
    fk_case = "alloc";
    memset(in, 'a', sizeof in);
    in[0] = 0x1b;
    in[1] = ']';
    in[2] = '0';
    in[3] = ';';
    in[sizeof in - 1] = 0x07;
    for (at = 1; at <= 12; at++) {
        vtp_cfg_t cfg;
        col_t c;
        vtp_t* p;
        int rc;
        memset(&cfg, 0, sizeof cfg);
        memset(&c, 0, sizeof c);
        cfg.alloc = failing_alloc;
        alloc_calls = 0;
        alloc_fail_at = at;
        p = vtp_new(&cfg);
        if (!p) {
            FK_CHECK(at == 1, "vtp_new failed at allocation %ld", at);
            saw_fail++;
            continue;
        }
        rc = vtp_feed(p, in, sizeof in, on_event, &c);
        flush(&c);
        if (rc < 0) {
            saw_fail++;
            FK_CHECK(strstr(c.b ? c.b : "", "!O") != NULL, "alloc failure at %ld without OVERFLOW: %s", at, c.b ? c.b : "");
        } else {
            saw_ok++;
            FK_CHECK(c.b && strstr(c.b, "O\"0;aaa") != NULL, "no failure at %ld but no OSC: %s", at, c.b ? c.b : "");
        }
        alloc_fail_at = 0;
        col_free(&c);
        memset(&c, 0, sizeof c);
        rc = vtp_feed(p, (const uint8_t*)"\x1b[1mX", 5, on_event, &c);
        flush(&c);
        FK_CHECK(rc == 0 && !strcmp(c.b, "C-[1]/m T\"X\" "), "parser unusable after alloc failure at %ld: %s", at, c.b ? c.b : "");
        col_free(&c);
        vtp_free(p);
    }
    FK_CHECK(saw_fail >= 2 && saw_ok >= 1, "alloc sweep reached %d failures and %d successes", saw_fail, saw_ok);
    (void)nth_alloc_cnt;
}

static void resets(void)
{
    col_t c;
    vtp_t* p = vtp_new(NULL);
    fk_case = "reset";
    memset(&c, 0, sizeof c);
    (void)vtp_feed(p, (const uint8_t*)"\x1b[1;2", 5, on_event, &c);
    vtp_reset(p);
    (void)vtp_feed(p, (const uint8_t*)"m", 1, on_event, &c);
    flush(&c);
    FK_CHECK(!strcmp(c.b, "T\"m\" "), "reset drops the partial CSI: %s", c.b);
    col_free(&c);
    (void)vtp_feed(p, (const uint8_t*)"\xe2\x82", 2, on_event, &c);
    vtp_reset(p);
    (void)vtp_feed(p, (const uint8_t*)"\xac", 1, on_event, &c);
    flush(&c);
    FK_CHECK(!strcmp(c.b, "T\"\\xef\\xbf\\xbd\" "), "reset drops the UTF-8 prefix, the stray continuation is one U+FFFD: %s", c.b);
    col_free(&c);
    (void)vtp_feed(p, (const uint8_t*)"\xe2\x82", 2, on_event, &c);
    vtp_finish(p, on_event, &c);
    flush(&c);
    FK_CHECK(!strcmp(c.b, "T\"\\xef\\xbf\\xbd\" "), "finish flushes one U+FFFD: %s", c.b);
    col_free(&c);
    (void)vtp_feed(p, (const uint8_t*)"\x1b]0;abc", 7, on_event, &c);
    vtp_finish(p, on_event, &c);
    flush(&c);
    FK_CHECK(c.n == 0, "finish drops an unterminated OSC: %s", c.b ? c.b : "");
    col_free(&c);
    (void)vtp_feed(p, (const uint8_t*)"x", 1, on_event, &c);
    flush(&c);
    FK_CHECK(!strcmp(c.b, "T\"x\" "), "parser reusable after finish");
    col_free(&c);
    (void)vtp_feed(p, NULL, 0, on_event, &c);
    (void)vtp_feed(p, (const uint8_t*)"abc", 3, NULL, NULL);
    vtp_free(p);
}

static const char* const ALPHABETS[] = {
    "\x1b[;:0123456789?<>=!\"#$%&'()*+,-./ABCDEFGHIJKLMNOPQRSTUVWXYZ^_`abcdefghijklmnopqrstuvwxyz{|}~ \x07\x18\x1a\x7f\n\\]",
    "\x1b[]P_^X\\\x07;0123456789 mHhlqp",
    "\x1b\x9b\x9d\x90\x9c\x9f\x98\x9e\x84\x85[]P_^X\\\x07;:0123456789 mHhlqp\xa0\xe9\xff",
    "\xc2\xdf\xe0\xe1\xed\xef\xf0\xf1\xf4\xf5\xff\x80\xbf\x9f\x8f\x90\xa0 a\x1b[m\x07",
    "\x1b]0;8;52;133;9;4;1;50 ab\x07\x1b\\\x18",
    "\x1bP0123;qrst:$+ \x1b\\\x1b_\x1b^\x18\x07 abc",
};

static void random_models(void)
{
    static const lim_t LIMS[] = { { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 0, 16, 16, 16 }, { 1, 17, 18, 19 }, { 0, 32, 20, 64 } };
    unsigned long it, iters;
    fk_rng_t r = fk_stream("model");
    uint8_t* buf = (uint8_t*)malloc(4096 + 64);
    size_t k;
    for (k = 0; k < sizeof LIMS / sizeof LIMS[0]; k++)
        (void)k;
    iters = fk_iters(6000);
    for (it = 0; it < iters; it++) {
        size_t n = fk_size(&r, 600);
        const char* alpha = ALPHABETS[fk_below(&r, sizeof ALPHABETS / sizeof ALPHABETS[0])];
        lim_t l = LIMS[fk_below(&r, sizeof LIMS / sizeof LIMS[0])];
        char what[64];
        if (fk_chance(&r, 15))
            fk_bytes(&r, buf, n);
        else
            fk_pick_bytes(&r, buf, n, alpha);
        if (fk_chance(&r, 20) && n > 2)
            fk_mutate(&r, buf, n, 1 + fk_below(&r, 3));
        snprintf(what, sizeof what, "model#%lu c1=%d", it, l.c1);
        check_input(what, buf, n, l, &r);
        if (fk_fails > 20)
            break;
    }
    free(buf);
}

static void big_stream(void)
{
    fk_rng_t r = fk_stream("stream");
    size_t n = 3u << 20, i;
    uint8_t* buf = (uint8_t*)malloc(n);
    vtp_t *a = vtp_new(NULL), *b = vtp_new(NULL);
    col_t ca, cb;
    memset(&ca, 0, sizeof ca);
    memset(&cb, 0, sizeof cb);
    fk_pick_bytes(&r, buf, n, ALPHABETS[0]);
    (void)vtp_feed(a, buf, n, on_event, &ca);
    vtp_finish(a, on_event, &ca);
    flush(&ca);
    for (i = 0; i < n;) {
        size_t k = 1 + fk_below(&r, 97);
        if (k > n - i)
            k = n - i;
        (void)vtp_feed(b, buf + i, k, on_event, &cb);
        i += k;
    }
    vtp_finish(b, on_event, &cb);
    flush(&cb);
    FK_CHECK(ca.n == cb.n && !memcmp(ca.b, cb.b, ca.n), "3 MiB stream: chunked output differs (%zu vs %zu bytes)", ca.n, cb.n);
    FK_CHECK(!ca.inv_fail && !cb.inv_fail, "3 MiB stream invariants");
    col_free(&ca);
    col_free(&cb);
    vtp_free(a);
    vtp_free(b);
    free(buf);
}

int main(void)
{
    fk_init("test_vtpk_core");
    goldens();
    bounds();
    dcs_utf8();
    alloc_failures();
    resets();
    if (fk_only("model"))
        random_models();
    if (fk_only("stream"))
        big_stream();
    printf("test_vtpk_core: %d goldens, %d model comparisons\n", ngold, nmodel);
    return fk_done("test_vtpk_core");
}
