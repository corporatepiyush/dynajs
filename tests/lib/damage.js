// Two generic hostile drivers: one argument at a time replaced by a bad one, and one valid input damaged every way.
import { sanScale, makeRng } from "./parametric.js";

const hostileProxy = () => new Proxy({}, { get() { throw new RangeError("get"); }, ownKeys() { throw new RangeError("ownKeys"); }, has() { throw new RangeError("has"); } });
const detached = (C, n) => { const v = new C(n); v.buffer.transfer(); return v; };
const NUMBERS = [0, -1, 1, 2, 3, 7, 0.5, NaN, Infinity, -Infinity, 255, 256, 65535, 65536, 2 ** 24, 2 ** 31 - 1, 2 ** 31, 2 ** 32 - 1, 2 ** 32, 2 ** 32 + 1, 2 ** 53, -(2 ** 31), 1e300];

// bad stand-ins shaped by the good argument; `all` offers the other buffers so two parameters can alias
function variants(good, all) {
    if (typeof good === "number") return [...NUMBERS, good - 1, good + 1, good * 2, "3", null, undefined, 10n, { valueOf: () => good }, { valueOf() { throw new RangeError("valueOf"); } }];
    if (ArrayBuffer.isView(good)) {
        const C = good.constructor;
        const list = [new C(0), null, undefined, 1, "x", [], {}];
        if (C !== DataView) {
            const n = good.length;
            list.push(new C(Math.max(0, n - 1)), new C(n + 1), new C(1), detached(C, n), new C(new SharedArrayBuffer(n * C.BYTES_PER_ELEMENT)), new C(new ArrayBuffer(n * C.BYTES_PER_ELEMENT, { maxByteLength: n * C.BYTES_PER_ELEMENT * 2 })));
            list.push(C === Float32Array ? new Int32Array(n) : new Float32Array(n), new DataView(new ArrayBuffer(n)));
        }
        for (const other of all) if (other !== good && ArrayBuffer.isView(other)) list.push(other);
        return list;
    }
    if (typeof good === "string") return ["", "x".repeat(100000), "\0", "a\0b", "é\ud800", " ", good + "\0", good.slice(0, -1), null, undefined, 1, {}, Symbol("s")];
    if (Array.isArray(good)) return [[], null, undefined, 1, "x", {}, [null], [undefined], [NaN], new Array(5), good.concat(good), hostileProxy()];
    return [null, undefined, 1, "x", [], { bogus: 1 }, hostileProxy()];
}

async function settles(a, what, call) {
    try { await call(); a.ok(true); }
    catch (e) { a.ok(e instanceof Error || e instanceof DOMException, what + " threw a non-Error: " + String(e).slice(0, 80)); }
}

// make() returns fresh good arguments; the untouched call must succeed, or the sweep would prove nothing
export async function hostile(t, fn, make, { each } = {}) {
    t.test("the unchanged call succeeds", async (a) => {
        await fn(...await make());
        a.ok(true);
    });
    t.test("any one argument replaced by a bad one returns or throws an Error", async (a) => {
        const count = (await make()).length;
        for (let i = 0; i < count; i++) {
            const probe = await make(), total = variants(probe[i], probe).length;
            for (let k = 0; k < total; k++) {
                const args = await make();
                args[i] = variants(args[i], args)[k];
                await settles(a, "argument " + i + " variant " + k, () => fn(...args));
                each?.();
            }
        }
    });
    t.test("missing arguments return or throw an Error", async (a) => {
        const count = (await make()).length;
        for (let n = 0; n < count; n++) {
            const args = (await make()).slice(0, n);
            await settles(a, n + " arguments", () => fn(...args));
        }
    });
    await t.run();
}

// valid: a Uint8Array or string the parser accepts; run: (input) => value or promise
// effort < 1 thins every sweep, for a loader that costs milliseconds per call
export async function damaged(t, run, valid, { name = "damage", label = "", start = true, effort = 1 } = {}) {
    const isText = typeof valid === "string", len = valid.length;
    const slice = (from, to) => (isText ? valid.slice(from, to) : valid.slice(from, to));
    const join = (x, y) => {
        if (isText) return x + y;
        const out = new Uint8Array(x.length + y.length);
        out.set(x);
        out.set(y, x.length);
        return out;
    };
    const step = Math.max(1, Math.floor(len / (sanScale(600, 120) * effort)));
    t.test(label + "the valid input is accepted", async (a) => {
        await run(valid);
        a.ok(true);
    });
    t.test(label + "every truncation returns or throws an Error", async (a) => {
        for (let n = 0; n < len; n += step) await settles(a, "cut " + n, () => run(slice(0, n)));
    });
    t.test(label + "changed units return or throw an Error", async (a) => {
        const rng = makeRng(len * 31 + name.length);
        for (let i = 0; i < sanScale(1500, 200) * effort; i++) {
            const at = rng.int(len), run_of = 1 + rng.int(4);
            const value = [0, 255, 127, 128, rng.int(256), 0xfe][rng.int(6)];
            let bad;
            if (isText) bad = valid.slice(0, at) + String.fromCharCode(value).repeat(run_of) + valid.slice(at + run_of);
            else {
                bad = valid.slice();
                bad.fill(value, at, at + run_of);
            }
            await settles(a, "edit at " + at + " = " + value, () => run(bad));
        }
    });
    t.test(label + "removed, repeated and swapped regions return or throw an Error", async (a) => {
        const rng = makeRng(len * 17 + 3);
        for (let i = 0; i < sanScale(400, 60) * effort; i++) {
            const x = rng.int(len), y = x + rng.int(len - x) + 1;
            const bad = [() => join(slice(0, x), slice(y, len)), () => join(slice(0, y), slice(x, len)), () => join(slice(y, len), slice(0, y))][i % 3]();
            await settles(a, "region " + x + ".." + y + " kind " + (i % 3), () => run(bad));
        }
    });
    t.test(label + "random input, bare and behind a valid header, returns or throws an Error", async (a) => {
        const rng = makeRng(len + 77);
        for (let i = 0; i < sanScale(1000, 150) * effort; i++) {
            const n = rng.int(200);
            const junk = isText ? String.fromCharCode(...Array.from({ length: n }, () => (rng.int(4) ? 32 + rng.int(95) : rng.int(0x300)))) : Uint8Array.from({ length: n }, () => rng.int(256));
            const bad = i % 2 ? join(slice(0, 1 + rng.int(Math.min(len, 64))), junk) : junk;
            await settles(a, "junk " + i, () => run(bad));
        }
    });
    if (start) await t.run();
}
