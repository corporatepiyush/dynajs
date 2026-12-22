// covers: contract dyna:validate.isStrongPassword -- every predicate against strings labelled by construction
import "../semver/data_semver.js";
import "./data_validate.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:validate";
import * as S from "dyna:semver";

const t = suite("validate-vectors-parametric-isStrongPassword");
const D = load("validate/validate");

t.test("isStrongPassword: class minimums at, below and above each threshold", (a) => {
    const pool = { minLower: "abcxyz", minUpper: "ABCXYZ", minDigits: "019", minSymbols: "!@#-_ ~" };
    const keys = Object.keys(pool);
    for (let l = 0; l <= 3; l++) for (let u = 0; u <= 3; u++) for (let d = 0; d <= 3; d++) for (let s = 0; s <= 3; s++) {
        const counts = [l, u, d, s];
        if (l + u + d + s === 0) continue;
        const pw = counts.map((n, i) => pool[keys[i]].slice(0, n)).join("");
        const def = pw.length >= 8 && counts.every((n) => n >= 1);
        a.eq(V.isStrongPassword(pw), def, "default " + JSON.stringify(pw));
        for (const min of [0, 1, 2, 3]) {
            a.eq(V.isStrongPassword(pw, { minLength: 0, minLower: min, minUpper: 0, minDigits: 0, minSymbols: 0 }), l >= min, "minLower " + min + " " + pw);
            a.eq(V.isStrongPassword(pw, { minLength: 0, minLower: 0, minUpper: min, minDigits: 0, minSymbols: 0 }), u >= min, "minUpper " + min + " " + pw);
            a.eq(V.isStrongPassword(pw, { minLength: 0, minLower: 0, minUpper: 0, minDigits: min, minSymbols: 0 }), d >= min, "minDigits " + min + " " + pw);
            a.eq(V.isStrongPassword(pw, { minLength: 0, minLower: 0, minUpper: 0, minDigits: 0, minSymbols: min }), s >= min, "minSymbols " + min + " " + pw);
        }
        for (const n of [pw.length - 1, pw.length, pw.length + 1]) {
            if (n >= 0) a.eq(V.isStrongPassword(pw, { minLength: n, minLower: 0, minUpper: 0, minDigits: 0, minSymbols: 0 }), pw.length >= n, "minLength " + n);
        }
    }
});

await t.run();
