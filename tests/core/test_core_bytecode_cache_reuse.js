// covers: c:src/serialize/bc_write.inc.c c:src/dyna-cli.c -- the .qbc cache loads what the compiler wrote instead of recompiling
// A bytecode reader that refuses valid output is silent: the CLI recompiles and rewrites the cache. Each source runs twice with
// DYNAJS_BYTECODE_CACHE=1 from a temp dir; the second run must print the same text and leave the .qbc file untouched.
import { args, Exec } from "dyna:sys";
import { writeFile, readFile, makeTempDir, removeAll, exists, stat } from "dyna:file";
import { suite } from "../lib/kit.js";

const BIN = args()[0];
const t = suite("bytecode_cache_reuse");
const dir = makeTempDir("qbc-reuse-");
t.after(() => removeAll(dir));

const OLD = "200001010000";
const env = { PATH: "/usr/bin:/bin", DYNAJS_BYTECODE_CACHE: "1", HOME: String(dir) };

function run(f) {
    const r = Exec(BIN, [f], { env, timeoutMs: 20000 });
    return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr).trim() };
}

const mtime = (p) => stat(p).mtimeMs;
const CACHE = String(dir) + "/.cache/dynajs/qbc";
const entries = () => (exists(CACHE) ? String(Exec("ls", ["-A", CACHE]).stdout).split("\n").filter((x) => x) : []);
const added = (before) => entries().filter((x) => !before.includes(x)).map((x) => CACHE + "/" + x);

const SOURCES = [
    ["generator ending in a loop", "js", "function* g() { for (let i = 0;; i++) { if (i > 2) return i; yield i; } } print([...g()].join())", "0,1,2"],
    ["generator ending in throw", "js", "function* g() { yield 1; throw new Error('end'); } let s = ''; try { for (const v of g()) s += v; } catch (e) { s += e.message; } print(s)", "1end"],
    ["generator ending in a switch", "js", "function* g(t) { switch (t) { case 1: yield 'a'; break; default: yield 'd'; } } print([...g(1), ...g(2)].join())", "a,d"],
    ["async function ending in a loop", "js", "async function f() { let n = 0; while (true) { await 0; if (++n === 3) return n; } } f().then(print)", "3"],
    ["async generator ending in a loop", "js", "async function* g() { for (;;) yield 7; } (async () => { for await (const v of g()) { print(v); break; } })()", "7"],
    ["sync using", "js", "const log = []; function f() { using a = { [Symbol.dispose]() { log.push('d') } }; for (using b of [null]) {} return 1; } f(); print(log.join())", "d"],
    ["await using", "js", "const log = []; const r = (n) => ({ async [Symbol.asyncDispose]() { log.push(n) } }); async function f() { await using a = r(1), b = r(2); for (await using c of [r(3)]) {} } f().then(() => print(log.join()))", "3,2,1"],
    ["await using at module top level", "mjs", "const log = []; { await using a = { async [Symbol.asyncDispose]() { log.push('m') } }; log.push('body') } print(log.join())", "body,m"],
    ["await using that rejects", "js", "async function f() { await using a = { async [Symbol.asyncDispose]() { throw new Error('x') } }; await using b = null; throw new Error('y') } f().catch((e) => print(e.name, e.error.message, e.suppressed.message))", "SuppressedError x y"],
    ["catch parameter patterns", "js", "function* g() { try { throw [] } catch ([a = yield 1]) {} finally { print('fin') } } const r = g(); r.next(); r.return(2); try { try { throw [] } catch ([b = c, c]) {} finally { print('fin2') } } catch (e) { print(e.name) }", "fin\nfin2\nReferenceError"],
    ["return through iterators in an async generator", "js", "async function* g() { for await (const x of [1]) { for (const y of [2]) { const [a, b = yield 1] = []; } } } const r = g(); r.next().then(() => r.return(5)).then((v) => print(v.value, v.done))", "5 true"],
    ["rest pattern parameters", "js", "function f(a, ...[b]) { return a + b; } print(f.length, f(1, 2))", "1 3"],
];

let seq = 0;
for (const [name, ext, src, want] of SOURCES) {
    t.test(name, (a) => {
        const f = String(dir.join(`s${seq++}.${ext}`));
        writeFile(f, src);
        const before = entries();
        const first = run(f);
        a.eq(first.code, 0, `first run (${first.err.slice(0, 160)})`);
        a.eq(first.out, want, "first run output");
        const [qbc, ...more] = added(before);
        a.ok(qbc && more.length === 0, "one cache entry written");
        a.eq(Exec("touch", ["-t", OLD, qbc]).code, 0, "backdate the cache");
        const stamp = mtime(qbc);
        const second = run(f);
        a.eq(second.code, 0, `cached run (${second.err.slice(0, 160)})`);
        a.eq(second.out, want, "cached run output");
        a.eq(mtime(qbc), stamp, "the cached bytecode was loaded, not rewritten");
    });
}

t.test("control: a cache that is refused is rewritten", (a) => {
    const f = String(dir.join("stale.js"));
    writeFile(f, "print(1)");
    const before = entries();
    a.eq(run(f).out, "1", "first run");
    const [qbc] = added(before);
    a.eq(Exec("touch", ["-t", OLD, qbc]).code, 0, "backdate");
    const stamp = mtime(qbc);
    writeFile(f, "print(2)");
    a.eq(run(f).out, "2", "changed source");
    a.ok(mtime(qbc) !== stamp, "the stale cache was replaced");
    a.ok(readFile(qbc, { bytes: true }).length > 0, "cache has bytes");
});


await t.run();
