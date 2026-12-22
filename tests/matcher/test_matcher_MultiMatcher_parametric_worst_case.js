// covers: contract dyna:matcher.MultiMatcher -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-MultiMatcher");

t.test("matchSpansInto rejects wrong, shared, detached, aliased and unequal views", (a) => {
    const m = new M.MultiMatcher(["ab"]);
    const buf = new TextEncoder().encode("abab");
    const i = () => new Int32Array(4);
    for (const [name, args] of [["buf string", ["abab", i(), i(), i()]], ["buf Int8", [new Int8Array(4), i(), i(), i()]], ["out Uint32", [buf, new Uint32Array(4), i(), i()]],
        ["lengths differ", [buf, i(), new Int32Array(3), i()]], ["detached", [buf, (() => { const d = i(); d.buffer.transfer(); return d; })(), i(), i()]],
        ["opts array", [buf, i(), i(), i(), []]], ["opts key", [buf, i(), i(), i(), { bogus: 1 }]], ["longestOnly 1", [buf, i(), i(), i(), { longestOnly: 1 }]]]) {
        a.throws(() => m.matchSpansInto(...args), undefined, name);
    }
    const same = i();
    a.throws(() => m.matchSpansInto(buf, same, same, i()), TypeError, "aliased outs");
    const ab = new ArrayBuffer(64);
    a.throws(() => m.matchSpansInto(new Uint8Array(ab, 0, 32), new Int32Array(ab, 0, 4), i(), i()), TypeError, "out aliases buf");
    for (const bad of [sharedView(), detachedView()]) returnsOrThrowsError(a, () => m.matchSpansInto(bad, i(), i(), i()), "hostile buf");
});

await t.run();
