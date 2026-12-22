// covers: c:src/builtins/builtin-string.c c:src/builtins/poll.inc.c c:src/builtins/builtin-promise.c c:src/serialize/bc_read.inc.c c:src/object/property_set_convert.inc.c c:src/modules/libc/libc-global.c c:src/libunicode.c -- long native string ops poll the interrupt handler
// Every native string op that walks a long input polls the interrupt handler at least once per DYN_POLL_BYTES (1 MiB)
// of output or input bytes, so a --timeout-ms deadline or an embedder interrupt stops it mid-walk (gatefix: an
// unpolled "a".repeat(2**29) fill ran > 550 ms past a 1 ms deadline under load; "".padStart(2**30-2, "ab") made 5e8
// concat calls with no poll). Deterministic, no clock: per op the handler counts its calls while armed (arm() right
// before the op, disarm() right after), and the op must poll at least STRPOLL_MIN (STRPOLL_MB - 2 = 6) times on a STRPOLL_MB (8) MiB
// input (a doubling fill copies its first MiB in growing pieces with no poll; the last piece needs none). Then the same op runs with a one-shot handler that fires on its 3rd armed poll: the eval must end with the
// uncatchable interrupt, no catch block or later statement runs, the error stack's top frame is the native op
// ("(native)"), and the runtime frees cleanly (an interrupted fill frees its StringBuffer; LSan in the san build).
// normalize-diff: normalize works in 256 Ki chunks cut only before a unicode_normalize_boundary code point (its canonical
// and its compat decomposition both start with a ccc-0 code point that is never the second of a composition and not a
// Hangul V/T jamo; never inside a surrogate pair), so in all 4 forms it must equal one whole-input pass. normalize-cut plants each excluded class right at the cut: a combining
// mark (ccc), Hangul V and T jamo, Oriya U+0B3E and Sinhala U+0DCF (ccc-0 second of a composition), halfwidth voiced
// mark U+FF9E (compat-decomposes to U+3099, composes under NFKC), U+0F73 after U+0301 (decomposes to ccc-129 U+0F71). content: repeat/padStart/padEnd at >= 3 MiB equal an
// Array.join build; lastIndexOf with a two-way-fallback needle planted across each 1 MiB polled-window edge (narrow and
// wide, with and without fromIndex) equals the last forward indexOf hit; btoa/atob (length mod 3, UTF-8 and whitespace
// phases), the URI and escape codecs (surrogate pairs and %-sequences at every phase) and split('')/split(sep) over
// several 1 MiB blocks equal small-piece references. Not polled: a run with no boundary at all (only combining marks or
// V/T jamo) stays one normalize chunk.
// STRPOLL_ONLY=name,... picks ops; STRPOLL_VERBOSE=1 prints each count.
#include "dynajs.h"
#include "libunicode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

JSValue js_global_btoa(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue js_global_atob(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

static int armed, fired, polls, fire_at;
static int fails, checks;

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!armed)
        return 0;
    polls++;
    if (fire_at && !fired && polls >= fire_at) {
        fired = 1;
        return 1;
    }
    return 0;
}

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s: %s\n", name, what);
    }
}

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    polls = 0;
    armed = 1;
    return JS_UNDEFINED;
}

static JSValue js_disarm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 0;
    return JS_NewInt32(ctx, polls);
}

typedef struct {
    const char* name;
    const char* setup;
    const char* op;
    const char* frame;
} op_t;

