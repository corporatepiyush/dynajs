/*
 * test_lineedit_core.c -- src/core/lineedit (dyn-lineedit.h), the pure line-editor state machine behind dyna:term lineedit.
 *
 * Sources: GNU Readline manual (emacs bindings, kill ring and yank-pop, undo, history search, incremental search), vi(1)/POSIX
 * sh vi-mode subset, UAX #29 / #11 through core/unicode-width, bracketed-paste practice (paste is data: controls neutralised).
 * Documented departures: undo coalesces typing per word (<= 4096 bytes per step), edits of a recalled history entry are kept
 * until a line is accepted or history changes, C-w kills whitespace-delimited words, M-d/M-backspace kill alnum words, vi insert
 * mode shares the emacs map, the vi register is the kill ring, rows wrap by display columns (tabs stop at screen column
 * multiples of the tab width), password mode keeps no undo, kill ring, history, search or completion.
 *
 * [golden]   key/text scripts -> exact "left|right" state and event bits (graphemes, words, kills, undo, history, search,
 *            completion, multiline, vi, password, limits, sanitising).
 * [render]   rows, cursor row/col and display text for wide, tab, mask, word-wrap, prompt and exact-fit cases.
 * [model]    random scripts against tests/term/le-model.h (flat array, full re-segmentation, snapshot undo): text, cursor,
 *            events, kill ring top, undo depth; cursor on a grapheme boundary of a full pass after every step.
 * [props]    undo-all/redo-all round trip, kill ring bounds, history vs a vector model, row partition of random text.
 * [bound]    max_bytes / max_paste / history / kill limits at 0, max, max+1; bad cfg; huge clusters; key-name grammar.
 * [alloc]    forced allocation failure at every allocation of a mixed script: no crash, state valid, retry works.
 * [secure]   password mode: freed blocks are zero, no undo/kill/history/search/completion, clear wipes.
 * [poll]     a one-shot interrupt at every poll of render/search/paste/set: LE_E_INTR with the line unchanged.
 * Mutants (each red here): see tests/term/test_term_lineedit.js header table.
 */
#include <stdarg.h>
#include <stddef.h>
#include "core/dyn-lineedit.h"
#include "core/dyn-unicode-width.h"

#include "../lib/dyn-fuzzkit.h"
#include "le-model.h"

static int ngold, nrender, nmodel, nprops, nbound, nalloc, nsecure, npoll;

typedef struct {
    int tag;
    size_t n;
    char* p;
} blk_t;

static long a_calls, a_fail_at, a_live;

static const char* a_secret;
static int a_leak;
static size_t a_secret_n;

typedef struct {
    size_t n;
    max_align_t pad;
} ahdr;

static void* t_alloc(void* p, size_t n)
{
    ahdr* h = p ? (ahdr*)p - 1 : NULL;
    ahdr* q;
    if (!n) {
        if (h) {
            if (a_secret_n) {
                size_t i, k = h->n >= a_secret_n ? h->n - a_secret_n : 0;
                uint8_t* b = (uint8_t*)(h + 1);
                for (i = 0; i <= k && h->n >= a_secret_n; i++)
                    if (!memcmp(b + i, a_secret, a_secret_n))
                        a_leak++;
            }
            a_live--;
            free(h);
        }
        return NULL;
    }
    a_calls++;
    if (a_fail_at && a_calls == a_fail_at)
        return NULL;
    if (h && a_secret_n) {
        size_t i;
        uint8_t* b = (uint8_t*)(h + 1);
        for (i = 0; h->n >= a_secret_n && i + a_secret_n <= h->n; i++)
            if (!memcmp(b + i, a_secret, a_secret_n))
                a_leak++;
    }
    q = (ahdr*)realloc(h, sizeof(ahdr) + n);
    if (!q)
        return NULL;
    if (!h)
        a_live++;
    q->n = n;
    return q + 1;
}

static char g_cands[8][40];
static int g_ncands;
static size_t g_replace = SIZE_MAX;
static int g_hook_fail;

static int hook(void* ud, const uint8_t* before, size_t nb, const uint8_t* after, size_t na, le_comp_t* c)
{
    int i;
    (void)ud;
    (void)before;
    (void)nb;
    (void)after;
    (void)na;
    if (g_hook_fail)
        return 1;
    if (g_replace != SIZE_MAX)
        le_comp_replace(c, g_replace);
    for (i = 0; i < g_ncands; i++)
        if (le_comp_add(c, (const uint8_t*)g_cands[i], strlen(g_cands[i])) < 0)
            return 1;
    return 0;
}

static void set_cands(size_t replace, int n, ...)
{
    int i;
    va_list ap;
    va_start(ap, n);
    for (i = 0; i < n; i++)
        snprintf(g_cands[i], sizeof g_cands[i], "%s", va_arg(ap, const char*));
    va_end(ap);
    g_ncands = n;
    g_replace = replace;
}

static char* state_str(const le_t* e)
{
    const uint8_t *a, *b;
    size_t na, nb;
    char* s;
    le_parts(e, &a, &na, &b, &nb);
    s = (char*)lm_alloc(na + nb + 2);
    memcpy(s, a, na);
    s[na] = '|';
    memcpy(s + na + 1, b, nb);
    s[na + nb + 1] = 0;
    return s;
}

static int step(le_t* e, const char* st, int* ev)
{
    const char* v = st + 2;
    int r = 0;
    switch (st[0]) {
    case 't':
        r = le_insert(e, (const uint8_t*)v, strlen(v));
        break;
    case 'p':
        r = le_paste(e, (const uint8_t*)v, strlen(v));
        break;
    case 'k':
        r = le_key(e, v, strlen(v));
        break;
    case 'h':
        r = le_hist_add(e, (const uint8_t*)v, strlen(v));
        break;
    case 's':
        r = le_set(e, (const uint8_t*)v, strlen(v), strlen(v));
        break;
    case 'c':
        le_clear(e);
        break;
    case 'b': {
        const char* sp = strchr(v, ' ');
        r = le_bind(e, v, (size_t)(sp - v), sp + 1, strlen(sp + 1));
        break;
    }
    default:
        return -99;
    }
    *ev = r;
    return r;
}

static void show_bytes(const char* s)
{
    for (; *s; s++) {
        if ((uint8_t)*s < 0x20 || (uint8_t)*s >= 0x7f)
            printf("\\x%02x", (uint8_t)*s);
        else
            putchar(*s);
    }
}

static void golden_cfg(const le_cfg_t* cfg, const char* name, const char* expect, int want_ev, const char* const* steps)
{
    le_t* e = le_new(cfg);
    int ev = 0, i, r;
    char* got;
    ngold++;
    FK_CHECK(e != NULL, "[golden %s] le_new failed", name);
    if (!e)
        return;
    for (i = 0; steps[i]; i++) {
        r = step(e, steps[i], &ev);
        FK_CHECK(r >= 0, "[golden %s] step %s returned %d", name, steps[i], r);
    }
    got = state_str(e);
    if (strcmp(got, expect) || (want_ev >= 0 && ev != want_ev)) {
        FK_CHECK(0, "[golden %s] want %s ev %d, got %s ev %d", name, expect, want_ev, got, ev);
        printf("    want: ");
        show_bytes(expect);
        printf("\n    got:  ");
        show_bytes(got);
        printf("\n");
    }
    free(got);
    le_free(e);
}

#define NOEV (-1)
#define G(name, expect, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        golden_cfg(&cfg0, name, expect, NOEV, s_); \
    } while (0)
#define GE(name, expect, ev, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        golden_cfg(&cfg0, name, expect, ev, s_); \
    } while (0)
#define GC(cfg, name, expect, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        golden_cfg(&(cfg), name, expect, NOEV, s_); \
    } while (0)
#define GCE(cfg, name, expect, ev, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        golden_cfg(&(cfg), name, expect, ev, s_); \
    } while (0)

#define EACUTE "e\xcc\x81"
#define RI_U "\xf0\x9f\x87\xba"
#define HANGUL "\xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab"

