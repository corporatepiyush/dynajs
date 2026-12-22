// covers: contract dyna:yaml.parse -- JSON spellings as YAML 1.2 flow documents
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-parse-json-flow-parametric");
const D = load("yaml/yaml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

const attempt = (a, text, want, msg) => {
    let got;
    try { got = Y.parse(text); } catch (e) { return a.ok(false, msg + ": " + e.message); }
    return a.ok(deepEqual(got, want), msg + " " + JSON.stringify(text).slice(0, 160));
};

t.test("an indented multi-line JSON document parses to the same value", (a) => {
    for (const c of cases) attempt(a, c.pretty, c.v, "indented");
});

await t.run();
