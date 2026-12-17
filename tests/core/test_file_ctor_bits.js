// covers: c:src/modules/libc/libc-blob.c
// File's fileBits is a required sequence (WebIDL): undefined and non-objects are TypeErrors; Blob's stays optional.
// Mutant: File accepting undefined fileBits.
import { suite } from "../lib/kit.js";

const t = suite("file-ctor-bits");

t.test("File refuses a missing or non-sequence fileBits", (a) => {
    for (const [label, v] of [["undefined", undefined], ["null", null], ["string", "abc"], ["number", 1], ["plain object", {}], ["array-like", { length: 1, 0: "a" }]])
        a.throws(() => new File(v, "n"), TypeError, label);
    let named = 0;
    a.throws(() => new File(undefined, { toString() { named++; return "n"; } }), TypeError);
    a.eq(named, 0, "fileBits is converted before the name");
    class F extends File {}
    a.throws(() => new F(undefined, "n"), TypeError, "subclass");
});

t.test("sequences and Blob defaults are unchanged", (a) => {
    a.eq(new File([], "n").size, 0);
    a.eq(new File(["ab", "c"], "n").size, 3);
    a.eq(new File(new Set(["ab"]), "n").size, 2);
    a.eq(new Blob(undefined).size, 0);
    a.eq(new Blob().size, 0);
    a.eq(new Blob(["ab"]).slice(1).size, 1);
});

await t.run();
