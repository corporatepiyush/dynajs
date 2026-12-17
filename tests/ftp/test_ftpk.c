/*
 * test_ftpk.c -- src/core/ftpk, the JS-free FTP protocol kernel (F1): IAC-aware streaming line lexer, command
 * parser and verb table, reply formatter, PORT/EPRT/PASV/EPSV parse+format, chroot-safe virtual path resolver,
 * MLSx facts, LIST lines, time-val, REST, TYPE A conversion. Pure C17, no I/O, no engine.
 * Oracles: RFC 959 4.2 multi-line reply example, RFC 959 Telnet rules (IAC IAC, option negotiation and IP/DM
 * stripped, CR NUL is a bare CR, bare LF refused), RFC 2428 EPRT/EPSV examples, RFC 3659 time-val and facts,
 * RFC 2640 UTF-8 (overlong and surrogate encodings refused).
 * Contract notes (no comments in src): the lexer is chunk-invariant; a line over cap is ELONG and the rest of it is
 * skipped; path results are absolute, normalized, never contain "." or ".." segments; ".." above root is EESCAPE.
 * Seeded: DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales. [fuzz] both src/fuzz/fuzz_ftpk_* harnesses (lexer vs a
 * whole-buffer reference model, chunked == one-shot, reply re-lex, TYPE A in(out(x)) == in(x), address round trips,
 * path resolver vs a component-stack model, idempotence, time-val round trip) over the vectors, random bytes and
 * mutations of the vectors.
 */
#include "dyn-ftpk.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LLVMFuzzerTestOneInput fz_cmd_one
#include "../../src/fuzz/fuzz_ftpk_cmd.c"
#undef LLVMFuzzerTestOneInput
#define LLVMFuzzerTestOneInput fz_path_one
#define fz_die fz_die_path
#include "../../src/fuzz/fuzz_ftpk_path.c"
#undef LLVMFuzzerTestOneInput
#undef fz_die
#define LLVMFuzzerTestOneInput fz_reply_one
#define fz_die fz_die_reply
#include "../../src/fuzz/fuzz_ftpk_reply.c"
#undef LLVMFuzzerTestOneInput
#undef fz_die

typedef struct {
    int rc;
    const char* s;
    size_t n;
} want_t;

static void lex_case(const char* name, const char* in, size_t n, size_t cap, const want_t* w, int nw)
{
    uint8_t buf[256];
    ftpk_lex_t lx;
    size_t step, pos, used;
    for (step = 1; step <= n; step = step < 4 ? step + 1 : n) {
        int got = 0;
        ftpk_lex_init(&lx, buf, cap);
        for (pos = 0; pos < n;) {
            size_t take = step > n - pos ? n - pos : step, off = 0;
            while (off < take) {
                int rc = ftpk_lex_feed(&lx, (const uint8_t*)in + pos + off, take - off, &used);
                off += used;
                if (rc == FTPK_NEED)
                    break;
                FK_CHECK(got < nw, "%s step %zu: extra line rc=%d", name, step, rc);
                if (got < nw) {
                    FK_CHECK(rc == w[got].rc, "%s step %zu line %d: rc %d want %d", name, step, got, rc, w[got].rc);
                    if (rc != FTPK_ELONG)
                        FK_CHECK(lx.n == w[got].n && !memcmp(lx.line, w[got].s, lx.n), "%s step %zu line %d bytes", name, step, got);
                }
                got++;
            }
            pos += take;
        }
        FK_CHECK(got == nw, "%s step %zu: %d lines want %d", name, step, got, nw);
        if (step == n)
            break;
    }
}

