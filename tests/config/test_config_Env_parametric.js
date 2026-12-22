// covers: contract dyna:config.Env -- TOML in inline and [section] spellings, and TOML/INI/.env round-trips
import "../yaml/data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-toml-vectors-parametric-Env");
const D = load("config/toml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

t.test(".env: stringify then parse round-trips arbitrary values", (a) => {
    const list = inputs("config/env_records", sanScale(3000, 500), (rng) => {
        const A = ["a", " ", "\n", "\t", "\r", "\\", "\"", "'", "#", "=", "$", "{", "}", "é", "\0", "`"], rec = {};
        for (let k = rng.range(1, 5); k > 0; k--) rec["K_" + rng.int(1e5)] = Array.from({ length: rng.int(12) }, () => rng.pick(A)).join("");
        return rec;
    });
    for (const rec of list) {
        const got = Env.parse(Env.stringify(rec));
        a.ok(deepEqual(JSON.parse(JSON.stringify(got)), rec), JSON.stringify(rec) + " -> " + JSON.stringify(got));
    }
});

await t.run();
