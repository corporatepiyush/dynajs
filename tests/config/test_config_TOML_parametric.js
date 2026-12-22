// covers: contract dyna:config.TOML -- TOML in inline and [section] spellings, and TOML/INI/.env round-trips
import "../yaml/data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-toml-vectors-parametric-TOML");
const D = load("config/toml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

for (const form of ["inline", "sections"]) {
    t.test("TOML.parse of the " + form + " spelling", (a) => {
        for (const c of cases) {
            let got;
            try { got = TOML.parse(c[form]); } catch (e) { a.ok(false, e.message + " in " + JSON.stringify(c[form]).slice(0, 200)); continue; }
            a.ok(deepEqual(got, c.v), JSON.stringify(c[form]).slice(0, 200));
        }
    });
}

t.test("TOML.stringify then parse gives back the value", (a) => {
    for (const c of cases) a.ok(deepEqual(TOML.parse(TOML.stringify(c.v)), c.v), JSON.stringify(c.v).slice(0, 200));
});

t.test("TOML integers across the int64 range with bigint", (a) => {
    for (let b = 0n; b < 63n; b++) for (const v of [1n << b, -(1n << b)]) {
        const want = v <= 9007199254740991n && v >= -9007199254740991n ? Number(v) : v;
        a.eq(TOML.parse("k = " + v, { bigint: true }).k, want, String(v));
        a.eq(TOML.parse("k = 0x" + (v < 0n ? -v : v).toString(16), { bigint: true }).k, v < 0n ? (want < 0 ? -want : -v) : want, "hex " + v);
    }
    for (const bad of ["9223372036854775808", "-9223372036854775809", "01", "1__0", "_1", "1_"]) a.throws(() => TOML.parse("k = " + bad, { bigint: true }), SyntaxError, bad);
});

await t.run();