static void test_lexer(void)
{
    static const want_t w1[] = { { FTPK_OK, "USER anonymous", 14 }, { FTPK_OK, "PASS x", 6 } };
    static const want_t w2[] = { { FTPK_EBAD, "NOOP", 4 }, { FTPK_OK, "PWD", 3 } };
    static const want_t w3[] = { { FTPK_OK, "NO\xFFOP", 5 } };
    static const want_t w4[] = { { FTPK_OK, "ABOR", 4 } };
    static const want_t w5[] = { { FTPK_OK, "USER", 4 } };
    static const want_t w6[] = { { FTPK_OK, "A\rB", 3 } };
    static const want_t w7[] = { { FTPK_EBAD, "AB", 2 }, { FTPK_OK, "C", 1 } };
    static const want_t w8[] = { { FTPK_ELONG, "", 0 }, { FTPK_OK, "QUIT", 4 } };
    static const want_t w9[] = { { FTPK_OK, "", 0 }, { FTPK_OK, "X", 1 } };
    lex_case("two lines", "USER anonymous\r\nPASS x\r\n", 24, 64, w1, 2);
    lex_case("bare LF refused", "NOOP\nPWD\r\n", 10, 64, w2, 2);
    lex_case("IAC IAC is 0xFF", "NO\xFF\xFFOP\r\n", 8, 64, w3, 1);
    lex_case("IAC IP IAC DM before ABOR", "\xFF\xF4\xFF\xF2" "ABOR\r\n", 10, 64, w4, 1);
    lex_case("option negotiation and SB stripped", "\xFF\xFB\x01U\xFF\xFA\x18\x01\xFF\xFF\r\n\xFF\xF0SER\r\n", 19, 64, w5, 1);
    lex_case("CR NUL is a bare CR", "A\r\0B\r\n", 6, 64, w6, 1);
    lex_case("CR followed by other refused", "A\rB\r\nC\r\n", 8, 64, w7, 2);
    lex_case("over-long line then resync", "0123456789ABCDEF0\r\nQUIT\r\n", 25, 16, w8, 2);
    lex_case("empty line", "\r\nX\r\n", 5, 4, w9, 2);
}

static void test_parse(void)
{
    ftpk_cmd_t c;
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"user x y", 8, &c) == FTPK_OK && c.verb == FTPK_V_USER && c.argn == 3 && !memcmp(c.arg, "x y", 3), "user lower case");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"XpWd", 4, &c) == FTPK_OK && c.verb == FTPK_V_XPWD && !c.has_arg, "XPWD");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"PWD ", 4, &c) == FTPK_OK && c.verb == FTPK_V_PWD && c.has_arg && c.argn == 0, "empty arg");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"RE TR", 5, &c) == FTPK_OK && c.verb == FTPK_V_UNKNOWN && !strcmp(c.name, "RE"), "unknown verb");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"ABCDE", 5, &c) == FTPK_EBAD, "5-letter verb");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"US3R", 4, &c) == FTPK_EBAD, "digit in verb");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"", 0, &c) == FTPK_EBAD, "empty line");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)" USER", 5, &c) == FTPK_EBAD, "leading space");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"STOR a\x01" "b", 8, &c) == FTPK_EBAD, "control byte");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"STOR a\x7f", 7, &c) == FTPK_EBAD, "DEL byte");
    FK_CHECK(ftpk_cmd_parse((const uint8_t*)"STOR \xc3\xa9", 7, &c) == FTPK_OK && c.argn == 2, "UTF-8 argument");
    FK_CHECK(ftpk_verb_lookup("MLSD", 4) == FTPK_V_MLSD && ftpk_verb_lookup("EPSV", 4) == FTPK_V_EPSV && ftpk_verb_lookup("PBSZ", 4) == FTPK_V_PBSZ, "verb table");
    FK_CHECK((ftpk_verb_flags(FTPK_V_AUTH) & FTPK_VF_PRELOGIN) && !(ftpk_verb_flags(FTPK_V_RETR) & FTPK_VF_PRELOGIN), "prelogin flags");
}

