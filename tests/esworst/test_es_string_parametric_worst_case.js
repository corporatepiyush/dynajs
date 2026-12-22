// covers: integration c:src/builtins/builtin-string.c -- conformance ECMAScript string built-ins: hostile receivers, ar
import { suite } from "../lib/kit.js";

const t = suite("es-string-worst-case-extra");
t.test("localeCompare: order is free, but it is a consistent order that equates canonical equivalents", (a) => {
    const S = ["", "a", "A", "b", "ab", "é", "e\u0301", "\u00c5", "A\u030a", "\ud800", "a\udc00b", "😀", " ", "10", "9", "ß", "ss", "\u212b", "\uac00", "\u1100\u1161"];
    for (const x of S) for (const y of S) {
        const xy = x.localeCompare(y);
        a.ok(Math.sign(xy) === -Math.sign(y.localeCompare(x)) || (xy === 0 && y.localeCompare(x) === 0), "antisymmetry " + JSON.stringify([x, y]));
        if (x.normalize("NFD") === y.normalize("NFD")) a.eq(xy, 0, "canonically equivalent " + JSON.stringify([x, y]));
        for (const z of S) if (xy <= 0 && y.localeCompare(z) <= 0) a.ok(x.localeCompare(z) <= 0, "transitivity " + JSON.stringify([x, y, z]));
    }
});

await t.run();
