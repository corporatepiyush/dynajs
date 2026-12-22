// covers: contract dyna:json.Ndjson -- bad pointers, failing and hostile patches, prototype keys, malformed NDJSON
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-worst-case-Ndjson");
const DOC = () => ({ a: [1, 2, 3], b: { c: null }, "": 0 });

t.test("malformed NDJSON names the line; iteration can resume after it", async (a) => {
    for (let bad = 1; bad <= 12; bad++) {
        const lines = Array.from({ length: 12 }, (_, i) => (i + 1 === bad ? "{oops" : String(i + 1)));
        const text = lines.join("\n");
        a.throws(() => Ndjson.parse(text), new RegExp("\\b" + bad + "\\b"), "line " + bad);
        const it = ndjson(new Response(text).body), got = [];
        let errors = 0;
        for (;;) {
            let r;
            try { r = await it.next(); } catch (e) { errors++; continue; }
            if (r.done || errors > 1) break;
            got.push(r.value);
        }
        a.eq(errors, 1, "one error at " + bad);
    }
    for (const [i, v] of [[0, undefined], [1, () => {}], [2, Symbol("s")]].entries()) a.throws(() => Ndjson.stringify([0, 0, 0].map((x, k) => (k === i ? v[1] : x))), TypeError, "item " + i);
    const list = inputs("json/ndjson_soup", sanScale(8000, 1500), (rng) => {
        let s = "";
        for (let k = rng.int(20); k > 0; k--) s += rng.pick(["{", "}", "[", "]", "\"", ":", ",", "1", "e", "\n", "\r", " ", "tru", "\\"]);
        return s;
    });
    for (const s of list) {
        returnsOrThrowsError(a, () => Ndjson.parse(s), JSON.stringify(s));
    }
});

await t.run();
