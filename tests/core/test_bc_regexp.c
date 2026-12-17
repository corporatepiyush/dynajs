// A loaded .qbc may only carry the regexp bytecode lre_compile emits for its pattern: the loader recompiles and
// compares (cost: one regexp compile per literal at load), so forged bytecode never reaches the matcher.
#include "dynajs.h"
#include "libregexp.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SHORT_OPCODES 1
enum {
#define DEF(id, size, n_pop, n_push, f) T_##id,
#define def(id, size, n_pop, n_push, f)
#include "dyna-opcode.h"
#undef def
#undef DEF
    T_COUNT_
};

enum {
#define DEF(id, size) R_##id,
#include "libregexp-opcode.h"
#undef DEF
    R_COUNT_
};

static const int re_size[] = {
#define DEF(id, size) size,
#include "libregexp-opcode.h"
#undef DEF
};

#define RE_HDR 8

static int failures;

static void fail(const char* name, const char* what)
{
    fprintf(stderr, "[%s] FAIL: %s\n", name, what);
    failures++;
}

static uint8_t* image(JSContext* ctx, const char* src, size_t* plen)
{
    JSValue obj = JS_Eval(ctx, src, strlen(src), "<re>", JS_EVAL_FLAG_COMPILE_ONLY);
    uint8_t* blob;

    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return NULL;
    }
    blob = JS_WriteObject(ctx, plen, obj, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    return blob;
}

static char* text_of(JSContext* ctx, JSValue v)
{
    const char* s;
    char* out;

    if (JS_IsException(v))
        v = JS_GetException(ctx);
    s = JS_ToCString(ctx, v);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, v);
        return strdup("(unprintable)");
    }
    out = strdup(s);
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, v);
    return out;
}

static const char* const literals[] = {
    "/abc/", "/a|b|c/g", "/(?<year>\\d{4})-(?<month>\\d\\d)/u", "/(a)(b)\\2\\1/i",
    "/(?:ab){2,5}?c*d+e??/", "/(?=foo)(?!bar)(?<=x)(?<!y)z/", "/^start.*end$/ms",
    "/[a-z0-9_]+@[a-z]+\\.com/dgy", "/[[\\q{ab|cd|ef}\\p{L}]--[a-f]]/v", "/\\u{1F600}[\\u{1F300}-\\u{1F5FF}]*/u",
    "/\\b\\w+\\B\\s\\S\\d\\D/", "/(?<n>x)(?:y\\k<n>)*?/", "/[^abc][^\\s\\d]/", "/(?i:ab)c(?-i:d)/i",
    "/(a*)*b/", "/(a|b?){3,}c/", "/\\1(a)/", "/(?<=(\\d+)(\\d+))$/", "/[]/", "/[^]/", "/(?:)/",
    "/(?<a>1)|(?<a>2)/", "/.{0,1000}x/s", "/\\p{Script=Greek}+/u", "/[\\0-\\x7f]{2}/",
};

static void completeness(void)
{
    static const char tail[] = "; var out = String(r); "
                               "var s = 'foobarzstart abc@x.com 2026-12-10 abbaababababcddd end xyy 12';"
                               "r.lastIndex = 0; var m = r.exec(s); out + JSON.stringify(m) + (m && m.index) + JSON.stringify(m && m.groups)";
    unsigned i;

    for (i = 0; i < sizeof(literals) / sizeof(literals[0]); i++) {
        static const char* const wraps[] = {
            "var r = %s", "var r = (function () { return %s })()", "var r = (function* () { yield %s })().next().value",
            "class K { m() { return %s } } var r = new K().m()", "var r = [1].map(x => x ? %s : /z/g)[0]",
        };
        unsigned w;
        for (w = 0; w < sizeof(wraps) / sizeof(wraps[0]); w++) {
            char head[512], src[1200], name[600];
            JSRuntime* rt = JS_NewRuntime();
            JSContext* ctx = JS_NewContext(rt);
            char *want, *got;
            uint8_t* blob;
            size_t len;
            JSValue obj;

            snprintf(head, sizeof(head), wraps[w], literals[i]);
            snprintf(src, sizeof(src), "%s%s", head, tail);
            snprintf(name, sizeof(name), "complete %s", head);
            want = text_of(ctx, JS_Eval(ctx, src, strlen(src), "<re>", 0));
            blob = image(ctx, src, &len);
            if (!blob) {
                fail(name, "does not compile");
            } else {
                JS_FreeContext(ctx);
                ctx = JS_NewContext(rt);
                obj = JS_ReadObject(ctx, blob, len, JS_READ_OBJ_BYTECODE);
                if (JS_IsException(obj)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                    fail(name, "genuine image rejected");
                } else {
                    got = text_of(ctx, JS_EvalFunction(ctx, obj));
                    if (strcmp(want, got)) {
                        fprintf(stderr, "  want %.300s\n  got  %.300s\n", want, got);
                        fail(name, "reloaded result differs");
                    }
                    free(got);
                }
                js_free(ctx, blob);
            }
            free(want);
            JS_FreeContext(ctx);
            JS_FreeRuntime(rt);
        }
    }
}

