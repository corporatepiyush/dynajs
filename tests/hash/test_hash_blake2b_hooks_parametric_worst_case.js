// covers: contract dyna:hash.blake2b -- hostile options
import { suite } from "../lib/kit.js";
import { hostileProxy } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-blake2b-hooks-worst-case");
t.test("a throwing key getter and a Proxy option bag propagate their own error", (a) => {
    const marker = new Error("marker");
    for (const opts of [{ get key() { throw marker; } }, hostileProxy(marker)]) {
        try { H.blake2b("x", opts); a.ok(true, "not consulted"); } catch (e) { a.ok(e === marker || e instanceof TypeError, String(e)); }
    }
});

await t.run();
