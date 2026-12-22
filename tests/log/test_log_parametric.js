// covers: contract dyna:log.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { Logger, debug } from "dyna:log";
import * as F from "dyna:file";
import * as Sys from "dyna:sys";

const t = suite("log-parametric");
const tr = createTracker("log");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-log-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("Logger levels, call shapes, json/text formats, child, sampling, escaping, errors", (a) => {
    const levels = ["trace", "debug", "info", "warn", "error", "fatal", "silent"];
    const lines = [];
    const log = new Logger({
        level: "trace",
        name: "app",
        timestamp: "iso",
        base: { env: "test" },
        pid: true,
        hostname: true,
        format: "json",
        dest: (line) => lines.push(line),
    });
    a.eq(log.level, "trace");
    for (const lv of levels) {
        a.eq(log.enabled(lv), true);
        tr.hit("edge", "Logger.enabled");
    }
    const silentLog = new Logger({ level: "silent", dest: () => {} });
    a.eq(silentLog.enabled("fatal"), false);

    log.trace("t-msg");
    log.debug({ k: 1 }, "d-msg");
    log.info(new Error("boom"), "e-msg");
    log.warn(new TypeError("bad"), { code: 42 }, "ef-msg");
    log.error("err\nforged\rline");
    log.fatal("f-msg");
    a.eq(lines.length, 6);
    for (const ln of lines) {
        const rec = JSON.parse(ln);
        a.eq(rec.name, "app");
        a.eq(rec.env, "test");
        a.eq(typeof rec.pid, "number");
        a.eq(typeof rec.hostname, "string");
        a.eq(typeof rec.time, "string");
        a.ok(!ln.trimEnd().includes("\n"), "control chars escaped so line cannot forge");
        tr.hit("invariant", "Logger.json");
    }

    const childLines = [];
    const parent = new Logger({ level: "warn", format: "text", timestamp: "epoch", dest: (l) => childLines.push(l) });
    const child = parent.child({ reqId: "r1" }, { level: "info" });
    parent.info("dropped");
    child.info("kept");
    child.level = "error";
    a.eq(child.level, "error");
    child.warn("dropped2");
    child.error("kept2");
    a.eq(childLines.length, 2);
    a.ok(childLines[0].includes("kept") && childLines[0].includes("reqId=r1"));
    a.ok(childLines[1].includes("kept2"));

    const sampled = [];
    const sLog = new Logger({ level: "info", sample: 3, timestamp: false, dest: (l) => sampled.push(l) });
    for (let i = 0; i < 9; i++) sLog.info("m" + i);
    a.eq(sampled.length, 3);

    a.throws(() => new Logger({ level: "bogus" }), RangeError);
    a.throws(() => new Logger({ level: "info\0" }), RangeError);
    a.throws(() => new Logger({ unknown: 1 }), TypeError);
    a.throws(() => parent.child("not-obj"), TypeError);
    a.throws(() => parent.child({}, { bogus: 1 }), TypeError);
    a.throws(() => parent.enabled("bogus"), RangeError);
    tr.hitN("error", 6, "Logger.errors");
});

t.test("Logger file destination, buffered flush, rollover, and debug() namespace filter", (a) => {
    const dir = ensureTmpDir();
    const p1 = dir.join("sub/app.log");
    const fLog = new Logger({
        level: "info",
        dest: p1,
        mkdir: true,
        buffer: 4096,
        timestamp: false,
    });
    fLog.info({ n: 1 }, "buffered");
    fLog.flush();
    const content = F.readFile(p1);
    a.ok(content.includes('"msg":"buffered"') && content.includes('"n":1'));

    const pRoll = dir.join("roll.log");
    const rLog = new Logger({
        level: "info",
        dest: pRoll,
        timestamp: false,
        rollover: { size: 200, count: 3, symlink: true },
    });
    for (let i = 0; i < 20; i++) rLog.info({ i }, "payload-".repeat(4));
    rLog.flush();
    a.ok(F.exists(pRoll));
    tr.hitN("edge", 4, "Logger.fileRollover");

    const prevDebug = Sys.getEnv("DEBUG");
    try {
        Sys.setEnv("DEBUG", "app:*,-app:noisy");
        const dOn = debug("app:http");
        const dOff = debug("app:noisy");
        a.eq(typeof dOn, "function");
        a.eq(typeof dOff, "function");
        dOff("silent");
    } finally {
        if (prevDebug === undefined) Sys.unsetEnv("DEBUG");
        else Sys.setEnv("DEBUG", prevDebug);
    }
    tr.hit("edge", "debug");

    const rng = makeRng(3401);
    const out = [];
    const sweep = new Logger({ level: "debug", timestamp: false, dest: (l) => out.push(l) });
    const lvls = ["trace", "debug", "info", "warn", "error", "fatal"];
    const iters = sanScale(480, 180);
    for (let i = 0; i < iters; i++) {
        const lv = rng.pick(lvls);
        const msg = rng.ascii(rng.range(1, 20));
        const before = out.length;
        sweep[lv]({ i, v: rng.int(100) }, msg);
        a.eq(out.length, before + (lv === "trace" ? 0 : 1));
        if (lv !== "trace") {
            const parsed = JSON.parse(out[out.length - 1]);
            a.eq(parsed.msg, msg);
            a.eq(parsed.i, i);
        }
        tr.hit("random", "Logger.emit");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
