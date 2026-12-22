/*
 * test_tkk_core.c -- src/core/termkeys (dyn-termkeys.h), the input decoder and encoder behind dyna:term keys.
 *
 * Sources: xterm ctlseqs (PC-style function keys, modifier parameter 1+bits, SS3/CSI cursor keys, DECRPM, DA1/DA2, CPR,
 * modifyOtherKeys 2 as CSI 27;m;c ~, X10 and SGR 1006 mouse, bracketed paste 200/201), kitty keyboard protocol (CSI u with
 * key:shifted:base ; mods:event ; text, flags 1/2/4/8/16, PUA key codes, F3 as 13~), kitty clipboard OSC 5522, in-band
 * resize mode 2048 (CSI 48;rows;cols;ypix;xpix t), colour scheme CSI ? 997 ; 1|2 n (contour), OSC 4/10/11 rgb:, XTGETTCAP/XTVERSION.
 * Departures, pinned here: DEL is Backspace, 0x08 is Ctrl+H, 0x0a is Ctrl+J (raw mode clears ICRNL), ESC P ] ^ _ X always start a
 * string, so Alt+Shift+those is only expressible with kitty flag 1; a pending ESC/ESC O/ESC [ resolves on the next byte or tk_flush
 * (no clock in the core); paste bytes are sanitised (C0 but HT LF CR, DEL, C1 -> space, bad UTF-8 -> U+FFFD) and capped.
 *
 * [golden]    one row per sequence family: exact event text, one shot, split at every byte, random chunks.
 * [stream]    random token streams (every token has a golden expectation) in random chunks equal the token concatenation.
 * [paste]     random bodies against an independent sanitiser, caps at limit-1/limit/limit+1, marker prefixes at chunk edges.
 * [vtparse]   CSI parameter tokenising equals dyna vtparse on random parameter strings (DA1 reply carrier).
 * [encode]    golden bytes per mode, size-query semantics, idempotence encode(decode(encode(e))) == encode(e) on random events.
 * [bound]     string/paste limits, 31/32 parameters, tk_new argument edges, forced allocation failure, reset/finish/flush.
 * Seeded property loops (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies every loop.
 */
#include "dyn-termkeys.h"
#include "dyn-vtparse.h"

#include "tk-model.h"

static int ngold, nprop;

static void show(const uint8_t* s, size_t n, char* o, size_t cap)
{
    size_t i, k = 0;
    for (i = 0; i < n && k + 6 < cap; i++) {
        o[k++] = "0123456789abcdef"[s[i] >> 4];
        o[k++] = "0123456789abcdef"[s[i] & 15];
        o[k++] = 32;
    }
    o[k] = 0;
}

static void check_input(const char* what, const uint8_t* s, size_t n, const tkd_t* d, const char* want, fk_rng_t* r)
{
    char* one = tk_run(s, n, d, 0, NULL);
    char hex[300];
    size_t k;
    int j;
    show(s, n < 90 ? n : 90, hex, sizeof hex);
    FK_CHECK(!strcmp(one, want), "%s\n  input: %s\n  got : %s\n  want: %s", what, hex, one, want);
    for (k = 1; k < n; k++) {
        tkb_t c;
        tk_t* t = tkd_new(d, NULL);
        memset(&c, 0, sizeof c);
        (void)tk_feed(t, s, k, tk_collect, &c);
        (void)tk_feed(t, s + k, n - k, tk_collect, &c);
        tk_finish(t, tk_collect, &c);
        tk_free(t);
        if (!c.b)
            tkb_cat(&c, "", 0);
        FK_CHECK(!strcmp(c.b, one), "%s: split at %zu\n  input: %s\n  got : %s\n  want: %s", what, k, hex, c.b, one);
        tkb_free(&c);
    }
    {
        char* b1 = tk_run(s, n, d, 1, NULL);
        FK_CHECK(!strcmp(b1, one), "%s: byte-wise\n  input: %s\n  got : %s\n  want: %s", what, hex, b1, one);
        free(b1);
    }
    for (j = 0; j < 4; j++) {
        char* rr = tk_run(s, n, d, 0, r);
        FK_CHECK(!strcmp(rr, one), "%s: random chunks\n  input: %s\n  got : %s\n  want: %s", what, hex, rr, one);
        free(rr);
    }
    free(one);
}

#define G(in, want) gold(in, sizeof(in) - 1, want, NULL, &rg)
#define GX(d, in, want) gold(in, sizeof(in) - 1, want, d, &rg)

static void gold(const char* in, size_t n, const char* want, const tkd_t* d, fk_rng_t* r)
{
    ngold++;
    check_input("golden", (const uint8_t*)in, n, d, want, r);
}

