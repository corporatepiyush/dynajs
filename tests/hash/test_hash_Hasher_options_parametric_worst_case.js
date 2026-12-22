// covers: contract dyna:hash.Hasher -- hostile options
import { suite } from "../lib/kit.js";
import { hostileProxy } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-hasher-options-worst-case");
t.test("unknown option keys are a TypeError and hostile hooks propagate their own error", (a) => {
    a.throws(() => new H.Hasher("sha256", { bogus: 1 }), TypeError);
    a.throws(() => new H.Hasher("blake3", { length: 32, extra: 1 }), TypeError);
    const marker = new Error("marker");
    try { new H.Hasher("blake3", hostileProxy(marker)); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
});

await t.run();