static const op_t OPS[] = {
    { "control-loop", "globalThis.N = MB << 20;", "(() => { let k = 0; for (let i = 0; i < N; i++) k += i; return k; })()", NULL },
    { "control-replaceAll", "globalThis.s = 'a'.repeat(MB << 20);", "s.replaceAll('a', 'bb')", "at replaceAll (native)" },
    { "repeat1", "globalThis.N = MB << 20;", "'a'.repeat(N)", "at repeat (native)" },
    { "repeat2", "globalThis.N = MB << 19;", "'ab'.repeat(N)", "at repeat (native)" },
    { "repeat-wide", "globalThis.N = MB << 19;", "'\\u0101'.repeat(N)", "at repeat (native)" },
    { "repeat-wide2", "globalThis.N = MB << 18;", "'\\u0101b'.repeat(N)", "at repeat (native)" },
    { "padStart1", "globalThis.N = MB << 20;", "''.padStart(N, 'a')", "at padStart (native)" },
    { "padStart2", "globalThis.N = MB << 20;", "''.padStart(N, 'ab')", "at padStart (native)" },
    { "padEnd1", "globalThis.N = MB << 20;", "'x'.padEnd(N)", "at padEnd (native)" },
    { "padEnd3", "globalThis.N = MB << 20;", "'x'.padEnd(N, 'abc')", "at padEnd (native)" },
    { "normalize", "globalThis.s = '\\u00e9'.repeat(MB << 19);", "s.normalize('NFD')", "at normalize (native)" },
    { "normalize-ascii", "globalThis.s = 'a'.repeat(MB << 20);", "s.normalize('NFC')", "at normalize (native)" },
    { "normalize-cyrillic", "globalThis.s = '\\u0430'.repeat(MB << 19);", "s.normalize('NFD')", "at normalize (native)" },
    { "normalize-kana", "globalThis.s = '\\u30a2'.repeat(MB << 19);", "s.normalize('NFKC')", "at normalize (native)" },
    { "normalize-astral", "globalThis.s = '\\u{1f600}'.repeat(MB << 18);", "s.normalize('NFC')", "at normalize (native)" },
    { "split-empty", "globalThis.s = 'a'.repeat(MB << 17);", "s.split('')", "at split (native)" },
    { "split-char", "globalThis.s = 'ab'.repeat(MB << 18);", "s.split('a')", "at split (native)" },
    { "lastIndexOf", "globalThis.s = 'a'.repeat(MB << 20);", "s.lastIndexOf('b')", "at lastIndexOf (native)" },
    { "lastIndexOf-long", "globalThis.s = 'ab'.repeat(MB << 19); globalThis.t = 'ab'.repeat(300) + 'c';", "s.lastIndexOf(t)", "at lastIndexOf (native)" },
    { "encodeURIComponent", "globalThis.s = 'a b '.repeat(MB << 18);", "encodeURIComponent(s)", "at encodeURIComponent (native)" },
    { "encodeURI", "globalThis.s = 'a b '.repeat(MB << 18);", "encodeURI(s)", "at encodeURI (native)" },
    { "decodeURIComponent", "globalThis.s = '%20a'.repeat(MB << 18);", "decodeURIComponent(s)", "at decodeURIComponent (native)" },
    { "escape", "globalThis.s = 'a b '.repeat(MB << 18);", "escape(s)", "at escape (native)" },
    { "unescape", "globalThis.s = '%20a'.repeat(MB << 18);", "unescape(s)", "at unescape (native)" },
    { "Array.from", "globalThis.s = 'a'.repeat(MB << 17);", "Array.from(s)", "at from (native)" },
    { "btoa", "globalThis.s = 'a'.repeat(MB << 20);", "btoa(s)", "at btoa (native)" },
    { "atob", "globalThis.s = 'YWJj'.repeat(MB << 18);", "atob(s)", "at atob (native)" },
    { "spread", "globalThis.s = 'a'.repeat(MB << 17);", "[...s]", NULL },
};


static void* diff_realloc(void* opaque, void* ptr, size_t size)
{
    (void)opaque;
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

static size_t put_utf8(char* o, uint32_t c)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xc0 | (c >> 6));
        o[1] = (char)(0x80 | (c & 0x3f));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xe0 | (c >> 12));
        o[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        o[2] = (char)(0x80 | (c & 0x3f));
        return 3;
    }
    o[0] = (char)(0xf0 | (c >> 18));
    o[1] = (char)(0x80 | ((c >> 12) & 0x3f));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3f));
    o[3] = (char)(0x80 | (c & 0x3f));
    return 4;
}