static void goldens(void)
{
    fk_rng_t rg = fk_stream("golden");
    tkd_t cpr, raw, cap16;
    memset(&cpr, 0, sizeof cpr);
    cpr.expect = TK_EXPECT_CPR;
    memset(&raw, 0, sizeof raw);
    raw.cfg.flags = TK_PASTE_RAW;
    memset(&cap16, 0, sizeof cap16);
    cap16.cfg.max_paste = 16;
    G("", "");
    G("a", "a");
    G("A", "A");
    G(" ", " ");
    G("abc", "a|b|c");
    G("\xc3\xa9", "\xc3\xa9");
    G("\xe2\x82\xac", "\xe2\x82\xac");
    G("\xf0\x9f\x98\x80", "\xf0\x9f\x98\x80");
    G("\r", "enter");
    G("\t", "tab");
    G("\x7f", "backspace");
    G("\x01", "ctrl+a");
    G("\x08", "ctrl+h");
    G("\x0a", "ctrl+j");
    G("\x1a", "ctrl+z");
    G("\x18", "ctrl+x");
    G("\x00", "ctrl+ ");
    G("\x1c", "ctrl+\\");
    G("\x1d", "ctrl+]");
    G("\x1e", "ctrl+^");
    G("\x1f", "ctrl+_");
    G("\x1b", "escape");
    G("\x1b\x1b", "alt+escape");
    G("\x1b\x1b\x1b", "alt+escape");
    G("\x1b" "a", "alt+a");
    G("\x1b" "A", "alt+A");
    G("\x1b" "1", "alt+1");
    G("\x1b\x7f", "alt+backspace");
    G("\x1b\r", "alt+enter");
    G("\x1b\t", "alt+tab");
    G("\x1b\x01", "alt+ctrl+a");
    G("\x1b\xc3\xa9", "alt+\xc3\xa9");
    G("\x1b\xf0\x9f\x98\x80", "alt+\xf0\x9f\x98\x80");
    G("\x1b\x1b" "a", "alt+a");
    G("\x1b\x1b[A", "alt+up");
    G("\x1b" "O", "alt+O");
    G("\x1b[", "alt+[");
    G("\x1b[\x01", "alt+[|ctrl+a");
    G("\x1b[\x1b" "a", "alt+[|alt+a");
    G("\x1bO\x01", "alt+O|ctrl+a");
    G("a\x1b", "a|escape");
    G("\x1b" "a\x1b", "alt+a|escape");
    G("\xff", "\xef\xbf\xbd");
    G("\xc3(", "\xef\xbf\xbd|(");
    G("\xe2\x82", "\xef\xbf\xbd");
    G("\xe2\x82" "a", "\xef\xbf\xbd|a");
    G("\xc0\x80", "\xef\xbf\xbd|\xef\xbf\xbd");
    G("\xed\xa0\x80", "\xef\xbf\xbd|\xef\xbf\xbd|\xef\xbf\xbd");
    G("\xc2\x85", "?133");
    G("\xe2\x82\x1b[A", "\xef\xbf\xbd|up");

    G("\x1b[A", "up");
    G("\x1b[B", "down");
    G("\x1b[C", "right");
    G("\x1b[D", "left");
    G("\x1b[H", "home");
    G("\x1b[F", "end");
    G("\x1b[E", "kp_begin");
    G("\x1b[P", "f1");
    G("\x1b[Q", "f2");
    G("\x1b[S", "f4");
    G("\x1b[1;5R", "ctrl+f3");
    G("\x1b[R", "f3");
    G("\x1b[Z", "shift+tab");
    G("\x1b[1;5Z", "shift+ctrl+tab");
    G("\x1b[1~", "home");
    G("\x1b[2~", "insert");
    G("\x1b[3~", "delete");
    G("\x1b[4~", "end");
    G("\x1b[5~", "page_up");
    G("\x1b[6~", "page_down");
    G("\x1b[7~", "home");
    G("\x1b[8~", "end");
    G("\x1b[11~", "f1");
    G("\x1b[12~", "f2");
    G("\x1b[13~", "f3");
    G("\x1b[14~", "f4");
    G("\x1b[15~", "f5");
    G("\x1b[17~", "f6");
    G("\x1b[18~", "f7");
    G("\x1b[19~", "f8");
    G("\x1b[20~", "f9");
    G("\x1b[21~", "f10");
    G("\x1b[23~", "f11");
    G("\x1b[24~", "f12");
    G("\x1b[25~", "f13");
    G("\x1b[26~", "f14");
    G("\x1b[28~", "f15");
    G("\x1b[29~", "menu");
    G("\x1b[31~", "f17");
    G("\x1b[34~", "f20");
    G("\x1b[30~", "unk:[ \"\\x1b[30~\"");
    G("\x1b[1;2A", "shift+up");
    G("\x1b[1;3A", "alt+up");
    G("\x1b[1;4A", "shift+alt+up");
    G("\x1b[1;5A", "ctrl+up");
    G("\x1b[1;6A", "shift+ctrl+up");
    G("\x1b[1;7A", "alt+ctrl+up");
    G("\x1b[1;8A", "shift+alt+ctrl+up");
    G("\x1b[1;9A", "super+up");
    G("\x1b[1;17A", "hyper+up");
    G("\x1b[1;33A", "meta+up");
    G("\x1b[1;65A", "caps+up");
    G("\x1b[1;129A", "num+up");
    G("\x1b[1;256A", "shift+alt+ctrl+super+hyper+meta+caps+num+up");
    G("\x1b[1;257A", "unk:[ \"\\x1b[1;257A\"");
    G("\x1b[5;1A", "unk:[ \"\\x1b[5;1A\"");
    G("\x1b[3;5~", "ctrl+delete");
    G("\x1b[15;2~", "shift+f5");
    G("\x1b[1;3Q", "alt+f2");
    G("\x1b[[A", "f1");
    G("\x1b[[E", "f5");
    G("\x1b[[F", "unk:[ \"\\x1b[[\" bad|F");
    G("\x1b[I", "focus:in");
    G("\x1b[O", "focus:out");
    G("\x1b[1I", "unk:[ \"\\x1b[1I\"");
    G("\x1bOA", "up");
    G("\x1bOB", "down");
    G("\x1bOC", "right");
    G("\x1bOD", "left");
    G("\x1bOH", "home");
    G("\x1bOF", "end");
    G("\x1bOP", "f1");
    G("\x1bOQ", "f2");
    G("\x1bOR", "f3");
    G("\x1bOS", "f4");
    G("\x1bOM", "kp_enter");
    G("\x1bOX", "kp_equal");
    G("\x1bOj", "kp_multiply");
    G("\x1bOk", "kp_add");
    G("\x1bOl", "kp_separator");
    G("\x1bOm", "kp_subtract");
    G("\x1bOn", "kp_decimal");
    G("\x1bOo", "kp_divide");
    G("\x1bOp", "kp_0");
    G("\x1bOy", "kp_9");
    G("\x1bOz", "unk:O \"\\x1bOz\"");
    G("\x1b\x1bOA", "alt+up");

    G("\x1b[<0;1;1M", "mouse:press b1 0,0");
    G("\x1b[<0;10;5m", "mouse:release b1 9,4");
    G("\x1b[<1;3;4M", "mouse:press b2 2,3");
    G("\x1b[<2;3;4M", "mouse:press b3 2,3");
    G("\x1b[<32;5;5M", "mouse:drag b1 4,4");
    G("\x1b[<34;5;5M", "mouse:drag b3 4,4");
    G("\x1b[<35;5;5M", "mouse:move b0 4,4");
    G("\x1b[<3;5;5m", "mouse:release b0 4,4");
    G("\x1b[<3;5;5M", "unk:[ \"\\x1b[<3;5;5M\" bad");
    G("\x1b[<64;1;1M", "mouse:wheel b4 0,0");
    G("\x1b[<65;1;1M", "mouse:wheel b5 0,0");
    G("\x1b[<66;1;1M", "mouse:wheel b6 0,0");
    G("\x1b[<67;1;1M", "mouse:wheel b7 0,0");
    G("\x1b[<128;1;1M", "mouse:press b8 0,0");
    G("\x1b[<129;1;1M", "mouse:press b9 0,0");
    G("\x1b[<130;1;1m", "mouse:release b10 0,0");
    G("\x1b[<131;1;1M", "mouse:press b11 0,0");
    G("\x1b[<4;1;1M", "mouse:press b1 0,0 m=1");
    G("\x1b[<8;1;1M", "mouse:press b1 0,0 m=2");
    G("\x1b[<16;1;1M", "mouse:press b1 0,0 m=4");
    G("\x1b[<28;1;1M", "mouse:press b1 0,0 m=7");
    G("\x1b[<68;1;1M", "mouse:wheel b4 0,0 m=1");
    G("\x1b[<0;0;1M", "unk:[ \"\\x1b[<0;0;1M\"");
    G("\x1b[<0;1M", "unk:[ \"\\x1b[<0;1M\"");
    G("\x1b[<0;1;1;1M", "unk:[ \"\\x1b[<0;1;1;1M\"");
    G("\x1b[<0;1;1;M", "unk:[ \"\\x1b[<0;1;1;M\"");
    G("\x1b[M !!", "mouse:press b1 0,0");
    G("\x1b[M!!!", "mouse:press b2 0,0");
    G("\x1b[M\"!!", "mouse:press b3 0,0");
    G("\x1b[M#!!", "mouse:release b0 0,0");
    G("\x1b[M`!!", "mouse:wheel b4 0,0");
    G("\x1b[M \xff\xff", "mouse:press b1 222,222");
    G("\x1b[M\x1f!!", "ctrl+_|!|!");

    G("\x1b[200~hello\x1b[201~", "paste:\"hello\"");
    G("\x1b[200~\x1b[201~", "paste:\"\"");
    G("\x1b[200~a\x01" "b\tc\nd\re\x7f" "f\x1b[201~", "paste:\"a b\\x09c\\x0ad\\x0de f\"");
    G("\x1b[200~x\x1b[Ay\x1b[201~", "paste:\"x [Ay\"");
    G("\x1b[200~\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80\x1b[201~", "paste:\"\\xc3\\xa9\\xe2\\x82\\xac\\xf0\\x9f\\x98\\x80\"");
    G("\x1b[200~\xc2\x85\xc2\x9f\xc2\xa0\x1b[201~", "paste:\"  \\xc2\\xa0\"");
    G("\x1b[200~\xff\xc3\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xe2\x82\x1b[201~", "paste:\"\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xe2\x82\x1b[2x\x1b[201~", "paste:\"\\xef\\xbf\\xbd [2x\"");
    G("\x1b[200~a\xf5\x80\x80\x80z\x1b[201~", "paste:\"a\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbdz\"");
    G("\x1b[200~\xf4\x90\x80\x80\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xed\xa0\x80\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xe0\x80\x80\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xc0\x80\xc1\xbf\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\"");
    G("\x1b[200~\xf0\x80\x80\x80\xf4\x8f\xbf\xbf\x1b[201~", "paste:\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xf4\\x8f\\xbf\\xbf\"");
    G("\x1b[200~x\x1b[201\x1b[201~", "paste:\"x [201\"");
    G("\x1b[200~x\x1b\x1b[201~", "paste:\"x \"");
    G("\x1b[200~x\x1b[201~y", "paste:\"x\"|y");
    G("\x1b[200~a\x1b[201~\x1b[200~b\x1b[201~", "paste:\"a\"|paste:\"b\"");
    G("\x1b[201~", "");
    G("\x1b[201~a", "a");
    G("\x1b[200~abc", "paste:\"abc\" unterm");
    G("\x1b[200~ab\x1b[20", "paste:\"ab [20\" unterm");
    G("\x1b[200~ab\x1b", "paste:\"ab \" unterm");
    G("\x1b[200~\xe2\x82", "paste:\"\\xef\\xbf\\xbd\" unterm");
    GX(&raw, "\x1b[200~a\x01\xff\x1b[201~", "paste:\"a\\x01\\xff\"");
    GX(&cap16, "\x1b[200~0123456789abcdef\x1b[201~", "paste:\"0123456789abcdef\"");
    GX(&cap16, "\x1b[200~0123456789abcdefg\x1b[201~", "paste:\"0123456789abcdef\" drop=1 trunc");
    GX(&cap16, "\x1b[200~0123456789abcd\xc3\xa9z\x1b[201~", "paste:\"0123456789abcd\\xc3\\xa9\" drop=1 trunc");
    GX(&cap16, "\x1b[200~0123456789abcd\xe2\x82\xacz\x1b[201~", "paste:\"0123456789abcd\" drop=4 trunc");
    GX(&cap16, "\x1b[200~0123456789abcde\xe2\x82\xac\x1b[201~", "paste:\"0123456789abcde\" drop=3 trunc");
    GX(&cap16, "\x1b[200~0123456789abcd\xc3\xa9\x1b[201~", "paste:\"0123456789abcd\\xc3\\xa9\"");

    G("\x1b[97u", "a");
    G("\x1b[97;5u", "ctrl+a");
    G("\x1b[97;2u", "shift+a");
    G("\x1b[97;1:3u", "a:rel");
    G("\x1b[97;1:2u", "a:rep");
    G("\x1b[97;5:3u", "ctrl+a:rel");
    G("\x1b[97;1:1u", "a");
    G("\x1b[97;:3u", "a:rel");
    G("\x1b[97:65;2u", "shift+a s=A");
    G("\x1b[97:65:97;2u", "shift+a s=A b=a");
    G("\x1b[97::99u", "a b=c");
    G("\x1b[97;2;65u", "shift+a t=\"A\"");
    G("\x1b[97;;97u", "a");
    G("\x1b[0;;229u", "?0 t=\"\\xc3\\xa5\"");
    G("\x1b[97;1;104:105u", "a t=\"hi\"");
    G("\x1b[97;1;1:104u", "a t=\"h\"");
    G("\x1b[27u", "escape");
    G("\x1b[13u", "enter");
    G("\x1b[9u", "tab");
    G("\x1b[127u", "backspace");
    G("\x1b[13;2u", "shift+enter");
    G("\x1b[57358u", "caps_lock");
    G("\x1b[57441;2u", "shift+left_shift");
    G("\x1b[57454u", "iso_level5_shift");
    G("\x1b[57376u", "f13");
    G("\x1b[57398u", "f35");
    G("\x1b[57399u", "kp_0");
    G("\x1b[57428u", "media_play");
    G("\x1b[1;5:3A", "ctrl+up:rel");
    G("\x1b[3;1:3~", "delete:rel");
    G("\x1b[1;1:2P", "f1:rep");
    G("\x1b[57427~", "kp_begin");
    G("\x1b[97;70u", "shift+ctrl+caps+a");
    G("\x1b[97;1:4u", "unk:[ \"\\x1b[97;1:4u\"");
    G("\x1b[97;1:3:1u", "unk:[ \"\\x1b[97;1:3:1u\"");
    G("\x1b[55296u", "unk:[ \"\\x1b[55296u\"");
    G("\x1b[1114112u", "unk:[ \"\\x1b[1114112u\"");
    G("\x1b[u", "unk:[ \"\\x1b[u\"");
    G("\x1b[;5u", "unk:[ \"\\x1b[;5u\"");
    G("\x1b[99999999999999999999;1u", "unk:[ \"\\x1b[99999999999999999999;1u\"");
    G("\x1b[27;5;97~", "ctrl+a");
    G("\x1b[27;6;65~", "shift+ctrl+A");
    G("\x1b[27;2;13~", "shift+enter");
    G("\x1b[27;5;9~", "ctrl+tab");
    G("\x1b[27;3;127~", "alt+backspace");
    G("\x1b[27;5;57358~", "unk:[ \"\\x1b[27;5;57358~\"");
    G("\x1b[27;5~", "unk:[ \"\\x1b[27;5~\"");

    G("\x1b[?62;22c", "reply:1 a=62 b=0 c=0 act=0 p=62,22");
    G("\x1b[?c", "reply:1 a=0 b=0 c=0 act=0");
    G("\x1b[>1;2;3c", "reply:2 a=1 b=2 c=3 act=0 p=1,2,3");
    G("\x1b[?2026;2$y", "reply:3 a=2026 b=2 c=0 act=1");
    G("\x1b[4;1$y", "reply:3 a=4 b=1 c=0 act=0");
    G("\x1b[?31u", "reply:4 a=31 b=0 c=0 act=0");
    G("\x1b[?u", "reply:4 a=0 b=0 c=0 act=0");
    G("\x1b[12;40R", "unk:[ \"\\x1b[12;40R\"");
    GX(&cpr, "\x1b[12;40R", "reply:5 a=12 b=40 c=0 act=0");
    GX(&cpr, "\x1b[1;5R", "reply:5 a=1 b=5 c=0 act=0");
    G("\x1b[?12;40;1R", "reply:6 a=12 b=40 c=1 act=0");
    G("\x1b[8;24;80t", "reply:7 a=24 b=80 c=0 act=0");
    G("\x1b[4;480;640t", "reply:8 a=480 b=640 c=0 act=0");
    G("\x1b[48;24;80;480;640t", "resize:24,80,640,480");
    G("\x1b[48;24;80t", "unk:[ \"\\x1b[48;24;80t\"");
    G("\x1b[48;24;80;;t", "resize:24,80,0,0");
    G("\x1b[48;24;80;0;0t", "resize:24,80,0,0");
    G("\x1b[?997;1n", "reply:9 a=1 b=0 c=0 act=0");
    G("\x1b[?997;2n", "reply:9 a=2 b=0 c=0 act=0");
    G("\x1b[?997;3n", "unk:[ \"\\x1b[?997;3n\"");
    G("\x1b]11;rgb:ffff/0000/8080\x1b\\", "reply:10 a=11 b=0 c=0 act=0 p=65535,0,32896");
    G("\x1b]10;rgb:f/0/8\x07", "reply:10 a=10 b=0 c=0 act=0 p=65535,0,34952");
    G("\x1b]12;rgb:123/456/789\x1b\\", "reply:10 a=12 b=0 c=0 act=0 p=4657,17764,30871");
    G("\x1b]4;5;rgb:00/80/ff\x1b\\", "reply:10 a=4 b=5 c=0 act=0 p=0,32896,65535");
    G("\x1b]4;256;rgb:00/80/ff\x1b\\", "unk:] \"4;256;rgb:00/80/ff\"");
    G("\x1b]11;?\x1b\\", "unk:] \"11;?\"");
    G("\x1b]11;rgb:ff/ff\x1b\\", "unk:] \"11;rgb:ff/ff\"");
    G("\x1b]11;rgb:fffff/00/00\x1b\\", "unk:] \"11;rgb:fffff/00/00\"");
    G("\x1b]0;title\x07", "unk:] \"0;title\"");
    G("\x1bP>|kitty(0.35)\x1b\\", "reply:12 a=0 b=0 c=0 act=0 d=\"kitty(0.35)\"");
    G("\x1bP1+r544e=787465726d\x1b\\", "reply:11 a=1 b=0 c=0 act=0 d=\"TN=xterm\"");
    G("\x1bP1+r436f\x1b\\", "reply:11 a=1 b=0 c=0 act=0 d=\"Co\"");
    G("\x1bP0+r\x1b\\", "reply:11 a=0 b=0 c=0 act=0");
    G("\x1bP0+r436f\x1b\\", "reply:11 a=0 b=0 c=0 act=0 d=\"Co\"");
    G("\x1bP1+rzz\x1b\\", "reply:11 a=0 b=0 c=0 act=0 bad");
    G("\x1bP1$r0m\x1b\\", "unk:P \"1$r0m\"");
    G("\x1b]5522;type=read:status=OK\x1b\\", "clip:1/1");
    G("\x1b]5522;type=read:status=DATA:mime=dGV4dC9wbGFpbg==;SGVsbG8=\x1b\\", "clip:1/2 mime=\"text/plain\" d=\"SGVsbG8=\"");
    G("\x1b]5522;type=read:status=DONE\x1b\\", "clip:1/3");
    G("\x1b]5522;type=read:status=ENOSYS\x1b\\", "clip:1/4");
    G("\x1b]5522;type=read:status=EPERM\x1b\\", "clip:1/5");
    G("\x1b]5522;type=read:status=OK:pw=c2VjcmV0:name=UGFzdGUgZXZlbnQ=;dGV4dC9wbGFpbg==\x1b\\", "clip:1/1 pw=\"secret\" d=\"dGV4dC9wbGFpbg==\"");
    G("\x1b]5522;type=read:status=DATA:mime=!!!;AA==\x1b\\", "clip:1/2 d=\"AA==\" bad");
    G("\x1b]5522;type=read:status=DATA:mime=dGV4dA==;A A=\x1b\\", "clip:1/2 mime=\"text\" d=\"A A=\" bad");
    G("\x1b]5522;type=write\x1b\\", "clip:2/0");
    G("\x1b]5522;type=wdata\x1b\\", "clip:3/0");
    G("\x1b]5522;type=bogus:status=OK\x1b\\", "clip:5/1");
    G("\x1b_Gi=1;OK\x1b\\", "unk:_ \"Gi=1;OK\"");
    G("\x1b^pm\x1b\\", "");
    G("\x1bXsos\x1b\\", "");
    G("\x1b]0;t\x1b[A", "up");
    G("\x1b]0;t\x1b" "a", "alt+a");
    G("\x1b]0;t\x18" "a", "a");
    G("\x1b]0;t\x1a" "a", "a");
    G("\x1bP1+r\x18" "a", "a");
    G("\x1b[1\x18" "a", "a");
    G("\x1b[1\x1a" "a", "a");
    G("\x1b[1\x1b" "a", "alt+a");
    G("\x1b[1\x01", "ctrl+a");
    G("\x1b[1\x7f", "backspace");
    G("\x1b[1\xc3\xa9", "\xc3\xa9");
    G("\x1b[1\xc3", "\xef\xbf\xbd");
    G("\x1b[1 q", "unk:[ \"\\x1b[1 q\"");
    G("\x1b[1  q", "unk:[ \"\\x1b[1  q\"");
    G("\x1b[1   q", "unk:[ \"\\x1b[1   q\" bad");
    G("\x1b[?1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19c", "reply:1 a=1 b=0 c=0 act=0 p=1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16");
    G("\x1b[a", "unk:[ \"\\x1b[a\"");
    G("\x1b[!p", "unk:[ \"\\x1b[!p\"");
    G("\x1b[=1u", "unk:[ \"\\x1b[=1u\"");
    G("\x1b[>1u", "unk:[ \"\\x1b[>1u\"");
    G("\x1b[1?m", "unk:[ \"\\x1b[1?m\" bad");
}

