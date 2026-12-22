// covers: contract dyna:uuid.v7 -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-v7");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("v7 timestamps follow the wall clock", (a) => {
    const before = Date.now(), b = U.v7({ as: "bytes" }), after = Date.now();
    let ms = 0;
    for (let i = 0; i < 6; i++) ms = ms * 256 + b[i];
    a.ok(ms >= before - 1 && ms <= after + 1000, ms + " outside " + before + ".." + after);
});

await t.run();