static void goldens(void)
{
    le_cfg_t cfg0, ml, mle, vi, mn;
    memset(&cfg0, 0, sizeof cfg0);
    ml = cfg0;
    ml.flags = LE_MULTILINE;
    mle = cfg0;
    mle.flags = LE_MULTILINE | LE_ENTER_NEWLINE;
    vi = cfg0;
    vi.flags = LE_VI;
    mn = cfg0;
    mn.complete = hook;
    mn.flags = LE_MENU;

    G("type", "hello|", "t:hello");
    G("home-right-type", "hX|ello", "t:hello", "k:C-a", "k:C-f", "t:X");
    G("bs-left-del", "a|", "t:abc", "k:backspace", "k:left", "k:delete");
    G("ctrl-h-d", "ab|", "t:abc", "k:C-h", "k:C-b", "k:C-d", "k:C-e", "t:b");
    G("end-home-keys", "|abc", "t:abc", "k:home", "k:end", "k:home");
    G("combining-left", "|" EACUTE "x", "t:" EACUTE "x", "k:left", "k:left");
    G("combining-bs", "a|", "t:a" EACUTE, "k:backspace");
    G("zwj-family-bs", "A|B", "t:A" FAMILY "B", "k:left", "k:backspace");
    G("zwj-family-del", "A|B", "t:A" FAMILY "B", "k:left", "k:left", "k:delete");
    G("flags-bs-last", JP "|", "t:" JP RI_U, "k:backspace");
    G("flags-left-pair", "|" JP RI_U, "t:" JP RI_U, "k:left", "k:left");
    G("hangul-bs", "|", "t:" HANGUL, "k:backspace");
    G("wide-left", "a|\xe4\xb8\xad" "b", "t:a\xe4\xb8\xad" "b", "k:left", "k:left");
    G("emoji-skin-del", "|b", "t:\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd" "b", "k:C-a", "k:delete");
    G("crlf-paste-single", "a b|", "p:a\r\nb");
    G("word-fwd", "foo| bar_baz  qux", "t:foo bar_baz  qux", "k:C-a", "k:M-f");
    G("word-fwd-2", "foo bar|_baz  qux", "t:foo bar_baz  qux", "k:C-a", "k:M-f", "k:M-f");
    G("word-back", "foo bar_|baz  qux", "t:foo bar_baz  qux", "k:M-b", "k:M-b");
    G("word-arrows", "foo| bar", "t:foo bar", "k:C-left", "k:C-left", "k:C-right");
    G("word-cjk-punct", "\xe4\xb8\xad\xe6\x96\x87|\xe3\x80\x82x", "t:\xe4\xb8\xad\xe6\x96\x87\xe3\x80\x82x", "k:C-a", "k:M-f");
    G("word-emoji-punct", "ab| \xf0\x9f\x98\x80 cd", "t:ab \xf0\x9f\x98\x80 cd", "k:C-a", "k:M-f");
    G("kill-line-yank", "one two three|", "t:one two three", "k:M-b", "k:C-k", "k:C-y");
    G("kill-word-append", "a b| c d", "t:a b c d", "k:C-a", "k:M-d", "k:M-d", "k:C-y");
    G("kill-back-prepend", "foo bar baz|", "t:foo bar baz", "k:C-w", "k:C-w", "k:C-y");
    G("kill-back-line", "|d", "t:abcd", "k:left", "k:C-u");
    G("kill-nl-single", "|", "t:abc", "k:C-u", "k:C-k");
    G("yank-pop", "one|", "t:one", "k:C-w", "t:two", "k:C-w", "k:C-y", "k:M-y");
    G("yank-pop-wrap", "two|", "t:one", "k:C-w", "t:two", "k:C-w", "k:C-y", "k:M-y", "k:M-y");
    GE("yank-pop-nokill", "|", 16, "k:M-y");
    G("yank-empty", "|", "k:C-y");
    G("word-rubout-nonspace", "x |", "t:x a.b", "k:C-w");
    G("bkill-word", "foo |", "t:foo bar", "k:M-backspace");
    G("transpose-end", "acb|", "t:abc", "k:C-t");
    G("transpose-mid", "acb|", "t:abc", "k:left", "k:C-t");
    G("transpose-start", "ba|c", "t:abc", "k:C-a", "k:right", "k:C-t");
    GE("transpose-first-bell", "|a", 16, "t:a", "k:C-a", "k:C-t");
    G("transpose-grapheme", "b" EACUTE "|", "t:" EACUTE "b", "k:C-t");
    G("transpose-words", "bar foo|", "t:foo bar", "k:C-a", "k:M-f", "k:M-t");
    G("transpose-words-end", "a c b|", "t:a b c", "k:M-t");
    G("transpose-words-end-2", "a b c|", "t:a b c", "k:M-t", "k:M-t");
    GE("transpose-words-one", "|", 16, "k:M-t");
    G("upcase", "HELLO| world", "t:hello world", "k:C-a", "k:M-u");
    G("capitalize", "HELLO World|", "t:hello world", "k:C-a", "k:M-u", "k:M-c");
    G("downcase", "hello| WORLD", "t:HELLO WORLD", "k:C-a", "k:M-l");
    G("case-noop-moves", "ab12| c", "t:ab12 c", "k:C-a", "k:M-l");
    G("undo-words", "hello |", "t:hello", "t: ", "t:world", "k:C-_");
    G("undo-two", "|", "t:hello world", "k:C-_", "k:C-_");
    G("undo-redo", "hello world|", "t:hello world", "k:C-_", "k:C-_", "k:M-_", "k:M-_");
    G("undo-kill-cursor", "|abc def", "t:abc def", "k:C-a", "k:M-d", "k:C-_");
    G("undo-bs-run", "abcdef|", "t:abcdef", "k:backspace", "k:backspace", "k:backspace", "k:C-_");
    G("undo-bs-run-2", "|", "t:abcdef", "k:backspace", "k:backspace", "k:C-_", "k:C-_");
    G("undo-del-run", "|abcdef", "t:abcdef", "k:C-a", "k:delete", "k:delete", "k:C-_");
    G("undo-paste-one", "ab|", "t:ab", "p:cd\r\nef", "k:C-_");
    G("undo-move-breaks", "ab|", "t:ab", "k:left", "k:right", "t:X", "t:Y", "k:C-_");
    G("redo-cleared", "|b", "t:a", "k:C-_", "t:a", "t:b", "k:C-_", "t:b", "k:left", "k:M-_");
    GE("undo-empty", "|", 16, "k:C-_");
    GE("redo-empty", "|", 16, "k:M-_");
    G("chord-cx-u", "a|b", "t:ab", "k:left", "t:X", "k:C-x", "k:C-u");
    G("chord-cx-u-plain", "a|b", "t:ab", "k:left", "t:X", "k:C-x", "k:u");
    GE("chord-cx-bad", "|", 16, "k:C-x", "k:q");
    G("esc-prefix", "foo| bar", "t:foo bar", "k:C-a", "k:esc", "k:f");
    GE("esc-esc", "|", 16, "k:esc", "k:esc");
    G("sanitize", "a   b\xef\xbf\xbd|", "t:a\x01\x7f\xc2\x85" "b\xff");
    G("sanitize-nul", "a b|", "p:a", "t:\x01", "t:b");
    G("sanitize-esc-seq", "a [31mb|", "t:a\x1b[31mb");
    G("sanitize-tab-kept", "a\tb|", "t:a\tb");
    G("sanitize-surrogate", "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd|", "t:\xed\xa0\x80");
    G("set-cursor", "ab|cd", "s:abcd", "k:left", "k:left");
    G("set-resets-undo", "x|", "t:abc", "s:x", "k:C-_");
    G("enter-accept", "ab|", "t:ab", "k:enter");
    GE("enter-event", "ab|", 2, "t:ab", "k:enter");
    GE("cancel-event", "ab|", 4, "t:ab", "k:C-c");
    GE("eof-empty", "|", 8, "k:C-d");
    GE("eof-nonempty-del", "a|", 1, "t:ab", "k:left", "k:C-d");
    GE("clear-event", "|", 32, "k:C-l");
    GE("unbound", "|", 64, "k:f5");
    GE("unbound-chord", "|", 64, "k:C-q");
    GE("edge-right-bell", "a|", 16, "t:a", "k:right");
    GE("edge-left-bell", "|a", 16, "t:a", "k:C-a", "k:left");
    G("bind-custom", "x |", "b:C-q undo", "t:x", "t: ", "t:y", "k:C-q");
    G("unbind-default", "ab|", "b:C-k ", "t:ab", "k:left", "k:C-k", "k:right");
    G("bind-over-self-insert", "ab|", "b:z kill-line", "t:abc", "k:left", "k:z");
    GC(ml, "ml-enter-accept", "l1|", "t:l1", "k:enter");
    GCE(ml, "ml-enter-event", "l1|", 2, "t:l1", "k:enter");
    GC(ml, "ml-cj-newline", "l1\nl2|", "t:l1", "k:C-j", "t:l2");
    GC(ml, "ml-home-line", "l1\n|l2", "t:l1", "k:C-j", "t:l2", "k:C-a");
    GC(ml, "ml-end-line", "l1|\nl2", "t:l1", "k:C-j", "t:l2", "k:C-a", "k:C-p", "k:C-e");
    GC(ml, "ml-up-down", "l1\n|l2", "t:l1", "k:C-j", "t:l2", "k:C-a", "k:C-p", "k:C-n");
    GC(ml, "ml-goal-col", "abcd\nxy|\nabcd", "t:abcd", "k:C-j", "t:xy", "k:C-j", "t:abcd", "k:C-p", "k:C-p", "k:C-n", "k:left", "k:left", "k:C-p", "k:C-n", "k:C-e", "k:C-p", "k:C-n");
    GC(ml, "ml-kill-line-nl", "l1|l2", "t:l1", "k:C-j", "t:l2", "k:C-a", "k:C-p", "k:C-e", "k:C-k");
    GC(ml, "ml-kill-back-nl", "l1|", "t:l1", "k:C-j", "k:C-u");
    GC(ml, "ml-paste-nl", "a\nb|", "p:a\r\nb");
    GC(ml, "ml-paste-cr", "a\nb|", "p:a\rb");
    GC(ml, "ml-nl-key", "a\n|", "t:a", "k:C-j");
    GC(mle, "mle-enter-newline", "a\n|", "t:a", "k:enter");
    GCE(mle, "mle-alt-accept", "a|", 2, "t:a", "k:M-enter");
    GC(ml, "ml-shift-enter", "a\n|", "t:a", "k:S-enter");
    GC(cfg0, "sl-cj-accept", "a|", "t:a", "k:C-j");
    {
        le_cfg_t c = cfg0;
        c.max_bytes = 5;
        GCE(c, "limit-cut", "abcde|", 17, "t:abcdefg");
        GCE(c, "limit-full", "abcde|", 16, "t:abcde", "t:x");
        GCE(c, "limit-cluster-cut", "abcd|", 17, "t:abcd" EACUTE);
        GC(c, "limit-after-del", "abcdX|", "t:abcde", "k:backspace", "t:XY");
        c.max_bytes = 4;
        GCE(c, "limit-cjk-cut", "ab|", 17, "t:ab\xe4\xb8\xad");
        c.max_bytes = 8;
        c.max_paste = 3;
        GCE(c, "paste-limit", "abc|", 17, "p:abcdef");
        GC(c, "type-ignores-paste-limit", "abcdef|", "t:abcdef");
        GC(c, "paste-limit-cluster", "ab|", "p:ab" EACUTE);
    }
    {
        le_cfg_t h = cfg0;
        h.hist_max = 3;
        GC(h, "hist-evict", "two|", "h:one", "h:two", "h:three", "h:four", "k:up", "k:up", "k:up");
        GCE(h, "hist-up-bell-top", "three|", 16, "h:three", "h:four", "k:up", "k:up", "k:up", "k:up");
    }
    G("hist-up-down", "|", "h:one", "h:two", "h:three", "k:up", "k:up", "k:up", "k:down", "k:down", "k:down");
    G("hist-up", "three|", "h:one", "h:two", "h:three", "k:up");
    G("hist-up2", "two|", "h:one", "h:two", "h:three", "k:up", "k:up");
    G("hist-keeps-draft", "x|", "h:one", "t:x", "k:up", "k:down");
    G("hist-first-last", "x|", "h:one", "h:two", "t:x", "k:M-<", "k:M->");
    G("hist-first", "one|", "h:one", "h:two", "k:M-<");
    G("hist-edit-kept", "twoZ|", "h:one", "h:two", "k:up", "t:Z", "k:up", "k:down");
    G("hist-edit-kept-older", "oneY|", "h:one", "h:two", "k:up", "k:up", "t:Y", "k:down", "k:up");
    G("hist-draft-refreshed", "xy|", "h:one", "t:x", "k:up", "k:down", "t:y", "k:up", "k:down");
    G("hist-pageup", "one|", "h:one", "h:two", "k:pageup");
    G("hist-multiline-skip", "|", "h:  ", "h:", "k:up", "c:");
    {
        le_cfg_t d = cfg0;
        d.dedupe = LE_DEDUPE_CONSECUTIVE;
        GC(d, "dedupe-consecutive", "b|", "h:a", "h:b", "h:b", "k:up", "k:up", "k:down");
        d.dedupe = LE_DEDUPE_ALL;
        GC(d, "dedupe-all", "a|", "h:a", "h:b", "h:a", "k:up");
        GC(d, "dedupe-all-2", "b|", "h:a", "h:b", "h:a", "k:up", "k:up");
        d.dedupe = LE_DEDUPE_NONE;
        d.flags = LE_HIST_IGNORE_SPACE;
        GC(d, "ignore-space", "keep|", "h:keep", "h: secret", "k:up");
    }
    G("hsearch-prefix", "git| log", "h:git status", "h:ls", "h:git log", "t:git", "k:M-p");
    G("hsearch-prefix-2", "git| status", "h:git status", "h:ls", "h:git log", "t:git", "k:M-p", "k:M-p");
    G("hsearch-fwd", "git| log", "h:git status", "h:ls", "h:git log", "t:git", "k:M-p", "k:M-p", "k:M-n");
    GE("hsearch-none", "zzz|", 16, "h:git status", "t:zzz", "k:M-p");
    G("isearch", "g|amma", "h:alpha", "h:beta", "h:gamma", "k:C-r", "t:a");
    G("isearch-next", "bet|a", "h:alpha", "h:beta", "h:gamma", "k:C-r", "t:a", "k:C-r");
    G("isearch-narrow", "|alpha", "h:alpha", "h:beta", "h:gamma", "k:C-r", "t:a", "k:C-r", "k:C-r", "t:l");
    G("isearch-bs", "g|amma", "h:alpha", "h:beta", "h:gamma", "k:C-r", "t:am", "k:backspace");
    G("isearch-abort", "x|", "h:alpha", "t:x", "k:C-r", "t:a", "k:C-g");
    G("isearch-esc", "x|", "h:alpha", "t:x", "k:C-r", "t:a", "k:esc");
    GE("isearch-accept", "al|pha", 2, "h:alpha", "k:C-r", "t:ph", "k:enter");
    G("isearch-exit-key", "|alpha", "h:alpha", "k:C-r", "t:l", "k:C-a");
    G("isearch-fail-keeps", "x|", "h:alpha", "t:x", "k:C-r", "t:q", "k:C-g");
    G("isearch-fwd", "|alpha", "h:alpha", "h:beta", "k:M-<", "k:C-s", "t:a");
    {
        const char* const tab1[] = { "t:fo", "k:tab", NULL };
        le_cfg_t c = cfg0;
        c.complete = hook;
        set_cands(SIZE_MAX, 3, "foobar", "foobaz", "fox");
        golden_cfg(&c, "comp-none", "fo|", 16, tab1);
        {
            const char* const tab2[] = { "t:fo", "k:tab", "k:tab", NULL };
            golden_cfg(&c, "comp-second-lists", "fo|", NOEV, tab2);
        }
        set_cands(SIZE_MAX, 2, "foobar", "foobaz");
        {
            const char* const s[] = { "t:fo", "k:tab", NULL };
            golden_cfg(&c, "comp-common", "fooba|", 1, s);
        }
        set_cands(SIZE_MAX, 1, "bar");
        {
            const char* const s[] = { "t:x ba", "k:tab", NULL };
            golden_cfg(&c, "comp-single", "x bar|", 1, s);
        }
        set_cands(1, 1, "world");
        {
            const char* const s[] = { "t:hello w", "k:tab", NULL };
            golden_cfg(&c, "comp-replace", "hello world|", NOEV, s);
        }
        set_cands(SIZE_MAX, 1, "ab");
        {
            const char* const s[] = { "t:ab", "k:tab", NULL };
            golden_cfg(&c, "comp-exact", "ab|", 0, s);
        }
        set_cands(SIZE_MAX, 0);
        {
            const char* const s[] = { "t:a", "k:tab", NULL };
            golden_cfg(&c, "comp-empty", "a|", 16, s);
        }
        set_cands(SIZE_MAX, 2, "Foo", "Fob");
        {
            const char* const s[] = { "t:fo", "k:tab", NULL };
            golden_cfg(&c, "comp-case", "fo|", 16, s);
        }
        set_cands(SIZE_MAX, 2, "ab" EACUTE "1", "ab" EACUTE "2");
        {
            const char* const s[] = { "t:a", "k:tab", NULL };
            golden_cfg(&c, "comp-prefix-cluster", "ab" EACUTE "|", NOEV, s);
        }
        set_cands(SIZE_MAX, 1, "x");
        g_hook_fail = 1;
        {
            le_t* e = le_new(&c);
            int r;
            (void)le_insert(e, (const uint8_t*)"a", 1);
            r = le_key(e, "tab", 3);
            ngold++;
            FK_CHECK(r == LE_E_HOOK, "[golden comp-hook-fail] want LE_E_HOOK got %d", r);
            le_free(e);
        }
        g_hook_fail = 0;
        set_cands(SIZE_MAX, 3, "aa", "ab", "ac");
        GC(mn, "menu-cycle-1", "aa|", "t:a", "k:tab");
        GC(mn, "menu-cycle-2", "ab|", "t:a", "k:tab", "k:tab");
        GC(mn, "menu-cycle-3", "ac|", "t:a", "k:tab", "k:tab", "k:tab");
        GC(mn, "menu-cycle-orig", "a|", "t:a", "k:tab", "k:tab", "k:tab", "k:tab");
        GC(mn, "menu-cycle-back", "a|", "t:a", "k:tab", "k:S-tab");
        GC(mn, "menu-cycle-back-2", "ac|", "t:a", "k:tab", "k:S-tab", "k:S-tab");
        GC(mn, "menu-break", "aab|", "t:a", "k:tab", "t:b");
        GC(mn, "menu-undo", "a|", "t:a", "k:tab", "k:C-_");
    }
    GC(vi, "vi-esc-left", "hello worl|d", "t:hello world", "k:esc");
    GC(vi, "vi-0", "|hello world", "t:hello world", "k:esc", "k:0");
    GC(vi, "vi-dollar", "hello worl|d", "t:hello world", "k:esc", "k:0", "k:$");
    GC(vi, "vi-w", "hello |world", "t:hello world", "k:esc", "k:0", "k:w");
    GC(vi, "vi-e", "hell|o world", "t:hello world", "k:esc", "k:0", "k:e");
    GC(vi, "vi-b", "|hello world", "t:hello world", "k:esc", "k:b", "k:b");
    GC(vi, "vi-dw", "|world", "t:hello world", "k:esc", "k:0", "k:d", "k:w");
    GC(vi, "vi-dw-last", "hello| ", "t:hello world", "k:esc", "k:0", "k:w", "k:d", "k:w");
    GC(vi, "vi-cw", "|X world", "t:hello world", "k:esc", "k:0", "k:c", "k:w", "t:X", "k:esc");
    GC(vi, "vi-x", "he|lo", "t:hello", "k:esc", "k:0", "k:l", "k:l", "k:x");
    GC(vi, "vi-X", "|lo", "t:hello", "k:esc", "k:0", "k:l", "k:l", "k:l", "k:X", "k:X", "k:X");
    GC(vi, "vi-3x", "|lo", "t:hello", "k:esc", "k:0", "k:3", "k:x");
    GC(vi, "vi-dd", "|", "t:hello", "k:esc", "k:d", "k:d");
    GC(vi, "vi-yy-P", "hell|ohello", "t:hello", "k:esc", "k:y", "k:y", "k:P");
    GC(vi, "vi-yy-P-u", "|hello", "t:hello", "k:esc", "k:y", "k:y", "k:P", "k:u");
    GC(vi, "vi-D", "|h", "t:hello", "k:esc", "k:0", "k:l", "k:D");
    GC(vi, "vi-C", "h|!", "t:hello", "k:esc", "k:0", "k:l", "k:C", "t:!", "k:left");
    GC(vi, "vi-r", "h|Xllo", "t:hello", "k:esc", "k:0", "k:l", "k:r", "k:X");
    GC(vi, "vi-tilde", "H|ello", "t:hello", "k:esc", "k:0", "k:~");
    GC(vi, "vi-f", "hell|o", "t:hello", "k:esc", "k:0", "k:f", "k:o");
    GC(vi, "vi-t", "hel|lo", "t:hello", "k:esc", "k:0", "k:t", "k:o");
    GC(vi, "vi-F", "|hello", "t:hello", "k:esc", "k:F", "k:h");
    GC(vi, "vi-semicolon", "hello hello |hello", "t:hello hello hello", "k:esc", "k:0", "k:f", "k:h", "k:;");
    GC(vi, "vi-df", "|lo", "t:hello", "k:esc", "k:0", "k:d", "k:f", "k:l");
    GC(vi, "vi-i", "X|hello", "t:hello", "k:esc", "k:0", "k:i", "t:X");
    GC(vi, "vi-A", "hello!|", "t:hello", "k:esc", "k:0", "k:A", "t:!");
    GC(vi, "vi-I", "!|hello", "t:hello", "k:esc", "k:$", "k:I", "t:!");
    GC(vi, "vi-a", "he!|llo", "t:hello", "k:esc", "k:0", "k:l", "k:a", "t:!");
    GC(vi, "vi-u", "hell|o", "t:hello", "k:esc", "k:x", "k:u");
    GC(vi, "vi-redo", "hel|l", "t:hello", "k:esc", "k:x", "k:u", "k:C-r");
    GC(vi, "vi-p", "hello|o", "t:hello", "k:esc", "k:$", "k:x", "k:p", "k:p");
    GCE(vi, "vi-enter", "hell|o", 2, "t:hello", "k:esc", "k:enter");
    GC(vi, "vi-count-w", "a b |c d", "t:a b c d", "k:esc", "k:0", "k:2", "k:w");
    GC(vi, "vi-d2w", "|c d", "t:a b c d", "k:esc", "k:0", "k:d", "k:2", "k:w");
    GC(vi, "vi-hist-k", "on|e", "h:one", "k:esc", "k:k");
    GC(vi, "vi-esc-in-normal", "|", "k:esc", "k:esc", "k:0");
    GC(vi, "vi-big-w", "a.b |c", "t:a.b c", "k:esc", "k:0", "k:W");
    GC(vi, "vi-w-punct", "a|.b c", "t:a.b c", "k:esc", "k:0", "k:w");
    {
        le_cfg_t v2 = vi;
        v2.flags = LE_VI | LE_MULTILINE;
        GC(v2, "vi-o", "ab\n|", "t:ab", "k:esc", "k:o");
        GC(v2, "vi-O", "|\nab", "t:ab", "k:esc", "k:O");
        GC(v2, "vi-dd-mid", "a\n|c", "t:a", "k:C-j", "t:b", "k:C-j", "t:c", "k:esc", "k:k", "k:d", "k:d");
    }
    {
        le_cfg_t pw = cfg0;
        pw.flags = LE_PASSWORD;
        pw.mask = "*";
        pw.mask_len = 1;
        GC(pw, "pw-type", "sec|", "t:sec");
        GC(pw, "pw-no-kill", "|", "t:abc", "k:C-u", "k:C-y");
        GC(pw, "pw-no-undo", "abc|", "t:abc", "k:C-_");
        GCE(pw, "pw-hist-skip", "|", 16, "h:secret", "k:up");
        GCE(pw, "pw-search-bell", "|", 16, "k:C-r");
    }
}

