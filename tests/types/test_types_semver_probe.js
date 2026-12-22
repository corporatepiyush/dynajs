// covers: contract dyna:semver.*
// Each check pairs with a line of tests/types/semver/semver_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_semver_probe");
import * as sv from "dyna:semver";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("semver parse number", () => sv.parse(1), TypeError);
await throws("semver compare numbers", () => sv.compare(1, 2), TypeError);
await throws("semver sort string", () => sv.sort("1.0.0"), TypeError);
await throws("semver maxSatisfying string", () => sv.maxSatisfying("1.0.0", "^1"), TypeError);
await throws("semver intersects number", () => sv.intersects(1, "1"), TypeError);
await throws("semver Range number", () => new sv.Range(5), TypeError);
for (const r of ["major", "minor", "patch", "premajor", "preminor", "prepatch", "prerelease", "release"]) ok(typeof sv.inc("1.2.3-a.1", r) === "string", "semver inc " + r);
for (const r of ["pre", "Major", "", "build"]) await throws("semver inc " + JSON.stringify(r), () => sv.inc("1.2.3", r), TypeError);
ok(sv.inc("1.2.3", "prerelease", "beta") === "1.2.4-beta.0" && sv.diff("1.0.0", "2.0.0") === "major" && sv.diff("1.0.0", "1.0.0") === null, "semver inc identifier and diff");
ok(sv.intersects(new sv.Range("^1"), "1.x") === true && new sv.Range("^1 || ^2").setCount === 2, "semver Range forms");
// otp
const okey = new Uint8Array(20);
print("test_types_semver_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
