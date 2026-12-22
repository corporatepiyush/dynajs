// covers: c:src/core/markdown/markdown.c c:src/core/htmlkit/htmlkit-text.c -- every allocation of a Markdown render fails in turn
// core/markdown and htmlkit are compiled with malloc/calloc/realloc/free renamed to the counting ones below. For each
// document and option set, allocation N fails for N = 1.. until a render is not refused: a refused render returns -1 or
// the unrefused output (never a shorter one with success), and frees everything but the Unicode tables kept for life.
#include "markdown/markdown.h"
#include "simdk/simdk.h"

#include <stdio.h>
#include <string.h>

static long fail_at, live, refused;

static void* keep(void* p)
{
    live += p != NULL;
    return p;
}

static int refuse(void)
{
    if (fail_at > 0 && --fail_at == 0) {
        refused++;
        return 1;
    }
    return 0;
}

void* t_malloc(size_t n) { return refuse() ? NULL : keep(malloc(n)); }
void* t_calloc(size_t a, size_t b) { return refuse() ? NULL : keep(calloc(a, b)); }
void* t_realloc(void* p, size_t n)
{
    int fresh = p == NULL;
    void* q;
    if (refuse())
        return NULL;
    q = realloc(p, n);
    live += fresh && q;
    return q;
}
void t_free(void* p)
{
    live -= p != NULL;
    free(p);
}

static int fails, checks;

static const char DOC[] = "# Title *em* \xc2\xab q \xc2\xbb\n\n# Title *em* \xc2\xab q \xc2\xbb\n\n"
                          "para **strong** `code` ~~gone~~ [ref] [link](http://a.example/x \"t\") ![img](/p.png)\n"
                          "line  \nbreak\\\nmore <http://auto.example> <a@b.example> &amp; <span>raw</span>\n"
                          "see www.example.com/a(b) and https://example.org/q?x=1. or mail me@example.net\n\n"
                          "- [ ] open task\n- [x] done **task**\n\n- loose [X] not a task\n\n  second\n\n"
                          "1. one\n2. two\n   - nested\n\n> quote\n> > deeper\n\n"
                          "| a | b |\n|:--|--:|\n| 1\\|x | [ref] |\n\n```js\nx < 1\n```\n\n    indented\n\n<div>\nhtml\n</div>\n\n"
                          "[ref]: /target \"Title\"\n";

static int render(const char* doc, size_t len, int mode, hb_t* out)
{
    if (mode == 4)
        return dyn_md_render_html_raw_urls(doc, len, out);
    if (mode == 5)
        return dyn_md_render_html_autolinks(doc, len, 0, 0, out);
    return dyn_md_render_html(doc, len, mode & 1, mode >> 1, out);
}

static void sweep(const char* name, const char* doc, size_t len, int mode)
{
    hb_t want, got;
    long n, base, bad = 0, silent = 0, leaked = 0;
    int rc;
    fail_at = 0;
    rc = render(doc, len, mode, &want);
    checks++;
    if (rc) {
        fails++;
        printf("FAIL: %s mode %d: the unrefused render failed\n", name, mode);
        return;
    }
    base = live - (want.p != NULL);
    for (n = 1; n < 100000; n++) {
        long before = refused;
        fail_at = n;
        rc = render(doc, len, mode, &got);
        fail_at = 0;
        if (!rc && (got.n != want.n || (got.n && memcmp(got.p, want.p, got.n)))) {
            silent++;
            if (silent == 1)
                printf("first wrong success at allocation %ld: %zu bytes, want %zu\n", n, got.n, want.n);
        }
        if (rc && rc != -1)
            bad++;
        t_free(got.p);
        if (live - (want.p != NULL) != base)
            leaked++;
        if (refused == before)
            break;
    }
    t_free(want.p);
    if (silent || bad || leaked || n < 2) {
        fails++;
        printf("FAIL: %s mode %d: %ld wrong successes, %ld bad codes, %ld leaking runs, %ld allocations\n", name, mode, silent, bad, leaked, n - 1);
    }
}

int main(void)
{
    static char big[20000];
    static const char uni[] = "\xe2\x80\x94*a*\xe2\x80\x94 \xe2\x82\xac**b**\xe2\x82\xac";
    static const char nul[] = "a\0b *c*\0";
    size_t i, k = 0;
    long n;
    int mode;

    simd_init();
    for (n = 1; n < 100000; n++) {
        hb_t out;
        long before = refused;
        int rc;
        fail_at = n;
        rc = dyn_md_render_html(uni, sizeof uni - 1, 0, 0, &out);
        fail_at = 0;
        t_free(out.p);
        if (refused == before)
            break;
        if (!rc) {
            fails++;
            printf("FAIL: a refused allocation before the Unicode tables exist still reports success (n=%ld)\n", n);
        }
    }
    printf("unicode table init: %ld allocations swept\n", n - 1);
    for (i = 0; k + sizeof DOC < sizeof big && i < 12; i++, k += sizeof DOC - 1)
        memcpy(big + k, DOC, sizeof DOC - 1);
    for (mode = 0; mode <= 5; mode++) {
        sweep("document", DOC, sizeof DOC - 1, mode);
        sweep("unicode punctuation", uni, sizeof uni - 1, mode);
        sweep("embedded NUL", nul, sizeof nul - 1, mode);
        sweep("long document", big, k, mode);
        sweep("empty", "", 0, mode);
    }
    printf("test_markdown_oom: %d sweeps, %d failed, %ld refusals\n", checks, fails, refused);
    return fails != 0;
}