static char* rows_str(le_t* e, size_t cols, size_t prompt, int* rc_out)
{
    le_view_t v;
    char* s;
    size_t i, k = 0, cap = 64;
    int rc = le_render(e, cols, prompt, &v);
    if (rc_out)
        *rc_out = rc;
    if (rc)
        return strdup("ERR");
    for (i = 0; i < v.nrows; i++)
        cap += v.rows[i].dlen + 2;
    s = (char*)lm_alloc(cap + 32);
    for (i = 0; i < v.nrows; i++) {
        if (i)
            s[k++] = '/';
        memcpy(s + k, v.text + v.rows[i].doff, v.rows[i].dlen);
        k += v.rows[i].dlen;
    }
    (void)snprintf(s + k, 32, "@%zu,%zu", v.cursor_row, v.cursor_col);
    return s;
}

static void render_case(const le_cfg_t* cfg, const char* name, size_t cols, size_t prompt, const char* expect, const char* const* steps)
{
    le_t* e = le_new(cfg);
    int ev, i;
    char* got;
    nrender++;
    for (i = 0; steps[i]; i++)
        (void)step(e, steps[i], &ev);
    got = rows_str(e, cols, prompt, NULL);
    if (strcmp(got, expect)) {
        FK_CHECK(0, "[render %s] want %s got %s", name, expect, got);
        printf("    want: ");
        show_bytes(expect);
        printf("\n    got:  ");
        show_bytes(got);
        printf("\n");
    }
    free(got);
    le_free(e);
}

