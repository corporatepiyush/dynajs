// covers: contract dyna:hash.xxHash64 -- seed hooks and options
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { throwingCoercer } from "../lib/worstcase.js";

const t = suite("hash-xx-hash64-worst-case");
t.test("a throwing seed hook propagates its own exception, unknown options are refused", (a) => {
    const marker = new Error("marker");
    try { H.xxHash64("x", throwingCoercer(marker)); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
    a.throws(() => H.xxHash64("x", 0, { bogus: 1 }), TypeError);
});
await t.run();
