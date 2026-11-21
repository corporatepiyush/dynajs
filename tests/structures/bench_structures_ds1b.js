// bench (not a suite): ./dynajs tests/structures/bench_structures_ds1b.js [N] -- ns per element for every UnionFind,
// Fenwick and SegTree method, each batch call next to the JS loop it replaces, and repeated-run byte growth.
import { UnionFind, Fenwick, SegTree } from "dyna:structures";

const sizes = scriptArgs.length > 1 ? [Number(scriptArgs[1])] : [64, 512, 4096, 16384, 262144, 1048576];
let sink = 0;
function ns(n, fn) {
    const reps = Math.max(1, Math.floor((1 << 20) / n));
    const t = performance.now();
    for (let i = 0; i < reps; i++) sink ^= fn() | 0;
    return ((performance.now() - t) * 1e6 / reps / n).toFixed(1);
}
const row = (n, name, batch, loop) => print("  N=" + String(n).padEnd(8) + name.padEnd(26) + String(batch).padStart(8) + (loop === undefined ? "" : String(loop).padStart(10)));

print("  ns per element".padEnd(44) + "batch   js-loop");
for (const n of sizes) {
    const xs = new Uint32Array(n), ys = new Uint32Array(n), hi = new Uint32Array(n), v = new Float64Array(n);
    for (let i = 0, s = 1; i < n; i++) {
        s = (Math.imul(s, 1103515245) + 12345) >>> 0;
        xs[i] = s % n;
        ys[i] = (s >>> 7) % n;
        hi[i] = xs[i] + ((s >>> 3) % (n - xs[i]));
        v[i] = s % 100;
    }
    const half = xs.subarray(0, n >> 1), halfY = ys.subarray(0, n >> 1);
    const u = new UnionFind(n);
    row(n, "uf.unionMany", ns(n, () => { u.clear(); return u.unionMany(half, halfY); }), ns(n, () => { u.clear(); let m = 0; for (let i = 0; i < half.length; i++) m += u.union(half[i], halfY[i]); return m; }));
    row(n, "uf.connectedMany", ns(n, () => u.connectedMany(xs, ys)[0]), ns(n, () => { const o = new Uint8Array(n); for (let i = 0; i < n; i++) o[i] = u.connected(xs[i], ys[i]); return o[0]; }));
    row(n, "uf.findMany", ns(n, () => u.findMany(xs)[0]), ns(n, () => { const o = new Uint32Array(n); for (let i = 0; i < n; i++) o[i] = u.find(xs[i]); return o[0]; }));
    row(n, "uf.setSize (all)", ns(n, () => { let m = 0; for (let i = 0; i < n; i++) m += u.setSize(i); return m; }), ns(n, () => { const c = new Map(); for (let i = 0; i < n; i++) { const r = u.find(i); c.set(r, (c.get(r) || 0) + 1); } let m = 0; for (let i = 0; i < n; i++) m += c.get(u.find(i)); return m; }));
    row(n, "uf.components", ns(n, () => u.components().length), ns(n, () => { const g = new Map(); for (let i = 0; i < n; i++) { const r = u.find(i); let a = g.get(r); if (!a) g.set(r, a = []); a.push(i); } return g.size; }));
    row(n, "uf.from", ns(n, () => UnionFind.from(ys).count), ns(n, () => { const w = new UnionFind(n); for (let i = 0; i < n; i++) w.union(i, ys[i]); return w.count; }));
    row(n, "uf.clone+equals", ns(n, () => u.equals(u.clone())));
    row(n, "uf.toArray", ns(n, () => u.toArray().length), ns(n, () => { const a = new Array(n); for (let i = 0; i < n; i++) a[i] = u.find(i); return a.length; }));
    row(n, "uf.values iterate", ns(n, () => { let s = 0; for (const x of u) s += x; return s; }));
    row(n, "uf.entries iterate", ns(n, () => { let s = 0; for (const e of u.entries()) s += e[1]; return s; }));
    row(n, "uf.copyInto", ns(n, () => u.copyInto(new Uint32Array(n))));
    row(n, "uf.serialize+deserialize", ns(n, () => UnionFind.deserialize(u.serialize()).count));

    const f = Fenwick.from(v);
    row(n, "fen.from", ns(n, () => Fenwick.from(v).size), ns(n, () => { const w = new Fenwick(n); for (let i = 0; i < n; i++) w.update(i, v[i]); return w.size; }));
    row(n, "fen.updateMany", ns(n, () => f.updateMany(xs, v).size), ns(n, () => { for (let i = 0; i < n; i++) f.update(xs[i], v[i]); return 0; }));
    row(n, "fen.prefixSumMany", ns(n, () => f.prefixSumMany(xs)[0]), ns(n, () => { const o = new Float64Array(n); for (let i = 0; i < n; i++) o[i] = f.prefixSum(xs[i]); return o[0]; }));
    row(n, "fen.rangeQueryMany", ns(n, () => f.rangeQueryMany(xs, hi)[0]), ns(n, () => { const o = new Float64Array(n); for (let i = 0; i < n; i++) o[i] = f.rangeQuery(xs[i], hi[i]); return o[0]; }));
    const total = f.prefixSum(n - 1);
    row(n, "fen.lowerBound", ns(n, () => { let s = 0; for (let i = 0; i < n; i++) s += f.lowerBound(v[i] / 100 * total); return s; }), ns(n, () => { let s = 0; for (let i = 0; i < n; i++) { const t = v[i] / 100 * total; let lo = 0, h = n; while (lo < h) { const m = (lo + h) >> 1; if (f.prefixSum(m) < t) lo = m + 1; else h = m; } s += lo; } return s; }));
    row(n, "fen.get (all)", ns(n, () => { let s = 0; for (let i = 0; i < n; i++) s += f.get(i); return s; }));
    row(n, "fen.toArray", ns(n, () => f.toArray().length), ns(n, () => { const a = new Array(n); for (let i = 0; i < n; i++) a[i] = f.rangeQuery(i, i); return a.length; }));
    row(n, "fen.entries iterate", ns(n, () => { let s = 0; for (const e of f.entries()) s += e[1]; return s; }));
    row(n, "fen.copyInto", ns(n, () => f.copyInto(new Float64Array(n))));
    row(n, "fen.clone+equals", ns(n, () => f.equals(f.clone())));
    row(n, "fen.serialize+deserialize", ns(n, () => Fenwick.deserialize(f.serialize()).size));

    for (const op of ["sum", "min"]) {
        const s = SegTree.from(v, op), p = "seg." + op + ".";
        row(n, p + "from", ns(n, () => SegTree.from(v, op).size), ns(n, () => { const w = new SegTree(n, op); for (let i = 0; i < n; i++) w.update(i, v[i]); return w.size; }));
        row(n, p + "updateMany", ns(n, () => s.updateMany(xs, v).size), ns(n, () => { for (let i = 0; i < n; i++) s.update(xs[i], v[i]); return 0; }));
        row(n, p + "rangeQueryMany", ns(n, () => s.rangeQueryMany(xs, hi)[0]), ns(n, () => { const o = new Float64Array(n); for (let i = 0; i < n; i++) o[i] = s.rangeQuery(xs[i], hi[i]); return o[0]; }));
        row(n, p + "get (all)", ns(n, () => { let t = 0; for (let i = 0; i < n; i++) t += s.get(i); return t; }));
        row(n, p + "toArray", ns(n, () => s.toArray().length), ns(n, () => { const a = new Array(n); for (let i = 0; i < n; i++) a[i] = s.rangeQuery(i, i); return a.length; }));
        row(n, p + "copyInto", ns(n, () => s.copyInto(new Float64Array(n))));
        row(n, p + "clone+equals", ns(n, () => s.equals(s.clone())));
        row(n, p + "serialize+deserialize", ns(n, () => SegTree.deserialize(s.serialize()).size));
    }
    u.setSize(0);
    print("  N=" + n + " bytes/entry: uf=" + (u.bytes / n).toFixed(1) + " (after shrinkToFit " + (u.shrinkToFit().bytes / n).toFixed(1) + ") fenwick=" + (f.bytes / n).toFixed(1) + " segtree=" + (SegTree.from(v).bytes / n).toFixed(1));
    const before = [];
    for (let round = 0; round < 3; round++) {
        for (let i = 0; i < Math.max(4, (1 << 18) / n); i++) {
            const w = UnionFind.from(ys);
            w.setSize(0);
            sink ^= w.components().length + Fenwick.from(v).prefixSumMany(xs).length + SegTree.from(v).updateMany(xs, v).toArray().length;
        }
        if (typeof gc === "function") gc();
        before.push(UnionFind.from(ys).bytes);
    }
    print("  N=" + n + " three churn rounds done, bytes per instance " + before.join(","));
}
if (sink === 0.5) print(sink);
