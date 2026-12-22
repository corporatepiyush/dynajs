// covers: contract dyna:compress.Dictionary -- a phrase that is not a string is refused
import { suite } from "../lib/kit.js";
import { nonStrings } from "../lib/worstcase.js";
import * as Z from "dyna:compress";

const t = suite("compress-dictionary-phrase-type-worst-case");
t.test("every non-string phrase is a TypeError, wherever it sits", (a) => {
    for (const bad of nonStrings()) for (const list of [[bad], ["a", bad], ["a", bad, "b"]]) a.throws(() => new Z.Dictionary(list), TypeError, typeof bad + " in " + list.length);
});

await t.run();
