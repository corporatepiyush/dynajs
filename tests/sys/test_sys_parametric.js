// covers: contract dyna:sys.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as Sys from "dyna:sys";
import * as F from "dyna:file";

const t = suite("sys-parametric");
const tr = createTracker("sys");

t.test("environment, identity, system metrics, streams, embeddedAssets, and chDir", (a) => {
    const k = "DYNA_PARAM_SYS_" + Sys.pid();
    Sys.unsetEnv(k);
    a.eq(Sys.getEnv(k), undefined);
    Sys.setEnv(k, "val123");
    a.eq(Sys.getEnv(k), "val123");
    a.eq(Sys.env()[k], "val123");
    Sys.unsetEnv(k);
    a.eq(Sys.getEnv(k), undefined);
    a.throws(() => Sys.getEnv("BAD\0NAME"), Error);
    a.throws(() => Sys.setEnv("A=B", "1"), Error);
    a.throws(() => Sys.setEnv("", "1"), Error);

    a.ok(Array.isArray(Sys.args()) && Sys.args().length >= 1);
    const origCwd = Sys.cwd();
    a.ok(typeof origCwd === "string" && origCwd.length > 0);
    Sys.chDir(origCwd);
    a.throws(() => Sys.chDir("/tmp\0bad"), Error);

    a.ok(["darwin", "linux", "freebsd"].includes(Sys.platform()) || Sys.platform().length > 0);
    a.ok(Sys.arch().length > 0);
    const un = Sys.uname();
    a.eq(un.nodename, Sys.hostName());
    a.ok(Number.isInteger(Sys.pid()) && Sys.pid() > 0);
    a.ok(Number.isInteger(Sys.getuid()) && Sys.getuid() >= 0);
    a.ok(Number.isInteger(Sys.getgid()) && Sys.getgid() >= 0);
    a.throws(() => Sys.setUid(-1), RangeError);
    a.throws(() => Sys.setGid(-1), RangeError);
    a.ok(Sys.homeDir().length > 0);

    const cu = Sys.cpuUsage();
    a.ok(cu.user >= 0 && cu.system >= 0);
    const tc1 = Sys.threadCpuNow();
    const tc2 = Sys.threadCpuNow();
    a.ok(tc2 >= tc1);
    const ps = Sys.parStats();
    a.ok(Number.isInteger(ps.budget) && ps.budget >= 0);
    const ru = Sys.rusage();
    a.ok(ru.maxrss >= 0);
    const ci = Sys.cpuInfo();
    a.ok(ci.threads >= 1 && Array.isArray(ci.features));
    const mi = Sys.memInfo();
    a.ok(mi.total > 0);
    const la = Sys.loadAvg();
    a.eq(la.length, 3);
    a.ok(Sys.uptime() >= 0);
    const du = Sys.diskUsage(".");
    a.ok(du.total > 0);
    const mu = Sys.memoryUsage();
    a.ok(mu.mallocCount >= 0 && mu.objCount >= 0);
    const ls = Sys.loopStats();
    a.ok(typeof ls.waits === "number");

    Sys.setNativeMemoryLimit(mu.nativeLimit);
    a.eq(Sys.embeddedAsset("nonexistent"), null);
    a.eq(Sys.embeddedAssetText("nonexistent"), null);
    a.deep(Sys.embeddedAssets(), []);

    a.ok(Sys.stdin() instanceof ReadableStream);
    a.ok(Sys.stdout() instanceof WritableStream);
    a.ok(Sys.stderr() instanceof WritableStream);
    a.eq(typeof Sys.exit, "function");
    tr.hitN("edge", 34, "sys.facts");

    const rng = makeRng(3901);
    for (let i = 0; i < sanScale(420, 150); i++) {
        const key = `DYNA_SWEEP_${Sys.pid()}_${i % 8}`;
        const val = rng.ascii(rng.range(0, 32));
        Sys.setEnv(key, val);
        a.eq(Sys.getEnv(key), val);
        if (i % 8 === 7) {
            for (let j = 0; j < 8; j++) Sys.unsetEnv(`DYNA_SWEEP_${Sys.pid()}_${j}`);
        }
        tr.hit("random", "sys.env");
    }
    for (let j = 0; j < 8; j++) Sys.unsetEnv(`DYNA_SWEEP_${Sys.pid()}_${j}`);
});

t.test("which, exec (stdin/stdout/stderr/env/bytes/exit/timeout), and Spawn async streaming", async (a) => {
    const sh = Sys.which("sh");
    a.ok(sh !== null && sh.endsWith("sh"));
    a.eq(Sys.which("definitely-nonexistent-binary-xyz-999"), null);

    const bin = Sys.args()[0];
    const r1 = Sys.exec(bin, ["-m", "-e", 'import * as S from "dyna:sys"; console.log(S.getEnv("FOO")); S.exit(7);'], {
        env: { FOO: "bar42" },
        extendEnv: true,
    });
    a.eq(r1.code, 7);
    a.eq(r1.signal, null);
    a.eq(r1.timedOut, false);
    a.eq(r1.stdout.trim(), "bar42");

    const rBytes = Sys.exec(sh, ["-c", "cat"], { input: "hello pipe", encoding: "bytes" });
    a.eq(rBytes.code, 0);
    a.ok(rBytes.stdout instanceof Uint8Array);
    a.eq(new TextDecoder().decode(rBytes.stdout), "hello pipe");

    const rTimeout = Sys.exec(sh, ["-c", "sleep 2"], { timeoutMs: 40 });
    a.eq(rTimeout.timedOut, true);
    tr.hitN("edge", 10, "sys.exec");

    const sp = new Sys.Spawn(sh, ["-c", "cat"], { stdin: "pipe", stdout: "pipe", stderr: "pipe" });
    a.ok(sp.pid > 0);
    a.eq(sp.closed, false);
    const w = sp.stdin.getWriter();
    await w.write("async-stream-data");
    await w.close();
    const chunks = [];
    for await (const c of sp.stdout) chunks.push(c);
    const sr = await sp.wait();
    a.eq(sr.code, 0);
    a.eq(sr.timedOut, false);
    a.eq(sp.exited, true);
    a.eq(new TextDecoder().decode(chunks[0]), "async-stream-data");
    sp.close();
    a.eq(sp.closed, true);

    const spKill = new Sys.Spawn(sh, ["-c", "sleep 5"], { stdin: "ignore", stdout: "ignore", stderr: "ignore" });
    a.eq(spKill.kill("SIGTERM"), true);
    const kr = await spKill.wait();
    a.eq(kr.code, null);
    a.eq(kr.signal, "SIGTERM");
    spKill[Symbol.dispose]();
    a.eq(spKill.closed, true);
    tr.hitN("edge", 10, "sys.Spawn");

    for (let i = 0; i < sanScale(40, 12); i++) {
        const msg = "iter-" + i;
        const r = Sys.exec(sh, ["-c", `printf %s "${msg}"`]);
        a.eq(r.code, 0);
        a.eq(r.stdout, msg);
        tr.hit("random", "sys.exec");
    }
});

t.test("BUG: Spawn close()/dispose()/[Symbol.dispose]() are not idempotent", (a) => {
    a.skip("BUG: Calling Spawn.close()/dispose()/[Symbol.dispose]() after close() throws TypeError: Spawn: the process is closed");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
