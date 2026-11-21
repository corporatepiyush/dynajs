// timeout: 600
// flags: --test-hooks
// covers: contract dyna:vec.* -- cases derived from the d.ts only, against independent models
// ORACLE: exact search is recomputed in JS; approximate indexes are held to their documented bounds.
import { VectorIndex } from "dyna:vec";
import * as file from "dyna:file";
import { check, rnd, done, err, rej } from "../lib/contract.js";
const vecs = (n, d) => Float32Array.from({ length: n * d }, () => (rnd(2001) - 1000) / 250);
function brute(metric, ids, V, d, q, k, allow) {
    const unit = (v) => { if (metric !== "cosine") return Array.from(v); let s = 0; for (const x of v) s += x * x; s = Math.sqrt(s); return Array.from(v, (x) => Math.fround(x / s)); };
    const qq = unit(q), out = [];
    for (const [id, i] of ids) {
        if (allow && !allow.has(id)) continue;
        const v = unit(V.subarray(i * d, i * d + d));
        let s = 0;
        for (let j = 0; j < d; j++) s += metric === "l2" ? (v[j] - qq[j]) ** 2 : v[j] * qq[j];
        out.push([metric === "l2" ? s : metric === "ip" ? -s : 1 - s, id]);
    }
    out.sort((a, b) => a[0] - b[0] || (a[1] < b[1] ? -1 : 1));
    return out.slice(0, k);
}
const dir = file.makeTempDir("bb_vec_");
const P = (n) => new file.Path(String(dir) + "/" + n);
for (const index of ["flat", "hnsw", "ivfpq"]) for (const metric of ["l2", "cosine", "ip"]) for (const quant of index === "ivfpq" ? ["f32"] : ["f32", "sq8", "binary"]) {
    const tag = index + "/" + metric + "/" + quant;
    const d = 1 + rnd(40), n = index === "ivfpq" ? 600 : 300;
    const ix = new VectorIndex({ dims: d, metric, index, quantization: quant, dyna: index === "ivfpq" ? { nlist: 8 } : undefined });
    const V = vecs(n, d), idArr = BigUint64Array.from({ length: n }, (_, i) => BigInt(i * 7 + 1) + (i % 3 === 0 ? 1n << 40n : 0n));
    for (let i = 0; i < n; i++) if (V.subarray(i * d, i * d + d).every((x) => x === 0)) V[i * d] = 1;
    try {
        if (index === "ivfpq") await ix.train(V);
        const p0 = ix.add(idArr.subarray(0, 100), V.subarray(0, 100 * d));
        const p1 = ix.add(idArr.subarray(100), V.subarray(100 * d));
        const early = ix.search(V.slice(0, d), n);
        await p0; await p1;
        check("search queued after add sees it " + tag, (await early).ids.length === n, (await early).ids.length + " of " + n);
    } catch (e) { check("setup " + tag, false, e.message); continue; }
    const live = new Map(Array.from(idArr, (id, i) => [id, i]));
    const removed = idArr.filter((_, i) => i % 10 !== 0);
    check("remove count " + tag, ix.remove(removed) === removed.length);
    for (const id of removed) live.delete(id);
    check("size after remove " + tag, ix.size === live.size, ix.size + " vs " + live.size);
    for (let it = 0; it < 6; it++) {
        const q = vecs(1, d); if (q.every((x) => x === 0)) q[0] = 1;
        const k = [1, 5, live.size, live.size + 10, 65536][rnd(5)];
        const allowArr = BigUint64Array.from(Array.from(idArr).filter(() => rnd(4) === 0)).sort();
        for (const filtered of [false, true]) {
            const allow = filtered ? new Set(allowArr) : null;
            const want = brute(metric, live, V, d, q, k, allow);
            let r;
            try { r = await ix.search(q, k, filtered ? { filter: allowArr } : undefined); } catch (e) { check("search throws " + tag, false, e.message); continue; }
            check("length is min(k, matching) " + tag + (filtered ? " filtered" : ""), r.ids.length === want.length, "k=" + k + " got " + r.ids.length + " want " + want.length);
            check("only live and allowed ids " + tag, Array.from(r.ids).every((id) => live.has(id) && (!allow || allow.has(id))));
            check("no duplicate ids " + tag, new Set(r.ids).size === r.ids.length);
            check("distances ascending " + tag, r.distances.every((x, i) => i === 0 || r.distances[i - 1] <= x), Array.from(r.distances.slice(0, 8)));
            if (index === "flat" && quant === "f32") {
                check("flat exact ids " + tag, want.every((w, i) => r.ids[i] === w[1]), "k=" + k + " first diff at " + want.findIndex((w, i) => r.ids[i] !== w[1]));
                check("flat exact distances " + tag, want.every((w, i) => Math.abs(r.distances[i] - w[0]) <= 1e-5 * (1 + Math.abs(w[0]))), want[0] && want[0][0] + " vs " + r.distances[0]);
            }
        }
        const Q = vecs(3, d); for (let i = 0; i < 3; i++) if (Q.subarray(i * d, i * d + d).every((x) => x === 0)) Q[i * d] = 1;
        const bk = 1 + rnd(8), b = await ix.searchBatch(Q, bk);
        for (let row = 0; row < 3; row++) {
            const one = await ix.search(Q.slice(row * d, row * d + d), bk);
            check("searchBatch equals search " + tag, b.counts[row] === one.ids.length && one.ids.every((id, i) => b.ids[row * bk + i] === id && b.distances[row * bk + i] === one.distances[i]));
            for (let i = b.counts[row]; i < bk; i++) check("searchBatch padding " + tag, b.ids[row * bk + i] === 18446744073709551615n && b.distances[row * bk + i] === Infinity);
        }
    }
    const q = vecs(1, d); q[0] ||= 1;
    const before = await ix.search(q, 20);
    try {
        const path = P(tag.replaceAll("/", "_"));
        ix.save(path, { fsync: false });
        for (const mmap of [false, true]) {
            const back = VectorIndex.load(path, { mmap });
            const after = await back.search(q, 20);
            check("load returns the same results " + tag, after.ids.join() === before.ids.join() && after.distances.join() === before.distances.join());
            check("load keeps shape " + tag, back.size === ix.size && back.dims === d && back.metric === metric && back.index === index && back.quantization === quant);
            const again = P("again"); back.save(again, { fsync: false });
            check("save-load-save is identical " + tag, file.readFile(again, { bytes: true }).join() === file.readFile(path, { bytes: true }).join());
            await back.add(Uint32Array.of(5), q);
            check("add after load " + tag, back.has(5));
            back.close();
        }
        const good = file.readFile(path, { bytes: true });
        for (let m = 0; m < 400; m++) {
            let bad = good.slice();
            if (m % 5 === 0) bad = bad.slice(0, rnd(bad.length));
            else for (let f = 0; f <= rnd(3); f++) bad[m % 2 ? rnd(Math.min(256, bad.length)) : rnd(bad.length)] ^= 1 << rnd(8);
            file.writeFile(P("bad"), bad);
            try {
                const x = VectorIndex.load(P("bad"), { verify: m % 3 !== 0, mmap: m % 2 === 0 });
                const qx = new Float32Array(x.dims); qx[0] = 1;
                await x.search(qx, 5);
                await x.add(Uint32Array.of(123456), qx).catch(() => {});
                x.close();
            } catch (e) { check("corrupt file error has a code or type " + tag, e instanceof Error && (e.code !== undefined || e instanceof RangeError || e instanceof TypeError), e.name + ": " + e.message); }
        }
    } catch (e) { check("persist " + tag, false, e.message); }
    const q2 = new Float32Array(d); q2[0] = 1;
    for (const [bad, Type] of [[0, RangeError], [65537, RangeError], [1.5, RangeError], [-1, RangeError], [NaN, RangeError]]) {
        const e = await rej(() => ix.search(q2, bad));
        check("bad k rejects RangeError " + bad, e instanceof Type, e && e.name);
    }
    check("NaN query rejects", (await rej(() => ix.search(q2.map(() => NaN), 1))) instanceof RangeError);
    check("NaN add rejects", (await rej(() => ix.add(Uint32Array.of(999999), q2.map(() => NaN)))) instanceof RangeError);
    check("repeated id rejects and adds nothing " + tag, (await rej(() => ix.add(Uint32Array.of(77, 77), Float32Array.from([...q2, ...q2])))) instanceof RangeError && !ix.has(77));
    const opts = { get efSearch() { ix.close(); return 5; } };
    const ce = await rej(() => ix.search(q2, 1, opts));
    check("close inside an option getter is refused " + tag, ce instanceof TypeError || ix.closed, ce && ce.message);
    if (!ix.closed) ix.close();
    check("use after close", (await rej(() => ix.search(q2, 1))) instanceof TypeError);
}
file.removeAll(dir);
done("vec black box");
