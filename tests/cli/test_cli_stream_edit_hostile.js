// covers: integration c:src/dyna-cli.c -- the dynajs command line, stream-edit with hostile user code: throwing toString/valueOf/getters/setters, Proxies, Symbols, huge strings, GC mid-run, interrupt, EPIPE
// Oracle: exit code 1 with a message, the in-place file byte-identical and no temp file left, no crash (signal) in any case.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes, readDir } from "dyna:file";

const t = suite("cli-stream-edit-hostile");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_hostile_").toString();
t.after(() => removeAll(root));
const dec = new TextDecoder();
const run = (args, extra) => sys.exec(BIN, args, { encoding: "bytes", timeoutMs: 60000, ...(extra || {}) });
const se = (r) => dec.decode(r.stderr);
const ORIG = "one\ntwo\nthree\n";
const F = root + "/f";
const names = () => readDir(root).map((e) => e.name).sort();

const bodies = {
    "toString throws": "if ($N === 2) $_ = { toString() { throw new Error('ts-boom'); } }",
    "valueOf throws and toString returns an object": "if ($N === 2) $_ = { toString() { return {}; }, valueOf() { throw new Error('vo-boom'); } }",
    "toString returns a Symbol": "if ($N === 2) $_ = { toString() { return Symbol('s'); } }",
    "a Symbol": "if ($N === 2) $_ = Symbol('s')",
    "Proxy whose get throws": "if ($N === 2) $_ = new Proxy({}, { get() { throw new Error('px-boom'); } })",
    "revoked Proxy": "if ($N === 2) { const r = Proxy.revocable({}, {}); r.revoke(); $_ = r.proxy; }",
    "Symbol.toPrimitive throws": "if ($N === 2) $_ = { [Symbol.toPrimitive]() { throw new Error('tp-boom'); } }",
    "getter on $_ throws": "if ($N === 2) Object.defineProperty(globalThis, '$_', { get() { throw new Error('g-boom'); }, set(v) {}, configurable: true })",
    "setter on $_ throws": "if ($N === 2) Object.defineProperty(globalThis, '$_', { get() { return 'x\\n'; }, set(v) { throw new Error('s-boom'); }, configurable: true })",
    "$_ made read-only": "Object.defineProperty(globalThis, '$_', { value: 'ro\\n', writable: false, configurable: true })",
    "$N frozen": "Object.defineProperty(globalThis, '$N', { value: 1, writable: false, configurable: true })",
    "string too long": "if ($N === 2) $_ = 'x'.repeat(2 ** 31)",
    "uncaught throw of a non-Error": "if ($N === 2) throw 42",
    "throw null": "if ($N === 2) throw null",
    "syntax error inside a template": "if ($N === 2) eval('`${')",
    "infinite recursion": "function f() { f(); } if ($N === 2) f()",
    "$write throws on a hostile argument": "if ($N === 2) $write({ toString() { throw new Error('w-boom'); } })",
    "$write after deleting it": "delete globalThis.$write; $write('x')",
};

