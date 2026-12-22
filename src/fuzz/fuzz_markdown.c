#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-markdown.h"

#define DOC_MAX 65536
#define TREE_DEPTH 6

typedef struct {
    const uint8_t* p;
    size_t n, pos;
} src_t;

typedef struct {
    char p[DOC_MAX];
    size_t n;
} text_t;

typedef struct {
    char p[256];
    size_t n;
    int quote;
} indent_t;

static uint32_t take(src_t* s, uint32_t n)
{
    uint32_t v = s->pos < s->n ? s->p[s->pos++] : 0;
    return n ? v % n : 0;
}

static void die(const char* why, const char* doc, size_t dn, const char* got, size_t gn, const char* want, size_t wn)
{
    fprintf(stderr, "oracle: %s\n--- doc (%zu)\n%.*s\n--- got (%zu)\n%.*s\n--- want (%zu)\n%.*s\n", why, dn, (int)dn, doc,
        gn, (int)gn, got ? got : "", wn, (int)wn, want ? want : "");
    abort();
}

static void add(text_t* t, const char* s)
{
    size_t k = strlen(s);
    if (t->n + k < sizeof t->p) {
        memcpy(t->p + t->n, s, k);
        t->n += k;
    }
}

static void line_start(text_t* doc, indent_t* in)
{
    if (doc->n + in->n < sizeof doc->p) {
        memcpy(doc->p + doc->n, in->p, in->n);
        doc->n += in->n;
    }
}

static const char* const WORDS[] = { "alpha", "beta", "Gamma", "x", "d\xc3\xa9", "\xe5\x90\x8d", "zz9" };

static const char* word(src_t* s)
{
    return WORDS[take(s, 7)];
}

static void inline_atom(src_t* s, text_t* md, text_t* html, int depth, int linked)
{
    const char* w = word(s);
    switch (take(s, depth >= 2 ? 6 : linked ? 9 : 10)) {
    case 0:
    case 1:
        add(md, w);
        add(html, w);
        break;
    case 2:
        add(md, "`");
        add(md, w);
        add(md, "<*>`");
        add(html, "<code>");
        add(html, w);
        add(html, "&lt;*&gt;</code>");
        break;
    case 3:
        add(md, "&amp;");
        add(html, "&amp;");
        break;
    case 4:
        add(md, "\\*");
        add(md, w);
        add(html, "*");
        add(html, w);
        break;
    case 5:
        add(md, "<http://e.com/");
        add(md, "p>");
        add(html, "<a href=\"http://e.com/p\">http://e.com/p</a>");
        break;
    case 6:
    case 7:
    case 8: {
        static const char* const MARK[] = { "*", "**", "~~" };
        static const char* const OPEN[] = { "<em>", "<strong>", "<del>" };
        static const char* const CLOSE[] = { "</em>", "</strong>", "</del>" };
        int k = (int)take(s, 3);
        add(md, "w ");
        add(html, "w ");
        add(md, MARK[k]);
        add(html, OPEN[k]);
        add(md, w);
        add(md, " ");
        add(html, w);
        add(html, " ");
        inline_atom(s, md, html, depth + 1, linked);
        add(md, " ");
        add(md, w);
        add(md, MARK[k]);
        add(html, " ");
        add(html, w);
        add(html, CLOSE[k]);
        break;
    }
    default: {
        int ref = (int)take(s, 2);
        add(md, "[");
        add(html, ref ? "<a href=\"/r\" title=\"T\">" : "<a href=\"/u\">");
        inline_atom(s, md, html, depth + 1, 1);
        add(md, ref ? "][Ref]" : "](/u)");
        add(html, "</a>");
        break;
    }
    }
}

static void inline_line(src_t* s, text_t* md, text_t* html)
{
    uint32_t i, k = 1 + take(s, 4);
    for (i = 0; i < k; i++) {
        if (i) {
            add(md, " ");
            add(html, " ");
        }
        inline_atom(s, md, html, 0, 0);
    }
}

static void paragraph(src_t* s, text_t* md, indent_t* in, const char* nl, text_t* html)
{
    uint32_t i, k = 1 + take(s, 3);
    for (i = 0; i < k; i++) {
        int hard = i + 1 < k && take(s, 4) == 0;
        if (!i || !in->quote || take(s, 3))
            line_start(md, in);
        inline_line(s, md, html);
        if (hard)
            add(md, take(s, 2) ? "  " : "\\");
        add(md, nl);
        if (i + 1 < k)
            add(html, hard ? "<br>\n" : "\n");
    }
}

static void blank_line(text_t* md, indent_t* in, const char* nl)
{
    if (in->quote)
        line_start(md, in);
    add(md, nl);
}

static void cr(text_t* html)
{
    if (html->n && html->p[html->n - 1] != '\n')
        add(html, "\n");
}