static void test_addr(void)
{
    ftpk_addr_t a;
    char t[128];
    uint16_t p = 0;
    size_t k;
    FK_CHECK(ftpk_port_parse((const uint8_t*)"127,0,0,1,4,1", 13, &a) == FTPK_OK && a.fam == 4 && a.ip[0] == 127 && a.ip[3] == 1 && a.port == 1025, "PORT");
    FK_CHECK(ftpk_port_parse((const uint8_t*)"256,0,0,1,1,1", 13, &a) == FTPK_EBAD, "PORT octet 256");
    FK_CHECK(ftpk_port_parse((const uint8_t*)"1,2,3,4,5", 9, &a) == FTPK_EBAD, "PORT 5 fields");
    FK_CHECK(ftpk_port_parse((const uint8_t*)"1,2,3,4,5,6,", 12, &a) == FTPK_EBAD, "PORT trailing comma");
    FK_CHECK(ftpk_port_parse((const uint8_t*)" 1,2,3,4,5,6", 12, &a) == FTPK_EBAD, "PORT leading space");
    FK_CHECK(ftpk_port_parse((const uint8_t*)"0001,2,3,4,5,6", 14, &a) == FTPK_EBAD, "PORT 4 digits");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|1|132.235.1.2|6275|", 20, &a) == FTPK_OK && a.fam == 4 && a.ip[0] == 132 && a.ip[3] == 2 && a.port == 6275, "RFC 2428 EPRT v4");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|2|1080::8:800:200C:417A|5282|", 30, &a) == FTPK_OK && a.fam == 6 && a.ip[0] == 0x10 && a.ip[1] == 0x80 && a.ip[15] == 0x7A && a.port == 5282, "RFC 2428 EPRT v6");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"!2!::1!21!", 10, &a) == FTPK_OK && a.fam == 6 && a.ip[15] == 1, "EPRT other delimiter");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|3|1.2.3.4|21|", 14, &a) == FTPK_ERANGE, "EPRT unknown protocol");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|1|::1|21|", 10, &a) == FTPK_EBAD, "EPRT family mismatch");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|1|1.2.3.4|0|", 13, &a) == FTPK_EBAD, "EPRT port 0");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|1|1.2.3.4|65536|", 17, &a) == FTPK_EBAD, "EPRT port 65536");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|1|1.2.3.4|21", 13, &a) == FTPK_EBAD, "EPRT unterminated");
    FK_CHECK(ftpk_eprt_parse((const uint8_t*)"|2|fe80::1%en0|21|", 18, &a) == FTPK_EBAD, "EPRT zone id");
    FK_CHECK(ftpk_epsv_arg((const uint8_t*)"", 0) == 0 && ftpk_epsv_arg((const uint8_t*)"ALL", 3) == 3 && ftpk_epsv_arg((const uint8_t*)"all", 3) == 3, "EPSV ALL");
    FK_CHECK(ftpk_epsv_arg((const uint8_t*)"2", 1) == 2 && ftpk_epsv_arg((const uint8_t*)"9", 1) == FTPK_ERANGE && ftpk_epsv_arg((const uint8_t*)"x", 1) == FTPK_EBAD, "EPSV proto");
    k = ftpk_epsv_format(t, sizeof t, 6446);
    FK_CHECK(k && !strcmp(t, "229 Entering Extended Passive Mode (|||6446|)\r\n"), "RFC 2428 EPSV reply");
    FK_CHECK(ftpk_epsv_parse((const uint8_t*)t, k, &p) == FTPK_OK && p == 6446, "EPSV parse");
    FK_CHECK(ftpk_pasv_parse((const uint8_t*)"227 Entering Passive Mode (192,168,1,2,19,137).", 47, &a) == FTPK_OK && a.ip[0] == 192 && a.port == 19 * 256 + 137, "PASV parse");
    FK_CHECK(ftpk_pasv_parse((const uint8_t*)"227 =1,2,3,4,0,21", 17, &a) == FTPK_OK && a.port == 21, "PASV without parens");
    a.fam = 6;
    memset(a.ip, 0, 16);
    a.ip[15] = 1;
    a.port = 21;
    k = ftpk_eprt_format(t, sizeof t, &a);
    FK_CHECK(k && !strcmp(t, "|2|::1|21|"), "EPRT format v6");
}

static void path_ok(const char* cwd, const char* arg, const char* want)
{
    char out[FTPK_PATH_MAX];
    size_t n = 0;
    int rc = ftpk_path_resolve(cwd, strlen(cwd), (const uint8_t*)arg, strlen(arg), out, sizeof out, &n);
    FK_CHECK(rc == FTPK_OK && n == strlen(want) && !strcmp(out, want), "resolve %s + %s: rc %d got %s want %s", cwd, arg, rc, rc ? "-" : out, want);
}

static void path_bad(const char* cwd, const char* arg, size_t argn, int want)
{
    char out[FTPK_PATH_MAX];
    size_t n = 0;
    int rc = ftpk_path_resolve(cwd, strlen(cwd), (const uint8_t*)arg, argn, out, sizeof out, &n);
    FK_CHECK(rc == want, "resolve %s + %.40s: rc %d want %d", cwd, arg, rc, want);
}

