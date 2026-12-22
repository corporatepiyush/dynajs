// covers: contract dyna:docdb.Collection.find -- T3b/T3c zone maps, dict $group fast path, RPN tape, and geometric growth
import { Database } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-dod-t3b");

m.cls("Collection", (c) => {
    c.fn("zone_map_skip_and_edge_cases", (t) => {
        t.it("skips cold numeric blocks and matches full reference across mixed types, multi-bound ranges, sort, skip/limit, and mutations", (a) => {
            const db = new Database({ name: "t3b_zone" });
            try {
                const col = db.collection("c");
                const docs = [];
                for (let i = 0; i < 20000; i++) {
                    const d = { _id: i, val: i, other: i & 7 };
                    if (i === 1500) d.val = [19950];
                    if (i === 2500) d.val = NaN;
                    if (i === 3500) d.val = null;
                    if (i === 4500) delete d.val;
                    if (i === 5500) d.val = -0.0;
                    if (i === 6500) d.val = 9007199254740992n;
                    if (i === 7500) d.val = 9007199254740993n;
                    if (i === 8500) d.val = Infinity;
                    if (i === 9500) d.val = -Infinity;
                    if (i === 10500) d.val = -9007199254740993n;
                    if (i >= 11000 && i < 12024) d.val = NaN;
                    docs.push(d);
                }
                col.insertMany(docs);

                const expectedGt19900 = [1500, 6500, 7500, 8500];
                for (let i = 19901; i < 20000; i++)
                    expectedGt19900.push(i);

                const ex1 = col.explain({ val: { $gt: 19900 } });
                const ex2 = col.explain({ val: { $gt: 19900 } });
                const got = col.find({ val: { $gt: 19900 } }).map((d) => d._id).sort((x, y) => x - y);
                a.expect(got).toEqual(expectedGt19900);
                a.expect(ex1.executionStats.nReturned).toBe(expectedGt19900.length);
                a.expect(ex1.executionStats.totalDocsExamined).toBe(20000);
                a.expect(ex2.executionStats.totalDocsExamined).toBe(5664);

                const rng = col.find({ val: { $gte: 19950, $lte: 19955 } }).map((d) => d._id);
                a.expect(rng).toEqual([1500, 19950, 19951, 19952, 19953, 19954, 19955]);
                const exRng = col.explain({ val: { $gte: 19950, $lte: 19955 } });
                a.expect(exRng.executionStats.totalDocsExamined).toBe(5664);

                const paged = col.find({ val: { $gt: 19980 } }, { skip: 2, limit: 3 }).map((d) => d._id);
                a.expect(paged).toEqual([8500, 19981, 19982]);

                const sorted = col.find({ val: { $gt: 19996 } }, { sort: { _id: -1 } }).map((d) => d._id);
                a.expect(sorted).toEqual([19999, 19998, 19997, 8500, 7500, 6500]);

                const eq0 = col.find({ val: 0 }).map((d) => d._id);
                a.expect(eq0).toEqual([0, 5500]);

                const ltNeg = col.find({ val: { $lt: -1 } }).map((d) => d._id);
                a.expect(ltNeg).toEqual([9500, 10500]);

                col.updateOne({ _id: 10 }, { $set: { other: 999 } });
                a.expect(col.find({ val: { $eq: 10 } }).map((d) => d._id)).toEqual([10]);

                col.updateOne({ _id: 10 }, { $set: { val: 19999.5 } });
                const expAfterUpd = [10, 6500, 7500, 8500];
                a.expect(col.find({ val: { $gt: 19999 } }).map((d) => d._id)).toEqual(expAfterUpd);

                col.replaceOne({ _id: 10 }, { _id: 10, val: [20005], other: 1 });
                col.deleteOne({ _id: 6500 });
                col.insertOne({ _id: 20001, val: 20001, other: 1 });
                const expAfterMut = [10, 7500, 8500, 20001];
                a.expect(col.find({ val: { $gt: 19999 } }).map((d) => d._id).sort((x, y) => x - y)).toEqual(expAfterMut);
            } finally {
                db.close();
            }
        });

        t.it("admits columns on 2nd query, preserves on unrelated updates, and backs off during write bursts", (a) => {
            const db = new Database({ name: "t3b_admission" });
            try {
                const col = db.collection("c");
                const docs = [];
                for (let i = 0; i < 10000; i++)
                    docs.push({ _id: i, val: i, other: i & 3, extra: i * 2 });
                col.insertMany(docs);

                const eMulti1 = col.explain({ extra: { $gte: 19980, $lte: 19998 } });
                a.expect(eMulti1.executionStats.totalDocsExamined).toBe(10000);
                a.expect(eMulti1.executionStats.nReturned).toBe(10);
                const eMulti2 = col.explain({ extra: { $gte: 19980, $lte: 19998 } });
                a.expect(eMulti2.executionStats.totalDocsExamined).toBe(784);
                a.expect(eMulti2.executionStats.nReturned).toBe(10);

                const e1 = col.explain({ val: { $gt: 9990 } });
                a.expect(e1.executionStats.totalDocsExamined).toBe(10000);
                a.expect(e1.executionStats.nReturned).toBe(9);

                const e2 = col.explain({ val: { $gt: 9990 } });
                a.expect(e2.executionStats.totalDocsExamined).toBe(784);
                a.expect(e2.executionStats.nReturned).toBe(9);

                col.updateOne({ _id: 5 }, { $set: { other: 99 } });
                const eUnrel = col.explain({ val: { $gt: 9990 } });
                a.expect(eUnrel.executionStats.totalDocsExamined).toBe(784);

                col.updateOne({ _id: 0 }, { $set: { val: 20000 } });
                const eCool1 = col.explain({ val: { $gt: 9990 } });
                a.expect(eCool1.executionStats.totalDocsExamined).toBe(10000);
                a.expect(eCool1.executionStats.nReturned).toBe(10);

                for (let k = 1; k <= 7; k++) {
                    col.updateOne({ _id: k }, { $set: { val: 20000 + k } });
                    const eKeepExtra = col.explain({ extra: { $gte: 19980, $lte: 19998 } });
                    a.expect(eKeepExtra.executionStats.totalDocsExamined).toBe(784);
                    const eb = col.explain({ val: { $gt: 9990 } });
                    a.expect(eb.executionStats.totalDocsExamined).toBe(k === 3 ? 1808 : 10000);
                    a.expect(eb.executionStats.nReturned).toBe(10 + k);
                }

                let readmittedAt = -1;
                for (let r = 0; r < 12; r++) {
                    const er = col.explain({ val: { $gt: 9990 } });
                    a.expect(er.executionStats.nReturned).toBe(17);
                    if (er.executionStats.totalDocsExamined < 10000) {
                        readmittedAt = r;
                        break;
                    }
                }
                a.expect(readmittedAt).toBe(5);

                const coldSeen = col.explain({ other: { $eq: 99 } });
                a.expect(coldSeen.executionStats.totalDocsExamined).toBe(10000);
                col.insertOne({ _id: 10000, val: 25000, other: 0, extra: 20000 });
                const eOtherPostIns1 = col.explain({ other: { $eq: 99 } });
                a.expect(eOtherPostIns1.executionStats.totalDocsExamined).toBe(10001);
                const eOtherPostIns2 = col.explain({ other: { $eq: 99 } });
                a.expect(eOtherPostIns2.executionStats.totalDocsExamined).toBe(1024);

                const ePostIns1 = col.explain({ val: { $gt: 9990 } });
                a.expect(ePostIns1.executionStats.totalDocsExamined).toBe(10001);
                a.expect(ePostIns1.executionStats.nReturned).toBe(18);

                let postInsReadmittedAt = -1;
                for (let r = 0; r < 16; r++) {
                    const er = col.explain({ val: { $gt: 9990 } });
                    a.expect(er.executionStats.nReturned).toBe(18);
                    if (er.executionStats.totalDocsExamined < 10001) {
                        postInsReadmittedAt = r;
                        break;
                    }
                }
                a.expect(postInsReadmittedAt).toBe(8);

                const rotDb = new Database({ name: "t3b_evict_rot" });
                try {
                    const rotCol = rotDb.collection("r");
                    const rdocs = [];
                    for (let i = 0; i < 4096; i++) {
                        const d = { _id: i };
                        for (let cidx = 0; cidx < 17; cidx++)
                            d[`c${cidx}`] = i;
                        rdocs.push(d);
                    }
                    rotCol.insertMany(rdocs);
                    for (let cidx = 0; cidx < 17; cidx++) {
                        rotCol.explain({ [`c${cidx}`]: { $gt: 4090 } });
                        rotCol.explain({ [`c${cidx}`]: { $gt: 4090 } });
                    }
                    const eRot = rotCol.explain({ c0: { $gt: 4090 } });
                    a.expect(eRot.executionStats.totalDocsExamined).toBe(4096);
                    const eRot2 = rotCol.explain({ c0: { $gt: 4090 } });
                    a.expect(eRot2.executionStats.totalDocsExamined).toBe(1024);
                } finally {
                    rotDb.close();
                }

                const colDb = new Database({ name: "t3b_former_colliding_and_cap" });
                try {
                    const cc = colDb.collection("k");
                    const kdocs = [];
                    for (let i = 0; i < 4096; i++)
                        kdocs.push({ _id: i, c2: i, c10: i, f0: i, f1: i, f2: i, f3: i, f4: i, f5: i, f6: i, f7: i, f8: i });
                    cc.insertMany(kdocs);
                    a.expect(cc.explain({ c2: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(cc.explain({ c10: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(cc.explain({ c2: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(1024);
                    a.expect(cc.explain({ c10: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(1024);
                    a.expect(cc.explain({
                        f0: { $gt: 4090 }, f1: { $gt: 4090 }, f2: { $gt: 4090 }, f3: { $gt: 4090 },
                        f4: { $gt: 4090 }, f5: { $gt: 4090 }, f6: { $gt: 4090 }, f7: { $gt: 4090 },
                        f8: { $gte: 4090, $lte: 4095 },
                    }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(cc.explain({ f8: { $gte: 4090, $lte: 4095 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(cc.explain({ f8: { $gte: 4090, $lte: 4095 } }).executionStats.totalDocsExamined).toBe(1024);
                } finally {
                    colDb.close();
                }

                const pinDb = new Database({ name: "t3b_adm_expiry" });
                try {
                    const pc = pinDb.collection("p");
                    const pdocs = [];
                    for (let i = 0; i < 4096; i++) {
                        const d = { _id: i, b0: i, b1: i };
                        for (let j = 0; j < 31; j++)
                            d[`p${j}`] = i;
                        pdocs.push(d);
                    }
                    pc.insertMany(pdocs);
                    for (let j = 0; j < 31; j++) {
                        pc.explain({ [`p${j}`]: { $gt: 4090 } });
                        pc.explain({ [`p${j}`]: { $gt: 4090 } });
                        pc.updateOne({ _id: 0 }, { $set: { [`p${j}`]: 5000 + j } });
                    }
                    let admittedRound = -1;
                    for (let round = 0; round < 100; round++) {
                        const eb0 = pc.explain({ b0: { $gt: 4090 } }).executionStats.totalDocsExamined;
                        const eb1 = pc.explain({ b1: { $gt: 4090 } }).executionStats.totalDocsExamined;
                        if (eb0 === 1024 && eb1 === 1024) {
                            admittedRound = round;
                            break;
                        }
                    }
                    a.expect(admittedRound).toBe(19);
                } finally {
                    pinDb.close();
                }
            } finally {
                db.close();
            }
        });

        t.it("exercises Pass 3 eviction, cooldown=32 escalation, and dict-upgrade mut_streak preservation", async (a) => {
            const pass3Db = new Database({ name: "t3b_adm_pass3_and_cool32" });
            try {
                const p3 = pass3Db.collection("p3");
                const docs3 = [];
                for (let i = 0; i < 4096; i++) {
                    const d = { _id: i, z: i };
                    for (let j = 0; j < 32; j++)
                        d[`q${j}`] = i;
                    docs3.push(d);
                }
                p3.insertMany(docs3);
                for (let j = 0; j < 32; j++) {
                    p3.explain({ [`q${j}`]: { $gt: 4090 } });
                    p3.explain({ [`q${j}`]: { $gt: 4090 } });
                    p3.updateOne({ _id: 0 }, { $set: { [`q${j}`]: 5000 + j } });
                }
                for (let j = 0; j < 3; j++) {
                    for (let r = 0; r < 4; r++)
                        p3.explain({ [`q${j}`]: { $gt: 4090 } });
                    p3.updateOne({ _id: 1 }, { $set: { [`q${j}`]: 6000 + j } });
                }
                a.expect(p3.explain({ z: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                a.expect(p3.explain({ z: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(1024);
                for (let r = 0; r < 9; r++)
                    a.expect(p3.explain({ q0: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                a.expect(p3.explain({ q0: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);

                const esDb = new Database({ name: "t3b_cool32" });
                try {
                    const es = esDb.collection("es");
                    const ed = [];
                    for (let i = 0; i < 4096; i++)
                        ed.push({ _id: i, v: i, s: i === 5 ? "key000" : i });
                    es.insertMany(ed);
                    es.explain({ v: { $gt: 4090 } });
                    es.explain({ v: { $gt: 4090 } });
                    es.updateOne({ _id: 0 }, { $set: { v: 10000 } });
                    for (let r = 0; r < 3; r++)
                        a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);
                    es.updateOne({ _id: 1 }, { $set: { v: 10001 } });
                    for (let r = 0; r < 9; r++)
                        a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);
                    es.updateOne({ _id: 2 }, { $set: { v: 10002 } });
                    for (let r = 0; r < 9; r++)
                        a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);
                    es.updateOne({ _id: 3 }, { $set: { v: 10003 } });
                    for (let r = 0; r < 33; r++)
                        a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ v: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);

                    es.explain({ s: { $gt: 4090 } });
                    es.explain({ s: { $gt: 4090 } });
                    es.updateOne({ _id: 0 }, { $set: { s: 10000 } });
                    for (let r = 0; r < 3; r++)
                        a.expect(es.explain({ s: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ s: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);
                    const grpRows = await es.aggregate([{ $group: { _id: "$s", n: { $sum: 1 } } }]);
                    a.expect(grpRows.length).toBe(4096);
                    es.updateOne({ _id: 1 }, { $set: { s: 10001 } });
                    for (let r = 0; r < 9; r++)
                        a.expect(es.explain({ s: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(4096);
                    a.expect(es.explain({ s: { $gt: 4090 } }).executionStats.totalDocsExamined).toBe(2048);
                } finally {
                    esDb.close();
                }
            } finally {
                pass3Db.close();
            }
        });
    });

    c.fn("dict_group_and_rpn_tape", (t) => {
        t.it("matches exact results for dict-encoded $group, >256 dict overflow, consecutive $group, null/missing, and nested RPN", async (a) => {
            const db = new Database({ name: "t3b_group_rpn" });
            try {
                const col = db.collection("c");
                const cats = ["", "beta", "gamma", "delta", "a\0b"];
                const docs = [];
                const refCnt = {};
                const refSum = {};
                for (let i = 0; i < 18000; i++) {
                    const p = (i % 10) + 1;
                    const q = (i % 5) + 1;
                    const b = (i % 3) + 1;
                    let cat;
                    if (i === 50) cat = null;
                    else if (i === 51) cat = undefined;
                    else cat = cats[i % cats.length];
                    const key = cat === undefined || cat === null ? "__null__" : cat;
                    refCnt[key] = (refCnt[key] || 0) + 1;
                    const exprVal = (p * q + (p - b) * (q + b) + (p + q) * (b + 1));
                    refSum[key] = (refSum[key] || 0) + exprVal;
                    const doc = { _id: i, p, q, b, a: i % 10 === 0 ? [{ b: 1 }] : { b: 2 } };
                    if (cat !== undefined)
                        doc.cat = cat;
                    docs.push(doc);
                }
                col.insertMany(docs);

                const pipe = [
                    {
                        $group: {
                            _id: "$cat",
                            n: { $sum: 1 },
                            s: {
                                $sum: {
                                    $add: [
                                        { $multiply: ["$p", "$q"] },
                                        { $multiply: [{ $subtract: ["$p", "$b"] }, { $add: ["$q", "$b"] }] },
                                        { $multiply: [{ $add: ["$p", "$q"] }, { $add: ["$b", 1] }] },
                                    ],
                                },
                            },
                            nulAdd: { $sum: { $add: [null, 1] } },
                        },
                    },
                    { $sort: { _id: 1 } },
                ];
                const r1 = await col.aggregate(pipe);
                const r2 = await col.aggregate(pipe);
                a.expect(r2).toEqual(r1);
                a.expect(r1.length).toBe(6);
                for (const row of r1) {
                    const k = row._id === null ? "__null__" : row._id;
                    a.expect(row.n).toBe(refCnt[k]);
                    a.expect(row.s).toBe(refSum[k]);
                    a.expect(row.nulAdd).toBe(0);
                }

                const arrFail = await col.aggregate([
                    { $group: { _id: "$cat", s: { $sum: "$a.b" } } },
                ]);
                const arrSum = arrFail.reduce((acc, row) => acc + row.s, 0);
                a.expect(arrSum).toBe(16200 * 2);

                const twoGrp = await col.aggregate([
                    { $group: { _id: "$cat", n: { $sum: 1 } } },
                    { $group: { _id: null, groups: { $sum: 1 }, total: { $sum: "$n" } } },
                ]);
                a.expect(twoGrp.length).toBe(1);
                a.expect(twoGrp[0].groups).toBe(6);
                a.expect(twoGrp[0].total).toBe(18000);

                col.updateOne({ _id: 100 }, { $set: { p: "bad" } });
                let badCode = 0;
                try {
                    await col.aggregate(pipe);
                } catch (err) {
                    badCode = err.code;
                }
                a.expect(badCode).toBe(16554);

                const ovfCol = db.collection("ovf");
                const ovfDocs = [];
                for (let i = 0; i < 5000; i++)
                    ovfDocs.push({ _id: i, k: `k${i % 300}`, v: 1 });
                ovfCol.insertMany(ovfDocs);
                const o1 = await ovfCol.aggregate([{ $group: { _id: "$k", n: { $sum: "$v" } } }]);
                const o2 = await ovfCol.aggregate([{ $group: { _id: "$k", n: { $sum: "$v" } } }]);
                a.expect(o1.length).toBe(300);
                a.expect(o2.length).toBe(300);
                a.expect(o2.reduce((acc, x) => acc + x.n, 0)).toBe(5000);
            } finally {
                db.close();
            }
        });
    });

    c.fn("geometric_compile_growth", (t) => {
        t.it("handles index drop+create cycles, large $and, $in regexes, and 20-key $project cleanly", async (a) => {
            const db = new Database({ name: "t3c_grow" });
            try {
                const col = db.collection("c");
                const docs = [];
                for (let i = 0; i < 100; i++)
                    docs.push({ _id: i, a: i, b: i % 10, s: `v${i}` });
                col.insertMany(docs);
                for (let k = 0; k < 5; k++)
                    col.createIndex({ [`f${k}`]: 1 });
                col.dropIndex("f4_1");
                col.dropIndex("f3_1");
                col.dropIndex("f2_1");
                col.createIndex({ f2: 1 });
                col.createIndex({ f3: 1 });
                col.createIndex({ f4: 1 });
                col.createIndex({ f5: 1 });

                const ands = [];
                for (let k = 0; k < 20; k++)
                    ands.push({ a: { $gte: k } });
                a.expect(col.find({ $and: ands }).length).toBe(81);

                const res = [];
                for (let k = 0; k < 10; k++)
                    res.push(new RegExp(`^v${k}$`));
                a.expect(col.find({ s: { $in: res } }).length).toBe(10);

                const proj = {};
                for (let k = 0; k < 20; k++)
                    proj[`p${k}`] = { $add: ["$a", k] };
                const pr = await col.aggregate([{ $match: { _id: 5 } }, { $project: proj }]);
                a.expect(pr.length).toBe(1);
                for (let k = 0; k < 20; k++)
                    a.expect(pr[0][`p${k}`]).toBe(5 + k);
            } finally {
                db.close();
            }
        });
    });
});

m.run();
