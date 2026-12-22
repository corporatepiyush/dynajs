// covers: contract dyna:config.FrontMatter -- TOML in inline and [section] spellings, and TOML/INI/.env round-trips
import "../yaml/data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-toml-vectors-parametric-FrontMatter");
const D = load("config/toml");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("FrontMatter.split: every fence and body", (a) => {
    for (const [fence, lang] of [["---", "yaml"], ["+++", "toml"]]) {
        for (const data of ["", "a: 1", "a = 1\nb = 2"]) for (const body of ["", "text", "# h\n\n--- not a fence", "é中\n"]) {
            const r = FrontMatter.split(fence + "\n" + data + (data ? "\n" : "") + fence + "\n" + body);
            a.eq(r.lang, lang, fence);
            a.eq(r.data.replace(/\n$/, ""), data);
            a.eq(r.body, body);
        }
    }
    for (const s of ["", "plain", "x\n---\na\n---\n", " ---\na\n---\n"]) {
        const r = FrontMatter.split(s);
        a.eq(r.data, null, JSON.stringify(s)); a.eq(r.lang, null); a.eq(r.body, s);
    }
});

await t.run();
