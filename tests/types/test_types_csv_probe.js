// covers: contract dyna:csv.*
// Each check pairs with a line of tests/types/csv/csv_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_csv_probe");
import * as csv from "dyna:csv";
import * as file from "dyna:file";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const te = new TextEncoder();
{
    ok(csv.stringify([[1, "a", true, null, undefined, 2n]]) === "1,a,true,null,,2\n", "csv positional scalars");
    ok(csv.stringify([{ a: 1, b: "x", c: true, d: null, e: undefined, f: 3n }]) === "a,b,c,d,e,f\n1,x,true,null,,3\n", "csv record scalars");
    await throws("csv stringify string", () => csv.stringify("x"), TypeError);
    await throws("csv stringify symbol", () => csv.stringify([{ a: Symbol("s") }]), TypeError);
    await throws("csv mixed forms", () => csv.stringify([["a"], { a: 1 }]), TypeError);
    const dir = file.makeTempDir("types3csv");
    try {
        const cf = new csv.CSVFile(new file.Path(dir + "/a.csv")); cf.create({ headers: ["a", "b"] });
        ok(cf.addRow({ rows: [{ a: 1, b: true }, { a: null, b: undefined }, { a: 2n, b: "x" }] }).added === 3 && cf.addRow({ rows: [[1, "x", false, null]] }).added === 1 && cf.addRow([5, "y", undefined]).added === 1, "csv addRow scalars");
        await throws("csv addRow symbol", () => cf.addRow({ rows: [{ a: Symbol("s") }] }), TypeError);
    } finally { file.removeAll(dir); }
    const bytes = te.encode("a,b\n1,2\n");
    for (const [l, v] of [["string", "a,b\n1,2\n"], ["Uint8Array", bytes], ["DataView", new DataView(bytes.buffer.slice(0))], ["Int8Array", new Int8Array(bytes.buffer.slice(0))], ["Uint16Array", new Uint16Array(2)], ["ArrayBuffer", bytes.buffer.slice(0)], ["SharedArrayBuffer", (() => { const s = new SharedArrayBuffer(8); new Uint8Array(s).set(bytes.subarray(0, 8)); return s; })()]]) { let o = false; try { csv.index(v); o = true; } catch (e) {} ok(o, "csv.index accepts " + l); }
    for (const [l, v] of [["number", 5], ["Array", [1]]]) await throws("csv.index " + l, () => csv.index(v), TypeError);
}
// asn1
print("test_types_csv_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