static char* to_utf8(const uint32_t* cp, int n, size_t* len)
{
    char* o = (char*)malloc((size_t)n * 4 + 1);
    size_t k = 0;
    int i;
    if (!o)
        return NULL;
    for (i = 0; i < n; i++)
        k += put_utf8(o + k, cp[i]);
    o[k] = 0;
    *len = k;
    return o;
}

static void normalize_diff(void)
{
    static const uint32_t pool[] = { 'a', 'e', 'A', ' ', 0xe9, 0xc5, 0xa8, 0x149, 0x300, 0x301, 0x308, 0x323, 0x30a,
        0x327, 0x345, 0x391, 0x3b1, 0x1100, 0x1161, 0x11a8, 0xac00, 0xd55c, 0x4e00, 0x9fa5, 0xfb01, 0x2460, 0x1e0a,
        0x0f73, 0x0b47, 0x0b3e, 0x1f80, 0x212b, 0x1d15e, 0x2f800, 0x0344, 0x430, 0x439, 0x306, 0x0dd9, 0x0dcf, 0x0dda,
        0xff76, 0xff9e, 0xff9f, 0x30ab, 0x3099, 0x1112, 0x1175, 0x11c2, 0xd7a3 };
    static const char* forms[] = { "NFC", "NFD", "NFKC", "NFKD" };
    int n = 700000, f, i;
    uint32_t* cp = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)n);
    unsigned seed = 0x5eedu;
    size_t ulen;
    char* u;
    if (!cp)
        return;
    for (i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        cp[i] = (seed >> 16) % 3 == 0 ? 0x300 + (seed >> 8) % 0x70 : pool[(seed >> 12) % (sizeof pool / sizeof pool[0])];
    }
    u = to_utf8(cp, n, &ulen);
    for (f = 0; u && f < 4; f++) {
        JSRuntime* rt = JS_NewRuntime();
        JSContext* ctx = JS_NewContext(rt);
        uint32_t* want = NULL;
        int wl = unicode_normalize(&want, cp, n, (UnicodeNormalizationEnum)(UNICODE_NFC + f), NULL, diff_realloc);
        JSValue g = JS_GetGlobalObject(ctx), s = JS_NewStringLen(ctx, u, ulen), r;
        char src[64];
        size_t wlen = 0, glen = 0;
        char* w = wl >= 0 ? to_utf8(want, wl, &wlen) : NULL;
        const char* got;
        JS_SetPropertyStr(ctx, g, "s", s);
        snprintf(src, sizeof src, "s.normalize('%s')", forms[f]);
        r = JS_Eval(ctx, src, strlen(src), "<diff>", 0);
        got = JS_IsException(r) ? NULL : JS_ToCStringLen(ctx, &glen, r);
        check(w && got && glen == wlen && memcmp(got, w, wlen) == 0, forms[f],
            "chunked normalize equals one unicode_normalize over the whole input (700k random code points)");
        JS_FreeCString(ctx, got);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, g);
        free(w);
        free(want);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    free(u);
    free(cp);
}

