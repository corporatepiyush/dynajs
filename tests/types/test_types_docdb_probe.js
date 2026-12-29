// covers: contract dyna:docdb.*
// Each check pairs with a line of tests/types/docdb/docdb_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_docdb_probe");
import * as db from "dyna:docdb";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
ok("dispose" in db.ChangeStream.prototype && "close" in db.ChangeStream.prototype && "closed" in db.ChangeStream.prototype && Symbol.dispose in db.ChangeStream.prototype && Symbol.asyncDispose in db.ChangeStream.prototype, "ChangeStream implements DynResource");
// docdb
const d = new db.Database({ name: "p" }); const c = d.collection("c"); c.insertOne({ tags: [1, 2], k: 10 });
await throws("$literal function", () => c.aggregate([{ $project: { l: { $literal: () => 1 } } }]), TypeError);
await throws("$literal symbol", () => c.aggregate([{ $project: { l: { $literal: Symbol("s") } } }]), TypeError);
ok((await c.aggregate([{ $project: { _id: 0, l: { $literal: { a: [1, "x", null, new Date(0), 5n] } } } }])).length === 1, "$literal object ok");
ok(JSON.stringify((await c.aggregate([{ $project: { _id: 0, m: { $map: { input: "$tags", as: "t", in: { $add: ["$$t", "$k"] } } } } }]))[0].m) === "[11,12]", "$map in sees root field");
// posix BufferSource
print("test_types_docdb_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
