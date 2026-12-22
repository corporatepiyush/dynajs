// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
const assert = (ok, m) => { if (!ok) throw new Error("reference self-check: " + m); };
assert.equal = (a, b, m) => assert(a === b, m ?? a + " !== " + b);
assert.strictEqual = assert.equal;
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xdec1);
const pick = (a) => a[r.int(a.length)];
const P = (n) => 10n ** BigInt(n);
const abs = (n) => (n < 0n ? -n : n);
const len = (n) => abs(n).toString().length;
export const MODES = ["up", "down", "ceil", "floor", "halfUp", "halfDown", "halfEven", "halfOdd"];

// A value is [coefficient, exponent]; text() prints it positionally with no redundant zeros.
function norm([c, e]) {
    if (c === 0n) return [0n, 0];
    while (c % 10n === 0n) { c /= 10n; e++; }
    return [c, e];
}
function text(v) {
    const [c, e] = norm(v);
    let d = abs(c).toString();
    if (e >= 0) d += "0".repeat(e);
    else { d = d.padStart(1 - e, "0"); d = d.slice(0, e) + "." + d.slice(e); }
    return (c < 0n ? "-" : "") + d;
}
/** Rounds num/den (den > 0) to an integer. `sticky` says the true value lies strictly beyond num/den, away from zero. */
function divRound(num, den, mode, sticky = false) {
    const neg = num < 0n, n = abs(num);
    let q = n / den;
    const rem = n % den;
    if (rem !== 0n || sticky) {
        let half = 2n * rem > den ? 1 : 2n * rem < den ? -1 : 0;
        if (half === 0 && sticky) half = 1;
        const bump = mode === "up" ? true : mode === "down" ? false : mode === "ceil" ? !neg : mode === "floor" ? neg
            : half !== 0 ? half > 0 : mode === "halfUp" ? true : mode === "halfDown" ? false : mode === "halfEven" ? q % 2n === 1n : q % 2n === 0n;
        if (bump) q += 1n;
    }
    return neg ? -q : q;
}
const add = (a, b) => { const e = Math.min(a[1], b[1]); return [a[0] * P(a[1] - e) + b[0] * P(b[1] - e), e]; };
const neg = (a) => [-a[0], a[1]];
const mul = (a, b) => [a[0] * b[0], a[1] + b[1]];
const cmp = (a, b) => { const d = add(a, neg(b))[0]; return d > 0n ? 1 : d < 0n ? -1 : 0; };
function div(a, b, prec, mode) {
    let num = a[0], den = b[0];
    if (den < 0n) { num = -num; den = -den; }
    if (num === 0n) return [0n, 0];
    let shift = prec + len(den) - len(num) + 2;
    const scaled = () => (shift >= 0 ? [num * P(shift), den] : [num, den * P(-shift)]);
    let [n, d] = scaled();
    while (len(abs(n) / d) < prec) { shift++; [n, d] = scaled(); }
    while (len(abs(n) / d) > prec) { shift--; [n, d] = scaled(); }
    return [divRound(n, d, mode), a[1] - b[1] - shift];
}
function truncDiv(a, b) {
    const e = Math.min(a[1], b[1]), x = a[0] * P(a[1] - e), y = b[0] * P(b[1] - e);
    return [[x / y, 0], [x % y, e]];
}
const toInt = (a, mode) => (a[1] >= 0 ? a : [divRound(a[0], P(-a[1]), mode), 0]);
const roundDp = (a, dp, mode) => (a[1] >= -dp ? a : [divRound(a[0], P(-dp - a[1]), mode), -dp]);
function toFixed(a, dp, mode) {
    let c = a[1] >= -dp ? a[0] * P(a[1] + dp) : divRound(a[0], P(-dp - a[1]), mode);
    let d = abs(c).toString();
    if (dp > 0) { d = d.padStart(dp + 1, "0"); d = d.slice(0, -dp) + "." + d.slice(-dp); }
    else if (dp < 0 && c !== 0n) d += "0".repeat(-dp);
    return (a[0] < 0n ? "-" : "") + d;
}
function isqrt(n) {
    if (n < 2n) return n;
    let x = 1n << BigInt((n.toString(2).length >> 1) + 1);
    for (;;) { const y = (x + n / x) >> 1n; if (y >= x) return x; x = y; }
}
function sqrt(a, prec) {
    if (a[0] === 0n) return [0n, 0];
    let [c, e] = a;
    let shift = 2 * prec + 2 - len(c);
    if (shift < 0) shift = 0;
    if ((e - shift) % 2 !== 0) shift++;
    c *= P(shift); e -= shift;
    let s = isqrt(c);
    const exact = s * s === c;
    const drop = Math.max(0, len(s) - prec);
    return [divRound(s, P(drop), "halfEven", !exact), e / 2 + drop];
}
// Fixed point with G fraction digits; G is far beyond the asked precision, so the final rounding is the correct one.
const G = 90, ONE = P(G);
const fx = (a) => (a[1] + G >= 0 ? a[0] * P(a[1] + G) : a[0] / P(-a[1] - G));
function expFx(x) {
    let k = 0;
    while (abs(x) > ONE / 16n) { x /= 2n; k++; }
    let term = ONE, sum = ONE;
    for (let i = 1n; term !== 0n; i++) { term = (term * x) / ONE / i; sum += term; }
    while (k--) sum = (sum * sum) / ONE;
    return sum;
}
function lnFx(v) {
    let k = 0;
    while (v > (ONE * 3n) / 2n) { v = isqrt(v * ONE); k++; }
    while (v < (ONE * 2n) / 3n) { v = isqrt(v * ONE); k++; }
    const z = ((v - ONE) * ONE) / (v + ONE), z2 = (z * z) / ONE;
    let term = z, sum = 0n;
    for (let i = 1n; term !== 0n; i += 2n) { sum += term / i; term = (term * z2) / ONE; }
    return (2n * sum) << BigInt(k);
}
function toPrec(a, prec) {
    const drop = len(a[0]) - prec;
    return drop > 0 ? [divRound(a[0], P(drop), "halfEven", true), a[1] + drop] : a;
}
assert.strictEqual(text(toPrec([expFx(ONE), -G], 34)), "2.718281828459045235360287471352662");
assert.strictEqual(text(toPrec([lnFx(10n * ONE), -G], 34)), "2.302585092994045684017991454684364");
assert.strictEqual(text(sqrt([2n, 0], 34)), "1.414213562373095048801688724209698");
assert.strictEqual(toFixed([-4n, -3], 2, "halfUp"), "-0.00");

