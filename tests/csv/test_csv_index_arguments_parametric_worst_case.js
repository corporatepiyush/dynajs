// covers: dyna:csv.index
import { suite } from "../lib/kit.js";
import * as C from "dyna:csv";

const t = suite("csv-index-arguments-worst-case");

t.test("a wrong argument type is a TypeError", (a) => {
    for (const bad of [undefined, null, 1, {}, []]) a.throws(() => C.index(bad), TypeError, String(typeof bad));
});

t.test("unknown option keys are a TypeError", (a) => {
    a.throws(() => C.index("a", { bogus: 1 }), TypeError);
});

await t.run();
