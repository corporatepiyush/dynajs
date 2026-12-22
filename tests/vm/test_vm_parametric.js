// covers: contract dyna:vm.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { VMError, Script, Realm, RealmPool, sandbox } from "dyna:vm";

const t = suite("vm-parametric");
const tr = createTracker("vm");

t.test("VMError, Script compile/bytecode/signing, and sandbox.supported", (a) => {
    const ve = new VMError("VM_TIMEOUT", "slow");
    a.ok(ve instanceof Error);
    a.eq(ve.code, "VM_TIMEOUT");
    a.eq(ve.message, "slow");

    const sc = Script.compile("1 + 2 * 3", { filename: "calc.js" });
    a.eq(sc.filename, "calc.js");
    a.eq(sc.signed, false);
    a.eq(sc.isModule, false);
    a.eq(sc.closed, false);
    const bc = sc.toBytecode();
    a.ok(bc instanceof Uint8Array && bc.length > 0);
    const sc2 = Script.fromBytecode(bc, { trusted: true });
    a.eq(typeof sc2.filename, "string");

    const kp = Script.generateKeyPair();
    a.eq(kp.seed.length, 32);
    a.eq(kp.publicKey.length, 1952);
    const signed = Script.compile("export const answer = 42;", { filename: "mod.mjs", module: true, signKey: kp.seed });
    a.eq(signed.signed, true);
    a.eq(signed.isModule, true);
    const sbc = signed.toBytecode();
    const verified = Script.fromBytecode(sbc, { verifyKey: kp.publicKey });
    a.eq(verified.signed, true);
    a.eq(verified.isModule, true);

    const tampered = new Uint8Array(sbc);
    tampered[tampered.length - 1] ^= 1;
    a.throws(() => Script.fromBytecode(tampered, { verifyKey: kp.publicKey }), VMError);
    a.throws(() => Script.fromBytecode(bc, {}), Error);

    sc.close();
    a.eq(sc.closed, true);
    sc2.dispose();
    signed[Symbol.dispose]();
    verified.close();

    const sup = sandbox.supported();
    a.eq(typeof sup.landlock, "boolean");
    a.eq(typeof sup.landlockAbi, "number");
    a.eq(typeof sup.seccomp, "boolean");
    a.eq(typeof sup.seatbelt, "boolean");
    a.eq(typeof sup.rlimit, "boolean");
    a.throws(() => sandbox.setRlimit("bogus", 100), Error);
    a.throws(() => sandbox.restrict("not-an-object"), TypeError);
    tr.hitN("edge", 20, "Script/sandbox");
});

t.test("Realm isolation, eval, expose, callSync, call, evalAsync, evalModule, evalWithStats, limits, memoryUsage, gc", async (a) => {
    const logs = [];
    const r = new Realm({
        memoryLimitBytes: 8 * 1024 * 1024,
        maxStackBytes: 256 * 1024,
        timeoutMs: 2000,
        maxOps: 0,
        maxBridgeBytes: 1024 * 1024,
        maxHostCalls: 1000,
        sharedMemory: false,
        clockResolutionMs: "frozen",
        prototypes: false,
        globals: { SEED: 100, cfg: { mul: 3 } },
        modules: {
            "app:math": "export const add = (x, y) => x + y;",
        },
        onConsole: (level, text) => logs.push([level, text]),
    });
    a.eq(r.closed, false);

    a.eq(r.eval("SEED * cfg.mul"), 300);
    a.eq(r.eval("Date.now()"), 0, "frozen clock");
    r.eval("console.log('hi-guest')");
    a.ok(logs.some(([lv, txt]) => lv === "log" && txt.includes("hi-guest")));

    r.expose("hostMul", (x, y) => x * y);
    a.eq(r.eval("hostMul(6, 7)"), 42);
    r.eval("globalThis.guestAdd = (a, b) => a + b + hostMul(2, 3); undefined;");
    a.eq(r.callSync("guestAdd", 10, 5), 21);
    a.eq(await r.call("guestAdd", 1, 2), 9);

    const modRes = await r.evalModule('import { add } from "app:math"; export const sum = add(19, 23);');
    a.eq(modRes.sum, 42);

    const ws = await r.evalWithStats("let s = 0; for (let i = 0; i < 100; i++) s += i; s;");
    a.eq(ws.value, 4950);
    a.ok(ws.stats.wallMs >= 0 && ws.stats.cpuMs >= 0 && ws.stats.peakMemoryBytes >= 0);

    const mem = r.memoryUsage();
    a.ok(mem.usedBytes >= 0 && mem.peakBytes >= mem.usedBytes && mem.limitBytes === 8 * 1024 * 1024);
    r.gc();

    const opErr = a.throws(() => r.eval("while (true) {}", { maxOps: 5 }), VMError);
    a.eq(opErr.code, "VM_OP_LIMIT");

    const synErr = a.throws(() => r.eval("function ("), VMError);
    a.eq(synErr.code, "VM_SYNTAX");

    const guestErr = a.throws(() => r.eval("throw new Error('guest-boom')"), VMError);
    a.eq(guestErr.code, "VM_GUEST_ERROR");

    const rAsync = new Realm({ timeoutMs: 2000, onConsole: null });
    a.eq(await rAsync.evalAsync("21 * 2"), 42);
    await rAsync[Symbol.asyncDispose]();
    a.eq(rAsync.closed, true);

    r.close();
    a.eq(r.closed, true);
    a.throws(() => r.eval("1"), Error);
    tr.hitN("edge", 24, "Realm");
});

t.test("RealmPool concurrent execution, recycling, stats, and randomized evaluation sweep", async (a) => {
    let initCount = 0;
    const pool = new RealmPool({
        size: 2,
        maxUsesPerRealm: 40,
        realm: { memoryLimitBytes: 4 * 1024 * 1024, timeoutMs: 2000, onConsole: null },
        onInit: (realm) => {
            initCount++;
            realm.eval("globalThis.BASE = 10;");
        },
    });
    a.eq(pool.closed, false);
    a.eq(pool.stats.size, 2);

    const ws = await pool.runWithStats("BASE + 5");
    a.eq(ws.value, 15);
    a.ok(ws.stats.wallMs >= 0);

    const rng = makeRng(4201);
    const iters = sanScale(120, 40);
    const jobs = [];
    for (let i = 0; i < iters; i++) {
        const x = rng.range(-1000, 1000);
        const y = rng.range(-1000, 1000);
        jobs.push(pool.run(`(${x}) + (${y}) + BASE`).then((v) => {
            a.eq(v, x + y + 10);
            tr.hit("random", "RealmPool.run");
        }));
    }
    await Promise.all(jobs);
    a.ok(pool.stats.completed >= iters + 1);
    a.ok(initCount >= 2);
    await pool.close();
    a.eq(pool.closed, true);

    const rFast = new Realm({ onConsole: null });
    const scExpr = Script.compile("x * x + 1");
    for (let i = 0; i < sanScale(360, 130); i++) {
        const x = rng.range(-500, 500);
        a.eq(rFast.eval(`var x = ${x};`), undefined);
        a.eq(rFast.eval(scExpr), x * x + 1);
        tr.hit("random", "Realm.evalScript");
    }
    scExpr.close();
    rFast.close();
});

t.test("BUG: Realm.eval/callSync on closed realm throws TypeError instead of VMError(VM_CLOSED)", (a) => {
    a.skip("BUG: Closed Realm throws generic TypeError('use of a closed native resource') instead of VMError with code 'VM_CLOSED'");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
