// covers: integration c:src/modules/libc/libc-fetch.c c:src/modules/libc/libc-event-loop.c -- AbortSignal.timeout keep-alive
// The timer holds the process only while the signal has a listener or a dependent signal; with neither nothing can observe it.
// (Node never holds for it.) Mutants (red): the timer is always pending work; a listener or dependent does not restore it;
// a fired weak timer is not counted down.
import { suite } from "../lib/kit.js";
import { args, exec } from "dyna:sys";

const t = suite("abortsignal_timeout_unref");
const BIN = args()[0].startsWith("/") ? args()[0] : String(exec("pwd", []).stdout).trim() + "/" + args()[0];

const run = (code) => {
    const r = exec(BIN, ["-e", code], { timeoutMs: 20000 });
    return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr) };
};

t.test("no listener and no dependent: the process ends long before the delay (else the child is killed)", (a) => {
    for (const code of [
        "AbortSignal.timeout(600000)",
        "const s = AbortSignal.timeout(600000), f = () => {}; s.addEventListener('abort', f); s.removeEventListener('abort', f)",
        "const s = AbortSignal.timeout(600000); s.onabort = () => print('fired'); s.onabort = null",
        "AbortSignal.timeout(600000).addEventListener('other', () => print('fired'))",
        "for (let i = 0; i < 1000; i++) AbortSignal.timeout(600000 + i)",
        "setTimeout(() => {}, 20); AbortSignal.timeout(600000)",
        "AbortSignal.timeout(10); setTimeout(() => AbortSignal.timeout(600000), 40)",
    ]) {
        const r = run(code);
        a.eq(r.code, 0, code + " " + r.err);
        a.eq(r.out, "", code);
        if (r.code !== 0) break;
    }
});

t.test("a listener, onabort or dependent keeps the process until the signal aborts", (a) => {
    for (const code of [
        "AbortSignal.timeout(30).addEventListener('abort', () => print('fired'))",
        "AbortSignal.timeout(30).onabort = () => print('fired')",
        "AbortSignal.any([AbortSignal.timeout(30)]).addEventListener('abort', () => print('fired'))",
        "AbortSignal.any([AbortSignal.any([AbortSignal.timeout(30)])]).onabort = () => print('fired')",
        "const s = AbortSignal.timeout(30), d = AbortSignal.any([s]); d.onabort = () => print('fired')",
        "(async () => { await new Promise((res) => AbortSignal.timeout(30).onabort = res); print('fired'); })()",
    ]) {
        const r = run(code);
        a.eq(r.code, 0, code + " " + r.err);
        a.eq(r.out, "fired", code);
    }
});

t.test("a settled fetch leaves its timeout signal armed for the other observers", (a) => {
    const get = (sig) => "try { await fetch('http://127.0.0.1:1/', { signal: " + sig + " }); } catch (e) {}";
    let r = run("(async () => { const s = AbortSignal.timeout(300); s.onabort = () => print('fired'); " + get("s") + " })()");
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "fired");
    r = run("(async () => { const s = AbortSignal.timeout(100); " + get("s") + " setTimeout(() => print(s.aborted, s.reason.name), 300); })()");
    a.eq(r.out, "true TimeoutError");
    r = run("(async () => { " + get("AbortSignal.timeout(600000)") + " print('settled'); })()");
    a.eq(r.code, 0, "a settled fetch must not hold the process " + r.err);
    a.eq(r.out, "settled");
});

t.test("a weak timer that fires or is replaced leaves the others counted", (a) => {
    const r = run("const s = AbortSignal.timeout(5); setTimeout(() => { print(s.aborted); setTimeout(() => print('late'), 30); }, 30)");
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "true\nlate");
});

t.test("a stubbed global setTimeout does not capture the signal timer", (a) => {
    const r = run("globalThis.setTimeout = (f) => { print('stub'); return 1; }; const s = AbortSignal.timeout(10); print(s.aborted)");
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "false");
});

await t.run();
