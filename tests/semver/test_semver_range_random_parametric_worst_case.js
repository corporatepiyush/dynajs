// covers: dyna:semver.Range
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import * as V from "dyna:semver";

const t = suite("semver-range-random-worst-case");

t.test("random strings over the grammar's alphabet never escape as anything but Error", (a) => {
    for (const s of inputs("semver/soup", sanScale(20000, 3000), (rng) => {
        const A = "0123456789..--++ <>=~^|xX*vV=abc\t\0";
        let s = "";
        for (let n = rng.int(24); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) returnsOrThrowsError(a, () => new V.Range(s).test("1.2.3"), JSON.stringify(s));
    a.ok(true);
});

await t.run();
