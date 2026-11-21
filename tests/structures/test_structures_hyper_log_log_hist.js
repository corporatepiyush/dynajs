// timeout: 120
// flags: --test-hooks
// covers: dyna:structures.HyperLogLog
// The 64-bin register histogram is kept incrementally (add/addMany/merge/clear/decode/clone; rebuilt once after a file
// load hands over registers), so count() is O(64). Oracle: a JS Ertl estimator over the registers read back with
// copyInto, compared exactly after every op of random sequences at every precision 4..18, including mmap loads that are
// then mutated, merges with gc mid-batch, and forced allocation failure.
import { sections as __kitSections } from "../lib/kit.js";
import { HyperLogLog } from "dyna:structures";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { setNativeMemoryLimit } from "dyna:sys";
const __kitS = __kitSections("test_structures_hyper_log_log_hist", { chain: true });

let n = 0, fails = 0;
function eq(a, b, m) { n++; if (!(a === b || (a !== a && b !== b))) { fails++; print("FAIL " + m + ": got " + a + ", want " + b); } }
let rs = 12345;
const rnd = (k) => { rs ^= rs << 13; rs ^= rs >>> 17; rs ^= rs << 5; return (rs >>> 0) % k; };

function sigma(x) { if (x === 1) return Infinity; let y = 1, z = x, zp; do { x *= x; zp = z; z += x * y; y += y; } while (zp !== z); return z; }
function tau(x) { if (x === 0 || x === 1) return 0; let y = 1, z = 1 - x, zp; do { x = Math.sqrt(x); zp = z; y *= 0.5; z -= (1 - x) * (1 - x) * y; } while (zp !== z); return z / 3; }
function ref(h) {
    const m = h.registers, p = h.precision, q = 64 - p, reg = new Uint8Array(m), C = new Array(64).fill(0);
    h.copyInto(reg);
    for (const r of reg) C[r & 63]++;
    let z = m * tau((m - C[q + 1]) / m);
    for (let j = q; j >= 1; j--) { z += C[j]; z *= 0.5; }
    z += m * sigma(C[0] / m);
    return (0.5 / Math.log(2)) * m * m / z;
}
const S = { seed: 3 };
const keys = (k, tag) => Array.from({ length: k }, (_, i) => tag + i);

__kitS.section("count equals the register oracle after every op, p = 4..18", () => {
    for (let p = 4; p <= 18; p++) {
        let h = new HyperLogLog(p, S);
        eq(h.count(), ref(h), "p" + p + " empty");
        for (let step = 0; step < 40; step++) {
            const op = rnd(7);
            if (op === 0) h.add("k" + rnd(1e6));
            else if (op === 1) h.addMany(keys(rnd(5000), "b" + step + "-"));
            else if (op === 2) { const o = new HyperLogLog(p, S).addMany(keys(rnd(20000), "m" + step + "-")); h.merge(o); }
            else if (op === 3 && rnd(4) === 0) h.clear();
            else if (op === 4) h = HyperLogLog.deserialize(h.serialize());
            else if (op === 5) h = h.clone();
            else h.merge(h);
            eq(h.count(), ref(h), "p" + p + " step " + step + " op " + op);
            eq(h.count(), ref(h), "p" + p + " step " + step + " cached");
        }
    }
});

__kitS.section("file loads (copy and mmap) then mutation", () => {
    const dir = makeTempDir("hllhist");
    try {
        for (const p of [4, 11, 16]) {
            const h = new HyperLogLog(p, S).addMany(keys(30000, "f"));
            const path = new Path(dir + "/h" + p + ".dyn");
            h.save(path);
            for (const o of [undefined, { mmap: true }]) {
                const l = HyperLogLog.load(path, o);
                eq(l.count(), ref(l), "p" + p + " loaded " + (o ? "mmap" : "copy"));
                l.addMany(keys(5000, "g"));
                eq(l.count(), ref(l), "p" + p + " loaded then added " + (o ? "mmap" : "copy"));
                l.merge(new HyperLogLog(p, S).addMany(keys(9000, "x")));
                eq(l.count(), ref(l), "p" + p + " loaded then merged " + (o ? "mmap" : "copy"));
                l.clear();
                eq(l.count(), 0, "p" + p + " loaded then cleared " + (o ? "mmap" : "copy"));
            }
        }
    } finally { removeAll(dir); }
});

__kitS.section("gc and hostile keys mid-batch, then a forced allocation failure", () => {
    const h = new HyperLogLog(10, S);
    const ks = keys(3000, "z");
    ks[1500] = { toString() { gc(); h.add("inside"); return "mid"; } };
    h.addMany(ks);
    eq(h.count(), ref(h), "a key's toString that adds and runs gc");
    setNativeMemoryLimit(1);
    let threw = 0;
    try { try { h.clone(); } catch (e) { threw++; } try { HyperLogLog.deserialize(h.serialize()); } catch (e) { threw++; } } finally { setNativeMemoryLimit(0); }
    h.add("after");
    eq(h.count(), ref(h), "after allocation failures (" + threw + " threw)");
});

__kitS.end();
if (fails === 0) print("test_structures_hyper_log_log_hist: all " + n + " checks passed");
else throw new Error("test_structures_hyper_log_log_hist: " + fails + " of " + n + " failed");
