// covers: contract dyna:bytes.concat c:src/modules/bytes/bytes-module.c -- elements produced by getters are copied while still referenced
// flags: --test-hooks
// Each getter returns a fresh array that only concat holds; a copy taken after releasing it reads freed memory (wrong bytes at small sizes, ASan use-after-free).
// Mutants killed: element released before the copy.
import { suite } from "../lib/kit.js";
import { concat } from "dyna:bytes";

const t = suite("bytes-concat-getter");
const getterList = (n, make) => {
    const list = [];
    for (let i = 0; i < n; i++) Object.defineProperty(list, i, { get: () => make(i), enumerable: true, configurable: true });
    list.length = n;
    return list;
};

t.test("fresh arrays from getters keep their bytes", (a) => {
    for (const [size, runs] of [[1, 200], [16, 200], [64, 200], [512, 100], [4096, 100], [1 << 20, 3]]) {
        let wrong = 0;
        for (let r = 0; r < runs; r++) {
            const out = concat(getterList(3, (i) => new Uint8Array(size).fill(65 + i)));
            if (out.length !== 3 * size) wrong++;
            else for (let i = 0; i < out.length; i++) if (out[i] !== 65 + Math.floor(i / size)) { wrong++; break; }
        }
        a.ok(wrong === 0, "size " + size + ": " + wrong + " of " + runs + " outputs wrong");
    }
});

t.test("sizes that change between the two passes stay within the first total", (a) => {
    let calls = 0;
    const grow = concat(getterList(2, () => new Uint8Array(calls++ < 2 ? 4 : 4096).fill(7)));
    a.ok(grow.length === 8 && grow.every((x) => x === 7), "grown: " + grow.length);
    calls = 0;
    const shrink = concat(getterList(2, () => new Uint8Array(calls++ < 2 ? 4096 : 4).fill(9)));
    a.ok(shrink.length === 8 && shrink.every((x) => x === 9), "shrunk: " + shrink.length);
});

t.test("a getter that throws or yields a non-view on the second pass", (a) => {
    for (const bad of [() => { throw new RangeError("second"); }, () => 5]) {
        let calls = 0, err = null;
        try { concat(getterList(2, () => (calls++ < 3 ? new Uint8Array(32).fill(1) : bad()))); } catch (e) { err = e; }
        a.ok(err !== null, "threw");
        gc();
    }
});

await t.run();
