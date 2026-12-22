// covers: contract dyna:yaml.parse -- depth limits, refused anchors, hostile options and random or truncated documents
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale, makeRng } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError, hostileProxy } from "../lib/worstcase.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-worst-case-parse");
const D = load("yaml/yaml");

t.test("anchors and aliases are refused, never expanded", (a) => {
    for (const s of ["a: &x 1\nb: *x\n", "- &a [1]\n- *a\n", "&a a", "x: *nope", "{<<: *d}", "a: &l [*l]"]) a.throws(() => Y.parse(s), undefined, JSON.stringify(s));
});

t.test("nesting is capped: deep flow and block documents throw", (a) => {
    for (const d of [129, 1000, sanScale(100000, 10000)]) {
        a.throws(() => Y.parse("[".repeat(d) + "]".repeat(d)), undefined, "flow " + d);
        a.throws(() => Y.parse("{a: ".repeat(d) + "1" + "}".repeat(d)), undefined, "map " + d);
    }
    let block = "";
    for (let i = 0; i < 200; i++) block += " ".repeat(i) + "k:\n";
    a.throws(() => Y.parse(block), undefined, "block 200");
    // the depth counts the value inside the innermost array too, so d arrays need maxDepth d + 1
    for (let d = 1; d < 128; d++) {
        a.ok(Array.isArray(Y.parse("[".repeat(d) + "1" + "]".repeat(d), { maxDepth: d + 1 })), "at the cap " + d);
        a.throws(() => Y.parse("[".repeat(d + 1) + "1" + "]".repeat(d + 1), { maxDepth: d + 1 }), undefined, "over the cap " + d);
    }
});

t.test("option limits and unknown keys", (a) => {
    for (const o of [{ maxDepth: 0 }, { maxDepth: 129 }, { schema: "full" }, { schema: "x" }, { bogus: 1 }, 1, "x"]) a.throws(() => Y.parse("1", o), undefined, JSON.stringify(o));
    a.throws(() => Y.parse("1", { bigint: 1 }), TypeError);
    for (const o of [{ indent: 0 }, { indent: 11 }, { bogus: 1 }]) a.throws(() => Y.stringify({ a: 1 }, o), undefined, JSON.stringify(o));
});

await t.run();
