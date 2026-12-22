// covers: integration c:src/dyna-arg.c -- dyna:docdb.Database collections: unique index refused or harmless
import { suite } from "../lib/kit.js";
import { Database, ObjectId } from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-unique-index-worst-case");
const fresh = () => { const db = new Database({ name: "w" }); return [db, db.createCollection("d")]; };

t.test("duplicate _id and unique index violations", (a) => {
    const [db, c] = fresh();
    c.insertOne({ _id: 1, u: 1 });
    a.throws(() => c.insertOne({ _id: 1 }));
    c.createIndex({ u: 1 }, { unique: true });
    a.throws(() => c.insertOne({ _id: 2, u: 1 }));
    c.insertOne({ _id: 3, u: 3 });
    a.throws(() => c.updateOne({ _id: 3 }, { $set: { u: 1 } }));
    a.eq(c.countDocuments({ u: 3 }), 1, "failed update left the old value");
    db.close();
});

await t.run();