static long calls, fail_at;

static void* failing_alloc(void* p, size_t n)
{
    if (!n) {
        free(p);
        return NULL;
    }
    if (fail_at && ++calls == fail_at)
        return NULL;
    return realloc(p, n);
}

static void stream_tokens(void)
{
    fk_rng_t r = fk_stream("stream");
    unsigned long it, iters = fk_iters(400);
    size_t ntok = sizeof TOKS / sizeof TOKS[0];
    for (it = 0; it < iters; it++) {
        uint8_t* in = (uint8_t*)malloc(1 << 16);
        size_t n = 0, cnt = 1 + fk_below(&r, 40), i;
        tkb_t want;
        char* got;
        memset(&want, 0, sizeof want);
        for (i = 0; i < cnt; i++) {
            uint32_t pick = fk_below(&r, (uint32_t)ntok + 2);
            if (pick < ntok) {
                const tok_t* t = &TOKS[pick];
                memcpy(in + n, t->in, t->n);
                n += t->n;
                if (*t->want) {
                    if (want.nev++)
                        tkb_cat(&want, "|", 1);
                    tkb_cat(&want, t->want, strlen(t->want));
                }
            } else {
                uint8_t body[200], san[800];
                size_t bn = fk_below(&r, 120), sn, j;
                do {
                    for (j = 0; j < bn; j++)
                        body[j] = PASTE_ALPHA[fk_below(&r, sizeof PASTE_ALPHA)];
                } while (has_marker(body, bn));
                sn = ref_sanitize(body, bn, san);
                memcpy(in + n, "\x1b[200~", 6);
                memcpy(in + n + 6, body, bn);
                memcpy(in + n + 6 + bn, "\x1b[201~", 6);
                n += 12 + bn;
                if (want.nev++)
                    tkb_cat(&want, "|", 1);
                tkb_cat(&want, "paste:", 6);
                tkb_esc(&want, san, sn);
            }
        }
        if (!want.b)
            tkb_cat(&want, "", 0);
        got = tk_run(in, n, NULL, 0, NULL);
        FK_CHECK(!strcmp(got, want.b), "stream one-shot\n  got : %s\n  want: %s", got, want.b);
        free(got);
        got = tk_run(in, n, NULL, 0, &r);
        FK_CHECK(!strcmp(got, want.b), "stream random chunks\n  got : %s\n  want: %s", got, want.b);
        free(got);
        got = tk_run(in, n, NULL, 1, NULL);
        FK_CHECK(!strcmp(got, want.b), "stream bytewise\n  got : %s\n  want: %s", got, want.b);
        free(got);
        tkb_free(&want);
        free(in);
        nprop++;
    }
}

