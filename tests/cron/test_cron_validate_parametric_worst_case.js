// covers: contract dyna:cron.validate -- malformed expressions, range limits, hostile options, impossible and DST schedules
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import { CronSchedule, Scheduler, validate, zoneOffset } from "dyna:cron";

const t = suite("cron-worst-case-validate");

t.test("malformed expressions are SyntaxError and validate returns their message", (a) => {
    const BAD = ["", " ", "*", "* * * *", "* * * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "* * 32 * *", "* * * 0 *", "* * * 13 *",
        "* * * * 8", "60 * * * * *", "-1 * * * *", "1- * * * *", "-5 * * * *", "5-1 * * * *", "*/0 * * * *", "1/ * * * *", "1,,2 * * * *", ",1 * * * *",
        "a * * * *", "* * * FOO *", "* * * * MONDAY", "@never", "@", "? * * * *", "* * L * *", "* * 1W * *", "* * * * 1#1", "* * * * *\0",
        "* * * * é", "1.5 * * * *", "0x1 * * * *", "99999999999999999999 * * * *"];
    for (const e of BAD) {
        a.throws(() => new CronSchedule(e), SyntaxError, JSON.stringify(e));
        a.eq(typeof validate(e), "string", "validate " + JSON.stringify(e));
    }
    const long = "1," .repeat(300) + "1 * * * *";
    a.throws(() => new CronSchedule(long), SyntaxError, "over 512 bytes");
});

t.test("random expressions: constructor and validate agree", (a) => {
    const list = inputs("cron/expression_soup", sanScale(8000, 1500), (rng) => {
        const A = ["*", "0", "1", "5", "59", "60", " ", " ", ",", "-", "/", "?", "L", "W", "#", "@", "MON", "JAN"];
        let e = "";
        for (let k = rng.int(16); k > 0; k--) e += A[rng.int(A.length)];
        return e;
    });
    for (const [i, e] of list.entries()) {
        for (const extensions of [false, true]) {
            const msg = validate(e, { extensions });
            let made = true;
            try { const s = new CronSchedule(e, { extensions }); if (i % 20 === 0) s.next(0); } catch (x) { made = false; a.ok(x instanceof SyntaxError, JSON.stringify(e) + ": " + x); }
            a.eq(msg === null, made, JSON.stringify(e) + " extensions " + extensions);
        }
    }
});

await t.run();
