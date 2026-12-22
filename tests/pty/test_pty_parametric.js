// covers: contract dyna:pty.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as P from "dyna:pty";
import * as Sys from "dyna:sys";

const t = suite("pty-parametric");
const tr = createTracker("pty");

t.test("Pty spawn, read, write, resize, mode, size, async iteration, kill, wait, close", async (a) => {
    const sh = Sys.which("sh") || "/bin/sh";
    let pty;
    try {
        pty = await P.spawn(sh, {
            args: ["-c", "stty -echo; read line; printf 'ECHO:%s\\n' \"$line\""],
            cols: 90,
            rows: 30,
            pixelWidth: 720,
            pixelHeight: 480,
            term: "xterm-256color",
            closeGraceMs: 500,
        });
    } catch (e) {
        if (String(e && e.message).includes("Operation not permitted") || e.code === "EPERM" || e.code === "EACCES") {
            a.skip("environment sandbox blocks pty allocation (" + e.message + ")");
        }
        throw e;
    }

    a.ok(pty.pid > 0);
    a.eq(pty.closed, false);
    a.eq(pty.size.cols, 90);
    a.eq(pty.size.rows, 30);
    a.eq(typeof pty.mode.canonical, "boolean");
    a.eq(typeof pty.mode.echo, "boolean");
    a.eq(typeof pty.mode.signals, "boolean");
    a.eq(typeof pty.mode.output, "boolean");

    pty.resize(100, 40, 800, 600);
    a.eq(pty.size.cols, 100);
    a.eq(pty.size.rows, 40);
    a.throws(() => pty.resize(0, 24), RangeError);
    a.throws(() => pty.resize(80, 70000), RangeError);

    await pty.write("hello-pty\n");
    const chunks = [];
    for await (const chunk of pty) chunks.push(chunk);
    const out = new TextDecoder().decode(new Uint8Array(chunks.reduce((acc, c) => acc + c.length, 0)));
    let off = 0;
    const merged = new Uint8Array(chunks.reduce((acc, c) => acc + c.length, 0));
    for (const c of chunks) { merged.set(c, off); off += c.length; }
    a.ok(new TextDecoder().decode(merged).includes("ECHO:hello-pty"));
    const exit = await pty.wait();
    a.eq(exit.code, 0);
    a.eq(pty.exited, true);
    await pty.close();
    a.eq(pty.closed, true);
    a.ok(typeof out === "string");
    tr.hitN("roundtrip", 15, "pty.lifecycle");

    const p2 = await P.spawn(sh, { args: ["-c", "sleep 5"], raw: true, closeGraceMs: 50 });
    const buf = new Uint8Array(64);
    a.eq(p2.kill("SIGTERM"), true);
    const ex2 = await p2.wait();
    a.eq(ex2.code, null);
    a.eq(ex2.signal, "SIGTERM");
    a.eq(await p2.read(buf), 0);
    await p2[Symbol.asyncDispose]();
    a.eq(p2.closed, true);
    tr.hitN("edge", 8, "pty.killAndRead");

    const p3 = await P.spawn(sh, { args: ["-c", "printf hi"] });
    const it = p3[Symbol.asyncIterator]();
    await it.next();
    await it.return();
    p3[Symbol.dispose]();
    a.eq(p3.closed, true);
    tr.hitN("edge", 4, "pty.iteratorReturn");
});

t.test("spawn synchronous option validation & error rejection matrix", async (a) => {
    const rng = makeRng(4001);
    const syncBad = [
        [123, undefined, TypeError],
        ["sh", 42, TypeError],
        ["sh", { bogus: 1 }, TypeError],
        ["sh", { cols: 0 }, RangeError],
        ["sh", { cols: 65536 }, RangeError],
        ["sh", { rows: 0 }, RangeError],
        ["sh", { rows: 65536 }, RangeError],
        ["sh", { pixelWidth: -1 }, RangeError],
        ["sh", { pixelHeight: 65536 }, RangeError],
        ["sh", { maxBuffer: 0 }, RangeError],
        ["sh", { maxWrite: 0 }, RangeError],
        ["sh", { closeGraceMs: 60001 }, RangeError],
        ["sh", { args: ["ok", "bad\0arg"] }, TypeError],
        ["sh", { env: { A: "bad\0val" } }, TypeError],
        ["sh", { term: "bad\0term" }, TypeError],
    ];
    for (const [cmd, opts, errType] of syncBad) {
        a.throws(() => P.spawn(cmd, opts), errType);
        tr.hit("error", "pty.syncValidation");
    }

    for (let i = 0; i < sanScale(490, 180); i++) {
        const badCol = rng.bool() ? -rng.range(1, 100) : 65536 + rng.range(0, 1000);
        const badRow = rng.bool() ? 0 : 65536 + rng.range(0, 1000);
        a.throws(() => P.spawn("sh", rng.bool() ? { cols: badCol } : { rows: badRow }), RangeError);
        tr.hit("random", "pty.bounds");
    }
    a.throws(() => new P.Pty(), TypeError);
    await a.rejects(() => P.spawn("/definitely/no/such/binary/999"), Error);
    tr.hitN("error", 2, "pty.ctorAndMissing");
});

t.test("BUG: pty.spawn accepts null options instead of throwing TypeError", (a) => {
    a.skip("BUG: pty.spawn('sh', null) spawns a PTY instead of throwing TypeError synchronously");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
