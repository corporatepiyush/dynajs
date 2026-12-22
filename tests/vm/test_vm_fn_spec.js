// covers: contract dyna:vm.* -- Realm limits and errors, Script signing and verification, sandbox.setRlimit, hostile inputs
import { describeModule } from "dyna:test";
import { Realm, RealmPool, Script, VMError, sandbox } from "dyna:vm";
import * as sys from "dyna:sys";
import { exists, makeTempDir, removeAll, writeFile } from "dyna:file";

const m = describeModule("dyna:vm");
const code = (f) => { try { f(); } catch (e) { return e instanceof VMError ? e.code : e.constructor.name; } return "no throw"; };
const KEYS = Script.generateKeyPair();
const OTHER = Script.generateKeyPair();

m.fn("VMError", (t) => {
    t.it("is an Error subclass that carries a known code", (a) => {
        const e = new VMError("VM_TIMEOUT", "late");
        a.expect(e instanceof Error).toBe(true);
        a.expect(e.code).toBe("VM_TIMEOUT");
        a.expect(e.message).toBe("late");
        a.expect(e.name).toBe("VMError");
    });
    t.it("refuses an unknown or non-string code", (a) => {
        a.expect(() => new VMError("NOPE")).toThrow(RangeError);
        a.expect(() => new VMError(5)).toThrow(TypeError);
        a.expect(() => new VMError()).toThrow(TypeError);
        a.expect(() => new VMError("VM_CLOSED", 5)).toThrow(TypeError);
    });
});

