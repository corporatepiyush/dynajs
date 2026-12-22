// SemVer 2.0.0 precedence and the range grammar (x-ranges, ~, ^, hyphen, ||), written for the tests.
const MAIN = /^[v=\s]*(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+([0-9A-Za-z.-]+))?$/;
const ids = (s) => (s === undefined ? [] : s.split(".").map((x) => (/^\d+$/.test(x) && Number(x) < Number.MAX_SAFE_INTEGER ? Number(x) : x)));
function parse(v) {
    const m = MAIN.exec(v);
    if (!m) return null;
    const p = { major: +m[1], minor: +m[2], patch: +m[3], prerelease: ids(m[4]), build: m[5] === undefined ? [] : m[5].split(".") };
    p.version = p.major + "." + p.minor + "." + p.patch + (p.prerelease.length ? "-" + p.prerelease.join(".") : "");
    return p;
}
const sign = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
function one(a, b) {
    const x = typeof a === "number" || /^\d+$/.test(a), y = typeof b === "number" || /^\d+$/.test(b);
    return x && y ? sign(Number(a), Number(b)) : x ? -1 : y ? 1 : sign(a, b);
}
function lists(a, b) {
    for (let i = 0; i < a.length && i < b.length; i++) { const c = one(a[i], b[i]); if (c) return c; }
    return sign(a.length, b.length);
}
function cmp(a, b) {
    const main = sign(a.major, b.major) || sign(a.minor, b.minor) || sign(a.patch, b.patch);
    if (main) return main;
    if (!a.prerelease.length || !b.prerelease.length) return sign(b.prerelease.length ? 1 : 0, a.prerelease.length ? 1 : 0);
    return lists(a.prerelease, b.prerelease);
}
const compare = (a, b) => cmp(parse(a), parse(b));
const compareBuild = (a, b) => compare(a, b) || lists(parse(a).build, parse(b).build);