static const char subject[] = "/(a)b(?=c)(?<n>d)\\3(?:ef){2,3}x*/.exec('abcddefefxx') + ''";
static const char pattern[] = "(a)b(?=c)(?<n>d)\\3(?:ef){2,3}x*";

typedef struct {
    JSRuntime* rt;
    JSContext* ctx;
    uint8_t* blob;
    size_t len;
    uint8_t* re;
    int re_len;
    size_t at;
} Img;

static int img_open(Img* m)
{
    char err[128];
    size_t i;

    m->rt = JS_NewRuntime();
    m->ctx = JS_NewContext(m->rt);
    m->blob = image(m->ctx, subject, &m->len);
    m->re = lre_compile(&m->re_len, err, sizeof(err), pattern, strlen(pattern), 0, m->ctx);
    if (!m->blob || !m->re)
        return -1;
    for (i = 0; i + (size_t)m->re_len <= m->len; i++) {
        if (!memcmp(m->blob + i, m->re, (size_t)m->re_len)) {
            m->at = i;
            return 0;
        }
    }
    return -1;
}

static void img_close(Img* m)
{
    js_free(m->ctx, m->blob);
    js_free(m->ctx, m->re);
    JS_FreeContext(m->ctx);
    JS_FreeRuntime(m->rt);
}

static int accepted(JSContext* ctx, const uint8_t* blob, size_t len)
{
    JSValue obj = JS_ReadObject(ctx, blob, len, JS_READ_OBJ_BYTECODE);

    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    JS_FreeValue(ctx, obj);
    return 1;
}

static void hostile(const char* name, const uint8_t* blob, size_t len)
{
    pid_t pid;
    int st = 0;

    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        alarm(20);
        JSRuntime* rt = JS_NewRuntime();
        JSContext* ctx = JS_NewContext(rt);
        JSValue obj = JS_ReadObject(ctx, blob, len, JS_READ_OBJ_BYTECODE);

        if (JS_IsException(obj)) {
            fprintf(stderr, "  %s: %s\n", name, text_of(ctx, obj));
            _exit(10);
        }
        free(text_of(ctx, JS_EvalFunction(ctx, obj)));
        _exit(11);
    }
    if (pid < 0 || waitpid(pid, &st, 0) != pid) {
        fail(name, "fork failed");
        return;
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == 10)
        fprintf(stderr, "[%s] ok\n", name);
    else if (WIFEXITED(st) && WEXITSTATUS(st) == 11)
        fail(name, "hostile image accepted and evaluated");
    else
        fail(name, "hostile image accepted and crashed");
}

static int re_next(const uint8_t* re, int pos)
{
    int op = re[pos], n = re_size[op];

    if (op == R_range || op == R_range_i)
        n += (re[pos + 1] | re[pos + 2] << 8) * 4;
    else if (op == R_range32 || op == R_range32_i)
        n += (re[pos + 1] | re[pos + 2] << 8) * 8;
    else if (op >= R_back_reference && op <= R_backward_back_reference_i)
        n += re[pos + 1];
    return pos + n;
}

