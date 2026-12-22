// covers: contract dyna:docdb.Database -- filters, updates and deletes against a MongoDB-semantics reference, with and without indexes
import "./data_docdb.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Database } from "dyna:docdb";

const t = suite("docdb-vectors-parametric-Database");
const D = load("docdb/docdb");
const all = (c) => c.find({}).sort((x, y) => x._id - y._id);

for (const indexed of [false, true]) {
    t.test("find and countDocuments " + (indexed ? "with indexes on a, b, c" : "by scan"), (a) => {
        const db = new Database({ name: "p" }), c = db.createCollection("d");
        c.insertMany(D.docs);
        if (indexed) for (const f of ["a", "b", "c"]) c.createIndex({ [f]: 1 });
        for (const [i, x] of D.finds.filter((_, k) => k % sanScale(1, 4) === 0).entries()) {
            try {
                const ids = c.find(x.q).map((d) => d._id).sort((p, q) => p - q);
                a.ok(deepEqual(ids, x.ids), "#" + i + " " + JSON.stringify(x.q) + " got " + ids.length + " want " + x.ids.length);
                a.eq(c.countDocuments(x.q), x.ids.length, "count " + JSON.stringify(x.q));
            } catch (e) { a.ok(false, JSON.stringify(x.q) + " " + e.message); }
        }
        db.close();
    });
}

t.test("update and delete histories: counts and resulting documents", (a) => {
    for (const [n, run] of D.runs.slice(0, sanScale(D.runs.length, 30)).entries()) {
        const db = new Database({ name: "p" }), c = db.createCollection("d");
        c.insertMany(run.start);
        if (run.index) c.createIndex({ a: 1 });
        for (const [i, s] of run.steps.entries()) {
            const [kind, q] = s, state = s.at(-1), m = "run " + n + " step " + i + " " + JSON.stringify(s.slice(0, -1)).slice(0, 200);
            try {
                if (kind === "insertOne") c.insertOne(q);
                else if (kind.startsWith("delete")) a.eq(c[kind](q).deletedCount, s[2], m);
                else {
                    const res = c[kind](q, s[2]);
                    a.eq(res.matchedCount, s[3], "matched " + m);
                    a.eq(res.modifiedCount, s[4], "modified " + m);
                }
                if (!a.ok(deepEqual(all(c), state), "documents " + m)) break;
            } catch (e) { a.ok(false, m + " " + e.message); break; }
        }
        db.close();
    }
});

await t.run();
