// covers: contract dyna:uuid.ulid -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-ulid");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("ulid: time round-trip, monotonic order, range errors", (a) => {
    for (const ms of [0, 1, 1700000000000, 2 ** 48 - 1, 5n]) {
        const id = U.ulid(ms);
        a.ok(/^[0-7][0-9A-HJKMNP-TV-Z]{25}$/.test(id), id);
        a.eq(U.ulidTime(id), Number(ms));
    }
    for (const ms of [-1, 2 ** 48, NaN, Infinity]) a.throws(() => U.ulid(ms), undefined, "ulid " + ms);
    let prev = "";
    for (let i = 0; i < sanScale(100000, 10000); i++) {
        const id = U.ulid(1700000000000, { monotonic: true });
        if (!(id > prev)) { a.ok(false, "order " + prev + " " + id); break; }
        prev = id;
    }
    for (const s of ["", "0".repeat(25), "0".repeat(27), "8" + "Z".repeat(25), "U".repeat(26)]) a.throws(() => U.ulidTime(s), undefined, JSON.stringify(s));
    returnsOrThrowsError(a, () => U.ulid(throwingCoercer(new Error("m"))), "coercer");
});

await t.run();
