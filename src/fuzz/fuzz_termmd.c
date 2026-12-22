#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-termfmt.h"

#define DOC_MAX 8192
#define EXP_MAX 65536

typedef struct {
    const uint8_t* p;
    size_t n, pos;
} src_t;

static uint32_t take(src_t* s, uint32_t n)
{
    uint32_t v = s->pos < s->n ? s->p[s->pos++] : 0;
    if (n > 256 && s->pos < s->n)
        v = v << 8 | s->p[s->pos++];
    return n ? v % n : 0;
}

static void die(const char* why, const char* doc, size_t dn, const char* got, size_t gn)
{
    fprintf(stderr, "oracle: %s\n--- doc (%zu)\n%.*s\n--- output (%zu)\n%.*s\n", why, dn, (int)dn, doc, gn, (int)gn, got ? got : "");
    abort();
}

static int has_bytes(const char* h, size_t hn, const char* needle)
{
    size_t k = strlen(needle), i;
    for (i = 0; i + k <= hn; i++)
        if (!memcmp(h + i, needle, k))
            return 1;
    return 0;
}

static int allowed_uri(const char* u, size_t n)
{
    static const char* const S[] = { "http", "https", "mailto", "ftp", "ftps", "sftp", "ssh", "file", "tel" };
    size_t i, k, j;
    for (i = 0; i < n; i++)
        if ((unsigned char)u[i] < 0x21 || (unsigned char)u[i] > 0x7e)
            return 0;
    for (i = 0; i < sizeof S / sizeof S[0]; i++) {
        k = strlen(S[i]);
        if (n <= k || u[k] != ':')
            continue;
        for (j = 0; j < k && (u[j] | 32) == S[i][j]; j++)
            ;
        if (j == k)
            return 1;
    }
    return 0;
}

static void check_stream(const char* doc, size_t dn, const tf_md_t* o, const char* s, size_t n)
{
    size_t i = 0;
    int link = 0, sgr = 0, styled = !o->a11y && o->profile.depth != ANSI_DEPTH_NONE;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b) {
            if (!styled)
                die("an escape without styles", doc, dn, s, n);
            if (i + 1 < n && s[i + 1] == '[') {
                size_t j = i + 2;
                while (j < n && (s[j] == ';' || s[j] == ':' || (s[j] >= '0' && s[j] <= '9')))
                    j++;
                if (j >= n || s[j] != 'm')
                    die("a sequence that is not SGR", doc, dn, s, n);
                sgr = !(j == i + 3 && s[i + 2] == '0');
                i = j + 1;
                continue;
            }
            if (i + 4 < n && !memcmp(s + i + 1, "]8;;", 4)) {
                size_t j = i + 5, u = j;
                while (j < n && s[j] != 0x1b)
                    j++;
                if (j + 1 >= n || s[j + 1] != '\\')
                    die("an unterminated OSC 8", doc, dn, s, n);
                if (j == u) {
                    if (!link)
                        die("a stray hyperlink end", doc, dn, s, n);
                    link = 0;
                } else {
                    if (link || !o->links || !allowed_uri(s + u, j - u))
                        die("a hyperlink outside the policy", doc, dn, s, n);
                    link = 1;
                }
                i = j + 2;
                continue;
            }
            die("an unknown escape", doc, dn, s, n);
        }
        if (c == '\n') {
            if (link || sgr)
                die("a style or link crossing a line", doc, dn, s, n);
            i++;
            continue;
        }
        if (c < 0x20 || c == 0x7f)
            die("a control byte", doc, dn, s, n);
        if (c >= 0x80) {
            size_t k, len = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
            if (c < 0xc2 || c > 0xf4 || i + len > n)
                die("bad UTF-8", doc, dn, s, n);
            for (k = 1; k < len; k++)
                if (((unsigned char)s[i + k] & 0xc0) != 0x80)
                    die("bad UTF-8", doc, dn, s, n);
            if ((c == 0xc2 && (unsigned char)s[i + 1] < 0xa0) || (c == 0xed && (unsigned char)s[i + 1] > 0x9f))
                die("a C1 control or surrogate", doc, dn, s, n);
            i += len;
            continue;
        }
        i++;
    }
    if (link || sgr)
        die("a style or link left open", doc, dn, s, n);
    if (n && s[n - 1] != '\n')
        die("no final newline", doc, dn, s, n);
}

