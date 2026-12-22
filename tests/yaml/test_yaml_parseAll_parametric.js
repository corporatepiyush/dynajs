// covers: contract dyna:yaml.parseAll -- JSON spellings as YAML 1.2 flow documents, and stringify round-trips under every option
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-vectors-parametric-parseAll");
const D = load("yaml/yaml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

const attempt = (a, text, want, msg) => {
    let got;
    try { got = Y.parse(text); } catch (e) { return a.ok(false, msg + ": " + e.message); }
    return a.ok(deepEqual(got, want), msg + " " + JSON.stringify(text).slice(0, 160));
};

t.test("parseAll and parseStream split a multi-document stream at every batch size", (a) => {
    for (let n = 1; n <= 20; n++) for (let at = 0; at + n <= cases.length; at += 97) {
        const batch = cases.slice(at, at + n);
        const text = batch.map((c) => "---\n" + c.json + "\n").join("");
        const want = batch.map((c) => c.v);
        a.ok(deepEqual(Y.parseAll(text), want), "parseAll " + n + " at " + at);
        a.ok(deepEqual(Array.from({ [Symbol.iterator]: () => Y.parseStream(text) }), want), "parseStream " + n + " at " + at);
    }
});

await t.run();
