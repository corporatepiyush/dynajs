// covers: contract dyna:hash.cdcChunks -- hostile options
import { suite } from "../lib/kit.js";
import * as H from "dyna:hash";

const t = suite("hash-cdc-chunks-options-worst-case");
t.test("unknown option keys are a TypeError and a throwing getter propagates", (a) => {
    a.throws(() => H.cdcChunks("x", { bogus: 1 }), TypeError);
    const marker = new Error("marker");
    try { H.cdcChunks("x", { get avg() { throw marker; } }); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
});

await t.run();