static void blocks(src_t* s, text_t* md, indent_t* in, const char* nl, text_t* html, int depth, int tight);

static void block(src_t* s, text_t* md, indent_t* in, const char* nl, text_t* html, int depth, int tight, int kind)
{
    size_t held = in->n;
    int quote = in->quote;
    switch (kind) {
    case 0:
        if (!tight) {
            cr(html);
            add(html, "<p>");
        }
        paragraph(s, md, in, nl, html);
        if (!tight)
            add(html, "</p>\n");
        break;
    case 1: {
        char tag[16];
        int lvl = 1 + (int)take(s, 6);
        cr(html);
        line_start(md, in);
        add(md, &"######"[6 - lvl]);
        add(md, " ");
        snprintf(tag, sizeof tag, "<h%d>", lvl);
        add(html, tag);
        inline_line(s, md, html);
        add(md, nl);
        snprintf(tag, sizeof tag, "</h%d>\n", lvl);
        add(html, tag);
        break;
    }
    case 2: {
        uint32_t i, k = take(s, 4);
        const char* f = take(s, 2) ? "```" : "~~~~";
        static const char* const CODE[] = { "a < b && c", "", "  - not a list", "> not a quote", "[x](y)", "*not emphasis*" };
        cr(html);
        add(html, "<pre><code>");
        line_start(md, in);
        add(md, f);
        add(md, nl);
        for (i = 0; i < k; i++) {
            const char* c = CODE[take(s, 6)];
            const char* e;
            line_start(md, in);
            add(md, c);
            add(md, nl);
            for (e = c; *e; e++) {
                char one[2] = { *e, 0 };
                add(html, *e == '<' ? "&lt;" : *e == '>' ? "&gt;"
                        : *e == '&'                      ? "&amp;"
                                                         : one);
            }
            add(html, "\n");
        }
        line_start(md, in);
        add(md, f);
        add(md, nl);
        add(html, "</code></pre>\n");
        break;
    }
    case 3:
        cr(html);
        line_start(md, in);
        add(md, take(s, 2) ? "***" : "___");
        add(md, nl);
        add(html, "<hr>\n");
        break;
    case 4:
        cr(html);
        add(html, "<blockquote>\n");
        if (in->n + 2 < sizeof in->p) {
            memcpy(in->p + in->n, "> ", 2);
            in->n += 2;
            in->quote = 1;
        }
        blocks(s, md, in, nl, html, depth + 1, 0);
        in->n = held;
        in->quote = quote;
        cr(html);
        add(html, "</blockquote>\n");
        break;
    default: {
        int ordered = (int)take(s, 2), loose = (int)take(s, 2);
        uint32_t i, items = 1 + take(s, 3), start = ordered ? take(s, 20) : 0;
        const char* bullet = take(s, 2) ? "-" : "+";
        if (items < 2)
            loose = 0;
        if (tight && ordered)
            start = 1;
        cr(html);
        if (!ordered) {
            add(html, "<ul>\n");
        } else if (start == 1) {
            add(html, "<ol>\n");
        } else {
            char tag[32];
            snprintf(tag, sizeof tag, "<ol start=\"%u\">\n", start);
            add(html, tag);
        }
        for (i = 0; i < items; i++) {
            char marker[16];
            indent_t sub = *in;
            size_t w, at;
            if (loose && i)
                blank_line(md, in, nl);
            if (ordered)
                snprintf(marker, sizeof marker, "%u. ", start + i);
            else
                snprintf(marker, sizeof marker, "%s ", bullet);
            w = strlen(marker);
            line_start(md, in);
            add(md, marker);
            if (sub.n + w < sizeof sub.p) {
                memset(sub.p + sub.n, ' ', w);
                sub.n += w;
            }
            add(html, "<li>");
            if (!loose) {
                at = md->n;
                paragraph(s, md, &sub, nl, html);
                memmove(md->p + at, md->p + at + sub.n, md->n - at - sub.n);
                md->n -= sub.n;
            } else {
                cr(html);
                add(html, "<p>");
                at = md->n;
                paragraph(s, md, &sub, nl, html);
                memmove(md->p + at, md->p + at + sub.n, md->n - at - sub.n);
                md->n -= sub.n;
                add(html, "</p>\n");
            }
            if (depth < TREE_DEPTH && take(s, 3) == 0) {
                if (loose)
                    blank_line(md, &sub, nl);
                block(s, md, &sub, nl, html, depth + 1, !loose, take(s, 2) ? 5 : 2);
            }
            add(html, "</li>\n");
        }
        add(html, ordered ? "</ol>\n" : "</ul>\n");
        break;
    }
    }
}