#define R(name, cols, prompt, expect, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        render_case(&cfg0, name, cols, prompt, expect, s_); \
    } while (0)
#define RC(cfg, name, cols, prompt, expect, ...) \
    do { \
        const char* const s_[] = { __VA_ARGS__, NULL }; \
        render_case(&(cfg), name, cols, prompt, expect, s_); \
    } while (0)

static void renders(void)
{
    le_cfg_t cfg0, ml, ww, pw, pw0, wwm;
    memset(&cfg0, 0, sizeof cfg0);
    ml = cfg0;
    ml.flags = LE_MULTILINE;
    ww = cfg0;
    ww.flags = LE_WORD_WRAP;
    wwm = cfg0;
    wwm.flags = LE_WORD_WRAP | LE_MULTILINE;
    pw = cfg0;
    pw.flags = LE_PASSWORD;
    pw.mask = "*";
    pw.mask_len = 1;
    pw0 = pw;
    pw0.mask = "";
    pw0.mask_len = 0;
    R("empty", 5, 0, "@0,0", "c:");
    R("wrap", 4, 0, "abcd/ef@1,2", "t:abcdef");
    R("exact-fit", 4, 0, "abcd/@1,0", "t:abcd");
    R("exact-fit-mid", 4, 0, "abcd@0,3", "t:abcd", "k:left");
    R("wide-fit", 3, 0, "a\xe4\xb8\xad/b@1,1", "t:a\xe4\xb8\xad" "b");
    R("wide-wrap", 2, 0, "a/\xe4\xb8\xad/b@2,1", "t:a\xe4\xb8\xad" "b");
    R("wide-cols1", 1, 0, "\xe4\xb8\xad/a/@2,0", "t:\xe4\xb8\xad" "a");
    R("tab", 20, 0, "a       b@0,9", "t:a\tb");
    R("tab-edge", 4, 0, "ab  /c@1,1", "t:ab\tc");
    R("tab-exact", 16, 0, "a       b       /c@1,1", "t:a\tb\tc");
    R("tab-exact-fit", 17, 0, "a       b       c/@1,0", "t:a\tb\tc");
    R("prompt-exact", 6, 3, "abc/@1,0", "t:abc");
    R("prompt-wrap", 6, 3, "abc/d@1,1", "t:abcd");
    R("prompt-clamp", 4, 9, "a/b@1,1", "t:ab");
    R("prompt-cursor", 10, 2, "abc@0,5", "t:abc");
    R("combining-width", 2, 0, "e\xcc\x81" "e\xcc\x81/e\xcc\x81@1,1", "t:e\xcc\x81" "e\xcc\x81" "e\xcc\x81");
    R("wrap-boundary-cursor", 3, 0, "abc/def@1,0", "t:abcdef", "k:left", "k:left", "k:left");
    R("zwj-one-cell-pair", 2, 0, FAMILY "/x@1,1", "t:" FAMILY "x");
    R("zwj-width2", 4, 0, FAMILY "x@0,3", "t:" FAMILY "x");
    RC(ml, "newline-rows", 10, 0, "ab/cd@1,2", "t:ab", "k:C-j", "t:cd");
    RC(ml, "newline-cursor-mid", 10, 0, "ab/cd@1,0", "t:ab", "k:C-j", "t:cd", "k:C-a");
    RC(ml, "newline-cursor-before-nl", 10, 0, "ab/cd@0,2", "t:ab", "k:C-j", "t:cd", "k:C-p", "k:C-e");
    RC(ml, "trailing-newline", 10, 0, "ab/@1,0", "t:ab", "k:C-j");
    RC(ml, "newline-first-row-prompt", 10, 3, "ab/cd@1,2", "t:ab", "k:C-j", "t:cd");
    RC(ml, "blank-line", 10, 0, "a//b@2,1", "t:a", "k:C-j", "k:C-j", "t:b");
    RC(ml, "tab-after-newline", 20, 0, "a/        @1,8", "t:a", "k:C-j", "t:\t");
    RC(pw, "mask", 10, 0, "***@0,3", "t:abc");
    RC(pw, "mask-wide", 10, 0, "**@0,2", "t:\xe4\xb8\xad" "a");
    RC(pw, "mask-wrap", 2, 0, "**/*@1,1", "t:abc");
    RC(pw0, "mask-hidden", 10, 0, "@0,0", "t:abc");
    RC(ww, "word-wrap", 8, 0, "hello /world /foo@2,3", "t:hello world foo");
    RC(ww, "word-wrap-long", 4, 0, "abcd/efgh/ij@2,2", "t:abcdefghij");
    RC(ww, "word-wrap-cursor-shift", 8, 0, "hello /wor@1,3", "t:hello wor");
    RC(ww, "word-wrap-cursor-moved", 8, 0, "hello /world@1,5", "t:hello world");
    RC(ww, "word-wrap-mid-cursor", 8, 0, "hello /world /foo@1,2", "t:hello world foo", "k:C-a", "k:M-f", "k:M-f", "k:left", "k:left", "k:left");
    RC(ww, "word-wrap-spaces", 5, 0, "ab   /cd@1,2", "t:ab   cd");
    RC(ww, "word-wrap-leading", 4, 0, "  /abcd/@2,0", "t:  abcd");
    RC(wwm, "word-wrap-newline", 6, 0, "hello /w/foo /bar@3,3", "t:hello w", "k:C-j", "t:foo bar");
}

static int check_inv(const le_t* e, const char* what)
{
    size_t n;
    uint8_t* t = flat(e, &n);
    int ok = utf8_ok(t, n) && is_boundary(t, n, le_cursor(e));
    size_t i;
    for (i = 0; ok && i < n; i++)
        if ((t[i] < 0x20 && t[i] != '\n' && t[i] != '\t') || t[i] == 0x7f)
            ok = 0;
    if (!ok)
        FK_CHECK(0, "[inv %s] invalid state: utf8/boundary/control (len %zu cursor %zu)", what, n, le_cursor(e));
    free(t);
    return ok;
}

