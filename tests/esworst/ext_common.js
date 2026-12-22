// Callbacks, argument decoding and rendering shared by the extension generators and replays.
export const FN = {
    odd: (v) => Number(v) % 2 === 1, even: (v) => v % 2 === 0, yes: () => true, no: () => false, gt2: (v) => v > 2, same: (v) => v,
    mod3: (v) => ((v % 3) + 3) % 3, neg: (v) => -v, double: (v) => v * 2, str: (v) => "k" + String(v), sum: (a, b) => a + b, list: (a, b) => a.concat([b]),
    eq: (a, b) => a === b, eqMod3: (a, b) => (((a - b) % 3) + 3) % 3 === 0, asc: (a, b) => a - b, desc: (a, b) => b - a, byMod3: (a, b) => (a % 3) - (b % 3), pair: (v, i) => [v, i],
};

export function decode(d) {
    if (Array.isArray(d)) return d.map(decode);
    if (d === null || typeof d !== "object") return d;
    if ("$fn" in d) return FN[d.$fn];
    if ("$fns" in d) return d.$fns.map((n) => FN[n]);
    if ("$num" in d) return Number(d.$num);
    if ("$u" in d) return undefined;
    return Object.fromEntries(Object.entries(d).map(([k, v]) => [k, decode(v)]));
}

export function show(v, depth = 0) {
    if (v === undefined) return "u";
    if (typeof v === "number") return Object.is(v, -0) ? "-0" : String(v);
    if (typeof v === "string") return JSON.stringify(v);
    if (typeof v === "function") return "fn";
    if (v === null || typeof v !== "object") return String(v);
    if (depth > 6) return "deep";
    if (Array.isArray(v)) return "[" + v.map((x) => show(x, depth + 1)).join(",") + "]";
    return "{" + Object.keys(v).sort().map((k) => k + ":" + show(v[k], depth + 1)).join(",") + "}";
}