static const char* const NASTY[] = { "# ", "## ", "> ", ">", "- ", "1. ", "7. ", "```", "\n```\n", "    ", "\n", "\n", "\n\n", "*", "**",
    "_", "~~", "`", "[", "]", "(", ")", "](", "![", "http://a.b/c", "javascript:alert(1)", "data:x", "mailto:a@b", "rel/x", "<", ">", "<http://x>",
    "<javascript:x>", "&#27;", "&#x1b;[31m", "&#x9b;", "&#13;", "&#10;", "&#0;", "&amp;", "&quot;", "&lt;", "&", "|", "|---|", "\n|-|\n", "---",
    "***", "===", "\\", "\"", "'", " ", " ", "  ", "word", "\xe6\x97\xa5", "e\xcc\x81", "\xf0\x9f\x8e\x89", "\x1b", "\x1b[2J", "\x1b]8;;http://evil\x1b\\",
    "\x1b]52;c;AA\x07", "\x1b]0;", "\x07", "\x08", "\r", "\t", "\x7f", "\xc2\x9b", "\x9b", "\xff", "\xed\xa0\x80", ".", ":", "#", "!", "=" };

static void raw_case(src_t* s, const tf_md_t* o)
{
    static char doc[DOC_MAX];
    size_t n = 0;
    dyn_sb_t a, b;
    int rc, tokens = (int)take(s, 4);
    if (tokens) {
        while (s->pos < s->n && n + 32 < sizeof doc) {
            const char* t = NASTY[take(s, sizeof NASTY / sizeof NASTY[0])];
            memcpy(doc + n, t, strlen(t));
            n += strlen(t);
        }
    } else {
        n = s->n - s->pos < sizeof doc ? s->n - s->pos : sizeof doc;
        memcpy(doc, s->p + s->pos, n);
    }
    dyn_sb_init(&a);
    dyn_sb_init(&b);
    rc = tf_markdown(doc, n, o, &a);
    if (rc && rc != TF_E_BIG)
        die("an error on a small document", doc, n, NULL, 0);
    if (!rc) {
        check_stream(doc, n, o, a.p, a.n);
        if (tf_markdown(doc, n, o, &b) || a.n != b.n || (a.n && memcmp(a.p, b.p, a.n)))
            die("two renders differ", doc, n, b.p, b.n);
        if (o->a11y && !has_bytes(doc, n, "\xe2\x94") && !has_bytes(doc, n, "&#") && (has_bytes(a.p, a.n, "\xe2\x94")))
            die("box drawing in a11y output", doc, n, a.p, a.n);
        if (o->width >= 40 && a.n > (n + 1) * (3 * (size_t)o->width + 400))
            die("output out of proportion", doc, n, a.p, a.n);
    }
    dyn_sb_free(&a);
    dyn_sb_free(&b);
}

typedef struct {
    const char* src;
    const char* plain;
    const char* shown;
    const char* url;
    int cols;
} word_t;

static const word_t WORDS[] = {
    { "a", "a", "a", NULL, 1 },
    { "bb", "bb", "bb", NULL, 2 },
    { "ccc", "ccc", "ccc", NULL, 3 },
    { "dddd", "dddd", "dddd", NULL, 4 },
    { "\xe6\x97\xa5", "\xe6\x97\xa5", "\xe6\x97\xa5", NULL, 2 },
    { "\xe6\x97\xa5\xe6\x9c\xac", "\xe6\x97\xa5\xe6\x9c\xac", "\xe6\x97\xa5\xe6\x9c\xac", NULL, 4 },
    { "e\xcc\x81x", "e\xcc\x81x", "e\xcc\x81x", NULL, 2 },
    { "&amp;", "&", "&", NULL, 1 },
    { "&lt;q", "<q", "<q", NULL, 2 },
    { "[bb](ftp:a)", "bb", "bb", "ftp:a", 2 },
    { "[bb](zz:a)", "bb", "bb", NULL, 2 },
    { "[bb](a/b)", "bb", "bb", "a/b", 2 },
};
#define NWORDS (sizeof WORDS / sizeof WORDS[0])