static void blocks(src_t* s, text_t* md, indent_t* in, const char* nl, text_t* html, int depth, int tight)
{
    uint32_t i, k = 1 + take(s, 3);
    int last = -1;
    for (i = 0; i < k && (!i || s->pos < s->n); i++) {
        int kind = (int)take(s, depth < TREE_DEPTH ? 6 : 4);
        if (kind == 5 && last == 5)
            kind = 0;
        if (i)
            blank_line(md, in, nl);
        block(s, md, in, nl, html, depth, tight, kind);
        last = kind;
    }
}

static void model_case(src_t* s)
{
    static text_t md, want;
    static const char def[] = "[ref]: /r \"T\"";
    indent_t in;
    const char* nl = take(s, 4) == 0 ? "\r\n" : "\n";
    hb_t got;
    md.n = want.n = 0;
    memset(&in, 0, sizeof in);
    blocks(s, &md, &in, nl, &want, 0, 0);
    add(&md, nl);
    add(&md, def);
    add(&md, nl);
    if (md.n + 512 >= sizeof md.p || want.n + 512 >= sizeof want.p)
        return;
    if (dyn_md_render_html(md.p, md.n, 0, 0, &got))
        die("render failed", md.p, md.n, "", 0, want.p, want.n);
    if (got.n != want.n || (want.n && memcmp(got.p, want.p, want.n)))
        die("reference model mismatch", md.p, md.n, (const char*)got.p, got.n, want.p, want.n);
    hb_free(&got);
}

static const char* const TAGS[] = { "a", "blockquote", "br", "code", "del", "em", "h1", "h2", "h3", "h4", "h5", "h6", "hr",
    "img", "input", "li", "ol", "p", "pre", "strong", "table", "tbody", "td", "th", "thead", "tr", "ul" };

static int allowed_href(const char* u, size_t n)
{
    static const char* const S[] = { "http", "https", "mailto", "ftp" };
    size_t i, j, k;
    for (i = 0; i < n && u[i] != ':' && u[i] != '/' && u[i] != '?' && u[i] != '#'; i++)
        ;
    if (i == n || u[i] != ':' || !i)
        return 1;
    if (!((u[0] | 32) >= 'a' && (u[0] | 32) <= 'z'))
        return 1;
    for (j = 1; j < i; j++)
        if (!((u[j] | 32) >= 'a' && (u[j] | 32) <= 'z') && !(u[j] >= '0' && u[j] <= '9') && !strchr("+-.", u[j]))
            return 1;
    for (k = 0; k < 4; k++) {
        for (j = 0; S[k][j] && j < i && (u[j] | 32) == S[k][j]; j++)
            ;
        if (j == i && !S[k][j])
            return 1;
    }
    return 0;
}

static int url_bytes_ok(const char* u, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if ((unsigned char)u[i] <= 0x20 || (unsigned char)u[i] >= 0x7f || (u[i] == '&' && (n - i < 5 || memcmp(u + i, "&amp;", 5))))
            return 0;
    return 1;
}

static void check_safe(const char* doc, size_t dn, const char* h, size_t n)
{
    uint8_t open[8 * MD_NEST_MAX];
    size_t depth = 0, i = 0;
    while (i < n) {
        size_t j, name, k, t;
        int closing;
        if (!h[i])
            die("NUL in the output", doc, dn, h, n, NULL, 0);
        if (h[i] != '<') {
            i++;
            continue;
        }
        closing = i + 1 < n && h[i + 1] == '/';
        name = i + 1 + (size_t)closing;
        for (j = name; j < n && ((h[j] >= 'a' && h[j] <= 'z') || (h[j] >= '0' && h[j] <= '9')); j++)
            ;
        for (t = 0; t < sizeof TAGS / sizeof TAGS[0]; t++)
            if (strlen(TAGS[t]) == j - name && !memcmp(TAGS[t], h + name, j - name))
                break;
        if (t == sizeof TAGS / sizeof TAGS[0])
            die("a tag the renderer does not own", doc, dn, h, n, NULL, 0);
        for (k = j; k < n && h[k] != '>'; k++) {
            size_t a, v, e;
            if (h[k] != ' ')
                die("junk inside a tag", doc, dn, h, n, NULL, 0);
            for (a = k + 1; a < n && h[a] >= 'a' && h[a] <= 'z'; a++)
                ;
            if (a + 1 >= n || h[a] != '=' || h[a + 1] != '"')
                die("an attribute without a quoted value", doc, dn, h, n, NULL, 0);
            for (v = e = a + 2; e < n && h[e] != '"'; e++)
                if (h[e] == '<' || h[e] == '>')
                    die("an unescaped bracket in an attribute", doc, dn, h, n, NULL, 0);
            if (e >= n)
                die("an unterminated attribute", doc, dn, h, n, NULL, 0);
            if (((a - k - 1 == 4 && !memcmp(h + k + 1, "href", 4)) || (a - k - 1 == 3 && !memcmp(h + k + 1, "src", 3)))
                && (!url_bytes_ok(h + v, e - v) || !allowed_href(h + v, e - v)))
                die("a refused scheme or an unencoded byte reached a URL", doc, dn, h, n, NULL, 0);
            k = e;
        }
        if (k >= n)
            die("an unterminated tag", doc, dn, h, n, NULL, 0);
        if (strcmp(TAGS[t], "br") && strcmp(TAGS[t], "hr") && strcmp(TAGS[t], "img") && strcmp(TAGS[t], "input")) {
            if (closing) {
                if (!depth || open[depth - 1] != t)
                    die("tags do not nest", doc, dn, h, n, NULL, 0);
                depth--;
            } else if (depth < sizeof open) {
                open[depth++] = (uint8_t)t;
            } else {
                return;
            }
        }
        i = k + 1;
    }
    if (depth)
        die("a tag is left open", doc, dn, h, n, NULL, 0);
}