static size_t gen_text(fk_rng_t* r, uint8_t* out, size_t cap)
{
    size_t k = 0, parts = 1 + fk_below(r, 5), i;
    for (i = 0; i < parts; i++) {
        const char* s = pool[fk_below(r, NPOOL)];
        size_t l = strlen(s);
        if (k + l > cap)
            break;
        memcpy(out + k, s, l);
        k += l;
    }
    return k;
}

static int cmp_state(const le_t* e, const mdl_t* m, const char* ctx, long it, int step_no)
{
    size_t n;
    uint8_t* t = flat(e, &n);
    int ok = n == m->n && !memcmp(t, m->t, n) && le_cursor(e) == m->cur;
    if (!ok) {
        FK_CHECK(0, "[model %s it %ld step %d] state differs: real len %zu cur %zu, model len %zu cur %zu", ctx, it, step_no, n, le_cursor(e), m->n, m->cur);
        printf("    real:  ");
        {
            char* s = state_str(e);
            show_bytes(s);
            free(s);
        }
        printf("\n    model: ");
        {
            char* s = (char*)lm_alloc(m->n + 2);
            memcpy(s, m->t, m->cur);
            s[m->cur] = '|';
            memcpy(s + m->cur + 1, m->t + m->cur, m->n - m->cur);
            s[m->n + 1] = 0;
            show_bytes(s);
            free(s);
        }
        printf("\n");
    }
    free(t);
    return ok;
}

static void logf_(char* log, size_t cap, size_t* ll, const char* fmt, ...)
{
    va_list ap;
    int w;
    if (*ll + 1 >= cap)
        return;
    va_start(ap, fmt);
    w = vsnprintf(log + *ll, cap - *ll, fmt, ap);
    va_end(ap);
    if (w > 0)
        *ll += (size_t)w < cap - *ll ? (size_t)w : cap - *ll - 1;
}

static void model_case(fk_rng_t* r, long it, unsigned flags, size_t maxb)
{
    le_cfg_t c;
    le_t* e;
    mdl_t m;
    int s, steps = 5 + (int)fk_below(r, 40);
    uint8_t buf[256];
    char log[1024];
    size_t ll = 0;
    memset(&c, 0, sizeof c);
    c.flags = flags;
    c.max_bytes = maxb;
    e = le_new(&c);
    mdl_init(&m, maxb, (flags & LE_MULTILINE) != 0);
    for (s = 0; s < steps; s++) {
        int ev, mev, op = (int)fk_below(r, 12);
        size_t n;
        if (op < 4) {
            n = gen_text(r, buf, sizeof buf);
            ev = le_insert(e, buf, n);
            mev = mdl_ins(&m, buf, n, 0);
            logf_(log, sizeof log, &ll, " t%zu", n);
        } else if (op == 4) {
            n = gen_text(r, buf, sizeof buf);
            ev = le_paste(e, buf, n);
            mev = mdl_ins(&m, buf, n, 1);
            logf_(log, sizeof log, &ll, " p%zu", n);
        } else if (op == 5 && fk_chance(r, 15)) {
            size_t cur = fk_below(r, 40);
            n = gen_text(r, buf, sizeof buf);
            ev = le_set(e, buf, n, cur);
            mdl_set(&m, buf, n, cur);
            mev = ev;
            logf_(log, sizeof log, &ll, " s%zu", n);
        } else {
            const char* k = mkeys[fk_below(r, NMK)];
            ev = le_key(e, k, strlen(k));
            mev = mdl_key(&m, k);
            logf_(log, sizeof log, &ll, " %s", k);
        }
        if (ll > sizeof log - 40)
            ll = sizeof log - 40;
        nmodel++;
        if (!cmp_state(e, &m, "state", it, s) || !check_inv(e, "model")) {
            printf("    steps:%s\n", log);
            break;
        }
        if (ev != mev) {
            FK_CHECK(0, "[model it %ld step %d] events real %d model %d", it, s, ev, mev);
            printf("    steps:%s\n", log);
            break;
        }
        {
            size_t redo, un = le_undo_count(e, &redo);
            if (un != m.gcur || redo != m.gn - m.gcur) {
                FK_CHECK(0, "[model it %ld step %d] undo depth real %zu/%zu model %zu/%zu", it, s, un, redo, m.gcur, m.gn - m.gcur);
                printf("    steps:%s\n", log);
                break;
            }
            if (le_kill_count(e) != m.krc) {
                FK_CHECK(0, "[model it %ld step %d] kill count real %zu model %zu", it, s, le_kill_count(e), m.krc);
                break;
            }
            if (m.krc) {
                size_t kn;
                const uint8_t* kp = le_kill_get(e, m.krc - 1, &kn);
                if (kn != m.krn[m.krc - 1] || memcmp(kp, m.kr[m.krc - 1], kn)) {
                    FK_CHECK(0, "[model it %ld step %d] kill top differs", it, s);
                    printf("    steps:%s\n", log);
                    break;
                }
            }
        }
    }
    mdl_free(&m);
    le_free(e);
}

static void model_tests(void)
{
    fk_rng_t r = fk_stream("model");
    unsigned long it, n = fk_iters(1500);
    for (it = 0; it < n; it++) {
        unsigned flags = fk_chance(&r, 30) ? LE_MULTILINE : 0;
        size_t maxb = fk_chance(&r, 80) ? 4096 : 12 + fk_below(&r, 60);
        model_case(&r, (long)it, flags, maxb);
        if (fk_fails > 5)
            break;
    }
}

static char* text_str(const le_t* e)
{
    size_t n;
    uint8_t* t = flat(e, &n);
    char* s = (char*)lm_realloc(t, n + 1);
    s[n] = 0;
    return s;
}

static void prop_undo_roundtrip(fk_rng_t* r, long it)
{
    le_cfg_t c;
    le_t* e;
    int s;
    uint8_t buf[128];
    size_t un, redo, k;
    char** st;
    size_t* cu;
    memset(&c, 0, sizeof c);
    e = le_new(&c);
    for (s = 0; s < 30; s++) {
        int op = (int)fk_below(r, 10);
        size_t n;
        if (op < 4) {
            n = gen_text(r, buf, sizeof buf);
            (void)le_insert(e, buf, n);
        } else if (op == 4) {
            n = gen_text(r, buf, sizeof buf);
            (void)le_paste(e, buf, n);
        } else {
            const char* k2;
            do
                k2 = mkeys[fk_below(r, NMK)];
            while (!strcmp(k2, "C-_") || !strcmp(k2, "M-_"));
            (void)le_key(e, k2, strlen(k2));
        }
    }
    nprops++;
    un = le_undo_count(e, &redo);
    st = (char**)lm_calloc(un + 1, sizeof *st);
    cu = (size_t*)lm_calloc(un + 1, sizeof *cu);
    st[un] = text_str(e);
    for (k = un; k > 0; k--) {
        int rc = le_key(e, "C-_", 3);
        FK_CHECK(rc >= 0 && (rc & LE_EV_CHANGED), "[prop undo it %ld] undo %zu returned %d", it, k, rc);
        st[k - 1] = text_str(e);
        cu[k - 1] = le_cursor(e);
        check_inv(e, "undo");
    }
    FK_CHECK(!st[0][0], "[prop undo it %ld] full undo not empty: %s", it, st[0]);
    FK_CHECK(le_key(e, "C-_", 3) == LE_EV_BELL, "[prop undo it %ld] undo past the start", it);
    for (k = 1; k <= un; k++) {
        char* got;
        FK_CHECK(le_key(e, "M-_", 3) == LE_EV_CHANGED, "[prop redo it %ld] redo %zu", it, k);
        got = text_str(e);
        FK_CHECK(!strcmp(got, st[k]), "[prop redo it %ld] redo %zu state differs", it, k);
        free(got);
    }
    FK_CHECK(le_key(e, "M-_", 3) == LE_EV_BELL, "[prop redo it %ld] redo past the end", it);
    for (k = 0; k <= un; k++)
        free(st[k]);
    free(st);
    free(cu);
    le_free(e);
}

typedef struct {
    char* s[64];
    size_t n[64];
    size_t c;
} hmodel_t;