static int re_find(const Img* m, int op_lo, int op_hi)
{
    int len = m->re[4] | m->re[5] << 8, pos;

    for (pos = RE_HDR; pos < RE_HDR + len; pos = re_next(m->re, pos)) {
        if (m->re[pos] >= op_lo && m->re[pos] <= op_hi)
            return pos;
    }
    return -1;
}

static void suspects(void)
{
    static const char* const names[] = {
        "capture index out of range", "register index out of range",
        "lookahead_match without lookahead", "split onto itself",
        "match without save_start", "header length past the string",
    };
    unsigned k;

    for (k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        Img m;
        uint8_t* r;
        int pos = 0;

        if (img_open(&m)) {
            fail(names[k], "setup: regexp bytecode not found in image");
            return;
        }
        r = m.blob + m.at;
        switch (k) {
        case 0:
            pos = re_find(&m, R_save_start, R_save_start);
            if (pos >= 0)
                r[pos + 1] = 200;
            break;
        case 1:
            pos = re_find(&m, R_set_i32, R_set_i32);
            if (pos >= 0)
                r[pos + 1] = 200;
            break;
        case 2:
            pos = re_find(&m, R_lookahead, R_lookahead);
            if (pos >= 0)
                r[pos] = R_goto;
            break;
        case 3:
            pos = re_find(&m, R_split_goto_first, R_split_next_first);
            if (pos >= 0) {
                r[pos] = R_split_next_first;
                r[pos + 1] = 0xfb;
                r[pos + 2] = r[pos + 3] = r[pos + 4] = 0xff;
            }
            break;
        case 4:
            pos = re_find(&m, R_save_start, R_save_start);
            if (pos >= 0)
                r[pos] = r[pos + 1] = R_line_start_m;
            break;
        case 5:
            r[4] = r[5] = r[6] = 0xff;
            r[7] = 0x7f;
            break;
        }
        if (pos < 0)
            fail(names[k], "setup: opcode not emitted by this pattern");
        else
            hostile(names[k], m.blob, m.len);
        img_close(&m);
    }
}

static int genuine(JSContext* ctx, const uint8_t* re, int re_len)
{
    int flags = (re[0] | re[1] << 8) & ~LRE_FLAG_NAMED_GROUPS, len = 0, ok;
    char err[128];
    uint8_t* fresh;

    if ((flags & LRE_FLAG_UNICODE) && (flags & LRE_FLAG_UNICODE_SETS))
        return 0;
    fresh = lre_compile(&len, err, sizeof(err), pattern, strlen(pattern), flags, ctx);
    if (!fresh)
        return 0;
    ok = len == re_len && !memcmp(fresh, re, (size_t)len);
    js_free(ctx, fresh);
    return ok;
}

static void every_byte(void)
{
    Img m;
    int i, k, tried = 0, kept = 0, bad = 0;

    if (img_open(&m)) {
        fail("every byte", "setup");
        return;
    }
    for (i = 0; i < m.re_len; i++) {
        uint8_t old = m.blob[m.at + i];
        const uint8_t values[] = {
            (uint8_t)(old ^ 1), (uint8_t)(old ^ 0x80), (uint8_t)(old + 1), 0, 0xff, 5,
        };
        for (k = 0; k < (int)sizeof(values); k++) {
            if (values[k] == old)
                continue;
            m.blob[m.at + i] = values[k];
            tried++;
            if (accepted(m.ctx, m.blob, m.len)) {
                if (genuine(m.ctx, m.blob + m.at, m.re_len))
                    kept++;
                else
                    bad++;
            }
            m.blob[m.at + i] = old;
        }
    }
    fprintf(stderr, "[every byte] %d mutants, %d genuine accepted, %d forged accepted\n", tried, kept, bad);
    if (bad || tried < 100)
        fail("every byte", "forged regexp bytecode accepted");
    img_close(&m);
}

static int literal_site(const uint8_t* blob, size_t len)
{
    size_t i;

    for (i = 0; i + 5 <= len; i++) {
        if (blob[i] == T_push_const8 && blob[i + 2] == T_push_const8 && blob[i + 3] == blob[i + 1] + 1 && blob[i + 4] == T_regexp)
            return (int)i;
    }
    return -1;
}