static int nested_links(const char* h, size_t n)
{
    size_t i;
    int in = 0, nested = 0;
    for (i = 0; i + 3 < n; i++) {
        if (h[i] != '<')
            continue;
        if (h[i + 1] == 'a' && h[i + 2] == ' ')
            nested += in++ > 0;
        if (h[i + 1] == '/' && h[i + 2] == 'a' && h[i + 3] == '>')
            in--;
    }
    return nested;
}

static void raw_case(src_t* s)
{
    static const char* const TOK[] = { "*", "_", "**", "~~", "`", "```", "~~~", "[", "]", "(", ")", "](", "![", "<", ">",
        "\\", "&", ";", "&amp;", "&#", "x", " ", "  ", "\n", "\n\n", "\r", "\t", "    ", "> ", "- ", "1. ", "2) ", "* ", "#",
        "# ", "=", "-", "---", "|", "|-|", ":", "\"", "'", "[a]: ", "[a]", "javascript:", "http://", "a@b.c", "<!--", "-->",
        "<div>", "</div>", "<a href='", "<?", "<![CDATA[", "]]>", "\xc3\xa9", "\xef\xbc\x88", "%6A", "www.", "@a.bc",
        "[ ] ", "[x] ", "https://", "mailto:", ".com", "(" };
    static char doc[DOC_MAX];
    size_t n = 0;
    int mode = (int)take(s, 2), raw = (int)take(s, 4) == 0, ids = (int)take(s, 2);
    hb_t out, again;
    int nested;
    if (mode) {
        while (s->pos < s->n && n + 16 < sizeof doc) {
            const char* t = TOK[take(s, sizeof TOK / sizeof TOK[0])];
            size_t k = strlen(t);
            memcpy(doc + n, t, k);
            n += k;
        }
    } else {
        n = s->n - s->pos < sizeof doc ? s->n - s->pos : sizeof doc;
        memcpy(doc, s->p + s->pos, n);
    }
    {
        char* exact = (char*)malloc(n ? n : 1);
        if (!exact)
            return;
        memcpy(exact, doc, n);
        if (dyn_md_render_html(exact, n, raw, ids, &out) || dyn_md_render_html(exact, n, raw, ids, &again))
            die("render failed", doc, n, "", 0, NULL, 0);
        if (out.n != again.n || (out.n && memcmp(out.p, again.p, out.n)))
            die("two renders differ", doc, n, (const char*)out.p, out.n, (const char*)again.p, again.n);
        if (!raw)
            check_safe(doc, n, (const char*)out.p, out.n);
        if (out.n > 64 * n + 8 * 100000 + 65536)
            die("output is not linear in the input", doc, n, "", 0, NULL, 0);
        hb_free(&again);
        nested = nested_links((const char*)out.p, out.n);
        if (dyn_md_render_html_autolinks(exact, n, raw, ids, &again))
            die("autolink render failed", doc, n, "", 0, NULL, 0);
        if (!raw) {
            check_safe(doc, n, (const char*)again.p, again.n);
            if (nested_links((const char*)again.p, again.n) > nested)
                die("an autolink inside a link", doc, n, (const char*)again.p, again.n, NULL, 0);
        }
        if (again.n > 64 * n + 8 * 100000 + 65536)
            die("autolink output is not linear in the input", doc, n, "", 0, NULL, 0);
        hb_free(&again);
        if (dyn_md_render_html_raw_urls(exact, n, &again))
            die("raw render failed", doc, n, "", 0, NULL, 0);
        hb_free(&again);
        hb_free(&out);
        free(exact);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    src_t s = { data, size, 0 };
    simd_init();
    if (take(&s, 2))
        raw_case(&s);
    else
        model_case(&s);
    return 0;
}
