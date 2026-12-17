// tests/types/semver: compile-time contract of src/modules/semver/semver.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { parse, compare, sort, inc, satisfies, maxSatisfying, diff, intersects, Range } from "dyna:semver";
import type { SemVer, SemVerRelease } from "dyna:semver";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const v: SemVer = parse("1.2.3-a.1+b");
assert<Eq<typeof v.prerelease, (string | number)[]>>();
assert<Eq<typeof v.build, string[]>>();
// @ts-expect-error a version is a string (TypeError)
parse(1);
const cmp: -1 | 0 | 1 = compare("1.0.0", "2.0.0");
// @ts-expect-error two version strings are required (TypeError)
compare(1, 2);
sort(["1.0.0", "0.1.0"]);
// @ts-expect-error sort takes an array (TypeError)
sort("1.0.0");
const r: SemVerRelease = "prerelease";
inc("1.2.3", r, "beta");
inc("1.2.3", "premajor");
// @ts-expect-error pre is not a release type (TypeError)
inc("1.2.3", "pre");
// @ts-expect-error release types are lowercase (TypeError)
inc("1.2.3", "Major");
assert<Eq<ReturnType<typeof inc>, string | null>>();
satisfies("1.2.3", "^1.0.0");
// @ts-expect-error a version list is an array (TypeError)
maxSatisfying("1.0.0", "^1");
const d: "major" | "minor" | "patch" | "prerelease" | "build" | null = diff("1.0.0", "2.0.0");
intersects("^1", "^1.2");
intersects(new Range("^1"), "1.x");
// @ts-expect-error a range is a string or a Range (TypeError)
intersects(1, "1");
const rg = new Range("^1 || ^2");
assert<Eq<typeof rg.setCount, number>>();
rg.filter(["1.0.0"]);
// @ts-expect-error Range needs a range string (TypeError)
new Range(5);
void cmp; void d;
