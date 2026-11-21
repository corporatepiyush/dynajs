// covers: contract dyna:vec.VectorIndex.save dyna:vec.VectorIndex.load -- index "ivfpq" files through the binding
// IVF-PQ persistence from JavaScript: copy and mmap round trips (trained and untrained, every metric, rerank on and
// off) answer the same and save the same bytes; adds after an mmap load leave the file untouched and match the original;
// damaged and forged files (checksums re-sealed) are EPERSIST_CORRUPT; close and path errors.
import { VectorIndex } from "dyna:vec";
import { Path, makeTempDir, removeAll, readBytes, writeFile } from "dyna:file";
import { CRC32C } from "dyna:hash";
import { suite } from "../lib/kit.js";

const t = suite("test_vec_ivfpq_persist");
const dir = makeTempDir("vec-ivfpq-persist-");
t.after(() => removeAll(dir));
const path = (n) => dir.join(n);

const rng = (seed) => {
    let a = seed >>> 0;
    return () => {
        a = (a + 0x6d2b79f5) >>> 0;
        let v = a;
        v = Math.imul(v ^ (v >>> 15), v | 1);
        v ^= v + Math.imul(v ^ (v >>> 7), v | 61);
        return ((v ^ (v >>> 14)) >>> 0) / 4294967296;
    };
};
const data = (n, dim, seed) => { const r = rng(seed); return Float32Array.from({ length: n * dim }, () => r() * 2 - 1); };
const ids = (n, base = 0) => BigUint64Array.from({ length: n }, (_, i) => (BigInt(base + i) << 20n) + 7n);
const row = (x, dim, i) => x.subarray(i * dim, (i + 1) * dim);
const bytesEq = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
async function answers(ix, dim, k = 7) {
    const q = data(12, dim, 99), out = [];
    for (let i = 0; i < 12; i++) {
        const r = await ix.search(row(q, dim, i), k, i % 3 === 2 ? { nprobe: 2 } : undefined);
        out.push(Array.from(r.ids).join() + "|" + Array.from(r.distances).join());
    }
    return out.join("\n");
}
async function build(metric, rerank, n = 700, dim = 9) {
    const ix = new VectorIndex({ dims: dim, metric, index: "ivfpq", dyna: { nlist: 9, pqM: 4, nprobe: 5, rerank, seed: 3 } });
    const x = data(n, dim, 4);
    await ix.train(x);
    await ix.add(ids(n), x);
    ix.remove(ids(n).filter((_, i) => i % 6 === 1));
    return ix;
}
const code = (fn) => {
    try { const v = fn(); v.close(); return "loaded"; }
    catch (e) { return e && e.code ? e.code : "uncoded:" + e; }
};

t.test("round trip in copy and mmap mode, trained", async (a) => {
    for (const metric of ["l2", "cosine", "ip"]) for (const rerank of [true, false]) {
        const ix = await build(metric, rerank), what = metric + " rerank " + rerank;
        const p = path(`t-${metric}-${rerank}`);
        ix.save(p, { fsync: false });
        const img = readBytes(p), want = await answers(ix, 9);
        for (const mmap of [false, true]) {
            const l = VectorIndex.load(p, { mmap });
            a.eq([l.index, l.trained, l.size, l.dims, l.metric, l.quantization].join(), ["ivfpq", true, ix.size, 9, metric, "f32"].join(), what);
            a.eq(await answers(l, 9), want, what + " answers, mmap " + mmap);
            const again = path("again");
            l.save(again, { fsync: false });
            a.ok(bytesEq(readBytes(again), img), what + " saves the same bytes, mmap " + mmap);
            await a.rejects(l.train(data(256, 9, 1)), { name: "TypeError", message: /already trained/ });
            l.close();
        }
        ix.close();
    }
});

t.test("untrained indexes round trip and train after load", async (a) => {
    for (const rerank of [true, false]) {
        const o = { dims: 6, index: "ivfpq", dyna: { nlist: 5, rerank, seed: 8 } };
        const ix = new VectorIndex(o), p = path("u-" + rerank);
        ix.save(p, { fsync: false });
        for (const mmap of [false, true]) {
            const l = VectorIndex.load(p, { mmap }), fresh = new VectorIndex(o), x = data(400, 6, 5);
            a.eq([l.trained, l.size].join(), "false,0");
            await a.rejects(l.add(ids(1), row(x, 6, 0)), { name: "TypeError", message: /not trained/ });
            await l.train(x);
            await fresh.train(x);
            await l.add(ids(400), x);
            await fresh.add(ids(400), x);
            const one = path("one"), two = path("two");
            l.save(one, { fsync: false });
            fresh.save(two, { fsync: false });
            a.ok(bytesEq(readBytes(one), readBytes(two)), "train after load equals train when new, rerank " + rerank);
        }
    }
});

