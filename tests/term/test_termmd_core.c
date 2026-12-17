/*
 * test_termmd_core.c -- tf_markdown (core/termfmt over core/markdown) against hand-written terminal output for each block and
 * inline construct, hostile controls through input and entities, the URL policy, limits and every refused allocation.
 * The sources are included so malloc, calloc and realloc can be hooked.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long t_fail, t_count;
static void* t_malloc(size_t n) { return ++t_count == t_fail ? NULL : malloc(n); }
static void* t_calloc(size_t a, size_t b) { return ++t_count == t_fail ? NULL : calloc(a, b); }
static void* t_realloc(void* p, size_t n) { return ++t_count == t_fail ? NULL : realloc(p, n); }

#define malloc(n) t_malloc(n)
#define calloc(a, b) t_calloc(a, b)
#define realloc(p, n) t_realloc(p, n)
#include "../../src/core/htmlkit/htmlkit-text.c"
#include "../../src/core/markdown/markdown.c"
#include "../../src/core/termfmt/tf-md.c"
#include "../../src/core/termfmt/tf-table.c"
#include "../../src/core/termfmt/tf-text.c"
#undef malloc
#undef calloc
#undef realloc

static int fails, checks;

#define CHECK(c, ...)                                   \
    do {                                                \
        checks++;                                       \
        if (!(c)) {                                     \
            fails++;                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                        \
            printf("\n");                               \
        }                                               \
    } while (0)

enum { PLAIN, A11Y, STYLED, ASCII, NOLINKS };

static tf_md_t opts(int mode, uint32_t width)
{
    tf_md_t o;
    memset(&o, 0, sizeof o);
    o.width = width;
    o.profile.caps = ANSI_CAP_MODERN;
    o.profile.depth = mode == STYLED || mode == NOLINKS ? ANSI_DEPTH_16 : ANSI_DEPTH_NONE;
    o.links = mode != NOLINKS;
    o.ascii = mode == ASCII;
    o.a11y = mode == A11Y;
    return o;
}

static void show(const char* p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == '\n')
            printf("\\n");
        else if (c < 0x20 || c == 0x7f)
            printf("\\x%02x", c);
        else
            putchar(c);
    }
}

static void vec(int line, int mode, uint32_t width, const char* in, const char* want)
{
    tf_md_t o = opts(mode, width);
    dyn_sb_t out;
    int rc;
    dyn_sb_init(&out);
    rc = tf_markdown(in, strlen(in), &o, &out);
    checks++;
    if (rc || out.n != strlen(want) || (out.n && memcmp(out.p, want, out.n))) {
        fails++;
        printf("FAIL line %d (mode %d width %u) rc=%d\n  in   ", line, mode, width, rc);
        show(in, strlen(in));
        printf("\n  got  ");
        show(out.p ? out.p : "", out.n);
        printf("\n  want ");
        show(want, strlen(want));
        printf("\n");
    }
    dyn_sb_free(&out);
}

#define V(mode, width, in, want) vec(__LINE__, mode, width, in, want)
#define B "\x1b[0;1m"
#define I "\x1b[0;3m"
#define U "\x1b[0;4m"
#define S "\x1b[0;9m"
#define C "\x1b[0;36m"
#define R "\x1b[0m"
#define L(u) "\x1b]8;;" u "\x1b\\"
#define LE "\x1b]8;;\x1b\\"

static void test_blocks(void)
{
    V(PLAIN, 80, "", "");
    V(PLAIN, 80, "\n\n  \n", "");
    V(PLAIN, 80, "# T\n\npara", "# T\n\npara\n");
    V(PLAIN, 80, "### three\n", "### three\n");
    V(PLAIN, 80, "Setext\n===\n", "# Setext\n");
    V(A11Y, 80, "## T", "Heading 2: T\n");
    V(PLAIN, 80, "a\nb\n\nc", "a b\n\nc\n");
    V(PLAIN, 80, "a  \nb", "a\nb\n");
    V(PLAIN, 80, "a    \nb", "a\nb\n");
    V(PLAIN, 80, "a \nb", "a b\n");
    V(PLAIN, 10, "aaa bbb ccc ddd", "aaa bbb\nccc ddd\n");
    V(PLAIN, 4, "abcdefghij", "abcd\nefgh\nij\n");
    V(PLAIN, 6, "日本語テキスト", "日本語\nテキス\nト\n");
    V(PLAIN, 1, "ab 日", "a\nb\n日\n");
    V(PLAIN, 80, "- a\n- b\n\ntext", "• a\n• b\n\ntext\n");
    V(ASCII, 80, "* a\n+ b", "- a\n\n- b\n");
    V(PLAIN, 80, "- a\n  - b\n    - c\n  - d\n- e", "• a\n  • b\n    • c\n  • d\n• e\n");
    V(PLAIN, 80, "- a\n\n  - b\n  - c\n\n- d", "• a\n\n  • b\n  • c\n\n• d\n");
    V(PLAIN, 80, "- a\n\n- b", "• a\n\n• b\n");
    V(PLAIN, 80, "1. a\n   1. b\n2. c", "1. a\n   1. b\n2. c\n");
    V(PLAIN, 80, "- - a", "• • a\n");
    V(PLAIN, 80, "-\n- b", "•\n• b\n");
    V(PLAIN, 80, "- ```\n  x\n  ```\n- b", "•     x\n• b\n");
    V(PLAIN, 80, "- > q\n  r\n- b", "• │ q r\n• b\n");
    V(PLAIN, 80, "> - a\n>   - b\n\nz", "│ • a\n│   • b\n\nz\n");
    V(PLAIN, 80, "- # h\n  b", "• # h\n\n  b\n");
    V(PLAIN, 80, "a\\\nb", "a\nb\n");
    V(PLAIN, 12, "- a\n  - bbbbbbbbbbbbbbbbbbbb", "• a\n  • bbbbbbbb\n    bbbbbbbb\n    bbbb\n");
    V(PLAIN, 80, "| a | b | c |\n|:--|:-:|--:|\n| xxx | y | z |\n| q | qqqqq | qqq |",
        "┌─────┬───────┬─────┐\n│ a   │   b   │   c │\n├─────┼───────┼─────┤\n│ xxx │   y   │   z │\n│ q   │ qqqqq │ qqq │\n└─────┴───────┴─────┘\n");
    V(A11Y, 80, "- a", "- a\n");
    V(PLAIN, 80, "1. a\n2. b", "1. a\n2. b\n");
    V(PLAIN, 80, "9. a\n10. b\n7. c", "9. a\n10. b\n11. c\n");
    V(PLAIN, 9, "- aaa bbb ccc", "• aaa bbb\n  ccc\n");
    V(PLAIN, 8, "10. aaa bbb", "10. aaa\n    bbb\n");
    V(PLAIN, 80, "- a\n  cont\n- b", "• a cont\n• b\n");
    V(PLAIN, 80, "> q\n> r", "│ q r\n");
    V(ASCII, 80, "> q", "| q\n");
    V(A11Y, 80, "> q", "> q\n");
    V(PLAIN, 80, "> a\n>\n> b", "│ a\n│\n│ b\n");
    V(PLAIN, 80, "> a\n\n> b", "│ a\n\n│ b\n");
    V(PLAIN, 80, "x\n\n> a\n> > b\n\ny", "x\n\n│ a\n│\n│ │ b\n\ny\n");
    V(PLAIN, 80, "> - i\n> - j", "│ • i\n│ • j\n");
    V(PLAIN, 12, "> aaa bbb ccc", "│ aaa bbb\n│ ccc\n");
    V(PLAIN, 8, ">>>>>>>> x", "│ │ x\n");
    V(PLAIN, 3, "> > x", "x\n");
    V(PLAIN, 80, "---", "────────────────────────────────────────────────────────────────────────────────\n");
    V(ASCII, 6, "***", "------\n");
    V(A11Y, 80, "___", "---\n");
    V(PLAIN, 80, "```\nx  y\n\n\tz\n```\n", "    x  y\n\n        z\n");
    V(PLAIN, 5, "```js\nlong line here\n```", "    long line here\n");
    V(PLAIN, 80, "```\na\tb\n日\tc\n```", "    a   b\n    日  c\n");
    V(PLAIN, 80, "```\n```", "");
    V(PLAIN, 80, "a\n\n```\n```\n\nb", "a\n\nb\n");
    V(PLAIN, 80, "    ind\n", "    ind\n");
    V(PLAIN, 80, "> ```\n> c\n> ```", "│     c\n");
}

static void test_inline(void)
{
    V(PLAIN, 80, "*e* **s** ~~d~~ `c`", "*e* **s** ~~d~~ `c`\n");
    V(A11Y, 80, "*e* **s** ~~d~~ `c`", "e s d c\n");
    V(STYLED, 80, "*e* **s** ~~d~~ `c`", I "e" R " " B "s" R " " S "d" R " " C "c" R "\n");
    V(STYLED, 80, "# T *i*", "\x1b[0;1;4mT " R "\x1b[0;1;3;4mi" R "\n");
    V(STYLED, 80, "## T", B "T" R "\n");
    V(STYLED, 4, "**aaa bbb**", B "aaa" R "\n" B "bbb" R "\n");
    V(PLAIN, 80, "\\*x\\* &amp; &lt;b&gt; &quot; <b>", "*x* & <b> \" <b>\n");
    V(PLAIN, 80, "`a & <b>`", "`a & <b>`\n");
    V(PLAIN, 80, "`a  \nb`", "`a   b`\n");
    V(PLAIN, 80, "![alt *x*](p.png)", "[image: alt x] (p.png)\n");
    V(PLAIN, 80, "![](javascript:x)", "[image: ]\n");
    V(PLAIN, 80, "[![ci](b.svg)](https://x.io)", "[image: ci] (https://x.io)\n");
    V(STYLED, 80, "![p](http://i/p)", L("http://i/p") U "[image: p]" R LE "\n");
}

static void test_links(void)
{
    V(PLAIN, 80, "[t](http://e.com/x)", "t (http://e.com/x)\n");
    V(PLAIN, 80, "<http://e.com>", "http://e.com\n");
    V(PLAIN, 80, "[a@b.c](mailto:a@b.c)", "a@b.c\n");
    V(PLAIN, 80, "[t](rel/a?q=1#f) [u](#top)", "t (rel/a?q=1#f) u (#top)\n");
    V(PLAIN, 80, "[t](javascript:alert(1))", "t\n");
    V(PLAIN, 80, "[t](JaVaScRiPt:x) [u](data:text/html,x) [v](vbscript:x)", "t u v\n");
    V(PLAIN, 80, "[t](java&#x09;script:x)", "t\n");
    V(STYLED, 80, "[t](java&#x09;script:x)", "t\n");
    V(PLAIN, 80, "[t](<\x1bjavascript:x>)", "t\n");
    V(PLAIN, 80, "[t](<java\x01script:x>)", "t\n");
    V(PLAIN, 80, "[t](java\x01script:x)", "[t](javascript:x)\n");
    V(STYLED, 80, "[t](java\x01script:x)", "[t](javascript:x)\n");
    V(PLAIN, 80, "[t](< javascript:x>)", "t\n");
    V(PLAIN, 80, "<javascript:alert(1)>", "<javascript:alert(1)>\n");
    V(STYLED, 80, "<javascript:alert(1)>", "<javascript:alert(1)>\n");
    V(PLAIN, 80, "vector<std::string> v", "vector<std::string> v\n");
    V(STYLED, 80, "Optional<foo:bar>", "Optional<foo:bar>\n");
    V(PLAIN, 80, "a<x:y>b<x:y>", "a<x:y>b<x:y>\n");
    V(PLAIN, 80, "![std:x](std:x)", "[image: std:x]\n");
    V(PLAIN, 80, "[](http://e)", "(http://e)\n");
    V(STYLED, 80, "[](http://e)", L("http://e") U "http://e" R LE "\n");
    V(STYLED, 80, "[![ci](b.svg)](https://x.io)", L("https://x.io") U "[image: ci]" R LE "\n");
    V(PLAIN, 80, "`a  `\nb", "`a  ` b\n");
    V(A11Y, 80, "`a  `\nb", "a   b\n");
    V(A11Y, 80, "`a`  \nb", "a\nb\n");
    V(PLAIN, 80, "|\n|-|\n|important|data|\n|x|", "| |-| |important|data| |x|\n");
    V(A11Y, 80, "|\n|-|\n|important|data|", "| |-| |important|data|\n");
    V(STYLED, 80, "[t](javascript:x)", "t\n");
    V(STYLED, 80, "[t](rel)", "t (rel)\n");
    V(STYLED, 80, "[t](http://e.com/x)", L("http://e.com/x") U "t" R LE "\n");
    V(STYLED, 80, "[t](HTTPS://e.com)", L("HTTPS://e.com") U "t" R LE "\n");
    V(STYLED, 80, "[t](tel:+1) [f](file:///a)", L("tel:+1") U "t" R LE " " L("file:///a") U "f" R LE "\n");
    V(STYLED, 80, "[t](http://é/a%20b)", L("http://%C3%A9/a%20b") U "t" R LE "\n");
    V(STYLED, 80, "[t](<http://e/a b>)", L("http://e/a%20b") U "t" R LE "\n");
    V(STYLED, 80, "[t](<http://e/\x1b\x07x>)", L("http://e/%1B%07x") U "t" R LE "\n");
    V(PLAIN, 80, "[t](<http://e/\x1b\x07x>)", "t (http://e/x)\n");
    V(STYLED, 80, "[t](http://e/&#27;&#7;x)", L("http://e/%1B%07x") U "t" R LE "\n");
    V(STYLED, 80, "[*e* x](http://e)", L("http://e") "\x1b[0;3;4me" R LE L("http://e") U " x" R LE "\n");
    V(STYLED, 3, "[aa bb](http://e)", L("http://e") U "aa" R LE "\n" L("http://e") U "bb" R LE "\n");
    V(NOLINKS, 80, "[t](http://e)", "t (http://e)\n");
    V(A11Y, 80, "[t](http://e)", "t (http://e)\n");
    V(PLAIN, 80, "[t](http://e \"title\")", "t (http://e)\n");
    V(PLAIN, 80, "[**b** c](x)", "**b** c (x)\n");
}

static void test_hostile(void)
{
    V(PLAIN, 80, "a\x1b[31mb\x1b]0;t\x07" "c\x7f\x08\x0c\rd", "abc d\n");
    V(PLAIN, 80, "a&#27;]52;c;eA==&#7;b", "ab\n");
    V(PLAIN, 80, "a&#x9b;31mb&#x85;c&#13;d", "a31mbcd\n");
    V(STYLED, 80, "a&#x1b;[2Jb `&#27;[31m`", "ab " C "&#27;[31m" R "\n");
    V(PLAIN, 80, "# &#10;a", "# a\n");
    V(PLAIN, 80, "```\n&#27;[31mx\x1b[2Jy\n```", "    &#27;[31mxy\n");
    V(PLAIN, 80, "| &#27;[31m | \x1b[2J |\n|---|---|\n| &#x9d; | b |", "┌──┬───┐\n│  │   │\n├──┼───┤\n│  │ b │\n└──┴───┘\n");
    V(PLAIN, 80, "![x&#27;y](p)", "[image: x] (p)\n");
    V(PLAIN, 80, "![x\x1bPq\x1b\\y](<p\x1bPz\x1b\\q>)", "[image: xy] (pq)\n");
    V(PLAIN, 80, "x\xed\xa0\x80y\xff", "x\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbdy\xef\xbf\xbd\n");
}

static void test_tables(void)
{
    V(PLAIN, 80, "| a | bb |\n|---|---|\n| 1 | 2 |\n| 333 |\n| x | y | z |",
        "┌─────┬────┐\n│ a   │ bb │\n├─────┼────┤\n│ 1   │ 2  │\n│ 333 │    │\n│ x   │ y  │\n└─────┴────┘\n");
    V(ASCII, 80, "| h |\n|---|\n| c |", "+---+\n| h |\n+---+\n| c |\n+---+\n");
    V(A11Y, 80, "| h | i |\n|---|---|\n| c | d |", "1. h: c; i: d\n");
    V(A11Y, 80, "| h |\n|---|", "columns: h\n");
    V(STYLED, 80, "| **h** |\n|---|\n| [l](http://e) |",
        "┌──────────────┐\n│ " B "**h**" R "        │\n├──────────────┤\n│ l (http://e) │\n└──────────────┘\n");
    V(STYLED, 80, "| h |\n|---|\n| *a* `b` ~~c~~ |",
        "┌───────────────┐\n│ " B "h" R "             │\n├───────────────┤\n│ *a* `b` ~~c~~ │\n└───────────────┘\n");
    V(STYLED, 14, "| h |\n|---|\n| [l](http://example) |",
        "┌────────────┐\n│ " B "h" R "          │\n├────────────┤\n│ l          │\n│ (http://ex │\n│ ample)     │\n└────────────┘\n");
    V(PLAIN, 80, "> | h |\n> |---|\n> | c |", "│ ┌───┐\n│ │ h │\n│ ├───┤\n│ │ c │\n│ └───┘\n");
    V(PLAIN, 80, "p\n\n| h |\n|---|\n\nq", "p\n\n┌───┐\n│ h │\n└───┘\n\nq\n");
}

static int render(const char* s, size_t n, int mode, uint32_t width, dyn_sb_t* out)
{
    tf_md_t o = opts(mode, width);
    dyn_sb_init(out);
    return tf_markdown(s, n, &o, out);
}

static size_t count(const dyn_sb_t* b, const char* needle)
{
    size_t k = strlen(needle), i, c = 0;
    for (i = 0; i + k <= b->n; i++)
        if (!memcmp(b->p + i, needle, k))
            c++;
    return c;
}

static void test_limits(void)
{
    dyn_sb_t in, out;
    tf_md_t o = opts(PLAIN, 80);
    char* big;
    size_t i;
    int rc;
    dyn_sb_init(&out);
    o.width = 0;
    CHECK(tf_markdown("a", 1, &o, &out) == TF_E_INVAL, "width 0");
    o.width = TF_WIDTH_MAX + 1u;
    CHECK(tf_markdown("a", 1, &o, &out) == TF_E_INVAL, "width past max");
    o.width = TF_WIDTH_MAX;
    CHECK(tf_markdown("a", 1, &o, &out) == 0 && out.n == 2, "width max");
    dyn_sb_free(&out);
    big = (char*)malloc(MD_MAX_INPUT + 1);
    CHECK(big, "no memory for the input limit case");
    if (!big)
        return;
    memset(big, 'a', MD_MAX_INPUT + 1);
    rc = render(big, MD_MAX_INPUT + 1, PLAIN, 80, &out);
    CHECK(rc == TF_E_BIG && !out.n, "input past 16 MiB");
    dyn_sb_free(&out);
    rc = render(big, MD_MAX_INPUT, PLAIN, 80, &out);
    CHECK(rc == 0 && out.n == MD_MAX_INPUT + (MD_MAX_INPUT + 79) / 80, "input at 16 MiB (%d, %zu)", rc, out.n);
    dyn_sb_free(&out);
    free(big);

    dyn_sb_init(&in);
    for (i = 0; i < 1500; i++)
        dyn_sb_puts(&in, "***\n\n");
    rc = render(in.p, in.n, PLAIN, TF_WIDTH_MAX, &out);
    CHECK(rc == TF_E_BIG, "output past 256 MiB is refused (%d)", rc);
    dyn_sb_free(&out);
    in.n = 0;

    for (i = 0; i < 300; i++)
        dyn_sb_puts(&in, "|h");
    dyn_sb_puts(&in, "|\n");
    for (i = 0; i < 300; i++)
        dyn_sb_puts(&in, "|-");
    dyn_sb_puts(&in, "|\n|c\n|d|e\n");
    rc = render(in.p, in.n, PLAIN, 80, &out);
    CHECK(rc == 0 && count(&out, "┌") == 0 && count(&out, "c | ") == 1 && count(&out, "d | e | ") == 1, "more than 256 columns lists the rows (%d)", rc);
    dyn_sb_free(&out);
    in.n = 0;

    dyn_sb_puts(&in, "|a|b|\n|-|-|\n");
    for (i = 0; i < 40000; i++)
        dyn_sb_puts(&in, "|1|2|\n");
    rc = render(in.p, in.n, PLAIN, 80, &out);
    CHECK(rc == 0 && count(&out, "┌") == 0 && count(&out, "1 | 2\n") == 40000 && count(&out, "a | b\n") == 1, "more than 2^16 cells lists the rows (%d, %zu)", rc,
        count(&out, "1 | 2\n"));
    dyn_sb_free(&out);
    in.n = 0;

    for (i = 0; i < 100000; i++)
        dyn_sb_putc(&in, '>');
    dyn_sb_puts(&in, " x\n");
    rc = render(in.p, in.n, PLAIN, 80, &out);
    CHECK(rc == 0 && out.n < 4 * in.n && count(&out, ">") == in.n - 3 - MD_NEST_MAX, "quote nesting is bounded and keeps the text (%d, %zu)", rc, out.n);
    dyn_sb_free(&out);
    in.n = 0;

    for (i = 0; i < 50000; i++)
        dyn_sb_puts(&in, "[**a ");
    for (i = 0; i < 50000; i++)
        dyn_sb_puts(&in, "](x)**");
    rc = render(in.p, in.n, STYLED, 80, &out);
    CHECK(rc == 0, "deeply nested inlines (%d)", rc);
    dyn_sb_free(&out);
    dyn_sb_free(&in);
}

static void test_oom(void)
{
    static const char* const docs[] = {
        "# H *e* [l](http://e) `c`\n\npara  \nwith &amp; &#27; <x> \x1b[1m\n\n> quote\n> > deeper para\n> - i\n\n3. n\n\n```\ncode\t\n```\n\n---\n\n"
        "![i](p) [r](rel) <ftp://x>\n\n| a | b |\n|---|---|\n| 1 | &quot; |\n",
        "setext heading that is long enough to grow buffers past their first size 0123456789 0123456789 0123456789\n---\n",
    };
    static const int modes[] = { STYLED, PLAIN, A11Y };
    size_t d, m;
    for (d = 0; d < sizeof docs / sizeof docs[0]; d++)
        for (m = 0; m < sizeof modes / sizeof modes[0]; m++) {
            dyn_sb_t good, out;
            long total, k;
            int rc;
            t_fail = 0, t_count = 0;
            rc = render(docs[d], strlen(docs[d]), modes[m], 30, &good);
            total = t_count;
            CHECK(rc == 0 && total > 5, "control run rc=%d allocations=%ld", rc, total);
            for (k = 1; k <= total && !fails; k++) {
                t_fail = k, t_count = 0;
                rc = render(docs[d], strlen(docs[d]), modes[m], 30, &out);
                t_fail = 0;
                CHECK(rc == TF_E_NOMEM || (rc == 0 && out.n == good.n && !memcmp(out.p, good.p, out.n)),
                    "doc %zu mode %d: refusing allocation %ld gave rc=%d and %zu of %zu bytes", d, modes[m], k, rc, out.n, good.n);
                dyn_sb_free(&out);
            }
            dyn_sb_free(&good);
        }
}

int main(void)
{
    test_blocks();
    test_inline();
    test_links();
    test_hostile();
    test_tables();
    test_limits();
    test_oom();
    printf("test_termmd_core: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
