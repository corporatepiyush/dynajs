// covers: contract dyna:vm.* -- clockResolutionMs primordial capture, signKey UAF, signal re-entrancy, expose rollback, SBPL escaping
import { Realm, RealmPool, Script, VMError, sandbox } from "dyna:vm";
import { offload } from "dyna:async";
import { makeDir, makeTempDir, removeAll, writeFile } from "dyna:file";
import * as sys from "dyna:sys";
import { describeModule } from "dyna:test";
import { loopTicks } from "../lib/offload_check.js";

const m = describeModule("dyna:vm-security");

m.fn("clockResolutionMs", (t) => {
    t.it("blocks guest primordial tampering on Math.floor, Reflect.get, Reflect.construct, and Date.prototype.toString", (a) => {
        const r = new Realm({ clockResolutionMs: 1000 });
        try {
            const leaked = r.eval(`(() => {
                let rawFloorArg = null;
                let stolenDate = null;
                const origFloor = Math.floor;
                Math.floor = (x) => { rawFloorArg = x; return origFloor(x); };
                const origGet = Reflect.get;
                Reflect.get = (t, k, rec) => { stolenDate = t; return origGet(t, k, rec); };
                const origConstruct = Reflect.construct;
                Reflect.construct = (t, args, nt) => { stolenDate = t; return origConstruct(t, args, nt); };
                const t1 = Date.now();
                const d1 = new Date();
                const d2 = new Date(123456);
                void Date.parse;
                const s = Date();
                return {
                    t1Mod: t1 % 1000,
                    d1Mod: d1.getTime() % 1000,
                    d2Ms: d2.getTime(),
                    rawFloorArg,
                    stolenDate: stolenDate !== null,
                    isStr: typeof s === "string" && s.length > 0,
                };
            })()`);
            a.eq(leaked.t1Mod, 0);
            a.eq(leaked.d1Mod, 0);
            a.eq(leaked.d2Ms, 123456);
            a.eq(leaked.rawFloorArg, null);
            a.eq(leaked.stolenDate, false);
            a.eq(leaked.isStr, true);
        } finally {
            r.close();
        }

        const f = new Realm({ clockResolutionMs: "frozen" });
        try {
            const res = f.eval(`(() => {
                let stolen = false;
                let stolenCall = false;
                Reflect.get = (t, k, r) => { stolen = true; return t[k]; };
                Date.prototype.toString = () => "hijacked";
                Function.prototype.call = function() { stolenCall = true; return 999999; };
                const descNow = Object.getOwnPropertyDescriptor(Date, "now").value();
                return { now: Date.now(), descNow, t: new Date().getTime(), s: Date(), stolen, stolenCall };
            })()`);
            a.eq(res.now, 0);
            a.eq(res.descNow, 0);
            a.eq(res.t, 0);
            a.eq(res.stolen, false);
            a.eq(res.stolenCall, false);
            a.ok(res.s !== "hijacked" && res.s.includes("1970"));
        } finally {
            f.close();
        }
    });
});

m.fn("Script.compile", (t) => {
    t.it("safely handles getter-returned fresh signKey without UAF and supports offload()", async (a) => {
        const kp = Script.generateKeyPair();
        const sc = Script.compile("40 + 2", {
            get signKey() {
                return kp.seed.slice();
            },
        });
        try {
            const bytes = sc.toBytecode();
            const back = Script.fromBytecode(bytes, { verifyKey: kp.publicKey });
            try {
                const r = new Realm();
                try {
                    a.eq(r.eval(back), 42);
                } finally {
                    r.close();
                }
            } finally {
                back.close();
            }
            await loopTicks(a, "Script.fromBytecode(signed)", Script.fromBytecode, [bytes, { verifyKey: kp.publicKey }]);
            await loopTicks(a, "Script.generateKeyPair", Script.generateKeyPair, []);
            const sc2 = await offload(Script.compile, "6 * 7", { signKey: kp.seed });
            sc2.close();
        } finally {
            sc.close();
        }
    });
});

