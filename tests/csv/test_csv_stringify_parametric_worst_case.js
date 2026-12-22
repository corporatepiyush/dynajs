// covers: contract dyna:csv.stringify -- malformed text, hostile options and rows, limits of dyna:csv
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, hostileProxy, returnsOrThrowsError, sharedView } from "../lib/worstcase.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-worst-case-stringify");
const tmp = F.makeTempDir("dyna-param-csv-wc-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("stringify refuses mixed row forms and hostile cells without corrupting state", (a) => {
    a.throws(() => C.stringify([["a"], { a: 1 }]), undefined, "array then record");
    a.throws(() => C.stringify([{ a: 1 }, ["a"]]), undefined, "record then array");
    a.throws(() => C.stringify([[Symbol("x")]]), TypeError, "symbol cell");
    const marker = new Error("marker");
    for (const rows of [[[throwingCoercer(marker)]], [{ get a() { throw marker; } }], hostileProxy(marker, [])]) {
        let caught;
        try { C.stringify(rows); } catch (e) { caught = e; }
        a.ok(caught === marker || caught instanceof TypeError || caught === undefined, "got " + String(caught));
    }
    const rows = [["a"], ["b"]];
    Object.defineProperty(rows[0], 0, { get() { rows.length = 1; return "a"; } });
    returnsOrThrowsError(a, () => C.stringify(rows), "rows shrink mid-walk");
    a.eq(C.stringify([["ok"]]), "ok\n");
});

await t.run();
