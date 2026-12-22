// covers: contract dyna:yaml.stringify -- JSON spellings as YAML 1.2 flow documents, and stringify round-trips under every option
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-vectors-parametric-stringify");
const D = load("yaml/yaml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

const attempt = (a, text, want, msg) => {
    let got;
    try { got = Y.parse(text); } catch (e) { return a.ok(false, msg + ": " + e.message); }
    return a.ok(deepEqual(got, want), msg + " " + JSON.stringify(text).slice(0, 160));
};

for (const [name, opts] of [["defaults", undefined], ["indent 1", { indent: 1 }], ["indent 10", { indent: 10 }], ["width 4", { width: 4 }],
    ["width 30", { width: 30 }], ["sortKeys", { sortKeys: true }], ["flow", { flow: true }], ["flow width 8", { flow: true, width: 8, sortKeys: true }]]) {
    t.test("stringify then parse round-trips: " + name, (a) => {
        for (const c of cases.filter((x) => !x.json.includes("<<"))) {
            const text = Y.stringify(c.v, opts);
            let got;
            try { got = Y.parse(text); } catch (e) { a.ok(false, e.message + " parsing " + JSON.stringify(text).slice(0, 160)); continue; }
            a.ok(deepEqual(got, c.v), "value " + c.json.slice(0, 100) + " text " + JSON.stringify(text).slice(0, 100));
        }
    });
}

t.test("strings and keys that look like a merge key round-trip", (a) => {
    for (const v of ["<<", { "<<": 1 }, ["<<"], { k: "<<" }, ["- <<: x"], { "<<": { "<<": "<<" } }]) attempt(a, Y.stringify(v), v, JSON.stringify(v));
});

await t.run();