static void test_path(void)
{
    char longname[300];
    memset(longname, 'n', 256);
    longname[256] = 0;
    path_ok("/", "", "/");
    path_ok("/a/b", "", "/a/b");
    path_ok("/a/b", "../c", "/a/c");
    path_ok("/a/b", "/x/./y//z/", "/x/y/z");
    path_ok("/a", "..", "/");
    path_ok("/a", "...", "/a/...");
    path_ok("/", "~", "/~");
    path_ok("/", "a\\..\\b", "/a\\..\\b");
    path_ok("/", "caf\xc3\xa9", "/caf\xc3\xa9");
    path_bad("/", "..", 2, FTPK_EESCAPE);
    path_bad("/a", "../..", 5, FTPK_EESCAPE);
    path_bad("/", "/../etc/passwd", 14, FTPK_EESCAPE);
    path_bad("/a", "b/../../../x", 12, FTPK_EESCAPE);
    path_bad("/", "a\0b", 3, FTPK_EBAD);
    path_bad("/", "a\nb", 3, FTPK_EBAD);
    path_bad("/", "\xc0\xaf", 2, FTPK_EBAD);
    path_bad("/", "\xed\xa0\x80", 3, FTPK_EBAD);
    path_bad("/", "\xf4\x90\x80\x80", 4, FTPK_EBAD);
    path_bad("/", "\xff", 1, FTPK_EBAD);
    path_bad("/", longname, 256, FTPK_ELONG);
    longname[255] = 0;
    {
        char want[300];
        want[0] = '/';
        memcpy(want + 1, longname, 256);
        path_ok("/", longname, want);
    }
    {
        char out[8];
        size_t n;
        FK_CHECK(ftpk_path_resolve("/", 1, (const uint8_t*)"abcdef", 6, out, sizeof out, &n) == FTPK_OK && n == 7, "cap edge fits");
        FK_CHECK(ftpk_path_resolve("/", 1, (const uint8_t*)"abcdefg", 7, out, sizeof out, &n) == FTPK_ELONG, "cap edge + 1");
        FK_CHECK(ftpk_path_resolve("/", 1, (const uint8_t*)"abcdefgh/..", 11, out, sizeof out, &n) == FTPK_ELONG, "transient over cap");
        FK_CHECK(ftpk_path_resolve("a", 1, (const uint8_t*)"x", 1, out, sizeof out, &n) == FTPK_EBAD, "relative cwd refused");
    }
    FK_CHECK(ftpk_path_base("/a/bc", 5) == 3 && ftpk_path_base("/", 1) == 1, "basename");
}