typedef struct {
    char doc[DOC_MAX], exp[EXP_MAX];
    size_t nd, ne;
    const tf_md_t* o;
} model_t;

static void add(char* b, size_t cap, size_t* n, const char* s)
{
    size_t k = strlen(s);
    if (*n + k >= cap) {
        fprintf(stderr, "oracle: model buffer\n");
        abort();
    }
    memcpy(b + *n, s, k);
    *n += k;
    b[*n] = 0;
}

#define DOC(m, s) add((m)->doc, DOC_MAX, &(m)->nd, s)
#define EXP(m, s) add((m)->exp, EXP_MAX, &(m)->ne, s)

typedef struct {
    const char* text[96];
    int cols[96];
    int n;
} words_t;

static uint32_t bars_of(const model_t* m, uint32_t qd)
{
    return qd < m->o->width / 4 ? qd : m->o->width / 4;
}

static void bars(model_t* m, uint32_t qd, int trim)
{
    uint32_t i;
    const char* bar = m->o->a11y ? "> " : m->o->ascii ? "| "
                                                      : "\xe2\x94\x82 ";
    for (i = 0; i < bars_of(m, qd); i++)
        EXP(m, bar);
    if (trim && bars_of(m, qd))
        m->exp[--m->ne] = 0;
}

static void greedy(model_t* m, const words_t* w, uint32_t qd, const char* marker, uint32_t markw)
{
    uint32_t used = 2 * bars_of(m, qd) + markw, avail = m->o->width > used ? m->o->width - used : 1, k;
    int i = 0, first = 1;
    while (i < w->n) {
        uint32_t col = (uint32_t)w->cols[i];
        bars(m, qd, 0);
        if (markw) {
            if (first)
                EXP(m, marker);
            else
                for (k = 0; k < markw; k++)
                    EXP(m, " ");
        }
        EXP(m, w->text[i++]);
        while (i < w->n && col + 1 + (uint32_t)w->cols[i] <= avail) {
            col += 1 + (uint32_t)w->cols[i];
            EXP(m, " ");
            EXP(m, w->text[i++]);
        }
        EXP(m, "\n");
        first = 0;
    }
}

static void word_push(words_t* w, const char* t, int cols)
{
    if (w->n < 96) {
        w->text[w->n] = t;
        w->cols[w->n] = cols;
        w->n++;
    }
}

static void gen_words(src_t* s, model_t* m, words_t* w, int max, const char* soft)
{
    int i, n = 1 + (int)take(s, (uint32_t)max);
    for (i = 0; i < n; i++) {
        const word_t* wd = &WORDS[take(s, NWORDS)];
        static char url[16][16];
        static unsigned slot;
        if (i) {
            int wrapped = soft && take(s, 5) == 0;
            if (wrapped && take(s, 3) == 0)
                DOC(m, " ");
            DOC(m, wrapped ? soft : " ");
        }
        DOC(m, wd->src);
        word_push(w, wd->plain, wd->cols);
        if (wd->url) {
            char* u = url[slot++ % 16];
            snprintf(u, sizeof url[0], "(%s)", wd->url);
            word_push(w, u, (int)strlen(u));
        }
    }
}

static void gen_para(src_t* s, model_t* m, uint32_t qd)
{
    words_t w = { { 0 }, { 0 }, 0 };
    char prefix[32] = "";
    uint32_t i;
    for (i = 0; i < qd; i++)
        memcpy(prefix + 2 * i, "> ", 3);
    {
        char soft[40];
        snprintf(soft, sizeof soft, "\n%s", prefix);
        DOC(m, prefix);
        gen_words(s, m, &w, 14, soft);
    }
    DOC(m, "\n");
    greedy(m, &w, qd, "", 0);
}

