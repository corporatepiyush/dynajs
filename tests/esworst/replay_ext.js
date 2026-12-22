// Replays one extension method's saved calls; expected values come from the generator's reference.
import { load } from "../lib/memory.js";
import { sanScale } from "../lib/parametric.js";
import { decode, show } from "./ext_common.js";

// prep turns the decoded arguments into the ones passed; witness names a value the call must leave unchanged
export async function replayExt(t, file, label, call, only, { prep = (args) => args, witness = () => undefined } = {}) {
    await import("./data_ext_" + file + ".js");
    const list = load("esworst/ext_" + file).filter((c, i) => i % sanScale(1, 4) === 0 && c.m === only);
    t.test(label + only, (a) => {
        let bad = 0;
        for (const c of list) {
            const recv = decode(c.r), args = prep(decode(c.a)), held = witness(only, recv, args), before = show(held);
            let got;
            try { got = show(call(only, recv, args)); } catch (e) { got = "throw " + e.constructor.name; }
            const changed = show(held) !== before;
            if (got === c.e && !changed) a.ok(true);
            else if (++bad <= 2) a.ok(false, JSON.stringify(c.r) + " ." + only + "(" + JSON.stringify(c.a) + ") got " + got.slice(0, 200) + " want " + c.e.slice(0, 200) + (changed ? " INPUT CHANGED" : ""));
        }
    });
    await t.run();
}