static void normalize_cut(void)
{
    enum { STEP = 1 << 18, N = STEP + 64 };
    static const uint32_t marks[] = { 0x300, 0x301, 0x1161, 0x11a8, 0x0b3e, 0x0dcf, 0xff9e, 0x3099, 'b', 0x0f73 },
        before[] = { 'e', 'a', 0x1100, 0xac00, 0x0b47, 0x0dd9, 0xff76, 0x30ab, 0x1f600, 0x301 };
    static const char* forms[] = { "NFC", "NFD", "NFKC", "NFKD" };
    size_t m;
    for (m = 0; m < 4 * (sizeof marks / sizeof marks[0]); m++) {
        int f = (int)(m & 3);
        char src[64];
        uint32_t* cp = (uint32_t*)malloc(sizeof(uint32_t) * N);
        uint32_t* want = NULL;
        JSRuntime* rt = JS_NewRuntime();
        JSContext* ctx = JS_NewContext(rt);
        size_t ulen = 0, wlen = 0, glen = 0;
        char *u, *w = NULL;
        const char* got = NULL;
        int i, wl;
        JSValue g, r;
        if (!cp)
            break;
        for (i = 0; i < N; i++)
            cp[i] = 'a';
        cp[STEP - 1] = before[m >> 2];
        cp[STEP] = marks[m >> 2];
        cp[STEP + 1] = 0x301;
        u = to_utf8(cp, N, &ulen);
        wl = unicode_normalize(&want, cp, N, (UnicodeNormalizationEnum)(UNICODE_NFC + f), NULL, diff_realloc);
        w = wl >= 0 ? to_utf8(want, wl, &wlen) : NULL;
        g = JS_GetGlobalObject(ctx);
        JS_SetPropertyStr(ctx, g, "s", JS_NewStringLen(ctx, u ? u : "", ulen));
        snprintf(src, sizeof src, "s.normalize('%s')", forms[f]);
        r = JS_Eval(ctx, src, strlen(src), "<cut>", 0);
        got = JS_IsException(r) ? NULL : JS_ToCStringLen(ctx, &glen, r);
        check(w && got && glen == wlen && memcmp(got, w, wlen) == 0, forms[f],
            "a chunk cut where the code point after the 256 Ki step is a non-boundary keeps the sequence whole");
        JS_FreeCString(ctx, got);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, g);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        free(w);
        free(want);
        free(u);
        free(cp);
    }
}

