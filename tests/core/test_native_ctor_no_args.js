// covers: c:src/dyna-nat.c -- a module class constructor called with no arguments sees undefined, not the caller's dead stack
// dyn_register_plain_class/dyn_register_class pad the C argument vector (length 0 made argv[0] a stale, possibly freed value).
// Mutant (red): DYN_CTOR_ARGC_MIN = 0.
import { suite } from "../lib/kit.js";
import { CSRGraph, BloomFilter } from "dyna:mmapds";

const t = suite("native_ctor_no_args");
const sink = () => 0;
const thrown = (f) => {
    try { f(); return "built"; } catch (e) { return e.constructor.name + ": " + e.message; }
};
const afterCall = () => { sink(7, 7, 7, 7, 7, 7); return new CSRGraph(); };
const afterArray = () => { [7, 7, 7, 7, 7, 7, 7].length; return new CSRGraph(); };
const afterBuiltin = () => { Math.max(7, 7, 7, 7, 7, 7); return new CSRGraph(); };
const afterObject = () => { sink(new BloomFilter(8), { n: 3 }, "x"); return new CSRGraph(); };

t.test("no arguments read as undefined", (a) => {
    for (const [label, f] of [["call", afterCall], ["array", afterArray], ["builtin", afterBuiltin], ["object", afterObject]])
        a.ok(thrown(f).startsWith("RangeError:") || thrown(f).startsWith("TypeError:"), label + ": " + thrown(f));
    a.ok(thrown(() => new BloomFilter()).startsWith("RangeError:") || thrown(() => new BloomFilter()).startsWith("TypeError:"), "BloomFilter");
});

t.test("length stays 0 on both registrars", (a) => {
    a.eq(CSRGraph.length, 0);
    a.eq(BloomFilter.length, 0);
});

await t.run();