static void test_format(void)
{
    ftpk_buf_t b;
    ftpk_stat_t st;
    char tv[15];
    int64_t t = 0;
    uint64_t off = 0;
    static const char rfc[] = "123-First line\r\nSecond line\r\n 234 A line beginning with numbers\r\n123 The last line\r\n";
    ftpk_buf_init(&b);
    FK_CHECK(ftpk_reply(&b, 123, "First line\nSecond line\n234 A line beginning with numbers\nThe last line", 70) == FTPK_OK && b.n == sizeof rfc - 1 && !memcmp(b.p, rfc, b.n), "RFC 959 4.2 multi-line: %s", b.p);
    b.n = 0;
    FK_CHECK(ftpk_reply(&b, 200, "a\xff" "b\rc", 5) == FTPK_OK && b.n == 13 && !memcmp(b.p, "200 a\xff\xff" "b\r\0c\r\n", 13), "IAC doubled, CR NUL");
    b.n = 0;
    FK_CHECK(ftpk_reply(&b, 99, "x", 1) == FTPK_EBAD, "code range");
    FK_CHECK(ftpk_reply_path(&b, 257, "/a\"b", 4, "created") == FTPK_OK && !strcmp(b.p, "257 \"/a\"\"b\" created\r\n"), "257 quoting: %s", b.p);
    memset(&st, 0, sizeof st);
    st.type = FTPK_T_FILE;
    st.size = 1234;
    st.mtime = 888713045;
    st.mode = 0644;
    st.dev = 0x10;
    st.ino = 0xab;
    st.perm = "adfrw";
    b.n = 0;
    FK_CHECK(ftpk_facts(&b, &st, FTPK_F_ALL, "a b", 3, FTPK_FMT_TEL) == FTPK_OK && !strcmp(b.p, "type=file;size=1234;modify=19980301004405;perm=adfrw;unique=10Uab;UNIX.mode=0644; a b\r\n"), "facts: %s", b.p);
    b.n = 0;
    st.type = FTPK_T_CDIR;
    FK_CHECK(ftpk_facts(&b, &st, FTPK_F_TYPE | FTPK_F_SIZE, "/x", 2, FTPK_FMT_LEAD | FTPK_FMT_TEL) == FTPK_OK && !strcmp(b.p, " type=cdir; /x\r\n"), "MLST line: %s", b.p);
    FK_CHECK(ftpk_facts_parse((const uint8_t*)"TYPE;Size;bogus;unix.MODE;", 26) == (FTPK_F_TYPE | FTPK_F_SIZE | FTPK_F_MODE), "OPTS MLST facts");
    FK_CHECK(ftpk_facts_parse((const uint8_t*)"", 0) == 0, "OPTS MLST empty");
    FK_CHECK(ftpk_facts_parse((const uint8_t*)"unix\x0Emode;", 10) == 0, "only letters fold case in a fact name");
    b.n = 0;
    FK_CHECK(ftpk_facts_feat(&b, FTPK_F_TYPE | FTPK_F_MODIFY) == FTPK_OK && !strcmp(b.p, " MLST type*;size;modify*;perm;unique;UNIX.mode;\r\n"), "FEAT MLST: %s", b.p);
    b.n = 0;
    st.type = FTPK_T_FILE;
    FK_CHECK(ftpk_list_line(&b, &st, 888713045 + 100, "f", 1, 0) == FTPK_OK && !strncmp(b.p, "-rw-r--r--   1 ftp ftp         1234 Mar  1 00:44 f\r\n", b.n), "LIST recent: %s", b.p);
    b.n = 0;
    FK_CHECK(ftpk_list_line(&b, &st, 888713045 + 86400 * 365, "f", 1, 0) == FTPK_OK && strstr(b.p, "Mar  1  1998 f"), "LIST old: %s", b.p);
    b.n = 0;
    st.mtime = INT64_MIN;
    FK_CHECK(ftpk_list_line(&b, &st, 888713045, "f", 1, 0) == FTPK_OK, "LIST with the oldest mtime");
    ftpk_buf_free(&b);
    ftpk_time_val(tv, 0);
    FK_CHECK(!strcmp(tv, "19700101000000"), "epoch");
    ftpk_time_val(tv, 951782400);
    FK_CHECK(!strcmp(tv, "20000229000000"), "leap day");
    FK_CHECK(ftpk_time_parse((const uint8_t*)"20000229000000", 14, &t) == FTPK_OK && t == 951782400, "parse leap day");
    FK_CHECK(ftpk_time_parse((const uint8_t*)"19990229000000", 14, &t) == FTPK_EBAD, "1999-02-29");
    FK_CHECK(ftpk_time_parse((const uint8_t*)"20000230000000", 14, &t) == FTPK_EBAD, "02-30");
    FK_CHECK(ftpk_time_parse((const uint8_t*)"19980301004405.123", 18, &t) == FTPK_OK && t == 888713045, "fraction");
    FK_CHECK(ftpk_time_parse((const uint8_t*)"19980301004405.", 15, &t) == FTPK_EBAD, "empty fraction");
    FK_CHECK(ftpk_rest_parse((const uint8_t*)"0", 1, &off) == FTPK_OK && off == 0, "REST 0");
    FK_CHECK(ftpk_rest_parse((const uint8_t*)"9223372036854775807", 19, &off) == FTPK_OK && off == 9223372036854775807ull, "REST max");
    FK_CHECK(ftpk_rest_parse((const uint8_t*)"9223372036854775808", 19, &off) == FTPK_ERANGE, "REST max+1");
    FK_CHECK(ftpk_rest_parse((const uint8_t*)"-1", 2, &off) == FTPK_EBAD && ftpk_rest_parse((const uint8_t*)"", 0, &off) == FTPK_EBAD && ftpk_rest_parse((const uint8_t*)"12a", 3, &off) == FTPK_EBAD, "REST junk");
    {
        uint8_t o[64];
        ftpk_ascii_t s = { 0 };
        size_t n = ftpk_ascii_out(&s, (const uint8_t*)"a\nb\r\nc\r", 7, o);
        FK_CHECK(n == 8 && !memcmp(o, "a\r\nb\r\nc\r", 8), "TYPE A out");
        memset(&s, 0, sizeof s);
        n = ftpk_ascii_in(&s, (const uint8_t*)"a\r\nb\rc\r", 7, o);
        n += ftpk_ascii_in_end(&s, o + n);
        FK_CHECK(n == 6 && !memcmp(o, "a\nb\rc\r", 6), "TYPE A in");
    }
}