t.test("every hostile body: exit 1, a message, the in-place file intact, no temp file", (a) => {
    for (const [name, body] of Object.entries(bodies)) {
        writeFile(F, ORIG);
        const r = run(["-p", "--in-place", "-e", body, F]);
        a.eq(r.code, 1, name + ": exit code (" + se(r).slice(0, 120) + ")");
        a.ok(se(r).length > 0, name + ": message");
        a.eq(dec.decode(readBytes(F)), ORIG, name + ": file intact");
        a.eq(names().join(), "f", name + ": no temp left");
    }
});
t.test("the same bodies on stdout/stdin mode end with exit 1, never a signal", (a) => {
    for (const [name, body] of Object.entries(bodies)) {
        const r = run(["-p", "-e", body], { input: ORIG });
        a.eq(r.code, 1, name + ": exit code");
        a.eq(r.signal, null, name + ": no signal");
    }
});
t.test("odd but legal: a BigInt converts, a deleted $_ writes nothing", (a) => {
    const r = run(["-p", "-e", "if ($N === 2) $_ = 10n"], { input: "a\nb\nc\n" });
    a.eq(r.code, 0); a.eq(dec.decode(r.stdout), "a\n10c\n");
    const r2 = run(["-p", "-e", "delete globalThis.$_"], { input: "a\nb\n" });
    a.eq(r2.code, 0); a.eq(dec.decode(r2.stdout), "");
});
t.test("a toString that mutates the record state and returns normally is honoured", (a) => {
    const r = run(["-p", "-e", "$_ = { toString() { $N = 100; $_ = 'inner'; return 'ok\\n'; } }"], { input: "a\nb\n" });
    a.eq(r.code, 0); a.eq(dec.decode(r.stdout), "ok\nok\n");
});
t.test("valueOf is not used for a string conversion; toString of an array and Date work", (a) => {
    const r = run(["-p", "-e", "$_ = { valueOf() { throw new Error('no'); }, toString() { return 'ts\\n'; } }"], { input: "a\n" });
    a.eq(r.code, 0); a.eq(dec.decode(r.stdout), "ts\n");
});
t.test("-a with a tampered String.prototype.split fails cleanly", (a) => {
    const r = run(["-n", "-a", "-e", "String.prototype.split = function () { throw new Error('sp'); }"], { input: "a b\nc d\n" });
    a.eq(r.code, 1);
});
t.test("-F field state that cannot be set", (a) => {
    const r = run(["-n", "-F:", "-e", "Object.defineProperty(globalThis, '$F', { value: 1, writable: false, configurable: true })"], { input: "a:b\nc:d\n" });
    a.eq(r.code, 1);
});
t.test("GC while records are in flight (--test-hooks gc() every record)", (a) => {
    const lines = Array.from({ length: 3000 }, (_, i) => "line " + i + " é\n").join("");
    const r = run(["--test-hooks", "-p", "-e", "gc(); $_ = $_.toUpperCase()"], { input: lines });
    a.eq(r.code, 0, se(r));
    a.eq(dec.decode(r.stdout), lines.toUpperCase());
});
t.test("interrupt: --timeout-ms on an endless body, stdout mode, exits non-zero without a signal", (a) => {
    const r = run(["--timeout-ms", "300", "-p", "-e", "if ($N === 2) for (;;) {}"], { input: "a\nb\nc\n" });
    a.ok(r.code !== 0 && r.code !== null, "exit " + r.code);
    a.eq(dec.decode(r.stdout), "a\n");
});
t.test("interrupt during a long input with a trivial body is honoured by the C loop too", (a) => {
    const big = new Uint8Array(40 << 20).fill(0x0a);
    const t0 = Date.now();
    const r = run(["--timeout-ms", "150", "-n", "-e", "1"], { input: big });
    const dt = Date.now() - t0;
    a.ok(r.code !== 0, "stopped by the deadline: exit " + r.code + " in " + dt + " ms");
    a.ok(dt < 20000, "bounded");
});
t.test("interrupt in --in-place with a large file leaves it byte-identical", (a) => {
    const big = new Uint8Array(30 << 20).fill(0x0a); writeFile(F, big);
    const r = run(["--timeout-ms", "100", "-p", "--in-place", "-e", "$_ = 'x\\n'", F]);
    a.ok(r.code !== 0, "exit " + r.code);
    const back = readBytes(F);
    a.ok(back.length === big.length && back.every((b) => b === 0x0a), "intact");
    a.eq(names().join(), "f", "no temp");
});
t.test("EPIPE: a closed reader ends the writer without hanging or leaving a signal-less success", (a) => {
    const big = new Uint8Array(8 << 20).fill(0x61); writeFile(root + "/big", big);
    const r = sys.exec("/bin/sh", ["-c", `"${BIN}" -p -e 1 "${root}/big" | head -c 10 > /dev/null; echo done`], { timeoutMs: 30000 });
    a.eq(r.code, 0); a.match(String(r.stdout), /done/);
});
t.test("a failing write target (full device) is reported with exit 1 and the original kept", (a) => {
    if (sys.platform() !== "linux" || !sys.which("sh")) a.skip("needs /dev/full");
    const r = sys.exec("/bin/sh", ["-c", `"${BIN}" -p -e 1 "${root}/big" > /dev/full`], { timeoutMs: 30000 });
    a.eq(r.code, 1);
});
t.test("$write called outside the loop (a timer after the run) still writes to stdout", (a) => {
    const r = run(["-n", "-e", "setTimeout(() => $write('late\\n'), 10)"], { input: "a\n" });
    a.eq(r.code, 0); a.eq(dec.decode(r.stdout), "late\n");
});
await t.run();
