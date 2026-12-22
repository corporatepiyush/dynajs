// covers: contract dyna:bytes.copy -- hostile arguments, index rules, limits and mid-call buffer changes
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, sharedView, detachedView, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-worst-case-copy");

t.test("copy refuses or clamps out-of-range offsets without writing outside", (a) => {
    for (const args of [[9, 0], [-1, 0], [0, 9], [0, -1], [0, 0, 9], [0, 0, -1], [1.5, 0], [0, NaN], [2 ** 32, 0]]) {
        const whole = new Uint8Array(24).fill(7);
        returnsOrThrowsError(a, () => B.copy(whole.subarray(8, 16), new Uint8Array(8).fill(1), ...args), "copy " + args);
        a.ok(whole.subarray(0, 8).every((v) => v === 7) && whole.subarray(16).every((v) => v === 7), "guards after " + args);
    }
});

await t.run();
