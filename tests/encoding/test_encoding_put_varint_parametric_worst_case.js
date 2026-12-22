// covers: dyna:encoding.putVarint
import { suite } from "../lib/kit.js";
import * as E from "dyna:encoding";

const t = suite("encoding-put-varint-worst-case");

t.test("a BigInt outside int64 is a RangeError, never wrapped", (a) => {
    for (const v of [2n ** 63n, -(2n ** 63n) - 1n, 10n ** 19n, -(10n ** 19n), 2n ** 64n, 2n ** 200n]) a.throws(() => E.putVarint(v), RangeError, String(v));
    for (const v of [2n ** 63n - 1n, -(2n ** 63n), 10n ** 18n]) a.eq(BigInt(E.varint(E.putVarint(v))[0]), v, String(v));
});

await t.run();
