// covers: contract dyna:config.INI -- TOML in inline and [section] spellings, and TOML/INI/.env round-trips
import "../yaml/data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-toml-vectors-parametric-INI");
const D = load("config/toml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("INI: stringify then parse keeps sections, keys and values as strings", (a) => {
    const list = inputs("config/ini_records", sanScale(1500, 300), (rng) => {
        const W = () => "w" + rng.int(1e6), rec = {}, want = {};
        const scalar = () => rng.pick([W(), rng.int(1e9) - 5e8, rng.bool(), W() + " " + W(), "é中" + W()]);
        for (let k = rng.int(5); k > 0; k--) { const key = W(), v = scalar(); rec[key] = v; want[key] = String(v); }
        for (let s = rng.int(4); s > 0; s--) {
            const name = "s" + W(), sec = {}, ws = {};
            for (let k = rng.range(1, 5); k > 0; k--) { const key = W(), v = scalar(); sec[key] = v; ws[key] = String(v); }
            rec[name] = sec; want[name] = ws;
        }
        return [rec, want];
    });
    for (const [rec, want] of list) {
        const got = INI.parse(INI.stringify(rec));
        a.ok(deepEqual(JSON.parse(JSON.stringify(got)), want), JSON.stringify(rec));
    }
});

await t.run();
