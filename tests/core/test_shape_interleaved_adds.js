// covers: c:src/object/property_get.inc.c c:src/object/shapes_objects_gc.inc.c -- objects given the same keys in lockstep
// add_property: a clone of a shared shape gets a salted hash (nothing follows it) when its sharers are at most
// prop_count/64, so
// two objects built in lockstep cost O(n), not O(n^2) (unfixed: 40000 keys take seconds against ~10 ms).
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";

const t = suite("shape_interleaved_adds");

const keys = (n, p = "k") => Array.from({ length: n }, (_, i) => p + i);
const same = (a, o, want, label) => {
    const got = Object.keys(o);
    a.eq(got.length, want.length, label + " count");
    a.ok(got.every((k, i) => k === want[i]), label + " key order");
};
const values = (o, n, f, p = "k") => {
    for (let i = 0; i < n; i++) if (o[p + i] !== f(i)) return false;
    return true;
};
const best = (f) => {
    let m = Infinity;
    for (let r = 0; r < 3; r++) {
        const t0 = performance.now();
        f();
        m = Math.min(m, performance.now() - t0);
    }
    return m;
};

t.test("lockstep adds cost about what separate adds cost", (a) => {
    const n = 40000;
    const seq = best(() => {
        const x = {}, y = {};
        for (let i = 0; i < n; i++) x["s" + i] = i;
        for (let i = 0; i < n; i++) y["s" + i] = i;
    });
    for (const objects of [2, 3, 5]) {
        const lock = best(() => {
            const os = Array.from({ length: objects }, () => ({}));
            for (let i = 0; i < n; i++) for (const o of os) o["l" + i] = i;
        });
        a.ok(lock < Math.max(seq * objects * 10, 400), objects + " objects: " + lock.toFixed(1) + " ms against " + seq.toFixed(1) + " ms separate");
    }
});

t.test("order and values at the sharing limit, 2 and 3 objects", (a) => {
    for (const n of [1, 2, 127, 128, 129, 192, 193, 1000]) {
        for (const objects of [2, 3]) {
            const os = Array.from({ length: objects }, () => ({}));
            for (let i = 0; i < n; i++) os.forEach((o, j) => { o["k" + i] = i * 10 + j; });
            os.forEach((o, j) => {
                same(a, o, keys(n), n + "/" + objects + "/" + j);
                a.ok(values(o, n, (i) => i * 10 + j), n + " values " + j);
            });
        }
    }
});

t.test("a change to one object leaves the others alone", (a) => {
    const n = 600, x = {}, y = {};
    for (let i = 0; i < n; i++) { x["k" + i] = i; y["k" + i] = i; }
    const z = {};
    for (let i = 0; i < n; i++) z["k" + i] = i;
    delete x.k0;
    Object.defineProperty(y, "k1", { get: () => "g", configurable: true, enumerable: true });
    Object.defineProperty(z, "k2", { writable: false });
    x.tail = y.tail = z.tail = 1;
    globalThis.gc?.();
    same(a, x, [...keys(n).slice(1), "tail"], "deleted");
    same(a, y, [...keys(n), "tail"], "accessor");
    same(a, z, [...keys(n), "tail"], "readonly");
    a.eq([x.k1, x.k2, y.k1, y.k2, z.k1, z.k2].join(), "1,2,g,2,1,2");
    a.eq("k0" in x, false);
    Object.freeze(x);
    y.more = z.more = 2;
    a.eq(x.more, undefined);
    a.eq(y.more + z.more, 4);
});

t.test("many rows keep working column by column and gaining a column", (a) => {
    for (const [rows, cols] of [[2, 300], [5, 300], [50, 300], [400, 20]]) {
        const rs = Array.from({ length: rows }, () => ({}));
        for (let c = 0; c < cols; c++) rs.forEach((r, i) => { r["k" + c] = i + c; });
        rs.forEach((r, i) => { r.extra = i; r.second = -i; });
        const want = [...keys(cols), "extra", "second"];
        let good = 0;
        rs.forEach((r, i) => {
            const got = Object.keys(r);
            good += got.length === want.length && got.every((k, j) => k === want[j]) && values(r, cols, (c) => i + c) && r.extra === i && r.second === -i;
        });
        a.eq(good, rows, rows + "x" + cols);
    }
});

t.test("rows filled column by column still share their shape", (a) => {
    const shapes = () => sys.memoryUsage().shapeCount;
    const before = shapes();
    const rs = Array.from({ length: 500 }, () => ({}));
    for (let c = 0; c < 200; c++) for (const r of rs) r["share" + c] = c;
    const added = shapes() - before;
    a.ok(added < 50, "500 rows of 200 columns made " + added + " shapes");
    a.eq(rs[499].share199, 199);
});

t.test("lockstep objects with a shared prototype and cached reads", (a) => {
    class P { sum() { return this.k0 + this["k299"]; } }
    const os = [new P(), new P()];
    for (let i = 0; i < 300; i++) for (const o of os) {
        o["k" + i] = i;
        if (o.k0 !== 0) a.ok(false, "read during growth " + i);
    }
    a.eq(os.map((o) => o.sum()).join(), "299,299");
    a.eq(JSON.stringify(os[0]), JSON.stringify(os[1]));
});

t.test("wide constructor and template shapes stay copy-on-write after lockstep growth", (a) => {
    const body = keys(200, "c").map((k, i) => "this." + k + " = " + i + ";").join("");
    const C = new Function(body);
    const x = {}, y = {};
    for (let i = 0; i < 200; i++) { x["c" + i] = i; y["c" + i] = i; }
    const rs = Array.from({ length: 6 }, () => new C());
    delete rs[0].c0;
    rs[1].c1 = "w";
    Object.defineProperty(rs[2], "c2", { enumerable: false });
    rs[3].tail = 1;
    same(a, rs[0], keys(200, "c").slice(1), "deleted");
    same(a, rs[4], keys(200, "c"), "untouched");
    a.eq([rs[4].c0, rs[4].c1, rs[4].c2, x.c0, y.c199].join(), "0,1,2,0,199");
    a.eq(Object.keys(rs[2]).length, 199);
    a.eq("tail" in rs[5], false);
});

await t.run();