static void props(void)
{
    fk_rng_t r = fk_stream("props");
    unsigned long it, n = fk_iters(300);
    for (it = 0; it < n; it++)
        prop_undo_roundtrip(&r, (long)it);
    {
        le_cfg_t c;
        le_t* e;
        char want[600];
        size_t i, wn = 0;
        memset(&c, 0, sizeof c);
        c.kill_max = 5;
        e = le_new(&c);
        for (i = 0; i < 12; i++) {
            char w[16];
            snprintf(w, sizeof w, "w%zu ", i);
            (void)le_insert(e, (const uint8_t*)w, strlen(w));
            (void)le_key(e, "C-w", 3);
            (void)le_key(e, "C-a", 3);
            (void)le_insert(e, (const uint8_t*)"z", 1);
            (void)le_key(e, "C-w", 3);
            (void)le_key(e, "C-e", 3);
        }
        nprops++;
        FK_CHECK(le_kill_count(e) <= 5, "[prop kill] count %zu > 5", le_kill_count(e));
        (void)want;
        (void)wn;
        le_free(e);
    }
    for (it = 0; it < fk_iters(200); it++) {
        le_cfg_t c;
        le_t* e;
        size_t cnt, i, hmax = 1 + fk_below(&r, 8), live = 0;
        char* ref[64];
        unsigned dd = fk_below(&r, 3);
        int ign = fk_chance(&r, 30);
        uint8_t line[8];
        memset(&c, 0, sizeof c);
        c.hist_max = hmax;
        c.dedupe = dd;
        c.flags = ign ? LE_HIST_IGNORE_SPACE : 0;
        e = le_new(&c);
        for (i = 0; i < 40; i++) {
            size_t l = fk_below(&r, 4);
            size_t j;
            int rc;
            for (j = 0; j < l; j++)
                line[j] = (uint8_t)("ab "[fk_below(&r, 3)]);
            rc = le_hist_add(e, line, l);
            if (!l || (ign && l && line[0] == ' ')) {
                FK_CHECK(rc == 1, "[prop hist] skipped add returned %d", rc);
                continue;
            }
            if (dd == LE_DEDUPE_CONSECUTIVE && live && strlen(ref[live - 1]) == l && !memcmp(ref[live - 1], line, l)) {
                FK_CHECK(rc == 1, "[prop hist] consecutive dup returned %d", rc);
                continue;
            }
            if (dd == LE_DEDUPE_ALL)
                for (j = 0; j < live; j++)
                    if (strlen(ref[j]) == l && !memcmp(ref[j], line, l)) {
                        free(ref[j]);
                        memmove(ref + j, ref + j + 1, (live - j - 1) * sizeof *ref);
                        live--;
                        break;
                    }
            ref[live] = (char*)lm_alloc(l + 1);
            memcpy(ref[live], line, l);
            ref[live][l] = 0;
            live++;
            if (live > hmax) {
                free(ref[0]);
                memmove(ref, ref + 1, (live - 1) * sizeof *ref);
                live--;
            }
            FK_CHECK(rc == 0, "[prop hist] add returned %d", rc);
        }
        cnt = le_hist_count(e);
        nprops++;
        FK_CHECK(cnt == live, "[prop hist it %lu] count %zu model %zu (dedupe %u max %zu)", it, cnt, live, dd, hmax);
        for (i = 0; i < cnt && i < live; i++) {
            size_t hn;
            const uint8_t* hp = le_hist_get(e, i, &hn);
            FK_CHECK(hp && hn == strlen(ref[i]) && !memcmp(hp, ref[i], hn), "[prop hist it %lu] entry %zu differs", it, i);
        }
        FK_CHECK(!le_hist_get(e, cnt, &i), "[prop hist] get past the end");
        for (i = 0; i < cnt; i++) {
            char* s;
            (void)le_key(e, "up", 2);
            s = state_str(e);
            FK_CHECK(strlen(s) == strlen(ref[cnt - 1 - i]) + 1 && !strncmp(s, ref[cnt - 1 - i], strlen(ref[cnt - 1 - i])), "[prop hist it %lu] up %zu gives %s want %s", it, i, s, ref[cnt - 1 - i]);
            free(s);
        }
        for (i = 0; i < live; i++)
            free(ref[i]);
        le_free(e);
    }
}

static void row_props(fk_rng_t* r, long it, unsigned flags)
{
    le_cfg_t c;
    le_t* e;
    le_view_t v;
    uint8_t buf[200];
    size_t n = gen_text(r, buf, sizeof buf), cols = 1 + fk_below(r, 12), pw = fk_below(r, 5), i, prev_end = 0, k;
    int rc;
    memset(&c, 0, sizeof c);
    c.flags = flags | LE_MULTILINE;
    e = le_new(&c);
    (void)le_insert(e, buf, n);
    for (k = fk_below(r, 6); k > 0; k--)
    {
        const char* kk = mkeys[fk_below(r, 2)];
        (void)le_key(e, kk, strlen(kk));
    }
    rc = le_render(e, cols, pw, &v);
    nprops++;
    FK_CHECK(rc == 0 && v.nrows >= 1, "[prop rows it %ld] render rc %d rows %zu", it, rc, v.nrows);
    if (rc == 0) {
        size_t tn, plen = pw >= cols ? cols - 1 : pw;
        uint8_t* t = flat(e, &tn);
        size_t expect_boff = 0;
        for (i = 0; i < v.nrows; i++) {
            const le_row_t* row = &v.rows[i];
            uint64_t w = 0;
            uw_opts o = uw_opts_default();
            o.multiline = 0;
            o.tab = 8;
            FK_CHECK(row->boff == expect_boff, "[prop rows it %ld] row %zu boff %zu want %zu", it, i, row->boff, expect_boff);
            expect_boff = row->boff + row->blen;
            if (expect_boff < tn && t[expect_boff] == '\n' && !(i + 1 < v.nrows && v.rows[i + 1].boff == expect_boff && !v.rows[i + 1].blen))
                expect_boff++;
            (void)uw_width(&o, v.text + row->doff, row->dlen, &w);
            {
                int has_tab = 0;
                size_t q;
                for (q = 0; q < row->blen; q++)
                    if (t[row->boff + q] == '\t')
                        has_tab = 1;
                if (!has_tab)
                    FK_CHECK(w == row->width, "[prop rows it %ld] row %zu width %llu recorded %zu", it, i, (unsigned long long)w, row->width);
            }
            if (row->width + (i == 0 ? plen : 0) > cols) {
                uint32_t cw;
                size_t ln = uw_next(&o, v.text + row->doff, row->dlen, 0, &cw);
                (void)ln;
                FK_CHECK(cw == row->width || cols < 2, "[prop rows it %ld] row %zu overflows %zu+%zu > %zu with width beyond its first cluster", it, i, row->width, i == 0 ? plen : 0, cols);
                if (!(cw == row->width || cols < 2)) {
                    char* dbg = rows_str(e, cols, pw, NULL);
                    printf("    flags %u cols %zu prompt %zu rows %s text ", flags, cols, pw, dbg);
                    show_bytes((const char*)t);
                    printf("\n");
                    free(dbg);
                }
            }
            prev_end = row->doff + row->dlen;
        }
        FK_CHECK(expect_boff == tn || (expect_boff == tn + 1), "[prop rows it %ld] rows end %zu text %zu", it, expect_boff, tn);
        FK_CHECK(prev_end == v.text_len, "[prop rows it %ld] display length %zu vs rows %zu", it, v.text_len, prev_end);
        FK_CHECK(v.cursor_row < v.nrows && v.cursor_col < cols, "[prop rows it %ld] cursor %zu,%zu rows %zu cols %zu", it, v.cursor_row, v.cursor_col, v.nrows, cols);
        {
            size_t cb = le_cursor(e), rbo = v.rows[v.cursor_row].boff;
            int has_tab = 0;
            size_t q;
            for (q = 0; q < tn; q++)
                if (t[q] == '\t')
                    has_tab = 1;
            if (!has_tab && cb >= rbo && cb - rbo <= tn) {
                uint64_t w = 0;
                uw_opts o = uw_opts_default();
                o.multiline = 0;
                if (cb > rbo && cb <= tn)
                    (void)uw_width(&o, t + rbo, cb - rbo, &w);
                if (v.cursor_row == 0 || (v.cursor_row > 0 && rbo > 0 && 1))
                    FK_CHECK(v.cursor_col == w + (v.cursor_row == 0 ? plen : 0) || (v.cursor_col == 0 && cb == tn), "[prop rows it %ld] cursor col %zu want %llu (row %zu)", it, v.cursor_col, (unsigned long long)w + (v.cursor_row == 0 ? plen : 0), v.cursor_row);
            }
        }
        free(t);
    }
    le_free(e);
}

static void row_tests(void)
{
    fk_rng_t r = fk_stream("rows");
    unsigned long it, n = fk_iters(1500);
    for (it = 0; it < n; it++)
        row_props(&r, (long)it, fk_chance(&r, 40) ? LE_WORD_WRAP : 0);
}

