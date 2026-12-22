// covers: contract dyna:sqlite.*
// Each check pairs with a line of tests/types/sqlite/sqlite_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_sqlite_probe");
import * as sq from "dyna:sqlite";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
{
    const d = new sq.SQLite(":memory:");
    d.exec("create table t(a integer, b text, c real, d blob, e)"); d.exec("insert into t values (1,'x',1.5,x'0102',null)");
    const row = d.query("select * from t")[0];
    ok(kinds([row.a, row.b, row.c, row.d, row.e]) === "Number,String,Number,Uint8Array,null", "sqlite value kinds " + kinds([row.a, row.b, row.c, row.d, row.e]));
    ok(JSON.stringify(d.query("select 1 as a, 2 as a")) === '[{"a":2}]', "sqlite duplicate column keeps the last");
    d.close();
    const bg = new sq.SQLite(":memory:", { bigint: true }); bg.exec("create table t(a integer)"); bg.exec("insert into t values (9007199254740993)");
    ok(typeof bg.query("select a from t")[0].a === "bigint", "sqlite bigint option"); bg.close();
}
// xml
print("test_types_sqlite_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