function operand() {
    const digits = pick([1, 1, 2, 3, 5, 9, 15, 16, 17, 19, 20, 33, 34, 35, 40, 77, 1 + r.int(120)]);
    let s = String(1 + r.int(9));
    const fill = r.int(5) === 0 ? pick(["0", "9", "5"]) : null;
    for (let i = 1; i < digits; i++) s += fill ?? String(r.int(10));
    if (r.int(20) === 0) s = "0";
    const exp = pick([0, 0, 0, -1, -2, -2, -5, -20, 1, 3, 10, -(r.int(60)), r.int(30)]);
    return [BigInt(s) * (r.int(2) ? -1n : 1n), exp];
}
const spell = (v) => (r.int(5) === 0 ? v[0].toString() + pick(["e", "E"]) + (v[1] >= 0 && r.int(2) ? "+" : "") + v[1] : text(v));

const binary = [], divs = [], unary = [];
for (let i = 0; i < 2500; i++) {
    const a = operand(), b = r.int(12) === 0 ? a : operand();
    const row = [spell(a), spell(b), text(add(a, b)), text(add(a, neg(b))), text(mul(a, b)), cmp(a, b)];
    if (b[0] !== 0n) { const [q, m] = truncDiv(a, b); row.push(text(q), text(m)); }
    binary.push(row);
}
for (let i = 0; i < 2500; i++) {
    const a = operand(), b = operand();
    if (b[0] === 0n) continue;
    // every fifth pair is an exact tie at the chosen precision
    const prec = pick([1, 2, 5, 10, 16, 34, 34, 50, 100, 1 + r.int(60)]);
    divs.push([spell(a), spell(b), prec, MODES.map((m) => text(div(a, b, prec, m)))]);
}
for (let prec = 1; prec <= 12; prec++) for (let k = 0; k < 12; k++) {
    const lead = BigInt(1 + r.int(9)) * P(prec - 1) + BigInt(r.int(10 ** Math.min(prec - 1, 8)));
    const a = [(lead * 10n + 5n) * (k % 2 ? -1n : 1n), -r.int(8)];
    divs.push([text(a), "1", prec, MODES.map((m) => text(div(a, [1n, 0], prec, m)))]);
}
for (let i = 0; i < 1800; i++) {
    let a = operand();
    if (i % 6 === 0) a = [(BigInt(r.int(100000)) * 10n + 5n) * (r.int(2) ? -1n : 1n), -(1 + r.int(6))];
    const dp = pick([0, 0, 1, 2, 3, 4, 6, 10, 30, -1, -2, -5, r.int(25)]);
    const n = norm(a);
    unary.push({
        a: spell(a), dp,
        round: MODES.map((m) => text(roundDp(a, dp, m))),
        fixed: MODES.map((m) => toFixed(a, dp, m)),
        floor: text(toInt(a, "floor")), ceil: text(toInt(a, "ceil")), trunc: text(toInt(a, "down")),
        abs: text([abs(a[0]), a[1]]), neg: text(neg(a)), sign: a[0] > 0n ? 1 : a[0] < 0n ? -1 : 0, digits: n[0] === 0n ? 1 : len(n[0]),
    });
}
const pows = [];
for (let i = 0; i < 500; i++) {
    const a = [BigInt(r.int(10000)) - 5000n, -r.int(5)], n = r.int(30);
    let acc = [1n, 0];
    for (let k = 0; k < n; k++) acc = mul(acc, a);
    pows.push([text(a), n, text(acc)]);
}
const roots = [], trans = [];
for (let i = 0; i < 700; i++) {
    const a = operand(), prec = pick([1, 2, 7, 16, 34, 34, 50, 80]);
    a[0] = abs(a[0]);
    roots.push([text(i % 7 === 0 ? mul(a, a) : a), prec, text(sqrt(i % 7 === 0 ? mul(a, a) : a, prec))]);
}
for (let i = 0; i < 260; i++) {
    const prec = pick([5, 16, 34, 34, 40]);
    const x = [BigInt(r.int(2_000_000)) - 1_000_000n, -4];
    const y = [BigInt(1 + r.int(2_000_000_000)), -r.int(9)];
    const ex = x[0] === 0n ? [1n, 0] : toPrec([expFx(fx(x)), -G], prec);
    const lnv = cmp(y, [1n, 0]) === 0 ? [0n, 0] : toPrec([lnFx(fx(y)), -G], prec);
    const n = norm(y);
    const log10 = n[0] === 1n ? [BigInt(n[1]), 0] : toPrec([(lnFx(fx(y)) * ONE) / lnFx(10n * ONE), -G], prec);
    trans.push([text(x), text(y), prec, text(ex), text(lnv), text(log10)]);
}
put("decimal/decimal", ({ modes: MODES, binary, divs, unary, pows, roots, trans }));
