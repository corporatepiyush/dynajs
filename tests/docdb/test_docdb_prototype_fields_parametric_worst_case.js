// covers: integration c:src/dyna-arg.c -- dyna:docdb.Database collections: prototype fields refused or harmless
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import { Database, ObjectId } from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-prototype-fields-worst-case");
const fresh = () => { const db = new Database({ name: "w" }); return [db, db.createCollection("d")]; };

t.test("prototype-named fields are plain data; random documents and filters never crash", (a) => {
    const [db, c] = fresh();
    returnsOrThrowsError(a, () => c.insertOne(JSON.parse('{"__proto__":{"polluted":1},"constructor":1}')), "proto doc");
    returnsOrThrowsError(a, () => c.find(JSON.parse('{"__proto__.polluted":1}')), "proto filter");
    a.eq(({}).polluted, undefined);
    const list = inputs("docdb/documents", sanScale(4000, 700), (rng) => {
        const K = ["a", "$set", "$gt", "", "a.b", "a.0", "$", "_id", "\0"], V = [1, "x", null, [], {}, NaN, 1n << 62n, -0, new Date(NaN), "("];
        const rand = (d) => (d > 2 || rng.int(3) === 0 ? rng.pick(V) : Object.fromEntries(Array.from({ length: rng.int(3) }, () => [rng.pick(K), rand(d + 1)])));
        return [rand(0), rand(0), rand(0)];
    });
    for (const [x, y, u] of list) {
        returnsOrThrowsError(a, () => c.insertOne(x), "insert");
        returnsOrThrowsError(a, () => c.find(y, { limit: 3 }), "find " + Object.keys(Object(y)).join());
        returnsOrThrowsError(a, () => c.updateOne(y, u), "update");
    }
    let deep = {};
    for (let i = 0; i < sanScale(100000, 10000); i++) deep = { d: deep };
    returnsOrThrowsError(a, () => c.insertOne(deep), "deep document");
    db.close();
});

await t.run();
