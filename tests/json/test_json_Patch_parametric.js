// covers: contract dyna:json.Patch -- Pointer and Patch against saved documents, NDJSON buffer and stream forms
import "./data_pointer.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-vectors-parametric-Patch");
const D = load("json/pointer");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("Patch.apply gives the vector result and never writes its input", (a) => {
    for (const [doc, ops, want] of part(D.patches)) {
        const before = JSON.stringify(doc);
        let got;
        try { got = Patch.apply(doc, ops); } catch (e) { a.ok(false, e.message + " " + JSON.stringify(ops)); continue; }
        a.ok(deepEqual(got, want), JSON.stringify(ops).slice(0, 200) + " on " + before.slice(0, 100));
        a.eq(JSON.stringify(doc), before, "input written");
    }
});

await t.run();
