// tests/types/html: compile-time contract of src/modules/html/html.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { MarkdownToHTML, MarkdownOptions, Sanitizer, SanitizerOptions } from "dyna:html";

const mo: MarkdownOptions = { headingIds: true };
MarkdownToHTML("# a", mo);
const so: SanitizerOptions = { allow: { a: ["href"], b: true }, protocols: { "a.href": ["https"] } };
new Sanitizer(so).clean("<a href=x>y</a>");
// @ts-expect-error the allow-list is required
new Sanitizer({});
// @ts-expect-error markdown options are strict
MarkdownToHTML("x", { rawHTML: true });
new Sanitizer({ allow: { a: ["href", "title"], b: true, p: [] } });
// @ts-expect-error allow is an object keyed by tag (TypeError)
new Sanitizer({ allow: "x" });
// @ts-expect-error allow is never null (TypeError)
new Sanitizer({ allow: null });
