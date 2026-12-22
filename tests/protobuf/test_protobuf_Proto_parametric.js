// covers: contract dyna:protobuf.Proto -- random descriptors: encode and decode against a wire-format reference
import "./data_protobuf.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { Proto } from "dyna:protobuf";

const t = suite("protobuf-vectors-parametric-Proto");
const D = load("protobuf/protobuf");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);
const BIG = ["int64", "uint64", "sint64", "fixed64", "sfixed64"];
const one = (f, v) => (BIG.includes(f.type) ? Number(v) : f.type === "bytes" ? unb64(v) : f.type === "message" ? revive(v, f.message) : ["string", "bool", "float", "double"].includes(f.type) ? v : Number(v));
function revive(value, schema) {
    const out = {};
    for (const f of schema.fields) if (f.name in value) out[f.name] = f.repeated ? value[f.name].map((v) => one(f, v)) : one(f, value[f.name]);
    return out;
}
// the decoded message must hold every field that was set; how absent fields show is not documented
function holds(got, want, schema) {
    for (const f of schema.fields) {
        if (!(f.name in want)) continue;
        const eq = (g, w) => (f.type === "message" ? holds(g, w, f.message) : BIG.includes(f.type) ? BigInt(g) === BigInt(w) : f.type === "bytes" ? sameBytes(g, w) : Object.is(g, w));
        const g = got?.[f.name], w = want[f.name];
        if (f.repeated ? !(g?.length === w.length && w.every((x, i) => eq(g[i], x))) : !eq(g, w)) return false;
    }
    return true;
}

t.test("decode reads the reference wire bytes, in field order or not", (a) => {
    for (const [i, c] of cases.entries()) {
        const want = revive(c.value, c.schema);
        for (const wire of [c.wire, c.sorted]) {
            try { a.ok(holds(Proto.decode(unb64(wire), c.schema), want, c.schema), "#" + i + " " + JSON.stringify(c.schema).slice(0, 200)); }
            catch (e) { a.ok(false, "#" + i + " " + e.message); }
        }
    }
});

t.test("encode writes the reference bytes and round-trips", (a) => {
    for (const [i, c] of cases.entries()) {
        const want = revive(c.value, c.schema);
        try {
            const out = Proto.encode(want, c.schema);
            a.ok(sameBytes(out, unb64(c.wire)) || sameBytes(out, unb64(c.sorted)), "bytes #" + i + " " + JSON.stringify(c.schema).slice(0, 200));
            a.ok(holds(Proto.decode(out, c.schema), want, c.schema), "round-trip #" + i);
        } catch (e) { a.ok(false, "#" + i + " " + e.message); }
    }
});

await t.run();