static void paste_props(void)
{
    fk_rng_t r = fk_stream("paste");
    unsigned long it, iters = fk_iters(1500);
    for (it = 0; it < iters; it++) {
        uint8_t body[300], san[1200], in[400];
        size_t bn = fk_below(&r, 280), sn, j, cap, dl = 0, k;
        tkd_t d;
        tkb_t want;
        char* got;
        memset(&d, 0, sizeof d);
        do {
            for (j = 0; j < bn; j++)
                body[j] = PASTE_ALPHA[fk_below(&r, sizeof PASTE_ALPHA)];
        } while (has_marker(body, bn));
        sn = ref_sanitize(body, bn, san);
        cap = TK_LIMIT_MIN + fk_below(&r, 400);
        if (fk_chance(&r, 30))
            cap = sn > TK_LIMIT_MIN ? sn - fk_below(&r, 2) + fk_below(&r, 2) : TK_LIMIT_MIN;
        if (cap < TK_LIMIT_MIN)
            cap = TK_LIMIT_MIN;
        d.cfg.max_paste = (uint32_t)cap;
        for (k = 0; k < sn;) {
            size_t cl = san[k] < 0x80 ? 1 : san[k] < 0xe0 ? 2 : san[k] < 0xf0 ? 3 : 4;
            if (dl + cl > cap)
                break;
            dl += cl;
            k += cl;
        }
        memset(&want, 0, sizeof want);
        tkb_cat(&want, "paste:", 6);
        tkb_esc(&want, san, dl);
        if (dl < sn)
            tkb_f(&want, " drop=%zu trunc", sn - dl);
        memcpy(in, "\x1b[200~", 6);
        memcpy(in + 6, body, bn);
        memcpy(in + 6 + bn, "\x1b[201~", 6);
        got = tk_run(in, bn + 12, &d, 0, NULL);
        FK_CHECK(!strcmp(got, want.b), "paste cap %zu body %zu\n  got : %s\n  want: %s", cap, bn, got, want.b);
        free(got);
        got = tk_run(in, bn + 12, &d, 0, &r);
        FK_CHECK(!strcmp(got, want.b), "paste cap %zu random chunks\n  got : %s\n  want: %s", cap, got, want.b);
        free(got);
        got = tk_run(in, bn + 12, &d, 1, NULL);
        FK_CHECK(!strcmp(got, want.b), "paste cap %zu bytewise\n  got : %s\n  want: %s", cap, got, want.b);
        free(got);
        tkb_free(&want);
        nprop++;
    }
}

typedef struct {
    int n, bad;
    int32_t p[TK_PARAMS_MAX];
    int np;
    int has;
} da_t;

static void on_da(void* ud, const tk_event_t* e)
{
    da_t* d = (da_t*)ud;
    if (e->kind == TK_REPLY && e->what == TK_R_DA1) {
        d->has = 1;
        d->np = e->np;
        memcpy(d->p, e->p, sizeof d->p);
    } else {
        d->bad++;
    }
}

typedef struct {
    int has, nparams, np;
    int32_t g[TK_PARAMS_MAX];
    int bad;
} vp_t;

static void on_vp(void* ud, const vtp_event_t* e)
{
    vp_t* v = (vp_t*)ud;
    int i;
    if (e->kind != VTP_CSI || e->final != 'c' || e->priv != '?') {
        v->bad++;
        return;
    }
    v->has = 1;
    v->np = 0;
    for (i = 0; i < e->nparams && v->np < TK_PARAMS_MAX; i++)
        if (i == 0 || !((e->colon >> i) & 1u))
            v->g[v->np++] = e->params[i] < 0 ? 0 : e->params[i];
}

static void vtparse_diff(void)
{
    fk_rng_t r = fk_stream("vtparse");
    unsigned long it, iters = fk_iters(6000);
    static const char ALPHA[] = "0123456789;;::99";
    for (it = 0; it < iters; it++) {
        uint8_t in[80];
        size_t n = 0, cnt = fk_below(&r, 31), j;
        da_t d;
        vp_t v;
        vtp_t* p = vtp_new(NULL);
        tk_t* t = tk_new(NULL);
        in[n++] = 0x1b;
        in[n++] = '[';
        in[n++] = '?';
        for (j = 0; j < cnt && n < 70; j++)
            in[n++] = (uint8_t)ALPHA[fk_below(&r, sizeof ALPHA - 1)];
        in[n++] = 'c';
        memset(&d, 0, sizeof d);
        memset(&v, 0, sizeof v);
        (void)vtp_feed(p, in, n, on_vp, &v);
        (void)tk_feed(t, in, n, on_da, &d);
        tk_finish(t, on_da, &d);
        if (v.has && !v.bad) {
            int i, same = d.has && d.np == v.np && !d.bad;
            for (i = 0; same && i < v.np; i++)
                same = d.p[i] == v.g[i];
            FK_CHECK(same, "params differ from vtparse: %.*s (tk np=%d has=%d, vtp np=%d)", (int)n - 1, (const char*)in + 1, d.np, d.has, v.np);
        }
        vtp_free(p);
        tk_free(t);
        nprop++;
    }
}

static int enc_one(const char* what, tk_event_t* e, const tk_enc_t* enc, const char* hexwant)
{
    uint8_t b[64];
    char hex[200];
    ptrdiff_t n = tk_encode_key(b, sizeof b, e, enc);
    ptrdiff_t q = tk_encode_key(NULL, 0, e, enc), sh = tk_encode_key(b, 1, e, enc);
    if (n < 0) {
        snprintf(hex, sizeof hex, "E%d", (int)n);
    } else {
        show(b, (size_t)n, hex, sizeof hex);
        if (n)
            hex[strlen(hex) - 1] = 0;
    }
    FK_CHECK(!strcmp(hex, hexwant), "encode %s: got [%s] want [%s]", what, hex, hexwant);
    FK_CHECK(q == n && sh == n, "encode %s: size query %d / short cap %d != %d", what, (int)q, (int)sh, (int)n);
    ngold++;
    return (int)n;
}

