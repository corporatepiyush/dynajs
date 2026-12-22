// Small generator helpers shared by the extension reference generators.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";
import { decode, show } from "./ext_common.js";

export function tools(seed) {
    const r = rng(seed);
    const pick = (a) => a[r.int(a.length)];
    const times = (n, f) => Array.from({ length: n }, (_, i) => f(i));
    return { r, pick, times, fn: (...n) => ({ $fn: pick(n) }) };
}

/** M: name -> [receiver(), args(receiver), reference(receiver, ...args)] */
export function emit(file, M, per = 250) {
    const out = [];
    for (const [name, [recv, args, ref]] of Object.entries(M)) {
        const seen = new Set();
        for (let tries = 0; seen.size < per && tries < per * 6; tries++) {
            const R = recv(), c = { m: name, r: R, a: args(decode(R)) };
            const k = JSON.stringify(c);
            if (seen.has(k)) continue;
            seen.add(k);
            c.e = show(ref(decode(c.r), ...decode(c.a)));
            out.push(c);
        }
    }
    put("esworst/ext_" + file, out);
}
