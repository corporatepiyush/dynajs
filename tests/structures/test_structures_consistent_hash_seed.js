// covers: dyna:structures.ConsistentHash c:src/modules/structures/structures-consistent-hash.c c:src/core/ds/ds-consistent-hash.c c:src/modules/structures/structures-batch.c
// ConsistentHash { seed } (sweep A25, plan decision O9): default 0 keeps the documented cross-process placement
// (pins below come from the binary before seeds existed: record bytes, routing digest, jump); an explicit seed
// re-keys ring and key hashes, survives serialize/deserialize, and hostile seed values throw before any state exists.
import { suite } from "../lib/kit.js";
import { ConsistentHash } from "dyna:structures";
import { CRC32C, XXHash64 } from "dyna:hash";

const t = suite("consistent_hash_seed");
const enc = new TextEncoder();
const hex = (b) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
const unhex = (s) => new Uint8Array(s.match(/../g).map((x) => parseInt(x, 16)));
const ring = (opts) => { const c = new ConsistentHash(opts); ["a", "b", "c", "d", "e"].forEach((n) => c.addNode(n)); return c; };
const digest = (c, n = 2000) => { let s = ""; for (let i = 0; i < n; i++) s += c.get("k" + i) + ";"; return (CRC32C(enc.encode(s)) >>> 0).toString(16); };
const OLD_REC = "44594e5301002700000000001a000000000000000400000002000000010000006101000000010000006202000000b64d08e2";

t.test("default seed 0 keeps the pre-seed placement, record bytes and jump", (a) => {
    a.eq(digest(ring()), "3148d1e1", "default routing digest");
    a.eq(digest(ring({ seed: 0 })), "3148d1e1", "explicit seed 0 is the default");
    a.eq(digest(ring({ seed: 0n })), "3148d1e1", "seed 0n is the default");
    const c = new ConsistentHash({ replicas: 4 });
    c.addNode("a");
    c.addNode("b", 2);
    a.eq(hex(c.serialize()), OLD_REC, "a seed-0 record is byte-identical to the pre-seed format");
    const old = ConsistentHash.deserialize(unhex(OLD_REC));
    a.eq(old.points, 12, "a pre-seed record decodes");
    for (let i = 0; i < 50; i++) a.eq(old.get("q" + i), c.get("q" + i), "pre-seed record routes like the source");
    a.eq(ConsistentHash.jump("abc", 1000), 722, "jump keeps XXH64(key, 0)");
    a.eq(ConsistentHash.jump("", 7), 5, "jump of the empty key");
    a.eq(ConsistentHash.jump("key:1", 2147483647), 701507832, "jump at the bucket limit");
});

t.test("an explicit seed re-keys the ring and survives a round trip", (a) => {
    const d = ring(), s = ring({ seed: 7 }), sb = ring({ seed: 7n });
    let moved = 0;
    for (let i = 0; i < 2000; i++) if (d.get("k" + i) !== s.get("k" + i)) moved++;
    a.ok(moved > 200, "seed 7 moves keys (" + moved + " of 2000)");
    a.eq(digest(sb), digest(s), "seed 7n routes like seed 7");
    a.ok(digest(ring({ seed: 8 })) !== digest(s), "seed 8 differs from seed 7");
    const back = ConsistentHash.deserialize(s.serialize());
    a.eq(digest(back), digest(s), "deserialize keeps the seed");
    a.eq(back.getN("k1", 3).join(), s.getN("k1", 3).join(), "getN after a round trip");
    back.addNode("f");
    s.addNode("f");
    a.eq(digest(back), digest(s), "edits after a round trip hash with the same seed");
    const big = ring({ seed: 2n ** 64n - 1n }), max53 = ring({ seed: 2 ** 53 - 1 });
    a.eq(digest(ConsistentHash.deserialize(big.serialize())), digest(big), "seed 2^64-1 round trip");
    a.eq(digest(ConsistentHash.deserialize(max53.serialize())), digest(max53), "seed 2^53-1 round trip");
    const j = ring({ seed: 9, cache: { jump: true } });
    a.eq(digest(j), digest(ring({ seed: 9 })), "the jump table routes like the plain ring under a seed");
});

t.test("ring and key hashes both use the seed: differential against an XXHash64 model", (a) => {
    const model = (nodes, replicas, seed) => {
        const pts = [];
        for (const [name, w] of nodes)
            for (let r = 0; r < replicas * w; r++) pts.push([XXHash64(enc.encode(name + "#" + r), seed, { as: "bigint" }), name]);
        pts.sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : x[1] < y[1] ? -1 : x[1] > y[1] ? 1 : 0));
        return (key) => {
            const h = XXHash64(enc.encode(key), seed, { as: "bigint" });
            let lo = 0, hi = pts.length;
            while (lo < hi) { const m = (lo + hi) >> 1; if (pts[m][0] < h) lo = m + 1; else hi = m; }
            return pts[lo === pts.length ? 0 : lo][1];
        };
    };
    const nodes = [["a", 1], ["b", 2], ["c", 1], ["d", 3]];
    for (const seed of [0, 7, 123456789]) {
        const c = new ConsistentHash({ replicas: 16, seed });
        for (const [n, w] of nodes) c.addNode(n, w);
        const m = model(nodes, 16, seed);
        let bad = 0;
        for (let i = 0; i < 500; i++) if (c.get("key-" + i) !== m("key-" + i)) bad++;
        a.eq(bad, 0, "seed " + seed + ": get() agrees with the model on 500 keys");
    }
});

t.test("hostile seed values throw before a ring exists", (a) => {
    a.throws(() => new ConsistentHash({ seed: -1 }), RangeError, "seed -1");
    a.throws(() => new ConsistentHash({ seed: 2n ** 64n }), RangeError, "seed 2^64 (max+1)");
    a.throws(() => new ConsistentHash({ seed: -1n }), RangeError, "seed -1n");
    a.throws(() => new ConsistentHash({ seed: 1.5 }), RangeError, "seed 1.5");
    a.throws(() => new ConsistentHash({ seed: NaN }), RangeError, "seed NaN");
    a.throws(() => new ConsistentHash({ seed: "5" }), TypeError, "seed string");
    a.throws(() => new ConsistentHash({ seed: { valueOf() { return 5; } } }), TypeError, "seed object with valueOf");
    a.throws(() => new ConsistentHash({ get seed() { throw new SyntaxError("getter"); } }), SyntaxError, "a throwing seed getter propagates");
    let reads = 0;
    const p = new Proxy({ replicas: 8, seed: 3 }, { get(o, k) { if (k === "seed") reads++; return o[k]; } });
    const c = new ConsistentHash(p);
    c.addNode("x");
    a.eq(reads, 1, "a Proxy options object is read once for seed");
    a.eq(c.replicas, 8, "Proxy replicas");
    const q = new ConsistentHash({ replicas: 8, seed: 3 });
    q.addNode("x");
    a.eq(digest(q), digest(c), "Proxy seed applied");
});

t.test("hostile records with the seed flag", (a) => {
    const rec = ring({ seed: 11 }).serialize();
    for (let cut = 20; cut < 40; cut++) {
        const b = new Uint8Array(rec.subarray(0, cut));
        a.throws(() => ConsistentHash.deserialize(b), Error, "truncated seeded record at " + cut);
    }
});

await t.run();
