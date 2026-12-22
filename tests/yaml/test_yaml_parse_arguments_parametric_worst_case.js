// covers: dyna:yaml.parse
import { suite } from "../lib/kit.js";
import { nonStrings } from "../lib/worstcase.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-parse-arguments-worst-case");
t.test("non-string text is a TypeError", (a) => {
    for (const bad of nonStrings()) a.throws(() => Y.parse(bad), TypeError, typeof bad);
});

await t.run();
