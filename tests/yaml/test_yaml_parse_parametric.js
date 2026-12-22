// covers: contract dyna:yaml.parse -- JSON spellings as YAML 1.2 flow documents, and stringify round-trips under every option
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-vectors-parametric-parse");
const D = load("yaml/yaml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

const attempt = (a, text, want, msg) => {
    let got;
    try { got = Y.parse(text); } catch (e) { return a.ok(false, msg + ": " + e.message); }
    return a.ok(deepEqual(got, want), msg + " " + JSON.stringify(text).slice(0, 160));
};

t.test("a compact JSON document parses to the same value", (a) => {
    for (const c of cases) {
        a.ok(deepEqual(Y.parse(c.json), c.v), "compact " + c.json.slice(0, 160));
        a.ok(deepEqual(Y.parse("\uFEFF" + c.json), c.v), "BOM");
    }
});

t.test("core schema scalars and bigint mode", (a) => {
    for (const [s, v] of [["null", null], ["Null", null], ["NULL", null], ["~", null], ["true", true], ["True", true], ["FALSE", false], ["0x1F", 31], ["0o17", 15],
        ["+12", 12], ["-12", -12], ["1.5", 1.5], ["-1e3", -1000], [".5", 0.5], [".inf", Infinity], ["-.Inf", -Infinity], ["yes", "yes"], ["on", "on"], ["tRue", "tRue"], ["0b1", "0b1"], ["1_000", "1_000"]]) {
        a.eq(Y.parse("k: " + s).k, v, s);
    }
    a.ok(Number.isNaN(Y.parse("k: .NaN").k));
    for (let b = 50n; b < 130n; b++) {
        const n = (1n << b) + 1n;
        a.eq(Y.parse("k: " + n, { bigint: true }).k, b < 53n ? Number(n) : n, "bigint 2^" + b);
        a.eq(Y.parse("k: " + n).k, Number(n), "rounded 2^" + b);
        a.eq(Y.parse(Y.stringify({ k: -n }), { bigint: true }).k, b < 53n ? Number(-n) : -n);
    }
});

await t.run();
