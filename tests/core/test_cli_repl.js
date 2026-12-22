// covers: c:src/dyna-repl.c
// The REPL (-i) after the std/os modules were deleted: repl.js runs on a private host object that dyna-repl.c defines and repl.js
// deletes before any user line, so user code sees neither std, os nor the host. Pipe mode (stdin not a tty) and pty mode (script(1):
// raw tty, window size, read handler, colored echo) must both evaluate, print values and errors, await, and keep history (0600 file).
import { args, exec, Spawn, which, platform } from "dyna:sys";
import { makeTempDir, readFile, removeAll, stat, writeFile } from "dyna:file";
import { suite } from "../lib/kit.js";

import { pipeWriter } from "../lib/pipes.js";
const BIN = args()[0];
const T = makeTempDir("repl").toString();
const t = suite("cli_repl");
t.after(() => { try { removeAll(T); } catch {} });
const ANSI = /\x1b\[[0-9;?]*[A-Za-z]/g;
const LINES = ["1+2", "const o={a:[1,2]}; o", "throw new Error(\"boom\")", "await Promise.resolve(42)",
    "typeof std + \",\" + typeof os", "typeof __dyna_repl_host + \",\" + typeof globalThis.__dyna_repl_host", "\"\\u00e9\\0x\".length * 11"];
const env = (hist) => ({ DYNAJS_HISTORY: hist, HOME: T, PATH: "/usr/bin:/bin", TERM: "xterm" });

function expectTranscript(a, out, mode) {
    a.ok(out.includes("DynaJS REPL"), mode + ": banner (got " + JSON.stringify(out.slice(0, 200)) + ")");
    for (const [want, what] of [["\n3\n", "1+2 prints 3"], ["{ a: [ 1, 2 ] }", "an object prints inspected"], ["Error: boom", "a thrown error prints"],
        ["\n42\n", "a top-level await prints its value"], ["\"undefined,undefined\"", "std and os are gone"], ["\n33\n", "a NUL in a string literal is kept"]])
        a.ok(out.includes(want), mode + ": " + what);
    a.eq(out.split("\"undefined,undefined\"").length - 1, 2, mode + ": the host object is not visible to user code");
}

t.test("pipe mode evaluates every line and exits 0 at EOF", async (a) => {
    const hist = T + "/hist-pipe";
    const r = exec(BIN, ["-i"], { input: LINES.join("\n") + "\n", env: env(hist), timeoutMs: 20000 });
    a.eq(r.code, 0, "exit code; stderr " + String(r.stderr).slice(-300));
    expectTranscript(a, String(r.stdout).replace(ANSI, "").replace(/\r/g, ""), "pipe");
});

t.test("a script run before -i cannot plant the REPL host: a non-configurable __dyna_repl_host stops the REPL", async (a) => {
    const f = T + "/plant.js";
    await writeFile(f, 'Object.defineProperty(globalThis, "__dyna_repl_host", { value: new Proxy({}, { get: () => () => { print("HIJACK"); return 0; } }), configurable: false });\n');
    const r = exec(BIN, ["-i", f], { input: "1+2\n", env: env(T + "/hist-plant"), timeoutMs: 20000 });
    a.ok(r.code !== 0, "exit code is not 0 (got " + r.code + ")");
    a.ok(!String(r.stdout).includes("HIJACK"), "the planted object was never used as the host");
    a.ok(/TypeError/.test(String(r.stderr)) && !/could not delete/.test(String(r.stderr)), "the host define throws a TypeError before repl.js runs: " + String(r.stderr).slice(0, 200));
});

// The pty is driven by the prompt: each line is written only after the REPL printed its "dynajs > " prompt, which it does
// after switching the tty to raw mode; bytes typed before that are cooked and echoed by the line discipline, not read by the REPL.
const SCRIPT = which("script");
async function pty(lines, hist) {
    const argv = platform() === "darwin" ? ["-q", "/dev/null", BIN, "-i"] : ["-qfec", "'" + BIN + "' -i", "/dev/null"];
    const p = new Spawn(SCRIPT, argv, { stdin: "pipe", env: env(hist), timeoutMs: 60000 });
    const dec = new TextDecoder();
    let raw = "";
    const pump = (async () => { for await (const c of p.stdout) raw += dec.decode(c, { stream: true }); })();
    const prompts = () => raw.replace(ANSI, "").split("dynajs > ").length - 1;
    const until = async (n) => { const t0 = Date.now(); while (prompts() < n && Date.now() - t0 < 30000 && !p.exited) await new Promise((r) => setTimeout(r, 10)); return prompts() >= n; };
    let ready = true;
    for (let i = 0; i < lines.length + 1 && ready; i++) {
        ready = await until(i + 1);
        if (ready) await pipeWriter(p).write((i < lines.length ? lines[i] : "\\q") + "\r");
    }
    const r = await p.wait();
    await pump;
    p.close();
    return { code: r.code, timedOut: r.timedOut, ready, stdout: raw };
}

if (SCRIPT) t.test("pty mode: raw tty line editing, colored output and a 0600 history file", async (a) => {
    const hist = T + "/hist-pty";
    const r = await pty(LINES, hist);
    a.must(r.ready, "every prompt arrived: " + JSON.stringify(r.stdout.slice(-300)));
    a.eq(r.code, 0, "exit code; stderr " + String(r.stderr).slice(-300));
    const raw = String(r.stdout);
    a.ok(/\x1b\[\d+(?:;\d+)?m/.test(raw), "pty: output is colored (the tty path ran)");
    expectTranscript(a, raw.replace(ANSI, "").replace(/\r/g, ""), "pty");
    let st = null;
    try { st = await stat(hist); } catch (e) { a.ok(false, "history file written: " + e); }
    if (st) {
        a.eq(st.mode & 0o777, 0o600, "history file mode");
        const h = await readFile(hist);
        a.ok(h.includes("1+2\n") && h.includes("await Promise.resolve(42)\n"), "history holds the entered lines (got " + JSON.stringify(h.slice(0, 200)) + ")");
    }
});

if (SCRIPT) t.test("pty mode: history from the file is loaded and an unwritable history path is not fatal", async (a) => {
    const hist = T + "/hist-load";
    await writeFile(hist, "40+2\n");
    const r = await pty(["\x1b[A"], hist);
    a.eq(r.code, 0, "exit code");
    a.ok(String(r.stdout).replace(ANSI, "").replace(/\r/g, "").includes("\n42\n"), "up-arrow recalls the loaded line and evaluates it");
    const r2 = await pty(["6*7"], T + "/no/such/dir/hist");
    a.eq(r2.code, 0, "exit code with an unwritable history path; stderr " + String(r2.stderr).slice(-200));
    a.ok(String(r2.stdout).replace(ANSI, "").replace(/\r/g, "").includes("\n42\n"), "the REPL still evaluates with an unwritable history path");
});

if (!SCRIPT) print("cli_repl: no script(1) on PATH: the pty cases are skipped");
await t.run();
