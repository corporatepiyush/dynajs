// tests/types/yaml: compile-time contract of src/modules/yaml/yaml.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Parse, ParseStream, Stringify, YAMLParseOptions, YAMLStringifyOptions } from "dyna:yaml";

const po: YAMLParseOptions = { maxDepth: 8, schema: "core", bigint: true };
Parse("a: 1", po);
for (const it = ParseStream("a\n---\nb", po); ;) { const r = it.next(); if (r.done) break; }
const so: YAMLStringifyOptions = { indent: 4, width: 0, sortKeys: true, flow: false };
Stringify({ a: 1n }, so);
// @ts-expect-error schema is "core" or "full"
const bad: YAMLParseOptions = { schema: "json" };
// @ts-expect-error parse options are strict
Parse("a", { depth: 3 });
void bad;
