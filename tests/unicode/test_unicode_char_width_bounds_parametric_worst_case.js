// covers: dyna:unicode.charWidth
import { suite } from "../lib/kit.js";
import * as U from "dyna:unicode";

const t = suite("unicode-char-width-bounds-worst-case");
t.test("a code point beyond 0..0x10FFFF is a RangeError", (a) => {
    for (const cp of [-1, 0x110000, 2 ** 32]) a.throws(() => U.charWidth(cp), RangeError, "charWidth " + cp);
});
t.test("width refuses an unknown option key", (a) => a.throws(() => U.charWidth(65, { bogus: 1 }), TypeError));

await t.run();
