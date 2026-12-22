// covers: integration c:src/builtins/builtin-iterator.c -- Iterator helpers and Iterator statics of this engine against
import { suite } from "../lib/kit.js";

const t = suite("ext-iterator-parametric-extra");
t.test("scan, cycle, tap and tee", (a) => {
    for (let n = 0; n < 40; n++) {
        const src = Array.from({ length: n }, (_, i) => (i * 7) % 11);
        const acc = src.values().scan((x, y) => x + y, 100).toArray();
        a.eq(acc.length === 0 ? 100 : acc.at(-1), src.reduce((x, y) => x + y, 100), "scan ends at the reduction, n=" + n);
        a.deep(src.values().cycle().take(n * 3).toArray(), n ? [...src, ...src, ...src] : [], "cycle " + n);
        const seen = [];
        a.deep(src.values().tap((v, i) => seen.push([i, v])).toArray(), src);
        a.deep(seen, src.map((v, i) => [i, v]));
        for (const branches of [undefined, 1, 3]) {
            const made = src.values().tee(branches);
            a.eq(made.length, branches ?? 2);
            for (const it of made.reverse()) a.deep(it.toArray(), src, "tee " + n);
        }
    }
});

await t.run();
