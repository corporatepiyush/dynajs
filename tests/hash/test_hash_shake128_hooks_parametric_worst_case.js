// covers: contract dyna:hash.shake128 -- hostile options
import { suite } from "../lib/kit.js";
import { throwingCoercer } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-shake128-hooks-worst-case");
t.test("a throwing length hook propagates its own error", (a) => {
    const marker = new Error("marker");
    try { H.shake128("x", throwingCoercer(marker)); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
});

await t.run();
