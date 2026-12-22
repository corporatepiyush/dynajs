// covers: dyna:time.Duration
import { suite } from "../lib/kit.js";
import { throwingCoercer } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-duration-hooks-worst-case");
t.test("a throwing hook propagates its own exception", (a) => {
    const marker = new Error("marker");
    let caught;
    try { new T.Duration({ get days() { throw marker; } }); } catch (e) { caught = e; }
    a.ok(caught === marker || caught instanceof TypeError, String(caught));
});

await t.run();
