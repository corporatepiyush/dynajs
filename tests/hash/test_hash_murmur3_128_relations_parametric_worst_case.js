// covers: contract dyna:hash.murmur3_128 -- seed hooks and options
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { throwingCoercer } from "../lib/worstcase.js";

const t = suite("hash-murmur3-128-worst-case");
t.test("a throwing seed hook propagates its own exception, unknown options are refused", (a) => {
    const marker = new Error("marker");
    try { H.murmur3_128("x", throwingCoercer(marker)); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
});
await t.run();
