// covers: integration c:src/dyna-arg.c -- dyna:yaml.*: edits documents, each batch in a child with a time limit
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as sys from "dyna:sys";

const t = suite("yaml-fuzz-edits-worst-case");

{
    const kind = "edits";
    t.test(kind + ": every batch terminates with a value or an Error", (a) => {
        for (let batch = 0; batch < sanScale(11, 4); batch++) {
            const r = sys.exec(String(sys.args()[0]), ["tests/yaml/yaml_fuzz_child.js", kind, String(batch)], { timeoutMs: 5000, stdin: "ignore" });
            const out = String(r.stdout), last = out.trimEnd().split("\n").pop();
            a.ok(!r.timedOut && out.endsWith("DONE\n"), kind + " batch " + batch + (r.timedOut ? " hung on " : " died on ") + last.slice(0, 200));
        }
    });
}

await t.run();