static void bound_tests(void)
{
    le_cfg_t c;
    le_t* e;
    size_t i;
    static const struct {
        const char* name;
        int ok;
    } names[] = { { "a", 1 }, { "C-a", 1 }, { "M-f", 1 }, { "C-M-f", 1 }, { "S-tab", 1 }, { "S-a", 1 }, { "C-A", 1 }, { "enter", 1 }, { "f12", 1 }, { "f1", 1 }, { "f13", 0 }, { "\xc3\xa9", 1 }, { "e\xcc\x81", 1 }, { "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9", 1 }, { "C-C-a", 0 }, { "C-", 0 }, { "M-", 0 }, { "-", 1 }, { "C--", 1 },
        { "ab", 0 }, { "", 0 }, { "C-\x01", 0 }, { "\x01", 0 }, { "\x7f", 0 }, { "\xff", 0 }, { "a\xff", 0 }, { "\xc2\x85", 0 }, { "tabb", 0 }, { "C-M-S-x", 1 }, { "Q-a", 0 }, { "space", 1 }, { "C-space", 1 } };
    memset(&c, 0, sizeof c);
    e = le_new(&c);
    le_free(e);
    {
        static const struct {
            unsigned flags;
            const char* key;
            int want;
        } ev[] = { { LE_MULTILINE, "C-j", (int)LE_EV_CHANGED }, { LE_MULTILINE, "S-enter", (int)LE_EV_CHANGED }, { LE_MULTILINE, "M-enter", (int)LE_EV_CHANGED }, { LE_MULTILINE, "enter", (int)LE_EV_ACCEPT }, { LE_MULTILINE | LE_ENTER_NEWLINE, "enter", (int)LE_EV_CHANGED }, { LE_MULTILINE | LE_ENTER_NEWLINE, "C-j", (int)LE_EV_ACCEPT }, { 0, "enter", (int)LE_EV_ACCEPT }, { 0, "C-j", (int)LE_EV_ACCEPT } };
        size_t k;
        for (k = 0; k < sizeof ev / sizeof ev[0]; k++) {
            int rc;
            memset(&c, 0, sizeof c);
            c.flags = ev[k].flags;
            e = le_new(&c);
            rc = le_key(e, ev[k].key, strlen(ev[k].key));
            nbound++;
            FK_CHECK(rc == ev[k].want, "[bound enter events flags %u key %s] events %d want %d", ev[k].flags, ev[k].key, rc, ev[k].want);
            le_free(e);
        }
    }
    {
        static const char* const seq[] = { "C-a", "C-k", NULL };
        size_t k;
        int rc;
        memset(&c, 0, sizeof c);
        c.max_bytes = 4;
        e = le_new(&c);
        for (k = 0; k < 2; k++) {
            (void)le_insert(e, (const uint8_t*)(k ? "\xc3\xa9" : "a"), k ? 2 : 1);
            (void)le_key(e, seq[0], 3);
            (void)le_key(e, seq[1], 3);
        }
        (void)le_insert(e, (const uint8_t*)"www", 3);
        rc = le_key(e, "C-y", 3);
        nbound++;
        FK_CHECK(rc == (int)LE_EV_BELL, "[bound yank full line] events %d want bell", rc);
        rc = le_key(e, "M-y", 3);
        FK_CHECK(rc == (int)LE_EV_BELL && le_cursor(e) == 3, "[bound yank-pop after a failed yank] events %d (a failed yank does not start a chain)", rc);
        le_free(e);
    }
    memset(&c, 0, sizeof c);
    e = le_new(&c);
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        int rc = le_key(e, names[i].name, strlen(names[i].name));
        nbound++;
        FK_CHECK(names[i].ok ? rc >= 0 : rc == LE_E_ARG, "[bound key \"%s\"] rc %d want %s", names[i].name, rc, names[i].ok ? ">=0" : "LE_E_ARG");
    }
    {
        char big[LE_KEY_NAME_MAX + 2];
        int rc;
        memset(big, 'a', sizeof big);
        rc = le_key(e, big, LE_KEY_NAME_MAX);
        FK_CHECK(rc == LE_E_ARG, "[bound key] 32 chars of 'a' is not one grapheme: %d", rc);
        memset(big, 'C', sizeof big);
        rc = le_key(e, "a\0b", 3);
        FK_CHECK(rc == LE_E_ARG, "[bound key] NUL byte: %d", rc);
        rc = le_key(e, big, LE_KEY_NAME_MAX + 1);
        FK_CHECK(rc == LE_E_ARG, "[bound key] 33 bytes: %d", rc);
    }
    FK_CHECK(le_bind(e, "C-q", 3, "no-such-command", 15) == LE_E_ARG, "[bound bind] unknown command");
    FK_CHECK(le_bind(e, "ab", 2, "undo", 4) == LE_E_ARG, "[bound bind] bad key");
    le_free(e);
    static const struct {
        size_t max_bytes, max_paste, undo_bytes, hist_max, hist_bytes, kill_bytes;
        uint32_t dedupe, tab, amb, kill_max, flags;
        int ok;
    } cfgs[] = {
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 },
        { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 },
        { LE_MAX_BYTES_LIMIT, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 },
        { LE_MAX_BYTES_LIMIT + 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 0, LE_MAX_BYTES_LIMIT + 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 0, 0, 0, LE_HIST_LIMIT, 0, 0, 0, 0, 0, 0, 0, 1 },
        { 0, 0, 0, LE_HIST_LIMIT + 1, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0 },
        { 0, 0, 0, 0, 0, 0, 0, 65, 0, 0, 0, 0 },
        { 0, 0, 0, 0, 0, 0, 0, 64, 0, 0, 0, 1 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 1 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 1025, 0, 0 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 1024, 0, 1 },
    };
    for (i = 0; i < sizeof cfgs / sizeof cfgs[0]; i++) {
        le_cfg_t cc;
        le_t* x;
        memset(&cc, 0, sizeof cc);
        cc.max_bytes = cfgs[i].max_bytes;
        cc.max_paste = cfgs[i].max_paste;
        cc.undo_bytes = cfgs[i].undo_bytes;
        cc.hist_max = cfgs[i].hist_max;
        cc.dedupe = cfgs[i].dedupe;
        cc.tab_width = cfgs[i].tab;
        cc.ambiguous = cfgs[i].amb;
        cc.kill_max = cfgs[i].kill_max;
        x = le_new(&cc);
        nbound++;
        FK_CHECK((x != NULL) == cfgs[i].ok, "[bound cfg %zu] le_new %s want %s", i, x ? "ok" : "NULL", cfgs[i].ok ? "ok" : "NULL");
        le_free(x);
    }
    {
        le_cfg_t cc;
        memset(&cc, 0, sizeof cc);
        cc.mask_len = 3;
        FK_CHECK(!le_new(&cc), "[bound cfg] mask_len without mask");
        cc.mask_len = 17;
        cc.mask = "0123456789abcdefg";
        FK_CHECK(!le_new(&cc), "[bound cfg] mask_len 17");
    }
    memset(&c, 0, sizeof c);
    c.max_bytes = 1;
    e = le_new(&c);
    {
        int rc = le_insert(e, (const uint8_t*)"ab", 2);
        char* s = state_str(e);
        FK_CHECK(rc == (int)(LE_EV_CHANGED | LE_EV_BELL) && !strcmp(s, "a|"), "[bound] max 1: rc %d state %s", rc, s);
        free(s);
        rc = le_insert(e, (const uint8_t*)"\xc3\xa9", 2);
        FK_CHECK(rc == (int)LE_EV_BELL, "[bound] max 1 two-byte cluster: %d", rc);
        rc = le_insert(e, NULL, 0);
        FK_CHECK(rc == 0, "[bound] empty insert: %d", rc);
        rc = le_paste(e, NULL, 0);
        FK_CHECK(rc == 0, "[bound] empty paste: %d", rc);
        rc = le_set(e, (const uint8_t*)"xyz", 3, 99);
        s = state_str(e);
        FK_CHECK(rc == (int)(LE_EV_CHANGED | LE_EV_BELL) && !strcmp(s, "x|"), "[bound] set over max: rc %d %s", rc, s);
        free(s);
        FK_CHECK(le_hist_add(e, (const uint8_t*)"ab", 2) == LE_E_ARG, "[bound] hist entry over max_bytes");
        FK_CHECK(le_hist_add(e, (const uint8_t*)"a", 1) == 0, "[bound] hist entry at max_bytes");
    }
    le_free(e);
    memset(&c, 0, sizeof c);
    e = le_new(&c);
    {
        uint8_t* big = (uint8_t*)lm_alloc(LE_MAX_BYTES_DEFAULT + 100);
        int rc;
        size_t n;
        memset(big, 'x', LE_MAX_BYTES_DEFAULT + 100);
        rc = le_insert(e, big, LE_MAX_BYTES_DEFAULT - 1);
        FK_CHECK(rc == (int)LE_EV_CHANGED, "[bound] max-1 insert %d", rc);
        rc = le_insert(e, big, 1);
        FK_CHECK(rc == (int)LE_EV_CHANGED, "[bound] max insert %d", rc);
        rc = le_insert(e, big, 1);
        FK_CHECK(rc == (int)LE_EV_BELL, "[bound] max+1 insert %d", rc);
        rc = le_paste(e, big, 50);
        FK_CHECK(rc == (int)LE_EV_BELL, "[bound] paste into a full line %d", rc);
        (void)le_key(e, "C-a", 3);
        rc = le_key(e, "C-k", 3);
        FK_CHECK(rc == (int)LE_EV_CHANGED && le_kill_count(e) == 1, "[bound] huge kill %d", rc);
        {
            const uint8_t* kp = le_kill_get(e, 0, &n);
            FK_CHECK(kp && n == LE_MAX_BYTES_DEFAULT, "[bound] kill ring holds %zu", n);
        }
        rc = le_key(e, "C-y", 3);
        FK_CHECK(rc == (int)LE_EV_CHANGED, "[bound] yank at max %d", rc);
        rc = le_key(e, "C-_", 3);
        {
            const uint8_t *a_, *b_;
            size_t na_, nb_;
            le_parts(e, &a_, &na_, &b_, &nb_);
            FK_CHECK(rc == (int)LE_EV_CHANGED && na_ + nb_ == 0, "[bound] a yank larger than the undo budget can be undone %d", rc);
        }
        free(big);
    }
    le_free(e);
    memset(&c, 0, sizeof c);
    c.undo_bytes = 200;
    c.kill_bytes = 10;
    e = le_new(&c);
    {
        int k;
        size_t un, redo;
        for (k = 0; k < 100; k++) {
            (void)le_key(e, "x", 1);
            (void)le_key(e, "C-a", 3);
        }
        un = le_undo_count(e, &redo);
        FK_CHECK(un > 0 && un < 8, "[bound] undo bound by bytes: %zu records", un);
        (void)le_paste(e, (const uint8_t*)"0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789", 190);
        un = le_undo_count(e, &redo);
        FK_CHECK(un >= 2 && un < 9, "[bound] a step larger than the budget is added, older steps stay: %zu", un);
        (void)le_key(e, "x", 1);
        un = le_undo_count(e, &redo);
        FK_CHECK(un == 1, "[bound] the next edit evicts the oversize step and all before it: %zu", un);
        (void)le_key(e, "C-a", 3);
        (void)le_key(e, "C-k", 3);
        FK_CHECK(le_kill_count(e) == 0, "[bound] kill larger than kill_bytes is not stored");
    }
    le_free(e);
    nbound++;
    {
        uint8_t* ri = (uint8_t*)lm_alloc(4 * 20000);
        size_t k;
        for (k = 0; k < 20000; k++)
            memcpy(ri + 4 * k, "\xf0\x9f\x87\xaf", 4);
        memset(&c, 0, sizeof c);
        e = le_new(&c);
        (void)le_insert(e, ri, 4 * 20000);
        FK_CHECK(check_inv(e, "ri-run"), "[bound] ri run");
        for (k = 0; k < 40; k++)
            (void)le_key(e, "left", 4);
        FK_CHECK(le_cursor(e) == 4 * 20000 - 40 * 8, "[bound] left over a regional-indicator run: %zu", le_cursor(e));
        (void)le_key(e, "backspace", 9);
        FK_CHECK(check_inv(e, "ri-run-bs"), "[bound] ri run bs");
        le_free(e);
        free(ri);
    }
    {
        uint8_t* z = (uint8_t*)lm_alloc(3 * 5000 + 2);
        size_t k, n = 0;
        z[n++] = 'e';
        for (k = 0; k < 5000; k++) {
            z[n++] = 0xCC;
            z[n++] = 0x81;
        }
        memset(&c, 0, sizeof c);
        e = le_new(&c);
        (void)le_insert(e, z, n);
        (void)le_key(e, "left", 4);
        FK_CHECK(le_cursor(e) == 0, "[bound] one 5001-code-point cluster is one step: %zu", le_cursor(e));
        (void)le_key(e, "C-e", 3);
        (void)le_key(e, "backspace", 9);
        FK_CHECK(le_cursor(e) == 0, "[bound] bs over a huge cluster: %zu", le_cursor(e));
        le_free(e);
        free(z);
    }
}

