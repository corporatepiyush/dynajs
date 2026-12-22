// covers: c:src/modules/email/email-module.c c:src/modules/email/email-parse.c c:src/modules/email/email-compose.c c:src/modules/email/email-enc.c
// Rule 18 for dyna:email, the two sweeps of tests/posix/test_posix_isweep.c (the template) for every case:
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; the option getters, header maps and address arrays that
//             parse, compose and replyHeaders read run JS, so a native that swallows the uncatchable exception and goes on fails the case;
//  oom:       tests/lib/dyn-oomrt.h refuses engine allocation N once (about 200 points per case): string and typed-array creation, promise
//             capabilities and class setup; each run ends without a crash and without a pending exception. The parser's own malloc calls are not refused by
//             this runtime; the engine allocations of every result object are.
// Usage: test_email_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

static const char* const cases[][2] = {
    { "parse headers addresses and body", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst msg = cr('From: Ann <ann@x.org>\\nTo: b@x.org, \\\"C, D\\\" <c@x.org>\\nSubject: =?UTF-8?B?Y2Fmw6k=?=\\nDate: Tue, 1 Jul 2003 10:52:37 +0200\\nMessage-ID: <m1@x.org>\\nContent-Type: multipart/mixed; boundary=bb\\n\\n--bb\\nContent-Type: text/plain; charset=utf-8\\nContent-Transfer-Encoding: quoted-printable\\n\\ncaf=C3=A9\\n--bb\\nContent-Type: application/pdf; name=a.pdf\\nContent-Disposition: attachment; filename=\\\"../a.pdf\\\"\\nContent-Transfer-Encoding: base64\\n\\nSGVsbG8=\\n--bb--\\n');\nconst e = await E.parse(msg); if (e.subject === 'caf\\u00e9' && e.from[0].address === 'ann@x.org' && e.to.length === 2) ok(); if (e.attachments.length === 1 && e.attachments[0].safeFilename === 'a.pdf') ok(); if (e.text.startsWith('caf')) ok(); if (e.date === Date.UTC(2003, 6, 1, 8, 52, 37)) ok();\n" },
    { "parse bytes and structure only", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst msg = cr('From: Ann <ann@x.org>\\nTo: b@x.org, \\\"C, D\\\" <c@x.org>\\nSubject: =?UTF-8?B?Y2Fmw6k=?=\\nDate: Tue, 1 Jul 2003 10:52:37 +0200\\nMessage-ID: <m1@x.org>\\nContent-Type: multipart/mixed; boundary=bb\\n\\n--bb\\nContent-Type: text/plain; charset=utf-8\\nContent-Transfer-Encoding: quoted-printable\\n\\ncaf=C3=A9\\n--bb\\nContent-Type: application/pdf; name=a.pdf\\nContent-Disposition: attachment; filename=\\\"../a.pdf\\\"\\nContent-Transfer-Encoding: base64\\n\\nSGVsbG8=\\n--bb--\\n');\nconst e = await E.parse(enc.encode(msg), { decodeBodies: false }); if (e.root.children.length === 2 && e.attachments[0].size === 0) ok(); const h = await E.parseHeaders(msg); if (h.length === 6) ok();\n" },
    { "parse option getters run JS", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst msg = cr('From: Ann <ann@x.org>\\nTo: b@x.org, \\\"C, D\\\" <c@x.org>\\nSubject: =?UTF-8?B?Y2Fmw6k=?=\\nDate: Tue, 1 Jul 2003 10:52:37 +0200\\nMessage-ID: <m1@x.org>\\nContent-Type: multipart/mixed; boundary=bb\\n\\n--bb\\nContent-Type: text/plain; charset=utf-8\\nContent-Transfer-Encoding: quoted-printable\\n\\ncaf=C3=A9\\n--bb\\nContent-Type: application/pdf; name=a.pdf\\nContent-Disposition: attachment; filename=\\\"../a.pdf\\\"\\nContent-Transfer-Encoding: base64\\n\\nSGVsbG8=\\n--bb--\\n');\nlet n = 0; const o = { get strict() { for (let i = 0; i < 50; i++) n++; return false; }, get decodeBodies() { for (let i = 0; i < 50; i++) n++; return true; }, get dyna() { for (let i = 0; i < 50; i++) n++; return { get maxDepth() { n++; return 8; }, get maxParts() { n++; return 64; } }; } }; if ((await E.parse(msg, o)).root.children.length === 2) ok();\n" },
    { "caps refuse and recover", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst msg = cr('From: Ann <ann@x.org>\\nTo: b@x.org, \\\"C, D\\\" <c@x.org>\\nSubject: =?UTF-8?B?Y2Fmw6k=?=\\nDate: Tue, 1 Jul 2003 10:52:37 +0200\\nMessage-ID: <m1@x.org>\\nContent-Type: multipart/mixed; boundary=bb\\n\\n--bb\\nContent-Type: text/plain; charset=utf-8\\nContent-Transfer-Encoding: quoted-printable\\n\\ncaf=C3=A9\\n--bb\\nContent-Type: application/pdf; name=a.pdf\\nContent-Disposition: attachment; filename=\\\"../a.pdf\\\"\\nContent-Transfer-Encoding: base64\\n\\nSGVsbG8=\\n--bb--\\n');\ntry { await E.parse(msg + 'z'.repeat(2000), { dyna: { maxMessageBytes: 1024 } }); leak('no throw'); } catch (e) { if (e instanceof E.EmailError && e.code === 'EMAIL_LIMIT') ok(); else leak(e); } try { await E.parse(msg, { dyna: { maxParts: 1 } }); leak('no throw'); } catch (e) { if (e.code === 'EMAIL_LIMIT') ok(); else leak(e); } try { await E.parse(msg, { strict: true, nope: 1 }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); } try { await E.parse(5); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "strict refuses duplicate singleton headers", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\ntry { await E.parse(cr('From: a@x.org\\nFrom: b@x.org\\n\\nx'), { strict: true }); leak('no throw'); } catch (e) { if (e.code === 'EMAIL_ANOMALY') ok(); else leak(e); } if ((await E.parse(cr('From: a@x.org\\nFrom: b@x.org\\n\\nx'))).anomalies.length === 1) ok();\n" },
    { "compose text html attachments", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst raw = await E.compose({ from: 'a@x.org', to: ['b@x.org'], subject: 'caf\\u00e9', text: 't', html: '<p>h</p>', attachments: [{ filename: 'f.bin', content: new Uint8Array([1, 2, 3]) }] }); const e = await E.parse(raw, { strict: true }); if (e.subject === 'caf\\u00e9' && e.attachments.length === 1 && e.html === '<p>h</p>\\r\\n') ok();\n" },
    { "compose getters run JS and refuse injection", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nlet n = 0; const o = { from: 'a@x.org', get to() { for (let i = 0; i < 50; i++) n++; return 'b@x.org'; }, get subject() { n++; return 's'; } }; if ((await E.compose(o)).length > 50) ok(); try { await E.compose({ from: 'a@x.org', subject: 'x\\r\\nBcc: y' }); leak('no throw'); } catch (e) { if (e.code === 'EMAIL_HEADER') ok(); else leak(e); } try { await E.compose({ from: 'a@x.org', bcc: 'z@x.org' }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "composeEnvelope keeps bcc out", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst env = await E.composeEnvelope({ from: 'a@x.org', to: 'b@x.org', bcc: ['h@x.org'], text: 't' }); if (env.to.length === 2 && !dec.decode(env.data).includes('h@x.org')) ok();\n" },
    { "replyHeaders threads", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst msg = cr('From: Ann <ann@x.org>\\nTo: b@x.org, \\\"C, D\\\" <c@x.org>\\nSubject: =?UTF-8?B?Y2Fmw6k=?=\\nDate: Tue, 1 Jul 2003 10:52:37 +0200\\nMessage-ID: <m1@x.org>\\nContent-Type: multipart/mixed; boundary=bb\\n\\n--bb\\nContent-Type: text/plain; charset=utf-8\\nContent-Transfer-Encoding: quoted-printable\\n\\ncaf=C3=A9\\n--bb\\nContent-Type: application/pdf; name=a.pdf\\nContent-Disposition: attachment; filename=\\\"../a.pdf\\\"\\nContent-Transfer-Encoding: base64\\n\\nSGVsbG8=\\n--bb--\\n');\nconst r = E.replyHeaders(await E.parse(msg), { replyAll: true, selfAddresses: ['b@x.org'] }); if (r.subject.startsWith('Re:') && r.inReplyTo === '<m1@x.org>' && r.cc.length === 1) ok();\n" },
    { "parseAuthResults", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst h = E.parseAuthResults('mx.x.org 1; spf=pass smtp.mailfrom=a.org (c); dkim=fail reason=\\\"bad\\\" header.d=a.org; none'); if (h.results.length === 2 && h.version === 1) ok(); try { E.parseAuthResults('h; spf'); leak('no throw'); } catch (e) { if (e.code === 'EMAIL_SYNTAX') ok(); else leak(e); }\n" },
    { "addresses format and parse", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst l = E.parseAddressList('A <a@x.org>, \\\"B, C\\\" <b@x.org>, g: c@x.org;'); if (l.length === 3) ok(); if (E.formatAddressList(l).includes('\\\"B, C\\\"')) ok(); if (E.formatAddress({ name: 'J\\u00fcrgen', address: 'j@x.org' }).startsWith('=?')) ok(); try { E.parseAddressList('bad'); leak('no throw'); } catch (e) { if (e.code === 'EMAIL_SYNTAX') ok(); else leak(e); }\n" },
    { "encoded words and quoted-printable", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nif (E.decodeWord(E.encodeWord('caf\\u00e9 ' + 'x'.repeat(100))).length === 105) ok(); const q = await E.quotedPrintableEncode('caf\\u00e9 =\\n' + 'y'.repeat(200)); if (dec.decode(await E.quotedPrintableDecode(q)).startsWith('caf\\u00e9')) ok(); const out = new Uint8Array(512); const n = await E.quotedPrintableEncodeInto('caf\\u00e9', out); if (n === 9) ok(); try { await E.quotedPrintableEncodeInto('x'.repeat(100), new Uint8Array(4)); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n" },
    { "hostile proxies", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst SENT = new Error('s'); const p = new Proxy({}, { ownKeys() { throw SENT; }, get() { throw SENT; } }); try { await E.parse('a: b\\r\\n\\nc', p); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { await E.compose({ from: 'a@x.org', headers: p }); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); } try { E.replyHeaders(p); leak('no throw'); } catch (e) { if (e === SENT) ok(); else leak(e); }\n" },
    { "parseStream yields leaf parts", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst bytes = enc.encode('Subject: s\\r\\nContent-Type: multipart/mixed; boundary=z\\r\\n\\n--z\\r\\n\\nuno\\r\\n--z\\r\\n\\ndos\\r\\n--z--\\r\\n'); const s = new ReadableStream({ start(c) { c.enqueue(bytes.subarray(0, 20)); c.enqueue(bytes.subarray(20)); c.close(); } }); let k = 0, good = 0; for await (const p of E.parseStream(s)) { if ((await p.text()).startsWith(k === 0 ? 'uno' : 'dos')) good++; k++; } if (k === 2 && good === 2) ok();\n" },
    { "parseStream rejects", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst big = new ReadableStream({ start(c) { c.enqueue(new Uint8Array(5000)); c.close(); } }); try { for await (const p of E.parseStream(big, { dyna: { maxMessageBytes: 1024 } })) { } leak('no throw'); } catch (e) { if (e.code === 'EMAIL_LIMIT') ok(); else leak(e); } try { for await (const p of E.parseStream(5)) { } leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n" },
    { "large message past a stop check", "const E = await import('dyna:email'); const enc = new TextEncoder(); const dec = new TextDecoder(); const cr = (t) => t.replace(/\\n/g, '\\r\\n');\nconst big = 'Content-Type: multipart/mixed; boundary=q\\r\\n\\n' + ('--q\\r\\nX: y\\r\\n\\n' + 'z'.repeat(200) + '\\r\\n').repeat(300) + '--q--\\r\\n'; if ((await E.parse(big, { dyna: { maxParts: 400 } })).root.children.length === 300) ok();\n" },
};

static int oom_fails, oom_runs;

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oomrt_fail_at = n ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (rc && getenv("OOM_VERBOSE")) {
        JSValue e = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        fprintf(stderr, "oom N=%ld rc=%d pending: %s\n", n, rc, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_Throw(ctx, e);
    }
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long points = getenv("OOM_POINTS") ? atol(getenv("OOM_POINTS")) : 200, total = 0, step, n, stale = 0, crash = 0, ran = 0, failed = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    long firstbad = 0;
    int rc;
    double c0;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d\n", name, getenv("OOM_N"), rc);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_timeline(ISWEEP_PROG, name, "oom fail", isweep_now_ms() - c0);
        return;
    }
    step = points > 0 && total > points ? total / points : 1;
    for (n = 1; n <= total; n += step) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc == 2 || rc >= 3) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
            if (getenv("OOM_STOP"))
                break;
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations (step %ld), %ld failed cleanly\n", name, ran, total, step, failed);
    }
    if (stale || crash)
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    else
        isweep_case_done(1, "%ld runs over %ld allocations (step %ld), %ld failed cleanly", ran, total, step, failed);
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        alarm(1800);
        isweep_case(cases[i][0], cases[i][1], max_n);
    }
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            alarm(1800);
            oom_case(cases[i][0], cases[i][1]);
        }
    isweep_leave_workdir();
    rc = isweep_report("email_isweep");
    printf("email_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