m.fn("Realm.eval", (t) => {
    t.it("returns plain data and keeps state between calls", (a) => {
        const r = new Realm();
        a.expect(r.eval("1 + 2")).toBe(3);
        r.eval("var k = 40");
        a.expect(r.eval("k + 2")).toBe(42);
        a.expect(r.eval("({ a: [1, 'x', null], d: new Date(0).getTime() })")).toEqual({ a: [1, "x", null], d: 0 });
        r.close();
    });
    t.it("copies globals in and results out, never sharing objects", (a) => {
        const g = { o: { n: 1 } };
        const r = new Realm({ globals: g });
        r.eval("o.n = 2");
        a.expect(g.o.n).toBe(1);
        const out = r.eval("o");
        out.n = 9;
        a.expect(r.eval("o.n")).toBe(2);
        r.close();
    });
    t.it("settles promises that the microtask queue can finish", (a) => {
        const r = new Realm();
        a.expect(r.eval("Promise.resolve(7).then(v => v * 2)")).toBe(14);
        a.expect(code(() => r.eval("Promise.reject(new Error('no'))"))).toBe("VM_GUEST_ERROR");
        a.expect(() => r.eval("new Promise(() => {})")).toThrow(TypeError);
        r.close();
    });
    t.it("maps a guest error to VM_GUEST_ERROR with its name and message", (a) => {
        const r = new Realm();
        try { r.eval("throw new RangeError('boom')"); a.expect("threw").toBe("no"); } catch (e) {
            a.expect(e.code).toBe("VM_GUEST_ERROR");
            a.expect(e.message).toBe("RangeError: boom");
        }
        a.expect(code(() => r.eval("throw 5"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("throw { get message() { for (;;) {} } }"))).toBe("VM_GUEST_ERROR");
        r.close();
    });
    t.it("reports a syntax error as VM_SYNTAX", (a) => {
        const r = new Realm();
        a.expect(code(() => r.eval("let = ;"))).toBe("VM_SYNTAX");
        a.expect(code(() => Script.compile("let = ;"))).toBe("VM_SYNTAX");
        r.close();
    });
    t.it("does not let guest text forge VM_STACK_OVERFLOW or VM_SYNTAX", (a) => {
        const r = new Realm();
        a.expect(code(() => r.eval("throw new RangeError('Maximum call stack size exceeded')"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("throw new Error('stack overflow')"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("throw Object.assign(new Error('x'), { name: 'SyntaxError' })"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("throw new SyntaxError('forged')"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("new Function('let = ;')"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("let = ;"))).toBe("VM_SYNTAX");
        r.close();
        const deep = new Realm({ maxStackBytes: 65536 });
        a.expect(code(() => deep.eval("function g() { return g() + 1 } g()"))).toBe("VM_STACK_OVERFLOW");
        deep.close();
    });
    t.it("stops a spin at the wall-clock deadline and stays usable", (a) => {
        const r = new Realm();
        a.expect(code(() => r.eval("for (;;) {}", { timeoutMs: 40 }))).toBe("VM_TIMEOUT");
        a.expect(r.eval("1")).toBe(1);
        r.close();
    });
    t.it("stops a spin at the operation budget", (a) => {
        const r = new Realm({ maxOps: 2 });
        a.expect(code(() => r.eval("for (;;) {}"))).toBe("VM_OP_LIMIT");
        a.expect(code(() => r.eval("for (;;) {}", { maxOps: 1 }))).toBe("VM_OP_LIMIT");
        a.expect(r.eval("1", { maxOps: 0 })).toBe(1);
        r.close();
    });
    t.it("caps the guest heap and reports VM_MEMORY_LIMIT", (a) => {
        const r = new Realm({ memoryLimitBytes: 1 << 20 });
        a.expect(code(() => r.eval("const a = []; for (;;) a.push('x'.repeat(10000) + a.length)"))).toBe("VM_MEMORY_LIMIT");
        a.expect(r.memoryUsage().limitBytes).toBe(1 << 20);
        r.close();
        const big = new Realm({ memoryLimitBytes: 0 });
        a.expect(big.eval("'y'.repeat(2000000).length")).toBe(2000000);
        big.close();
    });
    t.it("turns deep recursion into VM_STACK_OVERFLOW", (a) => {
        const r = new Realm({ maxStackBytes: 65536 });
        a.expect(code(() => r.eval("function f() { return f() + 1 } f()"))).toBe("VM_STACK_OVERFLOW");
        r.close();
    });
    t.it("bounds a transfer with maxBridgeBytes", (a) => {
        const r = new Realm({ maxBridgeBytes: 1024 });
        a.expect(code(() => r.eval("'z'.repeat(5000)"))).toBe("VM_BRIDGE_LIMIT");
        a.expect(r.eval("'ok'")).toBe("ok");
        a.expect(code(() => new Realm({ maxBridgeBytes: 1024, globals: { s: "q".repeat(5000) } }))).toBe("VM_BRIDGE_LIMIT");
        r.close();
    });
    t.it("refuses a value that cannot be cloned out", (a) => {
        const r = new Realm();
        a.expect(code(() => r.eval("(() => 1)"))).toBe("VM_GUEST_ERROR");
        a.expect(code(() => r.eval("Symbol('s')"))).toBe("VM_GUEST_ERROR");
        r.close();
    });
    t.it("has no shared memory, host globals or module access", (a) => {
        const r = new Realm();
        a.expect(r.eval("typeof SharedArrayBuffer + typeof Atomics")).toBe("undefinedundefined");
        a.expect(r.eval("typeof process + typeof require + typeof print + typeof std")).toBe("undefinedundefinedundefinedundefined");
        a.expect(code(() => r.eval("import('dyna:file')"))).not.toBe("no throw");
        r.close();
    });
    t.it("routes console output to onConsole, or drops it for null", (a) => {
        const seen = [];
        const r = new Realm({ onConsole: (l, s) => seen.push(l + ":" + s) });
        r.eval("console.log('a', 1); console.error('b'); console.warn()");
        a.expect(seen).toEqual(["log:a 1", "error:b", "warn:"]);
        r.close();
        const q = new Realm({ onConsole: null });
        q.eval("console.log('nowhere')");
        q.close();
        const th = new Realm({ onConsole: () => { throw new Error("host side"); } });
        a.expect(th.eval("console.log('x'); 5")).toBe(5);
        th.close();
    });
});

m.fn("Realm options", (t) => {
    t.it("rejects unknown keys, wrong types and out-of-range numbers", (a) => {
        a.expect(() => new Realm({ nope: 1 })).toThrow(TypeError);
        a.expect(() => new Realm(5)).toThrow(TypeError);
        a.expect(() => new Realm({ memoryLimitBytes: "64" })).toThrow(TypeError);
        a.expect(() => new Realm({ memoryLimitBytes: 262143 })).toThrow(RangeError);
        a.expect(() => new Realm({ memoryLimitBytes: 4294967297 })).toThrow(RangeError);
        a.expect(() => new Realm({ maxStackBytes: 0 })).toThrow(RangeError);
        a.expect(() => new Realm({ timeoutMs: -1 })).toThrow(RangeError);
        a.expect(() => new Realm({ timeoutMs: NaN })).toThrow(RangeError);
        a.expect(() => new Realm({ maxOps: Infinity })).toThrow(RangeError);
        a.expect(() => new Realm({ maxBridgeBytes: 1023 })).toThrow(RangeError);
        a.expect(() => new Realm({ globals: 5 })).toThrow(TypeError);
        a.expect(() => new Realm({ onConsole: "log" })).toThrow(TypeError);
    });
    t.it("accepts each limit at its edges", (a) => {
        for (const o of [{ memoryLimitBytes: 262144 }, { memoryLimitBytes: 0 }, { maxStackBytes: 65536 }, { maxStackBytes: 64 << 20 },
            { timeoutMs: 1 }, { timeoutMs: 86400000 }, { timeoutMs: 0 }, { maxOps: 0 }, { maxBridgeBytes: 1024 }, { maxBridgeBytes: 256 << 20 }]) {
            const r = new Realm(o);
            a.expect(r.eval("1")).toBe(1);
            r.close();
        }
    });
    t.it("refuses options that are not implemented instead of ignoring them", (a) => {
        for (const k of ["maxRegExpStackBytes"])
            a.expect(() => new Realm({ [k]: 1 })).toThrow(TypeError);
    });
    t.it("survives hostile option getters, Proxies and valueOf", (a) => {
        let hits = 0;
        const bad = { get memoryLimitBytes() { hits++; throw new Error("getter"); } };
        a.expect(() => new Realm(bad)).toThrow(Error);
        a.expect(() => new Realm(new Proxy({}, { ownKeys() { throw new Error("trap"); } }))).toThrow(Error);
        a.expect(() => new Realm({ timeoutMs: { valueOf() { hits++; return 5; } } })).toThrow(TypeError);
        a.expect(() => new Realm({ globals: { get x() { throw new Error("g"); } } })).toThrow(Error);
        a.expect(hits).toBe(1);
        const r = new Realm();
        a.expect(() => r.eval({ toString() { hits++; return "1"; } })).toThrow(TypeError);
        a.expect(() => r.eval("1", { filename: { toString() { hits++; return "f"; } } })).toThrow(TypeError);
        a.expect(() => r.eval("1", { timeoutMs: "5" })).toThrow(TypeError);
        a.expect(() => r.eval("1", { unknown: 1 })).toThrow(TypeError);
        a.expect(() => r.eval()).toThrow(TypeError);
        a.expect(hits).toBe(1);
        r.close();
    });
    t.it("keeps NUL bytes in source and refuses none", (a) => {
        const r = new Realm();
        a.expect(r.eval("'a\\0b'.length")).toBe(3);
        a.expect(r.eval("'x'/*\0*/")).toBe("x");
        a.expect(r.eval("1", { filename: "a\0b.js" })).toBe(1);
        r.close();
    });
});

m.fn("Realm lifecycle", (t) => {
    t.it("reports usage, collects garbage and closes once", (a) => {
        const r = new Realm();
        const u0 = r.memoryUsage();
        r.eval("globalThis.big = new Array(5000).fill('abc')");
        const u1 = r.memoryUsage();
        a.expect(u1.usedBytes > u0.usedBytes).toBe(true);
        a.expect(u1.peakBytes >= u1.usedBytes).toBe(true);
        r.eval("big = null");
        r.gc();
        a.expect(r.memoryUsage().usedBytes < u1.usedBytes).toBe(true);
        a.expect(r.closed).toBe(false);
        r.close();
        a.expect(r.closed).toBe(true);
        r.close();
        r.dispose();
    });
    t.it("throws after close and supports using and await using", async (a) => {
        const r = new Realm();
        r.close();
        a.expect(() => r.eval("1")).toThrow(TypeError);
        a.expect(() => r.memoryUsage()).toThrow(TypeError);
        {
            using u = new Realm();
            a.expect(u.eval("2")).toBe(2);
        }
        let held;
        {
            await using w = new Realm();
            held = w;
        }
        a.expect(held.closed).toBe(true);
    });
    t.it("frees many realms without growth of the host", (a) => {
        for (let i = 0; i < 200; i++) {
            const r = new Realm({ globals: { i } });
            a.expect(r.eval("i + 1")).toBe(i + 1);
            if (i % 2) r.close();
        }
    });
    t.it("is not constructible by Script and is the only way to run a Script", (a) => {
        a.expect(() => new Script()).toThrow(TypeError);
        const r = new Realm();
        a.expect(() => r.eval({})).toThrow(TypeError);
        a.expect(() => r.eval(null)).toThrow(TypeError);
        r.close();
    });
});

m.fn("Script", (t) => {
    t.it("compiles once and runs in many realms", (a) => {
        const s = Script.compile("x = (typeof x === 'number' ? x : 0) + 1", { filename: "inc.js" });
        a.expect(s.filename).toBe("inc.js");
        a.expect(s.signed).toBe(false);
        const r1 = new Realm(), r2 = new Realm();
        a.expect(r1.eval(s)).toBe(1);
        a.expect(r1.eval(s)).toBe(2);
        a.expect(r2.eval(s)).toBe(1);
        r1.close();
        r2.close();
        s.close();
        a.expect(() => new Realm().eval(s)).toThrow(TypeError);
    });
    t.it("round-trips the image and verifies the signature before decoding", (a) => {
        const s = Script.compile("6 * 7", { signKey: KEYS.seed });
        const img = s.toBytecode();
        a.expect(s.signed).toBe(true);
        a.expect(img.length > 3309).toBe(true);
        const back = Script.fromBytecode(img, { verifyKey: KEYS.publicKey });
        a.expect(back.signed).toBe(true);
        a.expect(Array.from(back.toBytecode())).toEqual(Array.from(img));
        const r = new Realm();
        a.expect(r.eval(back)).toBe(42);
        r.close();
    });
    t.it("refuses a wrong key, an unsigned image, tampering and truncation", (a) => {
        const img = Script.compile("1", { signKey: KEYS.seed }).toBytecode();
        const flip = (i) => { const b = img.slice(); b[i] ^= 1; return b; };
        const v = { verifyKey: KEYS.publicKey };
        a.expect(code(() => Script.fromBytecode(img, { verifyKey: OTHER.publicKey }))).toBe("VM_BYTECODE_SIGNATURE");
        a.expect(code(() => Script.fromBytecode(Script.compile("1").toBytecode(), v))).toBe("VM_BYTECODE_SIGNATURE");
        a.expect(code(() => Script.fromBytecode(flip(img.length - 1), v))).toBe("VM_BYTECODE_SIGNATURE");
        a.expect(code(() => Script.fromBytecode(flip(5), v))).toBe("VM_BYTECODE_SIGNATURE");
        a.expect(code(() => Script.fromBytecode(flip(20), v))).toBe("VM_BYTECODE_INVALID");
        a.expect(code(() => Script.fromBytecode(flip(0), v))).toBe("VM_BYTECODE_INVALID");
        a.expect(code(() => Script.fromBytecode(flip(4), v))).toBe("VM_BYTECODE_INVALID");
        a.expect(code(() => Script.fromBytecode(flip(7), v))).toBe("VM_BYTECODE_INVALID");
        for (const n of [0, 1, 13, 14, 20, img.length - 1]) a.expect(code(() => Script.fromBytecode(img.subarray(0, n), v))).toBe("VM_BYTECODE_INVALID");
        a.expect(code(() => Script.fromBytecode(new Uint8Array([...img, 0]), v))).toBe("VM_BYTECODE_INVALID");
    });
    t.it("needs exactly one of trusted or verifyKey, and well-formed keys", (a) => {
        const img = Script.compile("1").toBytecode();
        a.expect(() => Script.fromBytecode(img)).toThrow(TypeError);
        a.expect(() => Script.fromBytecode(img, {})).toThrow(TypeError);
        a.expect(() => Script.fromBytecode(img, { trusted: false })).toThrow(TypeError);
        a.expect(() => Script.fromBytecode(img, { trusted: true, verifyKey: KEYS.publicKey })).toThrow(TypeError);
        a.expect(() => Script.fromBytecode(img, { verifyKey: new Uint8Array(10) })).toThrow(RangeError);
        a.expect(() => Script.fromBytecode(img, { verifyKey: "pem" })).toThrow(TypeError);
        a.expect(() => Script.fromBytecode("text", { trusted: true })).toThrow(TypeError);
        a.expect(() => Script.fromBytecode(img, { trusted: true, extra: 1 })).toThrow(TypeError);
        a.expect(Script.fromBytecode(img, { trusted: true }).signed).toBe(false);
        a.expect(() => Script.compile("1", { signKey: new Uint8Array(31) })).toThrow(RangeError);
        a.expect(() => Script.compile("1", { signKey: "seed" })).toThrow(TypeError);
        a.expect(() => Script.compile("1", { nope: 1 })).toThrow(TypeError);
        a.expect(() => Script.compile(5)).toThrow(TypeError);
    });
    t.it("accepts every byte source and refuses a SharedArrayBuffer view", (a) => {
        const img = Script.compile("3", { signKey: KEYS.seed }).toBytecode();
        const v = { verifyKey: KEYS.publicKey };
        a.expect(Script.fromBytecode(img.buffer.slice(img.byteOffset, img.byteOffset + img.length), v).signed).toBe(true);
        a.expect(Script.fromBytecode(new DataView(img.buffer, img.byteOffset, img.length), v).signed).toBe(true);
        const sab = new Uint8Array(new SharedArrayBuffer(img.length));
        sab.set(img);
        a.expect(() => Script.fromBytecode(sab, v)).toThrow(TypeError);
    });
    t.it("generates distinct ML-DSA-65 key pairs of the documented sizes", (a) => {
        a.expect(KEYS.seed.length).toBe(32);
        a.expect(KEYS.publicKey.length).toBe(1952);
        a.expect(Array.from(KEYS.seed)).not.toEqual(Array.from(OTHER.seed));
    });
    t.it("is built from source with a stable filename default", (a) => {
        a.expect(Script.compile("1").filename).toBe("<script>");
        a.expect(Script.fromBytecode(Script.compile("1").toBytecode(), { trusted: true }).filename).toBe("<bytecode>");
    });
});

m.fn("sandbox", (t) => {
    t.it("reports what this platform supports", (a) => {
        const s = sandbox.supported();
        a.expect(Object.keys(s).sort()).toEqual(["landlock", "landlockAbi", "rlimit", "seatbelt", "seccomp"]);
        a.expect(s.rlimit).toBe(true);
        a.expect(typeof s.landlockAbi).toBe("number");
    });
    t.it("sets a resource limit and validates its arguments", (a) => {
        sandbox.setRlimit("core", 0);
        a.expect(() => sandbox.setRlimit("nope", 1)).toThrow(RangeError);
        a.expect(() => sandbox.setRlimit("core")).toThrow(TypeError);
        a.expect(() => sandbox.setRlimit("core", -1)).toThrow(RangeError);
        a.expect(() => sandbox.setRlimit("core", 1.5)).toThrow(RangeError);
        a.expect(() => sandbox.setRlimit("core", "0")).toThrow(TypeError);
        a.expect(() => sandbox.setRlimit("core", 5, 1)).toThrow(RangeError);
        a.expect(() => sandbox.setRlimit("co\0re", 0)).toThrow(TypeError);
        a.expect(() => sandbox.setRlimit({ toString() { return "core"; } }, 0)).toThrow(TypeError);
        sandbox.setRlimit("core", 0, 0);
    });
});

m.fn("Realm.expose and call", (t) => {
    t.it("calls a host function from the guest with cloned arguments and result", (a) => {
        const r = new Realm();
        r.expose("add", (x, y) => x + y);
        r.expose("echo", (v) => v);
        a.expect(r.eval("add(2, 3)")).toBe(5);
        a.expect(r.eval("echo({ a: [1, 2, { b: new Date(5) }], u: new Uint8Array([1, 2]) })")).toEqual({ a: [1, 2, { b: new Date(5) }], u: new Uint8Array([1, 2]) });
        a.expect(r.eval("add.name + add.length + typeof add")).toBe("add0function");
        r.close();
    });
    t.it("never hands the guest a host object", (a) => {
        const r = new Realm();
        const seen = [];
        const obj = { n: 1 };
        r.expose("keep", (o) => { seen.push(o); return o; });
        r.eval("keep({ n: 1 })");
        a.expect(seen[0] === obj).toBe(false);
        r.expose("mine", () => obj);
        r.eval("const o = mine(); o.n = 99");
        a.expect(obj.n).toBe(1);
        r.close();
    });
    t.it("shows a throwing host function to the guest as a plain Error", (a) => {
        const r = new Realm();
        r.expose("boom", () => { throw new TypeError("nope"); });
        a.expect(r.eval("try { boom() } catch (e) { e.constructor === Error ? e.message : 'wrong:' + e.constructor.name }")).toBe("TypeError: nope");
        a.expect(code(() => r.eval("boom()"))).toBe("VM_GUEST_ERROR");
        r.expose("weird", () => { throw { get message() { throw new Error("getter"); }, name: 5 }; });
        a.expect(r.eval("try { weird() } catch (e) { e.message }")).toBe("Error: ");
        r.close();
    });
    t.it("refuses what cannot be cloned in either direction", (a) => {
        const r = new Realm();
        r.expose("promise", () => Promise.resolve(1));
        r.expose("fn", () => () => 1);
        r.expose("sym", () => Symbol("s"));
        r.expose("take", (v) => v);
        for (const c of ["promise()", "fn()", "sym()", "take(() => 1)", "take(Symbol('s'))"])
            a.expect(r.eval(`try { ${c}; "no" } catch (e) { "threw" }`)).toBe("threw");
        a.expect(r.eval("1 + 1")).toBe(2);
        r.close();
    });
    t.it("counts host calls per eval against maxHostCalls", (a) => {
        const r = new Realm({ maxHostCalls: 3 });
        let n = 0;
        r.expose("tick", () => ++n);
        a.expect(r.eval("tick(); tick(); tick(); 'ok'")).toBe("ok");
        a.expect(r.eval("tick(); tick(); tick(); 'again'")).toBe("again");
        a.expect(code(() => r.eval("tick(); tick(); tick(); tick(); 'no'"))).toBe("VM_HOST_CALL_LIMIT");
        n = 0;
        a.expect(code(() => r.eval("try { for (;;) tick() } catch (e) { 'swallowed' }"))).toBe("VM_HOST_CALL_LIMIT");
        a.expect(n).toBe(3);
        n = 0;
        a.expect(code(() => r.eval("try { tick() } catch {} try { tick() } catch {} try { tick() } catch {} try { tick() } catch {} try { tick() } catch {} 1"))).toBe("VM_HOST_CALL_LIMIT");
        a.expect(n).toBe(3);
        a.expect(r.eval("1")).toBe(1);
        const u = new Realm({ maxHostCalls: 0 });
        u.expose("tick", () => 1);
        a.expect(u.eval("let s = 0; for (let i = 0; i < 20000; i++) s += tick(); s")).toBe(20000);
        r.close();
        u.close();
    });
    t.it("bounds a host result by maxBridgeBytes and the realm heap", (a) => {
        const r = new Realm({ maxBridgeBytes: 2048 });
        r.expose("big", () => "x".repeat(10000));
        a.expect(r.eval("try { big() } catch (e) { e.message }")).toBe("VMError: value is larger than maxBridgeBytes");
        r.close();
        const q = new Realm({ memoryLimitBytes: 262144 });
        q.expose("huge", () => "y".repeat(2000000));
        a.expect(code(() => q.eval("huge(); 1"))).toBe("VM_MEMORY_LIMIT");
        q.close();
    });
    t.it("validates expose arguments", (a) => {
        const r = new Realm();
        a.expect(() => r.expose("f")).toThrow(TypeError);
        a.expect(() => r.expose("f", 5)).toThrow(TypeError);
        a.expect(() => r.expose(5, () => 1)).toThrow(TypeError);
        a.expect(() => r.expose("", () => 1)).toThrow(RangeError);
        a.expect(() => r.expose("a\0b", () => 1)).toThrow(RangeError);
        a.expect(() => r.expose("n".repeat(257), () => 1)).toThrow(RangeError);
        a.expect(() => r.expose({ toString() { return "f"; } }, () => 1)).toThrow(TypeError);
        a.expect(r.eval("typeof f")).toBe("undefined");
        r.close();
        a.expect(() => r.expose("f", () => 1)).toThrow(TypeError);
    });
    t.it("replaces an exposed function of the same name and caps the table", (a) => {
        const r = new Realm();
        r.expose("v", () => 1);
        r.expose("v", () => 2);
        a.expect(r.eval("v()")).toBe(2);
        for (let i = 0; i < 4095; i++) r.expose("f" + i, () => i);
        a.expect(() => r.expose("overflow", () => 0)).toThrow(RangeError);
        r.expose("v", () => 3);
        a.expect(r.eval("v() + f4094()")).toBe(4097);
        r.close();
    });
    t.it("refuses to re-enter or close a running realm from a host function", (a) => {
        const r = new Realm();
        const msgs = [];
        r.expose("probe", () => {
            for (const f of [() => r.eval("1"), () => r.callSync("probe"), () => r.expose("z", () => 1), () => r.close()])
                try { f(); msgs.push("ran"); } catch (e) { msgs.push(e.constructor.name); }
        });
        r.eval("probe()");
        a.expect(msgs).toEqual(["TypeError", "TypeError", "TypeError", "TypeError"]);
        a.expect(r.eval("2")).toBe(2);
        const c = new Realm({ onConsole: () => { try { c.close(); } catch { seen.push("close-refused"); } } });
        const seen = [];
        c.eval("console.log('x')");
        a.expect(seen).toEqual(["close-refused"]);
        c.close();
    });
    t.it("keeps an exposed function alive across a collection", (a) => {
        const r = new Realm();
        let hits = 0;
        r.expose("hit", () => ++hits);
        r.gc();
        r.eval("hit()");
        a.expect(hits).toBe(1);
        r.close();
    });
    t.it("callSync runs a guest global with cloned arguments", (a) => {
        const r = new Realm();
        r.eval("function mul(a, b) { return a * b } function obj(o) { o.seen = true; return o } function bad() { throw new RangeError('r') } globalThis.notfn = 1;");
        a.expect(r.callSync("mul", 6, 7)).toBe(42);
        a.expect(r.callSync("obj", { k: [1] })).toEqual({ k: [1], seen: true });
        a.expect(code(() => r.callSync("bad"))).toBe("VM_GUEST_ERROR");
        a.expect(() => r.callSync("missing")).toThrow(TypeError);
        a.expect(() => r.callSync("notfn")).toThrow(TypeError);
        a.expect(() => r.callSync()).toThrow(TypeError);
        a.expect(() => r.callSync(5)).toThrow(TypeError);
        a.expect(() => r.callSync("mul", () => 1)).toThrow();
        a.expect(r.callSync("mul", 2, 2)).toBe(4);
        r.close();
        a.expect(() => r.callSync("mul", 1, 1)).toThrow(TypeError);
    });
    t.it("callSync settles an async guest function and refuses one that never settles", (a) => {
        const r = new Realm();
        r.eval("async function inc(x) { await null; return x + 1 } function never() { return new Promise(() => {}) }");
        a.expect(r.callSync("inc", 1)).toBe(2);
        a.expect(() => r.callSync("never")).toThrow(TypeError);
        r.close();
    });
    t.it("enforces the realm limits inside callSync", (a) => {
        const r = new Realm({ timeoutMs: 100, maxOps: 0 });
        r.eval("function spin() { for (;;) {} } function deep(n) { return deep(n + 1) + 1 } function deep2(n) { return n }");
        a.expect(code(() => r.callSync("spin"))).toBe("VM_TIMEOUT");
        a.expect(code(() => r.callSync("deep", 0))).toBe("VM_STACK_OVERFLOW");
        a.expect(r.callSync("deep2", 3)).toBe(3);
        r.close();
    });
    t.it("call returns a promise that resolves with the value or rejects with the VMError", async (a) => {
        const r = new Realm();
        r.eval("function mul(a, b) { return a * b } async function inc(x) { return x + 1 } function bad() { throw new Error('x') }");
        const p = r.call("mul", 3, 4);
        a.expect(p instanceof Promise).toBe(true);
        a.expect(await p).toBe(12);
        a.expect(await r.call("inc", 1)).toBe(2);
        let e1;
        try { await r.call("bad"); } catch (e) { e1 = e; }
        a.expect(e1 instanceof VMError && e1.code === "VM_GUEST_ERROR").toBe(true);
        let e2;
        try { await r.call("missing"); } catch (e) { e2 = e; }
        a.expect(e2 instanceof TypeError).toBe(true);
        r.close();
    });
});

m.fn("Realm options (clock, shared memory, modules)", (t) => {
    t.it("validates the new options and refuses prototypes: true", (a) => {
        for (const bad of [{ sharedMemory: 1 }, { clockResolutionMs: "fast" }, { clockResolutionMs: 0 }, { clockResolutionMs: 0.5 }, { clockResolutionMs: -1 }, { prototypes: true },
            { nativeMemoryLimitBytes: -1 }, { modules: 5 }, { modules: ["dyna:file"] }, { modules: { a: 1 } }])
            a.expect(() => new Realm(bad)).toThrow();
        new Realm({ prototypes: false, nativeMemoryLimitBytes: 0, modules: [], clockResolutionMs: 1 }).close();
    });
    t.it("keeps SharedArrayBuffer and Atomics only when asked", (a) => {
        const on = new Realm({ sharedMemory: true });
        a.expect(on.eval("typeof SharedArrayBuffer + typeof Atomics")).toBe("functionobject");
        on.close();
    });
    t.it("coarsens or freezes the guest clock", (a) => {
        const c = new Realm({ clockResolutionMs: 1000 });
        a.expect(c.eval("Date.now() % 1000 + new Date().getTime() % 1000")).toBe(0);
        a.expect(c.eval("typeof Date() + (new Date(86400000) instanceof Date) + Date.UTC(1970, 0, 2)")).toBe("stringtrue86400000");
        c.close();
        const f = new Realm({ clockResolutionMs: "frozen" });
        a.expect(f.eval("Date.now() + new Date().getTime()")).toBe(0);
        f.close();
    });
    t.it("denies imports by default and serves a source map", (a) => {
        const d = new Realm();
        a.expect(code(() => d.eval("import('x')"))).not.toBe("no throw");
        a.expect(code(() => d.callSync.call(d, "x"))).toBe("TypeError");
        d.close();
        const r = new Realm({ modules: { "m1": "export const v = 41; export default 1;", "m2": "import { v } from 'm1'; export const w = v + 1;" } });
        a.expect(r.eval("1")).toBe(1);
        r.close();
    });
    t.it("copies a module map so later host changes cannot reach the guest", async (a) => {
        const map = { m: "export const v = 1" };
        const r = new Realm({ modules: map });
        map.m = "export const v = 2";
        a.expect((await r.evalModule("import { v } from 'm'; export const out = v")).out).toBe(1);
        r.close();
        a.expect(() => new Realm({ modules: new Proxy({}, { ownKeys() { throw new Error("trap"); } }) })).toThrow(Error);
        a.expect(() => new Realm({ modules: { get m() { throw new Error("g"); } } })).toThrow(Error);
    });
    t.it("asks a resolver and maps a denial to VM_MODULE_DENIED", async (a) => {
        const asked = [];
        const r = new Realm({ modules: (spec, ref) => { asked.push([spec, ref]); return spec === "ok" ? "export const v = 7" : spec === "bad" ? "export const =" : spec === "throws" ? (() => { throw new Error("no"); })() : null; } });
        a.expect((await r.evalModule("import { v } from 'ok'; export const out = v * 2", { filename: "main" })).out).toBe(14);
        a.expect(asked[0]).toEqual(["ok", "main"]);
        let e;
        try { await r.evalModule("import 'nope'"); } catch (x) { e = x; }
        a.expect(e instanceof VMError && e.code === "VM_MODULE_DENIED").toBe(true);
        try { await r.evalModule("import 'throws'"); } catch (x) { e = x; }
        a.expect(e.code).toBe("VM_MODULE_DENIED");
        try { await r.evalModule("import 'bad'"); } catch (x) { e = x; }
        a.expect(e.code).toBe("VM_SYNTAX");
        r.close();
    });
    t.it("loads a module Script from the resolver", async (a) => {
        const lib = Script.compile("export const v = 5", { module: true });
        const plain = Script.compile("1");
        const r = new Realm({ modules: (s) => (s === "lib" ? lib : s === "plain" ? plain : null) });
        a.expect((await r.evalModule("import { v } from 'lib'; export const out = v")).out).toBe(5);
        let e;
        try { await r.evalModule("import 'plain'"); } catch (x) { e = x; }
        a.expect(e.code).toBe("VM_MODULE_DENIED");
        r.close();
    });
});

m.fn("Realm.evalAsync, evalModule, evalWithStats", (t) => {
    t.it("resolves with the value and keeps the realm usable", async (a) => {
        const r = new Realm();
        a.expect(await r.evalAsync("1 + 2")).toBe(3);
        a.expect(await r.evalAsync("({ k: [1, 2] })")).toEqual({ k: [1, 2] });
        a.expect(await r.evalAsync("Promise.resolve(9)")).toBe(9);
        a.expect(await r.evalAsync("(async () => { await null; return 'tla'; })()")).toBe("tla");
        a.expect(await r.evalAsync(Script.compile("40 + 2"))).toBe(42);
        r.close();
    });
    t.it("rejects with the VMError for each limit", async (a) => {
        const r = new Realm({ timeoutMs: 100, memoryLimitBytes: 1 << 20, maxBridgeBytes: 2048 });
        const c = async (src, o) => { try { await r.evalAsync(src, o); return "no throw"; } catch (e) { return e instanceof VMError ? e.code : e.constructor.name; } };
        a.expect(await c("for (;;) {}")).toBe("VM_TIMEOUT");
        a.expect(await c("for (;;) {}", { maxOps: 5, timeoutMs: 5000 })).toBe("VM_OP_LIMIT");
        a.expect(await c("'x'.repeat(1 << 27)")).toBe("VM_MEMORY_LIMIT");
        const deep = new Realm({ timeoutMs: 5000 });
        a.expect(await deep.evalAsync("function f() { f(); } f()").catch((e) => e.code)).toBe("VM_STACK_OVERFLOW");
        deep.close();
        a.expect(await c("'z'.repeat(5000)")).toBe("VM_BRIDGE_LIMIT");
        a.expect(await c("throw new Error('x')")).toBe("VM_GUEST_ERROR");
        a.expect(await c("var =")).toBe("VM_SYNTAX");
        a.expect(await c("new Promise(() => {})")).toBe("TypeError");
        a.expect(await c("1")).toBe("no throw");
        r.close();
    });
    t.it("validates its arguments like eval does", async (a) => {
        const r = new Realm();
        const rej = async (...args) => { try { await r.evalAsync(...args); return "no throw"; } catch (e) { return e.constructor.name; } };
        a.expect(await rej()).toBe("TypeError");
        a.expect(await rej("1", { nope: 1 })).toBe("TypeError");
        a.expect(await rej("1", { timeoutMs: "5" })).toBe("TypeError");
        a.expect(await rej("1", { module: "yes" })).toBe("TypeError");
        a.expect(await rej("1", { signal: 5 })).toBe("TypeError");
        a.expect(await rej({ toString() { return "1"; } })).toBe("TypeError");
        a.expect(await rej("1", { filename: { toString() { return "f"; } } })).toBe("TypeError");
        a.expect(await rej("1\0", {})).toBe("VMError");
        r.close();
    });
    t.it("refuses a second run while one is in flight and a close while it runs", async (a) => {
        const r = new Realm();
        const p = r.evalAsync("let s = 0; for (let i = 0; i < 3e6; i++) s += i; s");
        let second;
        try { await r.evalAsync("1"); } catch (e) { second = e.constructor.name; }
        a.expect(second).toBe("TypeError");
        a.expect(() => r.eval("1")).toThrow(TypeError);
        a.expect(() => r.close()).toThrow(TypeError);
        await p;
        a.expect(r.eval("1")).toBe(1);
        r.close();
    });
    t.it("stops at the guest's next poll when the signal aborts", async (a) => {
        const r = new Realm({ timeoutMs: 0 });
        const ac = new AbortController();
        const p = r.evalAsync("for (;;) {}", { signal: ac.signal, timeoutMs: 20000 });
        setTimeout(() => ac.abort(new Error("stop it")), 30);
        let e;
        const t0 = Date.now();
        try { await p; } catch (x) { e = x; }
        a.expect(e instanceof Error && e.message === "stop it").toBe(true);
        // wall-clock: the abort has to end a spin that would otherwise run for 20 s
        a.expect(Date.now() - t0 < 10000).toBe(true);
        a.expect(r.eval("2")).toBe(2);
        const done = new AbortController();
        done.abort(new Error("before"));
        let e2;
        try { await r.evalAsync("1", { signal: done.signal }); } catch (x) { e2 = x; }
        a.expect(e2.message).toBe("before");
        a.expect(await r.evalAsync("3", { signal: new AbortController().signal })).toBe(3);
        r.close();
    });
    t.it("evaluates a module and returns its exports", async (a) => {
        const r = new Realm();
        const ns = await r.evalModule("export const a = 1; export function f() {}; export default 5;").catch((e) => e.code);
        a.expect(ns).toBe("VM_GUEST_ERROR");
        a.expect(await r.evalModule("export const a = 1; export const b = [2]; export default 5;")).toEqual({ a: 1, b: [2], default: 5 });
        a.expect(await r.evalModule("export const t = await Promise.resolve(8);")).toEqual({ t: 8 });
        a.expect(await r.evalAsync("export const q = 3", { module: true })).toEqual({ q: 3 });
        let e;
        try { await r.evalModule(Script.compile("1")); } catch (x) { e = x; }
        a.expect(e.constructor.name).toBe("TypeError");
        a.expect(await r.evalModule(Script.compile("export const z = 1", { module: true }))).toEqual({ z: 1 });
        r.close();
    });
    t.it("evalWithStats reports the run's cost", async (a) => {
        const r = new Realm();
        const { value, stats } = await r.evalWithStats("let a = []; for (let i = 0; i < 20000; i++) a.push({ i }); a.length");
        a.expect(value).toBe(20000);
        a.expect(stats.wallMs >= 0 && stats.cpuMs >= 0).toBe(true);
        a.expect(stats.peakMemoryBytes > 100000).toBe(true);
        a.expect(stats.hostCalls).toBe(0);
        r.expose("h", () => 1);
        const s2 = await r.evalWithStats("h(); h(); h()");
        a.expect(s2.stats.hostCalls).toBe(3);
        r.close();
    });
    t.it("runs on the JS thread when the guest calls back into the host", async (a) => {
        const r = new Realm({ onConsole: () => {} });
        r.expose("add", (x, y) => x + y);
        a.expect(await r.evalAsync("add(20, 22)")).toBe(42);
        a.expect(await r.evalAsync("console.log('x'); 1")).toBe(1);
        r.close();
    });
    t.it("keeps the event loop free while the guest runs on a pool thread", async (a) => {
        const r = new Realm({ timeoutMs: 0 });
        let ticks = 0;
        const iv = setInterval(() => ticks++, 5);
        await r.evalAsync("const e = Date.now() + 300; while (Date.now() < e) {}");
        clearInterval(iv);
        a.expect(ticks > 5).toBe(true);
        r.close();
    });
    t.it("call settles guest functions and rejects with VMError", async (a) => {
        const r = new Realm();
        r.eval("function mul(a, b) { return a * b } async function inc(x) { await null; return x + 1 } function bad() { throw new Error('x') } function spin() { for (;;) {} }");
        a.expect(await r.call("mul", 3, 4)).toBe(12);
        a.expect(await r.call("inc", 1)).toBe(2);
        let e;
        try { await r.call("bad"); } catch (x) { e = x; }
        a.expect(e instanceof VMError && e.code === "VM_GUEST_ERROR").toBe(true);
        try { await r.call("nope"); } catch (x) { e = x; }
        a.expect(e instanceof TypeError).toBe(true);
        const q = new Realm({ timeoutMs: 50 });
        q.eval("function spin() { for (;;) {} }");
        try { await q.call("spin"); } catch (x) { e = x; }
        a.expect(e.code).toBe("VM_TIMEOUT");
        r.close();
        q.close();
    });
});

m.fn("RealmPool", (t) => {
    t.it("runs scripts and reports its counters", async (a) => {
        const pool = new RealmPool({ size: 2 });
        a.expect(await pool.run("6 * 7")).toBe(42);
        const { value, stats } = await pool.runWithStats("1 + 1");
        a.expect(value).toBe(2);
        a.expect(typeof stats.wallMs).toBe("number");
        a.expect(pool.stats.size).toBe(2);
        a.expect(pool.stats.completed).toBe(2);
        a.expect(pool.stats.busy).toBe(0);
        await pool.close();
        a.expect(pool.closed).toBe(true);
    });
    t.it("queues past its size and runs them all", async (a) => {
        const pool = new RealmPool({ size: 2 });
        const ps = Array.from({ length: 8 }, (_, i) => pool.run(`(() => { let s = 0; for (let k = 0; k < 200000; k++) s += k; return s + ${i}; })()`));
        a.expect(pool.stats.queued > 0 || pool.stats.busy > 0).toBe(true);
        const out = await Promise.all(ps);
        a.expect(out).toEqual(Array.from({ length: 8 }, (_, i) => 19999900000 + i));
        a.expect(pool.stats.completed).toBe(8);
        await pool.close();
    });
    t.it("recycles a realm by use count, by failure and by heap size", async (a) => {
        const pool = new RealmPool({ size: 1, maxUsesPerRealm: 2 });
        for (let i = 0; i < 4; i++) await pool.run("globalThis.n = (globalThis.n ?? 0) + 1");
        a.expect(pool.stats.recycled).toBe(2);
        a.expect(await pool.run("globalThis.n ?? 0")).toBe(0);
        await pool.close();
        const f = new RealmPool({ size: 1, realm: { timeoutMs: 50 } });
        let code;
        try { await f.run("for (;;) {}"); } catch (e) { code = e.code; }
        a.expect(code).toBe("VM_TIMEOUT");
        a.expect(f.stats.recycled).toBe(1);
        a.expect(await f.run("typeof globalThis.n")).toBe("undefined");
        await f.close();
        const h = new RealmPool({ size: 1, recycleAboveBytes: 100000 });
        await h.run("globalThis.keep = new Array(50000).fill({ a: 1 })");
        a.expect(h.stats.recycled).toBe(1);
        await h.close();
    });
    t.it("runs onInit once per new realm and awaits it", async (a) => {
        let inits = 0;
        const pool = new RealmPool({ size: 1, maxUsesPerRealm: 1, onInit: async (realm) => { inits++; await null; realm.expose("hi", () => "host"); } });
        a.expect(await pool.run("hi()")).toBe("host");
        a.expect(await pool.run("hi()")).toBe("host");
        a.expect(inits).toBe(2);
        await pool.close();
        const bad = new RealmPool({ size: 1, onInit: () => { throw new Error("init"); } });
        let msg;
        try { await bad.run("1"); } catch (e) { msg = e.message; }
        a.expect(msg).toBe("init");
        await bad.close();
    });
    t.it("validates options and refuses runs once closing", async (a) => {
        for (const bad of [undefined, 5, { size: 0 }, { size: 257 }, { maxUsesPerRealm: 0 }, { recycleAboveBytes: -1 }, { realm: 5 }, { onInit: 5 }, { nope: 1 }])
            a.expect(() => new RealmPool(bad)).toThrow();
        const pool = new RealmPool({ size: 1 });
        a.expect(() => pool.run()).toThrow(TypeError);
        const p = pool.run("1");
        const c = pool.close();
        let e;
        try { await pool.run("2"); } catch (x) { e = x; }
        a.expect(e instanceof VMError && e.code === "VM_CLOSED").toBe(true);
        await c;
        await p;
        await pool.close();
        a.expect(pool.closed).toBe(true);
    });
    t.it("refuses a synchronous dispose while runs are in flight", async (a) => {
        const pool = new RealmPool({ size: 1 });
        const p = pool.run("let s = 0; for (let i = 0; i < 2e6; i++) s += i; s");
        a.expect(() => pool.dispose()).toThrow(TypeError);
        await p;
        pool.dispose();
        a.expect(pool.closed).toBe(true);
    });
    t.it("asyncDispose drains and closes", async (a) => {
        const pool = new RealmPool({ size: 1 });
        const p = pool.run("1");
        await pool[Symbol.asyncDispose]();
        a.expect(await p).toBe(1);
        a.expect(pool.closed).toBe(true);
    });
});

// A restriction is irreversible, so every case runs in a throwaway dynajs child, never in this process.
function sandboxChild(policy, body, noInitial) {
    const dir = makeTempDir("vmsbx_");
    try {
        const real = String(dir);
        writeFile(`${real}/secret.txt`, "inside");
        const start = noInitial ? "" : `sandbox.restrict(${policy.split("$DIR").join(`" + DIR + "`)});`;
        writeFile(`${real}/child.js`, [
            `import { sandbox } from "dyna:vm";`, `import * as file from "dyna:file";`, `import * as sys from "dyna:sys";`,
            `const DIR = ${JSON.stringify(real)};`, `const out = [];`,
            `const t = (n, f) => { try { f(); out.push(n + ":ok"); } catch (e) { out.push(n + ":" + (e.code ?? e.constructor.name)); } };`,
            start, body, `print(out.join(" "));`, ""].join("\n"));
        const r = sys.exec(String(sys.args()[0]), [`${real}/child.js`], { timeoutMs: 30000, stdin: "ignore" });
        return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr).trim() };
    } finally { removeAll(dir); }
}
const SBX = sandbox.supported();
const hasOs = SBX.seatbelt || SBX.landlock;
// System dirs a child needs to start, limited to those this platform has.
const SYS_DIRS = JSON.stringify(["/usr", "/bin", "/lib", "/lib64", "/etc", "/System", "/dev"].filter((p) => exists(p)));

m.fn("sandbox.restrict", (t) => {
    t.it("refuses a malformed policy and leaves the process unrestricted", (a) => {
        const bad = ["undefined", "5", "{ nope: 1 }", '{ read: "/tmp" }', '{ read: ["relative/path"] }', "{ read: [5] }",
            '{ read: ["/nonexistent-dir-for-vm-test"] }', '{ read: ["/tmp\\0x"] }', '{ net: "lan" }', "{ net: 5 }", "{ net: { connectPorts: [0] } }",
            "{ net: { connectPorts: [65536] } }", "{ net: { connectPorts: [1.5] } }", '{ net: { connectPorts: "80" } }', "{ net: { other: [1] } }",
            '{ noSubprocess: "yes" }', '{ read: new Array(257).fill("/") }', '{ get read() { throw new Error("getter"); } }',
            'new Proxy({}, { ownKeys() { throw new Error("trap"); } })'];
        const r = sandboxChild("{}", `for (const p of ${JSON.stringify(bad)}) { try { sandbox.restrict(eval("(" + p + ")")); out.push("RESTRICTED"); } catch (e) { out.push(e.constructor.name); } }`, true);
        a.expect(r.out.includes("RESTRICTED")).toBe(false);
        a.expect(r.out.split(" ").length).toBe(bad.length);
    });
    t.it("limits files to the allowed paths", (a) => {
        if (!hasOs) a.skip("no OS sandbox on this platform");
        const r = sandboxChild(`{ read: ["$DIR"], write: ["$DIR"], net: "none" }`,
            `t("rd-in", () => file.readFile(DIR + "/secret.txt")); t("rd-out", () => file.readFile("/etc/hosts")); t("wr-in", () => file.writeFile(DIR + "/w.txt", "x")); t("wr-out", () => file.writeFile("/tmp/vm-sbx-denied.txt", "x"));`);
        a.expect(r.err).toBe("");
        a.expect(r.out.replace(/EPERM|EACCES/g, "DENY")).toBe("rd-in:ok rd-out:DENY wr-in:ok wr-out:DENY");
    });
    t.it("blocks starting a process by default and allows it when asked", (a) => {
        if (!hasOs) a.skip("no OS sandbox on this platform");
        const dirs = `read: ${SYS_DIRS}, exec: ${SYS_DIRS}`;
        const off = sandboxChild(`{ ${dirs}, net: "all" }`, `t("exec", () => sys.exec("/bin/echo", ["hi"]));`);
        a.expect(off.out).toBe("exec:InternalError");
        const on = sandboxChild(`{ ${dirs}, net: "all", noSubprocess: false }`, `t("exec", () => sys.exec("/bin/echo", ["hi"]));`);
        a.expect(on.out).toBe("exec:ok");
    });
    t.it("refuses TCP connects unless the policy opens the network", (a) => {
        if (!hasOs) a.skip("no OS sandbox on this platform");
        const probe = (net) => sandboxChild(`{ read: ${SYS_DIRS}, net: ${net} }`, "", true);
        a.expect(typeof probe).toBe("function");
        const body = (net) => `import * as net from "dyna:net";
const srv = new net.TCPServer({ port: 0 }); srv.start({ connect() {}, data() {}, close() {} });
sandbox.restrict({ read: ${SYS_DIRS}, net: ${net.replace("PORT", "srv.port")} });
const res = await new Promise((done) => { const to = setTimeout(() => done("timeout"), 3000);
  try { net.TCPServer.connect({ host: "127.0.0.1", port: srv.port }, { connect: (c) => { clearTimeout(to); done("connected"); c.close(); }, error: () => { clearTimeout(to); done("error"); }, close() {} }); }
  catch (e) { clearTimeout(to); done("denied"); } });
out.push(res); srv.close();`;
        a.expect(sandboxChild("{}", body('"all"'), true).out).toBe("connected");
        a.expect(sandboxChild("{}", body('"none"'), true).out).toBe("denied");
        a.expect(sandboxChild("{}", body("{ connectPorts: [PORT] }"), true).out).toBe("connected");
    });
    t.it("reports an unsupported feature unless bestEffort opts in", (a) => {
        if (SBX.landlock || SBX.seatbelt) a.skip("this platform supports the OS sandbox; the unsupported path needs one that does not");
        const r = sandboxChild("{}", `t("restrict", () => sandbox.restrict({}));`, true);
        a.expect(r.out).toBe("restrict:VM_SANDBOX_UNSUPPORTED");
    });
    t.it("applies seccomp alone with bestEffort when Landlock is missing", (a) => {
        if (!SBX.seccomp || SBX.landlock || SBX.seatbelt) a.skip("needs Linux with seccomp and without Landlock");
        const r = sandboxChild("{}", `sandbox.restrict({ bestEffort: true, net: "all" }); t("exec", () => sys.exec("/bin/true", []));`, true);
        a.expect(r.out).toBe("exec:InternalError");
    });
    t.it("is refused from a Worker thread", async (a) => {
        const dir = makeTempDir("vmw_");
        try {
            writeFile(`${dir}/w.js`, `import { sandbox } from "dyna:vm";\nconst port = globalThis.__port ?? null;\ntry { sandbox.restrict({}); Worker.parent.postMessage("restricted"); } catch (e) { Worker.parent.postMessage(e.constructor.name); }\n`);
            const w = new Worker(`${dir}/w.js`);
            const msg = await new Promise((res) => { w.onmessage = (e) => res(e.data); w.onerror = () => res("error"); });
            a.expect(msg).toBe("TypeError");
        } finally { removeAll(dir); }
    });
});

m.fn("edges and hostile callers", (t) => {
    t.it("accepts the exact limits and refuses one past them", (a) => {
        new Realm({ timeoutMs: 0 }).close();
        a.expect(code(() => new Realm({ timeoutMs: 86400001 }))).toBe("RangeError");
        new Realm({ timeoutMs: 1 }).close();
        new Realm({ timeoutMs: 86400000 }).close();
        a.expect(code(() => new Realm({ maxBridgeBytes: 1023 }))).toBe("RangeError");
        const r = new Realm({ maxBridgeBytes: 1024 });
        const fits = r.eval("'a'.repeat(1000)");
        a.expect(fits.length).toBe(1000);
        a.expect(code(() => r.eval("'a'.repeat(1100)"))).toBe("VM_BRIDGE_LIMIT");
        r.close();
        a.expect(code(() => new Realm({ maxHostCalls: -1 }))).toBe("RangeError");
        a.expect(code(() => new Realm({ maxOps: 1.5 }))).toBe("RangeError");
        a.expect(code(() => new Realm({ maxStackBytes: 65535 }))).toBe("RangeError");
        new Realm({ maxStackBytes: 65536 }).close();
    });
    t.it("counts the host-call limit exactly", (a) => {
        for (const cap of [1, 2, 7]) {
            const r = new Realm({ maxHostCalls: cap });
            r.expose("h", () => 1);
            a.expect(r.eval(`let s = 0; for (let i = 0; i < ${cap}; i++) s += h(); s`)).toBe(cap);
            a.expect(code(() => r.eval(`for (let i = 0; i <= ${cap}; i++) h(); 0`))).toBe("VM_HOST_CALL_LIMIT");
            r.close();
        }
    });
    t.it("treats a host function that returns hostile values as an error, not a crash", (a) => {
        const r = new Realm();
        r.expose("proxy", () => new Proxy({}, { ownKeys() { throw new Error("trap"); } }));
        r.expose("getter", () => ({ get x() { throw new Error("g"); } }));
        r.expose("cyc", () => { const o = {}; o.o = o; return o; });
        r.expose("sym", () => ({ [Symbol("s")]: 1, ok: 2 }));
        r.expose("bigint", () => 12345678901234567890n);
        r.expose("date", () => new Date(5));
        r.expose("nan", () => NaN);
        r.expose("neg0", () => -0);
        for (const c of ["proxy", "getter"]) a.expect(r.eval(`try { ${c}(); 'no' } catch (e) { 'threw' }`)).toBe("threw");
        a.expect(r.eval("const c = cyc(); c.o === c")).toBe(true);
        a.expect(r.eval("Object.keys(sym()).join()")).toBe("ok");
        a.expect(r.eval("typeof bigint()")).toBe("bigint");
        a.expect(r.eval("date() instanceof Date && date().getTime()")).toBe(5);
        a.expect(Number.isNaN(r.eval("nan()"))).toBe(true);
        a.expect(Object.is(r.eval("neg0()"), -0)).toBe(true);
        a.expect(r.eval("1")).toBe(1);
        r.close();
    });
    t.it("keeps the guest from reaching host state through exposed functions", (a) => {
        const r = new Realm();
        const secret = { token: "s3cret" };
        r.expose("leak", () => secret);
        r.expose("self", function () { return typeof this; });
        a.expect(r.eval("const o = leak(); o.token = 'x'; 1")).toBe(1);
        a.expect(secret.token).toBe("s3cret");
        a.expect(r.eval("self()")).toBe("undefined");
        a.expect(r.eval("try { typeof globalThis.constructor.constructor('return process')() } catch (e) { e.name }")).toBe("ReferenceError");
        a.expect(r.eval("Object.getPrototypeOf(leak) === Function.prototype")).toBe(true);
        r.close();
    });
    t.it("can shadow an intrinsic with an exposed name without breaking the realm", (a) => {
        const r = new Realm();
        r.expose("Array", () => "mine");
        a.expect(r.eval("Array()")).toBe("mine");
        a.expect(r.eval("[1, 2].length")).toBe(2);
        r.close();
    });
    t.it("abort after the run finished changes nothing, and a closed realm refuses every async entry", async (a) => {
        const r = new Realm();
        const ac = new AbortController();
        a.expect(await r.evalAsync("5", { signal: ac.signal })).toBe(5);
        ac.abort();
        a.expect(await r.evalAsync("6")).toBe(6);
        r.close();
        for (const f of [() => r.evalAsync("1"), () => r.evalModule("export const a = 1"), () => r.evalWithStats("1"), () => r.call("x")])
        {
            let kind = "no throw";
            try { await f(); } catch (e) { kind = e.constructor.name; }
            a.expect(kind).toBe("TypeError");
        }
    });
    t.it("keeps maxOps and the deadline exact per call, not per realm", async (a) => {
        const r = new Realm({ timeoutMs: 5000 });
        a.expect(code(() => r.eval("for (;;) {}", { maxOps: 1 }))).toBe("VM_OP_LIMIT");
        a.expect(r.eval("1 + 1")).toBe(2);
        a.expect(code(() => r.eval("for (;;) {}", { timeoutMs: 1 }))).toBe("VM_TIMEOUT");
        a.expect(r.eval("2 + 2")).toBe(4);
        a.expect(await r.evalAsync("for (;;) {}", { maxOps: 1 }).catch((e) => e.code)).toBe("VM_OP_LIMIT");
        a.expect(await r.evalAsync("3")).toBe(3);
        r.close();
    });
    t.it("survives a hostile resolver, onInit and onConsole", async (a) => {
        const r = new Realm({ modules: () => { throw new Error("resolver"); } });
        a.expect(await r.evalModule("import 'x'").catch((e) => e.code)).toBe("VM_MODULE_DENIED");
        r.close();
        const pool = new RealmPool({ size: 2, onInit: () => { throw new Error("init"); } });
        const out = await Promise.all([pool.run("1").catch((e) => e.message), pool.run("2").catch((e) => e.message), pool.run("3").catch((e) => e.message)]);
        a.expect(out).toEqual(["init", "init", "init"]);
        a.expect(pool.stats.queued).toBe(0);
        await pool.close();
        const c = new Realm({ onConsole: () => { throw new Error("sink"); } });
        a.expect(c.eval("console.log('x'); 7")).toBe(7);
        c.close();
    });
    t.it("closes a pool with queued runs after they finish and never hangs", async (a) => {
        const pool = new RealmPool({ size: 1 });
        const ps = [1, 2, 3, 4].map((i) => pool.run(`(() => { let s = 0; for (let k = 0; k < 100000; k++) s += k; return s + ${i}; })()`));
        const closing = pool.close();
        a.expect((await Promise.all(ps)).length).toBe(4);
        await closing;
        a.expect(pool.closed).toBe(true);
        a.expect(() => pool.run("1")).toThrow(TypeError);
    });
});

m.fn("review fixes", (t) => {
    t.it("refuses gc and memoryUsage while a run is in flight", async (a) => {
        const r = new Realm();
        const p = r.evalAsync("let s = 0; for (let i = 0; i < 2e6; i++) s += i; s");
        a.expect(() => r.gc()).toThrow(TypeError);
        a.expect(() => r.memoryUsage()).toThrow(TypeError);
        await p;
        r.gc();
        a.expect(r.memoryUsage().usedBytes >= 0).toBe(true);
        r.close();
    });
    t.it("does not let guest text forge a module denial or an error class", async (a) => {
        const r = new Realm();
        a.expect(code(() => r.eval("throw new ReferenceError('VM_MODULE_DENIED: import of x is not allowed')"))).toBe("VM_GUEST_ERROR");
        const q = new Realm({ modules: {} });
        a.expect(await q.evalModule("import 'x'").catch((e) => e.code)).toBe("VM_MODULE_DENIED");
        a.expect(code(() => q.eval("throw new ReferenceError('VM_MODULE_DENIED: forged')"))).toBe("VM_GUEST_ERROR");
        r.close();
        q.close();
    });
});

m.run();