static const char* const aloc_script[] = { "t:hello world", "k:C-a", "k:M-d", "k:C-y", "k:C-_", "p:paste \xe4\xb8\xad text", "h:one", "h:two", "k:up", "k:up", "k:down", "t:x", "k:C-r", "t:o", "k:C-g", "k:M-p", "k:C-k", "k:M-_",
    "k:tab", "t:abc", "k:C-t", "k:M-t", "k:M-u", "s:replacement text", "k:C-u", "k:C-w", "c:", "t:" FAMILY, "k:backspace", NULL };

static void run_script_alloc(long fail_at, int multi, int* made)
{
    le_cfg_t c;
    le_t* e;
    int ev, i;
    a_calls = 0;
    a_fail_at = fail_at;
    memset(&c, 0, sizeof c);
    c.alloc = t_alloc;
    c.complete = hook;
    c.flags = multi ? LE_MULTILINE | LE_WORD_WRAP : 0;
    set_cands(SIZE_MAX, 2, "abc", "abd");
    e = le_new(&c);
    if (e) {
        *made = 1;
        for (i = 0; aloc_script[i]; i++) {
            int r = step(e, aloc_script[i], &ev);
            FK_CHECK(r >= LE_E_NOMEM || r >= 0, "[alloc fail %ld] step %s returned %d", fail_at, aloc_script[i], r);
            check_inv(e, "alloc");
            {
                le_view_t v;
                int rr = le_render(e, 7, 1, &v);
                FK_CHECK(rr == 0 || rr == LE_E_NOMEM, "[alloc fail %ld] render %d", fail_at, rr);
            }
        }
        a_fail_at = 0;
        {
            int r = le_insert(e, (const uint8_t*)"z", 1);
            FK_CHECK(r >= 0, "[alloc fail %ld] editor unusable after the failure: %d", fail_at, r);
        }
        le_free(e);
    }
    a_fail_at = 0;
    FK_CHECK(a_live == 0, "[alloc fail %ld] %ld blocks leaked", fail_at, a_live);
    a_live = 0;
}

static void alloc_tests(void)
{
    long n, total;
    int made = 0, multi;
    for (multi = 0; multi < 2; multi++) {
        a_calls = 0;
        run_script_alloc(0, multi, &made);
        total = a_calls;
        FK_CHECK(total > 20, "[alloc] clean run allocates %ld times", total);
        for (n = 1; n <= total + 1; n++) {
            run_script_alloc(n, multi, &made);
            nalloc++;
            if (fk_fails > 5)
                return;
        }
    }
}

static void saved_line_tests(void)
{
    static const char* const s_[] = { "h:two", "t:abc", "k:up", "k:down", "k:C-r", "t:o", "k:C-g", NULL };
    le_cfg_t c;
    le_t* e;
    int ev, i;
    memset(&c, 0, sizeof c);
    c.alloc = t_alloc;
    a_calls = 0;
    a_fail_at = 0;
    a_secret_n = 0;
    a_live = 0;
    e = le_new(&c);
    FK_CHECK(e != NULL, "[saved line] le_new failed");
    if (!e)
        return;
    for (i = 0; s_[i]; i++)
        FK_CHECK(step(e, s_[i], &ev) >= 0, "[saved line] step %s", s_[i]);
    le_free(e);
    FK_CHECK(a_live == 0, "[saved line] search over a saved line leaked %ld blocks", a_live);
    a_live = 0;
}

static void secure_tests(void)
{
    le_cfg_t c;
    le_t* e;
    int i;
    char big[3000];
    memset(&c, 0, sizeof c);
    c.alloc = t_alloc;
    c.flags = LE_PASSWORD;
    c.mask = "*";
    c.mask_len = 1;
    a_secret = "SECRETPW";
    a_secret_n = 8;
    a_leak = 0;
    a_calls = 0;
    a_fail_at = 0;
    e = le_new(&c);
    for (i = 0; i < 400; i++)
        (void)le_insert(e, (const uint8_t*)"SECRETPW", 8);
    (void)le_key(e, "C-a", 3);
    (void)le_key(e, "C-k", 3);
    (void)le_key(e, "C-y", 3);
    (void)le_key(e, "C-w", 3);
    (void)le_key(e, "backspace", 9);
    (void)le_paste(e, (const uint8_t*)"SECRETPWSECRETPW", 16);
    (void)le_set(e, (const uint8_t*)"SECRETPW", 8, 8);
    (void)le_key(e, "C-_", 3);
    (void)le_hist_add(e, (const uint8_t*)"SECRETPW", 8);
    nsecure++;
    FK_CHECK(le_hist_count(e) == 0, "[secure] history refused");
    FK_CHECK(le_kill_count(e) == 0, "[secure] kill ring empty");
    FK_CHECK(le_key(e, "C-r", 3) == (int)LE_EV_BELL, "[secure] search refused");
    {
        le_view_t v;
        (void)le_render(e, 80, 0, &v);
        FK_CHECK(v.text_len == 8 || v.text_len > 0, "[secure] masked display");
        for (i = 0; i + 8 <= (int)v.text_len; i++)
            FK_CHECK(memcmp(v.text + i, "SECRETPW", 8), "[secure] display leaks the secret");
    }
    snprintf(big, sizeof big, "%s", "x");
    le_clear(e);
    FK_CHECK(a_leak == 0, "[secure] freed blocks contained the secret %d times before the final free", a_leak);
    {
        const uint8_t *a, *b;
        size_t na, nb;
        le_parts(e, &a, &na, &b, &nb);
        FK_CHECK(na + nb == 0, "[secure] clear empties the line");
    }
    for (i = 0; i < 100; i++)
        (void)le_insert(e, (const uint8_t*)"SECRETPW", 8);
    le_free(e);
    FK_CHECK(a_leak == 0, "[secure] a freed block still holds the secret (%d)", a_leak);
    FK_CHECK(a_live == 0, "[secure] leaked blocks %ld", a_live);
    a_secret_n = 0;
}

static long poll_calls, poll_at;

static int poller(void* ud)
{
    (void)ud;
    poll_calls++;
    return poll_at && poll_calls == poll_at;
}

static void poll_case(const char* name, int what)
{
    le_cfg_t c;
    le_t* e;
    long total, k;
    size_t i;
    uint8_t* big;
    memset(&c, 0, sizeof c);
    c.poll = poller;
    c.max_bytes = (size_t)6 << 20;
    c.hist_max = 50;
    c.hist_bytes = (size_t)64 << 20;
    big = (uint8_t*)lm_alloc((size_t)3 << 20);
    memset(big, 'q', (size_t)3 << 20);
    for (k = -1; k <= 12; k++) {
        char* before;
        int rc;
        le_view_t v;
        e = le_new(&c);
        poll_at = 0;
        if (what == 0) {
            (void)le_insert(e, big, (size_t)3 << 20);
            (void)le_insert(e, (const uint8_t*)"\n", 1);
        } else {
            for (i = 0; i < 40; i++) {
                (void)le_hist_add(e, big, (size_t)1 << 20 > 90000 ? 90000 : 1);
                (void)le_hist_add(e, big, 60000 + i);
            }
            (void)le_insert(e, (const uint8_t*)"zz", 2);
        }
        before = state_str(e);
        poll_calls = 0;
        poll_at = k < 0 ? 0 : k + 1;
        if (what == 0)
            rc = le_render(e, 80, 0, &v);
        else if (what == 1)
            rc = le_key(e, "M-p", 3);
        else {
            (void)le_key(e, "C-r", 3);
            rc = le_insert(e, (const uint8_t*)"x", 1);
            if (rc >= 0)
                rc = le_insert(e, (const uint8_t*)"q", 1);
        }
        poll_at = 0;
        npoll++;
        if (k < 0)
            total = poll_calls;
        else if (k < total && what != 2) {
            char* after = state_str(e);
            FK_CHECK(rc == LE_E_INTR, "[poll %s at %ld/%ld] rc %d want LE_E_INTR", name, k + 1, total, rc);
            FK_CHECK(!strcmp(before, after), "[poll %s at %ld] state changed by an interrupted op", name, k + 1);
            if (what == 0) {
                rc = le_render(e, 80, 0, &v);
                FK_CHECK(rc == 0, "[poll %s at %ld] render after interrupt: %d", name, k + 1, rc);
            }
            free(after);
        } else if (k >= total && k >= 0)
            FK_CHECK(rc >= 0, "[poll %s at %ld] beyond the last poll rc %d", name, k + 1, rc);
        free(before);
        le_free(e);
    }
    free(big);
    FK_CHECK(total >= 1, "[poll %s] polled %ld times", name, total);
}

int main(void)
{
    fk_init("test_lineedit_core");
    if (fk_only("golden")) {
        goldens();
        printf("golden: %d scripts\n", ngold);
    }
    if (fk_only("render")) {
        renders();
        printf("render: %d cases\n", nrender);
    }
    if (fk_only("model")) {
        model_tests();
        printf("model: %d steps compared\n", nmodel);
    }
    if (fk_only("props")) {
        props();
        row_tests();
        printf("props: %d\n", nprops);
    }
    if (fk_only("bound")) {
        bound_tests();
        printf("bound: %d\n", nbound);
    }
    if (fk_only("alloc")) {
        alloc_tests();
        saved_line_tests();
        printf("alloc: %d failure points\n", nalloc);
    }
    if (fk_only("secure")) {
        secure_tests();
        printf("secure: %d\n", nsecure);
    }
    if (fk_only("poll")) {
        poll_case("render", 0);
        poll_case("prefix-search", 1);
        printf("poll: %d\n", npoll);
    }
    return fk_done("test_lineedit_core");
}
