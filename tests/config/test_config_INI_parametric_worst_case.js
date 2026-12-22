// covers: contract dyna:config.INI -- malformed and hostile TOML, INI and .env input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-worst-case-INI");

t.test("INI.stringify and Env refuse what they cannot hold", (a) => {
    for (const v of [{ a: null }, { a: undefined }, { a: 1n }, { a: [1] }, { a() {} }, { a: new Map() }, { s: { t: { u: 1 } } }]) a.throws(() => INI.stringify(v), TypeError, Object.keys(v)[0]);
    for (const v of [{ a: 1 }, { a: null }, { a: {} }]) a.throws(() => Env.stringify(v), TypeError, String(v.a));
});

await t.run();
