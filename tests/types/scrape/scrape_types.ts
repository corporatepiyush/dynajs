// tests/types/scrape: compile-time contract of src/modules/scrape/scrape.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { Extractor } from "dyna:scrape";
import type { ExtractedValues, CrawlPage } from "dyna:scrape";
import { Selector, HTMLParse, HTMLText } from "dyna:html";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const ex = new Extractor({
    title: { sel: new Selector("a"), required: true, trim: true },
    n: { sel: new Selector(".n"), as: "number", all: true },
    u: { sel: new Selector("a"), attr: "href", as: "url" },
    j: { sel: new Selector("script"), source: true, as: "json" },
    d: { sel: new Selector("zz"), default: { x: [1, null, "s"] } },
}, { text: HTMLText });
const r = ex.run(HTMLParse("<a href=/x>hi</a>"), { base: "http://h/" });
assert<Eq<typeof r.value, ExtractedValues>>();
assert<Eq<typeof r.missing, string[]>>();
const t = r.value["title"];
const jv: JSONValue | undefined = r.value["n"];
void jv;
if (typeof t === "string") t.toUpperCase();
// @ts-expect-error sel is a Selector, never selector text (TypeError)
new Extractor({ a: { sel: "a" } });
// @ts-expect-error a field is an object (TypeError)
new Extractor({ a: "a" });
// @ts-expect-error as is "number", "url" or "json" (TypeError)
new Extractor({ a: { sel: new Selector("a"), as: "boolean" } });
// @ts-expect-error unknown field keys are TypeError
new Extractor({ a: { sel: new Selector("a"), foo: 1 } });
// @ts-expect-error a spec is an object (TypeError)
new Extractor("x");
declare const page: CrawlPage;
assert<Eq<typeof page.value, ExtractedValues>>();
