// covers: contract c:src/builtins/builtin-array.c c:src/modules/ml/ml-grid-search.c -- throwing getters propagate instead of being swallowed
// A property read that throws must reach the caller, never be read as "absent" with the exception left pending.
import { suite } from "../lib/kit.js";
import { gridSearch } from "dyna:ml";

const t = suite("throwing_getter_propagates");
const thrown = (fn) => { try { fn(); return "no throw"; } catch (e) { return e.message; } };
const boom = (name) => ({ get [name]() { throw new Error("boom " + name); } });

t.test("array transducer throwing getters propagate", (a) => {
    a.eq(thrown(() => [1, 2].into(boom("@@transducer/step"), (s) => s)), "boom @@transducer/step",
        "into: a throwing @@transducer/step getter on the accumulator propagates");
    for (const acc of [undefined, null, 5])
        a.eq(thrown(() => [1].into(acc, (s) => s)), "into: cannot create a transformer for this accumulator",
            "into: " + String(acc) + " is refused as an accumulator");
    const stops = () => ({
        "@@transducer/init": () => 0,
        "@@transducer/step": () => boom("@@transducer/reduced"),
        "@@transducer/result": (x) => x,
    });
    a.eq(thrown(() => [1, 2].into([], stops)), "boom @@transducer/reduced", "into reduced getter");
    a.eq(thrown(() => [1, 2].transduce(stops, (x) => x, 0)), "boom @@transducer/reduced", "transduce reduced getter");
    a.eq(thrown(() => [1, 2].reduceBy(() => boom("@@transducer/reduced"), 0, (x) => "k" + x)), "boom @@transducer/reduced", "reduceBy reduced getter");
});

t.test("gridSearch throwing close getter rejects the search", async (a) => {
    class Estimator {
        fit() { }
        predict(X) { return X.map(() => 0); }
        get close() { throw new Error("boom close"); }
    }
    let got = "no throw";
    try {
        await gridSearch(() => new Estimator(), [[0], [1], [2], [3]], [0, 0, 0, 0], { a: [1] }, { k: 2, seed: 1 });
    } catch (e) {
        got = e.message;
    }
    a.eq(got, "boom close");
});

await t.run();