static const char* const seeds[] = {
    "\x80\x00USER anonymous\r\nPASS x\r\nPORT 127,0,0,1,4,1\r\n",
    "\x10\x03\x01\x02\x05\xff\xf4\xff\xf2" "ABOR\r\nEPRT |2|::1|2121|\r\n",
    "\x80\x00|1|132.235.1.2|6275|",
    "\x80\x00" "1,2,3,4,5,6",
    "\x05\x02\x03\x07" "aaaaaaaaaa\rb\nc\r\0d\r\n",
    "\x04\x05/a/b/../c/./d//e",
    "\x90\x01" "..\\..\\x/../../y",
    "\x12\x00" "19980301004405.123",
};

static int mlsx(const char* s, ftpk_mlsx_t* e)
{
    return ftpk_mlsx_parse((const uint8_t*)s, strlen(s), e);
}

static void test_reply(void)
{
    static const char multi[] = "230-hello\r\n230 not yet? no: this ends it\r\n200 next\r\n";
    ftpk_rp_t r;
    ftpk_mlsx_t e;
    const char* t;
    size_t n, used = 0, i;
    char out[32];
    ftpk_rp_init(&r);
    FK_CHECK(ftpk_rp_feed(&r, (const uint8_t*)multi, sizeof multi - 1, &used) == FTPK_OK && r.code == 230 && used == strlen(multi) - 10, "multiline end");
    ftpk_rp_last(&r, &t, &n);
    FK_CHECK(n == 25 && !memcmp(t, "not yet? no: this ends it", 25), "last line text %zu", n);
    ftpk_rp_reset(&r);
    for (i = 0; i < 6; i++)
        FK_CHECK(ftpk_rp_feed(&r, (const uint8_t*)"226 \r\n" + i, 1, &used) == (i < 5 ? FTPK_NEED : FTPK_OK) && used == 1, "byte %zu", i);
    ftpk_rp_reset(&r);
    FK_CHECK(ftpk_rp_feed(&r, (const uint8_t*)"220\n", 4, &used) == FTPK_OK && r.code == 220, "bare code, bare LF");
    ftpk_rp_reset(&r);
    FK_CHECK(ftpk_rp_feed(&r, (const uint8_t*)"099 no\r\n", 8, &used) == FTPK_EBAD, "code below 100");
    // empty lines of a multiline reply must count toward the total
    ftpk_rp_reset(&r);
    FK_CHECK(ftpk_rp_feed(&r, (const uint8_t*)"211-a\n", 6, &used) == FTPK_NEED, "flood start");
    for (i = 0; i <= FTPK_REPLY_MAX && ftpk_rp_feed(&r, (const uint8_t*)"\n", 1, &used) == FTPK_NEED; i++) {
    }
    FK_CHECK(i < FTPK_REPLY_MAX && r.text.n <= FTPK_REPLY_MAX + 1 && ftpk_rp_feed(&r, (const uint8_t*)"\n", 1, &used) == FTPK_ELONG, "newline flood %zu", r.text.n);
    ftpk_rp_free(&r);

    FK_CHECK(mlsx("Type=DIR;UNIX.mode=0755; a b", &e) == FTPK_OK && e.type == FTPK_T_DIR && e.mode == 0755 && e.namen == 3, "facts");
    FK_CHECK(mlsx("size=18446744073709551615; n", &e) == FTPK_OK && (e.have & FTPK_F_SIZE) && e.size == UINT64_MAX, "max size");
    FK_CHECK(mlsx("size=18446744073709551616; n", &e) == FTPK_OK && !(e.have & FTPK_F_SIZE), "size overflow ignored");
    FK_CHECK(mlsx(" name", &e) == FTPK_OK && e.namen == 4 && !e.have, "no facts");
    FK_CHECK(mlsx("type=OS.unix=symlink; l", &e) == FTPK_OK && e.type == FTPK_T_LINK, "symlink type");
    FK_CHECK(mlsx("type=file n", &e) == FTPK_EBAD && mlsx("type=file; ", &e) == FTPK_EBAD && mlsx("=x; n", &e) == FTPK_EBAD && mlsx("", &e) == FTPK_EBAD, "bad lines");
    FK_CHECK(ftpk_name_is_leaf((const uint8_t*)"a", 1) && ftpk_name_is_leaf((const uint8_t*)"...", 3) && !ftpk_name_is_leaf((const uint8_t*)"..", 2)
                 && !ftpk_name_is_leaf((const uint8_t*)".", 1) && !ftpk_name_is_leaf((const uint8_t*)"a/b", 3) && !ftpk_name_is_leaf((const uint8_t*)"", 0),
        "leaf names");
    FK_CHECK(ftpk_pwd_parse((const uint8_t*)"\"/a\"\"b\" x", 9, out, sizeof out, &n) == FTPK_OK && n == 4 && !memcmp(out, "/a\"b", 4), "quoted PWD");
    FK_CHECK(ftpk_pwd_parse((const uint8_t*)"\"/a", 3, out, sizeof out, &n) == FTPK_EBAD && ftpk_pwd_parse((const uint8_t*)"/a", 2, out, sizeof out, &n) == FTPK_EBAD, "bad PWD");
    FK_CHECK(ftpk_pwd_parse((const uint8_t*)"\"abc\"", 5, out, 3, &n) == FTPK_ELONG, "PWD cap");
}

