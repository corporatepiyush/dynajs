// covers: dyna:csv.parseDataFrame
import { suite } from "../lib/kit.js";
import { nonStrings } from "../lib/worstcase.js";
import * as C from "dyna:csv";

const t = suite("csv-parse-data-frame-arguments-worst-case");

t.test("a wrong argument type is a TypeError", (a) => {
    for (const bad of nonStrings()) a.throws(() => C.parseDataFrame(bad), TypeError, String(typeof bad));
});

t.test("unknown option keys are a TypeError", (a) => {
    a.throws(() => C.parseDataFrame("a\n1", { bogus: 1 }), TypeError);
});

await t.run();
