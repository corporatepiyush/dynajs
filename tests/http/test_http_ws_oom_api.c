// covers: c:src/modules/http/http-websocket.c -- the upgrade and open handlers only ever receive objects when memory runs out
#include "../lib/dyn-oomat.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static const char* const script =
    "const H = await import('dyna:http');\n"
    "const nap = (ms) => new Promise((r) => setTimeout(r, ms));\n"
    "const bad = []; let opened = 0, failed = 0;\n"
    "const isObj = (v) => typeof v === 'object' && v !== null;\n"
    "for (const at of ['upgrade getter', 'upgrade result']) for (let n = 1; n <= 16; n++) {\n"
    "    let state = 'none', armed = false, done = false, gated = false;\n"
    "    const see = (what, v) => { if (!isObj(v)) bad.push(at + ' ' + n + ': ' + what + ' got ' + typeof v); };\n"
    "    const h = {\n"
    "        get upgrade() {\n"
    "            if (armed && at === 'upgrade getter') { armed = false; __failAt(n); }\n"
    "            return (info) => { gated = true; __failAt(at === 'upgrade result' ? n : 0); see('upgrade', info); return true; };\n"
    "        },\n"
    "        open: (ws) => { __failAt(0); state = 'open'; if (!gated) bad.push(at + ' ' + n + ': opened without the upgrade gate'); see('open', ws); },\n"
    "        message: () => {},\n"
    "        close: (ws) => { see('close', ws); },\n"
    "    };\n"
    "    const app = new H.App();\n"
    "    app.ws('/w', h);\n"
    "    app.start(0);\n"
    "    armed = true;\n"
    "    const c = new H.WsClient('ws://127.0.0.1:' + app.port + '/w', { open: () => {}, message: () => {},\n"
    "        close: () => { done = true; } });\n"
    "    for (let i = 0; i < 500 && state === 'none' && !done; i++) await nap(2);\n"
    "    __failAt(0);\n"
    "    await nap(10);\n"
    "    if (state === 'open') opened++; else failed++;\n"
    "    if (state === 'none' && !done) bad.push(at + ' ' + n + ': the client was left waiting');\n"
    "    c.close(); app.close();\n"
    "    await nap(5);\n"
    "}\n"
    "let sse = 0;\n"
    // a socket opened from C: no script allocation runs between arming and the server's handshake
    "for (let n = 1; n <= 40; n++) {\n"
    "    let got = false;\n"
    "    const app = new H.App();\n"
    "    app.sse('/e', { open: (s) => { __failAt(0); got = true; sse++; if (!isObj(s)) bad.push('sse ' + n + ': open got ' + typeof s); },\n"
    "        close: (s) => { if (!isObj(s)) bad.push('sse ' + n + ': close got ' + typeof s); } });\n"
    "    app.start(0);\n"
    "    const fd = __get(app.port);\n"
    "    const t = nap(50);\n"
    "    __failAt(n);\n"
    "    try { await t; } catch {}\n"
    "    __failAt(0);\n"
    "    await nap(5);\n"
    "    __shut(fd); app.close();\n"
    "    await nap(5);\n"
    "}\n"
    "globalThis.__report = (opened && failed && sse && !bad.length ? 'ok' : 'FAIL') + ' opened=' + opened + ' failed=' + failed\n"
    "    + ' sse=' + sse + ' ' + bad.slice(0, 6).join('; ');\n";

static int armed_interrupt, interrupts;

static int on_interrupt(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!armed_interrupt)
        return 0;
    armed_interrupt = 0;
    interrupts++;
    return 1;
}

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    armed_interrupt = 1;
    JS_SetInterruptHandler(JS_GetRuntime(ctx), on_interrupt, NULL);
    return JS_UNDEFINED;
}

static JSValue js_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char req[] = "GET /e HTTP/1.1\r\nHost: x\r\n\r\n";
    struct sockaddr_in a = { .sin_family = AF_INET };
    int32_t port = 0;
    int fd;
    (void)this_val;
    if (argc < 1 || JS_ToInt32(ctx, &port, argv[0]))
        return JS_EXCEPTION;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr*)&a, sizeof(a)) || send(fd, req, sizeof(req) - 1, 0) != (ssize_t)sizeof(req) - 1)
        return JS_ThrowInternalError(ctx, "raw client failed");
    return JS_NewInt32(ctx, fd);
}

static JSValue js_shut(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t fd = -1;
    (void)this_val;
    if (argc < 1 || JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    close(fd);
    return JS_UNDEFINED;
}

static const char* const interrupted =
    "const H = await import('dyna:http');\n"
    "const app = new H.App();\n"
    "app.ws('/w', { upgrade: () => { __arm(); for (;;) {} }, message: () => {} });\n"
    "app.start(0);\n"
    "new H.WsClient('ws://127.0.0.1:' + app.port + '/w', { open: () => {}, message: () => {}, close: () => {} });\n"
    "await new Promise((r) => setTimeout(r, 2000));\n"
    "app.close();\n"
    "globalThis.__report = 'FAIL the interrupt in upgrade() was swallowed';\n";

int main(void)
{
    static const oomat_fn_t extra[] = { { "__arm", js_arm } };
    static const oomat_fn_t raw[] = { { "__get", js_get }, { "__shut", js_shut } };
    int fails;
    alarm(900);
    fails = oomat_run("websocket handshake under allocation failure", script, raw, 2) != 0;
    // an interrupted turn leaves no report: the uncatchable error ends the loop
    armed_interrupt = 0;
    fails += oomat_run("one-shot interrupt inside upgrade() (passes with no report)", interrupted, extra, 1) != 2 || interrupts != 1;
    printf("ws_oom: %d failed, %d interrupt(s)\n", fails, interrupts);
    return fails;
}
