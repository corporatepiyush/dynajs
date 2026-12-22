// tests/types/yaml: compile-time contract of src/modules/yaml/yaml.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { parse, parseStream, stringify, YAMLParseOptions, YAMLStringifyOptions } from "dyna:yaml";

const po: YAMLParseOptions = { maxDepth: 8, schema: "core", bigint: true };
parse("a: 1", po);
for (const it = parseStream("a\n---\nb", po); ;) { const r = it.next(); if (r.done) break; }
const so: YAMLStringifyOptions = { indent: 4, width: 0, sortKeys: true, flow: false };
stringify({ a: 1n }, so);
// @ts-expect-error schema is "core" or "full"
const bad: YAMLParseOptions = { schema: "json" };
// @ts-expect-error parse options are strict
parse("a", { depth: 3 });
void bad;