static tk_event_t K(uint32_t key, unsigned mods, int action)
{
    tk_event_t e;
    memset(&e, 0, sizeof e);
    e.kind = TK_KEY;
    e.key = key;
    e.mods = (uint16_t)mods;
    e.action = (uint8_t)action;
    return e;
}

static void encode_goldens(void)
{
    tk_enc_t leg, app, k1, k3, k7, k8, k15, k31, m1, m2, kapp;
    tk_event_t e;
    memset(&leg, 0, sizeof leg);
    app = leg;
    app.app_cursor = 1;
    kapp = leg;
    kapp.app_keypad = 1;
    k1 = leg;
    k1.kitty = TK_KITTY_DISAMBIGUATE;
    k3 = leg;
    k3.kitty = TK_KITTY_DISAMBIGUATE | TK_KITTY_EVENTS;
    k7 = leg;
    k7.kitty = 7;
    k8 = leg;
    k8.kitty = TK_KITTY_ALL_KEYS;
    k15 = leg;
    k15.kitty = 15;
    k31 = leg;
    k31.kitty = 31;
    m1 = leg;
    m1.mok = 1;
    m2 = leg;
    m2.mok = 2;
    e = K('a', 0, TK_PRESS);
    enc_one("legacy a", &e, &leg, "61");
    e = K('a', TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+a", &e, &leg, "01");
    e = K('A', TK_MOD_CTRL | TK_MOD_SHIFT, 0);
    enc_one("legacy ctrl+shift+A", &e, &leg, "01");
    e = K('a', TK_MOD_ALT, 0);
    enc_one("legacy alt+a", &e, &leg, "1b 61");
    e = K('a', TK_MOD_ALT | TK_MOD_CTRL, 0);
    enc_one("legacy alt+ctrl+a", &e, &leg, "1b 01");
    e = K('a', TK_MOD_SHIFT, 0);
    enc_one("legacy shift+a", &e, &leg, "41");
    e = K('a', TK_MOD_SUPER, 0);
    enc_one("legacy super+a", &e, &leg, "E-2");
    e = K('a', TK_MOD_HYPER, 0);
    enc_one("legacy hyper+a", &e, &leg, "E-2");
    e = K('O', TK_MOD_ALT, 0);
    enc_one("legacy alt+O", &e, &leg, "E-2");
    e = K('1', TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+1", &e, &leg, "E-2");
    e = K('2', TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+2", &e, &leg, "00");
    e = K('8', TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+8", &e, &leg, "7f");
    e = K(0xe9, 0, 0);
    enc_one("legacy e-acute", &e, &leg, "c3 a9");
    e = K('a', TK_MOD_CAPS | TK_MOD_NUM, 0);
    enc_one("legacy a+locks", &e, &leg, "61");
    e = K('a', 0, TK_RELEASE);
    enc_one("legacy release", &e, &leg, "");
    e = K(TK_KEY_ENTER, 0, 0);
    enc_one("legacy enter", &e, &leg, "0d");
    e = K(TK_KEY_ENTER, TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+enter", &e, &leg, "E-2");
    e = K(TK_KEY_TAB, TK_MOD_SHIFT, 0);
    enc_one("legacy shift+tab", &e, &leg, "1b 5b 5a");
    e = K(TK_KEY_TAB, TK_MOD_SHIFT | TK_MOD_ALT, 0);
    enc_one("legacy alt+shift+tab", &e, &leg, "1b 1b 5b 5a");
    e = K(TK_KEY_BACKSPACE, TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+backspace", &e, &leg, "08");
    e = K(TK_KEY_ESCAPE, TK_MOD_ALT, 0);
    enc_one("legacy alt+escape", &e, &leg, "1b 1b");
    e = K(TK_K_UP, 0, 0);
    enc_one("legacy up", &e, &leg, "1b 5b 41");
    enc_one("app up", &e, &app, "1b 4f 41");
    e = K(TK_K_UP, TK_MOD_CTRL, 0);
    enc_one("legacy ctrl+up", &e, &leg, "1b 5b 31 3b 35 41");
    enc_one("app ctrl+up", &e, &app, "1b 5b 31 3b 35 41");
    e = K(TK_K_F1, 0, 0);
    enc_one("legacy f1", &e, &leg, "1b 4f 50");
    e = K(TK_K_F1, TK_MOD_ALT, 0);
    enc_one("legacy alt+f1", &e, &leg, "1b 5b 31 3b 33 50");
    e = K(TK_K_F3, 0, 0);
    enc_one("legacy f3", &e, &leg, "1b 4f 52");
    e = K(TK_K_F3, TK_MOD_SHIFT, 0);
    enc_one("legacy shift+f3", &e, &leg, "1b 5b 31 33 3b 32 7e");
    e = K(TK_K_F5, 0, 0);
    enc_one("legacy f5", &e, &leg, "1b 5b 31 35 7e");
    e = K(TK_K_F16, 0, 0);
    enc_one("legacy f16", &e, &leg, "E-2");
    e = K(TK_K_DELETE, TK_MOD_SHIFT, 0);
    enc_one("legacy shift+delete", &e, &leg, "1b 5b 33 3b 32 7e");
    e = K(TK_K_KP_5, 0, 0);
    enc_one("legacy kp5", &e, &leg, "35");
    enc_one("app kp5", &e, &kapp, "1b 4f 75");
    e = K(TK_K_KP_ENTER, 0, 0);
    enc_one("legacy kp enter", &e, &leg, "0d");
    e = K(TK_K_CAPS_LOCK, 0, 0);
    enc_one("legacy caps", &e, &leg, "E-2");

    e = K('a', 0, 0);
    enc_one("k1 a", &e, &k1, "61");
    e = K('A', 0, 0);
    enc_one("k1 A", &e, &k1, "41");
    e = K('a', TK_MOD_SHIFT, 0);
    enc_one("k1 shift+a", &e, &k1, "41");
    e = K('a', TK_MOD_CTRL, 0);
    enc_one("k1 ctrl+a", &e, &k1, "1b 5b 39 37 3b 35 75");
    e = K('A', TK_MOD_CTRL, 0);
    enc_one("k1 ctrl+A", &e, &k1, "1b 5b 39 37 3b 36 75");
    e = K('a', TK_MOD_ALT, 0);
    enc_one("k1 alt+a", &e, &k1, "1b 5b 39 37 3b 33 75");
    e = K('O', TK_MOD_ALT, 0);
    enc_one("k1 alt+O", &e, &k1, "1b 5b 31 31 31 3b 34 75");
    e = K(TK_KEY_ESCAPE, 0, 0);
    enc_one("k1 escape", &e, &k1, "1b 5b 32 37 75");
    e = K(TK_KEY_ENTER, 0, 0);
    enc_one("k1 enter", &e, &k1, "0d");
    e = K(TK_KEY_ENTER, TK_MOD_SHIFT, 0);
    enc_one("k1 shift+enter", &e, &k1, "1b 5b 31 33 3b 32 75");
    e = K(TK_KEY_TAB, TK_MOD_SHIFT, 0);
    enc_one("k1 shift+tab", &e, &k1, "1b 5b 39 3b 32 75");
    e = K(TK_KEY_BACKSPACE, 0, 0);
    enc_one("k1 backspace", &e, &k1, "7f");
    e = K(TK_K_UP, 0, 0);
    enc_one("k1 up", &e, &k1, "1b 5b 41");
    e = K(TK_K_F3, 0, 0);
    enc_one("k1 f3", &e, &k1, "1b 4f 52");
    e = K(TK_K_F3, TK_MOD_CTRL, 0);
    enc_one("k1 ctrl+f3", &e, &k1, "1b 5b 31 33 3b 35 7e");
    e = K(TK_K_F13, 0, 0);
    enc_one("k1 f13", &e, &k1, "1b 5b 35 37 33 37 36 75");
    e = K(TK_K_MENU, 0, 0);
    enc_one("k1 menu", &e, &k1, "1b 5b 32 39 7e");
    e = K(TK_K_KP_BEGIN, TK_MOD_CTRL, 0);
    enc_one("k1 ctrl+kp_begin", &e, &k1, "1b 5b 31 3b 35 45");
    e = K(TK_K_KP_0, 0, 0);
    enc_one("k1 kp0", &e, &k1, "1b 5b 35 37 33 39 39 75");
    e = K(TK_K_LEFT_SHIFT, TK_MOD_SHIFT, 0);
    enc_one("k1 left_shift", &e, &k1, "1b 5b 35 37 34 34 31 3b 32 75");
    e = K('a', 0, TK_RELEASE);
    enc_one("k3 release plain", &e, &k3, "");
    e = K('a', TK_MOD_CTRL, TK_RELEASE);
    enc_one("k3 ctrl+a release", &e, &k3, "1b 5b 39 37 3b 35 3a 33 75");
    e = K('a', TK_MOD_CTRL, TK_REPEAT);
    enc_one("k3 ctrl+a repeat", &e, &k3, "1b 5b 39 37 3b 35 3a 32 75");
    e = K(TK_K_UP, 0, TK_RELEASE);
    enc_one("k3 up release", &e, &k3, "1b 5b 31 3b 31 3a 33 41");
    e = K(TK_K_DELETE, 0, TK_REPEAT);
    enc_one("k3 delete repeat", &e, &k3, "1b 5b 33 3b 31 3a 32 7e");
    e = K(TK_KEY_ESCAPE, 0, TK_RELEASE);
    enc_one("k3 escape release", &e, &k3, "1b 5b 32 37 3b 31 3a 33 75");
    e = K(TK_KEY_ENTER, 0, TK_RELEASE);
    enc_one("k3 enter release", &e, &k3, "");
    e = K('a', 0, TK_REPEAT);
    enc_one("k3 plain repeat", &e, &k3, "61");
    e = K('a', 0, 0);
    enc_one("k8 a", &e, &k8, "1b 5b 39 37 75");
    e = K('A', 0, 0);
    enc_one("k8 A", &e, &k8, "1b 5b 39 37 3b 32 75");
    e = K(TK_KEY_ENTER, 0, 0);
    enc_one("k8 enter", &e, &k8, "1b 5b 31 33 75");
    e = K('a', TK_MOD_SHIFT, 0);
    e.shifted = 'A';
    enc_one("k7 shift+a is text", &e, &k7, "41");
    enc_one("k15 shift+a alt keys", &e, &k15, "1b 5b 39 37 3a 36 35 3b 32 75");
    e.base = 'q';
    enc_one("k15 shift+a base", &e, &k15, "1b 5b 39 37 3a 36 35 3a 31 31 33 3b 32 75");
    e = K('a', 0, 0);
    e.base = 'q';
    enc_one("k7 a base only", &e, &k7, "61");
    enc_one("k15 a base only", &e, &k15, "1b 5b 39 37 3a 3a 31 31 33 75");
    e = K('a', TK_MOD_CTRL, 0);
    e.base = 'q';
    enc_one("k7 ctrl+a base only", &e, &k7, "1b 5b 39 37 3a 3a 31 31 33 3b 35 75");
    e = K('a', TK_MOD_SHIFT, 0);
    e.shifted = 'A';
    e.data = (const uint8_t*)"A";
    e.len = 1;
    enc_one("k31 shift+a text", &e, &k31, "1b 5b 39 37 3a 36 35 3b 32 3b 36 35 75");
    e = K(0, 0, 0);
    e.data = (const uint8_t*)"\xc3\xa5";
    e.len = 2;
    enc_one("k31 text only", &e, &k31, "1b 5b 30 3b 3b 32 32 39 75");
    e = K(0, 0, 0);
    enc_one("k31 key 0 no text", &e, &k31, "E-1");
    e = K(0, 0, 0);
    e.data = (const uint8_t*)"x";
    e.len = 1;
    enc_one("legacy key 0", &e, &leg, "E-1");

    e = K('a', TK_MOD_CTRL, 0);
    enc_one("m1 ctrl+a", &e, &m1, "01");
    e = K('1', TK_MOD_CTRL, 0);
    enc_one("m1 ctrl+1", &e, &m1, "1b 5b 32 37 3b 35 3b 34 39 7e");
    enc_one("m2 ctrl+1", &e, &m2, "1b 5b 32 37 3b 35 3b 34 39 7e");
    e = K('a', TK_MOD_CTRL, 0);
    enc_one("m2 ctrl+a", &e, &m2, "1b 5b 32 37 3b 35 3b 39 37 7e");
    e = K('a', TK_MOD_SHIFT, 0);
    enc_one("m2 shift+a", &e, &m2, "41");
    e = K(TK_KEY_ENTER, TK_MOD_CTRL, 0);
    enc_one("m1 ctrl+enter", &e, &m1, "1b 5b 32 37 3b 35 3b 31 33 7e");
    e = K(TK_K_UP, TK_MOD_CTRL, 0);
    enc_one("m2 ctrl+up", &e, &m2, "1b 5b 31 3b 35 41");

    e = K('a', TK_MOD_HYPER | TK_MOD_META, 0);
    enc_one("k1 hyper+meta+a", &e, &k1, "1b 5b 39 37 3b 34 39 75");
    e.mods = 0x100;
    enc_one("mods above 8 bits", &e, &leg, "E-3");
    e = K('a', 0, 9);
    enc_one("bad action", &e, &leg, "E-3");
    e = K(0xd800, 0, 0);
    enc_one("surrogate", &e, &leg, "E-1");
    e = K(TK_K_COUNT_END, 0, 0);
    enc_one("key past table", &e, &leg, "E-1");
    e = K('a', 0, 0);
    e.kind = TK_FOCUS;
    enc_one("wrong kind", &e, &leg, "E-3");
    {
        tk_enc_t bad = leg;
        bad.kitty = 32;
        e = K('a', 0, 0);
        enc_one("kitty above 31", &e, &bad, "E-3");
        bad = leg;
        bad.mok = 3;
        enc_one("mok 3", &e, &bad, "E-3");
    }
}

static void other_encoders(void)
{
    uint8_t b[64];
    tk_event_t m;
    ptrdiff_t n;
    struct {
        int action, button, a, bb;
        unsigned mods;
        const char* want;
    } MS[] = {
        { TK_MOUSE_PRESS, 1, 0, 0, 0, "\x1b[<0;1;1M" },
        { TK_MOUSE_RELEASE, 1, 9, 4, 0, "\x1b[<0;10;5m" },
        { TK_MOUSE_PRESS, 3, 2, 3, TK_MOD_CTRL, "\x1b[<18;3;4M" },
        { TK_MOUSE_DRAG, 1, 4, 4, 0, "\x1b[<32;5;5M" },
        { TK_MOUSE_MOVE, 0, 4, 4, TK_MOD_SHIFT | TK_MOD_ALT, "\x1b[<47;5;5M" },
        { TK_MOUSE_WHEEL, 5, 0, 0, 0, "\x1b[<65;1;1M" },
        { TK_MOUSE_PRESS, 8, 0, 0, 0, "\x1b[<128;1;1M" },
        { TK_MOUSE_PRESS, 11, 65534, 65534, 0, "\x1b[<131;65535;65535M" },
        { TK_MOUSE_RELEASE, 0, 1, 1, 0, "\x1b[<3;2;2m" },
    };
    size_t i;
    for (i = 0; i < sizeof MS / sizeof MS[0]; i++) {
        tkb_t c, d;
        memset(&m, 0, sizeof m);
        m.kind = TK_MOUSE;
        m.action = (uint8_t)MS[i].action;
        m.button = (uint8_t)MS[i].button;
        m.a = MS[i].a;
        m.b = MS[i].bb;
        m.mods = (uint16_t)MS[i].mods;
        n = tk_encode_mouse(b, sizeof b, &m);
        FK_CHECK(n == (ptrdiff_t)strlen(MS[i].want) && !memcmp(b, MS[i].want, (size_t)n), "mouse encode %zu", i);
        memset(&c, 0, sizeof c);
        memset(&d, 0, sizeof d);
        tkb_event(&c, &m);
        {
            char* got = tk_run(b, (size_t)n, NULL, 0, NULL);
            FK_CHECK(!strcmp(got, c.b), "mouse round trip %zu: %s vs %s", i, got, c.b);
            free(got);
        }
        tkb_free(&c);
        ngold++;
    }
    memset(&m, 0, sizeof m);
    m.kind = TK_MOUSE;
    m.action = TK_MOUSE_PRESS;
    m.button = 1;
    m.a = 65535;
    FK_CHECK(tk_encode_mouse(b, sizeof b, &m) == TK_E_RANGE, "mouse x max+1");
    m.a = -1;
    FK_CHECK(tk_encode_mouse(b, sizeof b, &m) == TK_E_RANGE, "mouse x -1");
    m.a = 0;
    m.button = 0;
    FK_CHECK(tk_encode_mouse(b, sizeof b, &m) == TK_E_RANGE, "press without button");
    m.button = 12;
    FK_CHECK(tk_encode_mouse(b, sizeof b, &m) == TK_E_RANGE, "button 12");
    m.action = TK_MOUSE_MOVE;
    m.button = 1;
    FK_CHECK(tk_encode_mouse(b, sizeof b, &m) == TK_E_RANGE, "move with button");
    FK_CHECK(tk_encode_mouse(b, sizeof b, NULL) == TK_E_INVAL, "mouse NULL");
    n = tk_encode_focus(b, sizeof b, 1);
    FK_CHECK(n == 3 && !memcmp(b, "\x1b[I", 3), "focus in");
    n = tk_encode_focus(b, sizeof b, 0);
    FK_CHECK(n == 3 && !memcmp(b, "\x1b[O", 3), "focus out");
    n = tk_encode_resize(b, sizeof b, 24, 80, 640, 480);
    FK_CHECK(n == 19 && !memcmp(b, "\x1b[48;24;80;480;640t", 19), "resize");
    FK_CHECK(tk_encode_resize(b, sizeof b, -1, 80, 0, 0) == TK_E_RANGE, "resize -1");
    FK_CHECK(tk_encode_resize(b, sizeof b, 65536, 80, 0, 0) == TK_E_RANGE, "resize rows max+1");
    n = tk_encode_paste(b, sizeof b, (const uint8_t*)"a\x1b" "b\x01\tc", 6);
    FK_CHECK(n == 6 + 6 + 6 && !memcmp(b, "\x1b[200~a b \tc\x1b[201~", (size_t)n), "paste encode");
    FK_CHECK(tk_encode_paste(NULL, 0, (const uint8_t*)"ab", 2) == 14, "paste size query");
    FK_CHECK(tk_encode_paste(b, sizeof b, NULL, 1) == TK_E_INVAL, "paste NULL data");
    FK_CHECK(tk_encode_paste(b, sizeof b, NULL, 0) == 12, "paste empty");
    ngold += 12;
}

static void idempotence(void)
{
    fk_rng_t r = fk_stream("idem");
    unsigned long it, iters = fk_iters(60000);
    long skipped = 0, tested = 0;
    for (it = 0; it < iters; it++) {
        tk_event_t e;
        uint8_t tb[16], b[256];
        tk_enc_t enc;
        ptrdiff_t n;
        re_t re;
        tk_t* t;
        gen_event(&r, &e, tb);
        memset(&enc, 0, sizeof enc);
        enc.kitty = fk_chance(&r, 50) ? fk_below(&r, 32) : 0;
        enc.mok = fk_below(&r, 3);
        enc.app_cursor = (int)fk_below(&r, 2);
        enc.app_keypad = (int)fk_below(&r, 2);
        n = tk_encode_key(b, sizeof b, &e, &enc);
        if (n <= 0) {
            skipped++;
            continue;
        }
        memset(&re, 0, sizeof re);
        re.enc = enc;
        re.ok = 1;
        t = tk_new(NULL);
        (void)tk_feed(t, b, (size_t)n, on_re, &re);
        tk_finish(t, on_re, &re);
        tk_free(t);
        {
            char hex[400], hex2[400];
            show(b, (size_t)n, hex, sizeof hex);
            show(re.buf, re.n, hex2, sizeof hex2);
            FK_CHECK(re.ok && re.n == (size_t)n && !memcmp(re.buf, b, re.n), "idempotence: key %u mods %u act %d kitty %u mok %u: bytes [%s] re-encoded [%s] ok=%d", e.key, e.mods, e.action, enc.kitty, enc.mok, hex, hex2, re.ok);
        }
        tested++;
        nprop++;
    }
    printf("  idempotence: %ld encoded and re-checked, %ld unrepresentable or silent\n", tested, skipped);
}

static void names(void)
{
    uint32_t k, c;
    char b[8], b2[8];
    for (c = 0x20; c < 0x3000; c++) {
        const char* nm = tk_key_name(c, b);
        if (c == 0x7f) {
            FK_CHECK(nm && tk_key_from_name(nm, strlen(nm)) == c, "backspace name");
            continue;
        }
        if ((c >= 0x80 && c <= 0x9f) || !nm) {
            FK_CHECK((c >= 0x80 && c <= 0x9f) && !nm, "name of %u", c);
            FK_CHECK(!(nm && tk_key_from_name(nm, strlen(nm))), "name of non-key %u", c);
            continue;
        }
        FK_CHECK(tk_key_from_name(nm, strlen(nm)) == c, "round trip of code point %u", c);
    }
    for (c = 0x10000; c < 0x110000; c += 977) {
        const char* nm = tk_key_name(c, b);
        FK_CHECK(nm && tk_key_from_name(nm, strlen(nm)) == c, "round trip of astral %u", c);
    }
    for (k = TK_KEY_BASE; k < TK_K_COUNT_END; k++) {
        const char* nm = tk_key_name(k, b);
        uint32_t j;
        FK_CHECK(nm && tk_key_from_name(nm, strlen(nm)) == k, "round trip of functional %u", k);
        for (j = k + 1; nm && j < TK_K_COUNT_END; j++)
            FK_CHECK(strcmp(nm, tk_key_name(j, b2)), "duplicate name %s", nm);
    }
    FK_CHECK(!tk_key_name(TK_K_COUNT_END, b), "past the table");
    FK_CHECK(!tk_key_name(0xd800, b), "surrogate");
    FK_CHECK(!tk_key_name(0x1f, b), "C0");
    FK_CHECK(!tk_key_name(0x85, b), "C1");
    FK_CHECK(tk_key_from_name("enter", 5) == TK_KEY_ENTER && tk_key_from_name("escape", 6) == TK_KEY_ESCAPE && tk_key_from_name("tab", 3) == TK_KEY_TAB && tk_key_from_name("backspace", 9) == TK_KEY_BACKSPACE, "named C0 keys");
    FK_CHECK(!tk_key_from_name("", 0) && !tk_key_from_name(NULL, 3) && !tk_key_from_name("ab", 2) && !tk_key_from_name("\xff", 1) && !tk_key_from_name("\xc3", 1) && !tk_key_from_name("\x01", 1) && !tk_key_from_name("f36", 3) && !tk_key_from_name("kp_", 3) && !tk_key_from_name("\xc3\xa9\xc3\xa9", 4) && !tk_key_from_name("\xed\xa0\x80", 3) && !tk_key_from_name("\xc0\x80", 2), "bad names");
    FK_CHECK(!strcmp(tk_key_name(' ', b), " "), "space");
    ngold += 4;
}

static int ev_checks, ev_fail;

static void on_inv(void* ud, const tk_event_t* e)
{
    size_t cap = *(size_t*)ud;
    ev_checks++;
    if (e->len && !e->data)
        ev_fail++;
    if (e->np > TK_PARAMS_MAX)
        ev_fail++;
    if (e->kind == TK_KEY) {
        if (e->mods > 0xff || e->action < TK_PRESS || e->action > TK_RELEASE || e->len > TK_TEXT_MAX)
            ev_fail++;
        if (e->key >= TK_K_COUNT_END || (e->key < TK_KEY_BASE && e->key > 0x10ffff))
            ev_fail++;
    } else if (e->kind == TK_MOUSE) {
        if (e->a < 0 || e->b < 0 || e->button > 11 || e->action < TK_MOUSE_PRESS || e->action > TK_MOUSE_WHEEL)
            ev_fail++;
    } else if (e->kind == TK_PASTE) {
        if (e->len > cap)
            ev_fail++;
    } else if (e->kind == TK_UNKNOWN) {
        if (e->len > (e->what == '[' || e->what == 'O' ? TK_RAW_MAX : (size_t)TK_STR_DEFAULT))
            ev_fail++;
    } else if (e->kind < TK_KEY || e->kind > TK_OVERFLOW) {
        ev_fail++;
    }
}

static void soup(void)
{
    fk_rng_t r = fk_stream("soup");
    unsigned long it, iters = fk_iters(3000);
    static const char* const ALPHAS[] = { "\x1b[]OP_^X;:<>?=0123456789~ABCDHFMmcRtuyIZ$ !\"", "\x1b\x18\x1a\x07 a\x7f\x01\xc3\xa9\xff\xe2\x82[200~201~;", "\x1b[<\x1b]\x1bP\x1b\\0123456789;:rgb/mime=type" };
    for (it = 0; it < iters; it++) {
        uint8_t in[600];
        size_t n = fk_below(&r, 580), i, cap = 64;
        tk_cfg_t cfg;
        tk_t* t;
        const char* al = ALPHAS[fk_below(&r, 3)];
        size_t alen = strlen(al);
        memset(&cfg, 0, sizeof cfg);
        cfg.max_paste = 64;
        for (i = 0; i < n; i++)
            in[i] = fk_chance(&r, 15) ? (uint8_t)fk_next(&r) : (uint8_t)al[fk_below(&r, (uint32_t)alen)];
        t = tk_new(&cfg);
        for (i = 0; i < n;) {
            size_t k = fk_split(&r, n - i);
            (void)tk_feed(t, in + i, k, on_inv, &cap);
            if (fk_chance(&r, 5))
                tk_flush(t, on_inv, &cap);
            i += k;
        }
        tk_finish(t, on_inv, &cap);
        tk_free(t);
        nprop++;
    }
    FK_CHECK(ev_fail == 0, "event invariants broken %d times in %d events", ev_fail, ev_checks);
}

static void bounds(void)
{
    tk_cfg_t c;
    tkd_t d;
    char want[200], in[200];
    size_t L;
    char* got;
    tk_t* t;
    memset(&c, 0, sizeof c);
    c.max_str = 15;
    FK_CHECK(!tk_new(&c), "max_str 15");
    c.max_str = 16;
    t = tk_new(&c);
    FK_CHECK(t != NULL, "max_str 16");
    tk_free(t);
    c.max_str = TK_LIMIT_MAX;
    t = tk_new(&c);
    FK_CHECK(t != NULL, "max_str max");
    tk_free(t);
    c.max_str = TK_LIMIT_MAX + 1;
    FK_CHECK(!tk_new(&c), "max_str max+1");
    memset(&c, 0, sizeof c);
    c.max_paste = 15;
    FK_CHECK(!tk_new(&c), "max_paste 15");
    c.max_paste = TK_LIMIT_MAX + 1;
    FK_CHECK(!tk_new(&c), "max_paste max+1");
    memset(&c, 0, sizeof c);
    c.flags = 2;
    FK_CHECK(!tk_new(&c), "unknown flag");
    tk_free(NULL);
    memset(&d, 0, sizeof d);
    d.cfg.max_str = 16;
    for (L = 14; L <= 18; L++) {
        const char kinds[3] = { ']', 'P', '_' };
        int ki;
        for (ki = 0; ki < 3; ki++) {
            size_t pre = ki == 0 ? 0 : 0, i;
            int n = 0;
            (void)pre;
            in[n++] = 0x1b;
            in[n++] = kinds[ki];
            for (i = 0; i < L; i++)
                in[n++] = ki == 0 && i == 0 ? '0' : ki == 0 && i == 1 ? ';' : 'x';
            if (ki == 0) {
                in[n++] = 0x07;
            } else {
                in[n++] = 0x1b;
                in[n++] = '\\';
            }
            in[n++] = 'k';
            if (L <= 16)
                snprintf(want, sizeof want, "unk:%c \"%.*s\"|k", kinds[ki], (int)L, ki == 0 ? "0;xxxxxxxxxxxxxxxxxxx" : "xxxxxxxxxxxxxxxxxxx");
            else
                snprintf(want, sizeof want, "ovf:%c|k", kinds[ki]);
            if (ki == 1 && L <= 16) {
                snprintf(want, sizeof want, "unk:P \"%.*s\"|k", (int)L, "xxxxxxxxxxxxxxxxxxx");
            }
            got = tk_run((const uint8_t*)in, (size_t)n, &d, 0, NULL);
            FK_CHECK(!strcmp(got, want), "string limit %zu kind %c\n  got : %s\n  want: %s", L, kinds[ki], got, want);
            free(got);
            ngold++;
        }
    }
    {
        tk_cfg_t cfg;
        uint8_t big[2000];
        tkb_t cb;
        memset(&cfg, 0, sizeof cfg);
        memcpy(big, "\x1b[200~", 6);
        memset(big + 6, 'a', 1000);
        memcpy(big + 1006, "\x1b[201~", 6);
        calls = 0;
        fail_at = 1;
        cfg.alloc = failing_alloc;
        t = tk_new(&cfg);
        FK_CHECK(!t, "alloc failure in tk_new");
        fail_at = 2;
        calls = 0;
        t = tk_new(&cfg);
        memset(&cb, 0, sizeof cb);
        FK_CHECK(t && tk_feed(t, big, 1012, tk_collect, &cb) == -1, "paste buffer alloc failure reports -1");
        FK_CHECK(cb.b && strstr(cb.b, "trunc"), "alloc failure marks the paste truncated: %s", cb.b ? cb.b : "(null)");
        FK_CHECK(tk_feed(t, (const uint8_t*)"a", 1, tk_collect, &cb) == 0, "decoder usable after allocation failure");
        tk_free(t);
        tkb_free(&cb);
        fail_at = 0;
        memcpy(big, "\x1b]0;", 4);
        memset(big + 4, 'z', 500);
        big[504] = 7;
        fail_at = 2;
        calls = 0;
        t = tk_new(&cfg);
        memset(&cb, 0, sizeof cb);
        FK_CHECK(t && tk_feed(t, big, 505, tk_collect, &cb) == -1, "string buffer alloc failure reports -1");
        FK_CHECK(cb.b && !strcmp(cb.b, "ovf:]"), "alloc failure in a string is one overflow: %s", cb.b ? cb.b : "(null)");
        tk_free(t);
        tkb_free(&cb);
        fail_at = 0;
    }
    {
        tkb_t cb;
        t = tk_new(NULL);
        memset(&cb, 0, sizeof cb);
        (void)tk_feed(t, (const uint8_t*)"\x1b[1", 3, tk_collect, &cb);
        tk_reset(t);
        (void)tk_feed(t, (const uint8_t*)"a", 1, tk_collect, &cb);
        FK_CHECK(cb.b && !strcmp(cb.b, "a"), "reset drops a partial sequence: %s", cb.b ? cb.b : "(null)");
        tkb_free(&cb);
        memset(&cb, 0, sizeof cb);
        (void)tk_feed(t, (const uint8_t*)"\x1b[200~xy", 8, tk_collect, &cb);
        tk_reset(t);
        (void)tk_feed(t, (const uint8_t*)"b\xe2\x82", 3, tk_collect, &cb);
        tk_reset(t);
        (void)tk_feed(t, (const uint8_t*)"c", 1, tk_collect, &cb);
        tk_finish(t, tk_collect, &cb);
        FK_CHECK(cb.b && !strcmp(cb.b, "b|c"), "reset drops a paste and UTF-8 prefix: %s", cb.b ? cb.b : "(null)");
        tkb_free(&cb);
        memset(&cb, 0, sizeof cb);
        (void)tk_feed(t, (const uint8_t*)"\x1b", 1, tk_collect, &cb);
        FK_CHECK(!cb.b, "a pending ESC emits nothing before flush");
        tk_flush(t, tk_collect, &cb);
        tk_flush(t, tk_collect, &cb);
        (void)tk_feed(t, (const uint8_t*)"\x1b[1", 3, tk_collect, &cb);
        tk_flush(t, tk_collect, &cb);
        (void)tk_feed(t, (const uint8_t*)";5A", 3, tk_collect, &cb);
        FK_CHECK(cb.b && !strcmp(cb.b, "escape|ctrl+up"), "flush: lone ESC only; partial CSI waits: %s", cb.b ? cb.b : "(null)");
        tkb_free(&cb);
        memset(&cb, 0, sizeof cb);
        (void)tk_feed(t, (const uint8_t*)"\x1b[200~ab", 8, tk_collect, &cb);
        tk_flush(t, tk_collect, &cb);
        (void)tk_feed(t, (const uint8_t*)"c\x1b[201~", 7, tk_collect, &cb);
        FK_CHECK(cb.b && !strcmp(cb.b, "paste:\"abc\""), "flush does not end a paste: %s", cb.b ? cb.b : "(null)");
        tkb_free(&cb);
        tk_free(t);
    }
    {
        int np;
        for (np = 29; np <= 34; np++) {
            uint8_t pin[128];
            size_t pn = 0;
            int i;
            char* g2;
            pin[pn++] = 0x1b;
            pin[pn++] = '[';
            for (i = 0; i < np; i++) {
                pin[pn++] = '1';
                pin[pn++] = i + 1 < np ? ';' : 'A';
            }
            g2 = tk_run(pin, pn, NULL, 0, NULL);
            FK_CHECK(!strncmp(g2, "unk:[ ", 6) && (strstr(g2, " bad") != NULL) == (np >= 33), "%d parameters: %s", np, g2);
            free(g2);
            ngold++;
        }
    }
    ngold += 12;
}

static void big_stream(void)
{
    size_t total = (size_t)fk_iters(1) * (8u << 20), n = 0, i;
    uint8_t* blk = (uint8_t*)malloc(1 << 20);
    fk_rng_t r = fk_stream("big");
    tk_t* t = tk_new(NULL);
    size_t cnt = 0;
    size_t cap = 1 << 20;
    ev_fail = 0;
    ev_checks = 0;
    for (n = 0; n < total; n += (1 << 20)) {
        size_t m = 0;
        while (m + 64 < (1u << 20)) {
            const tok_t* tk = &TOKS[fk_below(&r, sizeof TOKS / sizeof TOKS[0])];
            memcpy(blk + m, tk->in, tk->n);
            m += tk->n;
        }
        for (i = 0; i < m;) {
            size_t k = fk_split(&r, m - i);
            (void)tk_feed(t, blk + i, k, on_inv, &cap);
            i += k;
        }
        cnt += m;
    }
    tk_finish(t, on_inv, &cap);
    tk_free(t);
    free(blk);
    FK_CHECK(ev_fail == 0, "big stream invariants: %d", ev_fail);
    printf("  big stream: %zu bytes, %d events\n", cnt, ev_checks);
}

int main(void)
{
    fk_init("test_tkk_core");
    goldens();
    encode_goldens();
    other_encoders();
    names();
    bounds();
    if (fk_only("stream"))
        stream_tokens();
    if (fk_only("paste"))
        paste_props();
    if (fk_only("vtparse"))
        vtparse_diff();
    if (fk_only("idem"))
        idempotence();
    if (fk_only("soup"))
        soup();
    if (fk_only("big"))
        big_stream();
    printf("test_tkk_core: %d goldens, %d property cases\n", ngold, nprop);
    return fk_done("test_tkk_core");
}