static const char CONTENT_JS[] =
    "(function () {\n"
    "  var bad = [], N = 3 << 20;\n"
    "  function eq(name, got, want) { if (got !== want) bad.push(name + ' got ' + (typeof got === 'string' ? got.length : got) + ' want ' + (typeof want === 'string' ? want.length : want)); }\n"
    "  var pats = ['q', 'ab', 'abc', 'abcdefg', '\\u0101', '\\u0101b', 'x\\u0101yz'], bases = ['', 'Bz', 'B\\u0101'];\n"
    "  for (var i = 0; i < pats.length; i++) {\n"
    "    var pat = pats[i], n = Math.ceil((N + 16) / pat.length), full = Array(n + 1).join(pat);\n"
    "    eq('repeat ' + i, pat.repeat(n), full);\n"
    "    for (var j = 0; j < bases.length; j++) {\n"
    "      var b = bases[j], L = N + 7;\n"
    "      eq('padStart ' + i + '/' + j, b.padStart(L, pat), full.slice(0, L - b.length) + b);\n"
    "      eq('padEnd ' + i + '/' + j, b.padEnd(L, pat), b + full.slice(0, L - b.length));\n"
    "    }\n"
    "  }\n"
    "  var cases = 0;\n"
    "  for (var wide = 0; wide < 2; wide++) {\n"
    "    var c = wide ? '\\u0101' : 'a', m = 101, nd = c.repeat(m - 1) + 'b', TL = 3 << 20, A = c.repeat(TL);\n"
    "    var w = Math.max((1 << 20) >> wide, 2 * m), froms = [undefined, TL - 5000];\n"
    "    for (var fi = 0; fi < froms.length; fi++) {\n"
    "      var from = froms[fi], S = from === undefined ? TL - m : Math.min(from, TL - m);\n"
    "      var hi0 = S - 33 + m, lo1 = hi0 - w, lo2 = lo1 + m - 1 - w, ps = [-1, 0, 1, S, S + 1];\n"
    "      [lo1, lo2].forEach(function (e) { for (var d = -m - 8; d <= 8; d++) ps.push(e + d); });\n"
    "      for (var k = 0; k < ps.length; k++) {\n"
    "        var p = ps[k];\n"
    "        if (p > TL - m) continue;\n"
    "        var t = p < 0 ? A : A.slice(0, p + m - 1) + 'b' + A.slice(p + m), want = -1, q = t.indexOf(nd);\n"
    "        while (q !== -1 && q <= S) { want = q; q = t.indexOf(nd, q + 1); }\n"
    "        eq('lastIndexOf wide=' + wide + ' from=' + from + ' p=' + p, from === undefined ? t.lastIndexOf(nd) : t.lastIndexOf(nd, from), want);\n"
    "        cases++;\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  var M = 1 << 20, W = 1 << 19, e3 = btoa('\\xe9\\xe9\\xe9');\n"
    "  try {\n"
    "  for (var off = 0; off < 2; off++) for (var r = 0; r < 3; r++) {\n"
    "    var k = Math.ceil(2.3 * M / 6), head = off ? 'a\\xe9\\xe9' : '', tail = '\\xe9'.repeat(r);\n"
    "    var s = head + '\\xe9'.repeat(3 * k) + tail, b64 = btoa(s);\n"
    "    eq('btoa off=' + off + ' r=' + r, b64, (off ? btoa(head) : '') + e3.repeat(k) + (r ? btoa(tail) : ''));\n"
    "    eq('atob roundtrip off=' + off + ' r=' + r, atob(b64), s);\n"
    "    cases += 2;\n"
    "  }\n"
    "  } catch (e) { bad.push('btoa threw ' + e); }\n"
    "  try {\n"
    "  for (var ph = 0; ph < 6; ph++) {\n"
    "    var n4 = Math.ceil(2.3 * M / 6);\n"
    "    eq('atob ws ph=' + ph, atob(' '.repeat(ph) + 'YW\\tJj\\n'.repeat(n4) + 'YQ=='), 'abc'.repeat(n4) + 'a');\n"
    "    cases++;\n"
    "  }\n"
    "  eq('atob utf8', atob('6enp'.repeat(Math.ceil(2.3 * M / 4))), '\\xe9'.repeat(3 * Math.ceil(2.3 * M / 4)));\n"
    "  } catch (e) { bad.push('atob threw ' + e); }\n"
    "  try {\n"
    "  for (var off = 0; off < 2; off++) {\n"
    "    var n = Math.ceil(2.2 * W / 2), pre = 'a'.repeat(off), s = pre + '\\u{1f600}'.repeat(n), want = pre + '%F0%9F%98%80'.repeat(n);\n"
    "    eq('encodeURIComponent off=' + off, encodeURIComponent(s), want);\n"
    "    eq('encodeURI off=' + off, encodeURI(s), want);\n"
    "    var t = pre + '\\u0101'.repeat(n * 2);\n"
    "    eq('escape off=' + off, escape(t), pre + '%u0101'.repeat(n * 2));\n"
    "    cases += 3;\n"
    "  }\n"
    "  } catch (e) { bad.push('encode threw ' + e); }\n"
    "  try {\n"
    "  for (var off = 0; off < 9; off++) {\n"
    "    var n = Math.ceil(2.2 * M / 9), pre = 'a'.repeat(off), s = pre + '%E2%82%AC'.repeat(n), want = pre + '\\u20ac'.repeat(n);\n"
    "    eq('decodeURIComponent off=' + off, decodeURIComponent(s), want);\n"
    "    if (off < 3) eq('decodeURI wide off=' + off, decodeURI('\\u0101' + s), '\\u0101' + want);\n"
    "    cases += 2;\n"
    "  }\n"
    "  } catch (e) { bad.push('decode threw ' + e); }\n"
    "  try {\n"
    "  for (var off = 0; off < 6; off++) {\n"
    "    var n = Math.ceil(2.2 * M / 6), pre = 'a'.repeat(off);\n"
    "    eq('unescape u off=' + off, unescape(pre + '%u0101'.repeat(n)), pre + '\\u0101'.repeat(n));\n"
    "    if (off < 3) eq('unescape x off=' + off, unescape(pre + '%E9'.repeat(n * 2)), pre + '\\xe9'.repeat(n * 2));\n"
    "    cases += 2;\n"
    "  }\n"
    "  } catch (e) { bad.push('unescape threw ' + e); }\n"
    "  try {\n"
    "  var B = Math.floor(M / 17), ss = 'abcdefg'.repeat(30000), ws = '\\u0101bc'.repeat(70000);\n"
    "  [ss, ws].forEach(function (x, wi) {\n"
    "    var r = x.split('');\n"
    "    eq('split-empty len w=' + wi, r.length, x.length);\n"
    "    eq('split-empty join w=' + wi, r.join(''), x);\n"
    "    for (var q = B - 2; q <= B + 2; q++) { eq('split-empty at ' + q, r[q], x[q]); eq('split-empty at ' + (2 * B + q - B), r[2 * B + q - B], x[2 * B + q - B]); }\n"
    "    eq('split-empty limit w=' + wi, x.split('', B + 1).join(''), x.slice(0, B + 1));\n"
    "    cases += 4;\n"
    "  });\n"
    "  } catch (e) { bad.push('split-empty threw ' + e); }\n"
    "  try {\n"
    "  ['ab,', '\\u0101b,'].forEach(function (u, wi) {\n"
    "    var t = u.repeat(400000), r = t.split(',');\n"
    "    eq('split-sep len w=' + wi, r.length, 400001);\n"
    "    eq('split-sep join w=' + wi, r.join(','), t);\n"
    "    eq('split-sep limit w=' + wi, t.split(',', 300000).length, 300000);\n"
    "    cases += 3;\n"
    "  });\n"
    "  } catch (e) { bad.push('split-sep threw ' + e); }\n"
    "  var fam = {}; bad.forEach(function (x) { fam[x.split(' ')[0]] = 1; });\n"
    "  return cases + ':' + (bad.length ? Object.keys(fam).join(',') + ' | ' + bad.slice(0, 6).join('; ') : '');\n"
    "})()";

