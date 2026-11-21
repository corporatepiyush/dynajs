// Sanitizer.clean reads a natively built tree; no user accessor may run while it holds the policy and the tree.
import { suite } from "../lib/kit.js";
import { Sanitizer } from "dyna:html";

const t = suite("html-sanitizer-reentrant");
const SRC = "<!DOCTYPE html><div class=\"a\" onclick=\"x()\"><a href=\"http://x/\">l</a><script>bad()</script><!--c--></div>text";
const KEYS = ["length", "name", "tag", "attrs", "children", "text", "type", "comment", "doctype", "data", "value"];

t.test("prototype accessors named like node fields never run and do not change the result", (a) => {
    const san = new Sanitizer({ allow: { div: ["class"], a: ["href"] }, protocols: { "a.href": ["http"] } });
    const want = san.clean(SRC);
    const added = KEYS.filter((k) => !Object.getOwnPropertyDescriptor(Object.prototype, k));
    let hits = 0, depth = 0, got;
    for (const k of added) {
        Object.defineProperty(Object.prototype, k, {
            __proto__: null,
            configurable: true,
            get() {
                hits++;
                if (depth < 1) { depth++; try { san.clean(SRC); } finally { depth--; } }
                return undefined;
            },
            set(v) { hits++; Object.defineProperty(this, k, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); },
        });
    }
    try {
        got = san.clean(SRC);
    } finally {
        for (const k of added) delete Object.prototype[k];
    }
    a.eq(got, want);
    a.eq(hits, 0);
});

await t.run();
