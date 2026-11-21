// timeout: 120
// flags: --test-hooks
// covers: dyna:structures.BloomFilter dyna:structures.CountMinSketch dyna:structures.HyperLogLog dyna:structures.CuckooFilter
// Default sketch seeds (owner 11-30): a fresh OS-entropy seed per instance, so one disclosed seed (.seed, serialize())
// keys only that sketch; default sketches refuse to merge with a TypeError naming { seed }; an explicit {seed} wins,
// equal explicit seeds merge, records keep their seed; hostile option getters run once; children draw unrelated seeds.
import { sections as __kitSections } from "../lib/kit.js";
import { BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter } from "dyna:structures";
import { Exec, args } from "dyna:sys";
const __kitS = __kitSections("test_structures_sketch_instance_seed", { chain: true });
const SELF = "tests/structures/test_structures_sketch_instance_seed.js";
if (args().includes("--child")) {
    print("SEED " + [new HyperLogLog(6).seed, new BloomFilter(64).seed, new CountMinSketch(8).seed, new CuckooFilter(8).seed].join(","));
} else {

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => typeof v === "bigint" ? v + "n" : ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const KINDS = [
    ["HyperLogLog", (o) => new HyperLogLog(8, o)],
    ["BloomFilter", (o) => new BloomFilter(512, 3, o)],
    ["CountMinSketch", (o) => new CountMinSketch(64, 3, o)],
    ["CuckooFilter", (o) => new CuckooFilter(64, o)],
];

__kitS.section("every default sketch draws its own seed", () => {
    const all = new Set();
    let made = 0;
    for (const [k, mk] of KINDS) {
        const seen = new Set();
        for (let i = 0; i < 64; i++) {
            const s = (i % 4 === 0 ? mk() : i % 4 === 1 ? mk(undefined) : i % 4 === 2 ? mk({}) : mk({ seed: undefined })).seed;
            if (i === 32) gc();
            seen.add(s); all.add(s); made++;
        }
        eq(seen.size, 64, k + " 64 defaults, 64 seeds");
    }
    eq(all.size, made, "no seed repeats across the four classes");
});

__kitS.section("default sketches refuse to merge; equal explicit seeds merge", () => {
    for (const [k, mk] of KINDS) {
        if (k === "CuckooFilter") continue;
        const a = mk(), b = mk();
        a.addMany(["x", "y"]); b.addMany(["z"]);
        const e = throws(() => a.merge(b), TypeError, k + " two default sketches refuse to merge");
        eq(!!e && /\{ seed \}/.test(e.message), true, k + " the error names { seed }: " + (e && e.message));
        const p = mk({ seed: 7 }), q = mk({ seed: 7n });
        p.addMany(["x"]); q.addMany(["z"]);
        eq(p.merge(q) === p, true, k + " equal explicit seeds merge");
        eq([mk({ seed: 7 }).seed, mk({ seed: 7n }).seed], [7n, 7n], k + " an explicit seed wins");
        throws(() => mk({ seed: 7 }).merge(mk({ seed: 8 })), TypeError, k + " unequal explicit seeds refuse to merge");
        const dflt = mk();
        dflt.addMany(["a", "b"]);
        const rt = dflt.constructor.deserialize(dflt.serialize());
        eq([rt.seed === dflt.seed, rt.equals(dflt)], [true, true], k + " a default record round trips with its own seed");
        eq(rt.merge(dflt) === rt, true, k + " a record merges with its source (same seed)");
        eq(dflt.constructor.deserialize(mk({ seed: 9 }).serialize()).seed, 9n, k + " a record keeps its explicit seed");
    }
});

__kitS.section("hostile option getters run once", () => {
    let calls = 0;
    const opts = { get seed() { calls++; gc(); return undefined; } };
    const h = new HyperLogLog(6, opts);
    eq([typeof h.seed, calls], ["bigint", 1], "a getter returning undefined gives a fresh seed; it ran once");
    throws(() => new HyperLogLog(6, { get seed() { throw new RangeError("boom"); } }), RangeError, "a throwing getter propagates");
    throws(() => new HyperLogLog(6, new Proxy({}, { ownKeys() { throw new SyntaxError("trap"); } })), SyntaxError, "a throwing Proxy trap propagates");
});

__kitS.section("child processes draw unrelated seeds", () => {
    const runs = [0, 1, 2].map(() => Exec(args()[0], ["--test-hooks", SELF, "--child"], { timeoutMs: 20000 }));
    const lines = runs.map((r) => (/SEED (.*)/.exec(r.stdout) || [])[1]);
    eq(runs.map((r) => r.code), [0, 0, 0], "children exit 0");
    for (const l of lines) eq(l && new Set(l.split(",")).size, 4, "four sketches, four seeds in a child: " + l);
    eq(new Set(lines.flatMap((l) => (l || "").split(","))).size, 12, "twelve seeds over three children");
});

__kitS.end();
if (fails === 0) print("test_structures_sketch_instance_seed: all " + n + " checks passed");
else throw new Error("test_structures_sketch_instance_seed: " + fails + " of " + n + " failed");
}
