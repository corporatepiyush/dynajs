// covers: integration c:src/dyna-arg.c -- dyna:docdb.Database collections: operators refused or harmless
import { suite } from "../lib/kit.js";
import { Database, ObjectId } from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-operators-worst-case");
const fresh = () => { const db = new Database({ name: "w" }); return [db, db.createCollection("d")]; };

t.test("unknown operators and malformed filters or updates are refused and change nothing", (a) => {
    const [db, c] = fresh();
    c.insertOne({ _id: 1, a: 1 });
    for (const q of [{ $nope: 1 }, { a: { $nope: 1 } }, { $and: [] }, { $or: 1 }, { a: { $in: 1 } }]) a.throws(() => c.find(q), undefined, JSON.stringify(q));
    for (const u of [{}, { a: 2 }, { $nope: { a: 1 } }, { $inc: { a: "x" } }, { $set: { _id: 2 } }, { $set: { a: 1 }, $unset: { a: "" } }]) a.throws(() => c.updateOne({ _id: 1 }, u), undefined, JSON.stringify(u));
    a.deep(c.find({}), [{ _id: 1, a: 1 }]);
    db.close();
});

await t.run();