static void gen_list(src_t* s, model_t* m, uint32_t qd, int ordered)
{
    static char marker[16];
    uint32_t i, k, items = 1 + take(s, 4), start = take(s, 3) ? 1 : take(s, 98);
    for (i = 0; i < items; i++) {
        words_t w = { { 0 }, { 0 }, 0 };
        char src[24];
        uint32_t markw;
        for (k = 0; k < qd; k++)
            DOC(m, "> ");
        if (ordered)
            snprintf(src, sizeof src, "%u. ", start + i);
        else
            snprintf(src, sizeof src, "- ");
        DOC(m, src);
        gen_words(s, m, &w, 8, NULL);
        DOC(m, "\n");
        if (ordered) {
            snprintf(marker, sizeof marker, "%u. ", start + i);
            markw = (uint32_t)strlen(marker);
        } else {
            snprintf(marker, sizeof marker, "%s", m->o->ascii || m->o->a11y ? "- " : "\xe2\x80\xa2 ");
            markw = 2;
        }
        greedy(m, &w, qd, marker, markw);
    }
}

static void gen_heading(src_t* s, model_t* m, uint32_t qd)
{
    words_t w = { { 0 }, { 0 }, 0 };
    static const char* const H[] = { "#", "##", "###", "####", "#####", "######" };
    static const char* const N[] = { "1:", "2:", "3:", "4:", "5:", "6:" };
    uint32_t level = take(s, 6), k;
    for (k = 0; k < qd; k++)
        DOC(m, "> ");
    DOC(m, H[level]);
    DOC(m, " ");
    if (m->o->a11y) {
        word_push(&w, "Heading", 7);
        word_push(&w, N[level], 2);
    } else
        word_push(&w, H[level], (int)level + 1);
    gen_words(s, m, &w, 6, NULL);
    DOC(m, "\n");
    greedy(m, &w, qd, "", 0);
}

static void gen_code(src_t* s, model_t* m, uint32_t qd)
{
    uint32_t i, k, lines = 1 + take(s, 4), j;
    for (k = 0; k < qd; k++)
        DOC(m, "> ");
    DOC(m, "```\n");
    for (i = 0; i < lines; i++) {
        uint32_t pad = take(s, 4), words = take(s, 5);
        for (k = 0; k < qd; k++)
            DOC(m, "> ");
        bars(m, qd, !pad && !words);
        if (pad || words)
            EXP(m, "    ");
        for (j = 0; j < pad; j++) {
            DOC(m, " ");
            EXP(m, " ");
        }
        for (j = 0; j < words; j++) {
            const char* t = take(s, 2) ? "x*_[y]" : "<&amp;>`";
            if (j) {
                DOC(m, " ");
                EXP(m, " ");
            }
            DOC(m, t);
            EXP(m, t);
        }
        DOC(m, "\n");
        EXP(m, "\n");
    }
    for (k = 0; k < qd; k++)
        DOC(m, "> ");
    DOC(m, "```\n");
}

static void gen_hr(model_t* m, uint32_t qd)
{
    uint32_t k, used = 2 * bars_of(m, qd), avail = m->o->width > used ? m->o->width - used : 1;
    for (k = 0; k < qd; k++)
        DOC(m, "> ");
    DOC(m, "***\n");
    bars(m, qd, 0);
    if (m->o->a11y)
        EXP(m, "---");
    else
        for (k = 0; k < avail; k++)
            EXP(m, m->o->ascii ? "-" : "\xe2\x94\x80");
    EXP(m, "\n");
}

static void quoted(model_t* m, uint32_t qd)
{
    uint32_t k;
    for (k = 0; k < qd; k++)
        DOC(m, "> ");
}