static JSContext* new_ctx(JSRuntime* rt, int mb);

static void content_diff(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = new_ctx(rt, 8);
    JSValue r = JS_Eval(ctx, CONTENT_JS, sizeof CONTENT_JS - 1, "<content>", 0);
    const char* s = JS_IsException(r) ? NULL : JS_ToCString(ctx, r);
    const char* colon = s ? strchr(s, ':') : NULL;
    if (JS_IsException(r))
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(colon && atoi(s) > 400 && colon[1] == 0, "content",
        "repeat/pad, windowed lastIndexOf, btoa/atob, URI/escape codecs and split over block edges equal their references");
    if (!colon || colon[1])
        printf("  content: %s\n", s ? s : "(exception)");
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, r);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}


static int want(const char* name)
{
    const char* o = getenv("STRPOLL_ONLY");
    return !o || !*o || strstr(o, name) != NULL;
}

static JSContext* new_ctx(JSRuntime* rt, int mb)
{
    JSContext* ctx = JS_NewContext(rt);
    JSValue g;
    if (!ctx)
        return NULL;
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, js_arm, "arm", 0));
    JS_SetPropertyStr(ctx, g, "disarm", JS_NewCFunction(ctx, js_disarm, "disarm", 0));
    JS_SetPropertyStr(ctx, g, "btoa", JS_NewCFunction(ctx, js_global_btoa, "btoa", 1));
    JS_SetPropertyStr(ctx, g, "atob", JS_NewCFunction(ctx, js_global_atob, "atob", 1));
    JS_SetPropertyStr(ctx, g, "MB", JS_NewInt32(ctx, mb));
    JS_FreeValue(ctx, g);
    return ctx;
}

static int eval_ok(JSContext* ctx, const char* src, const char* name)
{
    JSValue v = JS_Eval(ctx, src, strlen(src), "<setup>", 0);
    int ok = !JS_IsException(v);
    if (!ok)
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    check(ok, name, "setup eval");
    return ok;
}