static void fuzz_reply(void)
{
    fk_rng_t r = fk_stream("reply");
    unsigned long it, iters = fk_iters(20000);
    for (it = 0; it < iters; it++) {
        uint8_t b[600];
        size_t n = fk_size(&r, sizeof b);
        if (fk_chance(&r, 80))
            fk_pick_bytes(&r, b, n, "012345259 -\r\n\n;=. \"abtypesizemodfyOS/");
        else
            fk_bytes(&r, b, n);
        if (n >= 2 && fk_chance(&r, 60)) {
            b[0] = (uint8_t)fk_below(&r, 5);
            if (b[0] == 0 && n >= 8)
                memcpy(b + 2, fk_chance(&r, 50) ? "230-ab" : "220 ok", 6);
        }
        fz_reply_one(b, n);
    }
}

int main(void)
{
    unsigned long it, iters;
    size_t i;
    fk_rng_t r;
    fk_init("test_ftpk");
    test_lexer();
    test_parse();
    test_addr();
    test_path();
    test_format();
    test_reply();
    for (i = 0; i < sizeof seeds / sizeof seeds[0]; i++) {
        size_t n = strlen(seeds[i] + 2) + 2;
        fz_cmd_one((const uint8_t*)seeds[i], n);
        fz_path_one((const uint8_t*)seeds[i], n);
    }
    fuzz_reply();
    r = fk_stream("fuzz");
    iters = fk_iters(20000);
    for (it = 0; it < iters; it++) {
        uint8_t b[600];
        size_t n = fk_size(&r, sizeof b);
        if (fk_chance(&r, 50)) {
            const char* s = seeds[fk_below(&r, (uint32_t)(sizeof seeds / sizeof seeds[0]))];
            size_t sn = strlen(s + 2) + 2;
            if (n < sn)
                n = sn;
            memcpy(b, s, sn);
            fk_pick_bytes(&r, b + sn, n - sn, "./\\|,0123456789ABCDEFabcdef:\r\n\xff\xf4\xfb USER");
            fk_mutate(&r, b, n, 1 + fk_below(&r, 4));
        } else if (fk_chance(&r, 50))
            fk_pick_bytes(&r, b, n, "./\r\n\xff\xc3\xa9\x80 a.");
        else
            fk_bytes(&r, b, n);
        fz_cmd_one(b, n);
        fz_path_one(b, n);
    }
    return fk_done("test_ftpk");
}