static void gen_table(src_t* s, model_t* m, uint32_t qd)
{
    static const char* const CELL[] = { "a", "bb", "ccc", "\xe6\x97\xa5", "" };
    static const int CW[] = { 1, 2, 3, 2, 0 };
    uint32_t nc = 1 + take(s, 3), nr = take(s, 4), i, j, k, v[5][3];
    int w[3] = { 1, 1, 1 };
    for (i = 0; i <= nr; i++)
        for (j = 0; j < nc; j++) {
            v[i][j] = take(s, i ? 5 : 4);
            if (CW[v[i][j]] > w[j])
                w[j] = CW[v[i][j]];
        }
    k = nc + 1;
    for (j = 0; j < nc; j++)
        k += (uint32_t)w[j] + 2;
    if (k + 2 * bars_of(m, qd) > m->o->width)
        qd = 0;
    for (i = 0; i <= nr; i++) {
        quoted(m, qd);
        DOC(m, "|");
        for (j = 0; j < nc; j++) {
            DOC(m, " ");
            DOC(m, CELL[v[i][j]]);
            DOC(m, " |");
        }
        DOC(m, "\n");
        if (!i) {
            quoted(m, qd);
            DOC(m, "|");
            for (j = 0; j < nc; j++)
                DOC(m, "---|");
            DOC(m, "\n");
        }
    }
    if (m->o->a11y) {
        char num[16];
        if (!nr) {
            bars(m, qd, 0);
            EXP(m, "columns: ");
            for (j = 0; j < nc; j++) {
                if (j)
                    EXP(m, "; ");
                EXP(m, CELL[v[0][j]]);
            }
            EXP(m, "\n");
        }
        for (i = 1; i <= nr; i++) {
            snprintf(num, sizeof num, "%u. ", i);
            bars(m, qd, 0);
            EXP(m, num);
            for (j = 0; j < nc; j++) {
                if (j)
                    EXP(m, "; ");
                EXP(m, CELL[v[0][j]]);
                EXP(m, ": ");
                EXP(m, CELL[v[i][j]]);
            }
            EXP(m, "\n");
        }
        return;
    }
    for (i = 0; i <= nr + 1; i++) {
        int rule = i == 0 || (i == 1 && nr) || i == nr + 1;
        if (rule) {
            static const char* const U[3][3] = { { "\xe2\x94\x8c", "\xe2\x94\xac", "\xe2\x94\x90" }, { "\xe2\x94\x9c", "\xe2\x94\xbc", "\xe2\x94\xa4" },
                { "\xe2\x94\x94", "\xe2\x94\xb4", "\xe2\x94\x98" } };
            int row = i == 0 ? 0 : i == nr + 1 ? 2
                                               : 1;
            bars(m, qd, 0);
            EXP(m, m->o->ascii ? "+" : U[row][0]);
            for (j = 0; j < nc; j++) {
                if (j)
                    EXP(m, m->o->ascii ? "+" : U[row][1]);
                for (k = 0; k < (uint32_t)w[j] + 2; k++)
                    EXP(m, m->o->ascii ? "-" : "\xe2\x94\x80");
            }
            EXP(m, m->o->ascii ? "+" : U[row][2]);
            EXP(m, "\n");
        }
        if (i <= nr) {
            const char* bar = m->o->ascii ? "|" : "\xe2\x94\x82";
            bars(m, qd, 0);
            EXP(m, bar);
            for (j = 0; j < nc; j++) {
                EXP(m, " ");
                EXP(m, CELL[v[i][j]]);
                for (k = (uint32_t)CW[v[i][j]]; k < (uint32_t)w[j]; k++)
                    EXP(m, " ");
                EXP(m, " ");
                EXP(m, bar);
            }
            EXP(m, "\n");
        }
    }
}

static void gap(model_t* m, uint32_t qd)
{
    DOC(m, "\n");
    bars(m, qd, 1);
    EXP(m, "\n");
}