static int count_polls(const op_t* o, int mb)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = new_ctx(rt, mb);
    char src[512];
    int n = -1;
    armed = fired = polls = fire_at = 0;
    JS_SetInterruptHandler(rt, handler, NULL);
    if (ctx && eval_ok(ctx, o->setup, o->name)) {
        JSValue v;
        snprintf(src, sizeof src, "arm(); void (%s); disarm()", o->op);
        v = JS_Eval(ctx, src, strlen(src), "<count>", 0);
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        else if (JS_ToInt32(ctx, &n, v))
            n = -1;
        JS_FreeValue(ctx, v);
    }
    armed = 0;
    if (ctx)
        JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return n;
}

static void one_shot(const op_t* o, int mb)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = new_ctx(rt, mb);
    char src[512];
    armed = fired = polls = 0;
    fire_at = 3;
    JS_SetInterruptHandler(rt, handler, NULL);
    if (ctx && eval_ok(ctx, o->setup, o->name)) {
        JSValue v, g, c, l;
        snprintf(src, sizeof src, "try { arm(); void (%s); } catch (e) { globalThis.caught = 1; } globalThis.later = 1;", o->op);
        v = JS_Eval(ctx, src, strlen(src), "<shot>", 0);
        armed = 0;
        check(fired, o->name, "the one-shot handler fired inside the op");
        check(JS_IsException(v) && JS_HasUncatchableException(ctx), o->name, "the eval ends with the uncatchable interrupt");
        if (JS_IsException(v)) {
            JSValue e = JS_GetException(ctx);
            JSValue st = JS_GetPropertyStr(ctx, e, "stack");
            const char* s = JS_ToCString(ctx, st);
            if (!s)
                JS_FreeValue(ctx, JS_GetException(ctx));
            check(s != NULL, o->name, "the error has a string stack");
            if (o->frame) {
                const char* at = s ? strstr(s, "    at ") : NULL;
                int top = at && strncmp(at + 4, o->frame, strlen(o->frame)) == 0;
                check(top, o->name, "the top stack frame is the native op");
                if (!top)
                    printf("  stack: %s\n", s ? s : "(none)");
            }
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, st);
            JS_FreeValue(ctx, e);
        }
        JS_FreeValue(ctx, v);
        g = JS_GetGlobalObject(ctx);
        c = JS_GetPropertyStr(ctx, g, "caught");
        l = JS_GetPropertyStr(ctx, g, "later");
        check(JS_IsUndefined(c), o->name, "no catch block saw the interrupt");
        check(JS_IsUndefined(l), o->name, "no statement after the op ran");
        JS_FreeValue(ctx, c);
        JS_FreeValue(ctx, l);
        JS_FreeValue(ctx, g);
    }
    armed = 0;
    fire_at = 0;
    if (ctx)
        JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

int main(void)
{
    const char* e = getenv("STRPOLL_MB");
    const char* m = getenv("STRPOLL_MIN");
    int mb = e && atoi(e) > 0 ? atoi(e) : 8;
    int min = m && atoi(m) >= 0 ? atoi(m) : mb - 2;
    int verbose = getenv("STRPOLL_VERBOSE") != NULL;
    size_t i;
    for (i = 0; i < sizeof OPS / sizeof OPS[0]; i++) {
        const op_t* o = &OPS[i];
        int n;
        if (!want(o->name))
            continue;
        n = count_polls(o, mb);
        if (verbose || n < min)
            printf("  %-20s %d polls on %d MiB\n", o->name, n, mb);
        check(n >= min, o->name, "polls the interrupt handler at least STRPOLL_MIN times");
        if (n >= 3)
            one_shot(o, mb);
    }
    if (want("normalize-diff"))
        normalize_diff();
    if (want("normalize-cut"))
        normalize_cut();
    if (want("content"))
        content_diff();
    printf("test_string_poll: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
