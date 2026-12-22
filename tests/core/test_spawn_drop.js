// covers: integration c:src/modules/libc/libc-wst-adapt.c c:src/modules/sys/sys-spawn.c c:src/modules/sys/sys-module.c -- a dropped Spawn is released at once, and a reaped child's open stdin does not hold the loop
// No case calls gc(): a child that is still alive after the drop is held by a reference cycle. Child scripts run in their own process so
// "the process does not wait" is observed as the process ending.
import { suite } from "../lib/kit.js";
import { Spawn, exec, args } from "dyna:sys";
import { Path, makeTempDir, writeFile, readFile, exists, removeAll } from "dyna:file";

const t = suite("spawn_drop");
const BIN = args()[0].startsWith("/") ? args()[0] : String(Path.cwd()) + "/" + args()[0];
const DIR = makeTempDir("spawndrop_");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const alive = (pid) => exec("sh", ["-c", "kill -0 " + pid + " 2>/dev/null"]).code === 0;
const gone = async (pid) => { for (let i = 0; i < 100 && alive(pid); i++) await sleep(10); return !alive(pid); };
const drop = (use) => async () => {
    let pid;
    await (async () => { const p = new Spawn("sleep", ["20"], { stdin: "pipe" }); pid = p.pid; await use(p); })();
    await sleep(0);
    const ok = await gone(pid);
    if (!ok) exec("sh", ["-c", "kill -9 " + pid]);
    return ok;
};
const USES = {
    "no pipe touched": () => {},
    "stdout touched": (p) => { p.stdout; },
    "stdin touched": (p) => { p.stdin; },
    "all three pipes touched": (p) => { p.stdin; p.stdout; p.stderr; },
    "a reader and a writer taken and released": (p) => { p.stdout.getReader().releaseLock(); p.stdin.getWriter().releaseLock(); },
    "a write that completed": async (p) => { const w = p.stdin.getWriter(); await w.write("x"); w.releaseLock(); },
};
for (const [name, use] of Object.entries(USES))
    t.test("dropped Spawn kills its child: " + name, async (a) => { a.ok(await drop(use)(), "the child is gone without a gc"); });

t.test("a stream kept after the Spawn is dropped still reads", async (a) => {
    let out;
    await (async () => { out = new Spawn("sh", ["-c", "sleep 0.1; echo kept"]).stdout; })();
    let s = "";
    for await (const c of out) s += new TextDecoder().decode(c);
    a.eq(s, "kept\n");
});

t.test("a pending read and a pending write finish with every other reference dropped", async (a) => {
    const got = await new Spawn("sh", ["-c", "sleep 0.1; echo late"]).stdout.getReader().read();
    a.eq(new TextDecoder().decode(got.value), "late\n");
    await new Spawn("sh", ["-c", "sleep 0.1; head -c 1048576 >/dev/null"], { stdin: "pipe", stdout: "ignore" }).stdin.getWriter().write(new Uint8Array(1 << 20));
    a.ok(true, "the write settled");
});

async function child(body) {
    const f = String(new Path(DIR, "c.mjs"));
    writeFile(f, `import { Spawn } from "dyna:sys";\n${body}\nconsole.log("end");\n`);
    const r = exec(BIN, [f], { timeoutMs: 8000 });
    return { code: r.code, timedOut: r.timedOut, out: String(r.stdout), err: String(r.stderr) };
}
const HELD = {
    "written, waited, never closed": `const p = new Spawn("sh", ["-c", "read x"], { stdin: "pipe" }); const w = p.stdin.getWriter(); await w.write("a\\n"); await p.wait();`,
    "never written, never closed": `const p = new Spawn("true", [], { stdin: "pipe" }); await p.wait();`,
    "written after the child was reaped, never closed": `const p = new Spawn("sh", ["-c", "exec 3<&0; (cat <&3 >/dev/null) & exit 0"], { stdin: "pipe", stdout: "ignore", stderr: "ignore" }); await p.wait(); await p.stdin.getWriter().write("late\\n");`,
    "a write that failed with EPIPE": `const p = new Spawn("head", ["-c", "1"], { stdin: "pipe", stdout: "ignore" }); await p.stdin.getWriter().write("x".repeat(1 << 20)).catch(() => {}); await p.wait();`,
    "never waited": `const p = new Spawn("true", [], { stdin: "pipe" }); p.stdin;`,
    "pipes read to the end": `const p = new Spawn("echo", ["x"], { stdin: "pipe" }); p.stdin; for await (const c of p.stdout) void c; await p.wait();`,
};
for (const [name, body] of Object.entries(HELD))
    t.test("a held Spawn with an open stdin pipe lets the process end: " + name, async (a) => {
        const r = await child(body);
        a.eq(JSON.stringify([r.code, r.timedOut, r.out]), JSON.stringify([0, false, "end\n"]), r.err);
    });

t.test("a write after the child is reaped still reaches a grandchild that holds stdin", async (a) => {
    const out = String(new Path(DIR, "grand.txt"));
    const r = await child(`const p = new Spawn("sh", ["-c", "exec 3<&0; (cat <&3 >'${out}'; : >'${out}.done') & exit 0"], { stdin: "pipe", stdout: "ignore", stderr: "ignore" });
await p.wait();
const w = p.stdin.getWriter();
await w.write("first\\n");
await new Promise((r) => setTimeout(r, 20));
await w.write("second\\n");
await w.close();`);
    a.eq(JSON.stringify([r.code, r.timedOut, r.out]), JSON.stringify([0, false, "end\n"]), r.err);
    for (let i = 0; i < 200 && !exists(out + ".done"); i++) await sleep(10);
    a.eq(readFile(out), "first\nsecond\n");
});

t.test("a write to a reaped child's stdin does not leave the loop spinning", async (a) => {
    const f = String(new Path(DIR, "spin.mjs"));
    writeFile(f, `import { Spawn } from "dyna:sys";
import { TCPServer } from "dyna:net";
const srv = new TCPServer({ port: 0 });
srv.start({ data() {} });
const p = new Spawn("sh", ["-c", "exec 3<&0; sleep 2 <&3 >/dev/null 2>&1 & exit 0"], { stdin: "pipe", stdout: "ignore", stderr: "ignore" });
await p.wait();
await p.stdin.getWriter().write("late\\n");
await new Spawn("sleep", ["1"]).wait();
srv.close();
`);
    const r = exec("sh", ["-c", '"$0" "$1" && times', BIN, f], { timeoutMs: 8000 });
    const cpu = String(r.stdout).trim().split("\n").pop().split(/\s+/).reduce((n, v) => n + parseFloat(v.split("m")[0]) * 60 + parseFloat(v.split("m")[1]), 0);
    a.eq(r.code, 0, String(r.stderr));
    a.ok(cpu < 0.7, "child CPU seconds: " + cpu);
});

await t.run();
removeAll(DIR);
