// covers: contract dyna:docdb.Collection.find -- T3a parallel scan, sort-key extraction, regex gating, and distinct
import { Database } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-dod-t3a");

m.cls("Collection", (c) => {
    c.fn("find_parallel_scan_and_regex", (t) => {
        t.it("matches exact order across boundary sizes, indexed candidates, skip/limit, and regex gating", (a) => {
            const db = new Database({ name: "t3a_scan" });
            try {
                const col = db.collection("c");
                const docs = [];
                const expectedIds = [];
                for (let i = 0; i < 16385; i++) {
                    const keep = (i % 5) === 0;
                    const grp = i & 1;
                    docs.push({
                        _id: i,
                        grp,
                        keep,
                        val: (i * 37) % 1000,
                        s: keep ? `tag-${i}` : "other",
                    });
                    if (keep && i >= 100)
                        expectedIds.push(i);
                }
                col.insertMany(docs);
                col.createIndex({ grp: 1 });

                const allGot = col.find({ keep: true, _id: { $gte: 100 } });
                a.expect(allGot.map((d) => d._id)).toEqual(expectedIds);

                const candGot = col.find({ grp: 1, keep: true });
                const candExp = [];
                for (let i = 0; i < 16385; i++) {
                    if ((i & 1) === 1 && (i % 5) === 0)
                        candExp.push(i);
                }
                a.expect(candGot.map((d) => d._id)).toEqual(candExp);

                const paged = col.find({ keep: true, _id: { $gte: 100 } }, { skip: 10, limit: 25 });
                a.expect(paged.map((d) => d._id)).toEqual(expectedIds.slice(10, 35));

                const re1 = col.find({ s: /^tag-500$/ });
                a.expect(re1.map((d) => d._id)).toEqual([500]);

                const reIn = col.find({ s: { $in: [/^tag-1000$/, /^tag-16380$/] } });
                a.expect(reIn.map((d) => d._id)).toEqual([1000, 16380]);

                const reNot = col.find({ s: { $not: /^other$/ }, _id: { $lt: 15 } });
                a.expect(reNot.map((d) => d._id)).toEqual([0, 5, 10]);

                const inGot = col.find({ val: { $in: [0, 1] } });
                const inExp = docs.filter((d) => d.val === 0 || d.val === 1).map((d) => d._id);
                a.expect(inGot.map((d) => d._id)).toEqual(inExp);

                const small = db.collection("small");
                small.insertMany(docs.slice(0, 16383));
                const sGot = small.find({ keep: true, _id: { $gte: 100 } });
                const sExp = docs.slice(0, 16383).filter((d) => d.keep && d._id >= 100).map((d) => d._id);
                a.expect(sGot.map((d) => d._id)).toEqual(sExp);
            } finally {
                db.close();
            }
        });
    });

    c.fn("find_parallel_sort_keys", (t) => {
        t.it("matches exact multi-field sort order over >= 16384 docs with ties, missing, and skip/limit", (a) => {
            const db = new Database({ name: "t3a_sort" });
            try {
                const col = db.collection("c");
                const docs = [];
                for (let i = 0; i < 20000; i++) {
                    const d = { _id: i, k1: (i * 13) % 7, k2: (i * 29) % 50, keep: (i & 3) !== 0 };
                    if (i % 100 === 0)
                        delete d.k2;
                    docs.push(d);
                }
                col.insertMany(docs);

                const got = col.find({ keep: true }, { sort: { k1: 1, k2: -1, _id: 1 }, skip: 50, limit: 100 });
                const exp = docs.filter((d) => d.keep).sort((x, y) => {
                    if (x.k1 !== y.k1) return x.k1 - y.k1;
                    const xk2 = x.k2 === undefined ? -Infinity : x.k2;
                    const yk2 = y.k2 === undefined ? -Infinity : y.k2;
                    if (xk2 !== yk2) return yk2 - xk2;
                    return x._id - y._id;
                }).slice(50, 150);
                a.expect(got.map((d) => d._id)).toEqual(exp.map((d) => d._id));
            } finally {
                db.close();
            }
        });
    });

    c.fn("distinct_parallel", (t) => {
        t.it("preserves exact first-seen order across arrays, null, undefined, NaN, and mixed numerics over >= 16384 docs", (a) => {
            const db = new Database({ name: "t3a_distinct" });
            try {
                const col = db.collection("c");
                const docs = [];
                for (let i = 0; i < 18000; i++) {
                    let tags;
                    if (i === 5) tags = [null, "first"];
                    else if (i === 100) tags = [];
                    else if (i === 5000) tags = [NaN, 1.0, "mid"];
                    else if (i === 12000) tags = ["late", 1, -0.0];
                    else if (i === 17999) tags = ["last", "first"];
                    else if (i % 50 === 0) tags = undefined;
                    else tags = [`g${i % 4}`, 2];
                    docs.push({ _id: i, tags, ok: true });
                }
                col.insertMany(docs);
                const got = col.distinct("tags", { ok: true });
                const exp = ["g1", 2, "g2", "g3", "g0", null, "first", NaN, 1, "mid", "late", -0, "last"];
                a.expect(got.length).toBe(exp.length);
                for (let i = 0; i < exp.length; i++) {
                    if (Number.isNaN(exp[i]))
                        a.expect(Number.isNaN(got[i])).toBe(true);
                    else
                        a.expect(got[i]).toBe(exp[i]);
                }
            } finally {
                db.close();
            }
        });
    });
});

m.run();