t.test("adds after an mmap load leave the file alone and match the original", async (a) => {
    for (const rerank of [true, false]) {
        const ix = await build("l2", rerank), p = path("m-" + rerank);
        ix.save(p, { fsync: false });
        const img = readBytes(p), l = VectorIndex.load(p, { mmap: true });
        const x = data(900, 9, 31);
        await ix.add(ids(900, 5000), x);
        await l.add(ids(900, 5000), x);
        a.eq(l.remove(ids(900, 5000).subarray(0, 100)), ix.remove(ids(900, 5000).subarray(0, 100)));
        a.eq(await answers(l, 9), await answers(ix, 9), "same answers after appends");
        a.ok(bytesEq(readBytes(p), img), "the mapped file is unchanged");
        const one = path("one"), two = path("two");
        ix.save(one, { fsync: false });
        l.save(two, { fsync: false });
        a.ok(bytesEq(readBytes(one), readBytes(two)), "same bytes after the same calls");
        ix.save(p, { fsync: false });
        a.eq(await answers(l, 9), await answers(ix, 9), "replacing the path does not touch the mapping");
        l.close();
        ix.close();
    }
});

const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
function sections(b) {
    const ns = u32(b, 64 + 24), secs = {};
    for (let i = 0; i < ns; i++) {
        const e = 64 + 160 + 40 * i;
        secs[u32(b, e)] = { entry: e, off: u32(b, e + 16), len: u32(b, e + 24) };
    }
    return { ns, secs };
}
function forge(img, edit) {
    const b = Uint8Array.from(img), dv = new DataView(b.buffer), { ns, secs } = sections(b);
    edit(dv, secs);
    for (const s of Object.values(secs)) dv.setUint32(s.entry + 32, CRC32C(b.subarray(s.off, s.off + s.len)) >>> 0, true);
    dv.setUint32(64 + 128, 0, true);
    dv.setUint32(64 + 128, CRC32C(b.subarray(64, 64 + 160 + 40 * ns)) >>> 0, true);
    return b;
}

t.test("damaged and forged ivfpq files are refused", async (a) => {
    const ix = await build("l2", true), p = path("f");
    ix.save(p, { fsync: false });
    const img = readBytes(p), bad = path("bad"), { secs } = sections(img);
    const IVF = 56, CENT = 57, BOOKS = 58, LEN = 59, SLOT = 60, CODES = 61, DATA = 49;
    for (const k of [IVF, CENT, BOOKS, LEN, SLOT, CODES]) a.ok(secs[k], "section " + k);
    const both = (bytes, want, what) => {
        writeFile(bad, bytes);
        for (const mmap of [false, true]) a.eq(code(() => VectorIndex.load(bad, { mmap })), want, what + (mmap ? " (mmap)" : ""));
    };
    both(forge(img, () => { }), "loaded", "resealed unchanged");
    const forged = (what, edit) => both(forge(img, edit), "EPERSIST_CORRUPT", what);
    const word = (i, v) => (dv, s) => dv.setBigUint64(s[IVF].off + 8 * i, BigInt(v), true);
    forged("trained 2", word(0, 2));
    forged("untrained with rows", word(0, 0));
    forged("nlist 0", word(1, 0));
    forged("nlist 10", word(1, 10));
    forged("pq_m 10", word(2, 10));
    forged("nprobe 0", word(4, 0));
    forged("factor 0 with a copy", word(5, 0));
    forged("NaN centroid", (dv, s) => dv.setFloat32(s[CENT].off, NaN, true));
    forged("codeword above 2e16", (dv, s) => dv.setFloat32(s[BOOKS].off + 4, 3e16, true));
    forged("a list one longer", (dv, s) => dv.setUint32(s[LEN].off, dv.getUint32(s[LEN].off, true) + 1, true));
    forged("a slot twice", (dv, s) => dv.setUint32(s[SLOT].off + 4, dv.getUint32(s[SLOT].off, true), true));
    forged("a slot past the end", (dv, s) => dv.setUint32(s[SLOT].off, 700, true));
    forged("stored value above 1e16", (dv, s) => dv.setFloat32(s[DATA].off, 2e16, true));
    forged("stored infinity", (dv, s) => dv.setFloat32(s[DATA].off, Infinity, true));
    both(forge(img, (dv, s) => dv.setUint8(s[CODES].off, 255 ^ dv.getUint8(s[CODES].off))), "loaded", "any code byte is a codeword");
    for (const k of [IVF, CENT, BOOKS, LEN, SLOT, CODES]) {
        const flipped = Uint8Array.from(img);
        flipped[secs[k].off + (secs[k].len >> 1)] ^= 0x10;
        both(flipped, "EPERSIST_CHECKSUM", "flipped byte in section " + k);
        both(img.subarray(0, secs[k].off + 1), "EPERSIST_TRUNCATED", "cut inside section " + k);
    }
    ix.close();
});

t.test("save refusals", async (a) => {
    const ix = await build("l2", false, 300);
    a.throws(() => ix.save("x"), { name: "TypeError" }, "a string path");
    a.throws(() => ix.save(new Path(dir.join("n").toString() + "\u0000x"), { fsync: false }), { name: /TypeError|RangeError|Error/ }, "NUL in the path");
    a.throws(() => ix.save(path("o"), { fsync: 1 }), { name: "TypeError" }, "fsync not boolean");
    a.throws(() => VectorIndex.load(dir.join("missing")), { name: "Error" }, "missing file");
    const pending = ix.add(ids(50000, 9000), data(50000, 9, 6));
    a.throws(() => ix.save(path("p")), { name: "TypeError", message: /has not settled/ }, "while an add is pending");
    await pending;
    ix.close();
    a.throws(() => ix.save(path("c")), { name: "TypeError" }, "closed");
});

await t.run();
