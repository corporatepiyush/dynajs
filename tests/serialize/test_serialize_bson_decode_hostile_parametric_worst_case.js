// covers: dyna:serialize.bsonDecode
import { suite } from "../lib/kit.js";
import { nonByteSources, sharedView } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-bson-decode-hostile-worst-case");

t.test("non-byte input is a TypeError", (a) => {
    for (const bad of [...nonByteSources(), sharedView(), "abc"]) a.throws(() => S.bsonDecode(bad), TypeError, typeof bad);
});

await t.run();