static size_t strip(const char* s, size_t n, char* out)
{
    size_t i, w = 0;
    for (i = 0; i < n; i++) {
        if (s[i] == 0x1b && i + 1 < n) {
            if (s[i + 1] == '[') {
                while (i < n && s[i] != 'm')
                    i++;
            } else {
                for (i += 2; i + 1 < n && !(s[i] == 0x1b && s[i + 1] == '\\'); i++)
                    ;
                i++;
            }
            continue;
        }
        out[w++] = s[i];
    }
    return w;
}

static void model_case(src_t* s, const tf_md_t* o)
{
    static model_t m;
    uint32_t i, blocks = 1 + take(s, 6), prev = 99;
    dyn_sb_t out;
    int headings = 0, links;
    tf_md_t p = *o;
    m.nd = m.ne = 0;
    m.doc[0] = m.exp[0] = 0;
    p.profile.depth = ANSI_DEPTH_NONE;
    m.o = &p;
    for (i = 0; i < blocks; i++) {
        uint32_t kind = take(s, 8), qd = take(s, 3) ? 0 : 1 + take(s, 3);
        if (kind == prev && (kind == 2 || kind == 3))
            kind = 0;
        prev = kind;
        if (i)
            gap(&m, 0);
        if (kind == 1) {
            gen_heading(s, &m, qd);
            headings = 1;
        } else if (kind == 2 || kind == 3)
            gen_list(s, &m, qd, kind == 3);
        else if (kind == 4)
            gen_code(s, &m, qd);
        else if (kind == 5)
            gen_hr(&m, qd);
        else if (kind == 6)
            gen_table(s, &m, qd);
        else {
            gen_para(s, &m, qd);
            if (qd && take(s, 2)) {
                uint32_t k;
                for (k = 0; k < qd; k++)
                    DOC(&m, ">");
                DOC(&m, "\n");
                bars(&m, qd, 1);
                EXP(&m, "\n");
                gen_para(s, &m, qd);
            }
        }
    }
    dyn_sb_init(&out);
    if (tf_markdown(m.doc, m.nd, &p, &out))
        die("render failed", m.doc, m.nd, NULL, 0);
    if (out.n != m.ne || memcmp(out.p, m.exp, m.ne)) {
        fprintf(stderr, "--- expected (width %u a11y %d ascii %d)\n%s", p.width, p.a11y, p.ascii, m.exp);
        die("output differs from the reference model", m.doc, m.nd, out.p, out.n);
    }
    links = has_bytes(m.doc, m.nd, "[bb](");
    if (!o->a11y && o->profile.depth != ANSI_DEPTH_NONE && !headings && !(links && o->links)) {
        static char bare[EXP_MAX * 8];
        dyn_sb_t st;
        size_t bn;
        dyn_sb_init(&st);
        if (tf_markdown(m.doc, m.nd, o, &st) || st.n > sizeof bare)
            die("styled render failed", m.doc, m.nd, NULL, 0);
        check_stream(m.doc, m.nd, o, st.p, st.n);
        bn = strip(st.p, st.n, bare);
        if (bn != m.ne || memcmp(bare, m.exp, bn))
            die("styled output differs from plain once the sequences are removed", m.doc, m.nd, bare, bn);
        dyn_sb_free(&st);
    }
    dyn_sb_free(&out);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    src_t s = { data, size, 0 };
    tf_md_t o;
    uint32_t mode, depth;
    static const int DEPTH[] = { 0, 4, 8, 24 };
    memset(&o, 0, sizeof o);
    mode = take(&s, 2);
    depth = take(&s, 4);
    o.profile.depth = DEPTH[depth];
    o.profile.caps = ANSI_CAP_MODERN;
    o.links = take(&s, 4) != 0;
    o.ascii = take(&s, 4) == 0;
    o.a11y = take(&s, 4) == 0;
    if (mode) {
        o.width = take(&s, 8) ? 1 + take(&s, 100) : 1 + take(&s, TF_WIDTH_MAX / 64);
        raw_case(&s, &o);
    } else {
        o.width = 24 + take(&s, 60);
        model_case(&s, &o);
    }
    return 0;
}
