// covers: contract dyna:schema.Schema -- compile and validate against saved verdicts of a 2020-12 reference
import "./data_schema.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Schema } from "dyna:schema";

const t = suite("schema-vectors-parametric-Schema");
const D = load("schema/schema");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);
// one test per keyword, so a single unsupported keyword cannot hide the rest
const groups = new Map();
for (const c of cases) {
    const keys = typeof c.s === "object" ? Object.keys(c.s).sort() : ["boolean"];
    const name = c.s.$defs ? "$ref" : keys[0] ?? "empty";
    if (!groups.has(name)) groups.set(name, []);
    groups.get(name).push(c);
}

for (const [name, list] of groups) {
    t.test("schemas led by " + name + ": compiled, one-shot and JSON-text forms agree with the reference", (a) => {
        for (const c of list) {
            let compiled;
            try { compiled = Schema.compile(c.s); } catch (e) { a.ok(false, "compile " + JSON.stringify(c.s) + " " + e.message); continue; }
            const fromText = Schema.compile(JSON.stringify(c.s));
            for (const [i, inst] of c.inst.entries()) {
                const want = c.ok[i] === "1", r = compiled.validate(inst), m = JSON.stringify(c.s) + " on " + JSON.stringify(inst);
                a.eq(r.valid, want, m);
                a.eq(r.errors.length === 0, r.valid, "errors present exactly when invalid: " + m);
                for (const e of r.errors) if (typeof e.path !== "string" || typeof e.keyword !== "string" || typeof e.message !== "string") a.ok(false, "error shape " + m);
                if (i < 3) { a.eq(fromText.validate(inst).valid, want, "text " + m); a.eq(Schema.validate(c.s, inst).valid, want, "one-shot " + m); a.eq(Schema.compile(compiled).validate(inst).valid, want); }
            }
        }
    });
}

await t.run();
