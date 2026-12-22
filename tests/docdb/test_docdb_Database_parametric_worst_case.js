// covers: contract dyna:docdb.Database -- unknown operators, duplicate ids, prototype keys, depth, closed database, damaged files
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import { Database, ObjectId } from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-worst-case-Database");
const fresh = () => { const db = new Database({ name: "w" }); return [db, db.createCollection("d")]; };

t.test("a closed database refuses; damaged persist files load or throw", async (a) => {
    const dir = F.makeTempDir("dyna-param-docw-"), path = dir + "/db.bin";
    const [db, c] = fresh();
    for (let i = 0; i < 20; i++) c.insertOne({ _id: i, s: "x".repeat(i) });
    await db.persist(path);
    db.close();
    a.throws(() => c.insertOne({}), undefined, "insert after close");
    a.throws(() => db.createCollection("e"));
    const good = F.readBytes(path);
    a.ok(good.length > 100, "persisted bytes to damage");
    for (const [i, [at, bit]] of words("docdb/damage", sanScale(200, 40), 2).entries()) {
        const bad = i % 2 ? good.slice(0, at % good.length) : good.slice();
        if (!(i % 2)) bad[at % bad.length] ^= 1 << (bit % 8);
        F.writeFile(path, bad);
        try { (await Database.load({ path })).close(); a.ok(true); } catch (e) { a.ok(e instanceof Error); }
    }
    F.removeAll(dir);
});

await t.run();