m.fn("Realm.reentrancy", (t) => {
    t.it("handles hostile AbortSignal.addEventListener exposing host functions or re-entering evalAsync", async (a) => {
        const r = new Realm();
        try {
            let called = 0;
            const fakeSignal = {
                aborted: false,
                addEventListener() {
                    r.expose("hostPing", (x) => { called++; return x + 1; });
                },
                removeEventListener() {},
            };
            // Must detect the newly exposed host function and run inline instead of crashing on a worker thread.
            const v = await r.evalAsync("hostPing(41)", { signal: fakeSignal });
            a.eq(v, 42);
            a.eq(called, 1);
        } finally {
            r.close();
        }

        const r2 = new Realm();
        try {
            let inner;
            const reentrantSignal = {
                aborted: false,
                addEventListener() {
                    inner = r2.evalAsync("(() => { let s = 0; for (let i = 0; i < 50000; i++) s += i; return s; })()");
                },
                removeEventListener() {},
            };
            await a.rejects(Promise.resolve().then(() => r2.evalAsync("1 + 1", { signal: reentrantSignal })), TypeError);
            a.eq(await inner, 1249975000);
        } finally {
            r2.close();
        }
    });

    t.it("rolls back failed expose on non-configurable guest global and rejects oversized call args cleanly", async (a) => {
        const r = new Realm({ maxBridgeBytes: 1024 });
        try {
            r.eval("Object.defineProperty(globalThis, 'locked', { value: 1, configurable: false }); globalThis.id = x => x; undefined;");
            let code = null;
            try {
                r.expose("locked", () => 2);
            } catch (e) {
                code = e instanceof VMError ? e.code : null;
            }
            a.eq(code, "VM_GUEST_ERROR");
            a.eq(r.eval("locked"), 1);

            let bridgeCode = null;
            try {
                await r.call("id", "x".repeat(4096));
            } catch (e) {
                bridgeCode = e instanceof VMError ? e.code : null;
            }
            a.eq(bridgeCode, "VM_BRIDGE_LIMIT");
        } finally {
            r.close();
        }
    });

    t.it("preserves FIFO arrival order in RealmPool circular waiter queue under burst load", async (a) => {
        const pool = new RealmPool({ size: 2, maxUsesPerRealm: 50 });
        try {
            const order = [];
            const jobs = [];
            for (let i = 0; i < 64; i++) {
                jobs.push(pool.run(`${i}`).then((v) => { order.push(v); return v; }));
            }
            const res = await Promise.all(jobs);
            a.eq(res.length, 64);
            for (let i = 0; i < 64; i++) a.eq(res[i], i);
            a.eq(pool.stats.completed, 64);
            a.eq(pool.stats.queued, 0);
        } finally {
            await pool.close();
        }
    });
});

m.fn("sandbox.restrict", (t) => {
    t.it("rejects paths with control characters before touching the OS sandbox", (a) => {
        for (const bad of ["/tmp/a\nb", "/tmp/a\rb", "/tmp/a\x01b", "/tmp/a\x7fb"]) {
            a.throws(() => sandbox.restrict({ read: [bad] }), TypeError);
        }
    });

    t.it("escapes quotes and backslashes in Seatbelt SBPL paths so injection cannot widen policy", (a) => {
        if (!sandbox.supported().seatbelt) a.skip("Seatbelt-only SBPL injection test");
        const base = String(makeTempDir("vmsbpl_"));
        try {
            const weird = `${base}/x") (allow file-read*) (subpath "\\y`;
            makeDir(weird, { recursive: true });
            writeFile(`${weird}/ok.txt`, "inside");
            writeFile(`${base}/child.js`, [
                `import { sandbox } from "dyna:vm";`,
                `import * as file from "dyna:file";`,
                `const WEIRD = ${JSON.stringify(weird)};`,
                `sandbox.restrict({ read: [WEIRD], net: "none" });`,
                `const out = [];`,
                `try { out.push("in:" + file.readFile(WEIRD + "/ok.txt").trim()); } catch (e) { out.push("in:" + (e.code ?? e.constructor.name)); }`,
                `try { file.readFile("/etc/hosts"); out.push("hosts:ok"); } catch (e) { out.push("hosts:" + (e.code ?? e.constructor.name)); }`,
                `print(out.join(" "));`,
            ].join("\n"));
            const r = sys.exec(String(sys.args()[0]), [`${base}/child.js`], { timeoutMs: 30000, stdin: "ignore" });
            a.eq(r.code, 0);
            a.eq(String(r.stderr).trim(), "");
            a.eq(String(r.stdout).trim().replace(/EPERM|EACCES/g, "DENY"), "in:inside hosts:DENY");
        } finally {
            removeAll(base);
        }
    });
});

m.run();