static void operands(void)
{
    static const char src[] = "(function () { var a = [/(x)y/g, 1, 2, 3, 4, 5, 6, 7, 8, 9]; return a })() + ''";
    static const char* const names[] = {
        "operand is another constant", "operand is not a constant", "jump into regexp", "jump onto the operand",
    };
    unsigned k;

    for (k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        JSRuntime* rt = JS_NewRuntime();
        JSContext* ctx = JS_NewContext(rt);
        size_t len;
        uint8_t* blob = image(ctx, src, &len);
        int at = blob ? literal_site(blob, len) : -1;

        if (at < 0) {
            fail(names[k], "setup: literal site not found");
        } else {
            uint8_t* p = blob + at;
            uint8_t pat = p[1];

            switch (k) {
            case 0:
                p[3] = pat;
                break;
            case 1:
                p[2] = T_push_i8;
                p[3] = 0;
                break;
            case 2: {
                const uint8_t code[] = {
                    T_push_const8, pat, T_push_const8, pat, T_goto8, 5,
                    T_push_const8, pat, T_push_const8, (uint8_t)(pat + 1), T_regexp, T_return,
                };
                int i = (int)sizeof(code);
                memcpy(p, code, sizeof(code));
                p[i] = T_return_undef;
                break;
            }
            }
            if (k == 3) {
                const uint8_t code[] = {
                    T_push_const8, pat, T_push_const8, (uint8_t)(pat + 1), T_goto8, 3,
                    T_push_const8, pat, T_push_const8, (uint8_t)(pat + 1), T_regexp, T_return,
                };
                memcpy(p, code, sizeof(code));
                p[sizeof(code)] = T_return_undef;
            }
            if (k >= 2) {
                size_t i;
                for (i = (size_t)at + 13; i + 1 < len && p[i - at] != T_return; i++)
                    p[i - at] = T_return_undef;
                if (i < len)
                    p[i - at] = T_return_undef;
            }
            hostile(names[k], blob, len);
        }
        if (blob)
            js_free(ctx, blob);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
}

static long fail_after = -1;

static void* oom_malloc(JSMallocState* s, size_t size)
{
    (void)s;
    if (fail_after == 0)
        return NULL;
    if (fail_after > 0)
        fail_after--;
    return malloc(size);
}

static void oom_free(JSMallocState* s, void* ptr)
{
    (void)s;
    free(ptr);
}

static void* oom_realloc(JSMallocState* s, void* ptr, size_t size)
{
    (void)s;
    if (!size) {
        free(ptr);
        return NULL;
    }
    if (fail_after == 0)
        return NULL;
    if (fail_after > 0)
        fail_after--;
    return realloc(ptr, size);
}

static void refused_allocations(void)
{
    static const JSMallocFunctions mf = { oom_malloc, oom_free, oom_realloc, NULL };
    static const char src[] = "var a = [/(?<y>\\d{4})-x/dg, /[[\\q{ab|cd}\\p{L}]--[a-f]]/v]; String(a)";
    long n;
    int loaded = 0;

    for (n = 0; n < 5000 && !loaded; n++) {
        JSRuntime* rt = JS_NewRuntime2(&mf, NULL);
        JSContext* ctx = JS_NewContext(rt);
        size_t len;
        uint8_t* blob = image(ctx, src, &len);
        JSValue obj;

        if (!blob) {
            fail("refused allocation", "setup");
            n = 5000;
        } else {
            fail_after = n;
            obj = JS_ReadObject(ctx, blob, len, JS_READ_OBJ_BYTECODE);
            fail_after = -1;
            if (JS_IsException(obj)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                loaded = 1;
                free(text_of(ctx, JS_EvalFunction(ctx, obj)));
            }
            js_free(ctx, blob);
        }
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    fprintf(stderr, "[refused allocation] %ld points\n", n - 1);
    if (!loaded || n < 10)
        fail("refused allocation", "load never succeeded or never allocated");
}

int main(void)
{
    completeness();
    suspects();
    every_byte();
    operands();
    refused_allocations();
    fprintf(stderr, "test_bc_regexp: %d failure(s)\n", failures);
    return failures != 0;
}
