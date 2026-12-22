// Runs one method's saved calls on the engine, so a change reruns only what it touches.
import { sanScale } from "../lib/parametric.js";
import { run } from "./model.js";
import * as F from "dyna:file";

export async function replay(t, family, only, expected = (c) => c.e) {
    const list = JSON.parse(F.readFile("tests/esworst/vectors/" + family + ".json", "utf8")).filter((c, i) => i % sanScale(1, 4) === 0 && c.m.join(".") === only);
    t.test(only + " matches the reference on " + list.length + " hostile calls", (a) => {
        for (const c of list) {
            const got = run(c);
            const want = expected(c);
            if (got === want) { a.ok(true); continue; }
            const { e, ...call } = c;
            a.ok(false, JSON.stringify(call) + "\n    got  " + got.slice(0, 300) + "\n    want " + want.slice(0, 300));
        }
    });
    await t.run();
}
