// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.any: a callback that removes what it was handed
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";

const t = suite("ext-array-any-callback-removal-worst-case");

t.test("an element removed from the array during its own call stays readable until the call returns", (a) => {
    for (let n = 1; n <= sanScale(64, 24); n++) {
        for (const remove of [(x) => (x.length = 0), (x) => x.splice(0, x.length), (x) => x.fill(null), (x) => x.pop()]) {
            const list = Array.from({ length: n }, (_, i) => ({ i, s: "element " + i }));
            let seen = 0;
            list.any((v) => {
                remove(list);
                if (v !== undefined && v !== null) seen += v.s === "element " + v.i ? 0 : 1;
                return v === undefined;
            });
            a.eq(seen, 0, "n " + n);
        }
    }
});

await t.run();