// a partial version: missing or x parts are null
function partial(s) {
    const m = /^v?(\d+|[xX*])(?:\.(\d+|[xX*])(?:\.(\d+|[xX*])(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?)?)?$/.exec(s);
    if (!m) return null;
    const num = (t) => (t === undefined || /[xX*]/.test(t) ? null : +t);
    const major = num(m[1]), minor = major === null ? null : num(m[2]), patch = minor === null ? null : num(m[3]);
    return { major, minor, patch, prerelease: patch === null ? [] : ids(m[4]) };
}
const at = (major, minor, patch, prerelease = []) => ({ major, minor, patch, prerelease });
const c = (op, v) => ({ op, v });
const ZERO_PRE = [0];
// the first version after every one the partial covers, excluding its prereleases
const above = (p) => (p.minor === null ? at(p.major + 1, 0, 0, ZERO_PRE) : at(p.major, p.minor + 1, 0, ZERO_PRE));
const floor = (p) => at(p.major, p.minor ?? 0, p.patch ?? 0, p.prerelease);
function comparators(op, p) {
    if (p.major === null) return op === "<" || op === ">" ? [c("<", at(0, 0, 0, ZERO_PRE))] : [];
    const whole = p.patch !== null;
    if (op === "^") {
        const top = p.major > 0 || p.minor === null ? at(p.major + 1, 0, 0, ZERO_PRE) : p.minor > 0 || p.patch === null ? at(0, p.minor + 1, 0, ZERO_PRE) : at(0, 0, p.patch + 1, ZERO_PRE);
        return [c(">=", floor(p)), c("<", top)];
    }
    if (op === "~") return [c(">=", floor(p)), c("<", above(p.minor === null ? p : { ...p, patch: null }))];
    if (op === "" || op === "=") return whole ? [c("=", floor(p))] : [c(">=", floor(p)), c("<", above(p))];
    if (op === ">") return whole ? [c(">", floor(p))] : [c(">=", { ...above(p), prerelease: [] })];
    if (op === ">=") return [c(">=", floor(p))];
    if (op === "<") return [c("<", whole ? floor(p) : { ...floor(p), prerelease: ZERO_PRE })];
    return whole ? [c("<=", floor(p))] : [c("<", above(p))];
}
function parseRange(text) {
    const sets = [];
    for (const part of text.split("||")) {
        const s = part.trim().replace(/(<=|>=|<|>|=|~|\^)\s+/g, "$1");
        const hyphen = /^(\S+)\s+-\s+(\S+)$/.exec(s);
        if (hyphen) {
            const lo = partial(hyphen[1]), hi = partial(hyphen[2]);
            if (!lo || !hi) return null;
            sets.push([...(lo.major === null ? [] : [c(">=", floor(lo))]), ...(hi.major === null ? [] : hi.patch !== null ? [c("<=", floor(hi))] : [c("<", above(hi))])]);
            continue;
        }
        const set = [];
        for (const token of s.split(/\s+/).filter(Boolean)) {
            const m = /^(<=|>=|<|>|=|~|\^)?(.*)$/.exec(token), p = partial(m[2]);
            if (!p) return null;
            set.push(...comparators(m[1] ?? "", p));
        }
        sets.push(set);
    }
    return sets;
}
const holds = ({ op, v }, x) => { const d = cmp(x, v); return op === "=" ? d === 0 : op === "<" ? d < 0 : op === "<=" ? d <= 0 : op === ">" ? d > 0 : d >= 0; };
// a prerelease only matches a set that names a prerelease of the same major.minor.patch
const inSet = (set, x) => set.every((k) => holds(k, x)) && (!x.prerelease.length || set.some((k) => k.v.prerelease.length && k.v.major === x.major && k.v.minor === x.minor && k.v.patch === x.patch));
function satisfies(version, range) {
    const x = parse(version), sets = parseRange(range);
    return x !== null && sets !== null && sets.some((s) => inSet(s, x));
}
const pickBy = (list, range, want) => list.filter((v) => satisfies(v, range)).reduce((best, v) => (best === null || compare(v, best) === want ? v : best), null);
// two sets meet when some version at or next to one of their bounds is in both
function intersects(a, b) {
    const A = parseRange(a), B = parseRange(b);
    return A.some((x) => B.some((y) => {
        const probes = [at(0, 0, 0), at(0, 0, 0, ZERO_PRE)];
        for (const { v } of [...x, ...y]) {
            probes.push(v, at(v.major, v.minor, v.patch), at(v.major, v.minor, v.patch + 1), at(v.major, v.minor + 1, 0), at(v.major + 1, 0, 0));
            if (v.prerelease.length) probes.push(at(v.major, v.minor, v.patch, [...v.prerelease, 0]));
        }
        return probes.some((p) => inSet(x, p) && inSet(y, p));
    }));
}
function inc(version, release, _, id) {
    const p = parse(version), start = () => (id === undefined ? [0] : [id, 0]);
    const out = (major, minor, patch, pre = []) => major + "." + minor + "." + patch + (pre.length ? "-" + pre.join(".") : "");
    const has = p.prerelease.length > 0;
    if (release === "premajor") return out(p.major + 1, 0, 0, start());
    if (release === "preminor") return out(p.major, p.minor + 1, 0, start());
    if (release === "prepatch") return out(p.major, p.minor, p.patch + 1, start());
    if (release === "major") return has && p.minor === 0 && p.patch === 0 ? out(p.major, 0, 0) : out(p.major + 1, 0, 0);
    if (release === "minor") return has && p.patch === 0 ? out(p.major, p.minor, 0) : out(p.major, p.minor + 1, 0);
    if (release === "patch") return out(p.major, p.minor, has ? p.patch : p.patch + 1);
    if (release === "release") return has ? out(p.major, p.minor, p.patch) : null;
    const pre = has ? p.prerelease.slice() : [];
    let i = pre.length - 1;
    while (i >= 0 && typeof pre[i] !== "number") i--;
    if (!pre.length) pre.push(0); else if (i < 0) pre.push(0); else pre[i]++;
    const next = id === undefined || (pre[0] === id && typeof pre[1] === "number") ? pre : [id, 0];
    return out(p.major, p.minor, has ? p.patch : p.patch + 1, next);
}

export const S = {
    parse, compare, compareBuild, satisfies, intersects, inc,
    prerelease: (v) => (parse(v).prerelease.length ? parse(v).prerelease : null),
    validRange: (r) => (parseRange(r) === null ? null : r),
    maxSatisfying: (list, r) => pickBy(list, r, 1),
    minSatisfying: (list, r) => pickBy(list, r, -1),
    sort: (list) => list.sort(compareBuild),
};
