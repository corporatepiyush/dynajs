// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

import { S } from "./reference.js";

const r = rng(0x5e3e3);
const pick = (a) => a[r.int(a.length)];
const num = () => pick([0, 0, 1, 1, 2, 3, 9, 10, 11, 99, 100, r.int(1000), 2147483647, 4294967296, 9007199254740991]);
const smallNum = () => r.int(4);
const IDS = ["alpha", "beta", "rc", "0", "1", "2", "10", "a-b", "x", "-", "--1", "Alpha", "9007199254740991", "0a", "pre"];
const list = (ids, max) => Array.from({ length: 1 + r.int(max) }, () => pick(ids)).join(".");
const version = (n = smallNum) => `${n()}.${n()}.${n()}` + (r.int(3) === 0 ? "-" + list(IDS, 3) : "") + (r.int(5) === 0 ? "+" + list([...IDS, "001", "sha"], 3) : "");
const anyVersion = () => version(r.int(4) === 0 ? num : smallNum);

const x = () => pick([String(smallNum()), String(smallNum()), "x", "X", "*"]);
const partial = () => {
    switch (r.int(6)) {
        case 0: return String(smallNum());
        case 1: return `${smallNum()}.${smallNum()}`;
        case 2: return `${smallNum()}.x`;
        case 3: return `${smallNum()}.${smallNum()}.${pick(["x", "*"])}`;
        case 4: return x() === "x" ? "*" : `${smallNum()}.x.x`;
        default: return `${smallNum()}.${smallNum()}.${smallNum()}` + (r.int(3) === 0 ? "-" + list(IDS, 2) : "");
    }
};
const comparator = () => pick(["", "", "=", "<", "<=", ">", ">=", "~", "^"]) + partial();
const set = () => (r.int(6) === 0 ? `${partial()} - ${partial()}` : Array.from({ length: 1 + r.int(2) }, comparator).join(" "));
const range = () => Array.from({ length: r.int(5) === 0 ? 2 + r.int(2) : 1 }, set).join(" || ");

// The documented rule, not node-semver's release-type wording: the first of major, minor, patch, prerelease, build that differs.
function diff(a, b) {
    const x = S.parse(a), y = S.parse(b);
    for (const k of ["major", "minor", "patch"]) if (x[k] !== y[k]) return k;
    if (x.prerelease.join(".") !== y.prerelease.join(".")) return "prerelease";
    return x.build.join(".") !== y.build.join(".") ? "build" : null;
}
const RELEASES = ["major", "minor", "patch", "premajor", "preminor", "prepatch", "prerelease", "release"];
const pairs = [], ranges = [], incs = [], parses = [];
for (let i = 0; i < 4000; i++) {
    const a = anyVersion(), b = r.int(3) === 0 ? a.split("+")[0] + (r.int(2) ? "+" + list(IDS, 2) : "") : anyVersion();
    pairs.push([a, b, S.compare(a, b), S.compareBuild(a, b), diff(a, b)]);
}
for (let i = 0; i < 2500; i++) {
    const a = anyVersion(), p = S.parse(a);
    parses.push([a, p.major, p.minor, p.patch, p.prerelease, p.build, p.version]);
}
while (ranges.length < 3000) {
    const g = range();
    if (S.validRange(g) === null) continue;
    const vs = Array.from({ length: 14 }, () => version());
    ranges.push([g, vs, vs.map((v) => (S.satisfies(v, g) ? 1 : 0)).join(""), S.maxSatisfying(vs, g), S.minSatisfying(vs, g)]);
}
const inter = [];
while (inter.length < 1500) {
    const a = range(), b = range();
    if (S.validRange(a) === null || S.validRange(b) === null) continue;
    inter.push([a, b, S.intersects(a, b) ? 1 : 0]);
}
for (let i = 0; i < 2500; i++) {
    const v = anyVersion(), rel = pick(RELEASES), id = rel.startsWith("pre") && r.int(2) ? pick(["alpha", "beta", "rc", "x"]) : undefined;
    let want;
    try { want = S.inc(v, rel, undefined, id); } catch { continue; }
    if (want !== null && want.split(/[.+-]/).some((p) => /^\d+$/.test(p) && Number(p) > Number.MAX_SAFE_INTEGER)) continue;
    if (v.includes("9007199254740991")) continue;
    if (rel === "release" && S.prerelease(v) === null) want = null;
    incs.push([v, rel, id ?? null, want]);
}
const sorts = Array.from({ length: 120 }, () => {
    const vs = Array.from({ length: r.int(40) }, () => version()).map((v) => v.split("+")[0]);
    return [vs, S.sort([...vs])];
});
put("semver/semver", ({ pairs, parses, ranges, inter, incs, sorts }));
